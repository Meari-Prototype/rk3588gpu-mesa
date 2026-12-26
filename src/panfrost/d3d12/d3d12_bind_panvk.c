/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV
 *
 * 后端表的绑定一节：把 PanVK 一侧的外部描述符集入口交给 D3D12 前端。建、拆集合两项
 * 在主表（d3d12_device_backend.h），两项录制在 cmd 子表（d3d12_cmd_backend.h），由
 * d3d12_device_panvk.c 填进 d3d12_device_backend_panvk 与它的 cmd 子表。本文件做两件事：
 *
 * - 按设备经 d3d12_panvk_layouts_get 取出四套布局，把 set_index 换成其中一套，
 *   再调用 panvk_d3d12_internal_heap_set_create 等入口；
 * - 把 VkResult 折算成 HRESULT：成功 S_OK，内存不足 E_OUTOFMEMORY，其余 E_FAIL。
 *
 * 第 2 套的 GPU 地址由调用方给出。本文件不改这个地址：描述符堆传入的是辅助数组
 * 尾部那一条存储缓冲描述符的地址，不是辅助数组的起点。
 *
 * 具体行为——字段、拒绝条件、命令缓冲读哪些字段——都在 PanVK 一侧的
 * panvk_d3d12_bind.c。本文件不读集合的字段。失败原因由 PanVK 一侧写出；设备、
 * 输出指针、套号或布局缺席时，本文件写一行原因。
 *
 * 句柄按不透明指针传递。集合是 VkDescriptorSet，命令缓冲是 VkCommandBuffer。
 * stages 取 VkShaderStageFlags 的值。推常量的 dwords 是双字个数，交给 PanVK
 * 时乘 4 变成字节数。
 *
 * 本文件与 d3d12_device_panvk.c 编在同一份静态库（src/panfrost/d3d12/meson.build），
 * 只给 D3D12 驱动用。Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include <stdint.h>

HRESULT
d3d12_panvk_heap_set_create(struct d3d12_device *dev, uint32_t set_index,
                            uint64_t gpu_address, void *cpu_address,
                            uint32_t desc_count, void **out)
{
   struct panvk_d3d12_binding_layouts layouts;
   VkDescriptorSet set = VK_NULL_HANDLE;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (out == NULL) {
      D3D12_LOG_ONCE("null out",
                     "%s: out is NULL, device %p, set %u, gpu 0x%llx, "
                     "cpu %p, count %u, return E_FAIL (0x80004005)",
                     __func__, (void *)dev, set_index,
                     (unsigned long long)gpu_address, cpu_address, desc_count);
      return E_FAIL;
   }

   if (set_index >= PANVK_D3D12_BINDING_LAYOUT_COUNT) {
      D3D12_LOG_ONCE("set index",
                     "%s: set %u is not 0 to 3, device %p, gpu 0x%llx, "
                     "count %u, return E_FAIL (0x80004005)",
                     __func__, set_index, (void *)dev,
                     (unsigned long long)gpu_address, desc_count);
      return E_FAIL;
   }

   if (!d3d12_panvk_layouts_get(dev, &layouts) ||
       layouts.set_layouts[set_index] == VK_NULL_HANDLE) {
      D3D12_LOG_ONCE("no binding layouts",
                     "%s: the four internal binding layouts are not built "
                     "on device %p, set %u, return E_FAIL (0x80004005)",
                     __func__, (void *)dev, set_index);
      return E_FAIL;
   }

   result = panvk_d3d12_internal_heap_set_create(
      dev->logical_device, layouts.set_layouts[set_index], gpu_address,
      cpu_address, desc_count, &set);
   if (result != VK_SUCCESS)
      return d3d12_panvk_hr(result);

   *out = D3D12_PANVK_FROM_VK(set);
   return S_OK;
}

void
d3d12_panvk_heap_set_destroy(struct d3d12_device *dev, void *set)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_heap_set_destroy(
      dev->logical_device, D3D12_PANVK_TO_VK(VkDescriptorSet, set));
}

HRESULT
d3d12_panvk_cmd_bind_heap_sets(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t stages, void *const sets[4])
{
   VkDescriptorSet vk_sets[4];
   uint32_t i;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (sets == NULL) {
      D3D12_LOG_ONCE("null sets",
                     "%s: sets is NULL, device %p, command buffer %p, "
                     "stages 0x%x, return E_FAIL (0x80004005)",
                     __func__, (void *)dev, cmdbuf, stages);
      return E_FAIL;
   }

   for (i = 0; i < 4; i++)
      vk_sets[i] = D3D12_PANVK_TO_VK(VkDescriptorSet, sets[i]);

   result = panvk_d3d12_internal_cmd_bind_heap_sets(
      dev->logical_device, (VkCommandBuffer)cmdbuf,
      (VkShaderStageFlags)stages, vk_sets);
   return d3d12_panvk_hr(result);
}

HRESULT
d3d12_panvk_cmd_push_root(struct d3d12_device *dev, void *cmdbuf,
                          uint32_t stages, const uint32_t *push,
                          uint32_t dwords)
{
   VkResult result;
   uint32_t bytes;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* PanVK 按字节收推常量。双字个数乘 4 超出 32 位时，不把回绕后的小数交过去。 */
   if (dwords > UINT32_MAX / 4u) {
      D3D12_LOG_ONCE("push dwords",
                     "%s: dwords %u times 4 does not fit in uint32, "
                     "device %p, command buffer %p, return E_FAIL (0x80004005)",
                     __func__, dwords, (void *)dev, cmdbuf);
      return E_FAIL;
   }

   bytes = dwords * 4u;
   result = panvk_d3d12_internal_cmd_push_root(
      dev->logical_device, (VkCommandBuffer)cmdbuf,
      (VkShaderStageFlags)stages, push, bytes);
   return d3d12_panvk_hr(result);
}
