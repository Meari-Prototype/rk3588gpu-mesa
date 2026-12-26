/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV、D12-MEM-INTOP
 *
 * 后端表的内存一节：把 PanVK 一侧的内存入口交给 D3D12 前端。这些项在
 * d3d12_device_backend.h 的 struct d3d12_device_backend 里，由 d3d12_device_panvk.c 填进
 * d3d12_device_backend_panvk。本文件只做两件事：
 *
 * - 把前端传来的不透明句柄（内存对象与缓冲）经 D3D12_PANVK_TO_VK 与
 *   D3D12_PANVK_FROM_VK 显式换成 PanVK 的 VkDeviceMemory 与 VkBuffer（32 位目标上
 *   这两类句柄是 uint64_t，与 void * 之间不能隐式转换，见 d3d12_panvk_backend.h），
 *   调用 panvk_d3d12_internal_memory_import 等入口；分配日志的属主一项经
 *   panvk_d3d12_internal_memory_set_log_owner 交给 PanVK 与 kmod；
 * - 把 VkResult 折算成 HRESULT：成功折算成 S_OK，内存不足折算成 E_OUTOFMEMORY，
 *   按给定地址导入的入口另把 VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS（给定的
 *   GPU 地址取不到）折算成 E_INVALIDARG，其余折算成 E_FAIL。
 *
 * 具体行为——所有权、失败收尾、内存类型的选择与缓冲的绑定——都在 PanVK 一侧的
 * panvk_d3d12_memory.c，本文件不重复实现，也不读内存对象与缓冲的字段。前端在
 * 建设备之后、拆逻辑设备之前调用；内部逻辑设备为空时写一行原因并返回 E_FAIL。
 *
 * 本文件与 d3d12_device_panvk.c 编在同一份静态库（src/panfrost/d3d12/meson.build），
 * 只给 D3D12 驱动用。Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include <string.h>

HRESULT
d3d12_panvk_memory_import(struct d3d12_device *dev, uint32_t h_allocation,
                          void *h_rt_resource, uint64_t size,
                          uint64_t va_alignment, uint32_t vk_memory_properties,
                          bool runtime_residency, void **out_memory,
                          uint64_t *out_address, bool *out_allocation_owned)
{
   VkDeviceMemory memory = VK_NULL_HANDLE;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_memory_import(
      dev->logical_device, h_allocation, h_rt_resource, size, va_alignment,
      vk_memory_properties, runtime_residency, &memory, out_address,
      out_allocation_owned);
   if (result == VK_SUCCESS && out_memory != NULL)
      *out_memory = D3D12_PANVK_FROM_VK(memory);

   return d3d12_panvk_hr(result);
}

HRESULT
d3d12_panvk_memory_import_at(struct d3d12_device *dev, uint32_t h_allocation,
                             void *h_rt_resource, uint64_t size,
                             uint64_t address, uint64_t va_alignment,
                             uint32_t vk_memory_properties,
                             bool runtime_residency, void **out_memory,
                             uint64_t *out_address, bool *out_allocation_owned)
{
   VkDeviceMemory memory = VK_NULL_HANDLE;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_memory_import_at(
      dev->logical_device, h_allocation, h_rt_resource, size, address,
      va_alignment, vk_memory_properties, runtime_residency, &memory,
      out_address, out_allocation_owned);
   if (result == VK_SUCCESS && out_memory != NULL)
      *out_memory = D3D12_PANVK_FROM_VK(memory);

   /* 按给定地址取不到（地址已被占用、跨预留范围、不在设备的地址堆里）时 PanVK
    * 返回 VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS（与 RADV 同一错误码）。这不是
    * 内存不足：按参数无效回答 D3D12 运行时，规范要求无法创建时返回错误码、不触发
    * TDR（RecreateAtGpuva-public.md:46-48）。原因由 PanVK 一侧写出。 */
   if (result == VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS)
      return E_INVALIDARG;

   return d3d12_panvk_hr(result);
}

/* PanVK 一侧的地址统计逐项抄进前端的结构（两边字段相同，前端不含 PanVK 的头，
 * 各写一份）。 */
static void
d3d12_panvk_address_stats_copy(struct d3d12_address_stats *out,
                               const struct panvk_d3d12_address_stats *in)
{
   out->as_start = in->as_start;
   out->as_size = in->as_size;
   out->as_used = in->as_used;
   out->as_peak = in->as_peak;
   out->as_largest_free = in->as_largest_free;
   out->data_windows = in->data_windows;
   out->data_window_max = in->data_window_max;
   out->data_size = in->data_size;
   out->data_used = in->data_used;
   out->data_peak = in->data_peak;
   out->data_largest_free = in->data_largest_free;
   out->data_window_size = in->data_window_size;
}

/* 两侧的原因与来源取值逐项对应（d3d12_device.h 与 panvk_d3d12_api_memory.h），
 * 换算按数值直接抄；这里在编译期核对。 */
_Static_assert((unsigned)D3D12_MEMORY_IMPORT_FAIL_VM_BIND ==
                    (unsigned)PANVK_D3D12_IMPORT_FAIL_VM_BIND &&
                 (unsigned)D3D12_MEMORY_IMPORT_FAIL_VA_HEAP ==
                    (unsigned)PANVK_D3D12_IMPORT_FAIL_VA_HEAP &&
                 (unsigned)D3D12_MEMORY_IMPORT_FAIL_VA_AT ==
                    (unsigned)PANVK_D3D12_IMPORT_FAIL_VA_AT &&
                 (unsigned)D3D12_MEMORY_IMPORT_FAIL_BO_SIZE ==
                    (unsigned)PANVK_D3D12_IMPORT_FAIL_BO_SIZE,
              "import failure codes match the PanVK side");
_Static_assert((unsigned)D3D12_MEMORY_VA_HEAP_POOL ==
                    (unsigned)PANVK_D3D12_VA_HEAP_POOL &&
                 (unsigned)D3D12_MEMORY_VA_HEAP_DATA ==
                    (unsigned)PANVK_D3D12_VA_HEAP_DATA &&
                 (unsigned)D3D12_MEMORY_VA_HEAP_FIRST ==
                    (unsigned)PANVK_D3D12_VA_HEAP_FIRST,
              "address heap codes match the PanVK side");

/* 导入：自选地址（address 为 0）与给定地址都经 panvk_d3d12_internal_memory_import_ex。
 * app_data 为真时按 APP_DATA 从数据窗取地址，为假时按 INTERNAL 留在首窗。返回码
 * 折算同上面两个入口：给定地址取不到（VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS）折成
 * E_INVALIDARG。out_info 非空时把 PanVK 交回的结果说明换成前端的结构。 */
HRESULT
d3d12_panvk_memory_import_ex(struct d3d12_device *dev, uint32_t h_allocation,
                             void *h_rt_resource, uint64_t size,
                             uint64_t address, uint64_t va_alignment,
                             uint32_t vk_memory_properties,
                             bool runtime_residency, void **out_memory,
                             uint64_t *out_address, bool *out_allocation_owned,
                             bool app_data,
                             struct d3d12_memory_import_info *out_info)
{
   VkDeviceMemory memory = VK_NULL_HANDLE;
   struct panvk_d3d12_import_info info;
   VkResult result;

   if (out_info != NULL)
      memset(out_info, 0, sizeof(*out_info));
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_memory_import_ex(
      dev->logical_device, h_allocation, h_rt_resource, size, address,
      va_alignment, vk_memory_properties, runtime_residency,
      app_data ? PANVK_D3D12_VA_APP_DATA : PANVK_D3D12_VA_INTERNAL, &memory,
      out_address, out_allocation_owned, &info);
   if (result == VK_SUCCESS && out_memory != NULL)
      *out_memory = D3D12_PANVK_FROM_VK(memory);

   if (out_info != NULL) {
      out_info->fail = info.fail;
      out_info->heap = info.heap;
      out_info->bo_size = info.bo_size;
      out_info->va_size = info.va_size;
      d3d12_panvk_address_stats_copy(&out_info->stats, &info.stats);
   }

   if (result == VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS)
      return E_INVALIDARG;

   return d3d12_panvk_hr(result);
}

/* 两个地址堆的统计（address_stats，主表末尾）：经
 * panvk_d3d12_internal_address_stats 取，逐项抄进前端的结构。逻辑设备为空时回假，
 * 不写原因（前端按首窗口径处理）。 */
bool
d3d12_panvk_address_stats(struct d3d12_device *dev, bool with_largest_free,
                          struct d3d12_address_stats *out)
{
   struct panvk_d3d12_address_stats stats;

   if (dev == NULL || dev->logical_device == NULL || out == NULL)
      return false;

   memset(&stats, 0, sizeof(stats));
   if (!panvk_d3d12_internal_address_stats(dev->logical_device,
                                           with_largest_free, &stats))
      return false;
   d3d12_panvk_address_stats_copy(out, &stats);
   return true;
}

void
d3d12_panvk_memory_free(struct d3d12_device *dev, void *memory)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_memory_free(dev->logical_device,
                                    D3D12_PANVK_TO_VK(VkDeviceMemory, memory));
}

HRESULT
d3d12_panvk_memory_map(struct d3d12_device *dev, void *memory, void **out_ptr)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(
      panvk_d3d12_internal_memory_map(
         dev->logical_device, D3D12_PANVK_TO_VK(VkDeviceMemory, memory),
         out_ptr));
}

HRESULT
d3d12_panvk_memory_unmap(struct d3d12_device *dev, void *memory)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(
      panvk_d3d12_internal_memory_unmap(
         dev->logical_device, D3D12_PANVK_TO_VK(VkDeviceMemory, memory)));
}

HRESULT
d3d12_panvk_memory_offer(struct d3d12_device *dev, void *memory,
                         bool *out_newly_offered)
{
   bool newly = false;

   if (out_newly_offered != NULL)
      *out_newly_offered = false;
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   HRESULT hr = d3d12_panvk_hr(panvk_d3d12_internal_memory_offer(
      dev->logical_device, D3D12_PANVK_TO_VK(VkDeviceMemory, memory),
      &newly));
   if (SUCCEEDED(hr) && out_newly_offered != NULL)
      *out_newly_offered = newly;
   return hr;
}

HRESULT
d3d12_panvk_memory_reclaim(struct d3d12_device *dev, void *memory)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(
      panvk_d3d12_internal_memory_reclaim(
         dev->logical_device, D3D12_PANVK_TO_VK(VkDeviceMemory, memory)));
}

HRESULT
d3d12_panvk_memory_open(struct d3d12_device *dev, uint32_t h_allocation,
                        uint64_t size, uint64_t va_alignment,
                        uint32_t vk_memory_properties, bool no_mmap,
                        void **out_memory, uint64_t *out_address)
{
   VkDeviceMemory memory = VK_NULL_HANDLE;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_memory_open(
      dev->logical_device, h_allocation, size, va_alignment,
      vk_memory_properties, no_mmap, &memory, out_address);
   if (result == VK_SUCCESS && out_memory != NULL)
      *out_memory = D3D12_PANVK_FROM_VK(memory);

   return d3d12_panvk_hr(result);
}

void
d3d12_panvk_memory_set_log_owner(struct d3d12_device *dev, void *memory,
                                 uint64_t owner)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_memory_set_log_owner(
      dev->logical_device, D3D12_PANVK_TO_VK(VkDeviceMemory, memory), owner);
}

HRESULT
d3d12_panvk_buffer_create(struct d3d12_device *dev, void *memory,
                          uint64_t offset, uint64_t size, void **out_buffer,
                          uint64_t *out_address)
{
   VkBuffer buffer = VK_NULL_HANDLE;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   result = panvk_d3d12_internal_buffer_create(
      dev->logical_device, D3D12_PANVK_TO_VK(VkDeviceMemory, memory), offset,
      size, &buffer, out_address);
   if (result == VK_SUCCESS && out_buffer != NULL)
      *out_buffer = D3D12_PANVK_FROM_VK(buffer);

   return d3d12_panvk_hr(result);
}

void
d3d12_panvk_buffer_destroy(struct d3d12_device *dev, void *buffer)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_buffer_destroy(dev->logical_device,
                                       D3D12_PANVK_TO_VK(VkBuffer, buffer));
}
