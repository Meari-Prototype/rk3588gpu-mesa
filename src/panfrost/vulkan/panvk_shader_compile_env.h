/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-COMP

/*
 * 着色器的编译环境：使编译结果不同、又不由驱动版本决定的输入。
 *
 * 分工：driverUUID 由 mesa 版本号、格式版本号与序列化布局快照派生，回答"这份
 * 数据能不能按本驱动的格式读"。pipelineCacheUUID 与 shaderBinaryUUID 在此之上
 * 再散列 GPU 型号与编译环境里由物理设备和进程决定的各项（最大核号、两个调试
 * 开关、子组阶段位与三个光线追踪调优字节，即从
 * PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET 起的全部字节，
 * panvk_shader_compile_env_uuid_hash）：这些项在上报 UUID 之前就已确定。规范
 * 保证同一 shaderBinaryUUID 的二进制可以建出与原对象功能等价的着色器
 * [参考: ext-src/vulkan-docs/chapters/shaders.adoc:903-939]，
 * 所以它们不同的设备或进程必须报不同的 UUID。已启用特性属于逻辑设备，物理设备
 * 上报 UUID 时还不知道，不进 UUID。编译环境另用在两处：
 *   - 着色器缓存键：panvk_hash_state 把它散列进键，编译环境不同的设备或进程
 *     不命中彼此的缓存条目。
 *   - 着色器二进制：序列化时写在阶段号之后，读回时与当前设备的编译环境逐项
 *     比对，任一项不同即拒绝（VK_INCOMPATIBLE_SHADER_BINARY_EXT）。UUID 相同时
 *     只有已启用特性一项会不同：已启用特性不同的逻辑设备之间，同一 UUID 的二进制
 *     被拒绝，这一点与规范上述的兼容保证不一致。
 *
 * 各项：
 *   - features：逻辑设备已启用的、编译路径读取的特性，次序见
 *     panvk_compile_feature_at，每项 0 或 1。
 *   - core_max_id：预处理内联进着色器的最大着色核号，即 shader_present 的最高
 *     位号。核心配置不同的 GPU 只在这一项不同时，编出的二进制也不同。
 *   - gs_xfb_trace：环境变量 RK_GS_XFB_TRACE 是否打开。打开时带流输出的几何
 *     着色器多编写记录。
 *   - polygon_mode_positions：PANVK_DEBUG 是否含 polygon_mode_positions。打开时
 *     多边形模式几何着色器的光栅化段多编位置记录。
 *   - subgroup_stages：物理设备报告的 subgroupSupportedStages，随架构与环境变量
 *     RK_VK_GS 变化。它决定顶点与域着色器是否为结果取决于通道组成的子组运算多编
 *     软件变体，绘制时的选路也读它：阶段位不同的进程之间读回的着色器，要么缺少
 *     绘制要走的软件变体，要么依赖不可用的几何链。PanVK 报出的位都不高于
 *     VK_SHADER_STAGE_MESH_BIT_EXT（0x80），存一个字节；取值处
 *     （panvk_per_arch(subgroup_supported_stages)）在编译期核对高位为 0。
 *   - rt_stack_pipeline：光追管线的遍历栈，0 为私有栈、4～64 为共享栈项数
 *     （RK_VK_RT_STACK 的前一项）。
 *   - rt_stack_ray_query：光线查询的共享栈项数，0 为 auto（起点的每光线 16 项、
 *     一个着色器里有多个光线查询时 8 项）、4～64 为项数（RK_VK_RT_STACK 的
 *     后一项）。
 *   - rt_swizzle_box16：光线生成启动下标的排布与 box16 合一个字节的两位，位 0 为
 *     RK_VK_RT_SWIZZLE（1 按 4×4 小块排布）、位 1 为 RK_VK_RT_BOX16（1 编码并
 *     遍历 box16），其余位为 0。四个旋钮的定义见 panvk_rt_tuning.h；层级 1.2 的两项
 *     不改编出的着色器代码，因此不进本结构。
 * 编译路径读到新的输入时，把它加进本结构与 panvk_shader_compile_env_to_bytes，
 * 并递增 PANVK_SHADER_BINARY_FORMAT_VERSION：二进制里的编译环境多一个字节，
 * 格式随之改变。最后三个字节由进程的四个调优旋钮决定（RK_VK_RT_BUILD 只改构建
 * 着色器的派发，不进本结构）。
 *
 * 散列、序列化与比对都按 panvk_shader_compile_env_to_bytes 给出的字节次序，
 * 不按结构的 C 布局，所以本结构不进布局快照。
 */

#ifndef PANVK_SHADER_COMPILE_ENV_H
#define PANVK_SHADER_COMPILE_ENV_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/bitscan.h"
#include "util/blob.h"
#include "util/macros.h"
#include "util/mesa-blake3.h"
#include "util/mesa-sha1.h"
#include "vk_physical_device_features.h"

/* 编译路径读取的已启用特性的个数 */
#define PANVK_COMPILE_FEATURE_COUNT 8

/* 编译环境里由物理设备与进程决定的一组字节的起点：在已启用特性之后，到结尾 */
#define PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET PANVK_COMPILE_FEATURE_COUNT

/* 编译环境的字节数：特性各一个字节，另加核号、两个调试开关、子组阶段位与三个
 * 光线追踪调优字节 */
#define PANVK_SHADER_COMPILE_ENV_SIZE (PANVK_COMPILE_FEATURE_COUNT + 7)

/* subgroup_stages 一个字节能存的阶段位 */
#define PANVK_SHADER_COMPILE_ENV_STAGES_MASK 0xffu

struct panvk_compile_feature {
   const char *name;
   size_t offset;
};

/*
 * 编译路径读取的已启用特性，第 i 项。各项影响编译的位置：
 *   - multiViewport、shaderClipDistance、shaderCullDistance、fillModeNonSolid：
 *     决定 fixed_varying_mask（varying 的槽位布局），并决定片元着色器是否插入
 *     视口裁剪、距离判断与朝向开关（panvk_vX_shader_variants.c 的 compile_shader_variants）。
 *   - vertexPipelineStoresAndAtomics：顶点与域着色器是否收集 writes_memory、
 *     是否为副作用多编软件变体。
 *   - geometryShader：顶点着色器是否多编软件变体（邻接拓扑走内部直通几何着色器）。
 *   - pipelineStatisticsQuery：片元着色器是否插入片元调用计数。
 *   - nullDescriptor：pan_compile_inputs.robust_descriptors 与描述符降低的
 *     null_descriptor_support（panvk_vX_nir_lower_descriptors.c）。运行时的健壮性
 *     状态里也有这一位，这里仍列出，因为驱动直接读设备的特性，不读健壮性状态。
 * 只列影响编译的特性：其余特性不同的设备仍可共用缓存。
 */
static inline const struct panvk_compile_feature *
panvk_compile_feature_at(unsigned i)
{
#define PANVK_COMPILE_FEATURE(f) {#f, offsetof(struct vk_features, f)}
   static const struct panvk_compile_feature features[] = {
      PANVK_COMPILE_FEATURE(multiViewport),
      PANVK_COMPILE_FEATURE(shaderClipDistance),
      PANVK_COMPILE_FEATURE(shaderCullDistance),
      PANVK_COMPILE_FEATURE(fillModeNonSolid),
      PANVK_COMPILE_FEATURE(vertexPipelineStoresAndAtomics),
      PANVK_COMPILE_FEATURE(geometryShader),
      PANVK_COMPILE_FEATURE(pipelineStatisticsQuery),
      PANVK_COMPILE_FEATURE(nullDescriptor),
   };
#undef PANVK_COMPILE_FEATURE
   static_assert(ARRAY_SIZE(features) == PANVK_COMPILE_FEATURE_COUNT,
                 "PANVK_COMPILE_FEATURE_COUNT 与特性表的项数不同");

   assert(i < PANVK_COMPILE_FEATURE_COUNT);
   return &features[i];
}

struct panvk_shader_compile_env {
   uint8_t features[PANVK_COMPILE_FEATURE_COUNT];
   uint8_t core_max_id;
   uint8_t gs_xfb_trace;
   uint8_t polygon_mode_positions;
   uint8_t subgroup_stages;
   uint8_t rt_stack_pipeline;
   uint8_t rt_stack_ray_query;
   uint8_t rt_swizzle_box16;
};

/* 预处理内联进着色器的最大着色核号。shader_present 为 0 时得 0xff：不是任何
 * 真实配置的值，编译路径另行断言它不为 0。 */
static inline uint8_t
panvk_shader_core_max_id(uint64_t shader_present)
{
   return (uint8_t)(util_last_bit64(shader_present) - 1);
}

/* 按给定的输入填编译环境，含三个光线追踪调优字节。enabled_features 为 NULL 时
 * 特性按全部关闭计算，与 compile_shader_variants 对 NULL 的处理相同。
 * subgroup_stages 是物理设备报告的 subgroupSupportedStages，只取
 * PANVK_SHADER_COMPILE_ENV_STAGES_MASK 内的位（报出的位都在其内，见文件头）。
 * rt_stack_pipeline、rt_stack_ray_query 与 rt_swizzle_box16 是三个光线追踪调优
 * 字节，取值见 panvk_rt_tuning.h。 */
static inline void
panvk_shader_compile_env_init_rt(struct panvk_shader_compile_env *env,
                                 const struct vk_features *enabled_features,
                                 uint64_t shader_present, bool gs_xfb_trace,
                                 bool polygon_mode_positions,
                                 uint32_t subgroup_stages,
                                 uint8_t rt_stack_pipeline,
                                 uint8_t rt_stack_ray_query,
                                 uint8_t rt_swizzle_box16)
{
   memset(env, 0, sizeof(*env));

   for (unsigned i = 0; i < PANVK_COMPILE_FEATURE_COUNT; i++) {
      const size_t offset = panvk_compile_feature_at(i)->offset;

      env->features[i] =
         enabled_features != NULL &&
               *(const bool *)((const char *)enabled_features + offset)
            ? 1
            : 0;
   }

   env->core_max_id = panvk_shader_core_max_id(shader_present);
   env->gs_xfb_trace = gs_xfb_trace ? 1 : 0;
   env->polygon_mode_positions = polygon_mode_positions ? 1 : 0;
   env->subgroup_stages =
      (uint8_t)(subgroup_stages & PANVK_SHADER_COMPILE_ENV_STAGES_MASK);
   env->rt_stack_pipeline = rt_stack_pipeline;
   env->rt_stack_ray_query = rt_stack_ray_query;
   env->rt_swizzle_box16 = rt_swizzle_box16;
}

/* 不含光线追踪调优字节的填法：三个调优字节取缺省值（private,auto、排布 0、
 * box16 0）。驱动一侧一律用 panvk_shader_compile_env_init_rt 填进程里的旋钮取值；
 * 本入口供只关心其余各项的单测使用。 */
static inline void
panvk_shader_compile_env_init(struct panvk_shader_compile_env *env,
                              const struct vk_features *enabled_features,
                              uint64_t shader_present, bool gs_xfb_trace,
                              bool polygon_mode_positions,
                              uint32_t subgroup_stages)
{
   panvk_shader_compile_env_init_rt(env, enabled_features, shader_present,
                                    gs_xfb_trace, polygon_mode_positions,
                                    subgroup_stages, 0, 0, 0);
}

/* 第 i 个字节的名字，写拒绝原因用 */
static inline const char *
panvk_shader_compile_env_byte_name(unsigned i)
{
   if (i < PANVK_COMPILE_FEATURE_COUNT)
      return panvk_compile_feature_at(i)->name;

   switch (i - PANVK_COMPILE_FEATURE_COUNT) {
   case 0:
      return "core_max_id";
   case 1:
      return "RK_GS_XFB_TRACE";
   case 2:
      return "PANVK_DEBUG=polygon_mode_positions";
   case 3:
      return "subgroupSupportedStages";
   case 4:
      return "RK_VK_RT_STACK (pipeline)";
   case 5:
      return "RK_VK_RT_STACK (ray query)";
   case 6:
      return "RK_VK_RT_SWIZZLE/RK_VK_RT_BOX16";
   default:
      return "unknown";
   }
}

/* 散列、序列化与比对用的字节次序：特性按表的次序，随后是核号、两个开关、子组
 * 阶段位与三个光线追踪调优字节 */
static inline void
panvk_shader_compile_env_to_bytes(const struct panvk_shader_compile_env *env,
                                  uint8_t out[PANVK_SHADER_COMPILE_ENV_SIZE])
{
   memcpy(out, env->features, PANVK_COMPILE_FEATURE_COUNT);
   out[PANVK_COMPILE_FEATURE_COUNT + 0] = env->core_max_id;
   out[PANVK_COMPILE_FEATURE_COUNT + 1] = env->gs_xfb_trace;
   out[PANVK_COMPILE_FEATURE_COUNT + 2] = env->polygon_mode_positions;
   out[PANVK_COMPILE_FEATURE_COUNT + 3] = env->subgroup_stages;
   out[PANVK_COMPILE_FEATURE_COUNT + 4] = env->rt_stack_pipeline;
   out[PANVK_COMPILE_FEATURE_COUNT + 5] = env->rt_stack_ray_query;
   out[PANVK_COMPILE_FEATURE_COUNT + 6] = env->rt_swizzle_box16;
}

static inline void
panvk_shader_compile_env_from_bytes(
   struct panvk_shader_compile_env *env,
   const uint8_t in[PANVK_SHADER_COMPILE_ENV_SIZE])
{
   memcpy(env->features, in, PANVK_COMPILE_FEATURE_COUNT);
   env->core_max_id = in[PANVK_COMPILE_FEATURE_COUNT + 0];
   env->gs_xfb_trace = in[PANVK_COMPILE_FEATURE_COUNT + 1];
   env->polygon_mode_positions = in[PANVK_COMPILE_FEATURE_COUNT + 2];
   env->subgroup_stages = in[PANVK_COMPILE_FEATURE_COUNT + 3];
   env->rt_stack_pipeline = in[PANVK_COMPILE_FEATURE_COUNT + 4];
   env->rt_stack_ray_query = in[PANVK_COMPILE_FEATURE_COUNT + 5];
   env->rt_swizzle_box16 = in[PANVK_COMPILE_FEATURE_COUNT + 6];
}

static inline void
panvk_shader_compile_env_hash(struct mesa_blake3 *ctx,
                              const struct panvk_shader_compile_env *env)
{
   uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE];

   panvk_shader_compile_env_to_bytes(env, bytes);
   _mesa_blake3_update(ctx, bytes, sizeof(bytes));
}

static inline void
panvk_shader_compile_env_write(struct blob *blob,
                               const struct panvk_shader_compile_env *env)
{
   uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE];

   panvk_shader_compile_env_to_bytes(env, bytes);
   blob_write_bytes(blob, bytes, sizeof(bytes));
}

/* 把编译环境里由物理设备与进程决定的各项（从
 * PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET 到结尾的字节：最大核号、两个调试开关、
 * 子组阶段位与三个光线追踪调优字节）按 panvk_shader_compile_env_to_bytes 的字节
 * 次序散列进 ctx。init_shader_caches 用它派生 pipelineCacheUUID 与
 * shaderBinaryUUID；已启用特性的字节不进散列。 */
static inline void
panvk_shader_compile_env_uuid_hash(struct mesa_sha1 *ctx,
                                   uint64_t shader_present, bool gs_xfb_trace,
                                   bool polygon_mode_positions,
                                   uint32_t subgroup_stages,
                                   uint8_t rt_stack_pipeline,
                                   uint8_t rt_stack_ray_query,
                                   uint8_t rt_swizzle_box16)
{
   struct panvk_shader_compile_env env;
   uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE];

   panvk_shader_compile_env_init_rt(&env, NULL, shader_present, gs_xfb_trace,
                                    polygon_mode_positions, subgroup_stages,
                                    rt_stack_pipeline, rt_stack_ray_query,
                                    rt_swizzle_box16);
   panvk_shader_compile_env_to_bytes(&env, bytes);
   _mesa_sha1_update(ctx, bytes + PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET,
                     PANVK_SHADER_COMPILE_ENV_SIZE -
                        PANVK_SHADER_COMPILE_ENV_DEVICE_OFFSET);
}

/* 读回编译环境。读过界时 blob->overrun 置位，*env 的内容无效。 */
static inline void
panvk_shader_compile_env_read(struct blob_reader *blob,
                              struct panvk_shader_compile_env *env)
{
   uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE] = {0};

   blob_copy_bytes(blob, bytes, sizeof(bytes));
   panvk_shader_compile_env_from_bytes(env, bytes);
}

/* 两份编译环境中第一个不同的字节的序号，两者相同返回 -1。*a_val、*b_val 带回
 * 该字节在两边的取值。 */
static inline int
panvk_shader_compile_env_first_diff(const struct panvk_shader_compile_env *a,
                                    const struct panvk_shader_compile_env *b,
                                    uint8_t *a_val, uint8_t *b_val)
{
   uint8_t ab[PANVK_SHADER_COMPILE_ENV_SIZE];
   uint8_t bb[PANVK_SHADER_COMPILE_ENV_SIZE];

   panvk_shader_compile_env_to_bytes(a, ab);
   panvk_shader_compile_env_to_bytes(b, bb);

   for (unsigned i = 0; i < PANVK_SHADER_COMPILE_ENV_SIZE; i++) {
      if (ab[i] != bb[i]) {
         *a_val = ab[i];
         *b_val = bb[i];
         return (int)i;
      }
   }

   return -1;
}

#endif /* PANVK_SHADER_COMPILE_ENV_H */
