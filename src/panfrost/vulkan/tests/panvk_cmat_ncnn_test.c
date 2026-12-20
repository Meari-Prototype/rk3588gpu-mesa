/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * ncnn 真正用到的协作矩阵组合的主机单测（第二层：形状 × 指针目标 × 累加类型 × 布局）。
 *
 * 第一层是 panvk_cmat_lower_test.c：布局自洽、NIR 结构计数、六份样本的端到端编译、
 * 开发板探针的 12 项执行，以及 f16 累加矩阵的位宽。它的第 6 项只覆盖了 ncnn 的两种
 * 形状（4×8×8、16×32×32）在一种取法下的结果：A、B 走 uvec2、累加矩阵走 uint 且是
 * f16。这里把 ncnn 的 *_cm.comp 一族（src/layer/vulkan/shader 下的 *_cm.comp）里真正出现
 * 的组合逐项列出来测：
 *
 *   形状：
 *     - 4×8×8 与 16×32×32：panvk 为 f16 报的两组属性
 *       （panvk_physical_device.c 的六组）。ncnn 的卷积一族不要 M % 8 == 0
 *       （convolution_vulkan.cpp 的卷积分支只判 coopmat_M 是否为 0），gemm 一族要
 *       （gemm_vulkan.cpp 判 coopmat_M/N/K % 8），所以 4×8×8 是卷积实际会选的
 *       一组，16×32×32 是 gemm 选的那一组。
 *     - 8×8×16 与 16×8×16：ncnn 自己在 gpu.cpp:1576-1604 里按 M/N/K ∈ {8,16} 认的
 *       形状（换成别的驱动报这几组时走的就是它们）。
 *     - s8/u8 4×16×16：panvk 为 8 位整数报的一组，ncnn 的 gemm_int8_cm.comp 与
 *       convolution_gemm_int8_cm.comp 走这一组。
 *     没有一例的 M、N、K 不是 4 的倍数：降低按 4×4 分块，
 *     nir_lower_cooperative_matrix.c:100 有 assert(desc.rows % split_rows == 0)，
 *     这样的形状进不了降低，ncnn 也不会问（它只问属性表里报的组）。
 *
 *   累加矩阵的元素类型：f32（panvk 报的 CType/ResultType）与 f16（ncnn 打
 *     NCNN_fp16_arithmetic 时 sum 声明成 afp = float16_t，板上 T489 的 NIR 转储里
 *     就是 function_temp float16_t），8 位整数是 s32/u32（int/uint 累加）。
 *
 *   缓冲的指针目标（ncnn 的 *_cm.comp 里 coopMatLoad/Store 的第一个参数的类型）：
 *     - uvec2：四个半精度一个目标，gemm_cm.comp:57-60 与各卷积的 tmp_a/tmp_b/tmp_o；
 *     - uint：两个字四个半精度，gemm_cm.comp:59 的 C_blob（sfp 在 fp16p 时是 uint，
 *       gemm_cm.comp:252 与 256 用行距 0 的列主序把它当"每行一个值"读）；
 *     - float16_t：半精度逐元素数组，探针 cmat_f16.comp 的取法；
 *     - float：f32 逐元素数组，sdpa_fa_cm.comp:65 的 tmp_s 与 smem_correction；
 *     - uvec4：八个半精度一个目标，sdpa_fa_cm.comp:60-61 的 tmp_q/tmp_k；
 *     - int：一个 int32（四个 int8），gemm_int8_cm.comp:80-81 的 tmp_a/tmp_b 与
 *       探针 cmat_s8.spvasm 的 C；
 *     - ivec4：四个 int32 累加元素，gemm_int8_cm.comp:82 的 tmp_o。
 *
 *   行主序与列主序：ncnn 每个矩阵都两种都取（A 见 gemm_cm.comp:1693 行与 1703 列，
 *     B 见 1743 行与 1760 列，累加矩阵的 store 见 3608 列与 3636 行）。
 *
 * 每例的期望值按精确整数和算：配方（cmat_recipe.h，与板上探针 vkcompute -cmat 同一
 * 份）取的整数在 f16 里精确、乘积与和在 f32 与 32 位整数里精确，于是主机可以直算
 * "C + Σ A×B" 再取位模式，与降低后执行的结果逐位比。
 *
 * 与 panvk_cmat_lower_test.c 的关系：本文件不碰它的样本与配方（都已验收），
 * 只照它的次序把驱动的降低流程走一遍（vk_nir_cleanup → pan_preprocess_nir →
 * panvk_nir_lower_cooperative_matrix → panvk_nir_lower_cmat_emul →
 * nir_lower_explicit_io → pan_postprocess_nir，再一轮 pan_optimize_nir），
 * 用 tests/panvk_nir_simt.c 在 16 个线程上执行。
 *
 * 为什么不用 SPIR-V：这些组合的差别在"缓冲的指针目标类型"与"每个矩阵各自的布局"，
 * 每多一种就要多一份 .spv 样本，而 cmat_shaders/ 下的样本与 cmat_recipe.h 一并不在
 * 本次可改的范围内。所以这里用 nir_builder 直接建同形的 NIR：SSBO 的指针是 64 位
 * 全局地址上的 deref_cast（与 spirv_to_nir 在 nir_address_format_64bit_global 下
 * 给描述符取址的形式相同），协作矩阵的 cmat_load/cmat_store/cmat_muladd 与上游
 * 降低的输入逐字段相同。
 */
// 文档：VK-CMD-CMAT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panvk_nir.h"

/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "util/half_float.h"

/* 输入配方与 f16 的期望编码：与板上的探针 vkcompute -cmat 同一份。 */
#include "cmat_recipe.h"
#include "panvk_nir_simt.h"

/* 离线编译的设备：Mali-G610（v10），与其它 panvk 主机单测相同。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

/* 开发板报的 subgroupSize（pan_subgroup_size，v9 起是 16）。 */
#define SUBGROUP 16

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

#define ROW GLSL_MATRIX_LAYOUT_ROW_MAJOR
#define COL GLSL_MATRIX_LAYOUT_COLUMN_MAJOR

/* ---- 缓冲的指针目标 -------------------------------------------------------- */

enum ptr_kind {
   PK_F16,   /* float16_t：半精度逐元素（ncnn 的 sfp 数组、探针 cmat_f16.comp） */
   PK_F32,   /* float：f32 逐元素（ncnn sdpa 的 tmp_s、smem_correction） */
   PK_UINT,  /* uint：两个半精度一个字（ncnn fp16p 的 C_blob） */
   PK_UVEC2, /* uvec2：四个半精度（ncnn 的 tmp_a/tmp_b/tmp_o） */
   PK_UVEC4, /* uvec4：八个半精度（ncnn sdpa 的 tmp_q/tmp_k） */
   PK_I32,   /* int：四个 int8（ncnn int8 的 sint8vec4）或一个 int32 累加元素 */
   PK_IVEC4, /* ivec4：四个 int32 累加元素（ncnn int8 的 tmp_o） */
   PK_KIND_COUNT,
};

static const struct glsl_type *
ptr_type(enum ptr_kind kind)
{
   switch (kind) {
   case PK_F16:
      return glsl_float16_t_type();
   case PK_F32:
      return glsl_float_type();
   case PK_UINT:
      return glsl_uint_type();
   case PK_UVEC2:
      return glsl_vector_type(GLSL_TYPE_UINT, 2);
   case PK_UVEC4:
      return glsl_vector_type(GLSL_TYPE_UINT, 4);
   case PK_I32:
      return glsl_int_type();
   case PK_IVEC4:
      return glsl_vector_type(GLSL_TYPE_INT, 4);
   default:
      UNREACHABLE("invalid pointer target kind");
   }
}

static const unsigned ptr_bytes[PK_KIND_COUNT] = {
   [PK_F16] = 2, [PK_F32] = 4, [PK_UINT] = 4, [PK_UVEC2] = 8,
   [PK_UVEC4] = 16, [PK_I32] = 4, [PK_IVEC4] = 16,
};

/* ---- 组合表 ---------------------------------------------------------------- */

/* A、B 的元素类型（8 位整数按 ncnn 的 sint8vec4 取）。 */
enum op_kind { OP_F16, OP_S8, OP_U8 };

/* 累加矩阵（C 与 D）的元素类型。 */
enum acc_kind { ACC_F32, ACC_F16, ACC_S32, ACC_U32 };

struct ncnn_case {
   const char *name;
   enum op_kind op;
   enum acc_kind acc;
   unsigned m, n, k;
   /* A（M×K）、B（K×N）、C（M×N）、D（M×N）的缓冲指针目标。 */
   enum ptr_kind pa, pb, pc, pd;
   /* 四个矩阵各自的布局：ncnn 里 A、B、C、D 各取各的。 */
   enum glsl_matrix_layout la, lb, lc, ld;
   /* C 的缓冲是"每行一个值"的向量（列主序 + 行距 0），ncnn 的
    * gemm_cm.comp:252 与 sdpa_fa_cm.comp:430 这样读 bias 与 correction。 */
   bool c_row_vector;
};

/* 指针目标的位宽不小于元素位宽：Vulkan 规定协作矩阵的每个元素按指针目标的分量取，
 * 16 位的元素可以从 32 位整数目标里读（两个字四个半精度），反过来不行——f32 的累加
 * 元素（4 字节）从 float16_t 目标（2 字节）读时，行距按目标换算后一行只走 n × 2 字节，
 * 相邻两行会叠在一起（本测第一版就是这样的组合，得到重叠读的错值）。ncnn 也不会这样
 * 取：f32 累加只从 float 数组或 uint（打包的半精度）读，f16 累加才从 float16_t 读。
 * 所以下面 f32 累加的例子里 C 与 D 的目标都是 float，f16 累加的例子才用半精度/整数的
 * 目标。 */
static const struct ncnn_case ncnn_cases[] = {
   /* f16 操作数、f32 累加：panvk 报的 CType 是 float32，ncnn 没开
    * NCNN_fp16_arithmetic 时 sum 就是 float。 */
   { "f16_uvec2_f32acc_16x32x32_row", OP_F16, ACC_F32, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, ROW, ROW, COL, ROW, false },
   { "f16_uvec2_f32acc_16x32x32_col", OP_F16, ACC_F32, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, COL, COL, ROW, COL, false },
   /* gemm 的 transA 分支：A 列主序、B 行主序（gemm_cm.comp:1703 与 1743）。 */
   { "f16_uvec2_f32acc_16x32x32_atrans", OP_F16, ACC_F32, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, COL, ROW, COL, ROW, false },
   /* 卷积实际会选的一组（M = 4）。 */
   { "f16_uvec2_f32acc_4x8x8_row", OP_F16, ACC_F32, 4, 8, 8,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, ROW, ROW, COL, ROW, false },
   { "f16_uvec2_f32acc_4x8x8_col", OP_F16, ACC_F32, 4, 8, 8,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, COL, COL, ROW, COL, false },
   /* ncnn 在 gpu.cpp 里认的另外两组形状：K 只有 8，N 也只有 8。 */
   { "f16_uvec2_f32acc_8x8x16_row", OP_F16, ACC_F32, 8, 8, 16,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, ROW, ROW, COL, ROW, false },
   { "f16_uvec2_f32acc_16x8x16_col", OP_F16, ACC_F32, 16, 8, 16,
     PK_UVEC2, PK_UVEC2, PK_F32, PK_F32, COL, COL, ROW, COL, false },
   /* sdpa：Q 从 uvec4（八个半精度一个目标）行主序读、K 列主序读，
    * 累加矩阵与结果走 float 数组（sdpa_fa_cm.comp:60-66/234/243/273）。 */
   { "f16_uvec4_f32acc_16x32x32_row", OP_F16, ACC_F32, 16, 32, 32,
     PK_UVEC4, PK_UVEC4, PK_F32, PK_F32, ROW, COL, COL, ROW, false },
   /* 探针 cmat_f16.comp 的取法：A、B、C 都是逐元素半精度/单精度数组。 */
   { "f16_f16scalar_f32acc_16x32x32_row", OP_F16, ACC_F32, 16, 32, 32,
     PK_F16, PK_F16, PK_F32, PK_F32, ROW, ROW, COL, ROW, false },

   /* f16 操作数、f16 累加：ncnn 开 NCNN_fp16_arithmetic 时 sum 是 float16_t，
    * 存回 tmp_o（uvec2）再用 coopMatLoad 读回来（gemm_cm.comp:331/3608）。 */
   { "f16_uvec2_f16acc_16x32x32_row", OP_F16, ACC_F16, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_UVEC2, PK_UVEC2, ROW, ROW, ROW, ROW, false },
   { "f16_uvec2_f16acc_16x32x32_col", OP_F16, ACC_F16, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_UVEC2, PK_UVEC2, COL, COL, COL, COL, false },
   /* bias 的取法：C 走 uint、列主序、行距 0（每行一个值），结果写 uvec4。 */
   { "f16_uint_f16acc_bias_16x32x32", OP_F16, ACC_F16, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_UINT, PK_UVEC4, ROW, ROW, COL, ROW, true },
   /* 同一条 bias 取法，但 sfp 是 float16_t 一档（NCNN_fp16_storage 打开时
    * gemm_cm.comp:252 走的就是这一支）：C 走 float16_t、列主序、行距 0。 */
   { "f16_f16scalar_f16acc_bias_16x32x32", OP_F16, ACC_F16, 16, 32, 32,
     PK_UVEC2, PK_UVEC2, PK_F16, PK_UVEC2, ROW, ROW, COL, ROW, true },

   /* 8 位整数：A、B 走 sint8vec4（一个 int 四个 int8），累加矩阵 s32/u32，
    * 结果是 ivec4（gemm_int8_cm.comp:80-82/273/282/454/462）。 */
   { "s8_int_s32_4x16x16_row", OP_S8, ACC_S32, 4, 16, 16,
     PK_I32, PK_I32, PK_I32, PK_IVEC4, ROW, ROW, ROW, ROW, false },
   { "s8_int_s32_4x16x16_col", OP_S8, ACC_S32, 4, 16, 16,
     PK_I32, PK_I32, PK_I32, PK_IVEC4, COL, COL, COL, COL, false },
   { "s8_int_s32_4x16x16_atrans", OP_S8, ACC_S32, 4, 16, 16,
     PK_I32, PK_I32, PK_I32, PK_IVEC4, COL, ROW, ROW, ROW, false },
   { "u8_int_u32_4x16x16_row", OP_U8, ACC_U32, 4, 16, 16,
     PK_I32, PK_I32, PK_I32, PK_IVEC4, ROW, ROW, ROW, ROW, false },
};

/* ---- 配方与期望编码 -------------------------------------------------------- */

/* 一例用的配方档：f16 操作数在 f16 累加时取 CMAT_RECIPE_F16ACC（累加矩阵本身是
 * fp16，每一步部分和都要是 fp16 里精确的整数），f32 累加时取 CMAT_RECIPE_F16。 */
static int
recipe_kind(const struct ncnn_case *c)
{
   switch (c->op) {
   case OP_S8:
      return CMAT_RECIPE_S8;
   case OP_U8:
      return CMAT_RECIPE_U8;
   case OP_F16:
   default:
      return c->acc == ACC_F16 ? CMAT_RECIPE_F16ACC : CMAT_RECIPE_F16;
   }
}

static int
case_a(const struct ncnn_case *c, unsigned r, unsigned col)
{
   return cmat_recipe_a(recipe_kind(c), r, col);
}

static int
case_b(const struct ncnn_case *c, unsigned k, unsigned col)
{
   return cmat_recipe_b(recipe_kind(c), k, col);
}

/* 累加矩阵的取值：浮点档用共用配方；整数档另给一组非零小整数——共用配方对整数
 * 类型给 0（板上探针的 s8/u8 从 0 累加），全 0 的 C 读错位置也看不出来。 */
static int
case_c(const struct ncnn_case *c, unsigned r, unsigned col)
{
   if (c->op == OP_S8)
      return (int)((r * 7u + col * 11u) % 61u) - 30;
   if (c->op == OP_U8)
      return (int)((r * 7u + col * 11u) % 61u);
   return cmat_recipe_c(recipe_kind(c), r, col);
}

/* 配方的整数值在 fp16 里是否精确，以及共用编码与 mesa 自己的 _mesa_float_to_half
 * 是否同值。两份实现分叉时（探针那份的编码只覆盖 9 个值时就分叉过），这里当场红。 */
static uint16_t
f16_bits(int v)
{
   const uint16_t want = _mesa_float_to_half((float)v);

   CHECK(cmat_recipe_f16_exact(v), "the recipe value %d is not exact in fp16", v);
   CHECK(cmat_recipe_f16_bits(v) == want,
         "the shared fp16 encoder gives 0x%04x for %d, _mesa_float_to_half gives "
         "0x%04x",
         cmat_recipe_f16_bits(v), v, want);
   return cmat_recipe_f16_bits(v);
}

static unsigned
op_bytes(enum op_kind op)
{
   return op == OP_F16 ? 2 : 1;
}

static enum glsl_base_type
op_base_type(enum op_kind op)
{
   switch (op) {
   case OP_S8:
      return GLSL_TYPE_INT8;
   case OP_U8:
      return GLSL_TYPE_UINT8;
   case OP_F16:
   default:
      return GLSL_TYPE_FLOAT16;
   }
}

static unsigned
acc_bytes(enum acc_kind acc)
{
   return acc == ACC_F16 ? 2 : 4;
}

static enum glsl_base_type
acc_base_type(enum acc_kind acc)
{
   switch (acc) {
   case ACC_F16:
      return GLSL_TYPE_FLOAT16;
   case ACC_S32:
      return GLSL_TYPE_INT;
   case ACC_U32:
      return GLSL_TYPE_UINT;
   case ACC_F32:
   default:
      return GLSL_TYPE_FLOAT;
   }
}

/* 一个 A/B 元素按类型写进缓冲。 */
static void
put_operand(uint8_t *buf, size_t off, enum op_kind op, int v)
{
   switch (op) {
   case OP_F16: {
      const uint16_t h = f16_bits(v);
      memcpy(buf + off, &h, 2);
      break;
   }
   case OP_S8:
   case OP_U8:
      buf[off] = (uint8_t)v;
      break;
   }
}

/* 一个累加元素的位模式。 */
static uint32_t
acc_bits(enum acc_kind acc, int64_t v)
{
   switch (acc) {
   case ACC_F16:
      return f16_bits((int)v);
   case ACC_S32:
   case ACC_U32:
      return (uint32_t)v;
   case ACC_F32:
   default: {
      const float f = (float)v;
      uint32_t bits;
      memcpy(&bits, &f, 4);
      return bits;
   }
   }
}

static void
put_acc(uint8_t *buf, size_t off, enum acc_kind acc, int v)
{
   const uint32_t bits = acc_bits(acc, v);

   memcpy(buf + off, &bits, acc_bytes(acc));
}

/* 元素 (行, 列) 在缓冲里的字节位置。行距以指针目标为单位：一个目标占 ptr_b 字节，
 * 元素本身占 elem_b 字节。降低就是这么换算的（panvk_nir_lower_cooperative_matrix.c
 * 的 lower_cmat_load_store：行距乘 ptr_size_B / elem_size_B 得到元素行距），
 * 所以这里按同一套"外层行号 × 目标字节数 + 内层下标 × 元素字节数"算。 */
static size_t
elem_off(enum glsl_matrix_layout layout, unsigned stride_pointee, unsigned ptr_b,
         unsigned elem_b, unsigned row, unsigned col)
{
   const unsigned outer = layout == ROW ? row : col;
   const unsigned inner = layout == ROW ? col : row;

   return (size_t)outer * stride_pointee * ptr_b + (size_t)inner * elem_b;
}

/* ---- 建 NIR ---------------------------------------------------------------- */

/* 一块 64 位全局地址上的缓冲（与 spirv_to_nir 在
 * nir_address_format_64bit_global 下给 SSBO 描述符取址的形式相同：描述符取址在
 * 驱动里换成缓冲基址，本测直接放基址常量）。 */
static nir_deref_instr *
buf_ptr(nir_builder *b, unsigned binding, enum ptr_kind kind)
{
   nir_def *base = nir_imm_int64(b, 0x102000000ull + 0x10000ull * binding);

   return nir_build_deref_cast(b, base, nir_var_mem_ssbo, ptr_type(kind), 0);
}

/* 一例的着色器：按 A、B、C 三个矩阵取数，做一条 cmat_muladd，把 D 写回。
 * 四个矩阵的缓冲指针目标与布局各取各的（ncnn 就是这么取的）。 */
static nir_shader *
build_case_shader(const struct ncnn_case *c, const char *name,
                  const unsigned *stride)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH), "%s",
      name);

   b.shader->info.workgroup_size[0] = SUBGROUP;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.cs.has_cooperative_matrix = true;

   const struct glsl_cmat_description a_desc = {
      .element_type = op_base_type(c->op),
      .scope = SCOPE_SUBGROUP,
      .rows = c->m,
      .cols = c->k,
      .use = GLSL_CMAT_USE_A,
   };
   const struct glsl_cmat_description b_desc = {
      .element_type = a_desc.element_type,
      .scope = SCOPE_SUBGROUP,
      .rows = c->k,
      .cols = c->n,
      .use = GLSL_CMAT_USE_B,
   };
   const struct glsl_cmat_description acc_desc = {
      .element_type = acc_base_type(c->acc),
      .scope = SCOPE_SUBGROUP,
      .rows = c->m,
      .cols = c->n,
      .use = GLSL_CMAT_USE_ACCUMULATOR,
   };

   nir_deref_instr *mat_a = nir_build_deref_var(
      &b, nir_local_variable_create(b.impl, glsl_cmat_type(&a_desc), "cmat_a"));
   nir_deref_instr *mat_b = nir_build_deref_var(
      &b, nir_local_variable_create(b.impl, glsl_cmat_type(&b_desc), "cmat_b"));
   nir_deref_instr *mat_c = nir_build_deref_var(
      &b, nir_local_variable_create(b.impl, glsl_cmat_type(&acc_desc), "cmat_c"));
   nir_deref_instr *mat_d = nir_build_deref_var(
      &b, nir_local_variable_create(b.impl, glsl_cmat_type(&acc_desc), "cmat_d"));

   nir_cmat_load(&b, &mat_a->def, &buf_ptr(&b, 0, c->pa)->def,
                 nir_imm_int(&b, stride[0]), .matrix_layout = c->la);
   nir_cmat_load(&b, &mat_b->def, &buf_ptr(&b, 1, c->pb)->def,
                 nir_imm_int(&b, stride[1]), .matrix_layout = c->lb);
   nir_cmat_load(&b, &mat_c->def, &buf_ptr(&b, 2, c->pc)->def,
                 nir_imm_int(&b, stride[2]), .matrix_layout = c->lc);

   /* 8 位整数要写明哪几个分量按有符号解释：ncnn 的 sint8vec4 两边都是有符号，
    * 累加与结果都是 int32；u8 一档全无符号。 */
   const nir_cmat_signed mask =
      c->op == OP_S8 ? (nir_cmat_signed)(NIR_CMAT_A_SIGNED | NIR_CMAT_B_SIGNED |
                                        NIR_CMAT_C_SIGNED | NIR_CMAT_RESULT_SIGNED)
      : c->op == OP_U8 ? (nir_cmat_signed)0
                       : (nir_cmat_signed)0;

   nir_cmat_muladd(&b, &mat_d->def, &mat_a->def, &mat_b->def, &mat_c->def,
                   .saturate = false, .cmat_signed_mask = mask);

   nir_cmat_store(&b, &buf_ptr(&b, 3, c->pd)->def, &mat_d->def,
                  nir_imm_int(&b, stride[3]), .matrix_layout = c->ld);

   return b.shader;
}

/* ---- 驱动同序的降低 -------------------------------------------------------- */

/* 与 vk_nir.c 相同的整理次序（Vulkan 运行库在驱动之前做的几步）。 */
static void
vk_nir_cleanup_for_test(nir_shader *nir)
{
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
}

static unsigned
count_cmat_intrinsics(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (strncmp(nir_intrinsic_infos[intr->intrinsic].name, "cmat_", 5) ==
                0)
               count++;
         }
      }
   }

   return count;
}

/* 驱动同序的降低（省略的几步见 panvk_cmat_lower_test.c 的文件头，本测的样本同样
 * 只读写存储缓冲，没有 ycbcr、非一致访问与共享内存）。 */
static void
lower_cmat_like_driver(nir_shader *nir, const char *name)
{
   vk_nir_cleanup_for_test(nir);

   pan_preprocess_nir(nir, BOARD_GPU_ID);

   CHECK(panvk_nir_lower_cooperative_matrix(nir, SUBGROUP),
         "%s: no cooperative matrix was lowered", name);
   CHECK(panvk_nir_lower_cmat_emul(nir, 10, SUBGROUP),
         "%s: the v10 emulation did not run", name);
   CHECK(count_cmat_intrinsics(nir) == 0,
         "%s: %u cmat_* intrinsics survive the lowering", name,
         count_cmat_intrinsics(nir));

   nir_lower_var_copies(nir);
   /* 本测的缓冲指针本来就是 64 位全局地址（没有描述符），这一步只把 deref 换成
    * 按地址的 load_global/store_global。 */
   nir_lower_explicit_io(nir, nir_var_mem_ssbo,
                         nir_address_format_64bit_global);
   nir_lower_global_vars_to_local(nir);
   pan_postprocess_nir(nir, BOARD_GPU_ID);
}

/* ---- 一例 ------------------------------------------------------------------ */

static void
run_case(const struct ncnn_case *c)
{
   char name[96];
   snprintf(name, sizeof(name), "cmatncnn_%s", c->name);

   /* 四个矩阵的元素字节数与指针目标字节数。 */
   const unsigned elem_b[4] = { op_bytes(c->op), op_bytes(c->op),
                                acc_bytes(c->acc), acc_bytes(c->acc) };
   const enum ptr_kind pk[4] = { c->pa, c->pb, c->pc, c->pd };
   const enum glsl_matrix_layout lay[4] = { c->la, c->lb, c->lc, c->ld };
   unsigned pb[4];
   for (unsigned i = 0; i < 4; i++)
      pb[i] = ptr_bytes[pk[i]];

   /* 每行（列主序时每列）的元素个数与行数。 */
   const unsigned per_line[4] = {
      lay[0] == ROW ? c->k : c->m,
      lay[1] == ROW ? c->n : c->k,
      lay[2] == ROW ? c->n : c->m,
      lay[3] == ROW ? c->n : c->m,
   };
   const unsigned lines[4] = {
      lay[0] == ROW ? c->m : c->k,
      lay[1] == ROW ? c->k : c->n,
      lay[2] == ROW ? c->m : c->n,
      lay[3] == ROW ? c->m : c->n,
   };

   /* 行距以指针目标为单位。紧排所需的个数再加一个目标：多出的那一个让"行距算成
    * 目标的分量数""少算一行"这一类当场红（ncnn 自己取紧排行距）。 */
   unsigned stride[4];
   for (unsigned i = 0; i < 4; i++) {
      const unsigned tight =
         ((size_t)per_line[i] * elem_b[i] + pb[i] - 1) / pb[i];
      stride[i] = tight + 1;
   }
   /* 每行一个值的向量：列主序 + 行距 0（ncnn 的 bias/correction）。 */
   if (c->c_row_vector)
      stride[2] = 0;

   nir_shader *nir = build_case_shader(c, name, stride);
   nir_validate_shader(nir, "after building the ncnn case shader");

   lower_cmat_like_driver(nir, name);
   /* 后端编码前的同一轮 NIR 优化：代数化简会改写移位量一类的运算，执行的是
    * 改写后的形式。 */
   pan_optimize_nir(nir, BOARD_GPU_ID);

   struct panvk_simt_buffer bufs[4];
   for (unsigned i = 0; i < 4; i++) {
      bufs[i].addr = 0x102000000ull + 0x10000ull * i;
      bufs[i].size = (size_t)lines[i] * stride[i] * pb[i] +
                     (size_t)per_line[i] * elem_b[i] + 64;
      bufs[i].data = calloc(1, bufs[i].size);
   }
   if (bufs[0].data == NULL || bufs[1].data == NULL || bufs[2].data == NULL ||
       bufs[3].data == NULL) {
      CHECK(false, "%s: host allocation failed for the buffers", name);
      goto out;
   }

   for (unsigned r = 0; r < c->m; r++) {
      for (unsigned col = 0; col < c->k; col++)
         put_operand(bufs[0].data,
                     elem_off(lay[0], stride[0], pb[0], elem_b[0], r, col),
                     c->op, case_a(c, r, col));
      for (unsigned col = 0; col < c->n; col++)
         put_acc(bufs[2].data,
                 elem_off(lay[2], stride[2], pb[2], elem_b[2], r, col), c->acc,
                 case_c(c, r, c->c_row_vector ? 0 : col));
   }
   for (unsigned kk = 0; kk < c->k; kk++) {
      for (unsigned col = 0; col < c->n; col++)
         put_operand(bufs[1].data,
                     elem_off(lay[1], stride[1], pb[1], elem_b[1], kk, col),
                     c->op, case_b(c, kk, col));
   }

   char err[256];
   if (!panvk_simt_run(nir, SUBGROUP, bufs, 4, err, sizeof(err))) {
      CHECK(false, "%s: the lowered shader did not run: %s", name, err);
      goto out;
   }

   unsigned bad = 0;
   char first[192] = "";
   for (unsigned r = 0; r < c->m; r++) {
      for (unsigned col = 0; col < c->n; col++) {
         int64_t want_v = case_c(c, r, c->c_row_vector ? 0 : col);
         for (unsigned kk = 0; kk < c->k; kk++)
            want_v += (int64_t)case_a(c, r, kk) * (int64_t)case_b(c, kk, col);

         /* fp16 累加矩阵的每一步部分和都要是 fp16 里精确的整数（见配方说明）。 */
         if (c->acc == ACC_F16)
            CHECK(llabs(want_v) <= CMAT_RECIPE_F16_EXACT_MAX,
                  "%s: C[%u][%u] = %" PRId64 " is not exact in fp16, the recipe "
                  "is wrong",
                  name, r, col, want_v);

         const uint32_t want = acc_bits(c->acc, want_v);
         uint32_t got = 0;
         memcpy(&got,
                bufs[3].data + elem_off(lay[3], stride[3], pb[3], elem_b[3], r,
                                        col),
                acc_bytes(c->acc));
         if (c->acc == ACC_F16)
            got &= 0xffffu;
         if (got == want)
            continue;

         if (bad == 0) {
            const char *major = lay[3] == ROW ? "row" : "column";
            snprintf(first, sizeof(first),
                     "D[%u][%u] (%s-major, stride %u %s): 0x%0*x want 0x%0*x",
                     r, col, major, stride[3],
                     pk[3] == PK_F16 ? "float16_t"
                     : pk[3] == PK_F32 ? "float"
                     : pk[3] == PK_IVEC4 ? "ivec4"
                                         : "other",
                     (int)acc_bytes(c->acc) * 2, got,
                     (int)acc_bytes(c->acc) * 2, want);
         }
         bad++;
      }
   }

   if (bad == 0)
      printf("TEST %s PASS\n", name);
   else
      printf("TEST %s FAIL  (%u mismatches; first: %s)\n", name, bad, first);
   CHECK(bad == 0, "%s: %u mismatches; first: %s", name, bad, first);

out:
   for (unsigned i = 0; i < 4; i++)
      free(bufs[i].data);
   ralloc_free(nir);
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);

   /* 与其它用 nir_builder 的主机单测相同：glsl 类型缓存要先取引用，否则第一次
    * 建协作矩阵类型时命中 users > 0 的断言。 */
   glsl_type_singleton_init_or_ref();

   const unsigned count = sizeof(ncnn_cases) / sizeof(ncnn_cases[0]);
   for (unsigned i = 0; i < count; i++)
      run_case(&ncnn_cases[i]);

   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("panvk_cmat_ncnn_test: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_cmat_ncnn_test: all %u cases passed\n", count);
   return 0;
}
