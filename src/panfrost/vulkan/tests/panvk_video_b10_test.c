/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 10 位紧凑面转换的算法单测（panvk_video_b10.c）。
 *
 * 1. 算法的 C 参照与 VideoB10State.h 的 b10Sample 对照：驱动里的参照按着色器的写法
 *    （一行 4 个样本一组、读组起点所在的 8 字节窗口、10 位源 4 个样本 5 字节左移 6、
 *    8 位源左移 8、行末不满一组只改要写的半字）拆包；同一份紧凑数据再经
 *    VideoB10State.h 的 b10UnpackPlane（逐样本 b10Sample）拆包，两边逐字节相同。
 *    宽取 1～9（行末 1、2、3 个样本与整组）、64、66、1920；10 位源的样本值取脚本
 *    第 7 节的 0、1、64、512、940、1023 与全 1，8 位源取 0、1、64、128、191、255 与
 *    全 1；目的平面预填非 0，行末不写的半字必须保持原样。
 * 2. 紧凑面一块的字节数：P010 解码布局的紧凑亮度加紧凑色度（VideoFormatLayout.h 的
 *    vfmtComputeLayout），另加 16 字节末尾余量、按 4096 取整（与公共层
 *    heap_compact_ref_bytes 的口径相同，末尾余量供着色器读最后一组）。
 * 3. 推常量布局：七个字段的偏移与结构字节数。
 * 4. 转换着色器本身：取驱动建管线时用的那一份 NIR（panvk_video_b10_build_shader），
 *    做三件事。
 *    a. 建出并通过 NIR 校验。nir_builder 在建指令时核对操作数位宽（例如移位量
 *       必须是 32 位），位宽不符时在这一步断言。
 *    b. 逐调用求值：把推常量、调用号与读到的内存字代成常量，经常量折叠与死分支
 *       消除后，剩下的 store_global 就是这个调用写的字。第 1 项的每个平面都按
 *       这一办法由着色器再转一遍，结果与 b10UnpackPlane 逐字节相同；行号或组号
 *       越出平面的调用不写任何字；读写的地址都落在两个平面之内。两个平面的模拟
 *       地址取在 4 GiB 以上，地址运算截成 32 位时读写会落在平面之外。
 *    c. 经离线设备（开发板的 GPU 参数）走驱动建计算管线时的同一对函数：运行时的
 *       vk_pipeline_shader_stage_to_nir 与驱动的预处理
 *       （panvk_per_arch(offline_stage_to_nir)），再由驱动的
 *       panvk_per_arch(compile_shader_variants) 编出 v10 二进制。已启用特性取
 *       全部关闭与物理设备支持的全部特性两组。
 *
 * 不碰开发板：第 1～3 项与第 4 项的 a、b 是纯计算，c 用离线设备。
 */
// 文档：VID-VKV-DEC

#define PANVK_VIDEO_DEVICE_IMPL 1

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关）；其它包含它的文件同样在包含处关掉这一条。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "compiler/glsl_types.h"
#include "panvk_offline.h"
#include "panvk_shader.h"
#include "panvk_video.h"
#include "panvk_video_gpu.h"

#include "rockchip/vcore/VideoB10State.h"
#include "rockchip/vcore/VideoFormatLayout.h"

#include "util/macros.h"
#include "util/ralloc.h"

/* 被单测的接口（与 panvk_video_b10.c 的同一份，两处必须同步修改）。 */
void
panvk_video_b10_unpack_plane(const uint8_t *src, uint64_t src_pitch,
                             uint32_t rows, uint32_t samples, uint32_t src_bits,
                             uint8_t *dst, uint64_t dst_pitch);

uint64_t
panvk_video_b10_surface_bytes(uint32_t width, uint32_t height);

void
panvk_video_b10_push_layout(uint32_t *offsets, uint32_t *bytes);

struct nir_shader *
panvk_video_b10_build_shader(void);

int
panvk_video_b10_prepare(void *session_ctx, uint32_t surface, uint64_t dst_luma,
                        uint64_t dst_chroma, uint32_t dst_stride,
                        uint32_t width, uint32_t height,
                        uint32_t *out_luma, uint32_t *out_chroma,
                        uint32_t *out_stride, uint32_t *out_aligned_height);

typedef int (*panvk_video_b10_block_create_fn)(
   struct panvk_device *device, uint64_t bytes,
   struct panvk_video_gpu_block **out_block, uint32_t *out_alloc,
   uint64_t *out_size, uint64_t *out_va);
typedef void (*panvk_video_b10_block_destroy_fn)(
   struct panvk_device *device, struct panvk_video_gpu_block **io_block,
   bool keep_va);

void
panvk_video_b10_test_block_hooks(panvk_video_b10_block_create_fn create,
                                 panvk_video_b10_block_destroy_fn destroy);

static int failures;

/* 转换着色器的 NIR：第 4 项的 a 建出，b 逐调用克隆后求值，c 交给编译入口。 */
static nir_shader *b10_shader;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* ------------------------------------------------------------------ */
/* 紧凑面的布局                                                        */
/* ------------------------------------------------------------------ */

/* P010 解码布局（与驱动、公共层同一组参数）。 */
static void
layout(uint32_t width, uint32_t height, struct VfmtLayout *out)
{
   memset(out, 0, sizeof *out);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), width, height, 1, 1, out);
}

/* ------------------------------------------------------------------ */
/* 用例 1：着色器的算法与 b10Sample 对照                                */
/* ------------------------------------------------------------------ */

/* 脚本第 7 节的六个 10 位取值与全 1。 */
static const uint32_t b10_values[] = { 0, 1, 64, 512, 940, 1023 };

/* 8 位源的取值：0、1、64、128、191、255 与全 1。 */
static const uint32_t b8_values[] = { 0, 1, 64, 128, 191, 255, 255 };

/* 把一个样本按紧凑 10 位写进一行（第 s 个样本占第 10s～10s+9 位，低位在前）。行在
 * 调用前已清零，按位或不会碰到别的样本的位。 */
static void
put10(uint8_t *row, uint32_t s, uint32_t value)
{
   const uint32_t bit = s * 10u;
   const uint32_t byte = bit >> 3;
   const uint32_t shift = bit & 7u;
   const uint32_t two = (value & 0x3FFu) << shift;

   row[byte] |= (uint8_t)(two & 0xFFu);
   row[byte + 1u] |= (uint8_t)((two >> 8) & 0xFFu);
}

/* ------------------------------------------------------------------ */
/* 着色器的逐调用求值                                                  */
/* ------------------------------------------------------------------ */

/* 两个平面在求值时的模拟设备地址。取在 4 GiB 以上：着色器的地址是 64 位，运算截成
 * 32 位时读写落在平面之外，记进 stray。 */
#define EVAL_SRC_BASE 0x0000000140000000ull
#define EVAL_DST_BASE 0x0000000180000000ull

/* 推常量块（与 panvk_video_b10.c 的 struct b10_push 同一布局，第 3 项核对偏移）。 */
struct eval_push {
   uint64_t src;
   uint64_t dst;
   uint32_t src_stride;
   uint32_t dst_stride;
   uint32_t samples;
   uint32_t rows;
   uint32_t src_bits;
   uint32_t pad;
};

/* 一个调用的求值环境：推常量、调用号与两个平面的内存。stray 是落在两个平面之外
 * 或形状不是"一个 32 位字"的读写次数；unresolved 是折叠之后仍不是常量的读写与
 * 没有消掉的分支数。 */
struct eval {
   struct eval_push push;
   uint32_t gid[3];
   const uint8_t *src;
   uint64_t src_bytes;
   uint8_t *dst;
   uint64_t dst_bytes;
   unsigned stray;
   unsigned unresolved;
   unsigned stores;
};

/* 地址 addr 起的一个 32 位字在哪个平面里：源平面只读，目的平面可读可写。 */
static uint8_t *
eval_word(struct eval *e, uint64_t addr, bool write)
{
   if (!write && addr >= EVAL_SRC_BASE &&
       addr - EVAL_SRC_BASE + 4u <= e->src_bytes)
      return (uint8_t *)e->src + (addr - EVAL_SRC_BASE);
   if (addr >= EVAL_DST_BASE && addr - EVAL_DST_BASE + 4u <= e->dst_bytes)
      return e->dst + (addr - EVAL_DST_BASE);
   e->stray++;
   return NULL;
}

/* 把推常量、调用号与地址已是常量的 load_global 换成常量。 */
static bool
eval_substitute(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct eval *e = (struct eval *)data;
   uint64_t value = 0;

   b->cursor = nir_before_instr(&intr->instr);
   switch (intr->intrinsic) {
   case nir_intrinsic_load_push_constant: {
      if (!nir_src_is_const(intr->src[0]))
         return false;

      const uint64_t offset =
         (uint64_t)nir_intrinsic_base(intr) + nir_src_as_uint(intr->src[0]);
      const unsigned bytes = intr->def.bit_size / 8u;

      if (intr->def.num_components != 1u ||
          offset + bytes > offsetof(struct eval_push, pad))
         e->stray++;
      else
         memcpy(&value, (const uint8_t *)&e->push + offset, bytes);
      nir_def_replace(&intr->def,
                      nir_imm_intN_t(b, value, intr->def.bit_size));
      return true;
   }
   case nir_intrinsic_load_global_invocation_id:
      nir_def_replace(&intr->def,
                      nir_imm_ivec3_intN(b, (int)e->gid[0], (int)e->gid[1],
                                         (int)e->gid[2], intr->def.bit_size));
      return true;
   case nir_intrinsic_load_global: {
      if (!nir_src_is_const(intr->src[0]))
         return false;

      const uint8_t *word =
         eval_word(e, nir_src_as_uint(intr->src[0]), false);

      if (intr->def.num_components != 1u || intr->def.bit_size != 32u) {
         e->stray++;
      } else if (word != NULL) {
         uint32_t v;

         memcpy(&v, word, sizeof v);
         value = v;
      }
      nir_def_replace(&intr->def,
                      nir_imm_intN_t(b, value, intr->def.bit_size));
      return true;
   }
   default:
      return false;
   }
}

/* 求一个调用：克隆着色器、代入常量并折叠到不再变化，再把剩下的 store_global 写进
 * 目的平面。一个调用里读目的平面的字都先于写它（读改写），因此读在折叠时做、写
 * 在最后做，结果与着色器的执行次序相同。 */
static void
eval_invocation(struct eval *e)
{
   /* 求值不经后端，只给 NIR 的通用步骤一份空的编译选项。 */
   static const nir_shader_compiler_options options = { 0 };
   nir_shader *s = nir_shader_clone(NULL, b10_shader);

   s->options = &options;
   for (unsigned round = 0; round < 16u; round++) {
      bool progress = nir_shader_intrinsics_pass(
         s, eval_substitute, nir_metadata_control_flow, e);

      NIR_PASS(progress, s, nir_opt_constant_folding);
      NIR_PASS(progress, s, nir_opt_dead_cf);
      NIR_PASS(progress, s, nir_opt_dce);
      if (!progress)
         break;
   }

   nir_foreach_function_impl(impl, s) {
      foreach_list_typed(nir_cf_node, node, node, &impl->body) {
         if (node->type != nir_cf_node_block)
            e->unresolved++;
      }
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_global) {
               e->unresolved++;
               continue;
            }
            if (!nir_src_is_const(intr->src[0]) ||
                !nir_src_is_const(intr->src[1])) {
               e->unresolved++;
               continue;
            }
            if (nir_src_num_components(intr->src[0]) != 1u ||
                nir_src_bit_size(intr->src[0]) != 32u) {
               e->stray++;
               continue;
            }

            uint8_t *word = eval_word(e, nir_src_as_uint(intr->src[1]), true);
            const uint32_t v = (uint32_t)nir_src_as_uint(intr->src[0]);

            if (word != NULL)
               memcpy(word, &v, sizeof v);
            e->stores++;
         }
      }
   }
   ralloc_free(s);
}

/* 由着色器把一个平面转一遍：x 维按派发的口径覆盖到 64 组的整数倍（最后一个工作组
 * 里越出本行的调用同样求值），另加一行越出平面的行号。越界的调用不得写任何字。 */
static void
eval_plane(const uint8_t *src, uint64_t src_bytes, uint64_t src_pitch,
           uint32_t rows, uint32_t samples, uint32_t src_bits, uint8_t *dst,
           uint64_t dst_bytes, uint64_t dst_pitch)
{
   const uint32_t groups = (samples + 3u) / 4u;
   /* 宽的平面只多求一组越界的调用，窄的平面求满一个工作组。 */
   const uint32_t groups_run =
      groups > 64u ? groups + 1u : ((groups + 63u) / 64u) * 64u;
   struct eval e;

   memset(&e, 0, sizeof e);
   e.push.src = EVAL_SRC_BASE;
   e.push.dst = EVAL_DST_BASE;
   e.push.src_stride = (uint32_t)src_pitch;
   e.push.dst_stride = (uint32_t)dst_pitch;
   e.push.samples = samples;
   e.push.rows = rows;
   e.push.src_bits = src_bits;
   e.src = src;
   e.src_bytes = src_bytes;
   e.dst = dst;
   e.dst_bytes = dst_bytes;

   for (uint32_t row = 0; row <= rows; row++) {
      for (uint32_t group = 0; group < groups_run; group++) {
         const unsigned before = e.stores;

         e.gid[0] = group;
         e.gid[1] = row;
         e.gid[2] = 0;
         eval_invocation(&e);
         if (row >= rows || group >= groups) {
            CHECK(e.stores == before,
                  "shader: invocation group %u row %u is outside the plane "
                  "(width %u rows %u srcBits %u) but writes %u word(s)", group,
                  row, samples, rows, src_bits, e.stores - before);
         } else {
            CHECK(e.stores != before,
                  "shader: invocation group %u row %u (width %u rows %u "
                  "srcBits %u) writes nothing", group, row, samples, rows,
                  src_bits);
         }
      }
   }
   CHECK(e.stray == 0u,
         "shader: %u read(s) or write(s) outside the two planes (width %u rows "
         "%u srcBits %u)", e.stray, samples, rows, src_bits);
   CHECK(e.unresolved == 0u,
         "shader: %u instruction(s) or branch(es) are not constant after "
         "folding (width %u rows %u srcBits %u)", e.unresolved, samples, rows,
         src_bits);
}

/* 运行一种位深、一个宽与几行：驱动参照、着色器与 b10UnpackPlane 逐字节相同。 */
static void
test_plane(uint32_t width, uint32_t rows, uint32_t src_bits)
{
   struct VfmtLayout surf;
   uint64_t pitch;
   uint64_t dst_pitch;
   uint8_t *src;
   uint8_t *dst_ref;
   uint8_t *dst_drv;
   uint8_t *dst_nir;
   uint64_t src_bytes;
   uint64_t dst_bytes;

   layout(width, rows, &surf);
   pitch = surf.compact_pitch;
   dst_pitch = surf.row_pitch;
   CHECK(pitch >= b10SourceRowBytes(width, src_bits),
         "compact pitch %" PRIu64 " of width %u/%u-bit is below %u bytes",
         pitch, width, src_bits, b10SourceRowBytes(width, src_bits));
   CHECK(dst_pitch >= (uint64_t)width * 2u,
         "P010 pitch %" PRIu64 " of width %u is below %u bytes", dst_pitch,
         width, width * 2u);

   src_bytes = pitch * (rows + 1u);
   dst_bytes = dst_pitch * rows;
   src = (uint8_t *)calloc(1, (size_t)src_bytes);
   dst_ref = (uint8_t *)malloc((size_t)dst_bytes);
   dst_drv = (uint8_t *)malloc((size_t)dst_bytes);
   dst_nir = (uint8_t *)malloc((size_t)dst_bytes);
   CHECK(src != NULL && dst_ref != NULL && dst_drv != NULL && dst_nir != NULL,
         "no host memory for width %u rows %u srcBits %u", width, rows,
         src_bits);
   if (src == NULL || dst_ref == NULL || dst_drv == NULL || dst_nir == NULL) {
      free(src);
      free(dst_ref);
      free(dst_drv);
      free(dst_nir);
      return;
   }

   for (uint32_t row = 0; row < rows; row++) {
      uint8_t *row_ptr = src + pitch * row;

      for (uint32_t s = 0; s < width; s++) {
         if (src_bits == 10u) {
            const uint32_t value =
               (s % 7u) == 6u ? 0x3FFu : b10_values[s % 7u];

            put10(row_ptr, s, value);
         } else {
            row_ptr[s] = (uint8_t)b8_values[s % 7u];
         }
      }
   }
   for (uint32_t y = 0; y < rows; y++) {
      for (uint64_t x = 0; x < dst_pitch; x++) {
         dst_ref[dst_pitch * y + x] = (uint8_t)(0x5Au + (uint8_t)(x & 0x3Fu));
         dst_drv[dst_pitch * y + x] = dst_ref[dst_pitch * y + x];
         dst_nir[dst_pitch * y + x] = dst_ref[dst_pitch * y + x];
      }
   }

   b10UnpackPlane(src, pitch, rows, width, src_bits, dst_ref, dst_pitch);
   panvk_video_b10_unpack_plane(src, pitch, rows, width, src_bits, dst_drv,
                                dst_pitch);

   bool differs = false;

   b10UnpackPlane(src, pitch, rows, width, src_bits, dst_ref, dst_pitch);
   panvk_video_b10_unpack_plane(src, pitch, rows, width, src_bits, dst_drv,
                                dst_pitch);

   /* 先核每个有效样本，再核行末之后那些不该被碰的字节（目的平面预填了非 0，行末
    * 不满一组时只改要写的半字）。 */
   for (uint32_t y = 0; y < rows && !differs; y++) {
      for (uint32_t s = 0; s < width; s++) {
         const uint64_t off = dst_pitch * y + (uint64_t)s * 2u;
         uint16_t want;
         uint16_t got;

         memcpy(&want, dst_ref + off, sizeof want);
         memcpy(&got, dst_drv + off, sizeof got);
         if (want != got) {
            CHECK(false,
                  "sample %u of row %u (width %u rows %u srcBits %u): want "
                  "0x%04X got 0x%04X", s, y, width, rows, src_bits,
                  (unsigned)want, (unsigned)got);
            differs = true;
            break;
         }
      }
   }
   if (!differs) {
      for (uint32_t y = 0; y < rows; y++) {
         const uint64_t tail = dst_pitch * y + (uint64_t)width * 2u;

         if (tail < dst_pitch * (y + 1u)) {
            CHECK(memcmp(dst_ref + tail, dst_drv + tail,
                         (size_t)(dst_pitch * (y + 1u) - tail)) == 0,
                  "the bytes after the last sample of row %u (width %u rows "
                  "%u srcBits %u) differ", y, width, rows, src_bits);
            break;
         }
      }
   }

   /* 着色器把同一个平面再转一遍：整块与 b10UnpackPlane 的结果相同（有效样本与
    * 行末之后不该被碰的字节一并核对）。没有建出着色器时第 4 项的 a 已经报过。 */
   if (b10_shader != NULL) {
      eval_plane(src, src_bytes, pitch, rows, width, src_bits, dst_nir,
                 dst_bytes, dst_pitch);
      for (uint64_t off = 0; off < dst_bytes; off++) {
         if (dst_nir[off] != dst_ref[off]) {
            CHECK(false,
                  "shader: byte %" PRIu64 " of row %" PRIu64 " (width %u rows "
                  "%u srcBits %u): want 0x%02X got 0x%02X", off % dst_pitch,
                  off / dst_pitch, width, rows, src_bits,
                  (unsigned)dst_ref[off], (unsigned)dst_nir[off]);
            break;
         }
      }
   }

   free(src);
   free(dst_ref);
   free(dst_drv);
   free(dst_nir);
}

static void
test_algorithm(void)
{
   static const uint32_t widths[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 64, 66, 1920 };

   for (unsigned i = 0; i < ARRAY_SIZE(widths); i++) {
      test_plane(widths[i], 4u, 10u);
      test_plane(widths[i], 4u, 8u);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 2：紧凑面一块的字节数                                          */
/* ------------------------------------------------------------------ */

static void
test_surface_bytes(void)
{
   static const struct {
      uint32_t width, height;
   } cases[] = {
      { 66, 66 }, { 64, 64 }, { 320, 240 }, { 409, 64 }, { 1920, 1080 },
      { 1920, 1088 }, { 3840, 2160 }, { 7680, 4320 },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct VfmtLayout surf;
      uint64_t want;

      layout(cases[i].width, cases[i].height, &surf);
      CHECK(surf.compact_pitch != 0u && surf.aligned_height != 0u,
            "P010 layout of %ux%u has no compact area", cases[i].width,
            cases[i].height);
      want = surf.compact_pitch * surf.aligned_height +
             surf.compact_pitch * (uint64_t)(surf.aligned_height / 2u);
      want = vfmtAlignUp(want + 16u, 4096);
      CHECK(panvk_video_b10_surface_bytes(cases[i].width, cases[i].height) ==
               want,
            "compact surface of %ux%u is %" PRIu64 ", want %" PRIu64,
            cases[i].width, cases[i].height,
            panvk_video_b10_surface_bytes(cases[i].width, cases[i].height),
            want);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 2b：帧实际尺寸几何与同槽先小后大重建                            */
/* ------------------------------------------------------------------ */

static struct {
   uint64_t bytes[4];
   uint64_t destroyed_bytes[4];
   uint32_t created;
   uint32_t destroyed;
} fake_surface;

static int
fake_block_create(struct panvk_device *device, uint64_t bytes,
                  struct panvk_video_gpu_block **out_block,
                  uint32_t *out_alloc, uint64_t *out_size, uint64_t *out_va)
{
   struct panvk_video_gpu_block *block;

   (void)device;
   if (fake_surface.created >= ARRAY_SIZE(fake_surface.bytes))
      return -1;
   block = calloc(1, sizeof(*block));
   if (block == NULL)
      return -1;
   block->size = bytes;
   block->va = 0x10000000ull + (uint64_t)fake_surface.created * 0x1000000ull;
   block->alloc = fake_surface.created + 1u;
   fake_surface.bytes[fake_surface.created++] = bytes;
   *out_block = block;
   if (out_alloc != NULL)
      *out_alloc = block->alloc;
   if (out_size != NULL)
      *out_size = block->size;
   if (out_va != NULL)
      *out_va = block->va;
   return 0;
}

static void
fake_block_destroy(struct panvk_device *device,
                   struct panvk_video_gpu_block **io_block, bool keep_va)
{
   (void)device;
   (void)keep_va;
   if (io_block == NULL || *io_block == NULL)
      return;
   if (fake_surface.destroyed < ARRAY_SIZE(fake_surface.destroyed_bytes))
      fake_surface.destroyed_bytes[fake_surface.destroyed] = (*io_block)->size;
   fake_surface.destroyed++;
   free(*io_block);
   *io_block = NULL;
}

static void
test_prepare_extent_and_rebuild(void)
{
   struct panvk_video_session session;
   struct panvk_video_gpu_block *compact[PANVK_VIDEO_SURFACE_COUNT];
   struct VfmtLayout surf;
   uint64_t pitch_small = 0;
   uint32_t aligned_small = 0;
   uint32_t luma = 0, chroma = 0, stride = 0, aligned = 0;
   uint32_t luma2 = 0, chroma2 = 0, stride2 = 0, aligned2 = 0;
   uint32_t luma3 = 0, chroma3 = 0, stride3 = 0, aligned3 = 0;
   const uint64_t small_bytes = panvk_video_b10_surface_bytes(416u, 240u);
   const uint64_t big_bytes = panvk_video_b10_surface_bytes(1920u, 1080u);
   const uint64_t full_bytes = panvk_video_b10_surface_bytes(8192u, 4352u);

   memset(&session, 0, sizeof(session));
   memset(compact, 0, sizeof(compact));
   memset(&fake_surface, 0, sizeof(fake_surface));
   session.width = 8192u;
   session.height = 4352u;
   session.video = (struct panvk_video_device *)(uintptr_t)1;
   session.compact = compact;
   panvk_video_b10_test_block_hooks(fake_block_create, fake_block_destroy);

   layout(416u, 240u, &surf);
   pitch_small = surf.compact_pitch;
   aligned_small = surf.aligned_height;

   /* 会话 maxCodedExtent 是 8192×4352，但本帧输出图只有 416×240：几何按帧实际
    * 尺寸取，紧凑面也只分配小图那一份（不是 63.75 MiB/槽）。 */
   CHECK(panvk_video_b10_prepare(&session, 0u, 0x11000000ull, 0x12000000ull,
                                 512u, 416u, 240u, &luma, &chroma, &stride,
                                 &aligned) == 0,
         "prepare 416x240 on an 8192x4352 session failed");
   CHECK(stride == (uint32_t)pitch_small,
         "compact stride is %u, want small-image pitch %u", stride,
         (unsigned)pitch_small);
   CHECK(aligned == aligned_small,
         "compact aligned height is %u, want small-image aligned %u", aligned,
         aligned_small);
   CHECK(luma == 0x10000000u, "compact luma is 0x%x", luma);
   CHECK(chroma == luma + (uint32_t)(pitch_small * aligned_small),
         "compact chroma is 0x%x, want luma + pitch * aligned", chroma);
   CHECK(fake_surface.created == 1u, "%u blocks created, want 1",
         fake_surface.created);
   CHECK(fake_surface.bytes[0] == small_bytes,
         "allocated compact bytes %" PRIu64 ", want small %" PRIu64
         " (not full-frame %" PRIu64 ")",
         fake_surface.bytes[0], small_bytes, full_bytes);
   CHECK(fake_surface.bytes[0] != full_bytes,
         "compact surface was allocated for the session maxCodedExtent");

   /* 同槽先小后大：1920×1080 装不下时先拆旧的再按新字节数重建。 */
   CHECK(panvk_video_b10_prepare(&session, 0u, 0x11000000ull, 0x12000000ull,
                                 512u, 1920u, 1080u, &luma2, &chroma2, &stride2,
                                 &aligned2) == 0,
         "prepare 1920x1080 in the same slot failed");
   layout(1920u, 1080u, &surf);
   CHECK(fake_surface.destroyed == 1u,
         "%u blocks destroyed on growth, want 1", fake_surface.destroyed);
   CHECK(fake_surface.destroyed_bytes[0] == small_bytes,
         "destroyed bytes %" PRIu64 ", want small %" PRIu64,
         fake_surface.destroyed_bytes[0], small_bytes);
   CHECK(fake_surface.created == 2u, "%u blocks created, want 2",
         fake_surface.created);
   CHECK(fake_surface.bytes[1] == big_bytes,
         "rebuilt compact bytes %" PRIu64 ", want %" PRIu64,
         fake_surface.bytes[1], big_bytes);
   CHECK(stride2 == (uint32_t)surf.compact_pitch && aligned2 == surf.aligned_height,
         "1920x1080 compact geometry %ux%u mismatch", stride2, aligned2);
   CHECK(luma2 == 0x11000000u && chroma2 != chroma,
         "rebuilt compact addresses did not move to the new block");
   CHECK(compact[0] != NULL && compact[0]->size == big_bytes,
         "slot block size %" PRIu64 ", want %" PRIu64,
         compact[0] != NULL ? compact[0]->size : 0u, big_bytes);

   /* 同一槽再来一张更小的帧：已有的块装得下，不拆不建。 */
   CHECK(panvk_video_b10_prepare(&session, 0u, 0x11000000ull, 0x12000000ull,
                                 512u, 1280u, 720u, &luma3, &chroma3, &stride3,
                                 &aligned3) == 0,
         "prepare 1280x720 in the same slot failed");
   layout(1280u, 720u, &surf);
   CHECK(fake_surface.created == 2u && fake_surface.destroyed == 1u,
         "smaller frame rebuilt the slot (%u created, %u destroyed)",
         fake_surface.created, fake_surface.destroyed);
   CHECK(luma3 == luma2, "smaller frame moved the slot block");
   CHECK(stride3 == (uint32_t)surf.compact_pitch && aligned3 == surf.aligned_height,
         "1280x720 compact geometry %ux%u mismatch", stride3, aligned3);

   panvk_video_b10_test_block_hooks(NULL, NULL);
   fake_block_destroy(NULL, &compact[0], false);
}

/* ------------------------------------------------------------------ */
/* 用例 3：推常量的布局                                                */
/* ------------------------------------------------------------------ */

static void
test_push_layout(void)
{
   /* 字段次序：src、dst、src_stride、dst_stride、samples、rows、src_bits。 */
   static const uint32_t want[] = { 0, 8, 16, 20, 24, 28, 32 };
   uint32_t offsets[7] = { 0 };
   uint32_t bytes = 0;

   panvk_video_b10_push_layout(offsets, &bytes);
   CHECK(bytes == 40u, "push constant block is %u bytes, want 40", bytes);
   for (unsigned i = 0; i < ARRAY_SIZE(want); i++)
      CHECK(offsets[i] == want[i],
            "push constant field %u is at %u, want %u", i, offsets[i], want[i]);
}

/* ------------------------------------------------------------------ */
/* 用例 4：转换着色器的建出、校验与编译                                */
/* ------------------------------------------------------------------ */

/* 建出着色器并校验。位宽不符的指令在 nir_builder 里断言，进程在这里结束。 */
static void
test_shader_build(void)
{
   printf("pass shader build\n");
   fflush(stdout);

   b10_shader = panvk_video_b10_build_shader();
   CHECK(b10_shader != NULL, "shader: the convert shader is not built");
   if (b10_shader == NULL)
      return;
   nir_validate_shader(b10_shader, "after building the b10 convert shader");
   CHECK(b10_shader->info.stage == MESA_SHADER_COMPUTE &&
            b10_shader->info.workgroup_size[0] == 64u &&
            b10_shader->info.workgroup_size[1] == 1u &&
            b10_shader->info.workgroup_size[2] == 1u,
         "shader: stage %d workgroup %ux%ux%u, want compute 64x1x1",
         (int)b10_shader->info.stage, b10_shader->info.workgroup_size[0],
         b10_shader->info.workgroup_size[1],
         b10_shader->info.workgroup_size[2]);
}

/* 在离线设备的当前特性组合下，按 vk_meta 建计算管线的做法把着色器交给运行时与
 * 驱动的编译入口。 */
static void
compile_with(struct panvk_offline *offline, const char *set_name)
{
   VkPipelineShaderStageNirCreateInfoMESA nir_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
      .nir = b10_shader,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = &nir_info,
      .stage = VK_SHADER_STAGE_COMPUTE_BIT,
      .pName = "main",
   };
   struct vk_pipeline_robustness_state rs;
   struct panvk_shader *shader = NULL;
   nir_shader *nir = NULL;

   printf("pass shader compile (%s)\n", set_name);
   fflush(stdout);

   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      offline, &stage_info, NULL, &rs, NULL, NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL,
         "shader: %s: stage to nir returned VkResult %d", set_name,
         (int)result);
   if (result != VK_SUCCESS || nir == NULL)
      return;

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = nir,
      .robustness = &rs,
   };
   result = panvk_per_arch(compile_shader_variants)(
      &offline->dev, &info, NULL, NULL, NULL,
      &offline->dev.vk.enabled_features,
      false /* 计算着色器没有多边形模式 */, &offline->dev.vk.alloc, &shader);
   ralloc_free(nir);
   CHECK(result == VK_SUCCESS && shader != NULL,
         "shader: %s: compile returned VkResult %d", set_name, (int)result);
   if (shader != NULL) {
      /* 离线设备没有设备内存，着色器只占主机内存；销毁只释放主机内存。 */
      shader->vk.ops->destroy(&offline->dev.vk, &shader->vk,
                              &offline->dev.vk.alloc);
   }
}

static void
test_shader_compile(void)
{
   struct panvk_offline *offline;
   char err[256] = "";

   if (b10_shader == NULL)
      return;

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      CHECK(false, "shader: the offline device is not built: %s", err);
      free(offline);
      return;
   }

   memset(&offline->dev.vk.enabled_features, 0,
          sizeof(offline->dev.vk.enabled_features));
   compile_with(offline, "all features off");
   offline->dev.vk.enabled_features = offline->pdev.vk.supported_features;
   compile_with(offline, "all supported features");

   free(offline);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   /* 先建着色器：第 1 项的每个平面要由它再转一遍。 */
   test_shader_build();
   test_algorithm();
   test_surface_bytes();
   test_prepare_extent_and_rebuild();
   test_push_layout();
   test_shader_compile();

   ralloc_free(b10_shader);
   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("%d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_video_b10: all checks passed\n");
   return 0;
}
