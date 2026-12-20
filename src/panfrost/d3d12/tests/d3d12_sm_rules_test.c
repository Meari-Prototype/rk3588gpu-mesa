/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器模型逐级判定的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_sm_rules.h 的纯函数里：不建设备、不调 Vulkan、不写日志，
 * 只把输入结构填好再比结果。用例与模块文档 docs/d3d12/sm6/sm-caps/ 的判定表逐
 * 条对应：
 *   1. 报出的取值就是 d3d12umddi.h 里 D3D12DDI_SHADER_MODEL 的 *_RELEASE_*
 *      一档，十一个数值各核一遍（列出 0011 列表与判定的返回值都是这些值）；两种
 *      日志名各核几条，点号形式与下划线形式不同。
 *   2. 架构 10、12、13 的表值：最高 6.9 正式版，没有不满足的条件（PanVK 报告长向量、
 *      上限 1024 个分量）；三个架构的判定结果相同。表值另核 maintenance8、
 *      maintenance9 与 shaderInt64 为真、longVector 为真与分量上限 1024、两个采样数
 *      掩码（取 1 与 4 两档，两项相等）。
 *   3. 6.0 一级的五条：子组宽（2 与 3 停在 5.1，4 通过）、六项子组操作（去掉
 *      quad 或 shuffle 各一次）、两个子组阶段（去掉片元一次）、两个布局特性
 *      （都去掉一次）、shaderInt16。
 *   4. 6.2 一级的两条：两个 FP32 反规格化属性各去掉一次，停在 6.1。
 *   5. 6.6、6.7、6.8 一级：表值本身到 6.9；computeDerivativeGroupLinear、
 *      quadControl、shaderInt8、shaderBufferInt64Atomics、
 *      shaderMaximalReconvergence 与 shaderDrawParameters 各去掉一次；
 *      计算阶段的 requiredSubgroupSizeStages 去掉且波宽不固定时停在 6.5，
 *      波宽固定（min 与 max 相等）时仍然通过（与 vkd3d-proton 的判定相同）。
 *   6. 0011 的列表：6.8 得十项（5.1 与 6.0～6.8）；6.9 得十一项（第十一项是
 *      6.9 正式版）；容量不足时截断写、仍回全部个数，未写的项保持调用前的值；
 *      容量 0 与数组为空都只回个数；6.0 得两项，5.1 得一项。
 *   7. 按架构号取表：0、7、9、11、99 回假且不写输出。
 *   8. 适配器一侧的着色器模型（d3d12_sm_rules_for_adapter）：valid=0 与架构 9
 *      按 6.0 回答且依据不同、没有条件名；开发板实测的 GPU 号 0xa8670005（架构
 *      10）按表值得 6.9，没有条件名；同一份表值上类型化资源的 64 位原子回答为真。
 *   9. 运行时的十一条一致性规则，按校验串逐字比较，并核最低档与层级边界；
 *      1079 的两项在 6.6 各返回自己的校验串，两项同时为真时高级纹理操作的
 *      一条在前。
 *  10. 1004 的原生 16 位、组共享与类型化资源 64 位原子回答，含诊断掩码与假优先；
 *      类型化资源一项另核 6.8 为真、6.5 为假、shaderImageInt64Atomics 为假时
 *      为假（强制置真也不能置真），强制置假与强制置真（6.5）。
 *  11. 三个诊断开关的文本解析（6_0～6_9 认得，其它取值不认得），以及截断到 6.2
 *      后的连续列表。
 *  12. 6.9 一级的七条（按固定次序逐条置假，含 1023/1024 的分量上限边界；表值把
 *      longVector 置假、上限置 4 时停回 6.8，条件名 longVector）与按 DDI 构建号的
 *      截断（110 截到 6.8，118 与 119 原样）。
 *
 * 输入说明：架构号 10、12、13 的表值是 PanVK 物理设备的报告
 * （panvk_vX_physical_device.c：minSubgroupSize 与 maxSubgroupSize 是 16，
 * subgroupSupportedStages 在 10 是顶点、外壳、域、几何、片元与计算（0x3f，几何开关
 * 缺省打开），在 12、13 是片元与计算（0x30），subgroupSupportedOperations 是十位，
 * 两项 FP32 反规格化属性为真，计算导数、四元组控制、最大重汇合、多重采样存储图像、
 * shaderDrawParameters、maintenance8、maintenance9 与 shaderInt64 为真，
 * shaderImageInt64Atomics 在 9 以上报告，长向量为真、分量上限 1024；两个
 * 采样数掩码取 PanVK 至少报出的 1 与 4 两档、两项相等，与假后端同值），不是自行
 * 设想的值。各用例在表值的基础上
 * 每次只改一项，桌面驱动不可能出现的取值（子组宽 0 与 2、波宽不固定的组合）用来
 * 核边界。
 * 文档：D12-SM6-CAPS
 */

#include "d3d12_sm_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 判定一次并与期望的最高一档、第一个不满足的条件名比对；条件名按原文比，期望为
 * NULL 时要求全部满足。 */
static void
check_highest(int line, const struct d3d12_sm_inputs *in,
              D3D12DDI_SHADER_MODEL want_model, const char *want_unmet)
{
   const char *unmet = NULL;
   const D3D12DDI_SHADER_MODEL got = d3d12_sm_rules_highest(in, &unmet);

   if (got != want_model) {
      fprintf(stderr, "FAIL %d: highest %s, want %s\n", line,
              d3d12_sm_rules_model_name(got),
              d3d12_sm_rules_model_name(want_model));
      fails++;
      return;
   }
   if (want_unmet == NULL ? unmet != NULL
                          : unmet == NULL || strcmp(unmet, want_unmet) != 0) {
      fprintf(stderr, "FAIL %d: first unmet %s, want %s\n", line,
              unmet != NULL ? unmet : "NULL",
              want_unmet != NULL ? want_unmet : "NULL");
      fails++;
   }
}

#define CHECK_HIGHEST(in, want_model, want_unmet) \
   check_highest(__LINE__, (in), (want_model), (want_unmet))

#define SM_ERR_66                                                            \
   "Drivers that expose AtomicInt64OnTypedResource, "                       \
   "AtomicInt64OnGroupShared, AtomicInt64OnDescriptorHeapResource, "        \
   "DerivativesInMeshAndAmplificationShaders or WaveMMATier must expose "   \
   "shader model 6.6."
#define SM_ERR_67_TEXTURE                                                    \
   "Drivers that support AdvancedTextureOpsSupported must expose shader "   \
   "model 6.7."
#define SM_ERR_67_MSAA                                                       \
   "Drivers that support WriteableMSAATexturesSupported must expose shader " \
   "model 6.7."
#define SM_ERR_65_RAY                                                        \
   "Drivers that support raytracing tier 1.1 must expose shader model 6.5."
#define SM_ERR_65_SAMPLER                                                    \
   "Drivers that support sampler feedback tier 1.0 must expose shader model " \
   "6.5."
#define SM_ERR_65_MESH                                                       \
   "Drivers that support mesh shader 1.0 must expose shader model 6.5."
#define SM_ERR_64_VRS                                                        \
   "Drivers that support variable shading rate tier 2+ must expose shader " \
   "model 6.4."
#define SM_ERR_63_RAY "Drivers that support raytracing must expose shader model 6.3."
#define SM_ERR_62_NATIVE                                                     \
   "Drivers that support Native16BitOps must expose shader model 6.2."
#define SM_ERR_61_VIEW                                                       \
   "Drivers that support D3D12DDI_VIEW_INSTANCING_TIER_1 or greater must "  \
   "expose shader model 6.1."
#define SM_ERR_61_BARY                                                       \
   "Drivers that report BarycentricsSupported = TRUE must expose shader "   \
   "model 6.1."

static void
check_reject(int line, D3D12DDI_SHADER_MODEL highest,
             const struct d3d12_sm_runtime_fields *fields, const char *want)
{
   const char *got = d3d12_sm_runtime_reject(highest, fields);

   if (want == NULL ? got != NULL : got == NULL || strcmp(got, want) != 0) {
      fprintf(stderr, "FAIL %d: runtime reject %s, want %s\n", line,
              got != NULL ? got : "NULL", want != NULL ? want : "NULL");
      fails++;
   }
}

#define CHECK_REJECT(model, fields, want) \
   check_reject(__LINE__, (model), (fields), (want))

/* 取一个架构的表值；取不到时记一次失败并按零值继续，后面的用例仍然运行完。 */
static void
arch_inputs(unsigned arch, struct d3d12_sm_inputs *in)
{
   memset(in, 0, sizeof(*in));
   if (!d3d12_sm_inputs_for_arch(arch, in)) {
      fprintf(stderr, "FAIL %d: d3d12_sm_inputs_for_arch(%u)\n", __LINE__,
              arch);
      fails++;
      memset(in, 0, sizeof(*in));
   }
}

/* 第 1 组：报出的取值。 */
static void
case_model_values(void)
{
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011 == 0x00050015u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011 == 0x00060005u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033 == 0x00060015u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042 == 0x00060025u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054 == 0x00060035u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062 == 0x00060045u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071 == 0x00060055u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 == 0x00060065u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093 == 0x00060075u);
   CHECK((unsigned)D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108 == 0x00060085u);
   CHECK(D3D12_SM_6_9_RELEASE_0118 == 0x00060095u);

   /* 日志名与判定、列表用的是同一档。 */
   CHECK(strcmp(d3d12_sm_rules_model_name(
                   D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071),
                "6_5") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name(
                   D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011),
                "5_1") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name(
                   D3D12DDI_SHADER_MODEL_6_0_EXPERIMENTAL_0011),
                "unknown") == 0);

   /* 点号形式供建成行与原因行用，取值与下划线形式不同。 */
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011),
                "5.1") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011),
                "6.0") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071),
                "6.5") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108),
                "6.8") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name(
                   (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118),
                "6_9") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118),
                "6.9") == 0);
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071),
                d3d12_sm_rules_model_name(
                   D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071)) != 0);
   CHECK(strcmp(d3d12_sm_rules_model_name_dotted(
                   D3D12DDI_SHADER_MODEL_6_0_EXPERIMENTAL_0011),
                "unknown") == 0);
}

/* 第 2 组：三个架构的表值。 */
static void
case_arch_tables(void)
{
   struct d3d12_sm_inputs in;

   arch_inputs(D3D12_ARCH_V10, &in);
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   arch_inputs(D3D12_ARCH_V12, &in);
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   arch_inputs(D3D12_ARCH_V13, &in);
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 表值本身：波宽 16、两个阶段与六项必需操作都在、两个布局特性为真；
    * 计算导数的两项、四元组控制、最大重汇合、多重采样存储图像、
    * shaderDrawParameters、maintenance8、maintenance9 与 shaderInt64 为真，图像
    * 64 位原子随 VK_EXT_shader_image_atomic_int64 为真（它不参与判定），长向量
    * 为真、分量上限 1024；两个采样数掩码取 1 与 4 两档（0x5），三项相等。 */
   CHECK(in.min_subgroup_size == 16);
   CHECK(in.max_subgroup_size == 16);
   CHECK((in.subgroup_stages & D3D12_SM_STAGES_REQUIRED) ==
         D3D12_SM_STAGES_REQUIRED);
   CHECK((in.subgroup_ops & D3D12_SM_SUBGROUP_REQUIRED) ==
         D3D12_SM_SUBGROUP_REQUIRED);
   CHECK(in.scalar_block_layout);
   CHECK(in.uniform_buffer_standard_layout);
   CHECK(in.compute_derivative_linear);
   CHECK(in.compute_derivative_quads);
   CHECK(in.storage_image_multisample);
   CHECK(in.shader_draw_parameters);
   CHECK(in.maintenance8);
   CHECK(in.maintenance9);
   CHECK(in.shader_int64);
   CHECK(in.long_vector);
   CHECK(in.max_vector_components == 1024);
   CHECK(in.storage_image_sample_counts == 0x5u);
   CHECK(in.sampled_image_color_sample_counts ==
         in.storage_image_sample_counts);
   CHECK(in.image_int64_atomics);

   arch_inputs(D3D12_ARCH_V10, &in);
   CHECK(in.storage_image_sample_counts == 0x5u);
   CHECK(in.sampled_image_color_sample_counts == 0x5u);

   /* 子组阶段按架构分开：v10 有几何链，四个图形阶段的子组运算改在计算上执行，
    * 共六个阶段；v12、v13 只有片元与计算。位值与 Vulkan 的 VkShaderStageFlagBits
    * 相同。 */
   CHECK(D3D12_SM_STAGE_VERTEX == 0x1u && D3D12_SM_STAGE_TESS_CTRL == 0x2u &&
         D3D12_SM_STAGE_TESS_EVAL == 0x4u && D3D12_SM_STAGE_GEOMETRY == 0x8u);
   CHECK(D3D12_SM_STAGES_PRE_RASTER == 0xfu);
   CHECK(in.subgroup_stages == 0x3fu);

   arch_inputs(D3D12_ARCH_V12, &in);
   CHECK(in.subgroup_stages == 0x30u);

   arch_inputs(D3D12_ARCH_V13, &in);
   CHECK(in.subgroup_stages == 0x30u);

   /* 判定只看片元与计算两位：v10 去掉四个图形阶段（几何开关关着时 PanVK 的报告）
    * 仍答到 6.9，没有条件名。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.subgroup_stages &= ~D3D12_SM_STAGES_PRE_RASTER;
   CHECK(in.subgroup_stages == 0x30u);
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);
}

/* 第 3 组：6.0 一级的五条。 */
static void
case_sm60(void)
{
   struct d3d12_sm_inputs in;

   /* 子组宽：2 与 3 停在 5.1，4 起通过（vkd3d-proton 判不小于 4）。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.min_subgroup_size = 2;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
                 "minSubgroupSize");

   arch_inputs(D3D12_ARCH_V10, &in);
   in.min_subgroup_size = 3;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
                 "minSubgroupSize");

   arch_inputs(D3D12_ARCH_V10, &in);
   in.min_subgroup_size = 4;
   in.max_subgroup_size = 4;
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 子组操作：必需六项里缺一项即停在 5.1。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.subgroup_ops &= ~D3D12_SM_SUBGROUP_QUAD;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
                 "subgroupSupportedOperations");

   arch_inputs(D3D12_ARCH_V10, &in);
   in.subgroup_ops &= ~D3D12_SM_SUBGROUP_SHUFFLE;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
                 "subgroupSupportedOperations");

   /* 子组阶段：缺片元即停在 5.1。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.subgroup_stages &= ~D3D12_SM_STAGE_FRAGMENT;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
                 "subgroupSupportedStages");

   /* 两个布局特性满足其一即可，都去掉才停在 5.1。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.scalar_block_layout = false;
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   arch_inputs(D3D12_ARCH_V10, &in);
   in.uniform_buffer_standard_layout = false;
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   arch_inputs(D3D12_ARCH_V10, &in);
   in.scalar_block_layout = false;
   in.uniform_buffer_standard_layout = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
                 "scalarBlockLayout");

   /* 16 位整数：6.0 一级要求为真。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.shader_int16 = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011, "shaderInt16");
}

/* 第 4 组：6.2 一级的两条。 */
static void
case_sm62(void)
{
   struct d3d12_sm_inputs in;

   arch_inputs(D3D12_ARCH_V10, &in);
   in.denorm_ftz_f32 = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
                 "shaderDenormFlushToZeroFloat32");

   arch_inputs(D3D12_ARCH_V10, &in);
   in.denorm_preserve_f32 = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
                 "shaderDenormPreserveFloat32");
}

/* 第 5 组：6.6、6.7、6.8 一级。 */
static void
case_sm66_sm67(void)
{
   struct d3d12_sm_inputs in;

   /* 表值本身到 6.9：6.8 一级只有 shaderDrawParameters 一条，6.9 一级的七条也都
    * 满足。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 计算着色器的线性组导数：缺这一条即停在 6.5，判定在本级的其余几条之前。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.compute_derivative_linear = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
                 "computeDerivativeGroupLinear");

   /* quadControl 缺一项即停在 6.6。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.quad_control = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
                 "shaderQuadControl");

   /* maximalReconvergence 在 quadControl 之前判。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.maximal_reconvergence = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
                 "shaderMaximalReconvergence");

   /* 8 位整数。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.shader_int8 = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, "shaderInt8");

   /* 缓冲 64 位原子。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.buffer_int64_atomics = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
                 "shaderBufferInt64Atomics");

   /* 组共享 64 位原子不参与判定（6.6 只要求缓冲原子）。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.shared_int64_atomics = false;
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 计算阶段的子组大小控制：波宽不固定时缺这一条停在 6.5。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.min_subgroup_size = 8;
   in.max_subgroup_size = 32;
   in.required_subgroup_size_compute = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
                 "requiredSubgroupSizeStages");

   /* 波宽固定（min 与 max 相等）时这一条自动满足，与 vkd3d-proton 相同。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.min_subgroup_size = 8;
   in.max_subgroup_size = 8;
   in.required_subgroup_size_compute = false;
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 6.8 一级：起点顶点号与起点实例号所倚的 shaderDrawParameters。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.shader_draw_parameters = false;
   CHECK_HIGHEST(&in, D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
                 "shaderDrawParameters");

   /* 四元组导数与多重采样存储图像不参与判定。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   in.compute_derivative_quads = false;
   in.storage_image_multisample = false;
   CHECK_HIGHEST(&in, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);
}

/* 第 6 组：0011 的列表。 */
static void
case_list(void)
{
   const D3D12DDI_SHADER_MODEL sentinel = (D3D12DDI_SHADER_MODEL)0x7fffffffu;
   D3D12DDI_SHADER_MODEL list[16];
   unsigned n;
   unsigned i;

   for (i = 0; i < 16; i++)
      list[i] = sentinel;

   n = d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, list, 16);
   CHECK(n == 10);
   CHECK(list[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
   CHECK(list[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(list[2] == D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033);
   CHECK(list[3] == D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042);
   CHECK(list[4] == D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054);
   CHECK(list[5] == D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062);
   CHECK(list[6] == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
   CHECK(list[7] == D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082);
   CHECK(list[8] == D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093);
   CHECK(list[9] == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
   CHECK(list[10] == sentinel);

   /* 最高 6.9：十一项，前十项与 6.8 时相同，第十一项是 6.9 正式版。 */
   for (i = 0; i < 16; i++)
      list[i] = sentinel;
   n = d3d12_sm_rules_list((D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118,
                           list, 16);
   CHECK(n == 11);
   CHECK(list[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
   CHECK(list[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(list[2] == D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033);
   CHECK(list[3] == D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042);
   CHECK(list[4] == D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054);
   CHECK(list[5] == D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062);
   CHECK(list[6] == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
   CHECK(list[7] == D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082);
   CHECK(list[8] == D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093);
   CHECK(list[9] == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
   CHECK(list[10] == (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
   CHECK(list[11] == sentinel);

   /* 容量 10：返回 11，只写前 10 项，第十一格保持调用前的序号值。 */
   for (i = 0; i < 16; i++)
      list[i] = sentinel;
   n = d3d12_sm_rules_list((D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118,
                           list, 10);
   CHECK(n == 11);
   CHECK(list[9] == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
   CHECK(list[10] == sentinel);

   /* 容量不足：只写前七项，第八个位置留着调用前的值，返回值仍是全部个数。 */
   for (i = 0; i < 16; i++)
      list[i] = sentinel;
   n = d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, list, 7);
   CHECK(n == 10);
   CHECK(list[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
   CHECK(list[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(list[2] == D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033);
   CHECK(list[3] == D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042);
   CHECK(list[4] == D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054);
   CHECK(list[5] == D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062);
   CHECK(list[6] == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
   CHECK(list[7] == sentinel);

   /* 容量 0 与数组为空：只回个数，不写。 */
   for (i = 0; i < 16; i++)
      list[i] = sentinel;
   CHECK(d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, list,
                             0) == 10);
   CHECK(list[0] == sentinel);
   CHECK(d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, NULL,
                             16) == 10);

   /* 没有硬件事实时按 6.0 回答，列表是两项；只到 5.1 时一项。 */
   for (i = 0; i < 16; i++)
      list[i] = sentinel;
   n = d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, list, 16);
   CHECK(n == 2);
   CHECK(list[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(list[2] == sentinel);
   CHECK(d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011, list,
                             16) == 1);
}

/* 第 7 组：本前端没有函数表的架构号。 */
static void
case_arch_unknown(void)
{
   static const unsigned unknown[] = {0, 7, 9, 11, 99};
   struct d3d12_sm_inputs in;
   unsigned i;

   for (i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
      memset(&in, 0, sizeof(in));
      in.min_subgroup_size = 0xdead;
      CHECK(!d3d12_sm_inputs_for_arch(unknown[i], &in));
      /* 回假时不动输出。 */
      CHECK(in.min_subgroup_size == 0xdead);
   }
}

/* 第 8 组：适配器一侧的着色器模型（能力回答与建设备时的核对共用）。 */
static void
case_for_adapter(void)
{
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_sm_adapter_result res;
   static const struct d3d12_sm_inputs zero;

   /* 没有硬件事实（开发板实测的旧内核：valid=0，GPU 号与核掩码为 0）：按 6.0，
    * 没有条件名，表值全零。 */
   memset(&hw, 0, sizeof(hw));
   memset(&res, 0xAA, sizeof(res));
   d3d12_sm_rules_for_adapter(&hw, &res);
   CHECK(res.highest == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(res.basis == D3D12_SM_ADAPTER_NO_HW);
   CHECK(res.first_unmet == NULL);
   CHECK(res.arch == 0);
   CHECK(memcmp(&res.in, &zero, sizeof(zero)) == 0);
   /* valid=0 时 GPU 号不参与判定。 */
   hw.gpu_id = 0xa8670005u;
   d3d12_sm_rules_for_adapter(&hw, &res);
   CHECK(res.basis == D3D12_SM_ADAPTER_NO_HW);
   CHECK(res.highest == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   d3d12_sm_rules_for_adapter(NULL, &res);
   CHECK(res.basis == D3D12_SM_ADAPTER_NO_HW);

   /* 架构号没有表值：JM 的 G57（0x90010000，架构 9）。 */
   hw.valid = 1;
   hw.gpu_id = 0x90010000u;
   hw.shader_present = 0x50005u;
   memset(&res, 0xAA, sizeof(res));
   d3d12_sm_rules_for_adapter(&hw, &res);
   CHECK(res.highest == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(res.basis == D3D12_SM_ADAPTER_UNKNOWN_ARCH);
   CHECK(res.first_unmet == NULL);
   CHECK(res.arch == 9);
   CHECK(memcmp(&res.in, &zero, sizeof(zero)) == 0);

   /* 架构 10：开发板实测的 GPU 号 0xa8670005（Mali-G610）与核掩码 0x50005，按表
    * 值判到 6.9，没有条件名。 */
   hw.gpu_id = 0xa8670005u;
   memset(&res, 0xAA, sizeof(res));
   d3d12_sm_rules_for_adapter(&hw, &res);
   CHECK(res.highest == (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
   CHECK(res.basis == D3D12_SM_ADAPTER_FROM_TABLE);
   CHECK(res.arch == D3D12_ARCH_V10);
   CHECK(res.first_unmet == NULL);
   CHECK(res.in.shared_int64_atomics);
   CHECK(res.in.image_int64_atomics);
   CHECK(d3d12_sm_answer_typed_int64(res.highest, &res.in, 0, 0));
   CHECK(res.in.min_subgroup_size == 16);
   CHECK(res.in.maintenance9 && res.in.shader_int64);
   CHECK(res.in.long_vector &&
         res.in.max_vector_components == D3D12_SM_MAX_VECTOR_COMPONENTS);
}

/* 第 9 组：运行时对最高正式版着色器模型与 1004、1006、1079 的一致性核对。 */
static void
case_runtime_rules(void)
{
   struct d3d12_sm_runtime_fields f;

   /* 开发板实测的失败回答：6.5、Native16BitOps=TRUE、组共享 64 位原子为真。 */
   memset(&f, 0, sizeof(f));
   f.native_16bit_ops = true;
   f.atomic_int64_group_shared = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, SM_ERR_66);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, NULL);
   f.atomic_int64_group_shared = false;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, NULL);
   memset(&f, 0, sizeof(f));
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.atomic_int64_typed_resource = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, SM_ERR_66);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, NULL);
   memset(&f, 0, sizeof(f));
   f.derivatives_in_mesh_amp = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, SM_ERR_66);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, NULL);
   memset(&f, 0, sizeof(f));
   f.wave_mma_tier = 5; /* D3D12DDI_WAVE_MMA_TIER_0_5_EXPERIMENTAL */
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, SM_ERR_66);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, NULL);
   f.atomic_int64_typed_resource = true;
   f.atomic_int64_group_shared = true;
   f.derivatives_in_mesh_amp = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.native_16bit_ops = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033, &f, SM_ERR_62_NATIVE);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.view_instancing_tier = 1;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, &f, SM_ERR_61_VIEW);
   f.view_instancing_tier = 0;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, &f, NULL);
   f.view_instancing_tier = 3;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.barycentrics = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, &f, SM_ERR_61_BARY);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.raytracing_tier = 10; /* 1.0 */
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042, &f, SM_ERR_63_RAY);
   f.raytracing_tier = 11; /* 1.1 */
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &f, SM_ERR_65_RAY);
   f.raytracing_tier = 10;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &f, NULL);
   f.raytracing_tier = 11;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.vrs_tier = 2;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054, &f, SM_ERR_64_VRS);
   f.vrs_tier = 1;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054, &f, NULL);
   f.vrs_tier = 2;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.mesh_shader_tier = 10;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &f, SM_ERR_65_MESH);
   memset(&f, 0, sizeof(f));
   f.sampler_feedback_tier = 90; /* 0.9 也要求 6.5 */
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &f, SM_ERR_65_SAMPLER);
   f.sampler_feedback_tier = 100;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &f, SM_ERR_65_SAMPLER);
   f.mesh_shader_tier = 10;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, NULL);

   memset(&f, 0, sizeof(f));
   f.advanced_texture_ops = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, SM_ERR_67_TEXTURE);
   memset(&f, 0, sizeof(f));
   f.writeable_msaa_textures = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, SM_ERR_67_MSAA);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093, &f, NULL);
   /* 两项同时为真、最高档 6.6：高级纹理操作的校验串在可写多重采样纹理之前。 */
   f.advanced_texture_ops = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, SM_ERR_67_TEXTURE);
   f.writeable_msaa_textures = false;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &f, SM_ERR_67_TEXTURE);
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093, &f, NULL);

   /* 同时违反多条时返回代码次序最前的 6.6 校验串。 */
   memset(&f, 0, sizeof(f));
   f.native_16bit_ops = true;
   f.atomic_int64_group_shared = true;
   f.barycentrics = true;
   CHECK_REJECT(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &f, SM_ERR_66);
}

/* 第 10 组：1004 的三项回答，含强制置真与假优先。 */
static void
case_sm_answers(void)
{
   static const unsigned gs_masks[][2] = {
      { 0, 0 },
      { D3D12_SM_FIELD_GROUP_SHARED_INT64, 0 },
      { 0, D3D12_SM_FIELD_GROUP_SHARED_INT64 },
      { D3D12_SM_FIELD_GROUP_SHARED_INT64, D3D12_SM_FIELD_GROUP_SHARED_INT64 },
   };
   static const bool gs_65[] = { false, false, true, false };
   static const bool gs_66[] = { true, false, true, false };
   static const unsigned n16_masks[][2] = {
      { 0, 0 }, { D3D12_SM_FIELD_NATIVE16, 0 }, { 0, D3D12_SM_FIELD_NATIVE16 },
   };
   static const bool n16_61[] = { false, false, true };
   static const bool n16_62[] = { true, false, true };
   struct d3d12_sm_inputs in;
   unsigned i;

   arch_inputs(D3D12_ARCH_V10, &in);
   for (i = 0; i < sizeof(gs_masks) / sizeof(gs_masks[0]); i++) {
      CHECK(d3d12_sm_answer_group_shared_int64(
               D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &in, gs_masks[i][0],
               gs_masks[i][1]) == gs_65[i]);
      CHECK(d3d12_sm_answer_group_shared_int64(
               D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &in, gs_masks[i][0],
               gs_masks[i][1]) == gs_66[i]);
   }
   for (i = 0; i < sizeof(n16_masks) / sizeof(n16_masks[0]); i++) {
      CHECK(d3d12_sm_answer_native16(
               D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033, &in, n16_masks[i][0],
               n16_masks[i][1]) == n16_61[i]);
      CHECK(d3d12_sm_answer_native16(
               D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042, &in, n16_masks[i][0],
               n16_masks[i][1]) == n16_62[i]);
      CHECK(d3d12_sm_answer_native16(
               D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &in, n16_masks[i][0],
               n16_masks[i][1]) == n16_62[i]);
   }

   in.shared_int64_atomics = false;
   CHECK(!d3d12_sm_answer_group_shared_int64(
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &in, 0,
      D3D12_SM_FIELD_GROUP_SHARED_INT64));
   arch_inputs(D3D12_ARCH_V10, &in);
   in.shader_float16 = false;
   CHECK(!d3d12_sm_answer_native16(D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033, &in,
                                   0, D3D12_SM_FIELD_NATIVE16));

   /* 类型化资源的 64 位原子：架构 10 的表值，最高档 6.8 为真、6.6 为真、6.5 为假
    * （运行时要求 6.6）。 */
   arch_inputs(D3D12_ARCH_V10, &in);
   CHECK(in.image_int64_atomics);
   CHECK(d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, &in,
                                     0, 0));
   CHECK(d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, &in,
                                     0, 0));
   CHECK(!d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
                                      &in, 0, 0));
   /* 强制置假（含 all 与只有本位两种掩码）在 6.8 为假；强制置真在 6.5 为真；
    * 同时置真与置假时假优先。别的字段的位不影响本项。 */
   CHECK(!d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
                                      &in, D3D12_SM_FIELD_TYPED_INT64, 0));
   CHECK(!d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
                                      &in, D3D12_SM_FIELD_ALL, 0));
   CHECK(d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &in,
                                     0, D3D12_SM_FIELD_TYPED_INT64));
   CHECK(d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &in,
                                     0, D3D12_SM_FIELD_ALL));
   CHECK(!d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
                                      &in, D3D12_SM_FIELD_TYPED_INT64,
                                      D3D12_SM_FIELD_TYPED_INT64));
   CHECK(d3d12_sm_answer_typed_int64(
      D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, &in,
      D3D12_SM_FIELD_NATIVE16 | D3D12_SM_FIELD_GROUP_SHARED_INT64, 0));
   CHECK(!d3d12_sm_answer_typed_int64(
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &in, 0,
      D3D12_SM_FIELD_NATIVE16 | D3D12_SM_FIELD_GROUP_SHARED_INT64));
   /* GPU 不支持 shaderImageInt64Atomics：6.8 为假，强制置真也为假。 */
   in.image_int64_atomics = false;
   CHECK(!d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
                                      &in, 0, 0));
   CHECK(!d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
                                      &in, 0, D3D12_SM_FIELD_TYPED_INT64));
   /* 三个字段的位互不重叠，all 恰好是三位之和。 */
   CHECK((D3D12_SM_FIELD_NATIVE16 & D3D12_SM_FIELD_GROUP_SHARED_INT64) == 0);
   CHECK((D3D12_SM_FIELD_TYPED_INT64 &
          (D3D12_SM_FIELD_NATIVE16 | D3D12_SM_FIELD_GROUP_SHARED_INT64)) == 0);
   CHECK(D3D12_SM_FIELD_ALL ==
         (D3D12_SM_FIELD_NATIVE16 | D3D12_SM_FIELD_GROUP_SHARED_INT64 |
          D3D12_SM_FIELD_TYPED_INT64));
}

/* 第 11 组：三个诊断开关的文本解析与截断后的列表。 */
static void
case_sm_switch_text(void)
{
   static const struct {
      const char *text;
      unsigned model;
      int known;
   } max_cases[] = {
      { NULL, 0, 1 }, { "", 0, 1 },
      { "6_0", D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011, 1 },
      { "6_1", D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033, 1 },
      { "6_2", D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042, 1 },
      { "6_3", D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054, 1 },
      { "6_4", D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, 1 },
      { "6_5", D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, 1 },
      { "6_6", D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, 1 },
      { "6_7", D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093, 1 },
      { "6_8", D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, 1 },
      { "5_1", 0, 0 },
      { "6_9", D3D12_SM_6_9_RELEASE_0118, 1 },
      { "6.8", 0, 0 }, { "68", 0, 0 },
      { "6_8 ", 0, 0 }, { "abc", 0, 0 },
   };
   static const struct {
      const char *text;
      unsigned mask;
      int known;
   } mask_cases[] = {
      { NULL, 0, 1 }, { "", 0, 1 },
      { "Native16BitOps", D3D12_SM_FIELD_NATIVE16, 1 },
      { "AtomicInt64OnGroupShared", D3D12_SM_FIELD_GROUP_SHARED_INT64, 1 },
      { "Native16BitOps,AtomicInt64OnGroupShared",
        D3D12_SM_FIELD_NATIVE16 | D3D12_SM_FIELD_GROUP_SHARED_INT64, 1 },
      { "AtomicInt64OnTypedResource", D3D12_SM_FIELD_TYPED_INT64, 1 },
      { "Native16BitOps,AtomicInt64OnGroupShared,AtomicInt64OnTypedResource",
        D3D12_SM_FIELD_ALL, 1 },
      { "AtomicInt64OnTypedResource,all", D3D12_SM_FIELD_ALL, 1 },
      { "atomicint64ontypedresource", 0, 0 },
      { "AtomicInt64OnTypedResources", 0, 0 },
      { "all", D3D12_SM_FIELD_ALL, 1 },
      { "native16bitops", 0, 0 },
      { "Native16BitOps,foo", D3D12_SM_FIELD_NATIVE16, 0 },
      { "Native16BitOps,", D3D12_SM_FIELD_NATIVE16, 0 },
      { "Native16BitOps, AtomicInt64OnGroupShared", D3D12_SM_FIELD_NATIVE16, 0 },
   };
   D3D12DDI_SHADER_MODEL list[16];
   unsigned i;

   for (i = 0; i < sizeof(max_cases) / sizeof(max_cases[0]); i++) {
      int known = -1;
      unsigned model = d3d12_sm_max_from_text(max_cases[i].text, &known);

      CHECK(model == max_cases[i].model);
      CHECK(known == max_cases[i].known);
   }
   for (i = 0; i < sizeof(mask_cases) / sizeof(mask_cases[0]); i++) {
      int known = -1;
      unsigned mask = d3d12_sm_field_mask_from_text(mask_cases[i].text, &known);

      CHECK(mask == mask_cases[i].mask);
      CHECK(known == mask_cases[i].known);
   }

   CHECK(d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042, list, 16) ==
         4);
   CHECK(list[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
   CHECK(list[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
   CHECK(list[2] == D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033);
   CHECK(list[3] == D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042);
}

/* 第 12 组：6.9 一级的七条与按 DDI 构建号的截断。基准 B 是架构 10 的表值：
 * 6.6～6.9 的各项都已满足（表里 long_vector 真、上限 1024）。 */
static void
case_sm69(void)
{
   struct d3d12_sm_inputs b;
   int capped;

   /* 第 1 行：表值不改时判到 6.9 正式版，没有条件名。 */
   arch_inputs(D3D12_ARCH_V10, &b);
   CHECK(b.shader_int64);
   CHECK(b.maintenance9);
   CHECK(b.long_vector &&
         b.max_vector_components == D3D12_SM_MAX_VECTOR_COMPONENTS);
   CHECK_HIGHEST(&b, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 第 2 行：表值把长向量去掉（物理设备不报告 VK_EXT_shader_long_vector 时内部
    * 设备的取值：假与 4），停回 6.8，第一个不满足的是 longVector。 */
   b.long_vector = false;
   b.max_vector_components = 4;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, "longVector");

   /* 第 3 行：补回长向量（上限 1024），又判到 6.9 正式版。 */
   b.long_vector = true;
   b.max_vector_components = D3D12_SM_MAX_VECTOR_COMPONENTS;
   CHECK_HIGHEST(&b, (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, NULL);

   /* 第 4 行：上限 1023 差 1 个分量，停在 maxVectorComponents。 */
   b.max_vector_components = D3D12_SM_MAX_VECTOR_COMPONENTS - 1;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
                 "maxVectorComponents");

   /* 用例 5～7：maintenance9、shaderInt64 与 16 位存储各置假一次。 */
   b.max_vector_components = D3D12_SM_MAX_VECTOR_COMPONENTS;
   b.maintenance9 = false;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, "maintenance9");

   b.maintenance9 = true;
   b.shader_int64 = false;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, "shaderInt64");

   b.shader_int64 = true;
   b.storage_buffer_16bit = false;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
                 "storageBuffer16BitAccess");

   /* 原生 16 位的第三项与次序：shaderFloat16 在 storageBuffer16BitAccess 之前判；
    * longVector 在 maxVectorComponents 之前判。 */
   b.storage_buffer_16bit = true;
   b.shader_float16 = false;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, "shaderFloat16");

   b.shader_float16 = true;
   b.long_vector = false;
   b.max_vector_components = 4;
   CHECK_HIGHEST(&b, D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, "longVector");

   /* 截断：6.9 与构建号 110 截到 6.8；118、119 原样；低于 6.9 的档位不看构建号。 */
   CHECK(d3d12_sm_rules_cap_for_ddi(
            (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, 110, &capped) ==
         D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
   CHECK(capped == 1);
   CHECK(d3d12_sm_rules_cap_for_ddi(
            (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, 118, &capped) ==
         (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
   CHECK(capped == 0);
   CHECK(d3d12_sm_rules_cap_for_ddi(
            (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118, 119, &capped) ==
         (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
   CHECK(capped == 0);
   CHECK(d3d12_sm_rules_cap_for_ddi(
            D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108, 110, &capped) ==
         D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
   CHECK(capped == 0);
   CHECK(d3d12_sm_rules_cap_for_ddi(
            D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, 110, &capped) ==
         D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
   CHECK(capped == 0);
}

int
main(void)
{
   case_model_values();
   case_arch_tables();
   case_sm60();
   case_sm62();
   case_sm66_sm67();
   case_list();
   case_arch_unknown();
   case_for_adapter();
   case_runtime_rules();
   case_sm_answers();
   case_sm_switch_text();
   case_sm69();

   printf("d3d12_sm_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
