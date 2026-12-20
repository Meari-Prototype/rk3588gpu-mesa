/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_ext_mem_win32.h"
#include "panvk_sparse.h"

#include "pan_props.h"

#include "vk_log.h"

VKAPI_ATTR uint64_t VKAPI_CALL
panvk_GetBufferOpaqueCaptureAddress(VkDevice _device,
                                    const VkBufferDeviceAddressInfo *pInfo)
{
   VK_FROM_HANDLE(panvk_buffer, buffer, pInfo->buffer);

   return buffer->vk.device_address;
}

static uint64_t
panvk_buffer_get_sparse_size(const struct panvk_buffer *buffer)
{
   struct panvk_device *device = to_panvk_device(buffer->vk.base.device);
   uint64_t buffer_size = buffer->vk.size;
   uint64_t page_size = panvk_get_gpu_page_size(device);
   return ALIGN_POT(buffer_size, page_size);
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetDeviceBufferMemoryRequirements(VkDevice _device,
                                        const VkDeviceBufferMemoryRequirements *pInfo,
                                        VkMemoryRequirements2 *pMemoryRequirements)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);

   /* For sparse resources alignment specifies binding granularity, rather than
    * the alignment requirement. It's up to us to satisfy the alignment
    * requirement when allocating the VA range.
    */
   const uint64_t align =
      pInfo->pCreateInfo->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT
         ? panvk_get_gpu_page_size(device)
         : 64;
   const uint64_t size = align64(pInfo->pCreateInfo->size, align);

   pMemoryRequirements->memoryRequirements.memoryTypeBits =
      BITFIELD_MASK(phys_dev->memory.type_count);
   pMemoryRequirements->memoryRequirements.alignment = align;
   pMemoryRequirements->memoryRequirements.size = size;

   /* 专用分配要求与 vkGetPhysicalDeviceExternalBufferProperties 报的
    * DEDICATED_ONLY 出自同一张属性表（缓冲一列只有 D3D12_RESOURCE 带它）；稀疏
    * 缓冲按规范两项都为假 */
   const VkExternalMemoryBufferCreateInfo *ext_info = vk_find_struct_const(
      pInfo->pCreateInfo->pNext, EXTERNAL_MEMORY_BUFFER_CREATE_INFO);
   const bool requires_dedicated =
      ext_info != NULL &&
      !(pInfo->pCreateInfo->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) &&
      panvk_ext_mem_win32_requires_dedicated(PANVK_EXT_MEM_WIN32_BUFFER,
                                             ext_info->handleTypes);

   vk_foreach_struct_const(ext, pMemoryRequirements->pNext) {
      switch (ext->sType) {
      case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS: {
         VkMemoryDedicatedRequirements *dedicated = (void *)ext;
         dedicated->requiresDedicatedAllocation = requires_dedicated;
         dedicated->prefersDedicatedAllocation = dedicated->requiresDedicatedAllocation;
         break;
      }
      default:
         vk_debug_ignored_stype(ext->sType);
         break;
      }
   }
}

/* 已建缓冲的内存需求：与运行时公共代码一样换成建缓冲参数交给上面的入口，另把
 * 建缓冲时的外部内存句柄类型接回去（公共代码不带它，专用分配要求就会答错） */
VKAPI_ATTR void VKAPI_CALL
panvk_GetBufferMemoryRequirements2(VkDevice _device,
                                   const VkBufferMemoryRequirementsInfo2 *pInfo,
                                   VkMemoryRequirements2 *pMemoryRequirements)
{
   VK_FROM_HANDLE(panvk_buffer, buffer, pInfo->buffer);

   const VkExternalMemoryBufferCreateInfo ext_info = {
      .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
      .pNext = NULL,
      .handleTypes = buffer->ext_mem_handle_types,
   };
   const VkBufferUsageFlags2CreateInfoKHR usage2_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO_KHR,
      .pNext = buffer->ext_mem_handle_types != 0 ? &ext_info : NULL,
      .usage = buffer->vk.usage,
   };
   const VkBufferCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .pNext = &usage2_info,
      .flags = buffer->vk.create_flags,
      .size = buffer->vk.size,
      .usage = (VkBufferUsageFlags)buffer->vk.usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   const VkDeviceBufferMemoryRequirements info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS,
      .pCreateInfo = &create_info,
   };

   panvk_GetDeviceBufferMemoryRequirements(_device, &info, pMemoryRequirements);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_BindBufferMemory2(VkDevice _device, uint32_t bindInfoCount,
                        const VkBindBufferMemoryInfo *pBindInfos)
{
   for (uint32_t i = 0; i < bindInfoCount; i++) {
      VK_FROM_HANDLE(panvk_device_memory, mem, pBindInfos[i].memory);
      VK_FROM_HANDLE(panvk_buffer, buffer, pBindInfos[i].buffer);
      const VkBindMemoryStatus *bind_status =
         vk_find_struct_const(&pBindInfos[i], BIND_MEMORY_STATUS);

      assert(!(buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT));
      assert(buffer->vk.device_address == 0);
      assert(mem != NULL);

      if (bind_status)
         *bind_status->pResult = VK_SUCCESS;

      buffer->vk.device_address = mem->addr.dev + pBindInfos[i].memoryOffset;
      /* 视频单元要的 32 位地址从内存对象取（见 panvk_buffer.h 的 mem 一项），因此
       * 这里只记下内存对象与偏移，不改别的字段、不另做判定。 */
      buffer->mem = mem;
      buffer->mem_offset = pBindInfos[i].memoryOffset;
   }
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateBuffer(VkDevice _device, const VkBufferCreateInfo *pCreateInfo,
                   const VkAllocationCallbacks *pAllocator, VkBuffer *pBuffer)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct panvk_buffer *buffer;
   VkResult result;

   assert(pCreateInfo->sType == VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);

   /* PanVK 的缓冲不按用途分配：用途位只决定应用能不能把它拿去做什么，不参与
    * 建缓冲与绑内存。加速结构的存储与构建输入两个用途位与其它用途位一样收下，
    * 不在这里拒绝（拒绝也不改变分配，只让应用少一种用法）。 */
   buffer =
      vk_buffer_create(&device->vk, pCreateInfo, pAllocator, sizeof(*buffer));
   if (buffer == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   if (buffer->vk.size > PANVK_MAX_BUFFER_SIZE) {
      result = panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      goto err_destroy_buffer;
   }

   const VkExternalMemoryBufferCreateInfo *ext_info =
      vk_find_struct_const(pCreateInfo->pNext, EXTERNAL_MEMORY_BUFFER_CREATE_INFO);
   buffer->ext_mem_handle_types = ext_info != NULL ? ext_info->handleTypes : 0;

   if (buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) {
      uint64_t va_range = panvk_buffer_get_sparse_size(buffer);

#ifdef PAN_WDDM
      /* Windows 上每个稀疏缓冲占一段自己的预留：页表更新回调要求一次调用的目的
       * 地址同属一段由 VidMm 预留的地址，设备地址堆所在的整窗预留里混有普通分配
       * 的显式映射，不能在其中做页表更新。 */
      result = panvk_sparse_reserve(device, va_range, "buffer",
                                    &buffer->vk.device_address,
                                    &buffer->sparse_bo);
      if (result != VK_SUCCESS)
         goto err_destroy_buffer;
#else
      buffer->vk.device_address = panvk_as_alloc(device, va_range,
         pan_choose_gpu_va_alignment(device->kmod.vm, va_range));
      if (!buffer->vk.device_address) {
         result = panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         goto err_destroy_buffer;
      }
#endif

#ifdef PAN_WDDM
      /* 放在最后，之后不再有会失败、需要撤销映射的步骤。带驻留位时是否在建立时
       * 映到黑洞按设备决定：页表更新由调用方排序的设备不映射，由调用方在 GPU
       * 首次访问之前带同步点绑定整段（见 panvk_sparse_map_buffer_at_create）。 */
      result = panvk_sparse_map_buffer_at_create(device, buffer);
      if (result != VK_SUCCESS) {
         result = panvk_error(device, result);
         goto err_free_va;
      }
#else
      if ((buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT) ||
          PANVK_DEBUG(FORCE_BLACKHOLE)) {
         /* Map last so that we don't have a possibility of getting any more
          * errors, in which case we'd have to unmap.
          */
         result = panvk_map_to_blackhole(device, buffer->vk.device_address,
                                         va_range);
         if (result != VK_SUCCESS) {
            result = panvk_error(device, result);
            goto err_free_va;
         }
      }
#endif
   }

   *pBuffer = panvk_buffer_to_handle(buffer);

   return VK_SUCCESS;

err_free_va:
   if (buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) {
#ifdef PAN_WDDM
      pan_kmod_bo_put(buffer->sparse_bo);
#else
      panvk_as_free(device, buffer->vk.device_address, panvk_buffer_get_sparse_size(buffer));
#endif
   }

err_destroy_buffer:
   vk_buffer_destroy(&device->vk, pAllocator, &buffer->vk);
   return result;
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyBuffer(VkDevice _device, VkBuffer _buffer,
                    const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   if (!buffer)
      return;

   if (buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) {
#ifdef PAN_WDDM
      /* 不再逐个 UNMAP：身份 BO 的分配先销毁（VidMm 等已排队的命令运行完），再按
       * 预留起点整段 Free，段里的映射随之放掉。前提是 Vulkan 要求的"销毁时对象
       * 不在使用中"；D3D12 一侧还要先等最后一次绑定的完成点（panvk_sparse.h 的
       * panvk_sparse_update 说明）。 */
      pan_kmod_bo_put(buffer->sparse_bo);
      buffer->sparse_bo = NULL;
#else
      uint64_t va_range = panvk_buffer_get_sparse_size(buffer);

      struct pan_kmod_vm_op unmap = {
         .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
         .va = {
            .start = buffer->vk.device_address,
            .size = va_range,
         },
      };
      ASSERTED int ret = pan_kmod_vm_bind(
         device->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &unmap, 1);
      assert(!ret);

      panvk_as_free(device, buffer->vk.device_address, va_range);
#endif
   }

   vk_buffer_destroy(&device->vk, pAllocator, &buffer->vk);
}
