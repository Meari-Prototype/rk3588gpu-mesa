/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 裁剪与剔除距离的单测。
 *
 * Mali 没有裁剪平面，"小于 0 就丢弃"的判断由片元着色器做；剔除距离照 Asahi 用插值
 * 量。核对六件事：
 *   1. 固定槽掩码与槽号：打开 shaderClipDistance 时 CLIP_DIST0/1、打开
 *      shaderCullDistance 时 CULL_DIST0/1 与两个剔除插值量槽排进固定槽，槽号与
 *      编译器 bi_varying_base_bytes 的算式一致（panvk_viewport_array.h 的镜像函数
 *      核对）；CULL_DIST0/1 不进掩码时与 VAR0 同偏移，这是要挡掉的情形。不打开时
 *      不加位。
 *   2. 顶点阶段：真实 gather→merge→PanVK 次序把紧凑数组换成两组独立 vec4 槽，
 *      裁剪距离照旧按 CLIP_DIST0 起的连续槽写；剔除距离的原值写在 CULL_DIST0/1，
 *      panvk_nir_lower_vs_cull_distances 另把"距离 ≥ 0 ? 1 : 0"的插值量写进
 *      PANVK_CULL_INSIDE_SLOT0/1。没有距离数组的顶点着色器 NIR 逐字不变。
 *      网格阶段的输出是逐顶点的数组（外层下标是顶点号），同一套两步也要作用在网格上：
 *      两组 vec4 槽与插值量槽各按顶点各一条写，裁剪槽不掺剔除值。
 *   3. 片元着色器：打开能力时按各自的 sysval 个数加两组判断——裁剪距离"插值后小于 0
 *      就丢弃"，剔除距离"插值量在像素内三个点上都为 0 就丢弃"，不用屏幕空间导数，
 *      加了判断的片元着色器不因此要求辅助线程；每个距离各配一道
 *      "距离序号小于个数"的门槛；新加的四个输入分到的驱动位置与槽号一致（csf 发描述
 *      符时按下标取条目）；剔除的两个输入在插值量槽上，不碰应用读原值的
 *      CULL_DIST0/1。
 *   4. 个数与能力的取值编一遍：个数 0（没声明）、1、4、5、7、8（规范上限）；能力取
 *      只开裁剪、只开剔除、两个都开三组组合；剔除距离个数按用例要求取 0、1、8，
 *      另加"裁剪加剔除合计 8 个"的组合。
 *   5. 能力不打开时驱动不调这些降低，编出的二进制与能力关闭时的基线逐字节
 *      相同（基线是能力关闭时的次序，与当前驱动路径的镜像比）。
 *   6. cull-only8、clip8、4+4、5+3 都走真实 gather→merge→PanVK；GS 输入是合法
 *      二维 vec4，FS 应用的 compact/动态下标读取分到 CULL 槽、读的是原值且插值方式
 *      不被驱动改动，驱动注入对 compact 或 vec4 数组都按元素读取。
 */
// 文档：VK-RAST-CLIP

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/shader_enums.h"
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"

#include "panvk_clip_cull.h"
#include "panvk_viewport_array.h"

#include "mesh_shaders/mesh_clip_cull_spv.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700） */
#define GPU_ARCH 10u

/* 同一个 GPU_ID 的整数形式，按 v10 编路径与型号表时用（同 panvk_viewport_array_test.c） */
#define BOARD_GPU_ID 0xa8670005u

/* 驱动填 panvk_fs_clip_cull_layout 的来源（panvk_vX_shader.c）：sysval_base 取
 * SYSVALS_PUSH_CONST_BASE，两个 count_offset 取图形 sysval 结构体里的 offsetof。单测
 * 不链 panvk_shader.h（要 vulkan 运行时的一组头），偏移当标签用：驱动按结构体的
 * offsetof 填，这里取两个 8 字节对齐的值，核对降出来的推常量读取用的偏移与传进去的
 * 一致。
 */
#define TEST_SYSVAL_BASE       128u
#define TEST_CLIP_COUNT_OFFSET 0x130u
#define TEST_CULL_COUNT_OFFSET 0x138u

static const struct panvk_fs_clip_cull_layout layout = {
   .sysval_base = TEST_SYSVAL_BASE,
   .clip_count_offset = TEST_CLIP_COUNT_OFFSET,
   .cull_count_offset = TEST_CULL_COUNT_OFFSET,
};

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

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

static unsigned
count_intrinsics(nir_shader *nir, nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            if (nir_instr_as_intrinsic(instr)->intrinsic == op)
               count++;
         }
      }
   }

   return count;
}

static unsigned
count_alu_op(nir_shader *nir, nir_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;
            if (nir_instr_as_alu(instr)->op == op)
               count++;
         }
      }
   }

   return count;
}

/* 防御旧 bug：nir_load_var 整个数组会生成直接引用变量的 load_deref。合法的数组
 * 读取必须先有 array deref，再加载一个元素。 */
static unsigned
count_whole_array_loads(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_deref)
               continue;

            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
            if (deref != NULL && deref->deref_type == nir_deref_type_var &&
                glsl_type_is_array(deref->type))
               count++;
         }
      }
   }

   return count;
}

/* sysval 推常量读取的条数（offset 指明读的是哪个个数），顺带记下第一个的位宽 */
static unsigned
count_sysval_load(nir_shader *nir, uint32_t offset, unsigned *bit_size)
{
   unsigned count = 0;

   if (bit_size != NULL)
      *bit_size = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_push_constant)
               continue;
            if (nir_intrinsic_base(intr) != layout.sysval_base)
               continue;
            if (!nir_src_is_const(intr->src[0]) ||
                nir_src_as_uint(intr->src[0]) != offset)
               continue;

            count++;
            if (bit_size != NULL && *bit_size == 0)
               *bit_size = intr->def.bit_size;
         }
      }
   }

   return count;
}

/* 这个值是不是"距离个数"那条 sysval 读取（裁剪或剔除的都算） */
static bool
def_is_count_load(nir_def *def)
{
   nir_instr *instr = nir_def_instr(def);

   if (instr == NULL || instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;
   if (nir_intrinsic_base(intr) != layout.sysval_base)
      return false;

   if (!nir_src_is_const(intr->src[0]))
      return false;

   const uint32_t offset = nir_src_as_uint(intr->src[0]);

   return offset == layout.clip_count_offset ||
          offset == layout.cull_count_offset;
}

struct alu_stats {
   /* 裁剪距离的比较：flt(x, 0.0) */
   unsigned flt_with_zero;
   /* 剔除距离的比较：feq(x, 0.0)（三个求值点各一条，一组 8 个距离共 24 条） */
   unsigned feq_with_zero;
   /* 屏幕空间导数：本仓库的 NIR 里是 ddx/ddy 两条内建指令。剔除判断不能用 */
   unsigned fddx, fddy;
   /* 按偏移求值的读取：降 I/O 之前是 interp_deref_at_offset，之后是
    * load_barycentric_at_offset。剔除判断每个 vec4 槽两次 */
   unsigned at_offset;
   /* 距离序号小于个数的比较：ult(imm, count) */
   unsigned ult_with_count;
};

static void
collect_alu_stats(nir_shader *nir, struct alu_stats *stats)
{
   memset(stats, 0, sizeof(*stats));

   stats->fddx = count_intrinsics(nir, nir_intrinsic_ddx);
   stats->fddy = count_intrinsics(nir, nir_intrinsic_ddy);
   stats->at_offset =
      count_intrinsics(nir, nir_intrinsic_interp_deref_at_offset) +
      count_intrinsics(nir, nir_intrinsic_load_barycentric_at_offset);

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            switch (alu->op) {
            case nir_op_flt:
               if (nir_src_is_const(alu->src[1].src) &&
                   nir_src_as_float(alu->src[1].src) == 0.0f)
                  stats->flt_with_zero++;
               break;
            case nir_op_feq:
               if (nir_src_is_const(alu->src[1].src) &&
                   nir_src_as_float(alu->src[1].src) == 0.0f)
                  stats->feq_with_zero++;
               break;
            case nir_op_ult:
               if (nir_src_is_const(alu->src[0].src) &&
                   def_is_count_load(alu->src[1].src.ssa))
                  stats->ult_with_count++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 丢弃指令是哪一条。panfrost 的选项把 discard 当 demote（同
 * panvk_viewport_array_test.c），选项关掉时是 terminate_if。两条都算"有丢弃"。 */
static unsigned
count_fs_discards(nir_shader *nir)
{
   return count_intrinsics(nir, nir_intrinsic_demote_if) +
          count_intrinsics(nir, nir_intrinsic_terminate_if);
}

/* 打印文本里有没有丢弃指令 */
static unsigned
count_fs_discards_from_text(const char *text)
{
   return (strstr(text, nir_intrinsic_infos[nir_intrinsic_demote_if].name) !=
           NULL) +
          (strstr(text,
                  nir_intrinsic_infos[nir_intrinsic_terminate_if].name) !=
           NULL);
}

/* 丢弃指令有几条在 if 里（运行时开关） */
static unsigned
count_discards_in_if(nir_shader *nir)
{
   unsigned in_if = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
            if (op != nir_intrinsic_demote_if &&
                op != nir_intrinsic_terminate_if)
               continue;

            for (nir_cf_node *node = &block->cf_node; node != NULL;
                 node = node->parent) {
               if (node->type == nir_cf_node_if) {
                  in_if++;
                  break;
               }
            }
         }
      }
   }

   return in_if;
}

/* ===================== 用例 1：固定槽掩码与槽号 ===================== */

/* 槽号算式的镜像核对。编译器 bi_varying_base_bytes 的算式（bifrost_compile.c）
 * 是：特殊槽 16 × popcount(掩码里排在它前面的特殊槽)；一般槽
 * 16 × (popcount(掩码) + 槽号 - VARYING_SLOT_VAR0)。这里逐项手算一遍与驱动镜像函数
 * 比，一处改了另一处没改时这条用例报错。 */
static uint32_t
compiler_slot_bytes(gl_varying_slot location, uint32_t mask)
{
   if (location >= VARYING_SLOT_VAR0)
      return 16u * (util_bitcount(mask) +
                    (uint32_t)(location - VARYING_SLOT_VAR0));

   return 16u * util_bitcount(mask & BITFIELD_MASK(location));
}

static void
test_mask_and_slots(void)
{
   CHECK(panvk_clip_cull_fixed_varying_mask(false, false) == 0,
         "with both features off the mask must not reserve slots");
   CHECK(panvk_clip_cull_fixed_varying_mask(true, false) ==
            (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1),
         "with the clip feature on the mask must reserve both clip vec4 slots");
   CHECK(panvk_clip_cull_fixed_varying_mask(false, true) ==
            (VARYING_BIT_CULL_DIST0 | VARYING_BIT_CULL_DIST1 |
             VARYING_BIT_BOUNDING_BOX0 | VARYING_BIT_BOUNDING_BOX1),
         "with the cull feature on the mask must reserve both cull vec4 slots "
         "and both inside-quantity slots");
   CHECK(panvk_clip_cull_fixed_varying_mask(true, true) ==
            (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1 |
             VARYING_BIT_CULL_DIST0 | VARYING_BIT_CULL_DIST1 |
             VARYING_BIT_BOUNDING_BOX0 | VARYING_BIT_BOUNDING_BOX1),
         "with both features on the mask must reserve all six vec4 slots");
   CHECK(PANVK_CULL_INSIDE_SLOT0 == VARYING_SLOT_BOUNDING_BOX0 &&
            PANVK_CULL_INSIDE_SLOT1 == VARYING_SLOT_BOUNDING_BOX1,
         "the inside quantities must use slots 28 and 29 (CULL_PRIMITIVE)");

   /* 各槽的字节偏移。特殊槽按槽号从小到大排：CLIP_DIST0（槽号 17）、CLIP_DIST1（18）、
    * CULL_DIST0（19）、CULL_DIST1（20）都在视口号（23）之前，两个插值量槽（28、29）
    * 在视口号之后，全都在 VAR0（32）之前。
    *
    * "只开裁剪"一行里 CULL_DIST0/1 那两格记的是算式给出的偏移（与 VAR0 同为 32 字节，
    * 正是这条用例要挡掉的同偏移），那一行驱动不会为剔除距离建输入，这两格只是把公式钉住；
    * "只开剔除"一行的 CLIP_DIST0/1 两格同理。
    */
   const struct {
      const char *name;
      bool multi_viewport, clip, cull;
      uint32_t d0, d1, c0, c1, vp, i0, i1, var0;
   } cases[] = {
      {"both off", false, false, false, 0, 0, 0, 0, 0, 0, 0, 0},
      {"multi viewport only", true, false, false, 0, 0, 0, 0, 0, 16, 16, 16},
      {"clip only", false, true, false, 0, 16, 32, 32, 0, 32, 32, 32},
      {"cull only", false, false, true, 0, 0, 0, 16, 0, 32, 48, 64},
      {"multi viewport and clip", true, true, false, 0, 16, 32, 32, 32, 48, 48,
       48},
      {"multi viewport and cull", true, false, true, 0, 0, 0, 16, 32, 48, 64,
       80},
      {"clip and cull", false, true, true, 0, 16, 32, 48, 0, 64, 80, 96},
      {"all on", true, true, true, 0, 16, 32, 48, 64, 80, 96, 112},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const uint32_t mask = panvk_fixed_varying_mask(cases[i].multi_viewport) |
                            panvk_clip_cull_fixed_varying_mask(cases[i].clip,
                                                               cases[i].cull);
      char what[96];

      snprintf(what, sizeof(what), "%s", cases[i].name);

      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CLIP_DIST0, mask) ==
               cases[i].d0,
            "%s: CLIP_DIST0 must be at byte offset %" PRIu32 ", got %" PRIu32,
            what, cases[i].d0,
            panvk_varying_byte_offset(VARYING_SLOT_CLIP_DIST0, mask));
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CLIP_DIST1, mask) ==
               cases[i].d1,
            "%s: CLIP_DIST1 must be at byte offset %" PRIu32 ", got %" PRIu32,
            what, cases[i].d1,
            panvk_varying_byte_offset(VARYING_SLOT_CLIP_DIST1, mask));
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CULL_DIST0, mask) ==
               cases[i].c0,
            "%s: CULL_DIST0 must be at byte offset %" PRIu32 ", got %" PRIu32,
            what, cases[i].c0,
            panvk_varying_byte_offset(VARYING_SLOT_CULL_DIST0, mask));
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CULL_DIST1, mask) ==
               cases[i].c1,
            "%s: CULL_DIST1 must be at byte offset %" PRIu32 ", got %" PRIu32,
            what, cases[i].c1,
            panvk_varying_byte_offset(VARYING_SLOT_CULL_DIST1, mask));
      CHECK(panvk_varying_byte_offset(PANVK_CULL_INSIDE_SLOT0, mask) ==
               cases[i].i0,
            "%s: inside slot 0 must be at byte offset %" PRIu32 ", got %" PRIu32,
            what, cases[i].i0,
            panvk_varying_byte_offset(PANVK_CULL_INSIDE_SLOT0, mask));
      CHECK(panvk_varying_byte_offset(PANVK_CULL_INSIDE_SLOT1, mask) ==
               cases[i].i1,
            "%s: inside slot 1 must be at byte offset %" PRIu32 ", got %" PRIu32,
            what, cases[i].i1,
            panvk_varying_byte_offset(PANVK_CULL_INSIDE_SLOT1, mask));
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_VAR0, mask) ==
               cases[i].var0,
            "%s: VAR0 must be at byte offset %" PRIu32 ", got %" PRIu32, what,
            cases[i].var0,
            panvk_varying_byte_offset(VARYING_SLOT_VAR0, mask));
      CHECK(panvk_varying_byte_offset(PANVK_CULL_INSIDE_SLOT0, mask) ==
               compiler_slot_bytes(PANVK_CULL_INSIDE_SLOT0, mask) &&
               panvk_varying_byte_offset(PANVK_CULL_INSIDE_SLOT1, mask) ==
                  compiler_slot_bytes(PANVK_CULL_INSIDE_SLOT1, mask),
            "%s: the inside slot offsets must match the compiler formula", what);

      /* 镜像核对：编译器算式逐项手算与驱动镜像函数比 */
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CLIP_DIST0, mask) ==
               compiler_slot_bytes(VARYING_SLOT_CLIP_DIST0, mask),
            "%s: the CLIP_DIST0 offset must match the compiler formula", what);
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CLIP_DIST1, mask) ==
               compiler_slot_bytes(VARYING_SLOT_CLIP_DIST1, mask),
            "%s: the CLIP_DIST1 offset must match the compiler formula", what);
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CULL_DIST0, mask) ==
               compiler_slot_bytes(VARYING_SLOT_CULL_DIST0, mask),
            "%s: the CULL_DIST0 offset must match the compiler formula", what);
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_CULL_DIST1, mask) ==
               compiler_slot_bytes(VARYING_SLOT_CULL_DIST1, mask),
            "%s: the CULL_DIST1 offset must match the compiler formula", what);
      CHECK(panvk_varying_byte_offset(VARYING_SLOT_VAR0, mask) ==
               compiler_slot_bytes(VARYING_SLOT_VAR0, mask),
            "%s: the VAR0 offset must match the compiler formula", what);

      if (cases[i].multi_viewport) {
         CHECK(panvk_varying_byte_offset(VARYING_SLOT_VIEWPORT, mask) ==
                  cases[i].vp,
               "%s: the viewport index must stay in fixed slot %u, got %" PRIu32,
               what, cases[i].vp / 16,
               panvk_varying_byte_offset(VARYING_SLOT_VIEWPORT, mask));
      }
   }
}

/* ===================== 用例 2：顶点阶段的紧凑数组换 vec4 槽 ===================== */

/* 建一个顶点着色器：写 gl_Position，按 clip_n 与 cull_n 声明并写两个紧凑数组
 * （SPIR-V 送进来的形状）。两者都为 0 时不声明，是"没写距离"的程序。
 * 裁剪距离写 0.5*i（都非负），剔除距离写一正一负，插值量的期望值就已知。 */
static nir_shader *
build_vs(unsigned clip_n, unsigned cull_n)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk clip cull vs");
   nir_shader *nir = b.shader;

   nir->info.outputs_written |= VARYING_BIT_POS;
   /* SPIR-V 送进来的程序，info 里的两个距离个数已由翻译填好；驱动侧的剔除降低按
    * 它判断，单测这里照实给。 */
   nir->info.clip_distance_array_size = clip_n;
   nir->info.cull_distance_array_size = cull_n;

   nir_variable *pos = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;
   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.5f, -0.25f, 0.75f, 1.0f), 0xf);

   if (clip_n > 0) {
      nir_variable *clip =
         nir_variable_create(nir, nir_var_shader_out,
                             glsl_array_type(glsl_float_type(), clip_n, 0),
                             "gl_ClipDistance");
      clip->data.location = VARYING_SLOT_CLIP_DIST0;
      clip->data.compact = true;
      nir->info.outputs_written |=
         BITFIELD64_RANGE(VARYING_SLOT_CLIP_DIST0, (clip_n + 3) / 4);

      /* SPIR-V 送进来的写法：逐元素经 deref 写 */
      for (unsigned i = 0; i < clip_n; i++) {
         nir_deref_instr *deref = nir_build_deref_var(&b, clip);
         deref = nir_build_deref_array_imm(&b, deref, i);
         nir_store_deref(&b, deref, nir_imm_float(&b, 0.5f * (float)i), 0x1);
      }
   }

   if (cull_n > 0) {
      nir_variable *cull =
         nir_variable_create(nir, nir_var_shader_out,
                             glsl_array_type(glsl_float_type(), cull_n, 0),
                             "gl_CullDistance");
      cull->data.location = VARYING_SLOT_CULL_DIST0;
      cull->data.compact = true;
      nir->info.outputs_written |=
         BITFIELD64_RANGE(VARYING_SLOT_CULL_DIST0, (cull_n + 3) / 4);

      /* 一正一负：插值量应是 0.0、1.0 交替 */
      for (unsigned i = 0; i < cull_n; i++) {
         nir_deref_instr *deref = nir_build_deref_var(&b, cull);
         deref = nir_build_deref_array_imm(&b, deref, i);
         const float v = (i % 2 == 0) ? -1.5f : 2.0f;
         nir_store_deref(&b, deref, nir_imm_float(&b, v), 0x1);
      }
   }

   nir_validate_shader(nir, "after building the test vertex shader");
   return nir;
}

/* vk_nir 的真实次序：先从仍分开的内建变量收集个数，再 merge，最后才进 PanVK。
 * 回归必须走这个次序，直接对未 merge 的 NIR 调 lowering 覆盖不到 cull-only
 * 被当成 clip、clip8 后 cull 落在 CLIP_DIST2 等问题。 */
static void
lower_vs_like_driver(nir_shader *nir, bool *merged, bool *vec4s, bool *cull)
{
   nir_gather_clip_cull_distance_sizes_from_vars(nir);
   *merged = nir_merge_clip_cull_distance_vars(nir);
   *vec4s = panvk_nir_lower_clip_cull_distance_to_vec4s(nir);
   *cull = panvk_nir_lower_vs_cull_distances(nir);
}

/* store_output 的下标：语义位置与常量槽偏移。只收写到指定那两个槽上的几条
 * （gl_Position 的写走位置 FIFO，不进 varying 缓冲）。槽号有两种等价的写法：位置
 * CLIP_DIST0 加常量槽偏移，或常量折叠之后位置直接挪到下一槽、偏移归 0（编译器的
 * nir_opt_constant_folding 会把常量偏移折进 base 与语义位置，后端两边都认）。 */
struct store_slot {
   unsigned location;
   int offset; /* -1 表示偏移不是常量 */
   unsigned num_slots;
   nir_intrinsic_instr *intr;
};

static unsigned
collect_store_slots(nir_shader *nir, gl_varying_slot loc0, gl_varying_slot loc1,
                    struct store_slot *slots, unsigned max)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned location = nir_intrinsic_io_semantics(intr).location;
            if (location != loc0 && location != loc1)
               continue;
            if (count >= max)
               continue;

            slots[count].location = location;
            slots[count].num_slots = nir_intrinsic_io_semantics(intr).num_slots;
            slots[count].offset =
               nir_src_is_const(intr->src[1])
                  ? (int)nir_src_as_uint(intr->src[1])
                  : -1;
            slots[count].intr = intr;
            count++;
         }
      }
   }

   return count;
}

/* store_output 的源值：把 nir_vec 逐层解开，取第 comp 号分量的常量值。
 * 个数替身之外，编译器的常量折叠会把插值量折成 0.0/1.0 的立即数。 */
static bool
store_channel_const(nir_def *def, unsigned comp, float *out)
{
   if (def == NULL)
      return false;

   nir_instr *instr = nir_def_instr(def);

   /* 折叠成整体立即数的那一路 */
   if (instr->type == nir_instr_type_load_const) {
      *out = nir_instr_as_load_const(instr)->value[comp].f32;
      return true;
   }

   /* 逐分量插入的那一路：vecN 的第 comp 个源 */
   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);

      if (alu->op != nir_op_vec2 && alu->op != nir_op_vec3 &&
          alu->op != nir_op_vec4)
         return false;
      if (comp >= nir_op_infos[alu->op].num_inputs)
         return false;

      nir_src *src = &alu->src[comp].src;

      if (!nir_src_is_const(*src))
         return false;

      *out = nir_src_as_float(*src);
      return true;
   }

   return false;
}

static void
test_vs_compact_to_vec4s(void)
{
   /* 没写距离的顶点着色器：两步都返回 false，NIR 逐字不变 */
   {
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *nir = build_vs(0, 0);

      char *before = nir_shader_as_str(nir, mem_ctx);
      bool merged, vec4s, cull;
      lower_vs_like_driver(nir, &merged, &vec4s, &cull);
      char *after = nir_shader_as_str(nir, mem_ctx);

      CHECK(!merged && !vec4s && !cull,
            "a vertex shader without distances must report no progress");
      CHECK(strcmp(before, after) == 0,
            "a vertex shader without distances must be unchanged");

      nir_validate_shader(nir, "after lowering a shader without distances");

      ralloc_free(nir);
      ralloc_free(mem_ctx);
   }

   /* 裁剪距离（用例原样保留）：个数取规范范围内的每个边界 1、4、5、8。
    * 换完槽形后 store_output 按 CLIP_DIST0 起的连续槽写。 */
   static const unsigned counts[] = {1, 4, 5, 8};

   for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
      const unsigned n = counts[c];
      const unsigned slots = (n + 3) / 4;
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *nir = build_vs(n, 0);
      char what[64];

      snprintf(what, sizeof(what), "clip distance count %u", n);

      bool merged, progress, cull;
      lower_vs_like_driver(nir, &merged, &progress, &cull);
      CHECK(merged && progress, "%s: merge and lowering must report progress",
            what);
      CHECK(!cull,
            "%s: the cull pass must not touch a clip-only shader", what);

      /* 换出的变量：数组名 gl_ClipDistanceMESA、位置 CLIP_DIST0、元素是 vec4、
       * 长度 ceil(n/4) */
      nir_variable *vec4s = NULL;

      nir_foreach_shader_out_variable(var, nir) {
         if (var->data.location == VARYING_SLOT_CLIP_DIST0)
            vec4s = var;
      }

      CHECK(vec4s != NULL, "%s: the vec4 slot variable must exist", what);
      if (vec4s != NULL) {
         CHECK(strcmp(vec4s->name, "gl_ClipDistanceMESA") == 0,
               "%s: the lowered variable must be gl_ClipDistanceMESA", what);
         CHECK(glsl_array_size(vec4s->type) == slots,
               "%s: the array must hold %u vec4(s), got %u", what, slots,
               glsl_array_size(vec4s->type));
         CHECK(glsl_type_is_vector(glsl_get_array_element(vec4s->type)) &&
                  glsl_get_vector_elements(
                     glsl_get_array_element(vec4s->type)) == 4,
               "%s: the array elements must be vec4", what);
      }

      /* 驱动的次序：panvk_lower_nir 里的 pan_preprocess_nir 之后，分配驱动位置，再走
       * panvk_lower_nir_io（var_copies、间接引用换 if-else 树、降 I/O）。降完核对写
       * 到的槽。 */
      pan_preprocess_nir(nir, BOARD_GPU_ID);
      nir_lower_var_copies(nir);
      nir_lower_indirect_derefs_to_if_else_trees(
         nir, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
      nir_assign_io_var_locations(nir, nir_var_shader_out);
      nir_lower_io(nir, nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);

      /* 槽偏移降出来时是"基址加槽号"的常数加法，编译器的优化循环（pan_postprocess_nir）
       * 会折成立即数，后端发 store 时才断言是常量。这里用同一步折掉再收。 */
      NIR_PASS(_, nir, nir_opt_constant_folding);

      struct store_slot stores[8];
      unsigned store_count =
         collect_store_slots(nir, VARYING_SLOT_CLIP_DIST0,
                             VARYING_SLOT_CLIP_DIST1, stores, 8);

      CHECK(store_count == slots,
            "%s: must emit one store per vec4 slot, got %u of %u", what,
            store_count, slots);

      bool seen[2] = {false, false};

      for (unsigned i = 0; i < store_count; i++) {
         /* 槽号：位置差加槽偏移，两种等价写法都归到同一个号 */
         const unsigned slot = (stores[i].location - VARYING_SLOT_CLIP_DIST0) +
                               (stores[i].offset >= 0 ? (unsigned)stores[i].offset : 0);

         CHECK(slot < slots,
               "%s: store %u must target one of the %u vec4 slot(s), got slot %u "
               "(location %u, offset %d)",
               what, i, slots, slot, stores[i].location, stores[i].offset);
         if (slot < 2)
            seen[slot] = true;
      }

      for (unsigned s = 0; s < slots; s++)
         CHECK(seen[s], "%s: vec4 slot %u must have a store", what, s);

      nir_validate_shader(nir, "after lowering a vertex shader with clip "
                               "distances");

      ralloc_free(nir);
      ralloc_free(mem_ctx);
   }
}

/* 用例 2b：剔除距离的原值、插值量与挪槽。
 *
 * 组合按单测要求取：只有剔除（0 个裁剪距离）取个数 1 与 8；裁剪加剔除合计 8 个取
 * 4+4 与 5+3（剔除跨槽）；8+0 是"只有裁剪"，由上面的用例盖住。核对五件事：剔除距离
 * 的槽在 CULL_DIST0/1；那里写的是应用的原值（一负一正，片元着色器读
 * gl_CullDistance 拿到的就是它）；插值量写在 PANVK_CULL_INSIDE_SLOT0/1（负数折成
 * 0.0、非负折成 1.0）；裁剪距离的槽与槽位不受影响；两端（顶点写、片元读）的字节
 * 偏移一致。 */
static void
test_vs_cull_distances(void)
{
   static const struct {
      unsigned clip, cull;
   } combos[] = {
      {0, 0}, {0, 1}, {0, 8}, {4, 4}, {5, 3},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(combos); i++) {
      const unsigned clip_n = combos[i].clip;
      const unsigned cull_n = combos[i].cull;
      const unsigned clip_slots = (clip_n + 3) / 4;
      const unsigned cull_slots = (cull_n + 3) / 4;
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *nir = build_vs(clip_n, cull_n);
      char what[64];

      snprintf(what, sizeof(what), "clip %u + cull %u", clip_n, cull_n);

      const bool has_cull = cull_n > 0;
      bool merged, vec4s, cull;
      lower_vs_like_driver(nir, &merged, &vec4s, &cull);

      CHECK(merged == (clip_n + cull_n > 0),
            "%s: vk_nir merge must run exactly when distances are declared",
            what);
      CHECK(vec4s == (clip_n + cull_n > 0),
            "%s: the vec4s pass must run exactly when distances are declared",
            what);
      CHECK(cull == has_cull,
            "%s: the cull pass must run exactly when cull distances are "
            "declared",
            what);

      nir_validate_shader(nir, "after the cull distance pass");

      /* merge 已撤销：最终生产者变量必须按各自槽组分开放置。 */
      nir_foreach_shader_out_variable(var, nir) {
         if (strcmp(var->name, "gl_CullDistanceMESA") == 0) {
            CHECK(var->data.location == VARYING_SLOT_CULL_DIST0 &&
                     var->data.location_frac == 0,
                  "%s: the cull vec4 array must start at CULL_DIST0", what);
            CHECK(glsl_array_size(var->type) == cull_slots &&
                     glsl_type_is_vector(glsl_get_array_element(var->type)),
                  "%s: the cull output must be an array of vec4 slots", what);
         }
         if (strcmp(var->name, "gl_ClipDistanceMESA") == 0) {
            CHECK(var->data.location == VARYING_SLOT_CLIP_DIST0 &&
                     var->data.location_frac == 0,
                  "%s: the clip vec4 array must start at CLIP_DIST0", what);
            CHECK(glsl_array_size(var->type) == clip_slots,
                  "%s: the clip output must contain only clip slots", what);
         }
      }

      /* 插值量的换算要在常量折叠之前收：fge 与 b2f32 折完就不在了 */
      const unsigned b2f32_before_fold = count_alu_op(nir, nir_op_b2f32);

      /* 驱动的次序（同上面的用例） */
      pan_preprocess_nir(nir, BOARD_GPU_ID);
      nir_lower_var_copies(nir);
      nir_lower_indirect_derefs_to_if_else_trees(
         nir, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
      nir_assign_io_var_locations(nir, nir_var_shader_out);
      nir_lower_io(nir, nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);
      NIR_PASS(_, nir, nir_opt_constant_folding);

      /* 顶点与片元两端用的掩码：两个能力都打开时是四个槽。 */
      const uint32_t mask =
         panvk_clip_cull_fixed_varying_mask(true, has_cull || clip_n > 0);

      if (has_cull) {
         /* 两组输出：CULL_DIST0/1 装原值，插值量槽装 0/1。各一个 vec4 槽一条
          * store，槽号、两端字节偏移与每个分量的常量值逐项核对。 */
         static const struct {
            gl_varying_slot loc0, loc1;
            bool quantity;
            const char *name;
         } groups[] = {
            {VARYING_SLOT_CULL_DIST0, VARYING_SLOT_CULL_DIST1, false, "cull"},
            {PANVK_CULL_INSIDE_SLOT0, PANVK_CULL_INSIDE_SLOT1, true, "inside"},
         };

         for (unsigned g = 0; g < ARRAY_SIZE(groups); g++) {
            struct store_slot stores[4];
            unsigned store_count = collect_store_slots(
               nir, groups[g].loc0, groups[g].loc1, stores, 4);

            CHECK(store_count == cull_slots,
                  "%s: must emit one %s store per vec4 slot, got %u of %u", what,
                  groups[g].name, store_count, cull_slots);

            bool seen[2] = {false, false};

            for (unsigned s = 0; s < store_count; s++) {
               const unsigned slot =
                  (stores[s].location - groups[g].loc0) +
                  (stores[s].offset >= 0 ? (unsigned)stores[s].offset : 0);

               CHECK(slot < cull_slots,
                     "%s: %s store %u must target one of the %u slot(s), got "
                     "slot %u (location %u, offset %d)",
                     what, groups[g].name, s, cull_slots, slot,
                     stores[s].location, stores[s].offset);
               if (slot < 2)
                  seen[slot] = true;

               /* 字节偏移两端一致：顶点端这条 store 的偏移是编译器算式加槽偏移，
                * 片元端读同一位置用 panvk_varying_byte_offset。 */
               const uint32_t vs_bytes =
                  compiler_slot_bytes(stores[s].location, mask) +
                  (stores[s].offset >= 0 ? (uint32_t)stores[s].offset * 16u
                                         : 0u);
               const uint32_t fs_bytes = panvk_varying_byte_offset(
                  (gl_varying_slot)(groups[g].loc0 + slot), mask);

               CHECK(vs_bytes == fs_bytes,
                     "%s: %s slot %u must land at the same byte offset on both "
                     "ends (%" PRIu32 " vs %" PRIu32 ")",
                     what, groups[g].name, slot, vs_bytes, fs_bytes);

               const unsigned write_mask =
                  nir_intrinsic_write_mask(stores[s].intr);
               nir_def *val = stores[s].intr->src[0].ssa;

               u_foreach_bit(c, write_mask) {
                  float ch = -42.0f;

                  CHECK(store_channel_const(val, c, &ch),
                        "%s: %s slot %u component %u must fold to a constant",
                        what, groups[g].name, slot, c);

                  const unsigned plane = slot * 4 + c;

                  if (plane >= cull_n)
                     continue; /* 个数以外的分量不在单测期望里 */

                  /* build_vs 写的原值一负一正：-1.5、2.0 交替 */
                  const float raw = (plane % 2 == 0) ? -1.5f : 2.0f;
                  const float expect =
                     groups[g].quantity ? (raw >= 0.0f ? 1.0f : 0.0f) : raw;

                  CHECK(ch == expect,
                        "%s: %s plane %u must write %g, got %g", what,
                        groups[g].name, plane, expect, ch);
               }
            }

            for (unsigned s = 0; s < cull_slots; s++)
               CHECK(seen[s], "%s: %s vec4 slot %u must have a store", what,
                     groups[g].name, s);
         }

         /* 剔除的原值不再往 CLIP_DIST 槽写：CLIP 槽的 store 都在裁剪距离自己的
          * 槽位内。 */
         struct store_slot clip_stores[4];
         unsigned clip_store_count =
            collect_store_slots(nir, VARYING_SLOT_CLIP_DIST0,
                                VARYING_SLOT_CLIP_DIST1, clip_stores, 4);

         CHECK(clip_store_count == clip_slots,
               "%s: the clip slots must hold exactly the clip stores, got %u "
               "of %u",
               what, clip_store_count, clip_slots);

         for (unsigned s = 0; s < clip_store_count; s++) {
            const unsigned slot =
               (clip_stores[s].location - VARYING_SLOT_CLIP_DIST0) +
               (clip_stores[s].offset >= 0 ? (unsigned)clip_stores[s].offset
                                           : 0);

            CHECK(slot < clip_slots,
                  "%s: clip store %u must stay inside the %u clip slot(s), got "
                  "slot %u",
                  what, s, clip_slots, slot);
         }

         /* 插值量的 ALU 要在折叠前的 NIR 里：b2f32 换浮点（fge 与 0.0 的比较由
          * 插值量的常量核对间接盖住） */
         CHECK(b2f32_before_fold >= 1,
               "%s: the quantity conversion (b2f32) must be in the NIR", what);
      } else {
         /* 没有剔除距离：不得建 CULL_DIST0 与插值量槽的输出变量 */
         nir_foreach_shader_out_variable(var, nir) {
            CHECK(var->data.location != VARYING_SLOT_CULL_DIST0 &&
                     var->data.location != PANVK_CULL_INSIDE_SLOT0,
                  "%s: no cull output variable may be created", what);
         }
      }

      nir_validate_shader(nir, "after lowering a vertex shader with cull "
                               "distances");

      ralloc_free(nir);
      ralloc_free(mem_ctx);
   }
}

/* 网格的每顶点输出降完 I/O 之后是 store_per_vertex_output：源依次是值、顶点号与槽
 * 偏移，槽号由 io_semantics.location 给（布局的槽号就是 gl_varying_slot）。收集写到
 * loc0/loc1 的那几条，记下顶点号与槽偏移（不是常量时记 -1）。 */
struct mesh_store {
   unsigned location;
   unsigned num_slots;
   int vertex;
   int offset;
   nir_intrinsic_instr *intr;
};

static unsigned
collect_mesh_store_slots(nir_shader *nir, gl_varying_slot loc0,
                         gl_varying_slot loc1, struct mesh_store *stores,
                         unsigned max)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_per_vertex_output)
               continue;

            const unsigned location = nir_intrinsic_io_semantics(intr).location;
            if (location != loc0 && location != loc1)
               continue;
            if (count >= max)
               continue;

            const nir_src *offset = nir_get_io_offset_src(intr);

            stores[count].location = location;
            stores[count].num_slots = nir_intrinsic_io_semantics(intr).num_slots;
            stores[count].vertex = nir_src_is_const(intr->src[1])
                                      ? (int)nir_src_as_uint(intr->src[1])
                                      : -1;
            stores[count].offset = nir_src_is_const(*offset)
                                      ? (int)nir_src_as_uint(*offset)
                                      : -1;
            stores[count].intr = intr;
            count++;
         }
      }
   }

   return count;
}

/* ===================== 用例 2d：网格阶段的裁剪与剔除距离 ===================== */

/* 网格输出的顶点数上限，与 mesh_clip_cull.mesh 的 max_vertices 相同：外层数组的长度
 * 就是它。 */
#define MESH_VERTS 4u

/* 输入的网格着色器是 glslc 编出的真实 SPIR-V（mesh_shaders/mesh_clip_cull.mesh）：
 * 4 个顶点、2 个三角形、工作组 32×1×1，逐顶点写 gl_Position、gl_ClipDistance[0] 与
 * gl_CullDistance[0]。距离值由着色器算出来：裁剪距离 0.5 + 0.25×顶点号，剔除距离
 * 偶数顶点 -1.5-顶点号、奇数顶点 2.0+顶点号。
 *
 * vk_nir 的次序（vk_nir.c）：去私有变量初值、降 return、内联、几个优化、去掉非入口
 * 函数、降剩下的初值、拆分拷贝与结构、去死变量，再由它收集两个距离的个数并合并
 * clip/cull；随后是 panvk_preprocess_nir 能离线做的那几步（写法同 mesh 单测）。 */
static nir_shader *
mesh_shader_from_spv(const uint32_t *words, unsigned word_count, const char *name)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, NULL, 0, MESA_SHADER_MESH,
                                  "main", &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "%s: spirv_to_nir returned NULL", name);
   if (nir == NULL)
      return NULL;

   nir_lower_variable_initializers(nir, nir_var_function_temp);
   nir_lower_returns(nir);
   nir_inline_functions(nir);
   nir_opt_copy_prop(nir);
   nir_opt_constant_folding(nir);
   nir_opt_deref(nir);
   nir_remove_non_entrypoints(nir);
   nir_lower_variable_initializers(nir, ~0);
   nir_split_var_copies(nir);
   nir_split_per_member_structs(nir);
   nir_remove_dead_variables(nir,
                             nir_var_shader_in | nir_var_shader_out |
                                nir_var_system_value,
                             NULL);

   nir_gather_clip_cull_distance_sizes_from_vars(nir);
   nir_merge_clip_cull_distance_vars(nir);

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   /* 与 panvk_preprocess_nir 同一组选项：有基础工作组号；四边形导数分组的重排只
    * 对 DERIVATIVE_GROUP_QUADS 的着色器生效。 */
   const nir_lower_compute_system_values_options sysval_opts = {
      .has_base_workgroup_id = true,
      .shuffle_local_ids_for_quad_derivatives = true,
   };
   nir_lower_compute_system_values(nir, &sysval_opts);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   return nir;
}

/* 网格阶段同时写 gl_ClipDistance[0] 与 gl_CullDistance[0]：走 vk_nir 的
 * gather→merge 与驱动的两步（clip/cull 分开降、剔除插值量），再降到 I/O。核对：
 *   - 三个槽都在输出掩码里：CLIP_DIST0、CULL_DIST0、PANVK_CULL_INSIDE_SLOT0；
 *   - 两组 vec4 数组分开放在各自的槽组起点，外层仍是每顶点的数组；
 *   - 插值量变量与剔除数组同形（每顶点 × 槽数）；
 *   - 每个顶点各一条 store：CLIP_DIST0 写裁剪值（不是剔除值）、CULL_DIST0 写剔除原值、
 *     插值量槽写"在内侧"的 0.0 或 1.0；三条都是单槽 vec4、32 位浮点。 */
static void
test_mesh_clip_cull_distances(void)
{
   const unsigned clip_n = 1, cull_n = 1;
   const unsigned clip_slots = (clip_n + 3) / 4;
   const unsigned cull_slots = (cull_n + 3) / 4;
   nir_shader *nir = mesh_shader_from_spv(
      mesh_clip_cull_spv, MESH_CLIP_CULL_SPV_WORDS, "mesh_clip_cull");

   if (nir == NULL)
      return;

   /* 输入是真实着色器：声明的上限、拓扑与两个距离个数就是 mesh_clip_cull.mesh 里写的
    * 那几个（vk_nir 的收集已把它们填进 info）。 */
   CHECK(nir->info.mesh.max_vertices_out == MESH_VERTS &&
            nir->info.mesh.max_primitives_out == 2 &&
            nir->info.mesh.primitive_type == MESA_PRIM_TRIANGLES,
         "the mesh shader must declare %u vertices and 2 triangles, got %u/%u/%u",
         MESH_VERTS, nir->info.mesh.max_vertices_out,
         nir->info.mesh.max_primitives_out, nir->info.mesh.primitive_type);
   CHECK(nir->info.clip_distance_array_size == clip_n &&
            nir->info.cull_distance_array_size == cull_n,
         "the mesh shader must declare %u clip and %u cull distance(s), got %u/%u",
         clip_n, cull_n, nir->info.clip_distance_array_size,
         nir->info.cull_distance_array_size);

   /* 驱动的两步：clip 与 cull 分开降到各自的 vec4 槽组，再写剔除的插值量。 */
   const bool vec4s = panvk_nir_lower_clip_cull_distance_to_vec4s(nir);

   CHECK(vec4s,
         "a mesh shader writing clip and cull distances must lower to vec4 "
         "slots");

   /* 两组 vec4 数组分开放置，外层保留每顶点的数组。 */
   nir_foreach_shader_out_variable(var, nir) {
      if (strcmp(var->name, "gl_ClipDistanceMESA") == 0) {
         CHECK(var->data.location == VARYING_SLOT_CLIP_DIST0 &&
                  var->data.location_frac == 0,
               "the clip vec4 array must start at CLIP_DIST0");
         CHECK(glsl_type_is_array(var->type) &&
                  glsl_array_size(var->type) == MESH_VERTS,
               "the clip array must keep the per-vertex dimension (%u, got %u)",
               MESH_VERTS, glsl_array_size(var->type));
         CHECK(glsl_array_size(glsl_get_array_element(var->type)) == clip_slots,
               "the clip output must contain only %u clip slot(s)", clip_slots);
      }

      if (strcmp(var->name, "gl_CullDistanceMESA") == 0) {
         CHECK(var->data.location == VARYING_SLOT_CULL_DIST0 &&
                  var->data.location_frac == 0,
               "the cull vec4 array must start at CULL_DIST0");
         CHECK(glsl_type_is_array(var->type) &&
                  glsl_array_size(var->type) == MESH_VERTS,
               "the cull array must keep the per-vertex dimension (%u, got %u)",
               MESH_VERTS, glsl_array_size(var->type));
         CHECK(glsl_array_size(glsl_get_array_element(var->type)) == cull_slots,
               "the cull output must contain only %u cull slot(s)", cull_slots);
      }
   }

   /* 插值量：网格阶段同样要写（片元端的剔除判据读这两个槽）。 */
   const bool cull = panvk_nir_lower_vs_cull_distances(nir);

   CHECK(cull, "the cull distance pass must run on a mesh shader");

   nir_variable *inside = NULL;

   nir_foreach_shader_out_variable(var, nir) {
      if (strcmp(var->name, "panvk_CullInsideMESA") == 0)
         inside = var;
   }

   CHECK(inside != NULL, "the mesh stage must create the inside-quantity output");
   if (inside != NULL) {
      CHECK(inside->data.location == PANVK_CULL_INSIDE_SLOT0,
            "the inside quantities must go to slot %u, got %u",
            (unsigned)PANVK_CULL_INSIDE_SLOT0,
            (unsigned)inside->data.location);
      CHECK(glsl_type_is_array(inside->type) &&
               glsl_array_size(inside->type) == MESH_VERTS &&
               glsl_array_size(glsl_get_array_element(inside->type)) == cull_slots,
            "the inside output must have the shape of the cull array");
   }

   /* 驱动的 I/O 降低（网格不调 nir_assign_io_var_locations：布局的槽号就是
    * gl_varying_slot，与 panvk_vX_shader.c 的网格一支同序）。 */
   pan_preprocess_nir(nir, BOARD_GPU_ID);
   nir_lower_var_copies(nir);
   nir_lower_indirect_derefs_to_if_else_trees(
      nir, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   nir_lower_io(nir, nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   (void)nir_opt_constant_folding(nir);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   CHECK(nir->info.outputs_written & VARYING_BIT_CLIP_DIST0,
         "the mesh output mask must include the CLIP_DIST0 slot");
   CHECK(nir->info.outputs_written & VARYING_BIT_CULL_DIST0,
         "the mesh output mask must include the CULL_DIST0 slot");
   CHECK(nir->info.outputs_written & BITFIELD64_BIT(PANVK_CULL_INSIDE_SLOT0),
         "the mesh output mask must include the inside-quantity slot");

   /* 三组输出：裁剪距离的原值、剔除距离的原值、剔除的插值量。网格阶段写全部
    * [0] 号槽（每个顶点各一条），核对每条写到的槽、顶点号与常量值。 */
   enum mesh_group_kind {
      MESH_GROUP_CLIP,
      MESH_GROUP_CULL,
      MESH_GROUP_INSIDE,
   };

   static const struct {
      gl_varying_slot loc0, loc1;
      enum mesh_group_kind kind;
      const char *name;
   } groups[] = {
      {VARYING_SLOT_CLIP_DIST0, VARYING_SLOT_CLIP_DIST1, MESH_GROUP_CLIP, "clip"},
      {VARYING_SLOT_CULL_DIST0, VARYING_SLOT_CULL_DIST1, MESH_GROUP_CULL, "cull"},
      {PANVK_CULL_INSIDE_SLOT0, PANVK_CULL_INSIDE_SLOT1, MESH_GROUP_INSIDE,
       "inside"},
   };

   for (unsigned g = 0; g < ARRAY_SIZE(groups); g++) {
      struct mesh_store stores[MESH_VERTS];
      const unsigned store_count =
         collect_mesh_store_slots(nir, groups[g].loc0, groups[g].loc1, stores,
                                  ARRAY_SIZE(stores));

      CHECK(store_count == MESH_VERTS,
            "the mesh %s output must emit one store per vertex, got %u of %u",
            groups[g].name, store_count, MESH_VERTS);

      bool seen_vertex[MESH_VERTS] = {false};

      for (unsigned s = 0; s < store_count; s++) {
         /* 网格的每顶点数组让同一条输出的每个顶点各一条 store：降完 I/O 之后
          * src[1] 是那份 store 的每顶点下标，槽号由语义位置给（写的是 0 号槽）。 */
         CHECK(stores[s].location == groups[g].loc0,
               "the mesh %s store %u must target slot %u, got %u",
               groups[g].name, s, (unsigned)groups[g].loc0,
               (unsigned)stores[s].location);
         CHECK(stores[s].num_slots == 1,
               "the mesh %s store %u must be one slot, got %u",
               groups[g].name, s, stores[s].num_slots);
         CHECK(stores[s].vertex >= 0 && (unsigned)stores[s].vertex < MESH_VERTS,
               "the mesh %s store %u must carry a vertex index below %u, got %d",
               groups[g].name, s, MESH_VERTS, stores[s].vertex);
         CHECK(stores[s].offset == 0,
               "the mesh %s store %u must target the group start, got offset %d",
               groups[g].name, s, stores[s].offset);
         CHECK(nir_src_bit_size(stores[s].intr->src[0]) == 32,
               "the mesh %s store %u must be 32 bits", groups[g].name, s);
         CHECK(nir_intrinsic_src_type(stores[s].intr) == nir_type_float32,
               "the mesh %s store %u must be float32", groups[g].name, s);

         const unsigned v = (unsigned)stores[s].vertex;

         seen_vertex[v] = true;

         const unsigned write_mask = nir_intrinsic_write_mask(stores[s].intr);
         nir_def *val = stores[s].intr->src[0].ssa;

         CHECK((write_mask & 0x1) != 0,
               "the mesh %s store of vertex %u must write component 0",
               groups[g].name, v);

         float ch = -42.0f;

         CHECK(store_channel_const(val, 0, &ch),
               "the mesh %s slot of vertex %u must fold to a constant",
               groups[g].name, v);

         const float cull_value =
            (v % 2 == 0) ? -1.5f - (float)v : 2.0f + (float)v;
         float expect;

         switch (groups[g].kind) {
         case MESH_GROUP_CLIP:
            /* build_mesh 写的裁剪距离：每个顶点 0.5 + 0.25×顶点号，都不是剔除值 */
            expect = 0.5f + 0.25f * (float)v;
            break;
         case MESH_GROUP_CULL:
            expect = cull_value;
            break;
         case MESH_GROUP_INSIDE:
            expect = cull_value >= 0.0f ? 1.0f : 0.0f;
            break;
         default:
            expect = 0.0f;
            break;
         }

         CHECK(ch == expect,
               "the mesh %s value of vertex %u must be %g, got %g",
               groups[g].name, v, expect, ch);
      }

      for (unsigned v = 0; v < MESH_VERTS; v++)
         CHECK(seen_vertex[v], "the mesh %s output needs a store for vertex %u",
               groups[g].name, v);
   }

   /* 剔除的原值不往 CLIP_DIST 槽写：上面那组核对的 CLIP_DIST0 的每条写都是裁剪距离。 */
   nir_validate_shader(nir, "after lowering a mesh shader with distances");

   ralloc_free(nir);
}

/* ===================== 用例 2c：GS 输入/输出在 poly 前的合法形状 ===================== */

static nir_shader *
build_gs(unsigned clip_n, unsigned cull_n)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk clip cull gs");
   nir_shader *nir = b.shader;

   nir->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   nir->info.gs.output_primitive = MESA_PRIM_TRIANGLE_STRIP;
   nir->info.gs.vertices_in = 3;
   nir->info.gs.vertices_out = 3;
   nir->info.gs.invocations = 1;
   nir->info.gs.active_stream_mask = 1;

   nir_variable *pos = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;
   nir->info.outputs_written |= VARYING_BIT_POS;
   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);

   for (unsigned group = 0; group < 2; group++) {
      const unsigned n = group == 0 ? clip_n : cull_n;
      const gl_varying_slot loc =
         group == 0 ? VARYING_SLOT_CLIP_DIST0 : VARYING_SLOT_CULL_DIST0;
      const char *name = group == 0 ? "gl_ClipDistance" : "gl_CullDistance";

      if (n == 0)
         continue;

      const struct glsl_type *compact =
         glsl_array_type(glsl_float_type(), n, 0);
      nir_variable *input = nir_variable_create(
         nir, nir_var_shader_in,
         glsl_array_type(compact, nir->info.gs.vertices_in, 0), name);
      input->data.location = loc;
      input->data.compact = true;

      nir_variable *output =
         nir_variable_create(nir, nir_var_shader_out, compact, name);
      output->data.location = loc;
      output->data.compact = true;

      nir->info.inputs_read |= BITFIELD64_RANGE(loc, (n + 3) / 4);
      nir->info.outputs_written |= BITFIELD64_RANGE(loc, (n + 3) / 4);

      /* GS 输入是[顶点][距离]二维数组；把第一个顶点的值原样写到输出。 */
      for (unsigned i = 0; i < n; i++) {
         nir_deref_instr *src = nir_build_deref_var(&b, input);
         src = nir_build_deref_array_imm(&b, src, 0);
         src = nir_build_deref_array_imm(&b, src, i);

         nir_deref_instr *dst = nir_build_deref_var(&b, output);
         dst = nir_build_deref_array_imm(&b, dst, i);
         nir_store_deref(&b, dst, nir_load_deref(&b, src), 0x1);
      }
   }

   nir_validate_shader(nir, "after building the test geometry shader");
   return nir;
}

static void
test_gs_clip_cull_shapes(void)
{
   static const struct {
      unsigned clip, cull;
   } combos[] = {{0, 8}, {8, 0}, {4, 4}, {5, 3}};

   for (unsigned i = 0; i < ARRAY_SIZE(combos); i++) {
      const unsigned clip_n = combos[i].clip;
      const unsigned cull_n = combos[i].cull;
      nir_shader *gs = build_gs(clip_n, cull_n);
      char what[64];

      snprintf(what, sizeof(what), "GS clip %u + cull %u", clip_n, cull_n);

      nir_gather_clip_cull_distance_sizes_from_vars(gs);
      CHECK(nir_merge_clip_cull_distance_vars(gs),
            "%s: vk_nir merge must report progress", what);
      CHECK(panvk_nir_lower_clip_cull_distance_to_vec4s(gs),
            "%s: PanVK vec4 lowering must report progress", what);
      CHECK(panvk_nir_lower_vs_cull_distances(gs) == (cull_n > 0),
            "%s: only GS cull outputs need quantity conversion", what);

      unsigned clip_inputs = 0, cull_inputs = 0;
      unsigned clip_outputs = 0, cull_outputs = 0, inside_outputs = 0;

      nir_foreach_shader_in_variable(var, gs) {
         const bool is_clip = strcmp(var->name, "gl_ClipDistanceMESA") == 0;
         const bool is_cull = strcmp(var->name, "gl_CullDistanceMESA") == 0;

         if (!is_clip && !is_cull)
            continue;

         const struct glsl_type *slots = glsl_get_array_element(var->type);
         const struct glsl_type *elem = glsl_get_array_element(slots);
         const gl_varying_slot want_loc =
            is_clip ? VARYING_SLOT_CLIP_DIST0 : VARYING_SLOT_CULL_DIST0;

         CHECK(var->data.location == want_loc && var->data.location_frac == 0,
               "%s: a GS input has the wrong distance location", what);
         CHECK(glsl_type_is_array(var->type) && glsl_type_is_array(slots) &&
                  glsl_type_is_vector(elem) &&
                  glsl_get_vector_elements(elem) == 4,
               "%s: GS distance inputs must be [vertex][vec4 slot] arrays",
               what);

         clip_inputs += is_clip;
         cull_inputs += is_cull;
      }

      nir_foreach_shader_out_variable(var, gs) {
         if (strcmp(var->name, "gl_ClipDistanceMESA") == 0) {
            clip_outputs++;
            CHECK(var->data.location == VARYING_SLOT_CLIP_DIST0,
                  "%s: GS clip outputs must start at CLIP_DIST0", what);
         }
         if (strcmp(var->name, "gl_CullDistanceMESA") == 0) {
            cull_outputs++;
            CHECK(var->data.location == VARYING_SLOT_CULL_DIST0 &&
                     var->data.location_frac == 0,
                  "%s: GS cull outputs must start at CULL_DIST0", what);
         }
         if (var->data.location == PANVK_CULL_INSIDE_SLOT0) {
            inside_outputs++;
            CHECK(glsl_type_is_array(var->type) &&
                     glsl_array_size(var->type) == (cull_n + 3) / 4,
                  "%s: the GS inside quantities must mirror the cull slots",
                  what);
         }
      }

      CHECK(clip_inputs == (clip_n > 0) && clip_outputs == (clip_n > 0),
            "%s: expected one lowered clip input and output", what);
      CHECK(cull_inputs == (cull_n > 0) && cull_outputs == (cull_n > 0),
            "%s: expected one lowered cull input and output", what);
      CHECK(inside_outputs == (cull_n > 0),
            "%s: expected one inside-quantity output exactly when culling",
            what);
      CHECK(count_alu_op(gs, nir_op_b2f32) == cull_n,
            "%s: only the %u cull output values may be converted", what,
            cull_n);

      nir_validate_shader(gs, "after PanVK geometry distance lowering");

      /* 与 panvk_nir_lower_gs_io 同一步：poly 只接受这些 I/O intrinsic。这里不再
       * 有紧凑标量数组访问，克隆 rast 所需的输出形状因此也是合法的。 */
      nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out, glsl_type_size, 0);
      nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));
      nir_validate_shader(gs, "after geometry distance I/O lowering");
      CHECK(count_intrinsics(gs, nir_intrinsic_load_per_vertex_input) ==
               clip_n + cull_n,
            "%s: every scalar input must become a per-vertex vec4/component load",
            what);

      ralloc_free(gs);
   }
}



/* ===================== 用例 3～6：片元着色器一侧 ===================== */

/* 建一个片元着色器：一个 vec4 的普通 varying 输入加一个颜色输出，按驱动的次序降低。
 * 与 panvk_viewport_array_test.c 的 build_fs 相同的形状。 */
static nir_shader *
build_fs(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk fs clip cull");
   nir_shader *nir = b.shader;

   /* 应用的着色器：nir_builder 建出来的缺省是驱动内部着色器 */
   nir->info.internal = false;

   nir->info.inputs_read |= VARYING_BIT_VAR(0);
   nir->info.outputs_written |= BITFIELD_BIT(FRAG_RESULT_DATA0);

   nir_variable *color =
      nir_variable_create(nir, nir_var_shader_in, glsl_vec4_type(), "color");
   color->data.location = VARYING_SLOT_VAR0;

   nir_variable *out = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "frag_color");
   out->data.location = FRAG_RESULT_DATA0;

   nir_store_var(&b, out, nir_load_var(&b, color), 0xf);

   return nir;
}

/* 应用自己读取距离数组的 FS。dynamic 为真时用推常量运行时下标，覆盖上游
 * lower_distance_deref 的 vector_extract 路径；输出只做加法，不把距离改成插值量。 */
static nir_shader *
build_fs_with_distances(unsigned clip_n, unsigned cull_n, bool dynamic)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk fs application distances");
   nir_shader *nir = b.shader;

   nir->info.internal = false;
   nir_def *dynamic_index = NULL;

   if (dynamic) {
      nir_def *raw = nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 0),
                                            .base = 0);
      dynamic_index = raw;
   }

   nir_def *value = nir_imm_float(&b, 0.0f);

   for (unsigned group = 0; group < 2; group++) {
      const unsigned n = group == 0 ? clip_n : cull_n;
      const gl_varying_slot loc =
         group == 0 ? VARYING_SLOT_CLIP_DIST0 : VARYING_SLOT_CULL_DIST0;
      const char *name = group == 0 ? "gl_ClipDistance" : "gl_CullDistance";

      if (n == 0)
         continue;

      nir_variable *input = nir_variable_create(
         nir, nir_var_shader_in,
         glsl_array_type(glsl_float_type(), n, 0), name);
      input->data.location = loc;
      input->data.compact = true;
      nir->info.inputs_read |= BITFIELD64_RANGE(loc, (n + 3) / 4);

      nir_def *index = dynamic_index
                          ? nir_umod_imm(&b, dynamic_index, n)
                          : nir_imm_int(&b, n / 2);
      nir_deref_instr *deref = nir_build_deref_var(&b, input);
      deref = nir_build_deref_array(&b, deref, index);
      value = nir_fadd(&b, value, nir_load_deref(&b, deref));
   }

   nir_variable *out = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "frag_color");
   out->data.location = FRAG_RESULT_DATA0;
   nir->info.outputs_written |= BITFIELD_BIT(FRAG_RESULT_DATA0);

   nir_def *zero = nir_imm_float(&b, 0.0f);
   nir_def *one = nir_imm_float(&b, 1.0f);
   nir_def *chans[] = {value, zero, zero, one};
   nir_store_var(&b, out, nir_vec(&b, chans, 4), 0xf);

   nir_validate_shader(nir, "after building an application distance FS");
   return nir;
}

static void
test_fs_application_distances(void)
{
   static const struct {
      unsigned clip, cull;
      bool dynamic;
   } cases[] = {
      {0, 8, false}, {8, 0, false}, {4, 4, false},
      {5, 3, true},  {0, 8, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const unsigned clip_n = cases[i].clip;
      const unsigned cull_n = cases[i].cull;
      nir_shader *fs = build_fs_with_distances(clip_n, cull_n, cases[i].dynamic);
      char what[80];

      snprintf(what, sizeof(what), "FS clip %u + cull %u (dynamic %u)", clip_n,
               cull_n, cases[i].dynamic);

      nir_gather_clip_cull_distance_sizes_from_vars(fs);
      CHECK(fs->info.clip_distance_array_size == clip_n &&
               fs->info.cull_distance_array_size == cull_n,
            "%s: gather must retain the application array sizes", what);
      CHECK(nir_merge_clip_cull_distance_vars(fs),
            "%s: vk_nir merge must report progress", what);

      /* 确认用例确实处在要处理的 merge 后形状。 */
      if (cull_n > 0) {
         nir_foreach_shader_in_variable(var, fs) {
            if (strcmp(var->name, "gl_CullDistance") == 0) {
               CHECK(var->data.location ==
                        VARYING_SLOT_CLIP_DIST0 + clip_n / 4 &&
                        var->data.location_frac == clip_n % 4,
                     "%s: the test must start with vk_nir's merged cull location",
                     what);
            }
         }
      }

      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);
      pan_preprocess_nir(fs, BOARD_GPU_ID);
      CHECK(panvk_nir_lower_clip_cull_distance_to_vec4s(fs),
            "%s: PanVK input lowering must report progress", what);

      unsigned clip_inputs = 0, cull_inputs = 0;

      nir_foreach_shader_in_variable(var, fs) {
         const bool is_clip = strcmp(var->name, "gl_ClipDistanceMESA") == 0;
         const bool is_cull = strcmp(var->name, "gl_CullDistanceMESA") == 0;

         if (!is_clip && !is_cull)
            continue;

         const struct glsl_type *elem = glsl_get_array_element(var->type);
         CHECK(glsl_type_is_array(var->type) && glsl_type_is_vector(elem) &&
                  glsl_get_vector_elements(elem) == 4,
               "%s: application inputs must become vec4 arrays", what);
         CHECK(var->data.location ==
                  (is_clip ? VARYING_SLOT_CLIP_DIST0 : VARYING_SLOT_CULL_DIST0) &&
                  var->data.location_frac == 0,
               "%s: application cull reads must use the producer's CULL slots",
               what);

         clip_inputs += is_clip;
         cull_inputs += is_cull;
      }

      CHECK(clip_inputs == (clip_n > 0) && cull_inputs == (cull_n > 0),
            "%s: expected independent clip and cull input arrays", what);

      /* 应用的剔除输入读原值：驱动注入之后它的插值方式不变，注入读的是另外两个
       * 插值量槽上新建的输入。 */
      nir_variable *app_cull = NULL;
      nir_foreach_shader_in_variable(var, fs) {
         if (strcmp(var->name, "gl_CullDistanceMESA") == 0)
            app_cull = var;
      }
      const unsigned app_cull_interp =
         app_cull != NULL ? app_cull->data.interpolation : 0;
      CHECK(count_alu_op(fs, nir_op_fge) == 0 &&
               count_alu_op(fs, nir_op_b2f32) == 0,
            "%s: FS application values must not become cull quantities", what);
      CHECK(!cases[i].dynamic || count_alu_op(fs, nir_op_bcsel) > 0,
            "%s: the dynamic application index must remain dynamic", what);

      nir_validate_shader(fs, "after application FS distance lowering");

      /* 注入读取 vec4 数组时也必须按元素加载，不能整数组 nir_load_var。 */
      (void)panvk_nir_lower_fs_clip_distances(fs, &layout, clip_n > 0,
                                              cull_n > 0);
      CHECK(count_whole_array_loads(fs) == 0,
            "%s: driver injection must not load a whole array variable", what);
      CHECK(app_cull == NULL || app_cull->data.interpolation == app_cull_interp,
            "%s: injection must not change the application's cull input "
            "interpolation",
            what);
      if (cull_n > 0) {
         unsigned inside_inputs = 0;
         nir_foreach_shader_in_variable(var, fs) {
            if (var->data.location == PANVK_CULL_INSIDE_SLOT0 ||
                var->data.location == PANVK_CULL_INSIDE_SLOT1)
               inside_inputs++;
         }
         CHECK(inside_inputs == 2,
               "%s: the cull test must read its own two inside slots, got %u",
               what, inside_inputs);
      }
      nir_validate_shader(fs, "after injection into an application distance FS");

      nir_assign_io_var_locations(fs, nir_var_shader_in);
      nir_assign_io_var_locations(fs, nir_var_shader_out);
      nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);
      nir_validate_shader(fs, "after application FS distance I/O lowering");

      ralloc_free(fs);
   }

   /* 防御路径：不经过 vec4 lowering 的 compact 输入也要能被注入读取。这个用例
    * 专门覆盖 load_fs_slot 的逐标量元素分支（只有裁剪距离会与应用共用输入，剔除
    * 插值量槽总是新建），真实应用路径则由上面覆盖。 */
   {
      nir_shader *fs = build_fs_with_distances(8, 0, false);
      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);
      pan_preprocess_nir(fs, BOARD_GPU_ID);

      CHECK(panvk_nir_lower_fs_clip_distances(fs, &layout, true, false),
            "compact FS: injection must report progress");
      CHECK(count_whole_array_loads(fs) == 0,
            "compact FS: injection must load scalar array elements");
      nir_validate_shader(fs, "after injection with compact clip inputs");

      nir_assign_io_var_locations(fs, nir_var_shader_in);
      nir_assign_io_var_locations(fs, nir_var_shader_out);
      nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);
      nir_validate_shader(fs, "after compact clip input I/O lowering");
      ralloc_free(fs);
   }
}


/* 当前驱动路径：驱动编片段着色器的次序（panvk_vX_shader.c 的 MESA_SHADER_FRAGMENT
 * 一支）。fs 是进驱动预处理之前的一份 NIR，函数结束时释放。
 * 1. 输出搬到临时变量，再走 pan_preprocess_nir；
 * 2. 恢复 vk_nir merge 的位置，分别降低 clip/cull 输入；
 * 3. 应用打开对应能力、且不是驱动内部着色器时（panvk_fs_wants_clip_cull_checks）
 *    调 panvk_nir_lower_fs_clip_distances（多视口那一步与这里无关，不调）；
 * 4. 分配输入输出的驱动位置，nir_lower_io；
 * 5. 最后按 v10 编一遍，个数 sysval 用固定值代替（驱动在 panvk_compile_nir 里把推
 *    常量换成 FAU 的读，这一步单测里没有）。
 *
 * 两个能力开关为假时驱动在整段降低里不加输入、不加丢弃，掩码不加位。
 *
 * 这一段是驱动那边的镜像：驱动改了就跟着改。用例 6 拿它与下面冻结的基线路径比对，
 * 在能力关闭的路径上多出东西时由那条用例报出来。
 */
static void
fs_compile(nir_shader *fs, bool clip_enabled, bool cull_enabled,
           uint32_t clip_count_value, uint32_t cull_count_value,
           struct util_dynarray *binary, char **nir_text,
           struct pan_shader_info *info_out, void *mem_ctx)
{
   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                    nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   /* vk_nir 已在单测入口前 merge；PanVK 先恢复并分别降低两组输入，应用读到的
    * cull 槽才能与生产者一致。 */
   NIR_PASS(_, fs, panvk_nir_lower_clip_cull_distance_to_vec4s);

   if (panvk_fs_wants_clip_cull_checks(fs, clip_enabled, cull_enabled))
      (void)panvk_nir_lower_fs_clip_distances(fs, &layout, clip_enabled,
                                              cull_enabled);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   /* 驱动在 panvk_lower_nir 末尾收集一次 shader info：片元着色器要不要辅助线程
    * （fs.needs_coarse_quad_helper_invocations）由它给出，编译器据此填
    * contains_barrier。 */
   nir_shader_gather_info(fs, nir_shader_get_entrypoint(fs));

   pan_nir_lower_fs_outputs(fs, false);

   if (nir_text != NULL)
      *nir_text = nir_shader_as_str(fs, mem_ctx);

   if (clip_enabled || cull_enabled) {
      /* 个数的替身值：按用例给 */
      nir_foreach_function_impl(impl, fs) {
         nir_foreach_block_safe(block, impl) {
            nir_foreach_instr_safe(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (intr->intrinsic != nir_intrinsic_load_push_constant)
                  continue;
               if (nir_intrinsic_base(intr) != layout.sysval_base)
                  continue;
               if (!nir_src_is_const(intr->src[0]))
                  continue;

               uint32_t stub = 0;

               if (nir_src_as_uint(intr->src[0]) == layout.clip_count_offset)
                  stub = clip_count_value;
               else if (nir_src_as_uint(intr->src[0]) ==
                        layout.cull_count_offset)
                  stub = cull_count_value;
               else
                  continue;

               nir_builder sb = nir_builder_create(impl);
               sb.cursor = nir_before_instr(&intr->instr);
               nir_def_replace(&intr->def, nir_imm_int(&sb, stub));
            }
         }
      }
   }

   /* 固定槽掩码与驱动同一算式：打开哪个能力就排哪一组的两个槽 */
   const uint32_t fixed_varying_mask =
      panvk_fixed_varying_mask(false) |
      panvk_clip_cull_fixed_varying_mask(clip_enabled, cull_enabled);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .fixed_varying_mask = fixed_varying_mask,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(fs, BOARD_GPU_ID);
   pan_shader_compile(fs, &inputs, binary, &info);

   if (info_out != NULL)
      *info_out = info;

   ralloc_free(fs);
}

/* 按当前驱动路径编一份，NIR 自己建 */
static void
fs_compile_for_test(bool clip_enabled, bool cull_enabled,
                    uint32_t clip_count_value, uint32_t cull_count_value,
                    struct util_dynarray *binary, char **nir_text,
                    struct pan_shader_info *info_out, void *mem_ctx)
{
   fs_compile(build_fs(), clip_enabled, cull_enabled, clip_count_value,
              cull_count_value, binary, nir_text, info_out, mem_ctx);
}

/* 用例 3：打开能力时片段着色器里加的东西。
 *
 * 断言：只在片元阶段生效；四个输入加在 CLIP_DIST0/1 与两个剔除插值量槽，裁剪的按
 * 位置插值、剔除的按线性插值，分到的驱动位置与槽号一致（csf 发描述符时按下标取条目）；
 * 两个个数 sysval 各读一次（32 位）；8 个"小于 0"的比较与 8 个"三个求值点上都为 0"
 * 的比较各配一条"序号小于个数"的门槛；剔除判断不带导数，另外两点按偏移求值；丢弃指令在运行时开关的 if 里；NIR 通过校验。
 */
static void
test_fs_clip_nir(void)
{
   void *mem_ctx = ralloc_context(NULL);
   struct alu_stats stats;

   /* 只处理片段着色器：别的阶段一条指令都不改 */
   nir_shader *not_fs = nir_builder_init_simple_shader(
                           MESA_SHADER_VERTEX,
                           pan_get_nir_shader_compiler_options(GPU_ARCH),
                           "not a fragment shader")
                           .shader;
   CHECK(!panvk_nir_lower_fs_clip_distances(not_fs, &layout, true, true),
         "the pass must not touch a vertex shader");
   ralloc_free(not_fs);

   nir_shader *fs = build_fs();

   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                    nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   bool progress =
      panvk_nir_lower_fs_clip_distances(fs, &layout, true, true);
   CHECK(progress, "the pass must report progress on a fragment shader");

   CHECK(fs->info.fs.uses_discard,
         "injecting a discard must set fs.uses_discard");
   CHECK((fs->info.inputs_read &
          (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1)) ==
            (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1),
         "both clip vec4 slots must appear in inputs_read");
   CHECK((fs->info.inputs_read & PANVK_CULL_INSIDE_BITS) ==
            PANVK_CULL_INSIDE_BITS,
         "both inside-quantity slots must appear in inputs_read");
   CHECK((fs->info.inputs_read &
          (VARYING_BIT_CULL_DIST0 | VARYING_BIT_CULL_DIST1)) == 0,
         "the injection must not read the raw cull distance slots");

   /* 四个输入：槽号、插值方式、驱动位置。位置分配之后四个槽排在 VAR0 之前
    * （槽号小），与 csf 发描述符时按下标取条目的前提一致。裁剪的按位置插值，
    * 剔除插值量按线性（不透视）插值。 */
   unsigned clip_inputs = 0, cull_inputs = 0;
   unsigned clip_smooth = 0, cull_nopersp = 0;

   nir_foreach_variable_with_modes(var, fs, nir_var_shader_in) {
      if (var->data.location == VARYING_SLOT_CLIP_DIST0 ||
          var->data.location == VARYING_SLOT_CLIP_DIST1) {
         clip_inputs++;
         if (var->data.interpolation != INTERP_MODE_FLAT)
            clip_smooth++;
      }
      if (var->data.location == PANVK_CULL_INSIDE_SLOT0 ||
          var->data.location == PANVK_CULL_INSIDE_SLOT1) {
         cull_inputs++;
         if (var->data.interpolation == INTERP_MODE_NOPERSPECTIVE)
            cull_nopersp++;
      }
   }

   CHECK(clip_inputs == 2,
         "the fragment shader must read two clip vec4 inputs, got %u",
         clip_inputs);
   CHECK(clip_smooth == 2,
         "the clip inputs must be perspective interpolated, got %u",
         clip_smooth);
   CHECK(cull_inputs == 2,
         "the fragment shader must read two cull vec4 inputs, got %u",
         cull_inputs);
   CHECK(cull_nopersp == 2,
         "the cull inputs must be noperspective interpolated, got %u",
         cull_nopersp);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);

   nir_foreach_variable_with_modes(var, fs, nir_var_shader_in) {
      if (var->data.location == VARYING_SLOT_CLIP_DIST0)
         CHECK(var->data.driver_location == 0,
               "CLIP_DIST0 must get driver location 0, got %u",
               var->data.driver_location);
      if (var->data.location == VARYING_SLOT_CLIP_DIST1)
         CHECK(var->data.driver_location == 1,
               "CLIP_DIST1 must get driver location 1, got %u",
               var->data.driver_location);
      if (var->data.location == PANVK_CULL_INSIDE_SLOT0)
         CHECK(var->data.driver_location == 2,
               "inside slot 0 must get driver location 2, got %u",
               var->data.driver_location);
      if (var->data.location == PANVK_CULL_INSIDE_SLOT1)
         CHECK(var->data.driver_location == 3,
               "inside slot 1 must get driver location 3, got %u",
               var->data.driver_location);
      if (var->data.location == VARYING_SLOT_VAR0)
         CHECK(var->data.driver_location == 4,
               "VAR0 must get driver location 4 after the distance slots, got "
               "%u",
               var->data.driver_location);
   }

   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   /* 两个个数 sysval：各读一次，都是 32 位 */
   unsigned count_bits = 0;

   CHECK(count_sysval_load(fs, layout.clip_count_offset, &count_bits) == 1,
         "the clip distance count must be read once, got %u",
         count_sysval_load(fs, layout.clip_count_offset, NULL));
   CHECK(count_bits == 32, "the clip distance count must be 32 bits, got %u",
         count_bits);
   CHECK(count_sysval_load(fs, layout.cull_count_offset, &count_bits) == 1,
         "the cull distance count must be read once, got %u",
         count_sysval_load(fs, layout.cull_count_offset, NULL));
   CHECK(count_bits == 32, "the cull distance count must be 32 bits, got %u",
         count_bits);

   /* 裁剪：每个距离一条"小于 0"；剔除：每个距离在三个求值点上各一条"为 0"，后
    * 两点按偏移求值（每个 vec4 槽两次读取，共 4 次），没有导数；16 条"序号小于
    * 个数"的门槛（两组各 8 条） */
   collect_alu_stats(fs, &stats);
   CHECK(stats.flt_with_zero == 8,
         "each of the 8 clip planes must be compared against 0, got %u",
         stats.flt_with_zero);
   CHECK(stats.feq_with_zero == 24,
         "each of the 8 cull planes must compare the quantity at three "
         "points against 0 (24 feq), got %u",
         stats.feq_with_zero);
   CHECK(stats.fddx == 0 && stats.fddy == 0,
         "the cull check must not take derivatives (fddx %u, fddy %u)",
         stats.fddx, stats.fddy);
   CHECK(stats.at_offset == 4,
         "each of the 2 cull slots must be read at two offsets, got %u",
         stats.at_offset);
   CHECK(stats.ult_with_count == 16,
         "each of the 16 planes must be gated by its count, got %u",
         stats.ult_with_count);

   /* 两条丢弃指令都在 if 里面：运行时开关为 0 时整段跳过 */
   CHECK(count_fs_discards(fs) == 2,
         "exactly two discard instructions must be added, got %u",
         count_fs_discards(fs));
   CHECK(count_discards_in_if(fs) == 2,
         "the discards must sit inside the runtime-switch ifs, got %u",
         count_discards_in_if(fs));

   nir_validate_shader(fs, "after lowering a fragment shader for clip and cull "
                           "distances");

   ralloc_free(fs);

   /* 只开裁剪：不建剔除的输入，也不加剔除的比较 */
   {
      nir_shader *fs2 = build_fs();

      nir_lower_io_vars_to_temporaries(fs2, nir_shader_get_entrypoint(fs2),
                                       nir_var_shader_out);
      pan_preprocess_nir(fs2, BOARD_GPU_ID);
      CHECK(panvk_nir_lower_fs_clip_distances(fs2, &layout, true, false),
            "clip-only: the pass must report progress");

      unsigned at_cull = 0;

      nir_foreach_variable_with_modes(var, fs2, nir_var_shader_in) {
         if (var->data.location == PANVK_CULL_INSIDE_SLOT0 ||
             var->data.location == PANVK_CULL_INSIDE_SLOT1)
            at_cull++;
      }

      CHECK(at_cull == 0, "clip-only: no cull input may be created, got %u",
            at_cull);

      collect_alu_stats(fs2, &stats);
      CHECK(stats.flt_with_zero == 8 && stats.feq_with_zero == 0,
            "clip-only: only the clip comparisons may be added (flt %u, "
            "feq %u)",
            stats.flt_with_zero, stats.feq_with_zero);
      CHECK(stats.fddx == 0 && stats.fddy == 0 && stats.at_offset == 0,
            "clip-only: no derivatives or offset reads may be added (fddx %u, "
            "fddy %u, at offset %u)",
            stats.fddx, stats.fddy, stats.at_offset);
      CHECK(count_fs_discards(fs2) == 1,
            "clip-only: exactly one discard must be added, got %u",
            count_fs_discards(fs2));

      nir_validate_shader(fs2, "after lowering a clip-only fragment shader");
      ralloc_free(fs2);
   }

   /* 只开剔除：只建两个插值量槽的输入，按线性插值 */
   {
      nir_shader *fs3 = build_fs();

      nir_lower_io_vars_to_temporaries(fs3, nir_shader_get_entrypoint(fs3),
                                       nir_var_shader_out);
      pan_preprocess_nir(fs3, BOARD_GPU_ID);
      CHECK(panvk_nir_lower_fs_clip_distances(fs3, &layout, false, true),
            "cull-only: the pass must report progress");

      unsigned at_cull = 0, cull_nopersp = 0;

      nir_foreach_variable_with_modes(var, fs3, nir_var_shader_in) {
         if (var->data.location == PANVK_CULL_INSIDE_SLOT0 ||
             var->data.location == PANVK_CULL_INSIDE_SLOT1) {
            at_cull++;
            if (var->data.interpolation == INTERP_MODE_NOPERSPECTIVE)
               cull_nopersp++;
         }
      }

      CHECK(at_cull == 2, "cull-only: two cull inputs must be created, got %u",
            at_cull);
      CHECK(cull_nopersp == 2,
            "cull-only: the cull inputs must be noperspective, got %u",
            cull_nopersp);

      collect_alu_stats(fs3, &stats);
      CHECK(stats.flt_with_zero == 0 && stats.feq_with_zero == 24,
            "cull-only: only the cull comparisons may be added (flt %u, "
            "feq %u)",
            stats.flt_with_zero, stats.feq_with_zero);
      CHECK(stats.fddx == 0 && stats.fddy == 0,
            "cull-only: no derivatives may be added (fddx %u, fddy %u)",
            stats.fddx, stats.fddy);
      CHECK(stats.at_offset == 4,
            "cull-only: each of the 2 slots must be read at two offsets, got "
            "%u",
            stats.at_offset);
      CHECK(stats.ult_with_count == 8,
            "cull-only: 8 count gates must be in the NIR, got %u",
            stats.ult_with_count);
      CHECK(count_fs_discards(fs3) == 1,
            "cull-only: exactly one discard must be added, got %u",
            count_fs_discards(fs3));

      nir_validate_shader(fs3, "after lowering a cull-only fragment shader");
      ralloc_free(fs3);
   }

   /* 片元着色器已有独立的同槽 vec4 输入时按原样用：不新建、不改插值方式。 */
   {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "fs with a clip input");
      nir_shader *pre = b.shader;

      nir_variable *existing = nir_variable_create(
         pre, nir_var_shader_in, glsl_vec4_type(), "gl_ClipDistance");
      existing->data.location = VARYING_SLOT_CLIP_DIST0;
      existing->data.interpolation = INTERP_MODE_FLAT;
      pre->info.inputs_read |= VARYING_BIT_CLIP_DIST0;

      CHECK(panvk_nir_lower_fs_clip_distances(pre, &layout, true, true),
            "the pass must work on a shader that already has a clip input");

      unsigned at_slot0 = 0;

      nir_foreach_variable_with_modes(var, pre, nir_var_shader_in) {
         if (var->data.location == VARYING_SLOT_CLIP_DIST0)
            at_slot0++;
         if (var->data.location == VARYING_SLOT_CLIP_DIST0 &&
            var == existing) {
            /* 原变量还在，插值方式没被改 */
            CHECK(var->data.interpolation == INTERP_MODE_FLAT,
                  "an existing input must be reused as-is");
         }
      }

      CHECK(at_slot0 == 1,
            "an existing input must be reused, not duplicated, got %u at "
            "CLIP_DIST0",
            at_slot0);

      nir_validate_shader(pre, "after lowering a shader with an existing clip "
                               "input");
      ralloc_free(pre);
   }

   ralloc_free(mem_ctx);
}

/* 用例 4：个数与能力的取值都编一遍。个数取 0（没声明）、1、4（一个 vec4 槽）、
 * 5（跨槽）、7、8（上限）；剔除距离按用例要求取 0、1、8，另加 4、5、7 铺边界；
 * 能力取只开裁剪、只开剔除、两个都开三组组合。 */
static void
test_fs_compile_counts(void)
{
   static const uint32_t counts[] = {0, 1, 4, 5, 7, 8};

   /* 只开裁剪 */
   for (unsigned i = 0; i < ARRAY_SIZE(counts); i++) {
      void *mem_ctx = ralloc_context(NULL);
      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      char *text = NULL;

      fs_compile_for_test(true, false, counts[i], 0, &binary, &text, NULL,
                          mem_ctx);

      CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
            "clip distance count %" PRIu32
            ": the fragment shader must compile to a binary",
            counts[i]);
      CHECK(strstr(text, "load_interpolated_input") != NULL,
            "clip distance count %" PRIu32
            ": the NIR must interpolate the clip distances",
            counts[i]);
      /* 个数是运行时 sysval：替身之前 NIR 里要有一条推常量读取 */
      CHECK(strstr(text, "load_push_constant") != NULL,
            "clip distance count %" PRIu32
            ": the count must come from a sysval push constant",
            counts[i]);

      util_dynarray_fini(&binary);
      ralloc_free(mem_ctx);
   }

   /* 只开剔除 */
   for (unsigned i = 0; i < ARRAY_SIZE(counts); i++) {
      void *mem_ctx = ralloc_context(NULL);
      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      char *text = NULL;

      fs_compile_for_test(false, true, 0, counts[i], &binary, &text, NULL,
                          mem_ctx);

      CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
            "cull distance count %" PRIu32
            ": the fragment shader must compile to a binary",
            counts[i]);
      CHECK(strstr(text, "load_interpolated_input") != NULL,
            "cull distance count %" PRIu32
            ": the NIR must interpolate the cull quantities",
            counts[i]);
      CHECK(strstr(text, "load_barycentric_at_offset") != NULL,
            "cull distance count %" PRIu32
            ": the NIR must evaluate the quantities at offsets",
            counts[i]);
      CHECK(strstr(text, "ddx") == NULL && strstr(text, "ddy") == NULL,
            "cull distance count %" PRIu32
            ": the NIR must not take screen space derivatives",
            counts[i]);
      CHECK(strstr(text, "load_push_constant") != NULL,
            "cull distance count %" PRIu32
            ": the count must come from a sysval push constant",
            counts[i]);

      util_dynarray_fini(&binary);
      ralloc_free(mem_ctx);
   }

   /* 两个都开：合计 8 个的几种分法（个数是绘制状态，替身按分法给） */
   static const struct {
      uint32_t clip, cull;
   } both[] = {{8, 0}, {4, 4}, {5, 3}, {0, 8}};

   for (unsigned i = 0; i < ARRAY_SIZE(both); i++) {
      void *mem_ctx = ralloc_context(NULL);
      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      char *text = NULL;

      fs_compile_for_test(true, true, both[i].clip, both[i].cull, &binary,
                          &text, NULL, mem_ctx);

      CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
            "clip %" PRIu32 " + cull %" PRIu32
            ": the fragment shader must compile to a binary",
            both[i].clip, both[i].cull);
      CHECK(strstr(text, "load_interpolated_input") != NULL,
            "clip %" PRIu32 " + cull %" PRIu32
            ": the NIR must interpolate the distances",
            both[i].clip, both[i].cull);

      util_dynarray_fini(&binary);
      ralloc_free(mem_ctx);
   }

   /* 应用自身的 compact 数组与动态下标也走完整后端编译。 */
   {
      void *mem_ctx = ralloc_context(NULL);
      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      char *text = NULL;
      nir_shader *fs = build_fs_with_distances(5, 3, true);

      nir_gather_clip_cull_distance_sizes_from_vars(fs);
      CHECK(nir_merge_clip_cull_distance_vars(fs),
            "dynamic application FS: vk_nir merge must report progress");
      fs_compile(fs, true, true, 5, 3, &binary, &text, NULL, mem_ctx);

      CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
            "dynamic application FS: clip 5 + cull 3 must compile");
      CHECK(strstr(text, "load_interpolated_input") != NULL,
            "dynamic application FS: application and injected inputs must lower");

      util_dynarray_fini(&binary);
      ralloc_free(mem_ctx);
   }
}

/* 用例 5：个数门槛用上了（个数 1 时只看第一个距离）。纯 NIR 层面的形态核对：替身
 * 个数换成 1 后，门槛与比较仍在。 */
static void
test_fs_count_gates(void)
{
   for (unsigned i = 0; i < 2; i++) {
      const bool cull_only = i == 1;
      void *mem_ctx = ralloc_context(NULL);
      nir_shader *fs = build_fs();

      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);
      pan_preprocess_nir(fs, BOARD_GPU_ID);
      (void)panvk_nir_lower_fs_clip_distances(fs, &layout, !cull_only,
                                              cull_only);
      nir_assign_io_var_locations(fs, nir_var_shader_in);
      nir_assign_io_var_locations(fs, nir_var_shader_out);
      nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);

      struct alu_stats stats;

      collect_alu_stats(fs, &stats);

      /* 替身之前：8 个门槛在 NIR 里 */
      CHECK(stats.ult_with_count == 8,
            "%s: 8 count gates must be in the NIR, got %u",
            cull_only ? "cull" : "clip", stats.ult_with_count);

      ralloc_free(fs);
      ralloc_free(mem_ctx);
   }
}
/* 用例 6：能力不打开时片段着色器的二进制与基线逐字节相同。
 *
 * "基线"是能力关闭时驱动的编法：fs_compile_baseline 把次序逐条抄在这里并
 * 冻结。这条路径不调裁剪与剔除降低的任何一步——既不调
 * panvk_nir_lower_fs_clip_distances，也不做个数替身——掩码给 0，编出来的就是"能力
 * 关闭时的起点"。
 *
 * 冻结的意思是不要往这里加调用。驱动在 FS 路径上加了东西，应改上面 fs_compile 的
 * 镜像并让这条用例报出两边的二进制不同；往这里加一条，等于放行该次改动。
 */
static void
fs_compile_baseline(nir_shader *fs, struct util_dynarray *binary)
{
   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                    nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   pan_nir_lower_fs_outputs(fs, false);

   /* 不打开能力，两个阶段排 varying 用的掩码都是 0 */
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .fixed_varying_mask = 0,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(fs, BOARD_GPU_ID);
   pan_shader_compile(fs, &inputs, binary, &info);

   ralloc_free(fs);
}

static void
test_fs_binary_without_clip_cull(void)
{
   void *mem_ctx = ralloc_context(NULL);
   struct util_dynarray baseline = UTIL_DYNARRAY_INIT;
   struct util_dynarray current = UTIL_DYNARRAY_INIT;
   struct util_dynarray on = UTIL_DYNARRAY_INIT;
   char *text_current = NULL;
   char *text_on = NULL;

   /* 进驱动预处理之前的一份，三条路径都从这里出发 */
   nir_shader *fs = build_fs();

   fs_compile_baseline(nir_shader_clone(mem_ctx, fs), &baseline);
   fs_compile(nir_shader_clone(mem_ctx, fs), false, false, 0, 0, &current,
              &text_current, NULL, mem_ctx);
   fs_compile(nir_shader_clone(mem_ctx, fs), true, true, 8, 8, &on, &text_on,
              NULL, mem_ctx);

   ralloc_free(fs);

   const size_t baseline_size = util_dynarray_num_elements(&baseline, uint8_t);
   const size_t current_size = util_dynarray_num_elements(&current, uint8_t);
   const size_t on_size = util_dynarray_num_elements(&on, uint8_t);

   CHECK(baseline_size > 0,
         "the pre-T4 baseline fragment shader must compile to a binary");

   CHECK(current_size == baseline_size && baseline_size > 0 &&
            memcmp(util_dynarray_element(&current, uint8_t, 0),
                   util_dynarray_element(&baseline, uint8_t, 0),
                   baseline_size) == 0,
         "without the capability the binary must be byte identical to the "
         "pre-T4 baseline (%zu vs %zu bytes)",
         current_size, baseline_size);

   CHECK(!strstr(text_current, "load_interpolated_input") ||
            strstr(text_current, "gl_ClipDistance") == NULL,
         "without the capability the NIR must not read clip distances");
   CHECK(count_fs_discards_from_text(text_current) == 0,
         "without the capability the NIR must not contain a discard");
   CHECK(strstr(text_current, "gl_ClipDistance") == NULL,
         "without the capability the NIR must not declare clip inputs");
   CHECK(strstr(text_current, "gl_CullDistance") == NULL,
         "without the capability the NIR must not declare cull inputs");

   CHECK(on_size != current_size ||
            memcmp(util_dynarray_element(&current, uint8_t, 0),
                   util_dynarray_element(&on, uint8_t, 0), current_size) != 0,
         "enabling the capability must change the binary");
   CHECK(count_fs_discards_from_text(text_on) > 0,
         "with the capability the NIR must contain a discard");
   CHECK(strstr(text_on, "load_interpolated_input") != NULL,
         "with the capability the NIR must interpolate the clip distances");

   util_dynarray_fini(&baseline);
   util_dynarray_fini(&current);
   util_dynarray_fini(&on);
   ralloc_free(mem_ctx);
}

/* ===================== 用例 7：驱动内部的片元着色器不加判断 ===================== */

/* vk_meta 把缓冲拷到图像的片元着色器按这个算式取缓冲偏移（vk_meta_copy_fill_update.c
 * 的 copy_img_buf_addr，二维图像）：像素坐标减去区域原点，再乘行距与块字节数，
 * 全程 32 位无符号。 */
static uint32_t
meta_copy_buf_offset(int32_t px, int32_t py, int32_t region_x, int32_t region_y,
                     uint32_t row_stride, uint32_t blk_size)
{
   return (uint32_t)(py - region_y) * row_stride +
          (uint32_t)(px - region_x) * blk_size;
}

/* 与 vk_meta 的 build_buffer_to_image_fs 同一个形状：像素坐标减区域原点、按上面的
 * 算式算偏移、从 64 位地址读一个纹素、写颜色输出。行距、缓冲地址与区域原点从推常量
 * 读。像素坐标取 load_pixel_coord（整数），vk_meta 取的是 f2u32(load_frag_coord)，
 * 两者的值相同。internal 为假时当作应用写的同形状着色器。 */
static nir_shader *
build_meta_copy_fs(bool internal)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "vk-meta-copy-buffer-to-image-frag");
   nir_shader *nir = b.shader;

   nir->info.internal = internal;
   nir->info.outputs_written |= BITFIELD_BIT(FRAG_RESULT_DATA0);

   nir_variable *out = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_FragData[0]");
   out->data.location = FRAG_RESULT_DATA0;

   nir_def *pixel = nir_u2u32(&b, nir_load_pixel_coord(&b));
   nir_def *row_stride =
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 0), .base = 0);
   nir_def *addr_lo =
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 8), .base = 0);
   nir_def *addr_hi =
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 12), .base = 0);
   nir_def *region_x =
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 16), .base = 0);
   nir_def *region_y =
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 20), .base = 0);

   nir_def *x = nir_isub(&b, nir_channel(&b, pixel, 0), region_x);
   nir_def *y = nir_isub(&b, nir_channel(&b, pixel, 1), region_y);
   nir_def *offset =
      nir_iadd(&b, nir_imul(&b, y, row_stride), nir_imul_imm(&b, x, 4));
   nir_def *addr = nir_iadd(&b, nir_pack_64_2x32_split(&b, addr_lo, addr_hi),
                            nir_u2u64(&b, offset));
   nir_def *texel = nir_load_global(&b, 1, 32, addr, .align_mul = 4);

   nir_store_var(&b, out, nir_unpack_unorm_4x8(&b, texel), 0xf);

   nir_validate_shader(nir, "after building the copy fragment shader");
   return nir;
}

/* 驱动内部的片元着色器在应用打开裁剪与剔除距离两个能力时不加判断；应用写的同
 * 形状着色器加判断，但不因此要求辅助线程。
 *
 * 带屏幕空间导数的着色器 contains_barrier 为真，驱动据此在着色器程序描述符里置
 * requires_helper_threads：2x2 像素块里没被图元覆盖的像素也执行一遍。缓冲到图像
 * 拷贝的片元着色器在这些像素上按区域之外的坐标读缓冲。
 */
static void
test_fs_internal_shader_untouched(void)
{
   /* 开发板实测设备丢失的两组输入，按上面的算式复算辅助线程读的偏移。
    *
    * dEQP-VK.api.copy_and_blit.core.buffer_to_image.2d_images.regions_rgba8_uint：
    * 64x64 的 RGBA8 图像，缓冲 64*64 个像素；第 4 个区域原点 (29,32)、4x4，行距
    * 16 字节。原点的横坐标是奇数，像素 (28,32) 与区域的第一个像素同在一个 2x2
    * 块里：偏移是 -4，回绕成 4 GiB 差 4 字节。 */
   {
      const uint32_t buf_size = 64 * 64 * 4;
      const uint32_t off = meta_copy_buf_offset(28, 32, 29, 32, 4 * 4, 4);

      CHECK(off == 0xfffffffcu && off >= buf_size,
            "regions: the helper pixel left of an odd origin must read far "
            "outside the buffer, got offset 0x%x",
            off);
   }

   /* dEQP-VK.glsl.texture_functions.query.texturequerylevels.sampler2darray_fixed_
    * fragment，Image size 100x128 with 32 layers，Base level 2：三级（100x128、
    * 50x64、25x32）乘 32 层逐层上传，缓冲 2150400 字节，正好 525 页。最后一个区域
    * 是第 2 级第 31 层，25x32，行距 100 字节，起点在缓冲末尾前 3200 字节。宽度是
    * 奇数，像素 (25,31) 与区域的最后一个像素同在一个 2x2 块里：偏移 3200，正好是
    * 缓冲末尾，落在下一页。Base level 0 与 1 两轮的最后一个区域宽 100 与 50，没有
    * 这样的像素。 */
   {
      const uint32_t level_bytes[3] = {100 * 128 * 4, 50 * 64 * 4, 25 * 32 * 4};
      const uint32_t buf_size =
         (level_bytes[0] + level_bytes[1] + level_bytes[2]) * 32;
      const uint32_t region_start = buf_size - level_bytes[2];
      const uint32_t off = meta_copy_buf_offset(25, 31, 0, 0, 25 * 4, 4);

      CHECK(buf_size == 2150400 && buf_size % 4096 == 0,
            "querylevels: the staging buffer must end on a page boundary");
      CHECK(region_start + off == buf_size,
            "querylevels: the helper pixel right of an odd width must read "
            "the first byte past the buffer, got 0x%x of 0x%x",
            region_start + off, buf_size);
   }

   nir_shader *internal_fs = build_meta_copy_fs(true);
   nir_shader *app_fs = build_meta_copy_fs(false);

   CHECK(!panvk_fs_wants_clip_cull_checks(internal_fs, true, true),
         "driver-internal fragment shaders must not get the checks");
   CHECK(panvk_fs_wants_clip_cull_checks(app_fs, true, true),
         "application fragment shaders must get the checks");
   CHECK(!panvk_fs_wants_clip_cull_checks(app_fs, false, false),
         "without the capabilities no shader gets the checks");

   ralloc_free(internal_fs);
   ralloc_free(app_fs);

   /* 按驱动的次序降低两份（panvk_vX_shader.c 的片元一支，到 panvk_lower_nir 末尾
    * 的 nir_shader_gather_info 为止）。驱动把 needs_coarse_quad_helper_invocations
    * 记成 contains_barrier（pan_shader_update_info），再写进着色器程序描述符的
    * requires_helper_threads。两份都不能要求辅助线程、不能有导数；内部的一份
    * 没有丢弃，应用写的同形状着色器照旧加判断（有丢弃）。 */
   for (unsigned i = 0; i < 2; i++) {
      const bool internal = i == 0;
      const char *what = internal ? "internal" : "application";
      nir_shader *fs = build_meta_copy_fs(internal);

      nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                       nir_var_shader_out);
      pan_preprocess_nir(fs, BOARD_GPU_ID);

      if (panvk_fs_wants_clip_cull_checks(fs, true, true))
         (void)panvk_nir_lower_fs_clip_distances(fs, &layout, true, true);

      nir_assign_io_var_locations(fs, nir_var_shader_in);
      nir_assign_io_var_locations(fs, nir_var_shader_out);
      nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);
      nir_shader_gather_info(fs, nir_shader_get_entrypoint(fs));

      const unsigned derivatives = count_intrinsics(fs, nir_intrinsic_ddx) +
                                   count_intrinsics(fs, nir_intrinsic_ddy);
      const unsigned discards = count_fs_discards(fs);

      CHECK(!fs->info.fs.needs_coarse_quad_helper_invocations,
            "%s copy shader: helper invocations must not be required", what);
      CHECK(derivatives == 0, "%s copy shader: got %u derivative(s)", what,
            derivatives);
      CHECK((discards > 0) == !internal, "%s copy shader: got %u discard(s)",
            what, discards);
      CHECK(count_intrinsics(fs, nir_intrinsic_load_global) == 1,
            "%s copy shader: the buffer read must stay", what);

      ralloc_free(fs);
   }
}

/* 用例 8：剔除判断不让片元着色器要求辅助线程，判据仍等价于"所有顶点都在外侧"。 */

/* 按驱动的次序编一份片元着色器（个数替身取 1），返回编译器报的 contains_barrier：
 * 驱动把它写进着色器程序描述符的 requires_helper_threads。 */
static bool
fs_requires_helper_threads(nir_shader *fs, bool clip_enabled, bool cull_enabled)
{
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   fs_compile(fs, clip_enabled, cull_enabled, 1, 1, &binary, NULL, &info,
              NULL);

   CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
         "the fragment shader must compile to a binary");
   util_dynarray_fini(&binary);

   return info.contains_barrier;
}

/* 应用自己用导数的片元着色器：输出是输入的 x 方向导数。 */
static nir_shader *
build_fs_with_derivative(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk fs application derivative");
   nir_shader *nir = b.shader;

   nir->info.internal = false;
   nir->info.inputs_read |= VARYING_BIT_VAR(0);
   nir->info.outputs_written |= BITFIELD_BIT(FRAG_RESULT_DATA0);

   nir_variable *color =
      nir_variable_create(nir, nir_var_shader_in, glsl_vec4_type(), "color");
   color->data.location = VARYING_SLOT_VAR0;

   nir_variable *out = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "frag_color");
   out->data.location = FRAG_RESULT_DATA0;

   nir_store_var(&b, out, nir_ddx(&b, nir_load_var(&b, color)), 0xf);

   return nir;
}

/* 屏幕上的仿射函数：三个顶点上的值是 w[]，在点 (x, y) 求值。三角形取开发板实测
 * 设备丢失的那个拷贝区域（原点 (29,32)、4x4）的左上一半：(29,32)、(33,32)、(29,36)。
 * 坐标与权重都是 1/64 的整数倍，下面的运算在 float 里没有舍入。 */
static float
affine_at(const float w[3], float x, float y)
{
   const float b1 = (x - 29.0f) / 4.0f;
   const float b2 = (y - 32.0f) / 4.0f;
   const float b0 = 1.0f - b1 - b2;

   return b0 * w[0] + b1 * w[1] + b2 * w[2];
}

/* 驱动的判据：像素中心与两个偏移点上都为 0。 */
static bool
cull_check_discards(const float w[3], float x, float y)
{
   return affine_at(w, x, y) == 0.0f &&
          affine_at(w, x + PANVK_CULL_PROBE_OFFSET, y) == 0.0f &&
          affine_at(w, x, y + PANVK_CULL_PROBE_OFFSET) == 0.0f;
}

static void
test_fs_cull_without_helper_threads(void)
{
   /* 不用导数、不丢弃的应用片元着色器：四种能力组合下都不要求辅助线程。 */
   static const struct {
      bool clip, cull;
   } caps[] = {{false, false}, {true, false}, {false, true}, {true, true}};

   for (unsigned i = 0; i < ARRAY_SIZE(caps); i++) {
      CHECK(!fs_requires_helper_threads(build_fs(), caps[i].clip, caps[i].cull),
            "plain application FS (clip %d, cull %d) must not require helper "
            "threads",
            caps[i].clip, caps[i].cull);
   }

   /* 应用自己读距离数组（紧凑数组、动态下标）的片元着色器同样不要求。 */
   {
      nir_shader *fs = build_fs_with_distances(5, 3, true);

      nir_gather_clip_cull_distance_sizes_from_vars(fs);
      (void)nir_merge_clip_cull_distance_vars(fs);
      CHECK(!fs_requires_helper_threads(fs, true, true),
            "application FS reading distances must not require helper threads");
   }

   /* 应用自己用导数的片元着色器不受影响：能力开或不开都要求辅助线程。 */
   CHECK(fs_requires_helper_threads(build_fs_with_derivative(), false, false),
         "an application FS with a derivative must require helper threads");
   CHECK(fs_requires_helper_threads(build_fs_with_derivative(), true, true),
         "an application FS with a derivative must still require helper "
         "threads with the capabilities on");

   /* 判据的算例。偏移在设备报的 interpolateAtOffset 范围内、是 1/256 的整数倍。 */
   CHECK(PANVK_CULL_PROBE_OFFSET > 0.0f && PANVK_CULL_PROBE_OFFSET <= 0.5f &&
            PANVK_CULL_PROBE_OFFSET * 256.0f ==
               (float)(int)(PANVK_CULL_PROBE_OFFSET * 256.0f),
         "the probe offset must be a 1/256 step within [0, 0.5]");

   /* 三个顶点各自在内侧（1）或外侧（0）的 8 种组合，在图元内部、三条边上与三个
    * 顶点上各判一次：只有三个顶点都在外侧时丢弃。边与顶点上的点是只看一个点会
    * 判错的位置：对面顶点的权重是 0。 */
   static const float points[][2] = {
      {30.0f, 33.0f},                                 /* 内部 */
      {31.0f, 32.0f}, {29.0f, 34.0f}, {31.0f, 34.0f}, /* 三条边 */
      {29.0f, 32.0f}, {33.0f, 32.0f}, {29.0f, 36.0f}, /* 三个顶点 */
   };

   for (unsigned mask = 0; mask < 8; mask++) {
      const float w[3] = {(mask & 1) ? 1.0f : 0.0f, (mask & 2) ? 1.0f : 0.0f,
                          (mask & 4) ? 1.0f : 0.0f};

      for (unsigned p = 0; p < ARRAY_SIZE(points); p++) {
         const bool discards =
            cull_check_discards(w, points[p][0], points[p][1]);

         CHECK(discards == (mask == 0),
               "inside mask 0x%x at (%g,%g): discard must be %d, got %d", mask,
               points[p][0], points[p][1], mask == 0, discards);
      }
   }

   /* 只看一个点会判错的一例：只有顶点 0 在内侧，片元在它对面的边上。 */
   {
      const float w[3] = {1.0f, 0.0f, 0.0f};

      CHECK(affine_at(w, 31.0f, 34.0f) == 0.0f,
            "on the edge opposite the only inside vertex the quantity is 0");
      CHECK(!cull_check_discards(w, 31.0f, 34.0f),
            "the fragment on that edge must be kept");
   }
}

/* 距离个数取自哪个阶段（panvk_clip_cull_count_stage）。输入取实际会出现的四种
 * 绑定组合：
 *   - 只有顶点着色器：普通绘制；
 *   - 顶点与域着色器、没有几何着色器：DXVK 把 D3D11 域着色器的 SV_ClipDistance
 *     翻成域着色器写 gl_ClipDistance，顶点着色器不写；vkgeom 的
 *     tess-clip-tes-only 同一形状。CTS clipping.user_defined.clip_distance.vert_tess.*
 *     的顶点着色器也写同样个数，所以测不出取错阶段；
 *   - 顶点、域与几何着色器：几何着色器在最后；
 *   - 顶点与几何着色器（含驱动内部的直通与多边形模式几何着色器）。 */
static void
test_count_stage(void)
{
   CHECK(panvk_clip_cull_count_stage(false, false) == MESA_SHADER_VERTEX,
         "count stage: VS only must take the VS");
   CHECK(panvk_clip_cull_count_stage(false, true) == MESA_SHADER_TESS_EVAL,
         "count stage: VS + TES without a GS must take the TES");
   CHECK(panvk_clip_cull_count_stage(true, true) == MESA_SHADER_GEOMETRY,
         "count stage: VS + TES + GS must take the GS");
   CHECK(panvk_clip_cull_count_stage(true, false) == MESA_SHADER_GEOMETRY,
         "count stage: VS + GS must take the GS");
}

int
main(void)
{
   /* 顶点阶段的用例要建数组类型（glsl_array_type），它走 glsl 类型缓存；先引用
    * 一次单例，结束时释放（同 panvk_nir_lower_poly_test.c 的做法）。 */
   glsl_type_singleton_init_or_ref();

   test_mask_and_slots();
   fflush(stdout);
   test_vs_compact_to_vec4s();
   fflush(stdout);
   test_vs_cull_distances();
   fflush(stdout);
   test_mesh_clip_cull_distances();
   fflush(stdout);
   test_gs_clip_cull_shapes();
   fflush(stdout);
   test_fs_application_distances();
   fflush(stdout);
   test_fs_clip_nir();
   fflush(stdout);
   test_fs_compile_counts();
   fflush(stdout);
   test_fs_count_gates();
   fflush(stdout);
   test_fs_binary_without_clip_cull();
   fflush(stdout);
   test_fs_internal_shader_untouched();
   fflush(stdout);
   test_fs_cull_without_helper_threads();
   fflush(stdout);
   test_count_stage();
   fflush(stdout);

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
