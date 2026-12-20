/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 子组能力：子组宽、每个工作组的最大子组数、支持子组的阶段与支持的运算。
 *
 * panfrost 屏（pan_screen.c）用它填 pipe_compute_caps 与 pipe_caps 的四个字段，
 * 主机单测（pan_subgroup_caps_test.c）直接调它，与 PanVK 报的子组运算逐项对照。
 * 取值放进头文件里的纯函数，是为了让驱动与单测用同一份判定。
 *
 * 取值依据：
 *   - 子组宽由调用方用 pan_subgroup_size(arch) 给，与 PanVK 的 .subgroupSize 同一个
 *     函数（src/panfrost/vulkan/panvk_vX_physical_device.c 的
 *     get_physical_device_properties）。Mali-G610
 *     （arch 10）是 16，与文档"算力与带宽"一表一致。
 *   - 支持的运算照 PanVK 报的那一组：BASIC、VOTE、ARITHMETIC、BALLOT、SHUFFLE、
 *     SHUFFLE_RELATIVE、CLUSTERED、QUAD、ROTATE、ROTATE_CLUSTERED
 *     （src/panfrost/vulkan/panvk_vX_physical_device.c 的
 *     get_physical_device_properties）。两边用同一个
 *     Mali 编译器编内核，硬件能力相同。
 *   - 最多几个子组 = 每组线程上限 / 子组宽。每组线程上限取 pan_compute_caps.h 的
 *     那个函数，和同一个屏报的 max_threads_per_block 是同一个数。
 */
// 文档：CMP-FEAT、CMP-RCL-PCAPS

#ifndef PAN_SUBGROUP_CAPS_H
#define PAN_SUBGROUP_CAPS_H

#include "pan_compute_caps.h"

/*
 * 支持的运算。位值与 Vulkan 的 VK_SUBGROUP_FEATURE_*_BIT 逐个相同，也等于 pipe 的
 * PIPE_SHADER_SUBGROUP_FEATURE_*（src/gallium/include/pipe/p_defines.h）。
 * 本头文件自带一份，是为了让单测不必链 gallium 的头；pan_screen.c 里用 STATIC_ASSERT
 * 逐个核对两边同值，位值改一边不改另一边时编不过。
 */
#define PAN_SUBGROUP_FEATURE_BASIC            (1u << 0)
#define PAN_SUBGROUP_FEATURE_VOTE             (1u << 1)
#define PAN_SUBGROUP_FEATURE_ARITHMETIC       (1u << 2)
#define PAN_SUBGROUP_FEATURE_BALLOT           (1u << 3)
#define PAN_SUBGROUP_FEATURE_SHUFFLE          (1u << 4)
#define PAN_SUBGROUP_FEATURE_SHUFFLE_RELATIVE (1u << 5)
#define PAN_SUBGROUP_FEATURE_CLUSTERED        (1u << 6)
#define PAN_SUBGROUP_FEATURE_QUAD             (1u << 7)
#define PAN_SUBGROUP_FEATURE_ROTATE           (1u << 9)
#define PAN_SUBGROUP_FEATURE_ROTATE_CLUSTERED (1u << 10)

/* PanVK 报的那一组，10 位全开。单测按这一组逐个对照。 */
#define PAN_SUBGROUP_FEATURE_PANVK_SET                                  \
   (PAN_SUBGROUP_FEATURE_BASIC | PAN_SUBGROUP_FEATURE_VOTE |            \
    PAN_SUBGROUP_FEATURE_ARITHMETIC | PAN_SUBGROUP_FEATURE_BALLOT |      \
    PAN_SUBGROUP_FEATURE_SHUFFLE | PAN_SUBGROUP_FEATURE_SHUFFLE_RELATIVE | \
    PAN_SUBGROUP_FEATURE_CLUSTERED | PAN_SUBGROUP_FEATURE_QUAD |         \
    PAN_SUBGROUP_FEATURE_ROTATE | PAN_SUBGROUP_FEATURE_ROTATE_CLUSTERED)

/*
 * 支持子组的阶段：只报计算。
 *
 * PanVK 报的是片元与计算两个阶段
 这里只报计算，因为
 * OpenCL 只在计算阶段用子组：rusticl 不读这个字段，而 OpenGL 一侧读它（经
 * st_extensions.c 换成 GL 的常量）。多报一个阶段对 OpenCL 没有用处，却给
 * OpenGL 留了将来一开 GL_KHR_shader_subgroup 就跟着变的口子。
 *
 * 位是 MESA_SHADER_* 的序号，5 是 MESA_SHADER_COMPUTE；pan_screen.c 用 STATIC_ASSERT
 * 核对。
 */
#define PAN_SUBGROUP_STAGE_COMPUTE (1u << 5)

struct pan_subgroup_caps {
   /* 子组宽的位掩码，位号是 log2(子组宽)，对应 pipe_compute_caps::subgroup_sizes。
    * rusticl 用 SetBitIndices::from_msb 把它还原成子组宽的列表
    *（src/gallium/frontends/rusticl/core/device.rs 的 subgroup_sizes）。 */
   unsigned subgroup_sizes;
   /* 一个工作组里最多几个子组，对应 pipe_compute_caps::max_subgroups。 */
   unsigned max_subgroups;
   /* 支持子组的阶段，对应 pipe_caps::shader_subgroup_supported_stages。 */
   unsigned supported_stages;
   /* 支持的运算，对应 pipe_caps::shader_subgroup_supported_features。 */
   unsigned supported_features;
};

/*
 * 按架构与子组宽算出四个字段。
 *
 * subgroup_size 由调用方用 pan_subgroup_size(arch) 给。Midgard（arch < 6）上这个
 * 函数返回 1，表示编译器不实现子组运算
 *（src/panfrost/compiler/pan_compiler.h 的 pan_subgroup_size）。此时 max_subgroups、
 * 阶段与运算都返回 0，rusticl 的子组开关因此为假
 *（src/gallium/frontends/rusticl/core/device.rs 的 subgroups_supported）。
 *
 * 子组宽的掩码在 Midgard 上是 1（即子组宽 1 这一位）：rusticl 查
 * CL_DEVICE_PREFERRED_WORK_GROUP_SIZE_MULTIPLE 时无条件取这个列表的第一个元素
 *（src/gallium/frontends/rusticl/api/device.rs 的
 * CL_DEVICE_PREFERRED_WORK_GROUP_SIZE_MULTIPLE 一支），列表空了会中止。
 */
static inline struct pan_subgroup_caps
pan_subgroup_caps_for_arch(unsigned arch, unsigned subgroup_size)
{
   struct pan_subgroup_caps caps = { 0 };

   /* 位掩码：位号是 log2(子组宽)，子组宽是 2 的幂时掩码就等于子组宽本身。
    * 写循环而不用 __builtin_ctz，是为了这个头在 MSVC 上也能编。 */
   for (caps.subgroup_sizes = 1u; caps.subgroup_sizes < subgroup_size;)
      caps.subgroup_sizes <<= 1;

   if (arch < 6)
      return caps;

   const struct pan_compute_limits limits = pan_compute_limits_for_arch(arch);

   caps.max_subgroups = limits.max_threads_per_block / subgroup_size;
   caps.supported_stages = PAN_SUBGROUP_STAGE_COMPUTE;
   caps.supported_features = PAN_SUBGROUP_FEATURE_PANVK_SET;

   return caps;
}

#endif /* PAN_SUBGROUP_CAPS_H */
