/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 协作矩阵降低（panvk_nir_lower_cooperative_matrix.c 与
 * panvk_nir_lower_cmat_emul.c）的主机单测。
 *
 * 三项检查：
 *   1. 布局自洽：用 16 个"线程"按 ℓ 摆放 A、B、C，按 v10 模拟的取法算 D，与朴素
 *      矩阵乘加逐项比。f32 4×4×4、s8 4×4×16、u8 4×4×16 三组，期望值由脚本算出后
 *      写在这里。
 *   2. NIR 结构：各建一个含 f32、f16、s8、u8 的 cmat_muladd_pan 的计算着色器，
 *      按 v10 运行模拟后没有 cmat_muladd_pan、shuffle 恰为 8 个，f32 有 4 个
 *      ffma、s8 有 4 个 sdot_4x8_iadd、u8 有 4 个 udot_4x8_uadd；按 v11 运行
 *      没有改动。
 *   3. 端到端编译：六组上游属性形状的协作矩阵计算着色器（cmat_shaders/ 下由
 *      glslangValidator 编出的 SPIR-V），走 PanVK 的 spirv_to_nir 与 NIR 降低，
 *      按 v10 编成机器码，断言编出非空二进制、没有残留的 cmat_* 指令。
 *   4. 开发板用例的执行：开发板探针 vkcompute -cmat 的四份着色器，按开发板报的
 *      六组属性与两种布局填特化常量（共 12 项，与开发板的 12 行 TEST 一一对应），
 *      走与第 3 项相同的降低和后端编码前的 NIR 优化，再用 panvk_nir_simt.c 在
 *      16 个线程上执行，输入与探针同一配方，结果与朴素三重循环逐元素比。
 *   5. fp16 累加矩阵的位宽：A、B 是 fp16、累加矩阵取 fp16（ncnn 的 fp16 路径，
 *      板上 T489 的 NIR 转储）与 fp32（对照）各建一条 cmat_muladd，降低后
 *      nir_validate_shader 通过、每条 store 的位宽与变量一致，fp16 累加的一例
 *      每片 K 的乘加各带一对 f32<->f16 转换、fp32 累加的一例没有转换。
 *   6. 32 位打包指针与 f16 累加矩阵：探针的第五份着色器（A、B 的缓冲目标是 uvec2、
 *      累加矩阵是 f16 且目标是 uint，ncnn 的 *_cm.comp 一族的取法）在 4×8×8 与
 *      16×32×32（非方阵、多片 tile）两种形状、两种布局上按 v10 执行，与主机算的
 *      精确整数和逐元素比。行距以指针目标为单位，按"目标的向量分量数"换算会差
 *      两倍（uvec2 是 4 个半精度、uint 是 2 个），这一项挡住这条。
 *
 * 第 3、4 项与驱动的 panvk_lower_nir 相比省略了若干步：nir_opt_access、ycbcr 纹理降低、
 * 描述符降低（本测把 SSBO 的描述符取址换成固定的 64 位基址）、非一致访问降低、
 * valhall_lower_get_ssbo_size 与 valhall_pack_buf_idx、共享内存降低，以及 UBO、
 * 推常量、全局与常量模式的显式 IO 降低（本测只按 64 位全局地址降 SSBO）。这些步骤
 * 对六份样本不适用：样本只读写存储缓冲，没有 ycbcr、非一致访问与共享内存；其余
 * 次序与驱动相同。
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
#include "compiler/spirv/nir_spirv.h"
#include "util/half_float.h"
#include "util/u_dynarray.h"

#include "cmat_shaders/cmat_f16_16x32x32_spv.h"
#include "cmat_shaders/cmat_f16_4x8x8_spv.h"
#include "cmat_shaders/cmat_f32_16x16x16_spv.h"
#include "cmat_shaders/cmat_f32_4x4x4_spv.h"
#include "cmat_shaders/cmat_s8_4x16x16_spv.h"
#include "cmat_shaders/cmat_u8_4x16x16_spv.h"
#include "cmat_shaders/probe_cmat_f16_spv.h"
#include "cmat_shaders/probe_cmat_f16acc_spv.h"
#include "cmat_shaders/probe_cmat_f32_spv.h"
#include "cmat_shaders/probe_cmat_s8_spv.h"
#include "cmat_shaders/probe_cmat_u8_spv.h"
/* 输入配方与 f16 的期望编码：与 gpu-win 的 mesa/tests/vkcompute/cmat_recipe.h 逐字节相同
 * （编 vkcompute 时比对），探针 -cmat 与这个单测的填充、期望因此出自同一处。 */
#include "cmat_recipe.h"
#include "panvk_cmat_test_common.h"
#include "panvk_nir_simt.h"

/* 离线编译的设备：Mali-G610（v10），与其它 panvk 主机单测相同。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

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

/* ---- 第 1 项：布局自洽 ------------------------------------------------------ */

static const float want_f32[4][4] = {
   { 90, 101, 112, 123 },
   { 206, 233, 260, 287 },
   { 322, 365, 408, 451 },
   { 438, 497, 556, 615 },
};

static const int32_t want_s8[4][4] = {
   { 15, -22, -26, 69 },
   { 46, -15, -43, -5 },
   { -27, 31, -21, -40 },
   { -61, -27, 40, -36 },
};

static const uint32_t want_u8[4][4] = {
   { 98336, 102536, 106736, 110936 },
   { 281120, 294280, 307440, 320600 },
   { 97312, 105352, 113392, 121432 },
   { 228896, 239496, 250096, 260696 },
};

static void
test_layout_f32(void)
{
   float naive[4][4];
   float sim[4][4];

   cmat_test_naive_f32(naive);
   cmat_test_sim_f32(sim);

   for (unsigned i = 0; i < 4; i++) {
      for (unsigned j = 0; j < 4; j++) {
         CHECK(naive[i][j] == want_f32[i][j],
               "f32 naive D[%u][%u] = %f, want %f", i, j, naive[i][j],
               want_f32[i][j]);
         CHECK(sim[i][j] == want_f32[i][j],
               "f32 shuffle D[%u][%u] = %f, want %f", i, j, sim[i][j],
               want_f32[i][j]);
      }
   }
}

static void
test_layout_s8(void)
{
   int32_t naive[4][4];
   int32_t sim[4][4];

   cmat_test_naive_s8(naive);
   cmat_test_sim_s8(sim);

   for (unsigned i = 0; i < 4; i++) {
      for (unsigned j = 0; j < 4; j++) {
         CHECK(naive[i][j] == want_s8[i][j],
               "s8 naive D[%u][%u] = %" PRId32 ", want %" PRId32, i, j,
               naive[i][j], want_s8[i][j]);
         CHECK(sim[i][j] == want_s8[i][j],
               "s8 shuffle D[%u][%u] = %" PRId32 ", want %" PRId32, i, j,
               sim[i][j], want_s8[i][j]);
      }
   }
}

static void
test_layout_u8(void)
{
   uint32_t naive[4][4];
   uint32_t sim[4][4];

   cmat_test_naive_u8(naive);
   cmat_test_sim_u8(sim);

   for (unsigned i = 0; i < 4; i++) {
      for (unsigned j = 0; j < 4; j++) {
         CHECK(naive[i][j] == want_u8[i][j],
               "u8 naive D[%u][%u] = %" PRIu32 ", want %" PRIu32, i, j,
               naive[i][j], want_u8[i][j]);
         CHECK(sim[i][j] == want_u8[i][j],
               "u8 shuffle D[%u][%u] = %" PRIu32 ", want %" PRIu32, i, j,
               sim[i][j], want_u8[i][j]);
      }
   }
}

/* ---- 第 2 项：NIR 结构 ------------------------------------------------------ */

struct cmat_counts {
   unsigned muladd_pan;
   unsigned shuffle;
   unsigned ffma;
   unsigned sdot;
   unsigned udot;
};

static void
count_cmat_instrs(nir_shader *shader, struct cmat_counts *counts)
{
   memset(counts, 0, sizeof(*counts));

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (intr->intrinsic == nir_intrinsic_cmat_muladd_pan)
                  counts->muladd_pan++;
               if (intr->intrinsic == nir_intrinsic_shuffle)
                  counts->shuffle++;
            } else if (instr->type == nir_instr_type_alu) {
               nir_alu_instr *alu = nir_instr_as_alu(instr);
               if (alu->op == nir_op_ffma)
                  counts->ffma++;
               if (alu->op == nir_op_sdot_4x8_iadd)
                  counts->sdot++;
               if (alu->op == nir_op_udot_4x8_uadd)
                  counts->udot++;
            }
         }
      }
   }
}

/* 一个只含一条 cmat_muladd_pan 的计算着色器。f16、s8、u8 的操作数是 32 位打包值，
 * 与上游降低给的形式相同；本项只数结构，不看数值。 */
static nir_shader *
build_muladd_shader(nir_alu_type src_type)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "cmat_muladd");

   b.shader->info.workgroup_size[0] = 16;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.cs.has_cooperative_matrix = true;

   nir_def *a;
   nir_def *b_mat;
   nir_def *acc;

   if (src_type == nir_type_float32) {
      a = nir_imm_float(&b, 1.0f);
      b_mat = nir_imm_float(&b, 1.0f);
      acc = nir_imm_float(&b, 0.0f);
   } else {
      /* 打包的两个半精度或四个字节，只要求是 32 位值。 */
      a = nir_imm_int(&b, 0x10203040);
      b_mat = nir_imm_int(&b, 0x50607080);
      acc = src_type == nir_type_float16 ? nir_imm_float(&b, 0.0f)
                                         : nir_imm_int(&b, 0);
   }

   (void)nir_cmat_muladd_pan(&b, a, b_mat, acc, .src_type = src_type);

   return b.shader;
}

static void
test_nir_structure_one(nir_alu_type src_type, const char *name)
{
   nir_shader *shader = build_muladd_shader(src_type);
   struct cmat_counts counts;

   /* v11 起保留 cmat_muladd_pan，交给 bifrost_compile 发 MMUL。 */
   CHECK(!panvk_nir_lower_cmat_emul(shader, 11, 16),
         "%s: v11 must leave the shader unchanged", name);
   count_cmat_instrs(shader, &counts);
   CHECK(counts.muladd_pan == 1, "%s: v11 has %u cmat_muladd_pan, want 1",
         name, counts.muladd_pan);
   CHECK(counts.shuffle == 0, "%s: v11 has %u shuffles, want 0", name,
         counts.shuffle);

   CHECK(panvk_nir_lower_cmat_emul(shader, 10, 16),
         "%s: v10 must lower the cmat_muladd_pan", name);
   count_cmat_instrs(shader, &counts);
   CHECK(counts.muladd_pan == 0, "%s: v10 leaves %u cmat_muladd_pan, want 0",
         name, counts.muladd_pan);
   CHECK(counts.shuffle == 8, "%s: v10 has %u shuffles, want 8", name,
         counts.shuffle);

   switch (src_type) {
   case nir_type_float32:
      CHECK(counts.ffma == 4, "%s: v10 has %u ffma, want 4", name, counts.ffma);
      break;
   case nir_type_float16:
      CHECK(counts.ffma == 4, "%s: v10 has %u ffma, want 4", name, counts.ffma);
      break;
   case nir_type_int8:
      CHECK(counts.sdot == 4, "%s: v10 has %u sdot, want 4", name, counts.sdot);
      break;
   case nir_type_uint8:
      CHECK(counts.udot == 4, "%s: v10 has %u udot, want 4", name, counts.udot);
      break;
   default:
      CHECK(false, "%s: unexpected source type", name);
      break;
   }

   ralloc_free(shader);
}

static void
test_nir_structure(void)
{
   test_nir_structure_one(nir_type_float32, "f32");
   test_nir_structure_one(nir_type_float16, "f16");
   test_nir_structure_one(nir_type_int8, "s8");
   test_nir_structure_one(nir_type_uint8, "u8");
}

/* ---- 第 3 项：端到端编译 ---------------------------------------------------- */

/* spec 为特化常量表（num_spec 项），样本没有特化常量时给 NULL 与 0。 */
static nir_shader *
spirv_to_nir_for_test(const uint32_t *words, unsigned word_count,
                      mesa_shader_stage stage,
                      struct nir_spirv_specialization *spec, unsigned num_spec)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
      /* 与驱动、本测的显式 IO 降低用同一种地址格式：64 位全局地址，编出的
       * load_global/store_global 由 bifrost 直接支持。 */
      .ssbo_addr_format = nir_address_format_64bit_global,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, spec, num_spec, stage,
                                  "main", &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "spirv_to_nir returned NULL");
   return nir;
}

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

/* 本测不建描述符（描述符由驱动的 panvk_lower_nir 换算，不属于本测试）。把 SSBO 的
 * 描述符取址换成固定的 64 位基址，让后面的显式 IO 降低能把访问编成全局读写：
 * vulkan_resource_index 给出描述符号、load_vulkan_descriptor 给出缓冲地址，两者
 * 都换成同一个常量，指令本身删掉。 */
static bool
lower_test_descriptor_intr(nir_builder *b, nir_intrinsic_instr *intr,
                           UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_vulkan_resource_index &&
       intr->intrinsic != nir_intrinsic_load_vulkan_descriptor)
      return false;

   CHECK(intr->def.num_components == 1 && intr->def.bit_size == 64,
         "descriptor intrinsic has %u component(s) of %u bits, want one 64-bit "
         "value (the test uses nir_address_format_64bit_global)",
         intr->def.num_components, intr->def.bit_size);

   b->cursor = nir_before_instr(&intr->instr);
   /* nir_def_replace 把结果改指新值并删掉这条指令。 */
   nir_def_replace(&intr->def, nir_imm_int64(b, 0x10000));
   return true;
}

/* 驱动同序的降低（省略的几步见文件头）：预处理 → 协作矩阵降低（分块、打包、
 * v10 模拟）→ 显式 IO → 后处理。本测不建描述符，lower_desc 先把 SSBO 的描述符
 * 取址换成 64 位基址。 */
static void
lower_cmat_like_driver(nir_shader *nir, const char *name,
                       nir_intrinsic_pass_cb lower_desc)
{
   vk_nir_cleanup_for_test(nir);

   pan_preprocess_nir(nir, BOARD_GPU_ID);

   CHECK(panvk_nir_lower_cooperative_matrix(nir, 16),
         "%s: no cooperative matrix was lowered", name);
   CHECK(panvk_nir_lower_cmat_emul(nir, 10, 16),
         "%s: the v10 emulation did not run", name);
   CHECK(count_cmat_intrinsics(nir) == 0,
         "%s: %u cmat_* intrinsics survive the lowering", name,
         count_cmat_intrinsics(nir));

   nir_lower_var_copies(nir);
   nir_shader_intrinsics_pass(nir, lower_desc, nir_metadata_control_flow, NULL);
   nir_lower_explicit_io(nir, nir_var_mem_ssbo,
                         nir_address_format_64bit_global);
   nir_lower_global_vars_to_local(nir);
   pan_postprocess_nir(nir, BOARD_GPU_ID);
}

/* 一份样本走一遍 PanVK 的着色器流程，按 v10 编成机器码。返回编出的字节数，
 * 0 表示失败。 */
static unsigned
compile_cmat_sample(const uint32_t *words, unsigned word_count, const char *name)
{
   nir_shader *nir = spirv_to_nir_for_test(words, word_count,
                                           MESA_SHADER_COMPUTE, NULL, 0);
   if (nir == NULL)
      return 0;

   printf("compiling %s\n", name);

   /* 只编不运行：三个缓冲取同一个固定基址即可。 */
   lower_cmat_like_driver(nir, name, lower_test_descriptor_intr);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_shader_compile(nir, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);
   CHECK(size > 0, "%s: compiled to an empty binary", name);

   printf("%s: %u bytes\n", name, size);

   util_dynarray_fini(&binary);
   ralloc_free(nir);

   return size;
}

static void
test_end_to_end(void)
{
   static const struct {
      const char *name;
      const uint32_t *code;
      unsigned words;
   } samples[] = {
      { "cmat_f32_4x4x4", cmat_f32_4x4x4_spv, CMAT_F32_4X4X4_SPV_WORDS },
      { "cmat_f32_16x16x16", cmat_f32_16x16x16_spv,
        CMAT_F32_16X16X16_SPV_WORDS },
      { "cmat_f16_4x8x8", cmat_f16_4x8x8_spv, CMAT_F16_4X8X8_SPV_WORDS },
      { "cmat_f16_16x32x32", cmat_f16_16x32x32_spv,
        CMAT_F16_16X32X32_SPV_WORDS },
      { "cmat_s8_4x16x16", cmat_s8_4x16x16_spv, CMAT_S8_4X16X16_SPV_WORDS },
      { "cmat_u8_4x16x16", cmat_u8_4x16x16_spv, CMAT_U8_4X16X16_SPV_WORDS },
   };

   for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
      compile_cmat_sample(samples[i].code, samples[i].words,
                          samples[i].name);
   }
}

/* ---- 第 4 项：开发板用例的执行 ---------------------------------------------- */

/* 探针 vkcompute -cmat 的四份着色器。cmat_shaders/probe_cmat_*.spv 是
 * mesa/tests/vkcompute/cmat_*.spv 的原样副本，两边头文件里的 sha256 相同。
 * 特化常量 0～7 依次是局部大小、M、N、K、布局、A/B/C 的行距。 */
enum probe_kind { PROBE_F32, PROBE_F16, PROBE_S8, PROBE_U8 };

static const struct {
   const char *name;
   const uint32_t *code;
   unsigned words;
   unsigned elem_bytes; /* A、B 的元素字节数；C 总是 4 字节 */
} probe_shaders[] = {
   [PROBE_F32] = { "f32", probe_cmat_f32_spv, PROBE_CMAT_F32_SPV_WORDS, 4 },
   [PROBE_F16] = { "f16", probe_cmat_f16_spv, PROBE_CMAT_F16_SPV_WORDS, 2 },
   [PROBE_S8] = { "s8", probe_cmat_s8_spv, PROBE_CMAT_S8_SPV_WORDS, 1 },
   [PROBE_U8] = { "u8", probe_cmat_u8_spv, PROBE_CMAT_U8_SPV_WORDS, 1 },
};

/* 开发板实测：Mali-G610 报 subgroupSize 16 与下面六组属性，探针按这个次序每组
 * 运行行主序与列主序。 */
#define PROBE_SUBGROUP 16

static const struct {
   enum probe_kind kind;
   unsigned m, n, k;
} probe_cases[] = {
   { PROBE_F32, 4, 4, 4 },   { PROBE_F32, 16, 16, 16 }, { PROBE_F16, 4, 8, 8 },
   { PROBE_F16, 16, 32, 32 }, { PROBE_S8, 4, 16, 16 },  { PROBE_U8, 4, 16, 16 },
};

/* 三个缓冲（binding 0～2：A、B、C）的基址取开发板进程 GPU 虚拟地址堆的起点
 * （开发板实测：[0x102000000, 0x200000000)），各隔 64 KiB。地址的高 32 位不为 0，
 * 降低后 64 位地址的进位运算一并被执行。 */
static const uint64_t probe_base[3] = { 0x102000000ull, 0x102010000ull,
                                        0x102020000ull };

/* 把 SSBO 的描述符取址换成各自的基址：64 位全局地址格式下资源号与描述符都是
 * 一个 64 位缓冲地址，vulkan_resource_index 换成按 binding 取的基址，
 * load_vulkan_descriptor 直接取它的源。 */
static bool
lower_probe_descriptor_intr(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   if (intr->intrinsic == nir_intrinsic_vulkan_resource_index) {
      const unsigned binding = nir_intrinsic_binding(intr);
      CHECK(nir_intrinsic_desc_set(intr) == 0 && binding < 3,
            "probe shader uses set %u binding %u, want set 0 binding 0..2",
            nir_intrinsic_desc_set(intr), binding);
      b->cursor = nir_before_instr(&intr->instr);
      nir_def_replace(&intr->def, nir_imm_int64(b, probe_base[binding % 3]));
      return true;
   }

   if (intr->intrinsic == nir_intrinsic_load_vulkan_descriptor) {
      nir_def_replace(&intr->def, intr->src[0].ssa);
      return true;
   }

   return false;
}

/* 输入配方在 cmat_recipe.h（探针 vkcompute -cmat 用同一份）：f32 与 f16 的 A、B 在 [-8, 8]、
 * C 在 [-64, 64]；s8 取全范围，u8 取 [0, 255]，整数类型的 C 为 0。乘积与和在 f32 与 32 位
 * 整数里都精确。两边各写一套时探针那套的 fp16 编码只覆盖 9 个值，越界后按和取表读到 0x0000，
 * 板上四行 FAIL 而这里通过——并成一份之后两边不会再分叉。 */
_Static_assert((int)PROBE_U8 == (int)CMAT_RECIPE_U8 && (int)PROBE_S8 == (int)CMAT_RECIPE_S8 &&
                   (int)PROBE_F16 == (int)CMAT_RECIPE_F16 && (int)PROBE_F32 == (int)CMAT_RECIPE_F32, "enum probe_kind 与 cmat_recipe_kind 的顺序不一致");

static int
probe_a(enum probe_kind kind, unsigned r, unsigned c)
{
   return cmat_recipe_a((int)kind, r, c);
}

static int
probe_b(enum probe_kind kind, unsigned k, unsigned c)
{
   return cmat_recipe_b((int)kind, k, c);
}

static int
probe_c(enum probe_kind kind, unsigned r, unsigned c)
{
   return cmat_recipe_c((int)kind, r, c);
}

static bool
probe_is_float(enum probe_kind kind)
{
   return kind == PROBE_F32 || kind == PROBE_F16;
}

/* 逻辑元素 (row, col) 在缓冲里的下标：行主序按行取，列主序按列取。 */
static unsigned
probe_index(int layout, unsigned row, unsigned col, unsigned stride)
{
   return layout == 0 ? row * stride + col : col * stride + row;
}

/* A、B 的一个元素按类型写进缓冲。 */
static void
probe_put_operand(enum probe_kind kind, uint8_t *buf, unsigned at, int v)
{
   switch (kind) {
   case PROBE_F32: {
      const float f = (float)v;
      memcpy(buf + at * 4, &f, 4);
      break;
   }
   case PROBE_F16: {
      const uint16_t h = cmat_recipe_f16_bits(v);
      memcpy(buf + at * 2, &h, 2);
      break;
   }
   case PROBE_S8:
   case PROBE_U8:
      buf[at] = (uint8_t)v;
      break;
   }
}

/* 累加器 C 的位模式：浮点类型存 f32，整数类型存 32 位整数。 */
static uint32_t
probe_acc_bits(enum probe_kind kind, double v)
{
   if (probe_is_float(kind)) {
      const float f = (float)v;
      uint32_t bits;
      memcpy(&bits, &f, 4);
      return bits;
   }
   return (uint32_t)(int64_t)v;
}

/* 一组属性的一种布局：与探针的 cmat_run 同样算行距与缓冲大小、填特化常量和
 * 输入，执行降低后的 NIR，逐元素与朴素三重循环比较。打印一行与探针同格式的
 * TEST 行，不符时由 CHECK 计入失败。 */
static void
run_probe_case(enum probe_kind kind, unsigned m, unsigned n, unsigned k,
               int layout)
{
   char name[64];
   snprintf(name, sizeof(name), "cmat_%s_%ux%ux%u_%s", probe_shaders[kind].name,
            m, n, k, layout == 0 ? "row" : "col");

   /* 行距比紧排多 4 个元素，行主序与列主序各按自己的行距算。 */
   unsigned stride[3], elems[3];
   if (layout == 0) {
      stride[0] = k + 4;
      stride[1] = n + 4;
      stride[2] = n + 4;
      elems[0] = m * stride[0];
      elems[1] = k * stride[1];
      elems[2] = m * stride[2];
   } else {
      stride[0] = m + 4;
      stride[1] = k + 4;
      stride[2] = m + 4;
      elems[0] = k * stride[0];
      elems[1] = n * stride[1];
      elems[2] = n * stride[2];
   }

   const uint32_t spec_values[8] = { PROBE_SUBGROUP, m, n, k, (uint32_t)layout,
                                     stride[0], stride[1], stride[2] };
   struct nir_spirv_specialization spec[8];
   memset(spec, 0, sizeof(spec));
   for (unsigned i = 0; i < 8; i++) {
      spec[i].id = i;
      spec[i].value.u32 = spec_values[i];
   }

   nir_shader *nir =
      spirv_to_nir_for_test(probe_shaders[kind].code, probe_shaders[kind].words,
                            MESA_SHADER_COMPUTE, spec, 8);
   if (nir == NULL)
      return;

   lower_cmat_like_driver(nir, name, lower_probe_descriptor_intr);
   /* 后端编码前的同一轮 NIR 优化：代数化简会改写移位量一类的运算，执行的是
    * 改写后的形式。 */
   pan_optimize_nir(nir, BOARD_GPU_ID);

   const unsigned eb = probe_shaders[kind].elem_bytes;
   const size_t bytes[3] = { ((size_t)elems[0] * eb + 3) & ~(size_t)3,
                             ((size_t)elems[1] * eb + 3) & ~(size_t)3,
                             (size_t)elems[2] * 4 };
   struct panvk_simt_buffer bufs[3];
   for (unsigned i = 0; i < 3; i++) {
      bufs[i].addr = probe_base[i];
      bufs[i].size = bytes[i];
      bufs[i].data = calloc(1, bytes[i]);
   }
   if (bufs[0].data == NULL || bufs[1].data == NULL || bufs[2].data == NULL) {
      CHECK(false, "%s: host allocation failed for the buffers", name);
      goto out;
   }

   for (unsigned r = 0; r < m; r++) {
      for (unsigned c = 0; c < k; c++)
         probe_put_operand(kind, bufs[0].data,
                           probe_index(layout, r, c, stride[0]),
                           probe_a(kind, r, c));
      for (unsigned c = 0; c < n; c++) {
         const uint32_t bits = probe_acc_bits(kind, probe_c(kind, r, c));
         memcpy(bufs[2].data + probe_index(layout, r, c, stride[2]) * 4, &bits, 4);
      }
   }
   for (unsigned kk = 0; kk < k; kk++) {
      for (unsigned c = 0; c < n; c++)
         probe_put_operand(kind, bufs[1].data,
                           probe_index(layout, kk, c, stride[1]),
                           probe_b(kind, kk, c));
   }

   char err[256];
   if (!panvk_simt_run(nir, PROBE_SUBGROUP, bufs, 3, err, sizeof(err))) {
      CHECK(false, "%s: the lowered shader did not run: %s", name, err);
      goto out;
   }

   unsigned bad = 0;
   char first[160] = "";
   for (unsigned r = 0; r < m; r++) {
      for (unsigned c = 0; c < n; c++) {
         double acc = probe_c(kind, r, c);
         for (unsigned kk = 0; kk < k; kk++)
            acc += (double)probe_a(kind, r, kk) * (double)probe_b(kind, kk, c);

         const uint32_t want = probe_acc_bits(kind, acc);
         uint32_t got;
         memcpy(&got, bufs[2].data + probe_index(layout, r, c, stride[2]) * 4, 4);
         if (got == want)
            continue;

         if (bad == 0) {
            const char *major = layout == 0 ? "row" : "column";
            if (probe_is_float(kind))
               snprintf(first, sizeof(first),
                        "C[%u][%u] (%s-major stride %u): 0x%08" PRIx32
                        " want 0x%08" PRIx32 " (float)",
                        r, c, major, stride[2], got, want);
            else if (kind == PROBE_S8)
               snprintf(first, sizeof(first),
                        "C[%u][%u] (%s-major stride %u): %" PRId32 " want %" PRId32
                        " (int32)",
                        r, c, major, stride[2], (int32_t)got, (int32_t)want);
            else
               snprintf(first, sizeof(first),
                        "C[%u][%u] (%s-major stride %u): %" PRIu32 " want %" PRIu32
                        " (uint32)",
                        r, c, major, stride[2], got, want);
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
   for (unsigned i = 0; i < 3; i++)
      free(bufs[i].data);
   ralloc_free(nir);
}

static void
test_board_cases(void)
{
   for (unsigned i = 0; i < sizeof(probe_cases) / sizeof(probe_cases[0]); i++) {
      for (int layout = 0; layout < 2; layout++)
         run_probe_case(probe_cases[i].kind, probe_cases[i].m, probe_cases[i].n,
                        probe_cases[i].k, layout);
   }
}

/* ---- 第 5 项：fp16 累加矩阵的位宽 ------------------------------------------ */

/* 降低后 store_deref 的源与目标位宽不符的条数。nir_validate 的
 * src->ssa->bit_size & bit_sizes 一条只在断言构建里跑，这里显式数一遍，发布构建
 * 也能挡住 32 位的乘加结果存进 16 位变量这种情形（T489）。 */
static unsigned
count_bit_size_mismatched_stores(nir_shader *shader)
{
   unsigned bad = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            /* store_deref 的操作数次序是（目标解引用, 值）。 */
            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
            if (intr->src[1].ssa->bit_size != glsl_get_bit_size(deref->type))
               bad++;
         }
      }
   }

   return bad;
}

static unsigned
count_alu_op(nir_shader *shader, nir_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               count++;
         }
      }
   }

   return count;
}

/* 一条 cmat_muladd，A、B 是 fp16、累加矩阵按 acc_type 取 fp16 或 fp32。形状取
 * 开发板报的 f16 4×8×8 一组（A 4×8、B 8×8、C 与 D 4×8）。ncnn 的 fp16 路径把
 * 累加矩阵也声明成 float16_t——板上的 NIR 转储里累加矩阵是 function_temp
 * float16_t（cmat_ssa#36）。 */
static nir_shader *
build_f16_operand_shader(enum glsl_base_type acc_type)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "cmat_f16_operand");

   b.shader->info.workgroup_size[0] = 16;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.cs.has_cooperative_matrix = true;

   const struct glsl_cmat_description a_desc = {
      .element_type = GLSL_TYPE_FLOAT16,
      .scope = SCOPE_SUBGROUP,
      .rows = 4,
      .cols = 8,
      .use = GLSL_CMAT_USE_A,
   };
   const struct glsl_cmat_description b_desc = {
      .element_type = GLSL_TYPE_FLOAT16,
      .scope = SCOPE_SUBGROUP,
      .rows = 8,
      .cols = 8,
      .use = GLSL_CMAT_USE_B,
   };
   const struct glsl_cmat_description acc_desc = {
      .element_type = acc_type,
      .scope = SCOPE_SUBGROUP,
      .rows = 4,
      .cols = 8,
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

   nir_cmat_muladd(&b, &mat_d->def, &mat_a->def, &mat_b->def, &mat_c->def);

   return b.shader;
}

/* 累加矩阵取 acc_type 的一例：降低之后每条 store 的位宽都与变量一致、每条乘加
 * 各带一对 f32<->f16 转换（fp16 累加）或一条转换也没有（fp32 累加，对照）。
 * 4×8×8 一组按 4×4 分块后沿 N 两片、沿 K 两次，降低后恰有四条 cmat_muladd_pan。 */
static void
test_accumulator_width_one(enum glsl_base_type acc_type, const char *name)
{
   nir_shader *shader = build_f16_operand_shader(acc_type);

   nir_validate_shader(shader, "after building the fp16 operand shader");

   CHECK(panvk_nir_lower_cooperative_matrix(shader, 16),
         "%s: no cooperative matrix was lowered", name);

   nir_validate_shader(shader,
                       "after panvk_nir_lower_cooperative_matrix");
   CHECK(count_bit_size_mismatched_stores(shader) == 0,
         "%s: %u store_deref after the lowering write a value of another bit "
         "size than the variable",
         name, count_bit_size_mismatched_stores(shader));

   struct cmat_counts counts;
   count_cmat_instrs(shader, &counts);
   /* 4×8×8 一组按 4×4 分块后沿 N 两片、沿 K 两次，共四条乘加。 */
   CHECK(counts.muladd_pan == 4, "%s: %u cmat_muladd_pan, want 4", name,
         counts.muladd_pan);

   const unsigned muladds = counts.muladd_pan;
   const unsigned widen = count_alu_op(shader, nir_op_f2f32);
   const unsigned narrow = count_alu_op(shader, nir_op_f2f16);
   if (acc_type == GLSL_TYPE_FLOAT16) {
      CHECK(widen == muladds && narrow == muladds,
            "%s: %u f2f32 and %u f2f16 around %u cmat_muladd_pan, want one of "
            "each per muladd",
            name, widen, narrow, muladds);
   } else {
      CHECK(widen == 0 && narrow == 0,
            "%s: fp32 accumulator has %u f2f32 and %u f2f16, want none", name,
            widen, narrow);
   }

   CHECK(panvk_nir_lower_cmat_emul(shader, 10, 16),
         "%s: the v10 emulation did not run", name);

   nir_validate_shader(shader, "after the v10 emulation");
   CHECK(count_bit_size_mismatched_stores(shader) == 0,
         "%s: %u store_deref after the v10 emulation write a value of another "
         "bit size than the variable",
         name, count_bit_size_mismatched_stores(shader));
   count_cmat_instrs(shader, &counts);
   CHECK(counts.muladd_pan == 0, "%s: %u cmat_muladd_pan survive the v10 "
                                 "emulation, want 0",
         name, counts.muladd_pan);
   /* 模拟里每个 K 元素一次洗牌取数加一次 ffma：每片 K 的乘加 8 个 shuffle、
    * 4 个 ffma。 */
   CHECK(counts.shuffle == 8 * muladds && counts.ffma == 4 * muladds,
         "%s: %u shuffles and %u ffma for %u muladds, want %u and %u", name,
         counts.shuffle, counts.ffma, muladds, 8 * muladds, 4 * muladds);

   ralloc_free(shader);
}

static void
test_accumulator_width(void)
{
   test_accumulator_width_one(GLSL_TYPE_FLOAT, "f16 operands, f32 acc");
   test_accumulator_width_one(GLSL_TYPE_FLOAT16, "f16 operands, f16 acc");
}

/* ---- 第 6 项：32 位打包指针与 f16 累加矩阵（ncnn 的取法） --------------------- */

/* 第五份探针着色器（mesa/tests/vkcompute/cmat_f16acc.spv）：A、B 是 f16，缓冲的
 * 指针目标是 uvec2；累加矩阵也是 f16，指针目标是 uint。ncnn 的 *_cm.comp 一族都
 * 这样取数（tmp_a/tmp_b/tmp_o 是 uvec2 数组，行距按 uvec2 计），NIR 里的
 * cmat_load 因此带一个 32 位整数类型的指针：降低要以指针目标为单位换算行距
 * （uvec2 是 4 个半精度、uint 是 2 个），按"目标的向量分量数"换算会差两倍。 */
static const struct {
   unsigned m, n, k;
} packed_cases[] = {
   { 4, 8, 8 },     /* 开发板报的第一组 f16 属性 */
   { 16, 32, 32 },  /* 第二组：非方阵、沿 M 与 N 各多片 tile */
};

/* 输入配方在 cmat_recipe.h 的 CMAT_RECIPE_F16ACC 一档（探针 vkcompute -cmat 用同一份）：
 * 都是 [-4, 4] 的整数，K 片的每一步和仍是 f16 里精确的整数（最大 4 + 32 × 4 × 4 = 516 ≤ 2048），
 * 所以"每片 K 收敛一次"与"整条和收敛一次"结果相同，期望值可以按精确整数和算。 */
static int
packed_a(unsigned r, unsigned c) { return cmat_recipe_a(CMAT_RECIPE_F16ACC, r, c); }

static int
packed_b(unsigned k, unsigned c) { return cmat_recipe_b(CMAT_RECIPE_F16ACC, k, c); }

static int
packed_c(unsigned r, unsigned c) { return cmat_recipe_c(CMAT_RECIPE_F16ACC, r, c); }

/* 配方值的 fp16 位模式取自 cmat_recipe.h（探针也用这一份）。这里再用 mesa 自己的
 * _mesa_float_to_half 逐值交叉核对：两份实现若分叉（探针那份的编码只覆盖 9 个值时
 * 就是这样），这个单测当场红，不再等板上发现。 */
static uint16_t
packed_f16(int v)
{
   const uint16_t want = _mesa_float_to_half((float)v);

   CHECK(cmat_recipe_f16_exact(v), "the recipe value %d is not exact in fp16", v);
   CHECK(cmat_recipe_f16_bits(v) == want,
         "the shared fp16 encoder gives 0x%04x for %d, _mesa_float_to_half gives 0x%04x",
         cmat_recipe_f16_bits(v), v, want);
   return cmat_recipe_f16_bits(v);
}

static void
packed_put(uint8_t *buf, unsigned half_index, int v)
{
   const uint16_t h = packed_f16(v);

   memcpy(buf + (size_t)half_index * 2, &h, 2);
}

/* 一组形状的一种布局：行距按半精度元素算（比紧排多 4 个），传进着色器时换算成
 * 指针目标的个数——A、B 的目标是 uvec2（4 个半精度），C 的目标是 uint（2 个半
 * 精度）；缓冲按半精度下标填，与 uvec2/uint 数组在内存里的排布相同。 */
static void
run_packed_case(unsigned m, unsigned n, unsigned k, int layout)
{
   char name[64];
   snprintf(name, sizeof(name), "cmat_f16acc_%ux%ux%u_%s", m, n, k,
            layout == 0 ? "row" : "col");

   unsigned half_stride[3], lines[3];
   if (layout == 0) {
      half_stride[0] = k + 4; half_stride[1] = n + 4; half_stride[2] = n + 4;
      lines[0] = m;           lines[1] = k;           lines[2] = m;
   } else {
      half_stride[0] = m + 4; half_stride[1] = k + 4; half_stride[2] = m + 4;
      lines[0] = k;           lines[1] = n;           lines[2] = n;
   }

   CHECK(half_stride[0] % 4 == 0 && half_stride[1] % 4 == 0 &&
            half_stride[2] % 2 == 0,
         "%s: strides %u/%u/%u are not multiples of the pointee", name,
         half_stride[0], half_stride[1], half_stride[2]);
   if (failures)
      return;

   const uint32_t spec_values[8] = { PROBE_SUBGROUP, m, n, k, (uint32_t)layout,
                                     half_stride[0] / 4, half_stride[1] / 4,
                                     half_stride[2] / 2 };
   struct nir_spirv_specialization spec[8];
   memset(spec, 0, sizeof(spec));
   for (unsigned i = 0; i < 8; i++) {
      spec[i].id = i;
      spec[i].value.u32 = spec_values[i];
   }

   nir_shader *nir = spirv_to_nir_for_test(probe_cmat_f16acc_spv,
                                           PROBE_CMAT_F16ACC_SPV_WORDS,
                                           MESA_SHADER_COMPUTE, spec, 8);
   if (nir == NULL)
      return;

   lower_cmat_like_driver(nir, name, lower_probe_descriptor_intr);
   pan_optimize_nir(nir, BOARD_GPU_ID);

   struct panvk_simt_buffer bufs[3];
   for (unsigned i = 0; i < 3; i++) {
      bufs[i].addr = probe_base[i];
      bufs[i].size = ((size_t)lines[i] * half_stride[i] * 2 + 15) & ~(size_t)15;
      bufs[i].data = calloc(1, bufs[i].size);
   }
   if (bufs[0].data == NULL || bufs[1].data == NULL || bufs[2].data == NULL) {
      CHECK(false, "%s: host allocation failed for the buffers", name);
      goto out;
   }

   for (unsigned r = 0; r < m; r++) {
      for (unsigned c = 0; c < k; c++)
         packed_put(bufs[0].data,
                    layout == 0 ? r * half_stride[0] + c
                                : c * half_stride[0] + r,
                    packed_a(r, c));
      for (unsigned c = 0; c < n; c++)
         packed_put(bufs[2].data,
                    layout == 0 ? r * half_stride[2] + c
                                : c * half_stride[2] + r,
                    packed_c(r, c));
   }
   for (unsigned kk = 0; kk < k; kk++) {
      for (unsigned c = 0; c < n; c++)
         packed_put(bufs[1].data,
                    layout == 0 ? kk * half_stride[1] + c
                                : c * half_stride[1] + kk,
                    packed_b(kk, c));
   }

   char err[256];
   if (!panvk_simt_run(nir, PROBE_SUBGROUP, bufs, 3, err, sizeof(err))) {
      CHECK(false, "%s: the lowered shader did not run: %s", name, err);
      goto out;
   }

   unsigned bad = 0;
   char first[160] = "";
   for (unsigned r = 0; r < m; r++) {
      for (unsigned c = 0; c < n; c++) {
         int acc = packed_c(r, c);
         for (unsigned kk = 0; kk < k; kk++)
            acc += packed_a(r, kk) * packed_b(kk, c);

         CHECK(abs(acc) <= 2048,
               "%s: C[%u][%u] = %d is not exact in fp16, the recipe is wrong",
               name, r, c, acc);

         const uint16_t want = packed_f16(acc);
         uint16_t got;
         memcpy(&got, bufs[2].data + (size_t)(layout == 0
                                                   ? r * half_stride[2] + c
                                                   : c * half_stride[2] + r) * 2,
                2);
         if (got == want)
            continue;

         if (bad == 0)
            snprintf(first, sizeof(first),
                     "C[%u][%u] (%s-major half stride %u): 0x%04x want 0x%04x",
                     r, c, layout == 0 ? "row" : "column", half_stride[2], got,
                     want);
         bad++;
      }
   }

   if (bad == 0)
      printf("TEST %s PASS\n", name);
   else
      printf("TEST %s FAIL  (%u mismatches; first: %s)\n", name, bad, first);
   CHECK(bad == 0, "%s: %u mismatches; first: %s", name, bad, first);

out:
   for (unsigned i = 0; i < 3; i++)
      free(bufs[i].data);
   ralloc_free(nir);
}

static void
test_packed_pointer_cases(void)
{
   /* 编码的越界与边界约定：|v| ≤ 2048 精确（2048 = 2^11 取到 0x6800），再大只给 ±inf，
    * 不静默给出一个看着像数的位模式——期望值全部走 cmat_recipe_f16_bits，配方改坏时
    * 这一段当场红，而不是拿假期望去比 GPU 的结果。packed_f16 只跑配方值，盖不到这里。 */
   CHECK(cmat_recipe_f16_bits(2048) == 0x6800u,
         "the shared fp16 encoder gives 0x%04x for 2048, want 0x6800",
         cmat_recipe_f16_bits(2048));
   CHECK(cmat_recipe_f16_bits(2049) == 0x7c00u &&
            cmat_recipe_f16_bits(-2049) == 0xfc00u,
         "the shared fp16 encoder gives 0x%04x/0x%04x for ±2049, want ±inf",
         cmat_recipe_f16_bits(2049), cmat_recipe_f16_bits(-2049));

   for (unsigned i = 0; i < sizeof(packed_cases) / sizeof(packed_cases[0]); i++) {
      for (int layout = 0; layout < 2; layout++)
         run_packed_case(packed_cases[i].m, packed_cases[i].n,
                         packed_cases[i].k, layout);
   }
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);

   /* 与其它用 nir_builder 的主机单测相同：glsl 类型缓存要先取引用，否则第一次
    * 建协作矩阵类型时命中 users > 0 的断言。 */
   glsl_type_singleton_init_or_ref();

   test_layout_f32();
   test_layout_s8();
   test_layout_u8();
   test_nir_structure();
   test_end_to_end();
   test_board_cases();
   test_accumulator_width();
   test_packed_pointer_cases();

   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("panvk_cmat_lower_test: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_cmat_lower: all checks passed\n");
   return 0;
}
