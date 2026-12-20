/*
 * Copyright © 2021 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 *
 * Derived from tu_wsi.c:
 * Copyright © 2016 Red Hat
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "panvk_wsi.h"
#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#include "vk_util.h"
#include "wsi_common.h"

static VKAPI_PTR PFN_vkVoidFunction
panvk_wsi_proc_addr(VkPhysicalDevice physicalDevice, const char *pName)
{
   VK_FROM_HANDLE(panvk_physical_device, pdevice, physicalDevice);
   struct panvk_instance *instance = to_panvk_instance(pdevice->vk.instance);

   return vk_instance_get_proc_addr_unchecked(&instance->vk, pName);
}

static bool
panvk_can_present_on_device(VkPhysicalDevice pdevice, int fd)
{
#ifdef _WIN32
   /* Windows 上没有 drmGetDevice2/drmFreeDevice。win32 WSI
    * 的画面显示由 WSI 自己安排：硬件呈现走 D3D11 共享纹理与合成交换链，退回
    * 软件路径时 StretchBlt 画到窗口 DC。这个回调只用于 Linux 的 PRIME blit
    * 选择路径，Windows 下恒允许。 */
   return true;
#else
   drmDevicePtr device;
   if (drmGetDevice2(fd, 0, &device) != 0)
      return false;
   /* Allow on-device presentation for all devices with bus type PLATFORM.
    * Other device types such as PCI or USB should use the PRIME blit path. */
   bool match = device->bustype == DRM_BUS_PLATFORM;

   drmFreeDevice(&device);

   return match;
#endif
}

#ifdef _WIN32
/* WSI 建的 D3D11 共享纹理按 NT 句柄导入，作为这张交换链图像的内存。真正的导入
 * 判定与 BO 的取得在 panvk_AllocateMemory 的 VK_KHR_external_memory_win32 分支；
 * 这里只填导入参数并挑内存类型。导入不合格时 vkAllocateMemory 写一行原因并回
 * VK_ERROR_INVALID_EXTERNAL_HANDLE（vkAllocateMemory 导入的码）；之后 WSI 调的
 * vkBindImageMemory 若按导入描述核不过，回 VK_ERROR_UNKNOWN（panvk_image.c 的
 * PANVK_IMAGE_EXT_MEM_REJECT），这里不另交错误码。allocationSize 填图像的内存
 * 需求只是占位：D3D11_TEXTURE 句柄导入时规范要求忽略 allocationSize，内存对象
 * 的大小取共享分配按页取整后的大小（panvk_ext_mem_win32_import_size）。
 */
static VkResult
panvk_wsi_import_image_memory_d3d11(VkDevice device, VkImage image,
                                    const VkImageCreateInfo *image_info,
                                    void *nt_handle,
                                    const VkAllocationCallbacks *alloc,
                                    VkDeviceMemory *out)
{
   VK_FROM_HANDLE(panvk_device, dev, device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   struct wsi_device *wsi = &phys_dev->wsi_device;
   VkMemoryRequirements reqs;

   wsi->GetImageMemoryRequirements(device, image, &reqs);

   /* PanVK 只有一条设备本地的堆；挑第一个设备本地的类型，没有就挑第一个可绑的 */
   uint32_t memory_type = 0;
   for (uint32_t i = 0; i < wsi->memory_props.memoryTypeCount; i++) {
      if (!(reqs.memoryTypeBits & BITFIELD_BIT(i)))
         continue;

      memory_type = i;
      if (wsi->memory_props.memoryTypes[i].propertyFlags &
          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
         break;
   }

   const VkImportMemoryWin32HandleInfoKHR import = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
      .pNext = NULL,
      .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      .handle = nt_handle,
      .name = NULL,
   };
   const VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = &import,
      .allocationSize = reqs.size,
      .memoryTypeIndex = memory_type,
   };

   (void)image_info;

   return wsi->AllocateMemory(device, &alloc_info, alloc, out);
}
#endif /* _WIN32 */

VkResult
panvk_wsi_init(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);
   VkResult result;

   result = wsi_device_init(&physical_device->wsi_device,
                            panvk_physical_device_to_handle(physical_device),
                            panvk_wsi_proc_addr, &instance->vk.alloc, -1,
                            &instance->dri_options,
                            /* Windows 上不固定软件路径。WSI 在
                             * 第一次建交换链时于物理设备的适配器 LUID 上建 D3D11
                             * 设备，交换链图像是导入的共享纹理，画面经合成交换链
                             * 交给 dwm；会话 0、WARP 或任一步失败时 WSI 自己退回
                             * 软件路径。MESA_VK_WSI_DEBUG=sw
                             * 仍在 wsi_device_init 里强制软件路径。 */
                            &(struct wsi_device_options){.sw_device = false});
   if (result != VK_SUCCESS)
      return result;

   physical_device->wsi_device.supports_modifiers = true;
   physical_device->wsi_device.can_present_on_device =
      panvk_can_present_on_device;
#ifdef _WIN32
   /* WSI 的硬件呈现要一个把 NT 句柄导成 VkDeviceMemory 的回调；挂了这个
    * 回调，WSI 的选路才可能走 D3D11 路径。wsi_device_init 会把 wsi_device 整个
    * 清零，所以只能在它返回后挂；WSI 到第一次建交换链才读这个回调。 */
   physical_device->wsi_device.win32.import_image_memory_d3d11 =
      panvk_wsi_import_image_memory_d3d11;
#endif

   physical_device->vk.wsi_device = &physical_device->wsi_device;

   return VK_SUCCESS;
}

void
panvk_wsi_finish(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);

   physical_device->vk.wsi_device = NULL;
   wsi_device_finish(&physical_device->wsi_device, &instance->vk.alloc);
}
