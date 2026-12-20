/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 多视口的槽位、按号取值与硬件裁剪框、深度夹取的并集（pan_viewport_array.h），
 * 主机单测。
 *
 * 主机上无法创建 panfrost 屏幕与上下文（须有 WDDM 设备），PC 单测档也不编译 gallium
 * 的 panfrost，因此寄存器的打包本身没有 PC 单测。这里向同一套纯函数输入取值：
 *   - 槽位区间：set 入口按 pan_viewport_array_clamp 夹起始槽与个数，按
 *     pan_viewport_array_count_after_update 记活动个数；
 *   - 绘制取值：按 pan_viewport_array_slot_count 与 pan_viewport_slot_state 取每个
 *     槽的视口与裁剪框（同号槽，没设过的槽是 D3D 的缺省值）；视口号在 0～15 之内、
 *     不小于设过的视口个数时选到缺省值的槽，图元画不出来（探针 opt_vp_unset）；
 *   - 并集：每个槽的框是 pan_fb_clip_range 的结果，逐槽累加后取并集；深度范围逐槽
 *     累加后取并集，倒置的按小到大换过来；
 *   - 视口数组：记录的格式与取值（pan_viewport_array_record）、按视口号取记录的字节
 *     偏移（pan_viewport_array_record_offset 与 pan_viewport_array_entry_offset）
 *     与顶点程序比较的上界（pan_viewport_array_shader_count，数组条数 16）。着色器里
 *     按视口号取记录的指令由编译器的 pan_nir_lower_viewport_index.c 生成（Vulkan 驱动
 *     与本驱动共用一份，NIR 单测在 PanVK 的 panvk_viewport_array_test），记录格式与
 *     这里的常量相同（pan_shader.c 有静态断言）。本测试目标只链接 util，不运行 NIR；
 *   - 着色器一侧：两条新系统值读的范围（pan_viewport_ubo_load_range）。
 *
 * 单视口时并集必须与改前逐值相同，这是本次的判据之一：改前的实现只读 0 号槽，视口
 * 框走 pan_fb_clip_range，深度走 util_viewport_zmin_zmax 加 SATURATE。下面
 * test_single_viewport() 把两边的取值逐值比一遍。
 *
 * 真实输入取自开发板与探针的记录（`rk3588gpu-win/docs/d3d-umd/present/primary-mode/platform.md`、
 * `rk3588gpu-win/docs/d3d11/validation/probe-fl/reference.md`、`rk3588gpu-win/docs/d3d11/fl11-1/tir/design.md`）：
 *   - dwm 的交换链缓冲 1920×1080，视口取整张帧缓冲，深度 0～1（开发板实测）；
 *   - `uavonly_fsc` 的主图视口 (0, 0, 64, 64)、补丁视口 (4000, 4000, 8, 8)，后者在
 *     16384×16384 的无附件帧缓冲里（开发板实测的探针负载）；
 *   - 10_x 设备上没有附件时前端给 0×0 帧缓冲，视口未设（translate 与 scale 全 0）。
 * 文档：D3D-PIPE-STATE
 */

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#include "pipe/p_state.h"
#include "util/u_viewport.h"

#include "pan_viewport_array.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
check_range(const char *what, struct pan_fb_range got, unsigned minx,
            unsigned miny, unsigned maxx, unsigned maxy)
{
   CHECK(got.minx == minx && got.miny == miny && got.maxx == maxx &&
            got.maxy == maxy,
         "%s: range is [%u, %u) x [%u, %u), want [%u, %u) x [%u, %u)", what,
         got.minx, got.maxx, got.miny, got.maxy, minx, maxx, miny, maxy);
}

static void
check_depth(const char *what, struct pan_viewport_depth got, float min,
            float max)
{
   CHECK(got.min == min && got.max == max,
         "%s: depth range is %f..%f, want %f..%f", what, got.min, got.max,
         min, max);
}

/* D3D 视口按 d3d10umd 的 Rasterizer.cpp 换算成 gallium 的取值：宽高取一半，y 取负，
 * z 用 MinDepth 与 MaxDepth。 */
static struct pipe_viewport_state
d3d_viewport(float x, float y, float width, float height, float minz,
             float maxz)
{
   float half_width = width / 2.0f;
   float half_height = height / 2.0f;

   return (struct pipe_viewport_state){
      .scale = {half_width, -half_height, maxz - minz},
      .translate = {half_width + x, half_height + y, minz},
   };
}

/* D3D 裁剪框：负坐标钳到 0，gallium 的裁剪框是无符号。 */
static struct pipe_scissor_state
d3d_scissor(float left, float top, float right, float bottom)
{
   return (struct pipe_scissor_state){
      .minx = left < 0 ? 0 : (unsigned)left,
      .miny = top < 0 ? 0 : (unsigned)top,
      .maxx = right < 0 ? 0 : (unsigned)right,
      .maxy = bottom < 0 ? 0 : (unsigned)bottom,
   };
}

/* panfrost_emit_viewport 的取值：每个槽的视口与裁剪框按 pan_viewport_slot_state 取
 * 同号槽，框走 pan_fb_clip_range，深度走 util_viewport_zmin_zmax；框与深度逐槽取并，
 * 没有像素的槽（框为空）不参与深度并集。调用方的数组只给设过的那几个槽，不小于个数
 * 的槽按上下文里没设过的槽取 D3D 的缺省值（视口全 0、裁剪框为空）。 */
struct test_hw_union {
   struct pan_fb_range box;
   struct pan_viewport_depth depth;
};

static const struct pipe_viewport_state unset_viewport;
static const struct pipe_scissor_state unset_scissor;

/* 第 slot 个槽在上下文里的视口：设过的槽取数组里的，没设过的取缺省值 */
static const struct pipe_viewport_state *
slot_viewport(const struct pipe_viewport_state *viewports, unsigned count,
              unsigned slot)
{
   const unsigned i = pan_viewport_slot_state(slot, count);

   return i < MAX2(count, 1) ? &viewports[i] : &unset_viewport;
}

static const struct pipe_scissor_state *
slot_scissor(const struct pipe_scissor_state *scissors, unsigned count,
             unsigned slot)
{
   const unsigned i = pan_viewport_slot_state(slot, count);

   return i < MAX2(count, 1) ? &scissors[i] : &unset_scissor;
}

static struct test_hw_union
hw_union(struct pan_fb_batch_size fb,
         const struct pipe_viewport_state *viewports, unsigned viewport_count,
         const struct pipe_scissor_state *scissors, unsigned scissor_count,
         bool scissor_enable, bool clip_halfz)
{
   const unsigned slots =
      pan_viewport_array_slot_count(viewport_count, scissor_count);
   struct pan_viewport_box_union boxes = pan_viewport_box_union_begin();
   struct pan_viewport_depth_union depths = pan_viewport_depth_union_begin();
   struct test_hw_union result;

   for (unsigned slot = 0; slot < slots; slot++) {
      const struct pipe_viewport_state *vp =
         slot_viewport(viewports, viewport_count, slot);
      const struct pipe_scissor_state *ss =
         slot_scissor(scissors, scissor_count, slot);
      float vp_minx = vp->translate[0] - fabsf(vp->scale[0]);
      float vp_maxx = vp->translate[0] + fabsf(vp->scale[0]);
      float vp_miny = vp->translate[1] - fabsf(vp->scale[1]);
      float vp_maxy = vp->translate[1] + fabsf(vp->scale[1]);
      float minz, maxz;

      util_viewport_zmin_zmax(vp, clip_halfz, &minz, &maxz);

      struct pan_fb_range scissor = {0};
      const struct pan_fb_range *scissor_ptr = NULL;

      if (scissor_enable) {
         scissor = (struct pan_fb_range){.minx = ss->minx,
                                         .miny = ss->miny,
                                         .maxx = ss->maxx,
                                         .maxy = ss->maxy};
         scissor_ptr = &scissor;
      }

      struct pan_fb_range box = pan_fb_clip_range(
         fb, vp_minx, vp_miny, vp_maxx, vp_maxy, scissor_ptr);

      pan_viewport_box_union_add(&boxes, box);

      /* 没有像素的槽不参与深度并集，与 pan_cmdstream.c 的取法相同 */
      if (!pan_fb_range_empty(box))
         pan_viewport_depth_union_add(&depths, minz, maxz);
   }

   result.box = pan_viewport_box_union_result(&boxes);
   result.depth = pan_viewport_depth_union_result(&depths);
   return result;
}

static struct pan_fb_range
hw_union_box(struct pan_fb_batch_size fb,
             const struct pipe_viewport_state *viewports,
             unsigned viewport_count,
             const struct pipe_scissor_state *scissors, unsigned scissor_count,
             bool scissor_enable)
{
   return hw_union(fb, viewports, viewport_count, scissors, scissor_count,
                   scissor_enable, true)
      .box;
}

/* 视口与裁剪框的区间夹到 0～15 号槽：个数 0、1、2、16、17 与起始槽的各种组合。 */
static void
test_slot_range(void)
{
   struct {
      unsigned start_slot;
      unsigned count;
      unsigned want_first;
      unsigned want_count;
   } cases[] = {
      {0, 0, 0, 0},          /* 前端复位视口：不写任何一个槽 */
      {0, 1, 0, 1},          /* 单视口：改前的唯一形态 */
      {0, 2, 0, 2},
      {0, PAN_MAX_VIEWPORTS, 0, PAN_MAX_VIEWPORTS},
      {0, PAN_MAX_VIEWPORTS + 1, 0, PAN_MAX_VIEWPORTS}, /* 17 个截到 16 */
      {1, 1, 1, 1},
      {1, PAN_MAX_VIEWPORTS, 1, PAN_MAX_VIEWPORTS - 1},
      {1, PAN_MAX_VIEWPORTS + 1, 1, PAN_MAX_VIEWPORTS - 1},
      {PAN_MAX_VIEWPORTS - 1, 1, PAN_MAX_VIEWPORTS - 1, 1},
      {PAN_MAX_VIEWPORTS - 1, 2, PAN_MAX_VIEWPORTS - 1, 1},
      {PAN_MAX_VIEWPORTS, 1, 0, 0},   /* 起始槽在 16 及以后：丢掉 */
      {PAN_MAX_VIEWPORTS + 1, 1, 0, 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      unsigned first = 0;
      unsigned count = pan_viewport_array_clamp(cases[i].start_slot,
                                                cases[i].count, &first);

      CHECK(first == cases[i].want_first && count == cases[i].want_count,
            "clamp(start %u, count %u) is first %u, count %u, want first %u, "
            "count %u",
            cases[i].start_slot, cases[i].count, first, count,
            cases[i].want_first, cases[i].want_count);
   }
}

/* 绘制时取几个槽：两套状态的较大者，至少 1、至多 16。 */
static void
test_slot_count(void)
{
   struct {
      unsigned viewport_count;
      unsigned scissor_count;
      unsigned want;
   } cases[] = {
      {0, 0, 1},  /* 从没设过：按 0 号槽的一组值，与改前相同 */
      {1, 0, 1},
      {0, 1, 1},
      {1, 1, 1},
      {2, 2, 2},
      {PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS},
      {PAN_MAX_VIEWPORTS + 1, PAN_MAX_VIEWPORTS + 1, PAN_MAX_VIEWPORTS},
      {PAN_MAX_VIEWPORTS, 1, PAN_MAX_VIEWPORTS},
      {1, PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS},
      {PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS + 1, PAN_MAX_VIEWPORTS},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      unsigned got = pan_viewport_array_slot_count(cases[i].viewport_count,
                                                   cases[i].scissor_count);

      CHECK(got == cases[i].want,
            "slot count of viewports %u, scissors %u is %u, want %u",
            cases[i].viewport_count, cases[i].scissor_count, got,
            cases[i].want);
   }
}

/* 视口号：0、15、16 与 0xFFFFFFFF；个数 0 时一律取 0 号。 */
static void
test_index(void)
{
   struct {
      unsigned index;
      unsigned count;
      unsigned want;
   } cases[] = {
      {0, 1, 0},
      {0, PAN_MAX_VIEWPORTS, 0},
      {PAN_MAX_VIEWPORTS - 1, PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS - 1},
      {PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS, 0}, /* 越界按 0 号视口取 */
      {PAN_MAX_VIEWPORTS, 1, 0},
      {0xFFFFFFFFu, PAN_MAX_VIEWPORTS, 0},
      {0xFFFFFFFFu, 0, 0},
      {0, 0, 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      unsigned got = pan_viewport_array_index(cases[i].index, cases[i].count);

      CHECK(got == cases[i].want, "viewport index %u of %u is %u, want %u",
            cases[i].index, cases[i].count, got, cases[i].want);
   }
}

/* 顶点程序里"越界按 0 号"用的上界：视口数组的条数 16，与设过几个视口无关（D3D 的 n
 * 是视口的最大个数）。 */
static void
test_shader_count(void)
{
   CHECK(pan_viewport_array_shader_count() == PAN_MAX_VIEWPORTS,
         "shader count is %u, want the 16 records of the viewport array",
         pan_viewport_array_shader_count());
   CHECK(PAN_VIEWPORT_ARRAY_SLOTS == PAN_MAX_VIEWPORTS,
         "the viewport arrays hold %u records, want 16", PAN_VIEWPORT_ARRAY_SLOTS);
}

/* 按视口号取记录的字节偏移：个数 0、1、16，下标 0、15、16 与 0xFFFFFFFF，两个半条。
 * 顶点阶段生成的地址是"数组 + 这个偏移"，单测把每一个取值钉住。 */
static void
test_record_offset(void)
{
   struct {
      unsigned index;
      unsigned count;
      unsigned half;
      unsigned want;
   } cases[] = {
      {0, 1, PAN_VIEWPORT_ARRAY_SCALE_OFFSET, 0},
      {0, 1, PAN_VIEWPORT_ARRAY_OFFSET_OFFSET, 16},
      {0, 0, PAN_VIEWPORT_ARRAY_SCALE_OFFSET, 0},
      {PAN_MAX_VIEWPORTS - 1, PAN_MAX_VIEWPORTS, PAN_VIEWPORT_ARRAY_SCALE_OFFSET,
       15 * PAN_VIEWPORT_ARRAY_ENTRY_SIZE},
      {PAN_MAX_VIEWPORTS - 1, PAN_MAX_VIEWPORTS, PAN_VIEWPORT_ARRAY_OFFSET_OFFSET,
       15 * PAN_VIEWPORT_ARRAY_ENTRY_SIZE + 16},
      /* 16 号下标在 16 个视口时越界，按 0 号取 */
      {PAN_MAX_VIEWPORTS, PAN_MAX_VIEWPORTS, PAN_VIEWPORT_ARRAY_OFFSET_OFFSET, 16},
      {PAN_MAX_VIEWPORTS, 1, PAN_VIEWPORT_ARRAY_SCALE_OFFSET, 0},
      {0xFFFFFFFFu, PAN_MAX_VIEWPORTS, PAN_VIEWPORT_ARRAY_OFFSET_OFFSET, 16},
      {0xFFFFFFFFu, 0, PAN_VIEWPORT_ARRAY_OFFSET_OFFSET, 16},
      {1, 2, PAN_VIEWPORT_ARRAY_SCALE_OFFSET, PAN_VIEWPORT_ARRAY_ENTRY_SIZE},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      unsigned got = pan_viewport_array_record_offset(
         cases[i].index, cases[i].count, cases[i].half);

      CHECK(got == cases[i].want,
            "record offset(index %u, count %u, half %u) is %u, want %u",
            cases[i].index, cases[i].count, cases[i].half, got,
            cases[i].want);
      /* 两个半条都按 16 字节对齐：顶点程序一次读 16 字节 */
      CHECK((got % 16) == 0, "record offset %u is not 16-byte aligned", got);
   }

   CHECK(PAN_VIEWPORT_ARRAY_ENTRY_SIZE == 32, "record size is %u, want 32",
         PAN_VIEWPORT_ARRAY_ENTRY_SIZE);
   CHECK(PAN_VIEWPORT_ARRAY_SCALE_OFFSET == 0, "scale half is at %u",
         PAN_VIEWPORT_ARRAY_SCALE_OFFSET);
   CHECK(PAN_VIEWPORT_ARRAY_OFFSET_OFFSET == 16, "offset half is at %u",
         PAN_VIEWPORT_ARRAY_OFFSET_OFFSET);

   /* 着色器按数组条数 16 比下标：0～15 取自己的记录（设过几个视口都一样，没设过的
    * 槽是缺省值），16 按 0 号取。 */
   {
      const unsigned shader_count = pan_viewport_array_shader_count();

      for (unsigned index = 0; index <= PAN_MAX_VIEWPORTS; index++) {
         unsigned want_slot = index < PAN_MAX_VIEWPORTS ? index : 0;
         unsigned got = pan_viewport_array_entry_offset(
            index, shader_count, PAN_VIEWPORT_ARRAY_ENTRY_SIZE);

         CHECK(got == want_slot * PAN_VIEWPORT_ARRAY_ENTRY_SIZE,
               "entry offset(index %u, count %u) is %u, want slot %u", index,
               shader_count, got, want_slot);
      }

      /* 0xFFFFFFFF 越界，按 0 号取。 */
      CHECK(pan_viewport_array_entry_offset(0xFFFFFFFFu, shader_count,
                                            PAN_VIEWPORT_ARRAY_ENTRY_SIZE) == 0,
            "index 0xFFFFFFFF uses slot 0");
   }
}

/* 两段着色器新生成的系统值读的范围（pan_viewport_array.h 的
 * pan_viewport_ubo_load_range）。NIR 要求 load_ubo 的 range 非 0，改前这四条读的
 * range 是 0，过不了 nir_validate（开发板实测 nir_validate 在 load_ubo 分支报
 * nir_intrinsic_range(instr) != 0）。
 *
 * 偏移取开发板上实际生成的取值：片元阶段逐视口裁剪的两条读在 0x20（个数）与
 * 0x10（数组地址），即系统值槽 2 与槽 1（开发板实测）；顶点阶段的 scale、offset
 * 在槽 0 与槽 1，数组地址与个数在槽 2、3。字节数按两条读的结果宽度：地址 64 位
 * 8 字节，个数 32 位 4 字节。 */
static void
test_sysval_load_range(void)
{
   struct {
      unsigned slot;
      unsigned bytes;
      unsigned want_base;
      unsigned want_size;
   } cases[] = {
      /* 片元阶段：个数在槽 2、地址在槽 1（开发板实际取值） */
      {2, 4, 2 * PAN_SYSVAL_UBO_STRIDE, 4},
      {1, 8, 1 * PAN_SYSVAL_UBO_STRIDE, 8},
      /* 顶点阶段：scale 槽 0、offset 槽 1、地址槽 2、个数槽 3 */
      {0, 8, 0, 8},
      {1, 8, 16, 8},
      {2, 8, 32, 8},
      {3, 4, 48, 4},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct pan_viewport_ubo_range got = pan_viewport_ubo_load_range(
         cases[i].slot * PAN_SYSVAL_UBO_STRIDE, cases[i].bytes);

      CHECK(got.base == cases[i].want_base,
            "slot %u: range_base is %u, want %u", cases[i].slot, got.base,
            cases[i].want_base);
      CHECK(got.size == cases[i].want_size,
            "slot %u: range is %u, want %u", cases[i].slot, got.size,
            cases[i].want_size);
      /* 改前两条读的 range 是 0，nir_validate 据此判错 */
      CHECK(got.size != 0, "slot %u: range is 0, nir_validate rejects it",
            cases[i].slot);
      CHECK((got.base % PAN_SYSVAL_UBO_STRIDE) + got.size <=
               PAN_SYSVAL_UBO_STRIDE,
            "slot %u: range [%u, %u) leaves the vec4 slot", cases[i].slot,
            got.base % PAN_SYSVAL_UBO_STRIDE,
            got.base % PAN_SYSVAL_UBO_STRIDE + got.size);
   }

   CHECK(PAN_SYSVAL_UBO_STRIDE == 16, "sysval stride is %u, want 16",
         PAN_SYSVAL_UBO_STRIDE);
}

/* 片元阶段逐视口裁剪：地址按视口号取 16 字节的框记录，越界按 0 号。个数与下标取
 * 边界值。 */
static void
test_fs_viewport_scissor_shape(void)
{
   static const unsigned counts[] = {0, 1, 2, PAN_MAX_VIEWPORTS,
                                     PAN_MAX_VIEWPORTS + 1};
   static const unsigned indices[] = {0, 15, 16, 0xFFFFFFFFu};

   for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
      for (unsigned i = 0; i < ARRAY_SIZE(indices); i++) {
         const unsigned count = counts[c];
         const unsigned index = indices[i];

         /* 片元阶段框记录 16 字节：越界按 0 号视口取。系统值里的条数是 16，与设过的
          * 视口个数 count 无关 */
         unsigned shader_count = pan_fs_viewport_scissor_slots(true);
         unsigned slot = pan_viewport_array_index(index, shader_count);
         unsigned offset = pan_viewport_array_entry_offset(
            index, shader_count, 16 /* PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE */);

         CHECK(offset == slot * 16,
               "fragment scissor offset(index %u, count %u) is %u, want %u",
               index, count, offset, slot * 16);
         CHECK((offset % 16) == 0,
               "fragment scissor offset %u is not 16-byte aligned", offset);
      }
   }
}

/* 记录的取值：scale 与 translate 原样抄 pipe_viewport_state 的两组值，第 4 分量留空。
 * 单视口时顶点程序读到的数与 0 号视口那两个系统值给出的数逐值相同，这是判据之一。
 * 真实输入取自开发板的实测取值：dwm 的 1920×1080、深度 0～1；探针
 * `uavonly_fsc` 的两个视口；10_x 上没有附件、视口未设时的全 0。 */
static void
test_record(void)
{
   struct {
      const char *what;
      struct pipe_viewport_state vp;
   } cases[] = {
      {"dwm 1920x1080 depth 0..1",
       d3d_viewport(0.0f, 0.0f, 1920.0f, 1080.0f, 0.0f, 1.0f)},
      {"uavonly_fsc main 64x64",
       d3d_viewport(0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f)},
      {"uavonly_fsc patch 8x8 at (4000, 4000)",
       d3d_viewport(4000.0f, 4000.0f, 8.0f, 8.0f, 0.0f, 1.0f)},
      {"10_x no attachment, viewport unset", {0}},
      {"depth range 0.25..0.75",
       d3d_viewport(0.0f, 0.0f, 64.0f, 64.0f, 0.25f, 0.75f)},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct pipe_viewport_state *vp = &cases[i].vp;
      float rec[8];

      pan_viewport_array_record(vp->scale, vp->translate, rec);

      for (unsigned c = 0; c < 3; c++) {
         CHECK(rec[c] == vp->scale[c], "%s: record scale.%u is %f, want %f",
               cases[i].what, c, rec[c], vp->scale[c]);
         CHECK(rec[4 + c] == vp->translate[c],
               "%s: record offset.%u is %f, want %f", cases[i].what, c,
               rec[4 + c], vp->translate[c]);
      }

      /* 空分量写 0，不读未初始化的一格 */
      CHECK(rec[3] == 0.0f && rec[7] == 0.0f,
            "%s: record padding is %f / %f, want 0", cases[i].what, rec[3],
            rec[7]);
   }

   /* D3D 换算：宽高取一半、y 取负，深度用 MinDepth 与 MaxDepth。dwm 的视口取整张
    * 1920×1080 帧缓冲：scale 是 (960, -540, 1)、translate 是 (960, 540, 0)。 */
   float dwm[8];
   const struct pipe_viewport_state dwm_vp =
      d3d_viewport(0.0f, 0.0f, 1920.0f, 1080.0f, 0.0f, 1.0f);

   pan_viewport_array_record(dwm_vp.scale, dwm_vp.translate, dwm);

   CHECK(dwm[0] == 960.0f && dwm[1] == -540.0f && dwm[2] == 1.0f,
         "dwm record scale is (%f, %f, %f), want (960, -540, 1)", dwm[0], dwm[1],
         dwm[2]);
   CHECK(dwm[4] == 960.0f && dwm[5] == 540.0f && dwm[6] == 0.0f,
         "dwm record translate is (%f, %f, %f), want (960, 540, 0)", dwm[4],
         dwm[5], dwm[6]);

   /* 深度上下限相等时原样保留（不套 Vulkan 一侧 37.7E-06 的下限）：D3D 的视口把 z
    * 映射到那一个深度的结果不变。 */
   float flat[8];
   const struct pipe_viewport_state flat_vp =
      d3d_viewport(0.0f, 0.0f, 64.0f, 64.0f, 0.5f, 0.5f);

   pan_viewport_array_record(flat_vp.scale, flat_vp.translate, flat);

   CHECK(flat[2] == 0.0f && flat[6] == 0.5f,
         "equal depth range record z is scale %f, offset %f, want 0 / 0.5",
         flat[2], flat[6]);
}


/* 写入之后的活动个数：只延长，不缩短。u_blitter 的存/取按单价视口约定调这个入口，
 * 缩短会让多视口的绘制在中间插入一次清除或拷贝之后只剩 0 号槽。 */
static void
test_count_after_update(void)
{
   struct {
      unsigned old_count;
      unsigned start_slot;
      unsigned count;
      unsigned want;
   } cases[] = {
      {0, 0, 0, 0},
      {0, 0, 1, 1},
      {16, 0, 1, 16},  /* 中间插一次 u_blitter 的存/取：不缩短 */
      {16, 0, 16, 16},
      {0, 15, 1, 16},
      {1, 1, 1, 2},
      {16, 15, 1, 16},
      {16, 15, 2, 16}, /* 起始槽 15 写 2 个：第 2 个被夹掉，个数不变 */
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      unsigned got = pan_viewport_array_count_after_update(
         cases[i].old_count, cases[i].start_slot, cases[i].count);

      CHECK(got == cases[i].want,
            "count after update(old %u, start %u, count %u) is %u, want %u",
            cases[i].old_count, cases[i].start_slot, cases[i].count, got,
            cases[i].want);
   }
}

/* 单视口时并集与改前逐值相同：框走 pan_fb_clip_range，深度走 util_viewport_zmin_zmax
 * 加 SATURATE。开发板的 dwm 视口 1920×1080、深度 0～1。 */
static void
test_single_viewport(void)
{
   const struct pan_fb_batch_size fb = pan_fb_batch_size(1920, 1080);
   const struct pipe_viewport_state vp =
      d3d_viewport(0.0f, 0.0f, 1920.0f, 1080.0f, 0.0f, 1.0f);
   const struct pipe_scissor_state scissor = d3d_scissor(0, 0, 1920, 1080);

   /* 改前：只读 0 号槽 */
   float old_minz, old_maxz;

   util_viewport_zmin_zmax(&vp, true, &old_minz, &old_maxz);

   struct test_hw_union hw =
      hw_union(fb, &vp, 1, &scissor, 1, true, true);

   check_depth("single viewport, depth", hw.depth, SATURATE(old_minz),
               SATURATE(old_maxz));

   struct pan_fb_range old_box = pan_fb_clip_range(
      fb, vp.translate[0] - fabsf(vp.scale[0]),
      vp.translate[1] - fabsf(vp.scale[1]),
      vp.translate[0] + fabsf(vp.scale[0]),
      vp.translate[1] + fabsf(vp.scale[1]),
      &(struct pan_fb_range){.minx = scissor.minx,
                             .miny = scissor.miny,
                             .maxx = scissor.maxx,
                             .maxy = scissor.maxy});

   struct pan_fb_range new_box = hw_union_box(fb, &vp, 1, &scissor, 1, true);

   check_range("single viewport, box", new_box, old_box.minx, old_box.miny,
               old_box.maxx, old_box.maxy);
   check_range("single viewport, dwm full screen", new_box, 0, 0, 1920, 1080);

   /* 前端的实际形态：运行时按 Num=1、Clear=15 交给驱动，16 个槽里 0 号是应用视口、
    * 1～15 号全 0（清过的槽）。并集仍与改前相同：清过的槽的框为空，不参与框与深度
    * 的并集。 */
   struct pipe_viewport_state cleared[PAN_MAX_VIEWPORTS] = {[0] = vp};
   struct pipe_scissor_state cleared_scissors[PAN_MAX_VIEWPORTS] = {
      [0] = scissor};
   struct test_hw_union cleared_hw =
      hw_union(fb, cleared, PAN_MAX_VIEWPORTS, cleared_scissors,
               PAN_MAX_VIEWPORTS, true, true);

   check_range("single viewport, 15 cleared slots", cleared_hw.box, 0, 0, 1920,
               1080);
   check_depth("single viewport, 15 cleared slots", cleared_hw.depth,
               SATURATE(old_minz), SATURATE(old_maxz));

   /* 没有裁剪框、没有设视口（没有附件的批，前端在 10_x 上交 8192×8192；别的前端
    * 可能交 0×0）：范围为空 [1, 1)，与有附件而剪空的批同一条规则 */
   const struct pipe_viewport_state no_vp = {0};
   const struct pipe_scissor_state no_scissor = {0};

   check_range("8192 square without attachment, no viewport",
               hw_union_box(pan_fb_batch_size(8192, 8192), &no_vp, 0,
                            &no_scissor, 0, false),
               1, 1, 1, 1);
   check_range("0x0 framebuffer, no viewport",
               hw_union_box(pan_fb_batch_size(0, 0), &no_vp, 0, &no_scissor, 0,
                            false),
               1, 1, 1, 1);
}

/* 两个视口的框取并：外包络，不是每个视口自己的框。开发板探针 `uavonly_fsc` 的两个
 * 视口 (0, 0, 64, 64) 与 (4000, 4000, 8, 8)，后者在 16384×16384 的帧缓冲里。 */
static void
test_multi_viewport_box(void)
{
   const struct pan_fb_batch_size fb = pan_fb_batch_size(16384, 16384);
   const struct pipe_viewport_state vps[] = {
      d3d_viewport(0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f),
      d3d_viewport(4000.0f, 4000.0f, 8.0f, 8.0f, 0.0f, 1.0f),
   };
   const struct pipe_scissor_state scissors[] = {
      d3d_scissor(0, 0, 64, 64),
      d3d_scissor(4000, 4000, 4008, 4008),
   };

   check_range("two viewports, disjoint",
               hw_union_box(fb, vps, 2, scissors, 2, true), 0, 0, 4008, 4008);

   /* 同一个视口矩形，裁剪框把 0 号槽剪成 [0, 32)：并集是外包络，下界取 0、
    * 上界取 4008。各视口自己的框由片元着色器按视口号再判。 */
   const struct pipe_scissor_state clipped[] = {
      d3d_scissor(0, 0, 32, 64),
      d3d_scissor(4000, 4000, 4008, 4008),
   };

   check_range("two viewports, first clipped",
               hw_union_box(fb, vps, 2, clipped, 2, true), 0, 0, 4008, 4008);

   /* 16 个 64×64 的条带覆盖 0～1024：并集是整条 */
   struct pipe_viewport_state strips[PAN_MAX_VIEWPORTS];
   struct pipe_scissor_state strip_scissors[PAN_MAX_VIEWPORTS];

   for (unsigned i = 0; i < PAN_MAX_VIEWPORTS; i++) {
      strips[i] = d3d_viewport(64.0f * i, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f);
      strip_scissors[i] = d3d_scissor(64.0f * i, 0.0f, 64.0f * (i + 1), 64.0f);
   }

   check_range("16 viewport strips",
               hw_union_box(fb, strips, PAN_MAX_VIEWPORTS, strip_scissors,
                            PAN_MAX_VIEWPORTS, true),
               0, 0, 1024, 64);

   /* 两套个数不同时各取同号槽：视口 2 个、裁剪框 1 个，1 号槽的裁剪框没设过、为空，
    * 第二个视口被它剪空，并集只剩 0 号视口的框 */
   check_range("two viewports, one scissor",
               hw_union_box(fb, vps, 2, scissors, 1, true), 0, 0, 64, 64);

   /* 视口 1 个、裁剪框 16 个：1～15 号槽的视口没设过、各项为 0，框为空；并集是
    * 0 号视口的框 */
   check_range("one viewport, 16 scissors",
               hw_union_box(fb, strips, 1, strip_scissors,
                            PAN_MAX_VIEWPORTS, true),
               0, 0, 64, 64);
}

/* 视口号在 0～15 之内、不小于设过的视口个数：选到没设过的槽，D3D 的缺省值是各项为 0
 * 的视口（D3D11.3 功能规范第 15.6 节），图元画不出来。探针 opt_vp_unset：64×64 目标，
 * 设 4 个 12×12 视口（opt_layer_viewports 的 0～3 号格子），几何着色器写视口号 0、4、
 * 1、8、2、15、3。改前按 0 号视口与 0 号裁剪框取，4、8、15 的图元画进 0 号格子。 */
static void
test_unset_slot(void)
{
   const struct pan_fb_batch_size fb = pan_fb_batch_size(64, 64);
   struct pipe_viewport_state vps[4];
   static const unsigned written[] = {0, 4, 1, 8, 2, 15, 3, 16, 0xFFFFFFFFu};

   for (unsigned i = 0; i < 4; i++) {
      vps[i] = d3d_viewport((float)((i % 4) * 16 + 1 + (i % 2)),
                            (float)((i / 4) * 16 + 1 + ((i / 2) % 2)), 12.0f,
                            12.0f, 0.0f, 1.0f);
   }

   /* 槽取同号状态；一套都没设过时取 0 号槽 */
   CHECK(pan_viewport_slot_state(0, 4) == 0, "slot 0 of 4 viewports");
   CHECK(pan_viewport_slot_state(3, 4) == 3, "slot 3 of 4 viewports");
   CHECK(pan_viewport_slot_state(8, 4) == 8,
         "slot 8 of 4 viewports is %u, want its own (unset) slot 8",
         pan_viewport_slot_state(8, 4));
   CHECK(pan_viewport_slot_state(15, 1) == 15, "slot 15 of 1 viewport");
   CHECK(pan_viewport_slot_state(5, 0) == 0, "no viewport set: slot 0");

   for (unsigned k = 0; k < ARRAY_SIZE(written); k++) {
      const unsigned index = written[k];
      /* 着色器两侧比较的上界是数组的条数 16，与设过几个视口无关 */
      const unsigned rec = pan_viewport_array_index(
         index, pan_viewport_array_shader_count());
      const unsigned box_rec = pan_viewport_array_index(
         index, pan_fs_viewport_scissor_slots(true));
      const unsigned want = index < PAN_MAX_VIEWPORTS ? index : 0;
      const struct pipe_viewport_state *vp = slot_viewport(vps, 4, rec);
      const struct pan_fb_range box = pan_fb_clip_range(
         fb, vp->translate[0] - fabsf(vp->scale[0]),
         vp->translate[1] - fabsf(vp->scale[1]),
         vp->translate[0] + fabsf(vp->scale[0]),
         vp->translate[1] + fabsf(vp->scale[1]), NULL);
      const bool drawn = !pan_fb_range_empty(box);

      CHECK(rec == want && box_rec == want,
            "viewport index %u with 4 viewports set picks vertex record %u and"
            " fragment box %u, want %u",
            index, rec, box_rec, want);
      CHECK(drawn == (want < 4),
            "viewport index %u with 4 viewports set: the selected viewport %s"
            " pixels, want %s",
            index, drawn ? "has" : "has no", want < 4 ? "pixels" : "none");
   }

   /* 片元阶段的框数组：写视口号时 16 条，不写时 0（整段跳过） */
   CHECK(pan_fs_viewport_scissor_slots(true) == PAN_MAX_VIEWPORTS,
         "the per-viewport scissor sees %u boxes, want 16",
         pan_fs_viewport_scissor_slots(true));
   CHECK(pan_fs_viewport_scissor_slots(false) == 0,
         "a producer without a viewport index skips the per-viewport scissor");

   /* 硬件并集只含设过的 4 个格子：[1, 64) 里的 4 个 12×12 格子 */
   check_range("4 viewports set",
               hw_union_box(fb, vps, 4, &unset_scissor, 0, false), 1, 1, 62, 14);
}

/* 空的框不参与并集：视口整个落在帧缓冲外时它的框是空表示 {1, 1, 1, 1}，参与并集
 * 会把下界压到 1。全部为空时结果就是空表示，调用方据此判整次绘制不产生像素。 */
static void
test_empty_box(void)
{
   const struct pan_fb_batch_size fb = pan_fb_batch_size(800, 600);
   const struct pipe_viewport_state vps[] = {
      d3d_viewport(-100.0f, 0.0f, 50.0f, 600.0f, 0.0f, 1.0f), /* 全在左边之外 */
      d3d_viewport(100.0f, 100.0f, 64.0f, 64.0f, 0.0f, 1.0f),
   };
   const struct pipe_scissor_state scissors[] = {
      d3d_scissor(0, 0, 0, 600),
      d3d_scissor(100, 100, 164, 164),
   };

   check_range("empty first viewport skipped",
               hw_union_box(fb, vps, 2, scissors, 2, true), 100, 100, 164, 164);

   struct pipe_viewport_state both_outside[2] = {
      d3d_viewport(-100.0f, 0.0f, 50.0f, 600.0f, 0.0f, 1.0f),
      d3d_viewport(-50.0f, 0.0f, 40.0f, 600.0f, 0.0f, 1.0f),
   };

   check_range("both viewports outside",
               hw_union_box(fb, both_outside, 2, scissors, 2, true), 1, 1, 1, 1);

   /* 裁剪框的 0 宽：框为空，与视口落在帧缓冲外的情形同一个表示 */
   const struct pipe_scissor_state zero_width[] = {
      d3d_scissor(0, 0, 0, 600),
      d3d_scissor(100, 100, 164, 164),
   };
   const struct pipe_viewport_state full =
      d3d_viewport(0.0f, 0.0f, 800.0f, 600.0f, 0.0f, 1.0f);
   const struct pipe_viewport_state two_full[] = {full, full};

   check_range("zero width scissor clipped",
               hw_union_box(fb, two_full, 2, zero_width, 2, true), 100, 100,
               164, 164);
}

/* 深度范围取并：各视口范围不同时按并集夹，这是已知限制；倒置的范围按小到大换过来。 */
static void
test_depth_union(void)
{
   struct pan_viewport_depth_union depths = pan_viewport_depth_union_begin();

   pan_viewport_depth_union_add(&depths, 0.0f, 0.5f);
   pan_viewport_depth_union_add(&depths, 0.25f, 1.0f);
   check_depth("two viewports, overlapping", pan_viewport_depth_union_result(&depths),
               0.0f, 1.0f);

   struct pan_viewport_depth_union inverted = pan_viewport_depth_union_begin();

   pan_viewport_depth_union_add(&inverted, 0.9f, 0.1f);
   check_depth("inverted range", pan_viewport_depth_union_result(&inverted),
               0.1f, 0.9f);

   /* 单视口与 util_viewport_zmin_zmax 的取值一致（改前的取法） */
   const struct pipe_viewport_state vp =
      d3d_viewport(0.0f, 0.0f, 64.0f, 64.0f, 0.25f, 0.75f);
   float util_minz, util_maxz;

   util_viewport_zmin_zmax(&vp, true, &util_minz, &util_maxz);

   struct pan_viewport_depth_union single = pan_viewport_depth_union_begin();

   pan_viewport_depth_union_add(&single, util_minz, util_maxz);
   check_depth("single viewport, depth 0.25..0.75",
               pan_viewport_depth_union_result(&single), 0.25f, 0.75f);

   /* 相等的深度范围：并集仍是那一个值。顶点阶段也不套 Vulkan 一侧 37.7E-06 的下限：
    * D3D 的视口在 MinDepth 与 MaxDepth 相等时把整片图元放到同一个深度，这是合法结果，
    * 套下限会改变单视口时的取值（pan_viewport_array.h 的 pan_viewport_array_record）。 */
   const struct pipe_viewport_state flat =
      d3d_viewport(0.0f, 0.0f, 64.0f, 64.0f, 0.5f, 0.5f);
   struct pan_viewport_depth_union flat_union = pan_viewport_depth_union_begin();
   float flat_minz, flat_maxz;

   util_viewport_zmin_zmax(&flat, true, &flat_minz, &flat_maxz);
   pan_viewport_depth_union_add(&flat_union, flat_minz, flat_maxz);
   check_depth("equal depth range", pan_viewport_depth_union_result(&flat_union),
               0.5f, 0.5f);
}

/* 分层渲染的层数换算：帧缓冲层数取绑定的最小值；每层一个帧缓冲描述符，tiler
 * 描述符每 8 层一个。层数为 1 时两者都是 1，层号只用 0，命令流与改前逐条相同
 *（第 0 层的描述符仍由同一个 alloc_fbd 分配、pan_emit_fbd 按层号 0 填）。 */
static void
test_layer_count(void)
{
   /* 层数 1、8、9、16、256、257：8 与 9、256 与 257 是 tiler 描述符个数的边界。 */
   static const struct {
      unsigned layers;
      unsigned tds;
   } cases[] = {
      {1, 1}, {8, 1}, {9, 2}, {16, 2}, {256, 32}, {257, 33},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const unsigned layers = cases[i].layers;

      CHECK(pan_layer_range_count(0, layers - 1) == layers,
            "%u layers from [0, %u]", layers, layers - 1);
      CHECK(pan_layer_fbd_count(layers) == layers, "%u layers -> %u FBDs",
            layers, pan_layer_fbd_count(layers));
      CHECK(pan_layer_td_count(layers) == cases[i].tds,
            "%u layers -> %u tiler descriptors (want %u)", layers,
            pan_layer_td_count(layers), cases[i].tds);

      unsigned count = pan_batch_layer_count_begin();

      count = pan_batch_layer_count_add(count, 0, layers - 1);
      count = pan_batch_layer_count_add(count, 0, layers - 1);
      CHECK(pan_batch_layer_count_result(count) == layers,
            "%u layers on two attachments", layers);

      /* 层号到 tiler 描述符：每层落在其中一个描述符的 [起始层, 起始层 + 层数)
       * 里，描述符的个数与 pan_layer_td_count 一致。 */
      for (unsigned layer = 0; layer < layers; layer++) {
         unsigned td = pan_layer_td_index(layer);
         unsigned first = pan_layer_td_first_layer(td);
         unsigned td_layers = pan_layer_td_layer_count(layers, td);

         CHECK(td < pan_layer_td_count(layers), "%u layers: layer %u -> td %u",
               layers, layer, td);
         CHECK(first == td * PAN_LAYERS_PER_TILER_DESC,
               "%u layers: td %u starts at %u", layers, td, first);
         CHECK(layer >= first && layer < first + td_layers,
               "%u layers: layer %u in td %u [%u, %u)", layers, layer, td,
               first, first + td_layers);
      }
   }

   /* 层数上限：帧缓冲描述符的层号字段只有 8 位，257 层夹到 256 层。 */
   CHECK(pan_layer_count_cap(1) == 1, "1 layer below the cap");
   CHECK(pan_layer_count_cap(256) == 256, "256 layers at the cap");
   CHECK(pan_layer_count_cap(257) == 256, "257 layers capped to 256");
   CHECK(pan_layer_count_cap(0) == 0, "0 layers stay 0 before the result fixup");

   /* 层数变 0（绑定给出空范围）时按 1 层，不静默不画。 */
   CHECK(pan_batch_layer_count_result(0) == 1, "0 layers -> 1 layer");

   /* 257 层的最后一个描述符只覆盖 1 层（第 256 层）。 */
   CHECK(pan_layer_td_layer_count(257, 32) == 1,
         "257 layers: last tiler descriptor has 1 layer");
   CHECK(pan_layer_td_layer_count(257, 33) == 0,
         "257 layers: no tiler descriptor past the last layer");
   CHECK(pan_layer_td_layer_count(256, 31) == 8,
         "256 layers: last tiler descriptor is full");

   /* 起始层不为 0：层数是 last - first + 1，与起始层无关。 */
   CHECK(pan_layer_range_count(3, 10) == 8, "8 layers from [3, 10]");
   CHECK(pan_layer_range_count(255, 255) == 1, "single layer at 255");

   /* 取最小值：一个附件 16 层、另一个 1 层时按 1 层，多出来的层没有对应的附件。 */
   unsigned min_count = pan_batch_layer_count_begin();

   min_count = pan_batch_layer_count_add(min_count, 0, 15);
   min_count = pan_batch_layer_count_add(min_count, 0, 0);
   CHECK(pan_batch_layer_count_result(min_count) == 1,
         "min of 16 and 1 layers");

   /* 没有附件（只有 UAV 的批）按 1 层。 */
   CHECK(pan_batch_layer_count_result(pan_batch_layer_count_begin()) == 1,
         "no attachment -> 1 layer");

   /* last 小于 first（占位的空绑定）按 1 层，不让减法回绕。 */
   CHECK(pan_layer_range_count(5, 4) == 1, "empty range -> 1 layer");

   /* 开发板上 dwm 绑一个 1920×1080 的渲染目标（数组大小 1）：单层。 */
   CHECK(pan_layer_range_count(0, 0) == 1, "dwm single render target");

   /* 单层：一个描述符、一个 tiler 描述符。层数没设（0）时同样按 1 层。 */
   CHECK(pan_layer_fbd_count(0) == 1, "0 layers (unset) -> 1 FBD");
   CHECK(pan_layer_td_count(0) == 1, "0 layers (unset) -> 1 tiler descriptor");
}

/* 清除的层范围分段：层数超过一个批能绑的 256 层时，按顺序切成每段不超过 256 层的
 * 段，各段相接、不重叠、合起来正好是原范围；不超过 256 层时只有一段，起止层是
 * 传入的原值。 */
static void
test_layer_chunks(void)
{
   /* 256 层是上限本身，257 层是超出的第一个值。402、268、409 层是开发板实测：
    * OpenCL 一致性测试的 clFillImage 填充三维图像，图像尺寸 329×349×402、
    * 327×455×268、128×210×409（宽×高×深），三个尺寸都只填到前 256 层。455 取自
    * 第二个尺寸的高，当作深度再输入一遍。first 不为 0 的三项是清除只覆盖中间
    * 一段层的情形。 */
   static const struct {
      unsigned first;
      unsigned last;
      unsigned chunks;
      /* 各段的起止层，最多列 3 段 */
      struct pan_layer_range want[3];
   } cases[] = {
      {0, 0, 1, {{0, 0}}},
      {0, 255, 1, {{0, 255}}},
      {0, 256, 2, {{0, 255}, {256, 256}}},
      {0, 267, 2, {{0, 255}, {256, 267}}},
      {0, 401, 2, {{0, 255}, {256, 401}}},
      {0, 408, 2, {{0, 255}, {256, 408}}},
      {0, 454, 2, {{0, 255}, {256, 454}}},
      {0, 511, 2, {{0, 255}, {256, 511}}},
      {0, 512, 3, {{0, 255}, {256, 511}, {512, 512}}},
      {7, 262, 1, {{7, 262}}},
      {7, 263, 2, {{7, 262}, {263, 263}}},
      {100, 401, 2, {{100, 355}, {356, 401}}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const unsigned first = cases[i].first;
      const unsigned last = cases[i].last;
      const unsigned chunks = pan_layer_chunk_count(first, last);

      CHECK(chunks == cases[i].chunks, "layers [%u, %u]: %u chunks (want %u)",
            first, last, chunks, cases[i].chunks);

      /* 逐段核起止层，并核各段相接：下一段从上一段的末层加一开始。 */
      unsigned next = first;

      for (unsigned c = 0; c < chunks && c < ARRAY_SIZE(cases[i].want); c++) {
         const struct pan_layer_range r = pan_layer_chunk(first, last, c);

         CHECK(r.first_layer == cases[i].want[c].first_layer &&
                  r.last_layer == cases[i].want[c].last_layer,
               "layers [%u, %u]: chunk %u is [%u, %u] (want [%u, %u])", first,
               last, c, r.first_layer, r.last_layer,
               cases[i].want[c].first_layer, cases[i].want[c].last_layer);
         CHECK(r.first_layer == next,
               "layers [%u, %u]: chunk %u starts at %u (want %u)", first, last,
               c, r.first_layer, next);
         CHECK(pan_layer_range_count(r.first_layer, r.last_layer) <=
                  PAN_MAX_LAYERS,
               "layers [%u, %u]: chunk %u has %u layers (limit %u)", first,
               last, c, pan_layer_range_count(r.first_layer, r.last_layer),
               PAN_MAX_LAYERS);
         next = r.last_layer + 1;
      }

      CHECK(next == last + 1,
            "layers [%u, %u]: chunks end at layer %u (want %u)", first, last,
            next - 1, last);
   }

   /* last 小于 first 的占位范围：一段，起止层原样返回，不让减法回绕。 */
   const struct pan_layer_range empty = pan_layer_chunk(5, 4, 0);

   CHECK(pan_layer_chunk_count(5, 4) == 1, "empty range -> 1 chunk");
   CHECK(empty.first_layer == 5 && empty.last_layer == 4,
         "empty range is returned unchanged, got [%u, %u]", empty.first_layer,
         empty.last_layer);

   /* 2048 层：8 段，最后一段满 256 层。 */
   const struct pan_layer_range tail = pan_layer_chunk(0, 2047, 7);

   CHECK(pan_layer_chunk_count(0, 2047) == 8, "2048 layers -> 8 chunks");
   CHECK(tail.first_layer == 1792 && tail.last_layer == 2047,
         "2048 layers: last chunk is [%u, %u] (want [1792, 2047])",
         tail.first_layer, tail.last_layer);
}

int
main(void)
{
   test_slot_range();
   test_slot_count();
   test_index();
   test_shader_count();
   test_record_offset();
   test_sysval_load_range();
   test_fs_viewport_scissor_shape();
   test_record();
   test_count_after_update();
   test_single_viewport();
   test_multi_viewport_box();
   test_empty_box();
   test_depth_union();
   test_unset_slot();
   test_layer_count();
   test_layer_chunks();

   if (failures) {
      printf("pan_viewport_array: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_viewport_array: all passed\n");
   return 0;
}
