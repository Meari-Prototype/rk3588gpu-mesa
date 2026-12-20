/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_RT_LAUNCH_H
#define PANVK_RT_LAUNCH_H

#include <stdbool.h>
#include <stdint.h>

/* 光追派发的组数与启动下标。
 *
 * 一次 trace rays 的调用数折成一维：光线生成着色器以 16 个线程的工作组执行，线性
 * 调用下标是 (工作组号.y × 组数.x + 工作组号.x) × 16 + 本组调用号.x；着色器把同一
 * 个下标折回三个维度的启动下标 (下标 % w, (下标 / w) % h, 下标 / (w × h))。
 *
 * 组数是"线性调用下标除以 16 向上取整"折成的二维网格：x 方向最多 65535 组，余下的
 * 进 y。理由：光线数是应用给的任意三维，而 maxComputeWorkGroupCount 每维只有
 * 65535，光线数不能直接当成组数用（背景知识第 3 条）。
 *
 * 同一算式在 NIR 里另有一份：panvk_nir_rt_pipeline.c 的 panvk_nir_rt_linear_index、
 * panvk_nir_rt_launch_id 与 panvk_nir_rt_launch_out_of_bounds。两份必须一致；单测
 * tests/panvk_rt_launch_test.c 按期望文件的 "workgroup counts" 与
 * "linear index -> launch id" 两节逐例核对 C 版本。
 *
 * 间接派发的三个维度只在 GPU 上，由 csf/panvk_vX_cmd_trace_rays.c 里的一份内部计算
 * 着色器读出来、算成组数再写回内存；那份着色器只有 32 位整数，同一组算式另有一份
 * C 参照 panvk_rt_launch_groups_shader（本文件末尾），两份逐句对应。
 *
 * 4×4 小块排布（旋钮 RK_VK_RT_SWIZZLE，panvk_rt_tuning.h）：旋钮为 1、且 w 与 h
 * 都不小于 4 时，一个工作组的 16 个调用者是同一个 4×4 小块，组内号 l 的第 0、2 位
 * 给 x、第 1、3 位给 y（Z 序），小块按行排、一层接一层：
 *   T = 线性下标 / 16，l = 线性下标 % 16，
 *   tiles_x = ceil(w / 4)，tiles_y = ceil(h / 4)，z = T / (tiles_x × tiles_y)，
 *   r = T % (tiles_x × tiles_y)，启动下标 (4 × (r % tiles_x) + u, 4 × (r / tiles_x) + v, z)，
 *   u = (l & 1) | ((l >> 1) & 2)，v = ((l >> 1) & 1) | ((l >> 2) & 2)。
 * 组数是 tiles_x × tiles_y × d，同样折成二维网格。x ≥ w、y ≥ h 或 z ≥ d 的调用者
 * 越界、直接返回。理由：相邻光线落在同一个小块里，命中的几何与访问的结点更集中；
 * ACO 把一个线程束折成 8×4 或 8×8（aco_select_rt_prolog.cpp），本驱动的工作组是 16
 * 个调用者，折成 4×4。w 或 h 小于 4 时一个小块里一半以上是越界调用者，整次派发
 * 照起点按行排布；不在同一次派发里混用两种排布，否则一个像素可能被两个调用者各算
 * 一次。旋钮为 0 时各函数与起点逐句相同。
 *
 * 本头文件只含纯计算，不依赖 PanVK 或其他模块的头，可在任意主机上编译与测试。
 */

/* 光线生成着色器的工作组大小（x 方向）。设计规定为 16×1×1（与 pan_subgroup_size
 * 相同）；着色器编出的 local size 必须是这个值，C 版本与 NIR 版本的算式都按它算。 */
#define PANVK_RT_LAUNCH_WORKGROUP_SIZE 16u

/* maxComputeWorkGroupCount 的每维上限，也是组数折成二维网格时 x 方向的上限。 */
#define PANVK_RT_LAUNCH_MAX_GROUPS_X 65535u

/* maxRayDispatchInvocationCount：一次 trace rays 的调用数上限。物理设备按规范的下
 * 限 2^30 上报（背景知识第 6 条），三维之积超过它属应用的错误。 */
#define PANVK_RT_MAX_DISPATCH_INVOCATIONS (1ull << 30)

/* 小块排布的边长：一个工作组的 16 个调用者折成 4×4。 */
#define PANVK_RT_LAUNCH_TILE 4u

/* 深递归光追派发的最小递归深度阈值：最近命中或未命中含 trace_ray 且
 * maxPipelineRayRecursionDepth 不小于该值时，单条光线可能呈指数展开，
 * 直接派发按 min(wg, max_pieces) 强制拆分以避免单提交包触发 2 s TDR 或 CSG
 * 挂起超时。 */
#define PANVK_RT_RECURSIVE_SPLIT_MIN_DEPTH 8u

/* 这一次派发是否按 4×4 小块排布：旋钮打开、且 w 与 h 都不小于 4。NIR 一份是
 * panvk_nir_rt_pipeline.c 的 panvk_nir_rt_launch_tiled，换算着色器里另有一份。 */
static inline bool
panvk_rt_launch_tiled(bool swizzle, uint32_t w, uint32_t h)
{
   return swizzle && w >= PANVK_RT_LAUNCH_TILE && h >= PANVK_RT_LAUNCH_TILE;
}

/* 逐级计算三维调用总数并判上限，避免 (uint64_t)w * h * d 在 64 位里回绕成不大于
 * PANVK_RT_MAX_DISPATCH_INVOCATIONS（甚至 0）而漏判超限。任一维度为 0 时总数为 0
 * 并返回真；其余情形先算 wh = w × h（不会溢出 64 位），超限即返假，再乘 d（此时
 * wh <= 2^30，wh * d < 2^62，不会溢出 64 位）。 */
static inline bool
panvk_rt_launch_total(uint32_t w, uint32_t h, uint32_t d, uint64_t *total_out)
{
   if (w == 0 || h == 0 || d == 0) {
      *total_out = 0;
      return true;
   }

   const uint64_t wh = (uint64_t)w * h;

   if (wh > PANVK_RT_MAX_DISPATCH_INVOCATIONS)
      return false;

   const uint64_t total = wh * d;

   if (total > PANVK_RT_MAX_DISPATCH_INVOCATIONS)
      return false;

   *total_out = total;
   return true;
}

/* 深递归光追直接派发的强制拆分片数。非递归、浅递归、工作组数不足 2 或上限不足 2
 * 时返回 0（沿用常规拆分策略）；否则返回 min(wg, max_pieces)，使单片可低至 1 个
 * 工作组（16 线程），避开单包长时间占用 GPU 与跨核全局原子争用。 */
static inline uint32_t
panvk_rt_recursive_split_pieces(bool is_recursive, uint32_t max_recursion_depth,
                                uint64_t wg, uint32_t max_pieces)
{
   if (!is_recursive ||
       max_recursion_depth < PANVK_RT_RECURSIVE_SPLIT_MIN_DEPTH || wg < 2 ||
       max_pieces < 2)
      return 0;

   return wg < max_pieces ? (uint32_t)wg : max_pieces;
}

/* 把三个维度的启动尺寸算成派发的组数。返回假表示三维之积超过
 * maxRayDispatchInvocationCount：调用方不派发，并按"拒绝要写原因"写出对象与取值；
 * 此时三个输出不变。
 *
 * 三维之积为 0（应用的网格里没有调用者）时返回真，三个输出都写 0：调用方据此不
 * 派发，与"组数为 0"是同一条路径。
 *
 * 三维之积按 64 位算：三个 32 位维度的积最大是 2^96，在 32 位里算会回绕，回绕之后
 * 可能小于上限而漏判。
 *
 * swizzle 是旋钮的取值（管线建立时记下的那一份）。按小块排布时组数是小块数
 * tiles_x × tiles_y × d；上限仍按应用给的三维之积判。小块数不超过三维之积的
 * 49/256（w、h 不小于 4 时 ceil(w / 4) ≤ 7w / 16），放得进 32 位。 */
static inline bool
panvk_rt_launch_groups(uint32_t w, uint32_t h, uint32_t d, bool swizzle,
                       uint32_t *groups_x, uint32_t *groups_y,
                       uint32_t *groups_z)
{
   uint64_t total = 0;

   if (!panvk_rt_launch_total(w, h, d, &total))
      return false;

   if (total == 0) {
      *groups_x = 0;
      *groups_y = 0;
      *groups_z = 0;
      return true;
   }

   const uint64_t groups =
      panvk_rt_launch_tiled(swizzle, w, h)
         ? (uint64_t)((w + PANVK_RT_LAUNCH_TILE - 1) / PANVK_RT_LAUNCH_TILE) *
              ((h + PANVK_RT_LAUNCH_TILE - 1) / PANVK_RT_LAUNCH_TILE) * d
         : (total + PANVK_RT_LAUNCH_WORKGROUP_SIZE - 1) /
              PANVK_RT_LAUNCH_WORKGROUP_SIZE;

   *groups_x = (uint32_t)(groups < PANVK_RT_LAUNCH_MAX_GROUPS_X
                             ? groups
                             : PANVK_RT_LAUNCH_MAX_GROUPS_X);
   *groups_y = (uint32_t)((groups + PANVK_RT_LAUNCH_MAX_GROUPS_X - 1) /
                          PANVK_RT_LAUNCH_MAX_GROUPS_X);
   *groups_z = 1;

   return true;
}

/* 线性调用下标换算成三个维度的启动下标。调用方保证 w 与 h 不为 0：三维之积为 0 时
 * 根本不派发（见 panvk_rt_launch_groups），下标也不会越界（着色器先按
 * panvk_nir_rt_launch_out_of_bounds 挡掉不小于三维之积的调用者）。
 *
 * w × h 按 64 位算：两者之积可以到 2^30，虽然放得进 32 位，但按 64 位算与
 * panvk_nir_rt_launch_id 用的 32 位除法结果相同，不必再论证边界。
 *
 * 按小块排布时（panvk_rt_launch_tiled）下标的高位是小块号、低 4 位是组内号，算式
 * 见文件头；落在小块里 x ≥ w 或 y ≥ h 的格子照样算出，由
 * panvk_rt_launch_out_of_bounds 判越界。 */
static inline void
panvk_rt_launch_id(uint32_t index, uint32_t w, uint32_t h, bool swizzle,
                   uint32_t *x, uint32_t *y, uint32_t *z)
{
   if (panvk_rt_launch_tiled(swizzle, w, h)) {
      const uint32_t tile = index / PANVK_RT_LAUNCH_WORKGROUP_SIZE;
      const uint32_t lane = index % PANVK_RT_LAUNCH_WORKGROUP_SIZE;
      const uint32_t u = (lane & 1u) | ((lane >> 1) & 2u);
      const uint32_t v = ((lane >> 1) & 1u) | ((lane >> 2) & 2u);
      const uint32_t tiles_x =
         (w + PANVK_RT_LAUNCH_TILE - 1) / PANVK_RT_LAUNCH_TILE;
      const uint32_t tiles_y =
         (h + PANVK_RT_LAUNCH_TILE - 1) / PANVK_RT_LAUNCH_TILE;
      const uint32_t plane = tiles_x * tiles_y;
      const uint32_t r = tile % plane;

      *x = PANVK_RT_LAUNCH_TILE * (r % tiles_x) + u;
      *y = PANVK_RT_LAUNCH_TILE * (r / tiles_x) + v;
      *z = tile / plane;
      return;
   }

   const uint64_t idx = index;
   const uint64_t plane = (uint64_t)w * h;

   *x = (uint32_t)(idx % w);
   *y = (uint32_t)((idx / w) % h);
   *z = (uint32_t)(idx / (plane));
}

/* 越界判定，与 panvk_nir_rt_launch_out_of_bounds 同义：按行排布时线性下标不小于
 * 三维之积即越界（按 64 位算）；按小块排布时启动下标的任一维不小于对应维度即越界，
 * 小块边上多出来的格子与网格折成二维时多出来的组（z ≥ d）都在这里挡掉。 */
static inline bool
panvk_rt_launch_out_of_bounds(uint32_t index, uint32_t w, uint32_t h,
                              uint32_t d, bool swizzle)
{
   if (panvk_rt_launch_tiled(swizzle, w, h)) {
      uint32_t x, y, z;

      panvk_rt_launch_id(index, w, h, swizzle, &x, &y, &z);
      return x >= w || y >= h || z >= d;
   }

   if (w == 0 || h == 0 || d == 0)
      return true;

   const uint64_t wh = (uint64_t)w * h;

   /* wh 超过 UINT32_MAX 时 w * h * d 必然大于任意 uint32_t 下标，不越界 */
   if (wh > UINT32_MAX)
      return false;

   return (uint64_t)index >= wh * d;
}

/* 间接派发时换算着色器（csf/panvk_vX_cmd_trace_rays.c 的
 * panvk_rt_build_groups_shader）算组数的 C 参照。输入是应用写在设备内存里的三个
 * 维度，输出与 panvk_rt_launch_groups 相同；不同处只有一点：换算着色器在 GPU 上
 * 跑，没有"返回假"这条路，积越限或为 0 时它把三个组数都写成 0（这一段不派发）。
 *
 * 与 panvk_rt_launch_groups 逐例相同（tests/panvk_rt_launch_test.c 按期望文件的
 * "workgroup counts" 十一例核对）：允许时三个组数与它一样，三维之积超过
 * maxRayDispatchInvocationCount 时它返回假、这里写 0（调用方都不派发），三维之积
 * 为 0 时两者都写 0。
 *
 * 着色器里只有 32 位整数（64 位乘除在 bifrost 上要展开成很长的序列），乘积用
 * umul_high 的高位判越限，越限即按 0 处理，下一级相乘的因子因此不会溢出：
 *   - wh = w × h，高位非 0 或低位大于上限即越限，置 0；
 *   - total = wh × d，同样判；
 *   - total 为 0（含任一维度为 0、上面任一级越限）时三个组数都写 0；
 *   - 其余与 panvk_rt_launch_groups 相同：n = ceil(total / 16)，
 *     组数.x = min(n, 65535)，组数.y = ceil(n / 65535)，组数.z = 1。
 *   - swizzle 为真时着色器按另一份算式编（换算着色器按旋钮分两份管线）：w 与 h 都
 *     不小于 4 时 n = ((w + 3) >> 2) × ((h + 3) >> 2) × d，否则同上。total 不为 0
 *     时 w × h × d 不超过上限，(w + 3) 不回绕，小块数放得进 32 位；total 为 0 时
 *     这一项被丢弃。
 * 本函数按同一顺序写，单测逐例比较两者的输出。 */
static inline void
panvk_rt_launch_groups_shader(uint32_t w, uint32_t h, uint32_t d, bool swizzle,
                              uint32_t *groups_x, uint32_t *groups_y,
                              uint32_t *groups_z)
{
   /* 第一级：w × h。64 位里算，与着色器的 umul_high 与 imul 合起来同义；超过上限
    * 时置 0，下一级的因子因此不超过上限。 */
   const uint64_t wh = (uint64_t)w * h;
   const uint32_t wh32 =
      wh > PANVK_RT_MAX_DISPATCH_INVOCATIONS ? 0u : (uint32_t)wh;

   /* 第二级：× d。wh32 不超过上限，d 是 32 位，积不超过 2^62，64 位放得下。 */
   const uint64_t total = (uint64_t)wh32 * d;
   const uint32_t total32 =
      total > PANVK_RT_MAX_DISPATCH_INVOCATIONS ? 0u : (uint32_t)total;

   if (total32 == 0) {
      *groups_x = 0;
      *groups_y = 0;
      *groups_z = 0;
      return;
   }

   /* 与 panvk_rt_launch_groups 的两处除法相同：常数除数 16 与 65535（着色器里写成
    * nir_udiv 的常数除数）。total32 不超过上限，两个加法的中间值都放得进 32 位。 */
   const uint32_t n_rows = (total32 + (PANVK_RT_LAUNCH_WORKGROUP_SIZE - 1)) /
                           PANVK_RT_LAUNCH_WORKGROUP_SIZE;
   const uint32_t n_tiles = ((w + 3u) >> 2) * ((h + 3u) >> 2) * d;
   const uint32_t n =
      swizzle && w >= PANVK_RT_LAUNCH_TILE && h >= PANVK_RT_LAUNCH_TILE
         ? n_tiles
         : n_rows;

   *groups_x = n < PANVK_RT_LAUNCH_MAX_GROUPS_X ? n : PANVK_RT_LAUNCH_MAX_GROUPS_X;
   *groups_y = (n + PANVK_RT_LAUNCH_MAX_GROUPS_X - 1) /
               PANVK_RT_LAUNCH_MAX_GROUPS_X;
   *groups_z = 1;
}

#endif /* PANVK_RT_LAUNCH_H */
