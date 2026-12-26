/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GPU 地址范围按地址堆裁剪的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/memory/gpu-va/）。
 *
 * 运行时要求预留的范围与设备的 GPU 地址堆不一定重合：运行时可能按整窗要求，地址
 * 堆只占整窗的一段。D3D12 前端合并预留范围（d3d12_resource_rules.h 的
 * d3d12_resource_clip_reserved_range 是本函数的薄包装）与 PanVK 适配层真正预留
 * （panvk_d3d12_device.c 的 panvk_d3d12_internal_address_reserve）用同一份裁剪，
 * 两侧对"落在堆内的部分"的判定因此逐条相同。
 *
 * 本头 header-only（static inline），只包含 <stdint.h>：不引 WDK、Vulkan 与
 * d3d12 前端的任何头，PanVK 一侧与前端都能包含，单测直接 include。不登记进任何
 * meson.build，经 inc_src 按 "panfrost/lib/pan_va_range.h" 找到。
 *
 * 文档：D12-MEM-GVA
 */

#ifndef PAN_VA_RANGE_H
#define PAN_VA_RANGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一段 GPU 地址范围 [start, end)。返回空时两项都是 0。 */
struct pan_va_range {
   uint64_t start;
   uint64_t end;
};

/* 运行时要求预留的范围 [start, start + size) 按地址堆 [heap_start,
 * heap_start + heap_size) 裁剪，落在堆内的部分写进 out：
 *
 *   - 整条在堆内：原样返回；
 *   - 跨堆起点或终点、覆盖整个堆：返回交集；
 *   - 在堆外、长度为 0、范围或堆的末尾回绕：返回空（收下回 0，out 的起点与
 *     终点都写 0）。
 *
 * 收下（交集非空）回 1，返回空回 0。回绕的两段按空处理，不把回绕后的长度
 * 当作有效范围（design.md"预留范围的裁剪"）。 */
static inline int
pan_va_range_clip(uint64_t start, uint64_t size, uint64_t heap_start,
                  uint64_t heap_size, struct pan_va_range *out)
{
   uint64_t end, heap_end, lo, hi;

   out->start = 0;
   out->end = 0;

   if (size == 0 || heap_size == 0)
      return 0;
   if (size > ~(uint64_t)0 - start)
      return 0;
   if (heap_size > ~(uint64_t)0 - heap_start)
      return 0;

   end = start + size;
   heap_end = heap_start + heap_size;
   lo = start > heap_start ? start : heap_start;
   hi = end < heap_end ? end : heap_end;
   if (lo >= hi)
      return 0;

   out->start = lo;
   out->end = hi;
   return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* PAN_VA_RANGE_H */
