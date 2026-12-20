/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_RT_STACK_H
#define PANVK_RT_STACK_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* 光追管线的缺省栈大小、组栈大小与编进着色器的栈容量。
 *
 * 参考：
 *   - 缺省栈大小的公式：VKS chapters/raytracing.adoc 第 921～945 行：
 *     rayGenStackMax + min(1, depth) × max(closestHit, miss, intersection + anyHit)
 *     + max(0, depth - 1) × max(closestHit, miss) + 2 × callableStackMax；
 *   - 组栈大小的分支：RADV mesa:src/amd/vulkan/radv_pipeline_rt.c 第 1460～1500 行
 *     （任意命中在组里有相交着色器时回答 0，表外值回答 0）；
 *   - 栈容量：lavapipe mesa:src/gallium/frontends/lavapipe/lvp_ray_tracing_pipeline.c
 *     第 1100～1110 行。lavapipe 把栈放在编译期声明的暂存区里、从静态变量之后起算，
 *     容量按同一个公式在编译期加进 scratch_size，不支持动态栈大小，因此可调用一项
 *     按最坏情况取 31 倍。
 *
 * 循环调度路径的栈与 lavapipe 一样放在编译期声明的暂存区里，这是 PanVK 的编译器
 * 决定的：bifrost_preprocess_nir 先用 nir_lower_scratch_to_var 把整段暂存区换成长度
 * 为 scratch_size / 4 个字的数组，再按 Valhall 的自然布局（每个字 4 字节，打包 TLS
 * 的 16 字节行不得被一次访存跨过）重新降回暂存区，编出的每线程 TLS 由此算出。声明
 * 范围之外的暂存区访问在这一步就失去了对应的存储，栈因此不能像 RADV 那样在编译后
 * 另加。
 *
 * 与参考不同处：
 *   - 缺省栈大小的可调用一项按规范写 2 倍；RADV 的公式把相交与任意命中相加而不是
 *     先取 max，本驱动照规范算；
 *   - 栈容量：管线不带动态栈大小时就是缺省栈大小，带
 *     VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR 时可调用一项照 lavapipe 取
 *     31 倍（应用可以在命令缓冲里给出大于缺省值的栈大小）。两种情形都再加一块栈顶
 *     预留（top_reserve）：最深一层的遍历把命中属性写在被调一层的帧底，组里没有最近
 *     命中着色器时这一块不在任何阶段的栈大小里。预留只补差额——某层在公式里记的帧
 *     不小于 top_reserve 时那块写入落在该层帧里，容量已覆盖（见
 *     panvk_rt_stack_capacity）；
 *   - 组栈大小与公式里的各阶段值由 panvk_vX_rt_pipeline.c 给出：单体路径为 0（那条
 *     路径不用栈），循环调度路径取切分时量出的阶段栈大小（panvk_nir_rt_calls.h 的
 *     栈约定）。
 *
 * 本头文件只含纯计算，只依赖标准头与 vulkan_core.h，可在任意主机上编译与测试。
 */

/* 编进着色器的栈容量的上限（字节）。
 *
 * PanVK 没有单独的每线程 TLS 上限常量，取 2^31 字节：每线程栈是"按 16 字节对齐后
 * 取 2 的幂"，由 panvk_tls_layout.h 的 panvk_tls_stack_bytes 以 uint32_t 算出，2^31
 * 是能表示的最大一档。栈在暂存区里按自然 4 字节字降下（不再按 vec4 放 4 倍，见
 * 文件头），但着色器自身的变量、寄存器溢出槽与 16 字节行对齐仍要留地方；这里保留
 * 原有的保守上限（TLS 上限的 1/8，比实际所需更紧），不改变接受的管线范围。超过它
 * 属应用的错误（递归深度或阶段的栈用量过大）：建管线时拒绝并写出管线、容量与上限。 */
#define PANVK_RT_MAX_TLS_SIZE (1u << 31)
#define PANVK_RT_MAX_STACK_CAPACITY (PANVK_RT_MAX_TLS_SIZE / 8u)

/* 可调用着色器在两个公式里的层数：缺省栈大小按规范取 2，带动态栈大小的管线的栈
 * 容量按 lavapipe 取 31。 */
#define PANVK_RT_DEFAULT_CALLABLE_LEVELS 2u
#define PANVK_RT_DYNAMIC_CALLABLE_LEVELS 31u

/* 饱和加法与乘法：公式里的深度可由应用给到 2^32 - 1（合法用法下不超过物理设备的
 * maxRayRecursionDepth，本驱动报 31），按 64 位乘出来仍可能溢出。溢出后回绕会得到
 * 一个很小的栈大小，TLS 随之变小、越界写邻近线程，因此这里饱和到 UINT64_MAX，
 * 最后的 32 位结果再饱和到 UINT32_MAX。 */
static inline uint64_t
panvk_rt_stack_sat_add(uint64_t a, uint64_t b)
{
   return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

static inline uint64_t
panvk_rt_stack_sat_mul(uint64_t a, uint64_t b)
{
   return a != 0 && b > UINT64_MAX / a ? UINT64_MAX : a * b;
}

/* 规范公式，可调用一项的层数由 callable_levels 给出。
 *
 * 六个入参是管线的各阶段栈大小在同一种类里的最大值：光线生成、最近命中、未命中、
 * 相交、任意命中、可调用。管线里没有某一类阶段时传 0。depth 是
 * VkRayTracingPipelineCreateInfoKHR::maxPipelineRayRecursionDepth。
 *
 * 结果饱和到 UINT32_MAX：栈大小按 32 位存（管线的字段、命令缓冲的字段与
 * vkCmdSetRayTracingPipelineStackSizeKHR 的入参都是 uint32_t）。饱和而不是回绕，
 * 理由见上面对饱和运算的说明。 */
/* 公式里的 max(closest_hit, miss)：第 2 层起的每一层占的字节数，也是栈顶预留与
 * 栈容量比较的那一项（见 panvk_rt_stack_capacity）。 */
static inline uint64_t
panvk_rt_stack_chit_miss(uint32_t closest_hit, uint32_t miss)
{
   return closest_hit > miss ? closest_hit : miss;
}

/* 公式里的 max(closest_hit, miss, intersection + any_hit)：第 1 层占的字节数。 */
static inline uint64_t
panvk_rt_stack_hit_level(uint32_t closest_hit, uint32_t miss,
                         uint32_t intersection, uint32_t any_hit)
{
   const uint64_t chit_miss = panvk_rt_stack_chit_miss(closest_hit, miss);
   const uint64_t isec_ahit = (uint64_t)intersection + any_hit;

   return chit_miss > isec_ahit ? chit_miss : isec_ahit;
}

static inline uint32_t
panvk_rt_stack_formula(uint32_t raygen, uint32_t closest_hit, uint32_t miss,
                       uint32_t intersection, uint32_t any_hit,
                       uint32_t callable, uint32_t depth,
                       uint32_t callable_levels)
{
   const uint64_t chit_miss =
      panvk_rt_stack_chit_miss(closest_hit, miss);
   const uint64_t hit_level = panvk_rt_stack_hit_level(
      closest_hit, miss, intersection, any_hit);

   /* min(1, depth) 与 max(0, depth - 1) */
   const uint64_t first_level = depth > 0 ? 1 : 0;
   const uint64_t extra_levels = depth > 1 ? (uint64_t)depth - 1 : 0;

   uint64_t total = panvk_rt_stack_sat_mul(callable_levels, callable);

   total = panvk_rt_stack_sat_add(total, raygen);
   total = panvk_rt_stack_sat_add(
      total, panvk_rt_stack_sat_mul(first_level, hit_level));
   total = panvk_rt_stack_sat_add(
      total, panvk_rt_stack_sat_mul(extra_levels, chit_miss));

   return total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

/* 管线的缺省栈大小，按规范公式（可调用一项 2 倍）。入参同 panvk_rt_stack_formula。 */
static inline uint32_t
panvk_rt_default_stack_size(uint32_t raygen, uint32_t closest_hit, uint32_t miss,
                            uint32_t intersection, uint32_t any_hit,
                            uint32_t callable, uint32_t depth)
{
   return panvk_rt_stack_formula(raygen, closest_hit, miss, intersection,
                                 any_hit, callable, depth,
                                 PANVK_RT_DEFAULT_CALLABLE_LEVELS);
}

/* 编进着色器的栈容量：着色器在暂存区里为栈声明的字节数，运行时的栈深不能超过它。
 *
 * 前七个入参同 panvk_rt_stack_formula。dynamic 表示管线带
 * VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR：此时可调用一项按
 * PANVK_RT_DYNAMIC_CALLABLE_LEVELS 取，否则按缺省栈大小取。top_reserve 是栈顶预留
 * 的字节数（最深一层遍历写命中属性的那一块，见文件头）。
 *
 * 栈顶预留不是一律加 top_reserve：遍历把命中属性写在某一层的帧底，而公式给每一层
 * 记的字节数是那一层的帧（第 1 层 hit_level，其余层 chit_miss）。该层记的字节数
 * 已经不小于 top_reserve 时，这块写入落在该层的帧里，容量已覆盖，不必再加；只有
 * 帧比 top_reserve 小的层（组里只有空未命中着色器一类）才补上差额。补的差额按
 * 各层最小值算，多补的每一字节在每线程 TLS 里占 4 字节、再按 2 的幂取档：满额补
 * 的 16 字节在深度 15 上是 60 字节暂存区，落到每线程 TLS 上可能进下一档（整块
 * TLS 翻倍，见 panvk_tls_layout.h 的文件头）。
 *
 * 结果饱和到 UINT32_MAX；调用方按 PANVK_RT_MAX_STACK_CAPACITY 判是否可编。 */
static inline uint32_t
panvk_rt_stack_capacity(uint32_t raygen, uint32_t closest_hit, uint32_t miss,
                        uint32_t intersection, uint32_t any_hit,
                        uint32_t callable, uint32_t depth, bool dynamic,
                        uint32_t top_reserve)
{
   const uint64_t hit_level = panvk_rt_stack_hit_level(
      closest_hit, miss, intersection, any_hit);
   const uint64_t chit_miss =
      panvk_rt_stack_chit_miss(closest_hit, miss);

   /* 一次调用能到的层的最小帧：深度 0 没有可调用的层（trace_ray 属应用的错误），
    * 深度 1 只有第 1 层，之后每层至少 chit_miss */
   uint64_t layer_min = depth > 0 ? hit_level : 0;
   uint64_t pad;

   if (depth > 1 && chit_miss < layer_min)
      layer_min = chit_miss;

   if (depth == 0 || layer_min < top_reserve)
      pad = (uint64_t)top_reserve - layer_min;
   else
      pad = 0;

   const uint64_t total = panvk_rt_stack_sat_add(
      panvk_rt_stack_formula(raygen, closest_hit, miss, intersection, any_hit,
                             callable, depth,
                             dynamic ? PANVK_RT_DYNAMIC_CALLABLE_LEVELS
                                     : PANVK_RT_DEFAULT_CALLABLE_LEVELS),
      pad);

   return total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

/* 组里四类着色器的栈大小，没有这一类着色器时为 0（调用方按
 * VK_SHADER_UNUSED_KHR 判过）。has_intersection 表示组里有没有相交着色器：有相交
 * 时任意命中内联在相交着色器里，栈记在相交阶段上，任意命中回答 0（RADV 第
 * 1469～1487 行的注释与写法）。 */
struct panvk_rt_group_stack_sizes {
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
   bool has_intersection;
};

/* vkGetRayTracingShaderGroupStackSizeKHR 的分支：按 VkShaderGroupShaderKHR 取组里那
 * 一类着色器的栈大小，表外值回答 0。规范规定的取值是 GENERAL(0)、CLOSEST_HIT(1)、
 * ANY_HIT(2)、INTERSECTION(3)（vulkan_core.h 的 VkShaderGroupShaderKHR），表外值属
 * 应用的错误，没有错误码可回报，按 0 回答。 */
static inline uint32_t
panvk_rt_group_stack_size(VkShaderGroupShaderKHR group_shader,
                          const struct panvk_rt_group_stack_sizes *sizes)
{
   switch (group_shader) {
   case VK_SHADER_GROUP_SHADER_GENERAL_KHR:
      return sizes->general;
   case VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR:
      return sizes->closest_hit;
   case VK_SHADER_GROUP_SHADER_ANY_HIT_KHR:
      return sizes->has_intersection ? 0 : sizes->any_hit;
   case VK_SHADER_GROUP_SHADER_INTERSECTION_KHR:
      return sizes->intersection;
   default:
      return 0;
   }
}

#endif /* PANVK_RT_STACK_H */
