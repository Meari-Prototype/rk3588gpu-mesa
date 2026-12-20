/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器模型逐级判定的纯函数（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm-caps/）。
 *
 * 输入是 Vulkan 的特性与属性的一份快照（struct d3d12_sm_inputs），输出是最高一档
 * 正式版着色器模型与第一个不满足的条件名。函数不做系统调用、不读模块状态、不写
 * 日志，只用参数算出结果，全收在本头文件（header-only，static inline），不引
 * Vulkan 头；D3D12 前端有两处输入来源，判定本身只有这一份：
 *   1. 能力回答（适配器上的 pfnGetCaps）：d3d12_sm_inputs_for_arch 按 GPU 架构号
 *      查表，表值取自 PanVK 物理设备的报告；能力回答与建设备时的核对都经
 *      d3d12_sm_rules_for_adapter 取这一侧的结果；
 *   2. 翻译选项（内部逻辑设备）：建设备时把后端表 shader_caps 带回的启用特性与
 *      属性填成同一个结构，判定一次存在设备对象上。
 *
 * 判定次序与条件逐条照 vkd3d-proton 的 d3d12_device_caps_init_shader_model
 * （libs/vkd3d/device.c）。与它不同的只有一处：6.2 一级不看
 * denormBehaviorIndependence（理由见下面 6.2 一段）。
 *
 * 条件名照 Vulkan 的字段名写，日志行直接用它，例如
 * "shader model capped at 6.5: computeDerivativeGroupLinear is false"。
 *
 * 判定最高到 6.9；适配器一侧另按本驱动报告的 DDI 构建号截断（6.9 正式版要求
 * 0118，见 d3d12_sm_rules_cap_for_ddi），设备上的判定与翻译选项不看构建号。
 *
 * 文档：D12-SM6-CAPS
 */

#ifndef D3D12_SM_RULES_H
#define D3D12_SM_RULES_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* 两个头只取常量与类型：本头报出的取值是 D3D12DDI_SHADER_MODEL 的 *_RELEASE_*
 * 一档，架构号是 D3D12_ARCH_V10、V12、V13。 */
#include "d3d12_adapter.h"
#include "d3d12_arch.h"
/* 适配器的硬件事实 struct d3d12_caps_adapter_hw（d3d12_sm_rules_for_adapter 的
 * 输入）。 */
#include "d3d12_caps_rules.h"

/* 6.9 正式版着色器模型的取值。WDK 10.0.28000 的 d3d12umddi.h定义过
 * D3D12DDI_SHADER_MODEL_6_9_RELEASE_0118（0x00060095），本仓库编译 d3d12 源文件
 * 用的 WDK 10.0.28000.2526 有这一项；它写在 typedef enum D3D12DDI_SHADER_MODEL 里，
 * 不是宏，预处理看不到，所以下面的 #ifndef 只能防同名宏被重复定义。WDK
 * 10.0.26100.6584 的同名头只有 6_9_EXPERIMENTAL_0108（0x00060090，第 3499 行）。 */
#ifndef D3D12_SM_6_9_RELEASE_0118
#define D3D12_SM_6_9_RELEASE_0118 0x00060095u
#endif

/* 6.9 要求的最大向量分量数（Vulkan 的 maxVectorComponents）。 */
#define D3D12_SM_MAX_VECTOR_COMPONENTS 1024u

/* 6.9 正式版所在的 DDI 构建号（D3D12DDI_BUILD_VERSION_0118）：驱动报告的构建号
 * 不到这一档时，适配器把最高一档截到 6.8。 */
#define D3D12_SM_DDI_BUILD_6_9 118u

/* 子组阶段与子组操作的位。取值与 Vulkan 的 VkShaderStageFlagBits、
 * VkSubgroupFeatureFlagBits 相同，本头不引 Vulkan 头，前端与 PanVK 两侧按同一组
 * 数值比较。编译期断言分三处：
 *   - d3d12_device_panvk.c 核对片元、计算两个阶段位与各子组操作位等于
 *     panvk_d3d12.h 的 PANVK_D3D12_SHADER_STAGE_* 与
 *     PANVK_D3D12_SUBGROUP_FEATURE_*；
 *   - panvk_d3d12_device.c 核对 PANVK_D3D12_* 等于 Vulkan 的取值；
 *   - 顶点、外壳、域、几何四个阶段位由单测 d3d12_panvk_device_test.c 直接与
 *     Vulkan 的取值核对。 */
#define D3D12_SM_STAGE_VERTEX (1u << 0)
#define D3D12_SM_STAGE_TESS_CTRL (1u << 1)
#define D3D12_SM_STAGE_TESS_EVAL (1u << 2)
#define D3D12_SM_STAGE_GEOMETRY (1u << 3)
#define D3D12_SM_STAGE_FRAGMENT (1u << 4)
#define D3D12_SM_STAGE_COMPUTE (1u << 5)

/* 顶点、外壳、域、几何四个图形阶段。PanVK 只在几何链可用时（v10 且几何开关
 * 打开）一起报这四个阶段的子组运算：这些阶段都改在计算上执行。 */
#define D3D12_SM_STAGES_PRE_RASTER                                     \
   (D3D12_SM_STAGE_VERTEX | D3D12_SM_STAGE_TESS_CTRL |                \
    D3D12_SM_STAGE_TESS_EVAL | D3D12_SM_STAGE_GEOMETRY)

#define D3D12_SM_SUBGROUP_BASIC (1u << 0)
#define D3D12_SM_SUBGROUP_VOTE (1u << 1)
#define D3D12_SM_SUBGROUP_ARITHMETIC (1u << 2)
#define D3D12_SM_SUBGROUP_BALLOT (1u << 3)
#define D3D12_SM_SUBGROUP_SHUFFLE (1u << 4)
#define D3D12_SM_SUBGROUP_SHUFFLE_RELATIVE (1u << 5)
#define D3D12_SM_SUBGROUP_CLUSTERED (1u << 6)
#define D3D12_SM_SUBGROUP_QUAD (1u << 7)
#define D3D12_SM_SUBGROUP_ROTATE (1u << 9)
#define D3D12_SM_SUBGROUP_ROTATE_CLUSTERED (1u << 10)

/* 6.0 一级要的六项子组操作与两个阶段，与 vkd3d-proton 的 required 与
 * required_stages 相同。shuffle 在 SPIR-V 1.5 之前是 WaveReadLaneAt 取动态一致
 * 下标的实现手段。阶段只要求片元与计算两个：别的阶段报不报不影响判定，
 * 那些阶段里的波形操作仍然翻译。 */
#define D3D12_SM_SUBGROUP_REQUIRED                                    \
   (D3D12_SM_SUBGROUP_BASIC | D3D12_SM_SUBGROUP_VOTE |                \
    D3D12_SM_SUBGROUP_ARITHMETIC | D3D12_SM_SUBGROUP_BALLOT |         \
    D3D12_SM_SUBGROUP_SHUFFLE | D3D12_SM_SUBGROUP_QUAD)

#define D3D12_SM_STAGES_REQUIRED \
   (D3D12_SM_STAGE_FRAGMENT | D3D12_SM_STAGE_COMPUTE)

/* 6.0 要求的最小波宽。 */
#define D3D12_SM_MIN_SUBGROUP_SIZE 4u

/* 判定的一份输入。字段名照 Vulkan 的特性与属性名写，判定用到的与只供能力回答与
 * 翻译选项用到的都在这里，避免第二处再取一遍：
 *
 * - min_subgroup_size、max_subgroup_size：Vulkan 1.3 的 minSubgroupSize 与
 *   maxSubgroupSize。6.0 一级按 vkd3d-proton 判 Vulkan 1.1 的 subgroupSize（不小于
 *   4），本结构不带 subgroupSize：PanVK 把 subgroupSize、minSubgroupSize 与
 *   maxSubgroupSize 报成同一个值（pan_subgroup_size），判定取 min 一侧。
 * - subgroup_ops、subgroup_stages：subgroupSupportedOperations 与
 *   subgroupSupportedStages，位用上面的常量。
 * - scalar_block_layout、uniform_buffer_standard_layout：6.0 一级要求二者之一，
 *   两者都供 D3D12 的紧凑 cbuffer 布局。
 * - shader_int16：6.0 一级要求为真（min16int 要译成真正的 16 位整数）。
 * - shader_float16、storage_buffer_16bit：不参与判定，供 1004 的 Native16BitOps
 *   与翻译选项。
 * - shader_int8、buffer_int64_atomics：6.6 一级要求为真。
 * - shared_int64_atomics、image_int64_atomics：不参与判定（6.6 只要求缓冲原子），
 *   供 1004 的 AtomicInt64OnGroupShared 与 AtomicInt64OnTypedResource。
 * - denorm_preserve_f32、denorm_ftz_f32：shaderDenormPreserveFloat32 与
 *   shaderDenormFlushToZeroFloat32，6.2 一级要求都为真。
 * - compute_derivative_linear：computeDerivativeGroupLinear，6.6 一级要求为真。
 * - required_subgroup_size_compute：requiredSubgroupSizeStages 是否含计算阶段，
 *   6.6 一级要求为真，或 min 与 max 相等（波宽固定，任何要求都满足）。
 * - maximal_reconvergence、quad_control：6.7 一级要求为真。
 * - compute_derivative_quads、storage_image_multisample：不参与判定，供能力回答与
 *   翻译选项（四元组组导数的原生写法、可写多重采样纹理）。
 * - shader_draw_parameters：6.8 一级要求为真（SV_StartVertexLocation 与
 *   SV_StartInstanceLocation 由翻译库译成 BaseVertex 与 BaseInstance）。
 * - integer_dot_product：不参与判定，供翻译选项（DXIL_SPV_OPTION_SHADER_I8_DOT）。
 * - maintenance8：不参与判定，供能力回答（1079 的高级纹理操作要可变偏移的
 *   纹理访问，该特性由 VK_KHR_maintenance8 放行）。
 * - maintenance9：6.9 一级要求为真（16 位与 64 位位运算的向量形式要
 *   VK_KHR_maintenance9 放行）。
 * - shader_int64：6.9 一级要求为真（提案 0044 的 Int64ShaderOps）。
 * - long_vector、max_vector_components：6.9 一级要求为真、上限不小于 1024
 *   （VK_EXT_shader_long_vector 的 longVector 与 maxVectorComponents）。不启用这项
 *   扩展时 SPIR-V 的向量最多 4 个分量，两项按假与 4 填。
 * - storage_image_sample_counts、sampled_image_color_sample_counts：不参与判定，
 *   供能力回答（1079 的可写多重采样纹理要求存储图像的采样数覆盖彩色图像的
 *   采样数，取值是 VkSampleCountFlags 的数值原值）。
 */
struct d3d12_sm_inputs {
   unsigned min_subgroup_size;
   unsigned max_subgroup_size;
   uint32_t subgroup_ops;
   uint32_t subgroup_stages;
   bool scalar_block_layout;
   bool uniform_buffer_standard_layout;
   bool shader_int16;
   bool shader_float16;
   bool shader_int8;
   bool storage_buffer_16bit;
   bool denorm_preserve_f32;
   bool denorm_ftz_f32;
   bool compute_derivative_linear;
   bool buffer_int64_atomics;
   bool shared_int64_atomics;
   bool image_int64_atomics;
   bool required_subgroup_size_compute;
   bool maximal_reconvergence;
   bool quad_control;
   bool compute_derivative_quads;
   bool storage_image_multisample;
   bool shader_draw_parameters;
   bool integer_dot_product;
   bool maintenance8;
   uint32_t storage_image_sample_counts;
   uint32_t sampled_image_color_sample_counts;
   bool shader_int64;
   bool maintenance9;
   bool long_vector;
   unsigned max_vector_components;
};

/* D3D12Core.dll 10.0.26100.9549（x64）在建设备时查询 1005 之后、查询 1062 之前
 * 核对最高正式版着色器模型与下列能力字段是否一致。核心级与 11_0 都做核对，普通级
 * 跳过。本函数按运行时的代码次序返回第一条违反的校验串原文，全部满足返回 NULL。
 *
 * AtomicInt64OnDescriptorHeapResource 不在结构里：最高档低于 6.6 时运行时直接把它
 * 清零，不报错。运行时对试验版档位的另一条分支会静默清零部分字段，也不进本函数：
 * 本驱动只报正式版，走在校验串上报错的分支。 */
struct d3d12_sm_runtime_fields {
   /* 1004 */
   bool native_16bit_ops;
   bool atomic_int64_typed_resource;
   bool atomic_int64_group_shared;
   bool derivatives_in_mesh_amp;
   unsigned wave_mma_tier;
   /* 1006 */
   unsigned view_instancing_tier;
   bool barycentrics;
   unsigned raytracing_tier;
   unsigned vrs_tier;
   unsigned mesh_shader_tier;
   unsigned sampler_feedback_tier;
   /* 1079 */
   bool advanced_texture_ops;
   bool writeable_msaa_textures;
};

static inline const char *
d3d12_sm_runtime_reject(D3D12DDI_SHADER_MODEL highest,
                        const struct d3d12_sm_runtime_fields *f)
{
   if (highest < D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 &&
       (f->atomic_int64_typed_resource || f->atomic_int64_group_shared ||
        f->derivatives_in_mesh_amp || f->wave_mma_tier != 0))
      return "Drivers that expose AtomicInt64OnTypedResource, "
             "AtomicInt64OnGroupShared, AtomicInt64OnDescriptorHeapResource, "
             "DerivativesInMeshAndAmplificationShaders or WaveMMATier must "
             "expose shader model 6.6.";
   if (highest < D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093 &&
       f->advanced_texture_ops)
      return "Drivers that support AdvancedTextureOpsSupported must expose "
             "shader model 6.7.";
   if (highest < D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093 &&
       f->writeable_msaa_textures)
      return "Drivers that support WriteableMSAATexturesSupported must expose "
             "shader model 6.7.";
   if (highest < D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071 &&
       f->raytracing_tier > 10)
      return "Drivers that support raytracing tier 1.1 must expose shader "
             "model 6.5.";
   if (highest < D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071 &&
       f->sampler_feedback_tier > 0)
      return "Drivers that support sampler feedback tier 1.0 must expose "
             "shader model 6.5.";
   if (highest < D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071 &&
       f->mesh_shader_tier > 0)
      return "Drivers that support mesh shader 1.0 must expose shader model "
             "6.5.";
   if (highest < D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062 && f->vrs_tier > 1)
      return "Drivers that support variable shading rate tier 2+ must expose "
             "shader model 6.4.";
   if (highest < D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054 &&
       f->raytracing_tier != 0)
      return "Drivers that support raytracing must expose shader model 6.3.";
   if (highest < D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042 &&
       f->native_16bit_ops)
      return "Drivers that support Native16BitOps must expose shader model "
             "6.2.";
   if (highest < D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033 &&
       f->view_instancing_tier >= 1)
      return "Drivers that support D3D12DDI_VIEW_INSTANCING_TIER_1 or greater "
             "must expose shader model 6.1.";
   if (highest < D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033 && f->barycentrics)
      return "Drivers that report BarycentricsSupported = TRUE must expose "
             "shader model 6.1.";
   return NULL;
}

/* 1004 里受着色器模型一致性规则约束、同时供诊断开关改写的三个字段。位只追加，
 * 已有的位值不变。 */
#define D3D12_SM_FIELD_NATIVE16 (1u << 0)           /* Native16BitOps */
#define D3D12_SM_FIELD_GROUP_SHARED_INT64 (1u << 1) /* AtomicInt64OnGroupShared */
#define D3D12_SM_FIELD_TYPED_INT64 (1u << 2) /* AtomicInt64OnTypedResource */
#define D3D12_SM_FIELD_ALL                                                   \
   (D3D12_SM_FIELD_NATIVE16 | D3D12_SM_FIELD_GROUP_SHARED_INT64 |            \
    D3D12_SM_FIELD_TYPED_INT64)

/* 三项回答都先让强制置假的开关生效，再看 GPU 是否支持。强制置真只绕过最高档的
 * 要求，不能把 GPU 不支持的字段置真；未设开关时按运行时要求的最低档回答。 */
static inline bool
d3d12_sm_answer_native16(D3D12DDI_SHADER_MODEL highest,
                         const struct d3d12_sm_inputs *in, unsigned false_mask,
                         unsigned true_mask)
{
   if ((false_mask & D3D12_SM_FIELD_NATIVE16) != 0)
      return false;
   if (!in->shader_float16 || !in->shader_int16 || !in->storage_buffer_16bit)
      return false;
   if ((true_mask & D3D12_SM_FIELD_NATIVE16) != 0)
      return true;
   return highest >= D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042;
}

static inline bool
d3d12_sm_answer_group_shared_int64(D3D12DDI_SHADER_MODEL highest,
                                   const struct d3d12_sm_inputs *in,
                                   unsigned false_mask, unsigned true_mask)
{
   if ((false_mask & D3D12_SM_FIELD_GROUP_SHARED_INT64) != 0)
      return false;
   if (!in->shared_int64_atomics)
      return false;
   if ((true_mask & D3D12_SM_FIELD_GROUP_SHARED_INT64) != 0)
      return true;
   return highest >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082;
}

/* 类型化资源（类型化缓冲与纹理，格式 R32G32_UINT）上的 64 位原子。GPU 一侧看
 * shaderImageInt64Atomics：翻译库把这类资源声明成 R64UI 的存储图像或存储纹素缓冲，
 * PanVK 按着色器里的格式降成 64 位原子。描述符仍按 R32G32_UINT 写：Mali 上
 * R32G32_UINT 与 R64_UINT 是同一个硬件格式 RG32UI，纹素步长都是 8 字节。 */
static inline bool
d3d12_sm_answer_typed_int64(D3D12DDI_SHADER_MODEL highest,
                            const struct d3d12_sm_inputs *in,
                            unsigned false_mask, unsigned true_mask)
{
   if ((false_mask & D3D12_SM_FIELD_TYPED_INT64) != 0)
      return false;
   if (!in->image_int64_atomics)
      return false;
   if ((true_mask & D3D12_SM_FIELD_TYPED_INT64) != 0)
      return true;
   return highest >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082;
}

/* RK_D3D12_SM_MAX：只认 6_0～6_9。NULL 与空串表示未设，不截断；其它原文由调用方
 * 写一行原因后按未设处理。 */
static inline unsigned
d3d12_sm_max_from_text(const char *text, int *known)
{
   static const char *const names[] = {"6_0", "6_1", "6_2", "6_3", "6_4",
                                      "6_5", "6_6", "6_7", "6_8", "6_9"};
   static const D3D12DDI_SHADER_MODEL models[] = {
      D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
      D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
      D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054,
      D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
      D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
      D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
      D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
      (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118,
   };
   unsigned i;

   if (text == NULL || text[0] == '\0') {
      *known = 1;
      return 0;
   }
   for (i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
      if (strcmp(text, names[i]) == 0) {
         *known = 1;
         return (unsigned)models[i];
      }
   }
   *known = 0;
   return 0;
}

/* RK_D3D12_SM_FALSE 与 RK_D3D12_SM_TRUE：按逗号逐段精确匹配，不去空格。某段认不出
 * 时 known 为 0，但其它认出的段仍生效；空段也算认不出。NULL 与空串表示未设。 */
static inline unsigned
d3d12_sm_field_mask_from_text(const char *text, int *known)
{
   const char *part = text;
   unsigned mask = 0;

   *known = 1;
   if (text == NULL || text[0] == '\0')
      return 0;

   for (;;) {
      const char *comma = strchr(part, ',');
      size_t len = comma != NULL ? (size_t)(comma - part) : strlen(part);

      if (len == sizeof("Native16BitOps") - 1 &&
          memcmp(part, "Native16BitOps", len) == 0) {
         mask |= D3D12_SM_FIELD_NATIVE16;
      } else if (len == sizeof("AtomicInt64OnGroupShared") - 1 &&
                 memcmp(part, "AtomicInt64OnGroupShared", len) == 0) {
         mask |= D3D12_SM_FIELD_GROUP_SHARED_INT64;
      } else if (len == sizeof("AtomicInt64OnTypedResource") - 1 &&
                 memcmp(part, "AtomicInt64OnTypedResource", len) == 0) {
         mask |= D3D12_SM_FIELD_TYPED_INT64;
      } else if (len == sizeof("all") - 1 && memcmp(part, "all", len) == 0) {
         mask |= D3D12_SM_FIELD_ALL;
      } else {
         *known = 0;
      }
      if (comma == NULL)
         break;
      part = comma + 1;
   }
   return mask;
}

/* 只解析三个着色器模型诊断开关，不写旧字段与适配器硬件事实。调用方必须在
 * d3d12_caps_switches_decide 之后调用，不能把这个解析塞进旧函数：旧函数的单测与
 * 调用方可以只构造前两项。 */
static inline void
d3d12_sm_switches_decide(const struct d3d12_caps_switches *in,
                         struct d3d12_caps_switch_state *out)
{
   out->sm_max = d3d12_sm_max_from_text(in->sm_max, &out->sm_max_known);
   out->sm_false =
      d3d12_sm_field_mask_from_text(in->sm_false, &out->sm_false_known);
   out->sm_true =
      d3d12_sm_field_mask_from_text(in->sm_true, &out->sm_true_known);
}

/* 逐级判定：返回最高一档正式版着色器模型，*first_unmet 写第一个不满足的条件名
 * （Vulkan 字段名）；全部满足时 *first_unmet 为 NULL。first_unmet 不得为空。
 *
 * - 6.0：子组宽不小于 4；六项子组操作齐全；片元与计算两个阶段；标量块布局或统一
 *   缓冲标准布局；shaderInt16。不满足时停在 5.1。
 * - 6.1：视图号与重心坐标是可选特性（本包报不支持），这一级没有硬性要求。
 * - 6.2：shaderDenormFlushToZeroFloat32 与 shaderDenormPreserveFloat32 都为真。
 *   不看 denormBehaviorIndependence，与 vkd3d-proton 不同。理由：DXIL 只控制
 *   FP32 的反规格化，D3D12 要求 FP16 与 FP64 保留反规格化，所以 D3D12 只会要
 *   "FP32 冲零加 FP16 保留"与"FP32 保留加 FP16 保留"两种组合；Mali 第 9 代以后
 *   的着色器描述符三种冲零方式（保留、DX11 的只冲 FP32、全部冲零）都覆盖，硬件
 *   缺的只有"FP16 冲零、FP32 保留"一种，而 D3D12 不会要这一种。PanVK 报
 *   denormBehaviorIndependence 为 NONE 是不让 Vulkan 应用要到那一组合，不是
 *   硬件缺 FP32 的这两种。vkd3d-proton 运行在任意 Vulkan 驱动上只能按属性表判，
 *   本驱动的翻译结果只交给 PanVK，硬件事实按两个 FP32 属性核。
 * - 6.3、6.4、6.5：在 6.2 之上没有硬性要求（6.3 的对象是光线追踪库，6.4 的变量
 *   速率着色是可选项，6.5 的 WaveMulti 与 WaveMultiPrefix 由普通子组操作实现）。
 * - 6.6：计算着色器的线性组导数、shaderBufferInt64Atomics、shaderInt8、计算阶段
 *   在 requiredSubgroupSizeStages 里（波宽固定时这一条自动满足）。
 * - 6.7：shaderMaximalReconvergence 与 shaderQuadControl。
 * - 6.8：起点顶点号与起点实例号（shaderDrawParameters，翻译库把它们译成
 *   BaseVertex 与 BaseInstance）；波大小区间与扩展的比较采样没有驱动侧的硬性
 *   要求，本驱动也不报工作图。
 * - 6.9：次序固定，依次是 shaderFloat16、shaderInt16、storageBuffer16BitAccess
 *   （提案 0044 的原生 16 位三项）、shaderInt64（同一提案的 64 位整数；波操作已由
 *   6.0 一级保证）、maintenance9（16 位与 64 位位运算的向量形式要它）、longVector
 *   与 maxVectorComponents 不小于 1024。
 */
static inline D3D12DDI_SHADER_MODEL
d3d12_sm_rules_highest(const struct d3d12_sm_inputs *in,
                       const char **first_unmet)
{
   if (in->min_subgroup_size < D3D12_SM_MIN_SUBGROUP_SIZE) {
      *first_unmet = "minSubgroupSize";
      return D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
   }
   if ((in->subgroup_ops & D3D12_SM_SUBGROUP_REQUIRED) !=
       D3D12_SM_SUBGROUP_REQUIRED) {
      *first_unmet = "subgroupSupportedOperations";
      return D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
   }
   if ((in->subgroup_stages & D3D12_SM_STAGES_REQUIRED) !=
       D3D12_SM_STAGES_REQUIRED) {
      *first_unmet = "subgroupSupportedStages";
      return D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
   }
   if (!in->scalar_block_layout && !in->uniform_buffer_standard_layout) {
      /* 两个布局特性满足其一即可，名字取前者。 */
      *first_unmet = "scalarBlockLayout";
      return D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
   }
   if (!in->shader_int16) {
      *first_unmet = "shaderInt16";
      return D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011;
   }

   /* 6.1：没有硬性要求。 */
   if (!in->denorm_ftz_f32) {
      *first_unmet = "shaderDenormFlushToZeroFloat32";
      return D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033;
   }
   if (!in->denorm_preserve_f32) {
      *first_unmet = "shaderDenormPreserveFloat32";
      return D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033;
   }

   /* 6.3、6.4、6.5：没有硬性要求。 */
   if (!in->compute_derivative_linear) {
      *first_unmet = "computeDerivativeGroupLinear";
      return D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
   }
   if (!in->buffer_int64_atomics) {
      *first_unmet = "shaderBufferInt64Atomics";
      return D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
   }
   if (!in->shader_int8) {
      *first_unmet = "shaderInt8";
      return D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
   }
   if (!in->required_subgroup_size_compute &&
       in->min_subgroup_size != in->max_subgroup_size) {
      *first_unmet = "requiredSubgroupSizeStages";
      return D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
   }
   if (!in->maximal_reconvergence) {
      *first_unmet = "shaderMaximalReconvergence";
      return D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082;
   }
   if (!in->quad_control) {
      *first_unmet = "shaderQuadControl";
      return D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082;
   }
   if (!in->shader_draw_parameters) {
      *first_unmet = "shaderDrawParameters";
      return D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093;
   }

   /* 6.9 一级，次序固定；条件名照 Vulkan 字段名。 */
   if (!in->shader_float16) {
      *first_unmet = "shaderFloat16";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   if (!in->shader_int16) {
      *first_unmet = "shaderInt16";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   if (!in->storage_buffer_16bit) {
      *first_unmet = "storageBuffer16BitAccess";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   if (!in->shader_int64) {
      *first_unmet = "shaderInt64";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   if (!in->maintenance9) {
      *first_unmet = "maintenance9";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   if (!in->long_vector) {
      *first_unmet = "longVector";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   if (in->max_vector_components < D3D12_SM_MAX_VECTOR_COMPONENTS) {
      *first_unmet = "maxVectorComponents";
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }

   *first_unmet = NULL;
   return (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118;
}

/* 报给运行时之前按本驱动报告的 DDI 构建号截断：6.9 正式版要求 0118 的接口版本，
 * 构建号不到 118 时最高一档截到 6.8 并置 *capped；其余档位与构建号无关，原样
 * 返回、*capped 为 0。截断只在适配器一侧（能力回答）做，设备上的判定与翻译选项
 * 不看 DDI 构建号。ddi_build 取 D3D12DDI_BUILD_VERSION_* 一类的数值（0118 是
 * 118）。capped 不得为空。 */
static inline D3D12DDI_SHADER_MODEL
d3d12_sm_rules_cap_for_ddi(D3D12DDI_SHADER_MODEL highest, unsigned ddi_build,
                           int *capped)
{
   *capped = 0;
   if (highest >= (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118 &&
       ddi_build < D3D12_SM_DDI_BUILD_6_9) {
      *capped = 1;
      return D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   }
   return highest;
}

/* 由最高一档列 0011 要的列表：5.1 起，各正式版逐档到 highest，返回全部个数。
 * 运行时要求列表里有 5.1、至少一个正式版、正式版从报出的最高一档往下连续，
 * 按本表写出的列表三条都满足。out 可以为空（只取个数）；capacity 不够时只写前
 * capacity 项，返回值仍是全部个数，调用方据此回答实际个数（与能力回答里现有的
 * 截断规则一致）。取值按数值递增，相邻两档之间的 EXPERIMENTAL 取值也落在区间
 * 里，因此按数值比较即可。
 */
static inline unsigned
d3d12_sm_rules_list(D3D12DDI_SHADER_MODEL highest,
                    D3D12DDI_SHADER_MODEL *out, unsigned capacity)
{
   static const D3D12DDI_SHADER_MODEL models[] = {
      D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
      D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
      D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054,
      D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
      D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
      D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
      D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
      (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118,
   };
   const unsigned total = (unsigned)(sizeof(models) / sizeof(models[0]));
   unsigned count = 0;
   unsigned n;

   while (count < total && models[count] <= highest)
      count++;
   n = capacity < count ? capacity : count;
   if (out != NULL && n != 0)
      memcpy(out, models, n * sizeof(models[0]));
   return count;
}

/* 着色器模型的下划线名（不带 "RELEASE" 段，例如 "6_5"），0011 的摘要串与单测
 * 共用。本头认不出的取值回 "unknown"。 */
static inline const char *
d3d12_sm_rules_model_name(D3D12DDI_SHADER_MODEL model)
{
   switch (model) {
   case D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011:
      return "5_1";
   case D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011:
      return "6_0";
   case D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033:
      return "6_1";
   case D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042:
      return "6_2";
   case D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054:
      return "6_3";
   case D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062:
      return "6_4";
   case D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071:
      return "6_5";
   case D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082:
      return "6_6";
   case D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093:
      return "6_7";
   case D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108:
      return "6_8";
   case D3D12_SM_6_9_RELEASE_0118:
      return "6_9";
   default:
      return "unknown";
   }
}

/* 着色器模型的日志名，点号形式（例如 "6.5"），建设备时的建成行与原因行用它，与
 * D3D12 的写法一致；0011 的摘要串用上面的下划线形式（models=5_1,6_0,...）。本头
 * 认不出的取值同样回 "unknown"。 */
static inline const char *
d3d12_sm_rules_model_name_dotted(D3D12DDI_SHADER_MODEL model)
{
   switch (model) {
   case D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011:
      return "5.1";
   case D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011:
      return "6.0";
   case D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033:
      return "6.1";
   case D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042:
      return "6.2";
   case D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054:
      return "6.3";
   case D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062:
      return "6.4";
   case D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071:
      return "6.5";
   case D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082:
      return "6.6";
   case D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093:
      return "6.7";
   case D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108:
      return "6.8";
   case D3D12_SM_6_9_RELEASE_0118:
      return "6.9";
   default:
      return "unknown";
   }
}

/* 按 GPU 架构号取一份表值：架构 10、12、13 各是 PanVK 物理设备的报告，只取本包
 * 启用的特性与判定、能力回答要用的属性。三个架构的取值除子组阶段外逐项相同
 * （PanVK 的 shaderFloat16 从 PAN_ARCH 10 起为真，其余判定项在 9 以上没有分支，
 * 波宽 pan_subgroup_size 对 9 以上一律是 16），因此共用一份表，只有子组阶段按
 * 架构分开：v10 在几何链可用时另报顶点、外壳、域、几何四个阶段
 * （D3D12_SM_STAGES_PRE_RASTER，这些阶段的子组运算改在计算上执行），表值取
 * 几何开关的缺省（打开），共六个阶段；v12、v13 没有几何链，只有片元与计算。
 * 子组阶段在判定里只看片元与计算两位（D3D12_SM_STAGES_REQUIRED），多出的四位
 * 不改变判定结果。将来别的项按代分叉时同样按架构拆开。其它架构号（本前端没有
 * 函数表的 9 与更早的 Midgard、Bifrost）回假，由调用方写原因。
 *
 * 表值与内部逻辑设备一致：shaderImageInt64Atomics 在第 9 代起由 PanVK 报告，
 * 表里为真（它不参与判定）；computeDerivativeGroupLinear、computeDerivativeGroupQuads、
 * shaderQuadControl、shaderMaximalReconvergence、shaderStorageImageMultisample、
 * shaderDrawParameters 与 maintenance8 都由内部设备启用，建设备时的判定与按架构号
 * 的判定相同，都答到 6.9，没有不满足的条件。
 *
 * 6.9 一级的四项：shaderInt64 与 maintenance9 为真（PanVK 分别报告 shaderInt64 与
 * VK_KHR_maintenance9，后者在内部设备上也要启用）；long_vector 为真、
 * max_vector_components 为 1024——PanVK 在各架构报告 VK_EXT_shader_long_vector、
 * longVector 与 maxVectorComponents = 1024（规范规定的最小值），内部设备随该扩展
 * 启用 longVector（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm69/）。
 *
 * 两项采样数掩码取 PanVK 在架构 10 及以上报出的同一组采样数。panvk_get_sample_counts
 * 至少报 1 与 4 两档（Vulkan 要求至少 4 倍），架构 12 起另有 2，按各代的 tile
 * buffer 大小还可能多出 8 与 16；本驱动只比较存储图像与彩色图像的覆盖关系，不把
 * 数值报给运行时，因此按 1 与 4 两档写（与单测的假后端相同），两项相等。
 */
static inline bool
d3d12_sm_inputs_for_arch(unsigned arch, struct d3d12_sm_inputs *out)
{
   switch (arch) {
   case D3D12_ARCH_V10:
   case D3D12_ARCH_V12:
   case D3D12_ARCH_V13:
      break;
   default:
      return false;
   }

   /* 来源：panvk_vX_physical_device.c 的特性表与属性表（shaderInt64、shaderInt16、
    * shaderFloat16、shaderInt8、storageBuffer16BitAccess、三项 64 位原子、
    * 两项布局、shaderIntegerDotProduct、shaderQuadControl、
    * shaderMaximalReconvergence、shaderStorageImageMultisample、
    * computeDerivativeGroupQuads、computeDerivativeGroupLinear 与
    * shaderDrawParameters 与 maintenance8、maintenance9 为真；subgroupSupportedStages
    * 在 v10 是顶点、外壳、域、几何、片元与计算，在 v12、v13 是片元与计算；
    * subgroupSupportedOperations 是十位；两项 FP32 反规格化属性为真；
    * minSubgroupSize 与 maxSubgroupSize 是 16；requiredSubgroupSizeStages 只含
    * 计算）。图像 64 位原子随 VK_EXT_shader_image_atomic_int64 在 9 以上报告，
    * 这一项为真；longVector 随 VK_EXT_shader_long_vector 在各架构报告，
    * maxVectorComponents 是 1024。 */
   *out = (struct d3d12_sm_inputs){
      .min_subgroup_size = 16,
      .max_subgroup_size = 16,
      .subgroup_ops = D3D12_SM_SUBGROUP_BASIC | D3D12_SM_SUBGROUP_VOTE |
                      D3D12_SM_SUBGROUP_ARITHMETIC |
                      D3D12_SM_SUBGROUP_BALLOT | D3D12_SM_SUBGROUP_SHUFFLE |
                      D3D12_SM_SUBGROUP_SHUFFLE_RELATIVE |
                      D3D12_SM_SUBGROUP_CLUSTERED | D3D12_SM_SUBGROUP_QUAD |
                      D3D12_SM_SUBGROUP_ROTATE |
                      D3D12_SM_SUBGROUP_ROTATE_CLUSTERED,
      .subgroup_stages =
         D3D12_SM_STAGE_FRAGMENT | D3D12_SM_STAGE_COMPUTE |
         (arch == D3D12_ARCH_V10 ? D3D12_SM_STAGES_PRE_RASTER : 0),
      .scalar_block_layout = true,
      .uniform_buffer_standard_layout = true,
      .shader_int16 = true,
      .shader_float16 = true,
      .shader_int8 = true,
      .storage_buffer_16bit = true,
      .denorm_preserve_f32 = true,
      .denorm_ftz_f32 = true,
      .compute_derivative_linear = true,
      .buffer_int64_atomics = true,
      .shared_int64_atomics = true,
      .image_int64_atomics = true,
      .required_subgroup_size_compute = true,
      .maximal_reconvergence = true,
      .quad_control = true,
      .compute_derivative_quads = true,
      .storage_image_multisample = true,
      .shader_draw_parameters = true,
      .integer_dot_product = true,
      .maintenance8 = true,
      .storage_image_sample_counts = 0x5u,
      .sampled_image_color_sample_counts = 0x5u,
      .shader_int64 = true,
      .maintenance9 = true,
      .long_vector = true,
      .max_vector_components = D3D12_SM_MAX_VECTOR_COMPONENTS,
   };
   return true;
}

/* 适配器的着色器模型按哪一种依据得出。 */
enum d3d12_sm_adapter_basis {
   /* 按架构号的表值判定（d3d12_sm_inputs_for_arch 与 d3d12_sm_rules_highest）。 */
   D3D12_SM_ADAPTER_FROM_TABLE = 0,
   /* hw.valid 为假：适配器私有信息里没有 GPU 号，按 6.0 回答。 */
   D3D12_SM_ADAPTER_NO_HW,
   /* GPU 号换算出的架构号没有表值（本前端只编 10、12、13），按 6.0 回答。 */
   D3D12_SM_ADAPTER_UNKNOWN_ARCH,
};

/* 适配器一侧着色器模型的判定结果。 */
struct d3d12_sm_adapter_result {
   D3D12DDI_SHADER_MODEL highest;
   /* 按表值判定且停在某一档时是第一个不满足的条件名（Vulkan 字段名）；全部满足
    * 与按 6.0 回答的两种情况为 NULL。 */
   const char *first_unmet;
   enum d3d12_sm_adapter_basis basis;
   /* hw.valid 为真时是 GPU 号换算出的架构号，否则为 0。 */
   unsigned arch;
   /* 判定用的表值；按 6.0 回答的两种情况全部为 0。 */
   struct d3d12_sm_inputs in;
};

/* 适配器回答的着色器模型（pfnGetCaps 的 0011 列表里最高的一档）。能力回答
 * （d3d12_caps.c）与建设备时的核对（d3d12_device.c）都调本函数，规则只有这一份：
 * - hw 为空或 hw->valid 为假：硬件事实不明，按 6.0 回答。6.0 是没有硬件事实时
 *   一直报的一档，不降级。
 * - 架构号没有表值：同样按 6.0 回答。
 * - 否则按架构号取表值判定一次。
 * 按 6.0 回答的两种情况不是判定里的条件，first_unmet 为 NULL，原因由 basis
 * 区分。本函数不写日志，两处调用方按各自的场合写原因行。out 不得为空。 */
static inline void
d3d12_sm_rules_for_adapter(const struct d3d12_caps_adapter_hw *hw,
                           struct d3d12_sm_adapter_result *out)
{
   memset(out, 0, sizeof(*out));
   out->highest = D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011;
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_SM_ADAPTER_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (!d3d12_sm_inputs_for_arch(out->arch, &out->in)) {
      out->basis = D3D12_SM_ADAPTER_UNKNOWN_ARCH;
      return;
   }
   out->basis = D3D12_SM_ADAPTER_FROM_TABLE;
   out->highest = d3d12_sm_rules_highest(&out->in, &out->first_unmet);
}

#endif /* D3D12_SM_RULES_H */
