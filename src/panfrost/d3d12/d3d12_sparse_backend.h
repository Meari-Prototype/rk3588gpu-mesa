/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表的 sparse 子表（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 的
 * "后端表的组织"）：
 * 稀疏缓冲与稀疏驻留二维图像的建与拆、图像的稀疏布局、格式的稀疏支持、物理设备
 * 的稀疏特性、一批块绑定与整段重复映射。共 9 项。
 *
 * 装在主表（d3d12_device_backend.h 的 struct d3d12_device_backend）的 sparse 一项
 * 里，调用写法 dev->backend->sparse->sparse_bind(…)。sparse 指针在每一份表里都非空，
 * 可以缺的是子表里的表项：调用方照旧只对表项判空，不判子表指针。PanVK 的实例
 * 是 d3d12_device_panvk.c 的 d3d12_panvk_sparse_backend（经主表的
 * d3d12_device_backend_panvk.sparse 取，不另给 extern），单测的假子表是
 * tests/d3d12_fake_backend.c 的 fake_sparse_backend。
 *
 * 表项的名字、签名与注释按在原表里的先后原样搬来；参数结构与 struct d3d12_device
 * 仍在 d3d12_device.h。表项只在结构末尾追加。
 *
 * 文档：D12-TILE-RSVD
 */

#ifndef D3D12_SPARSE_BACKEND_H
#define D3D12_SPARSE_BACKEND_H

#include "d3d12_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* sparse 子表。装在 struct d3d12_device_backend 的 sparse 一项里。 */
struct d3d12_sparse_backend {
   /* 稀疏一节（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
    * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）：建与拆稀疏缓冲、建与拆稀疏驻留二维图像、
    * 取图像的稀疏布局、回答格式的稀疏支持、取物理设备的稀疏特性，以及把一个对象
    * 的一批块绑定排到给定队列的给定完成点之后（整段重复映射另有入口）。实现是
    * d3d12_tile_panvk.c 里的对应函数，它们把前端结构换成 panvk_d3d12.h"稀疏"一节
    * 的结构（句柄经 uintptr_t 换算），把 VkResult 折算成 HRESULT，并把 PanVK 交回
    * 的量复制进上面的结构。PanVK 一侧的实现在
    * src/panfrost/vulkan/panvk_d3d12_sparse.c，单测的假后端在
    * tests/d3d12_fake_backend.c。
    *
    * usage 是 VkBufferUsageFlags 的位（前端按 D3D12 的缓冲标志换算）；图像建参数
    * 用 struct d3d12_image_params，本项按二维、单采样、最优 tiling 与不带修饰符建，
    * 不合的取值由本项写原因并返回 E_FAIL。sample_count 是 VkSampleCountFlagBits 的
    * 原值。queue 是这条 D3D12 队列的 PanVK 对象，after_value 是它最后一次提交的
    * 完成点，0 合法（队列还没有提交过，页表更新排在"到达 0"之后，即立即执行）。
    * queue 必须非空：本驱动的 kmod 设备建在 D3D12 传输上，页表更新由调用方带
    * 队列同步点排序，没有设备稀疏上下文，queue 为空时写原因并以 E_INVALIDARG
    * 拒绝。绑定完成之后
    * PanVK 把队列的下一个信号点推进到 out_done，下一次提交的信号值从它加一起。
    * 块大小是 D3D12_SPARSE_TILE_BYTES（64 KiB），与 PanVK 一侧的常量相等（由
    * d3d12_tile_panvk.c 的编译期断言核对）。
    *
    * 返回码按本表的规则折算：内存不足折算成 E_OUTOFMEMORY，其余失败折算成 E_FAIL。
    * 失败原因由 PanVK 一侧写出；本项自己的参数为空、图像取值不合、绑定两项的
    * 队列为空、缓冲与图像两个都给或都不给时写一行原因。两个销毁项没有
    * 返回值。各项在建设备之后、拆逻辑设备之前调用；稀疏对象在绑定它的内存对象之前
    * 拆，稀疏对象的销毁之前调用方已等到最后一次绑定的完成点。 */
   HRESULT (*sparse_buffer_create)(struct d3d12_device *dev, uint32_t usage,
                                   uint64_t size, void **out_buffer,
                                   struct d3d12_sparse_buffer_info *out_info);
   void (*sparse_buffer_destroy)(struct d3d12_device *dev, void *buffer);
   HRESULT (*sparse_image_create)(struct d3d12_device *dev,
                                  const struct d3d12_image_params *params,
                                  void **out_image, uint64_t *out_address);
   void (*sparse_image_destroy)(struct d3d12_device *dev, void *image);
   HRESULT (*sparse_image_layout)(struct d3d12_device *dev, void *image,
                                  struct d3d12_sparse_image_layout *out);
   HRESULT (*sparse_format_props)(struct d3d12_device *dev,
                                  uint32_t pipe_format, uint32_t sample_count,
                                  uint32_t usage,
                                  struct d3d12_sparse_format_props *out);
   bool (*sparse_features)(struct d3d12_device *dev,
                           struct d3d12_sparse_features *out);
   HRESULT (*sparse_bind)(struct d3d12_device *dev, void *queue,
                          uint64_t after_value,
                          const struct d3d12_sparse_bind *batch,
                          uint64_t *out_done);
   HRESULT (*sparse_bind_repeat)(struct d3d12_device *dev, void *queue,
                                 uint64_t after_value, void *buffer,
                                 void *image, void *memory,
                                 uint64_t memory_offset, uint64_t range,
                                 uint64_t *out_done);
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SPARSE_BACKEND_H */
