/*
 * Copyright © 2015 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "util/cnd_monotonic.h"
#include "util/timespec.h"
#include "util/u_thread.h"
#include "vk_format.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "vk_util.h"
#include "wsi_common_entrypoints.h"
#include "wsi_common_private.h"
#include "wsi_common_win32_private.h"

#define D3D12_IGNORE_SDK_LAYERS
#include <dxgi1_4.h>
#include <directx/d3d12.h>
#include <dxguids/dxguids.h>

#include <dcomp.h>

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wint-to-pointer-cast"      // warning: cast to pointer from integer of different size
#endif

VKAPI_ATTR VkBool32 VKAPI_CALL
wsi_GetPhysicalDeviceWin32PresentationSupportKHR(VkPhysicalDevice physicalDevice,
                                                 uint32_t queueFamilyIndex)
{
   VK_FROM_HANDLE(vk_physical_device, pdevice, physicalDevice);
   struct wsi_device *wsi_device = pdevice->wsi_device;
   return (wsi_device->queue_supports_blit & BITFIELD64_BIT(queueFamilyIndex)) != 0;
}

VKAPI_ATTR VkResult VKAPI_CALL
wsi_CreateWin32SurfaceKHR(VkInstance _instance,
                          const VkWin32SurfaceCreateInfoKHR *pCreateInfo,
                          const VkAllocationCallbacks *pAllocator,
                          VkSurfaceKHR *pSurface)
{
   VK_FROM_HANDLE(vk_instance, instance, _instance);
   wsi_win32_surface *surface;

   assert(pCreateInfo->sType == VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR);

   surface = (wsi_win32_surface *)vk_zalloc2(&instance->alloc, pAllocator, sizeof(*surface), 8,
                        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (surface == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   surface->base.base.platform = VK_ICD_WSI_PLATFORM_WIN32;

   surface->base.hinstance = pCreateInfo->hinstance;
   surface->base.hwnd = pCreateInfo->hwnd;

   *pSurface = VkIcdSurfaceBase_to_handle(&surface->base.base);

   return VK_SUCCESS;
}

void
wsi_win32_surface_destroy(VkIcdSurfaceBase *icd_surface, VkInstance _instance,
                          const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(vk_instance, instance, _instance);
   wsi_win32_surface *surface = (wsi_win32_surface *)icd_surface;
   if (surface->visual)
      surface->visual->Release();
   if (surface->target)
      surface->target->Release();
   vk_free2(&instance->alloc, pAllocator, icd_surface);
}

static VkResult
wsi_win32_surface_get_support(VkIcdSurfaceBase *surface,
                              struct wsi_device *wsi_device,
                              uint32_t queueFamilyIndex,
                              VkBool32* pSupported)
{
   *pSupported = true;

   return VK_SUCCESS;
}

static VkResult
wsi_win32_surface_get_capabilities(VkIcdSurfaceBase *surf,
                                   struct wsi_device *wsi_device,
                                   VkSurfaceCapabilitiesKHR* caps)
{
   VkIcdSurfaceWin32 *surface = (VkIcdSurfaceWin32 *)surf;

   RECT win_rect;
   if (!GetClientRect(surface->hwnd, &win_rect))
      return VK_ERROR_SURFACE_LOST_KHR;

   caps->minImageCount = 1;

   if (!wsi_device->sw && wsi_device->win32.get_d3d12_command_queue) {
      /* DXGI doesn't support random presenting order (images need to
       * be presented in the order they were acquired), so we can't
       * expose more than two image per swapchain.
       */
      caps->minImageCount = caps->maxImageCount = 2;
   } else {
      caps->minImageCount = 1;
      /* Software callbacke, there is no real maximum */
      caps->maxImageCount = 0;
   }

   caps->currentExtent = {
      (uint32_t)win_rect.right - (uint32_t)win_rect.left,
      (uint32_t)win_rect.bottom - (uint32_t)win_rect.top
   };
   caps->minImageExtent = { 1u, 1u };
   caps->maxImageExtent = {
      wsi_device->maxImageDimension2D,
      wsi_device->maxImageDimension2D,
   };

   caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   caps->maxImageArrayLayers = 1;

   caps->supportedCompositeAlpha =
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR |
      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR |
      VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;

   caps->supportedUsageFlags = wsi_caps_get_image_usage();

   VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
   if (pdevice->supported_extensions.EXT_attachment_feedback_loop_layout)
      caps->supportedUsageFlags |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;

   return VK_SUCCESS;
}

static VkResult
wsi_win32_surface_get_capabilities2(VkIcdSurfaceBase *surface,
                                    struct wsi_device *wsi_device,
                                    const void *info_next,
                                    VkSurfaceCapabilities2KHR* caps)
{
   assert(caps->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);

   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   const VkSurfacePresentModeKHR *present_mode =
      (const VkSurfacePresentModeKHR *)vk_find_struct_const(info_next, SURFACE_PRESENT_MODE_KHR);

   VkResult result =
      wsi_win32_surface_get_capabilities(surface, wsi_device,
                                      &caps->surfaceCapabilities);

   vk_foreach_struct(ext, caps->pNext) {
      switch (ext->sType) {
      case VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR: {
         VkSurfaceProtectedCapabilitiesKHR *protected_cap = (VkSurfaceProtectedCapabilitiesKHR *)ext;
         protected_cap->supportsProtected = VK_FALSE;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR: {
         /* Unsupported. */
         VkSurfacePresentScalingCapabilitiesEXT *scaling =
            (VkSurfacePresentScalingCapabilitiesEXT *)ext;
         scaling->supportedPresentScaling = 0;
         scaling->supportedPresentGravityX = 0;
         scaling->supportedPresentGravityY = 0;
         scaling->minScaledImageExtent = caps->surfaceCapabilities.minImageExtent;
         scaling->maxScaledImageExtent = caps->surfaceCapabilities.maxImageExtent;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR: {
         /* 兼容组由纯函数算（取值与理由见 wsi_common_win32_rules.h 的
          * wsi_win32_present_mode_compat_for_mode）。 */
         VkSurfacePresentModeCompatibilityKHR *compat =
            (VkSurfacePresentModeCompatibilityKHR *)ext;
         if (compat->pPresentModes) {
            if (compat->presentModeCount) {
               assert(present_mode);
               const struct wsi_win32_present_mode_compat group =
                  wsi_win32_present_mode_compat_for_mode(
                     present_mode->presentMode, wsi_win32_hw_expected(wsi));

               compat->presentModeCount =
                  MIN2(compat->presentModeCount, group.present_mode_count);
               for (uint32_t i = 0; i < compat->presentModeCount; i++)
                  compat->pPresentModes[i] = group.present_modes[i];
            }
         } else {
            /* 没有输入模式时无法判定路线：按软件路线（只有 FIFO）报条数 */
            if (!present_mode)
               wsi_common_vk_warn_once("Use of VkSurfacePresentModeCompatibilityKHR "
                                       "without a VkSurfacePresentModeKHR set. This is an "
                                       "application bug.\n");
            const VkPresentModeKHR mode =
               present_mode ? present_mode->presentMode : VK_PRESENT_MODE_FIFO_KHR;

            compat->presentModeCount =
               wsi_win32_present_mode_compat_for_mode(
                  mode, wsi_win32_hw_expected(wsi)).present_mode_count;
         }
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR: {
         /* 与设备扩展 KHR_present_id2 同一判定：报了这个扩展，这个表面就接受
          * VkPresentId2KHR 的结构（两代标识共用一个编号空间）。 */
         VkSurfaceCapabilitiesPresentId2KHR *present_id2 =
            (VkSurfaceCapabilitiesPresentId2KHR *)ext;
         VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
         present_id2->presentId2Supported =
            pdevice->supported_extensions.KHR_present_id2 ? VK_TRUE : VK_FALSE;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR: {
         /* 与设备扩展 KHR_present_wait2 同一判定 */
         VkSurfaceCapabilitiesPresentWait2KHR *present_wait2 =
            (VkSurfaceCapabilitiesPresentWait2KHR *)ext;
         VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
         present_wait2->presentWait2Supported =
            pdevice->supported_extensions.KHR_present_wait2 ? VK_TRUE : VK_FALSE;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT: {
         /* 能不能用应用控制的独占全屏。显示器取 pSurfaceInfo 链上的
          * VkSurfaceFullScreenExclusiveWin32InfoEXT::hmonitor，没有时取窗口所在的
          * 显示器；能力不因独占增加，只报这一项。 */
         VkSurfaceCapabilitiesFullScreenExclusiveEXT *fse =
            (VkSurfaceCapabilitiesFullScreenExclusiveEXT *)ext;
         const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info =
            (const VkSurfaceFullScreenExclusiveWin32InfoEXT *)vk_find_struct_const(
               info_next, SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT);
         VkIcdSurfaceWin32 *win32_surface = (VkIcdSurfaceWin32 *)surface;

         fse->fullScreenExclusiveSupported =
            wsi_win32_fse_supported_for(wsi, win32_surface->hwnd, win32_info) ?
               VK_TRUE : VK_FALSE;
         break;
      }

      default:
         /* Ignored */
         break;
      }
   }

   return result;
}

static VkResult
wsi_win32_surface_get_formats(VkIcdSurfaceBase *icd_surface,
                              struct wsi_device *wsi_device,
                              uint32_t *pSurfaceFormatCount,
                              VkSurfaceFormatKHR *pSurfaceFormats)
{
   VkIcdSurfaceWin32 *surface = (VkIcdSurfaceWin32 *)icd_surface;
   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   int32_t rows[WSI_WIN32_COLOR_ROWS];
   const uint32_t count = wsi_win32_surface_format_rows(wsi, surface->hwnd, rows);

   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, pSurfaceFormats,
                          pSurfaceFormatCount);

   for (uint32_t i = 0; i < count; i++) {
      const struct wsi_win32_color_entry *entry = &entries[rows[i]];

      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, f) {
         f->format = entry->vk_format;
         f->colorSpace = entry->vk_colorspace;
      }
   }

   return vk_outarray_status(&out);
}

static VkResult
wsi_win32_surface_get_formats2(VkIcdSurfaceBase *icd_surface,
                               struct wsi_device *wsi_device,
                               const void *info_next,
                               uint32_t *pSurfaceFormatCount,
                               VkSurfaceFormat2KHR *pSurfaceFormats)
{
   VkIcdSurfaceWin32 *surface = (VkIcdSurfaceWin32 *)icd_surface;
   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   int32_t rows[WSI_WIN32_COLOR_ROWS];
   const uint32_t count = wsi_win32_surface_format_rows(wsi, surface->hwnd, rows);

   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, pSurfaceFormats,
                          pSurfaceFormatCount);

   for (uint32_t i = 0; i < count; i++) {
      const struct wsi_win32_color_entry *entry = &entries[rows[i]];

      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, f) {
         assert(f->sType == VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR);
         f->surfaceFormat.format = entry->vk_format;
         f->surfaceFormat.colorSpace = entry->vk_colorspace;
      }
   }

   return vk_outarray_status(&out);
}

static const VkPresentModeKHR present_modes_dxgi[] = {
   VK_PRESENT_MODE_IMMEDIATE_KHR,
   VK_PRESENT_MODE_MAILBOX_KHR,
   VK_PRESENT_MODE_FIFO_KHR,
};

static VkResult
wsi_win32_surface_get_present_modes(VkIcdSurfaceBase *surface,
                                    struct wsi_device *wsi_device,
                                    uint32_t* pPresentModeCount,
                                    VkPresentModeKHR* pPresentModes)
{
   const VkPresentModeKHR *array;
   size_t array_size;

   /* 模式表可能取自纯函数的返回值，`array` 指向它的成员；这份存储要活到函数
    * 末尾的复制处，因此放在函数作用域，不放在分支的块作用域。 */
   struct wsi_win32_present_mode_list list = { 0 };

   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   if (!wsi_device->sw && wsi_device->win32.get_d3d12_command_queue) {
      /* dozen 的 D3D12 路线：DXGI 交换链按 IMMEDIATE 带撕裂，三项都报 */
      array = present_modes_dxgi;
      array_size = ARRAY_SIZE(present_modes_dxgi);
   } else {
      /* 硬件呈现路线可用时报 FIFO 与 FIFO_LATEST_READY，软件路线只报 FIFO。
       * 判定与建链选路同一条件：设备级建立做过时取它的结果，否则按预判
       * （见 wsi_win32_hw_expected）。 */
      const bool hardware_route =
         wsi != NULL && wsi_win32_hw_expected(wsi);
      list = wsi_win32_present_modes_for_route(hardware_route);

      array = list.present_modes;
      array_size = list.present_mode_count;
   }

   if (pPresentModes == NULL) {
      *pPresentModeCount = array_size;
      return VK_SUCCESS;
   }

   *pPresentModeCount = MIN2(*pPresentModeCount, array_size);
   typed_memcpy(pPresentModes, array, *pPresentModeCount);

   if (*pPresentModeCount < array_size)
      return VK_INCOMPLETE;
   else
      return VK_SUCCESS;
}

static VkResult
wsi_win32_surface_get_present_rectangles(VkIcdSurfaceBase *surface,
                                      struct wsi_device *wsi_device,
                                      uint32_t* pRectCount,
                                      VkRect2D* pRects)
{
   VK_OUTARRAY_MAKE_TYPED(VkRect2D, out, pRects, pRectCount);

   vk_outarray_append_typed(VkRect2D, &out, rect) {
      /* We don't know a size so just return the usual "I don't know." */
      *rect = {
         { 0, 0 },
         { UINT32_MAX, UINT32_MAX },
      };
   }

   return vk_outarray_status(&out);
}

static VkResult
wsi_create_dxgi_image_mem(const struct wsi_swapchain *drv_chain,
                          const struct wsi_image_info *info,
                          struct wsi_image *image)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;
   const struct wsi_device *wsi = chain->base.wsi;

   assert(chain->base.blit.type != WSI_SWAPCHAIN_BUFFER_BLIT);

   struct wsi_win32_image *win32_image =
      container_of(image, struct wsi_win32_image, base);
   uint32_t image_idx =
      ((uintptr_t)win32_image - (uintptr_t)chain->images) /
      sizeof(*win32_image);
   if (FAILED(chain->dxgi->GetBuffer(image_idx,
                                     IID_PPV_ARGS(&win32_image->dxgi.swapchain_res))))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   VkResult result =
      wsi->win32.create_image_memory(chain->base.device,
                                     win32_image->dxgi.swapchain_res,
                                     &chain->base.alloc,
                                     chain->base.blit.type == WSI_SWAPCHAIN_NO_BLIT ?
                                     &image->memory : &image->blit.memory);
   if (result != VK_SUCCESS)
      return result;

   if (chain->base.blit.type == WSI_SWAPCHAIN_NO_BLIT)
      return VK_SUCCESS;

   VkImageCreateInfo create = info->create;

   create.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
   create.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

   result = wsi->CreateImage(chain->base.device, &create,
                             &chain->base.alloc, &image->blit.image);
   if (result != VK_SUCCESS)
      return result;

   result = wsi->BindImageMemory(chain->base.device, image->blit.image,
                                 image->blit.memory, 0);
   if (result != VK_SUCCESS)
      return result;

   VkMemoryRequirements reqs;
   wsi->GetImageMemoryRequirements(chain->base.device, image->image, &reqs);

   const VkMemoryDedicatedAllocateInfo memory_dedicated_info = {
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      nullptr,
      image->blit.image,
      VK_NULL_HANDLE,
   };
   const VkMemoryAllocateInfo memory_info = {
      VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      &memory_dedicated_info,
      reqs.size,
      info->select_image_memory_type(wsi, reqs.memoryTypeBits),
   };

   return wsi->AllocateMemory(chain->base.device, &memory_info,
                              &chain->base.alloc, &image->memory);
}

enum wsi_swapchain_blit_type
wsi_dxgi_image_needs_blit(const struct wsi_device *wsi,
                          const struct wsi_dxgi_image_params *params,
                          VkDevice device)
{
   if (wsi->win32.requires_blits && wsi->win32.requires_blits(device))
      return WSI_SWAPCHAIN_IMAGE_BLIT;
   else if (params->storage_image)
      return WSI_SWAPCHAIN_IMAGE_BLIT;
   return WSI_SWAPCHAIN_NO_BLIT;
}

VkResult
wsi_dxgi_configure_image(const struct wsi_swapchain *chain,
                         const VkSwapchainCreateInfoKHR *pCreateInfo,
                         const struct wsi_dxgi_image_params *params,
                         struct wsi_image_info *info)
{
   VkResult result =
      wsi_configure_image(chain, pCreateInfo, 0, info);
   if (result != VK_SUCCESS)
      return result;

   info->create_mem = wsi_create_dxgi_image_mem;

   if (chain->blit.type != WSI_SWAPCHAIN_NO_BLIT) {
      wsi_configure_image_blit_image(chain, info);
      info->select_image_memory_type = wsi_select_device_memory_type;
      info->select_blit_dst_memory_type = wsi_select_device_memory_type;
   }

   return VK_SUCCESS;
}

static VkResult
wsi_win32_image_init(VkDevice device_h,
                     struct wsi_win32_swapchain *chain,
                     const VkSwapchainCreateInfoKHR *create_info,
                     const VkAllocationCallbacks *allocator,
                     struct wsi_win32_image *image)
{
   VkResult result = wsi_create_image(&chain->base, &chain->base.image_info,
                                      &image->base);
   if (result != VK_SUCCESS)
      return result;

   VkIcdSurfaceWin32 *win32_surface = (VkIcdSurfaceWin32 *)create_info->surface;
   chain->wnd = win32_surface->hwnd;
   image->chain = chain;

   /* 硬件呈现路径的图像在 GPU 里（导入的共享纹理），不需要 DIB 与兼容 DC */
   if (chain->dxgi || chain->dxgi11) {
      /* rk3588gpu-win：等这张图像的拷贝完成用链共用的栅栏加本图像自己的事件句柄
       * （每次呈现一次内核等待，不轮询）。建不出栅栏时退回每张图像一个事件查询，
       * 由 wsi_win32_wait_copy_done 逐轮查。两样都建不出只少了这道保护（呈现前还
       * 有一次等栅栏），不影响画面。 */
      if (chain->dxgi11) {
         image->d3d11.copy_event =
            CreateEventW(NULL, FALSE, FALSE, NULL);
         if (image->d3d11.copy_event == NULL) {
            wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                       HRESULT_FROM_WIN32(GetLastError()));
         }

         const D3D11_QUERY_DESC query_desc = { D3D11_QUERY_EVENT, 0 };
         HRESULT hr = chain->ctx->device->CreateQuery(
            &query_desc, &image->d3d11.copy_done);
         if (FAILED(hr))
            wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
      }

      return VK_SUCCESS;
   }

   /* 窗口 DC 一条链取一次，销毁时放一次：GetDC 与 ReleaseDC 要成对 */
   if (!chain->chain_dc)
      chain->chain_dc = GetDC(chain->wnd);
   image->sw.dc = CreateCompatibleDC(chain->chain_dc);
   HBITMAP bmp = NULL;

   BITMAPINFO info = {};
   info.bmiHeader.biSize = sizeof(BITMAPINFO);
   info.bmiHeader.biWidth = create_info->imageExtent.width;
   info.bmiHeader.biHeight = -create_info->imageExtent.height;
   info.bmiHeader.biPlanes = 1;
   info.bmiHeader.biBitCount = 32;
   info.bmiHeader.biCompression = BI_RGB;

   if (image->sw.dc)
      bmp = CreateDIBSection(image->sw.dc, &info, DIB_RGB_COLORS, &image->sw.ppvBits, NULL, 0);

   /* 兼容 DC 或 DIB 无法创建时这张图像没有可拷入的位图，呈现时会写空指针，因此
    * 建链失败。这张图像还没有计入 image_count，链的销毁不会处理它，在这里放掉。 */
   if (!bmp || !image->sw.ppvBits) {
      fprintf(stderr,
              "wsi: swapchain: the software path could not create the DIB "
              "for an image: hwnd %p, window DC %p, memory DC %p, bitmap %p, "
              "%ux%u, GetLastError %lu; vkCreateSwapchainKHR returns "
              "VK_ERROR_OUT_OF_HOST_MEMORY\n",
              (void *)chain->wnd, (void *)chain->chain_dc,
              (void *)image->sw.dc, (void *)bmp,
              create_info->imageExtent.width, create_info->imageExtent.height,
              (unsigned long)GetLastError());
      if (bmp)
         DeleteObject(bmp);
      if (image->sw.dc)
         DeleteDC(image->sw.dc);
      image->sw.dc = NULL;
      image->sw.ppvBits = NULL;
      wsi_destroy_image(&chain->base, &image->base);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   SelectObject(image->sw.dc, bmp);

   BITMAP header;
   int status = GetObject(bmp, sizeof(BITMAP), &header);
   (void)status;
   image->sw.bmp_row_pitch = header.bmWidthBytes;
   image->sw.bmp = bmp;

   return VK_SUCCESS;
}

static void
wsi_win32_image_finish(struct wsi_win32_swapchain *chain,
                       const VkAllocationCallbacks *allocator,
                       struct wsi_win32_image *image)
{
   if (image->dxgi.swapchain_res)
      image->dxgi.swapchain_res->Release();

   /* 只放我们建的纹理：Vulkan 侧的 BO 不拥有它，D3D 侧最后一个引用放掉才销毁 */
   wsi_win32_image_release_texture(chain, image);

   if (image->d3d11.copy_done) {
      if (chain->ctx != NULL) {
         wsi_win32_ctx_lock(chain->ctx);
         image->d3d11.copy_done->Release();
         wsi_win32_ctx_unlock(chain->ctx);
      } else {
         image->d3d11.copy_done->Release();
      }
      image->d3d11.copy_done = NULL;
   }

   if (image->d3d11.copy_event) {
      CloseHandle(image->d3d11.copy_event);
      image->d3d11.copy_event = NULL;
   }

   if (image->sw.dc)
      DeleteDC(image->sw.dc);
   if(image->sw.bmp)
      DeleteObject(image->sw.bmp);
   wsi_destroy_image(&chain->base, &image->base);
}

static VkResult
wsi_win32_swapchain_destroy(struct wsi_swapchain *drv_chain,
                            const VkAllocationCallbacks *allocator)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *) drv_chain;

   /* MESA_VK_WSI_DEBUG=t450：整条链的分布在这里打最后一遍。这一行是这一轮运行
    * 的完整读数（n 等于这条链呈现过的帧数），每 600 帧那几次只是中途快照。放在
    * 销毁的最前面：后面的收尾会动交换链与即时上下文，先取完读数再动它们。 */
   if (chain->t450_frames != 0)
      wsi_win32_t450_emit(chain, "destroy");

   /* 持有独占时先退出全屏再放交换链（全屏状态下不得释放交换链）。只看
    * GetFullscreenState 的实际读数，不只依赖 fse_acquired：取得的两步之一失败
    * 时 DXGI 可能已经进了全屏而标志为假，反过来标志为真时 DXGI 也可能已经退出。
    * 查询本身失败时按“可能还在全屏”保守处理，退出一次（窗口状态下这一步返回
    * S_OK，没有副作用）。被接管的退休链没有 DXGI 交换链，按空跳过。 */
   mtx_lock(&chain->fse_mutex);
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW && chain->dxgi11 != NULL) {
      BOOL fullscreen = FALSE;
      const HRESULT fs_hr = chain->dxgi11->GetFullscreenState(&fullscreen, NULL);
      bool exit_fullscreen;

      if (FAILED(fs_hr)) {
         exit_fullscreen = true;
         wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_DESTROY_STATE_UNKNOWN, chain,
                           "GetFullscreenState", (int32_t)fs_hr,
                           "the state cannot be read, exiting full-screen to be "
                           "safe", VK_SUCCESS);
      } else {
         exit_fullscreen = fullscreen != FALSE;
      }

      if (exit_fullscreen) {
         const HRESULT hr =
            (HRESULT)chain->dxgi11->SetFullscreenState(FALSE, NULL);

         if (SUCCEEDED(hr)) {
            chain->fse_acquired = false;
         } else {
            /* 退不出全屏：保留标志，放掉与销毁的其它路径仍按“持有独占”处理 */
            wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_DESTROY_EXIT_FAIL, chain,
                              "SetFullscreenState(FALSE)", (int32_t)hr,
                              "the exit failed, DXGI may still be full-screen",
                              VK_SUCCESS);
         }
      } else {
         /* 已经不在全屏：标志与实际状态对齐 */
         chain->fse_acquired = false;
      }
   }
   mtx_unlock(&chain->fse_mutex);

   for (uint32_t i = 0; i < chain->base.image_count; i++)
      wsi_win32_image_finish(chain, allocator, &chain->images[i]);

   if (chain->chain_dc)
      ReleaseDC(chain->wnd, chain->chain_dc);

   /* surface 只在 wsi_swapchain_init 之前就设好的路径上有值；后面几条按空跳过，
    * 让 wsi_swapchain_init 没运行完时也能安全收尾 */
   if (chain->surface && chain->surface->current_swapchain == chain)
      chain->surface->current_swapchain = NULL;
   if (chain->surface && chain->surface->window_swapchain == chain)
      chain->surface->window_swapchain = NULL;

   if (chain->dxgi)
      chain->dxgi->Release();

   /* 放合成交换链时 DXGI 放掉后备缓冲，可能用到链的即时上下文 [推断] */
   if (chain->dxgi11) {
      wsi_win32_ctx_lock(chain->ctx);
      chain->dxgi11->Release();
      wsi_win32_ctx_unlock(chain->ctx);

      /* 窗口链释放之后在同一窗口再建一条之前必须强制销毁：先清掉即时
       * 上下文里对后备缓冲的直接与间接引用，再 Flush 推完延迟销毁。 */
      if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW &&
          chain->ctx != NULL && chain->ctx->context != NULL) {
         chain->ctx->context->ClearState();
         chain->ctx->context->Flush();
      }
   }

   /* 帧延迟等待对象的句柄由本链持有。规范保证销毁链时没有线程在等待入口里，
    * 所以这里不用等取者离开。 */
   if (chain->latency_event) {
      CloseHandle(chain->latency_event);
      chain->latency_event = NULL;
   }

   if (chain->base_inited)
      wsi_swapchain_finish(&chain->base);

   u_cnd_monotonic_destroy(&chain->acquire_cond);
   mtx_destroy(&chain->acquire_mutex);

   if (chain->pwait_inited) {
      u_cnd_monotonic_destroy(&chain->present_progress_cond);
      mtx_destroy(&chain->present_progress_mutex);
   }

   if (chain->fse_inited)
      mtx_destroy(&chain->fse_mutex);

   /* 销毁的最后一步放掉这条链那份即时上下文的引用 */
   wsi_win32_ctx_unref(chain->ctx);

   vk_free(allocator, chain);
   return VK_SUCCESS;
}

static struct wsi_image *
wsi_win32_get_wsi_image(struct wsi_swapchain *drv_chain,
                        uint32_t image_index)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *) drv_chain;

   return &chain->images[image_index].base;
}

static void
wsi_win32_set_image_idle(struct wsi_win32_swapchain *chain,
                         struct wsi_win32_image *image)
{
   if (!chain->dxgi)
      mtx_lock(&chain->acquire_mutex);

   image->state = WSI_IMAGE_IDLE;

   if (!chain->dxgi) {
      u_cnd_monotonic_broadcast(&chain->acquire_cond);
      mtx_unlock(&chain->acquire_mutex);
   }
}

static VkResult
wsi_win32_release_images(struct wsi_swapchain *drv_chain,
                         uint32_t count, const uint32_t *indices)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;

   if (chain->status == VK_ERROR_SURFACE_LOST_KHR)
      return chain->status;

   for (uint32_t i = 0; i < count; i++) {
      uint32_t index = indices[i];
      assert(index < chain->base.image_count);
      assert(chain->images[index].state == WSI_IMAGE_DRAWING);
      wsi_win32_set_image_idle(chain, &chain->images[index]);
   }

   return VK_SUCCESS;
}

static bool
wsi_win32_find_idle_image(struct wsi_win32_swapchain *chain,
                          uint32_t *out_image_index)
{
   for (uint32_t i = 0; i < chain->base.image_count; i++) {
      if (chain->images[i].state == WSI_IMAGE_IDLE) {
         *out_image_index = i;
         chain->images[i].state = WSI_IMAGE_DRAWING;
         return true;
      }
   }
   return false;
}

static VkResult
wsi_win32_acquire_idle_cpu_image_locked(struct wsi_win32_swapchain *chain,
                                        const VkAcquireNextImageInfoKHR *info,
                                        uint32_t *out_image_index)
{
   if (wsi_win32_find_idle_image(chain, out_image_index))
      return VK_SUCCESS;

   if (info->timeout == 0)
      return VK_NOT_READY;

   const uint64_t abs_timeout = os_time_get_absolute_timeout(info->timeout);
   struct timespec abs_timespec;
   timespec_from_nsec(&abs_timespec, abs_timeout);
   do {
      int ret = u_cnd_monotonic_timedwait(
         &chain->acquire_cond, &chain->acquire_mutex, &abs_timespec);
      if (ret == thrd_timedout)
         return VK_TIMEOUT;
      else if (ret != thrd_success)
         return VK_ERROR_OUT_OF_DATE_KHR;
   } while (!wsi_win32_find_idle_image(chain, out_image_index));

   return VK_SUCCESS;
}

static inline VkResult
wsi_win32_acquire_idle_cpu_image(struct wsi_win32_swapchain *chain,
                                 const VkAcquireNextImageInfoKHR *info,
                                 uint32_t *out_image_index)
{
   mtx_lock(&chain->acquire_mutex);
   VkResult result = wsi_win32_acquire_idle_cpu_image_locked(chain, info,
                                                             out_image_index);
   mtx_unlock(&chain->acquire_mutex);
   return result;
}

static VkResult
wsi_win32_acquire_next_image(struct wsi_swapchain *drv_chain,
                             const VkAcquireNextImageInfoKHR *info,
                             uint32_t *image_index)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;

   /* Bail early if the swapchain is broken */
   if (chain->status != VK_SUCCESS)
      return chain->status;

   /* acquire timeout has to be explicitly handled for sw wsi */
   if (!chain->dxgi) {
      /* 等空闲图像与等拷贝完成共用应用给的同一个截止时刻 */
      const uint64_t deadline =
         (uint64_t)os_time_get_absolute_timeout(info->timeout);
      VkResult result = wsi_win32_acquire_idle_cpu_image(chain, info, image_index);

      /* rk3588gpu-win：这张图像上一次的 GPU 拷贝可能还在读它，交给应用之前先
       * 等读完（没拷贝过的图像 copy_pending 为假，helper 自己跳过）。这条分支
       * 也覆盖 d3d11 硬件路径：它的 chain->dxgi 为空，走的是同一个取图像流程。
       * 等在这里而不是锁里：acquire_mutex 只保护状态，不让呈现线程跟着停。
       * 没等到时这张图像没有交给应用，放回空闲；超时按 Vulkan 的规定，timeout
       * 为 0 时返回 VK_NOT_READY。设备丢失同时记在链上。 */
      if (result == VK_SUCCESS) {
         struct wsi_win32_image *image = &chain->images[*image_index];

         /* 帧记录里的 copy_wait_us 就是这一段：开关关着时不取时刻，等到的那一
          * 刻也不多读一次时钟。 */
         const bool timed = (WSI_DEBUG & WSI_DEBUG_FRAMES) != 0;
         const uint64_t wait_start_ns = timed ? os_time_get_nano() : 0;

         result = wsi_win32_wait_copy_done(chain, image, deadline);
         if (timed)
            image->d3d11.copy_wait_us =
               (os_time_get_nano() - wait_start_ns) / 1000;

         if (result != VK_SUCCESS) {
            if (result == VK_TIMEOUT && info->timeout == 0)
               result = VK_NOT_READY;
            else if (result == VK_ERROR_DEVICE_LOST)
               chain->status = result;
            wsi_win32_set_image_idle(chain, image);
         }
      }

      return result;
   }

   if (wsi_win32_find_idle_image(chain, image_index))
      return VK_SUCCESS;

   assert(chain->dxgi);
   uint32_t index = chain->dxgi->GetCurrentBackBufferIndex();
   if (chain->images[index].state == WSI_IMAGE_DRAWING) {
      index = (index + 1) % chain->base.image_count;
      assert(chain->images[index].state == WSI_IMAGE_QUEUED);
   }
   if (chain->wsi->wsi->WaitForFences(chain->base.device, 1,
                                      &chain->base.fences[index],
                                      false, info->timeout) != VK_SUCCESS)
      return VK_TIMEOUT;

   *image_index = index;
   chain->images[index].state = WSI_IMAGE_DRAWING;
   return VK_SUCCESS;
}

static VkResult
wsi_win32_queue_present_dxgi(struct wsi_win32_swapchain *chain,
                             struct wsi_win32_image *image,
                             uint64_t present_id,
                             const VkPresentRegionKHR *damage)
{
   uint32_t rect_count = damage ? damage->rectangleCount : 0;
   STACK_ARRAY(RECT, rects, rect_count);

   for (uint32_t r = 0; r < rect_count; r++) {
      rects[r].left = damage->pRectangles[r].offset.x;
      rects[r].top = damage->pRectangles[r].offset.y;
      rects[r].right = damage->pRectangles[r].offset.x + damage->pRectangles[r].extent.width;
      rects[r].bottom = damage->pRectangles[r].offset.y + damage->pRectangles[r].extent.height;
   }

   DXGI_PRESENT_PARAMETERS params = {
      rect_count,
      rects,
   };

   image->state = WSI_IMAGE_QUEUED;
   /* 节奏与撕裂标志取链上按模式缓存的值：建链时按当时模式定下，逐帧换模式时
    * 只改节奏，撕裂能力跟着建链时的 ALLOW_TEARING 标志走。 */
   const struct wsi_win32_present_sync sync = chain->present.sync;
   const UINT sync_interval = (UINT)sync.sync_interval;
   const UINT present_flags = sync.allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;

   HRESULT hres = chain->dxgi->Present1(sync_interval, present_flags, &params);
   switch (hres) {
   case DXGI_ERROR_DEVICE_REMOVED: return VK_ERROR_DEVICE_LOST;
   case E_OUTOFMEMORY: return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   default:
      if (FAILED(hres))
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      break;
   }

   /* D3D12 队列路线的链也按帧统计完成等待（FRAME_STATS）。只有
    * 启用了呈现等待的链才做这一步，其余链交给 DXGI 的调用序列保持不变。 */
   if (chain->base.present_wait_enabled &&
       chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS) {
      UINT count = 0;
      int32_t count_hr = (int32_t)chain->dxgi->GetLastPresentCount(&count);
      /* 0 是“还没有成功的呈现”的取值，不能当键（理由同 d3d11 路径） */
      const bool count_ok = SUCCEEDED(count_hr) && count != 0;
      const uint64_t now = os_time_get_nano();

      mtx_lock(&chain->present_progress_mutex);
      const bool idle = wsi_win32_latency_outstanding(&chain->latency) == 0;

      wsi_win32_latency_present(&chain->latency);
      if (idle)
         chain->last_progress_ns = now;

      if (present_id != 0 && count_ok) {
         wsi_win32_pwait_ring_push(&chain->ring, present_id, (uint32_t)count,
                                   now);
         if (present_id > chain->last_pushed)
            chain->last_pushed = present_id;
      }

      u_cnd_monotonic_broadcast(&chain->present_progress_cond);
      mtx_unlock(&chain->present_progress_mutex);

      if (present_id != 0 && !count_ok)
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_STATS, chain,
                             "GetLastPresentCount", present_id, 0, 0, 0,
                             count_hr);
   }

   /* 退回软件路径时 wsi_win32_surface_unbind_dcomp 放掉了视觉，这里按空跳过 */
   if (chain->surface->visual && chain->surface->current_swapchain != chain) {
      chain->surface->visual->SetContent(chain->dxgi);
      chain->wsi->dxgi.dcomp->Commit();
      chain->surface->current_swapchain = chain;
   }

   /* Mark the other image idle */
   chain->status = VK_SUCCESS;
   return VK_SUCCESS;
}

static VkResult
wsi_win32_queue_present(struct wsi_swapchain *drv_chain,
                        uint32_t image_index,
                        uint64_t present_id,
                        const VkPresentRegionKHR *damage)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *) drv_chain;
   assert(image_index < chain->base.image_count);
   struct wsi_win32_image *image = &chain->images[image_index];

   assert(image->state == WSI_IMAGE_DRAWING);

   if (chain->dxgi)
      return wsi_win32_queue_present_dxgi(chain, image, present_id, damage);

   if (chain->dxgi11)
      return wsi_win32_queue_present_d3d11(chain, image, image_index,
                                           present_id);

   /* 被接管的退休窗口链：DXGI 交换链已移给新链，图像是导入的共享纹理、没有可
    * 拷的 CPU 位图，不能落到下面的软件路线。按链状态返回。 */
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
      wsi_win32_set_image_idle(chain, image);
      return chain->status != VK_SUCCESS ? chain->status :
         VK_ERROR_OUT_OF_DATE_KHR;
   }

   char *ptr = (char *)image->base.cpu_map;
   char *dptr = (char *)image->sw.ppvBits;

   /* 硬件呈现的建立让 wsi->sw 为 false，wsi_common.c 不再替软件路径等栅栏，
    * 所以这里补上同一个等待（见 wsi_common.c 的链等待）。wsi->sw 为
    * 真时公共层已经等过一次，这里不再等第二次。
    * 返回值丢弃：这个等待也丢弃返回值，软件路径不返回 DEVICE_LOST。 */
   if (!chain->wsi->wsi->sw)
      (void)chain->wsi->wsi->WaitForFences(chain->base.device, 1,
                                           &chain->base.fences[image_index], true,
                                           ~0ull);

   for (unsigned h = 0; h < chain->extent.height; h++) {
      memcpy(dptr, ptr, chain->extent.width * 4);
      dptr += image->sw.bmp_row_pitch;
      ptr += image->base.row_pitches[0];
   }
   SetLastError(ERROR_SUCCESS);
   if (!StretchBlt(chain->chain_dc, 0, 0, chain->extent.width, chain->extent.height, image->sw.dc, 0, 0, chain->extent.width, chain->extent.height, SRCCOPY)) {
      /* 错误码先取：后面的 IsWindow 会改写它。结果的判定在
       * wsi_win32_sw_present_result 里，纯函数，单测直接传入。 */
      const DWORD gdi_error = GetLastError();
      const bool window_exists = chain->wnd && IsWindow(chain->wnd);
      const struct wsi_win32_sw_present present =
         wsi_win32_sw_present_result(false, window_exists,
                                     chain->wsi->d3d11.session_id);

      wsi_win32_log_sw_blit_fail(chain, gdi_error, window_exists, &present);

      /* 丢弃的一帧不改链的状态：下一帧仍然可以取图像与呈现 */
      if (present.result != VK_SUCCESS)
         chain->status = present.result;
   }

   /* 软件路线的呈现返回即完成（IMMEDIATE）：presented 与 retired
    * 一起加一，未完成数保持 0。会话 0 丢帧（链状态仍为成功）同样推进：那一帧
    * 没有显示，但等待不得挂住。呈现失败时不推进。 */
   if (chain->base.present_wait_enabled && chain->status == VK_SUCCESS) {
      const uint64_t now = os_time_get_nano();

      mtx_lock(&chain->present_progress_mutex);
      wsi_win32_latency_present(&chain->latency);
      wsi_win32_latency_signal(&chain->latency);
      if (present_id > chain->completed)
         chain->completed = present_id;
      chain->last_progress_ns = now;
      u_cnd_monotonic_broadcast(&chain->present_progress_cond);
      mtx_unlock(&chain->present_progress_mutex);
   }

   wsi_win32_set_image_idle(chain, image);

   return chain->status;
}

static VkResult
wsi_win32_surface_create_swapchain_dxgi(
   wsi_win32_surface *surface,
   VkDevice device,
   struct wsi_win32 *wsi,
   const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain)
{
   IDXGIFactory4 *factory = wsi->dxgi.factory;
   ID3D12CommandQueue *queue =
      (ID3D12CommandQueue *)wsi->wsi->win32.get_d3d12_command_queue(device);

   DXGI_ALPHA_MODE alpha_mode;
   switch (create_info->compositeAlpha) {
   case VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_IGNORE;
      break;
   case VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_PREMULTIPLIED;
      break;
   case VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_STRAIGHT;
      break;
   default:
      alpha_mode = DXGI_ALPHA_MODE_UNSPECIFIED;
      break;
   }

   DXGI_SWAP_CHAIN_DESC1 desc = {
      create_info->imageExtent.width,
      create_info->imageExtent.height,
      DXGI_FORMAT_B8G8R8A8_UNORM,
      create_info->imageArrayLayers > 1,  // Stereo
      { 1 },                              // SampleDesc
      0,                                  // Usage (filled in below)
      create_info->minImageCount,
      DXGI_SCALING_STRETCH,
      DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
      alpha_mode,
      chain->base.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ?
         DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u
   };

   if (create_info->imageUsage &
       (VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))
      desc.BufferUsage |= DXGI_USAGE_SHADER_INPUT;

   if (create_info->imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      desc.BufferUsage |= DXGI_USAGE_RENDER_TARGET_OUTPUT;

   IDXGISwapChain1 *swapchain1;
   if (FAILED(factory->CreateSwapChainForComposition(queue, &desc, NULL, &swapchain1)) ||
       FAILED(swapchain1->QueryInterface(&chain->dxgi)))
      return VK_ERROR_INITIALIZATION_FAILED;

   swapchain1->Release();

   if (wsi_win32_surface_bind_dcomp(surface, wsi, chain, chain->dxgi) != S_OK)
      return VK_ERROR_INITIALIZATION_FAILED;

   return VK_SUCCESS;
}

/* 建一条交换链。d3d11 为真时走硬件呈现：合成交换链、DComp 目标、每张图像是导入
 * 的共享纹理；为假时就是软件路径（GPU 拷回主机可见缓冲，StretchBlt 画到
 * 窗口 DC）。steps 只在 d3d11 时写，记录各步的返回码供选路与退回日志用。
 * color_row 是格式表的行号（-1 表示 dozen 的 DXGI 路线，没有查表），记在链上供
 * 建链的格式、色彩空间设置与每帧的元数据转交取用。失败时把失败的那一步写进
 * *failed_step，调用方拒绝非 8 位格式时用它写出原因。 */
static VkResult
wsi_win32_create_chain(
   wsi_win32_surface *surface,
   VkDevice device,
   struct wsi_device *wsi_device,
   const VkSwapchainCreateInfoKHR *create_info,
   const VkAllocationCallbacks *allocator,
   bool d3d11,
   int32_t color_row,
   enum wsi_win32_fse_chain fse_kind,
   HMONITOR fse_monitor,
   struct wsi_win32_swapchain *fse_old,
   bool fse_takeover,
   struct wsi_win32_present_steps *steps,
   const char **failed_step,
   struct wsi_swapchain **swapchain_out)
{
   struct wsi_win32 *wsi =
      (struct wsi_win32 *) wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   const unsigned num_images = create_info->minImageCount;
   struct wsi_win32_swapchain *chain;
   size_t size = sizeof(*chain) + num_images * sizeof(chain->images[0]);

   chain = (wsi_win32_swapchain *)vk_zalloc(allocator, size,
                     8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (chain == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   chain->color_row = color_row;
   chain->fse_kind = fse_kind;
   chain->fse_monitor = fse_monitor;

   int ret = mtx_init(&chain->acquire_mutex, mtx_plain);
   if (ret != thrd_success) {
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = u_cnd_monotonic_init(&chain->acquire_cond);
   if (ret != thrd_success) {
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = mtx_init(&chain->present_progress_mutex, mtx_plain);
   if (ret != thrd_success) {
      u_cnd_monotonic_destroy(&chain->acquire_cond);
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = u_cnd_monotonic_init(&chain->present_progress_cond);
   if (ret != thrd_success) {
      mtx_destroy(&chain->present_progress_mutex);
      u_cnd_monotonic_destroy(&chain->acquire_cond);
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = mtx_init(&chain->fse_mutex, mtx_plain);
   if (ret != thrd_success) {
      u_cnd_monotonic_destroy(&chain->present_progress_cond);
      mtx_destroy(&chain->present_progress_mutex);
      u_cnd_monotonic_destroy(&chain->acquire_cond);
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   chain->fse_inited = true;

   chain->pwait_inited = true;
   /* 默认软件路线：呈现返回即完成。硬件两条路线在下面定下来源。 */
   chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_IMMEDIATE;
   chain->latency.n = 1;
   wsi_win32_pwait_ring_init(&chain->ring);

   /* 这条链的即时上下文：设备级那一份（选路退回软件路径时为空），销毁的最后
    * 一步放掉这份引用。全屏独占的窗口链换用自己私有的那一份，在下面建。 */
   if (fse_kind != WSI_WIN32_FSE_CHAIN_WINDOW)
      chain->ctx = wsi_win32_ctx_ref(wsi->d3d11.ctx);

   /* 呈现等待的判定与 wsi_swapchain_init 里设的 present_wait_enabled 相同，但
    * 合成交换链在 wsi_swapchain_init 之前就要建（图像按交换链的后备缓冲建），
    * 所以这里先算一遍；建完 init 之后两者相等。合成交换链一帧完成的来源按它定，
    * 限流与否不看它（见 wsi_win32_comp_pacing_for）。 */
   VK_FROM_HANDLE(vk_device, vk_dev, device);
   const bool present_wait =
      vk_dev->enabled_features.presentWait ||
      (create_info->flags & VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR);

   /* 硬件呈现的两步先做：合成交换链与 DComp 目标。任一步失败就不必再建图像，
    * 直接交出这条半成品，由调用方退回软件路径重建。 */
   if (d3d11) {
      chain->hw_steps = steps;
      chain->wsi = wsi;
      chain->surface = surface;

      if (fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
         /* 窗口链直接画到窗口上，没有 DComp 视觉；表面上残留的视觉先解绑，避免
          * 视觉的内容盖住窗口链（F7）。 */
         if (surface->visual != NULL)
            wsi_win32_surface_unbind_dcomp(surface, wsi);

         steps->composition_swapchain = wsi_win32_create_window_swapchain(
            wsi, create_info, chain, fse_old, fse_takeover, failed_step);
      } else {
         steps->composition_swapchain =
            wsi_win32_create_composition_swapchain(wsi, create_info, chain,
                                                   present_wait, failed_step);
         if (steps->composition_swapchain == S_OK) {
            steps->dcomp_target = wsi_win32_surface_bind_dcomp(
               surface, wsi, chain, (IUnknown *)chain->dxgi11);
            if (steps->dcomp_target != S_OK)
               *failed_step = "binding the composition swapchain to the window";
         }
      }

      if (steps->composition_swapchain != S_OK ||
          steps->dcomp_target != S_OK) {
         /* 退回软件路径前先解除窗口绑定，再按最少的那几样放手 */
         wsi_win32_surface_unbind_dcomp(surface, wsi);
         wsi_win32_swapchain_destroy(&chain->base, allocator);

         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   struct wsi_dxgi_image_params dxgi_image_params = {
      { WSI_IMAGE_TYPE_DXGI },
   };
   /* D3D11 路线没有中间图像，STORAGE 用途直接落在导入的共享纹理上（见
    * wsi_win32_dxgi_storage_blit）；只有 dozen 的 DXGI 路线为它配 blit */
   dxgi_image_params.storage_image =
      wsi_win32_dxgi_storage_blit(d3d11, create_info->imageUsage);

   struct wsi_cpu_image_params cpu_image_params = {
      { WSI_IMAGE_TYPE_CPU },
   };

   bool supports_dxgi = wsi->dxgi.factory &&
                        wsi->dxgi.dcomp &&
                        wsi->wsi->win32.get_d3d12_command_queue;
   struct wsi_base_image_params *image_params;
   if (d3d11) {
      image_params = &dxgi_image_params.base;
   } else {
      image_params = supports_dxgi ?
         &dxgi_image_params.base : &cpu_image_params.base;

      /* dozen 的 DXGI 路线也按帧统计完成等待（present_wait_enabled 为假时
       * queue_present_dxgi 不取统计，调用序列保持不变） */
      if (image_params->image_type == WSI_IMAGE_TYPE_DXGI)
         chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;
   }

   VkResult result = wsi_swapchain_init(wsi_device, &chain->base, device,
                                        create_info, image_params,
                                        allocator);
   if (result != VK_SUCCESS) {
      /* wsi_swapchain_init 失败时自己收过尾（base_inited 仍为假）：这里放掉
       * dxgi11、解除窗口绑定，与图像建立失败走同一份清理，再由调用方按软件
       * 路径重建这条链。 */
      if (d3d11)
         *failed_step = "creating the swapchain images";
      wsi_win32_surface_unbind_dcomp(surface, wsi);
      wsi_win32_swapchain_destroy(&chain->base, allocator);
      return result;
   }

   chain->base_inited = true;

   chain->base.destroy = wsi_win32_swapchain_destroy;
   chain->base.get_wsi_image = wsi_win32_get_wsi_image;
   chain->base.acquire_next_image = wsi_win32_acquire_next_image;
   chain->base.release_images = wsi_win32_release_images;
   chain->base.queue_present = wsi_win32_queue_present;
   chain->base.wait_for_present = wsi_win32_wait_for_present;
   chain->base.wait_for_present2 = wsi_win32_wait_for_present;
   chain->base.set_hdr_metadata = wsi_win32_set_hdr_metadata;
   chain->base.set_present_mode = wsi_win32_set_present_mode;
   chain->base.present_mode = wsi_swapchain_get_present_mode(wsi_device, create_info);
   chain->extent = create_info->imageExtent;

   /* 建链时算过的呈现等待判定与公共层设的必须一致：合成交换链一帧完成的来源
    * 按前者定，时间线信号量按后者建。 */
   assert(chain->base.present_wait_enabled == present_wait);

   chain->wsi = wsi;
   chain->status = VK_SUCCESS;

   chain->surface = surface;

   /* 这条链走不走硬件路线：D3D11 的两条链与 dozen 的 DXGI 路线都是，软件路线
    * 不是。这个判定要在下面的 goto 之前算好：C++ 跳过带初值的声明是 Microsoft
    * 扩展，编译器会为 goto 写出警告。 */
   const bool hardware_chain =
      d3d11 || image_params->image_type == WSI_IMAGE_TYPE_DXGI;

   if (d3d11) {
      /* 图像改成导入的共享纹理：线性布局、只认 D3D11_TEXTURE_BIT 的 NT 句柄，
       * 建内存改走 wsi_win32_create_d3d11_image_mem。不改 wsi_common.c 的
       * WSI_IMAGE_TYPE 表（定义在其它文件里），用 DXGI 类型
       * （不配 blit、不带 CPU 映）再覆盖这里的图像参数。 */
      struct wsi_image_info *info = &chain->base.image_info;

      /* 这里只换建内存的函数，不建 blit.image：公共层配了 blit 时
       * finish_create 会以空的 blit.image 为目标录拷贝命令 */
      assert(chain->base.blit.type == WSI_SWAPCHAIN_NO_BLIT);

      info->create.tiling = VK_IMAGE_TILING_LINEAR;
      info->ext_mem = (VkExternalMemoryImageCreateInfo) {
         VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
         NULL,
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      };
      __vk_append_struct(&info->create, &info->ext_mem);
      info->create_mem = wsi_win32_create_d3d11_image_mem;
   } else if (image_params->image_type == WSI_IMAGE_TYPE_DXGI) {
      result = wsi_win32_surface_create_swapchain_dxgi(surface, device, wsi, create_info, chain);
      if (result != VK_SUCCESS) {
         *failed_step = "CreateSwapChainForComposition on the D3D12 queue";
         goto fail;
      }
   }

   for (uint32_t image = 0; image < num_images; image++) {
      result = wsi_win32_image_init(device, chain,
                                    create_info, allocator,
                                    &chain->images[image]);
      if (result != VK_SUCCESS) {
         if (d3d11)
            *failed_step = "creating a swapchain image";
         goto fail;
      }

      chain->base.image_count++;
   }

   /* FIFO_LATEST_READY 只在硬件路线上呈现。呈现模式表按建链选路的同一条件报告
    * 它；硬件链建立失败退回软件路线时，这条链按 FIFO 呈现并写一行原因。 */
   if (!hardware_chain &&
       chain->base.present_mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR) {
      wsi_win32_log_latest_ready_software(chain);
      chain->base.present_mode = VK_PRESENT_MODE_FIFO_KHR;
   }

   /* 建链时定下交帧节奏与撕裂能力：DXGI 交换链的 ALLOW_TEARING 标志只能在建链
    * 时给，只有 dozen 的 D3D12 路线按 IMMEDIATE 打开它（见
    * wsi_win32_surface_create_swapchain_dxgi）；D3D11 的两条链（合成链与独占的
    * 窗口链）与软件路线都不带，所以换成 IMMEDIATE 时立刻交帧但不撕裂。 */
   chain->present = wsi_win32_present_state_init(
      chain->base.present_mode,
      chain->dxgi != NULL &&
         chain->base.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR);

   chain->hw_steps = NULL;

   /* 表面上记当前的窗口链：下一条窗口链按它判断接管或“窗口已被占用” */
   if (fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW)
      surface->window_swapchain = chain;

   *swapchain_out = &chain->base;

   return VK_SUCCESS;

fail:
   /* 退回软件路径（或直接把错误回给应用）前解除窗口的 DComp 绑定：视觉树还
    * 挂着这条链时软件路径的 GetDC 加 StretchBlt 画不到窗口上。 */
   wsi_win32_surface_unbind_dcomp(surface, wsi);
   wsi_win32_swapchain_destroy(&chain->base, allocator);
   return result;
}

static VkResult
wsi_win32_surface_create_swapchain(
   VkIcdSurfaceBase *icd_surface,
   VkDevice device,
   struct wsi_device *wsi_device,
   const VkSwapchainCreateInfoKHR *create_info,
   const VkAllocationCallbacks *allocator,
   struct wsi_swapchain **swapchain_out)
{
   wsi_win32_surface *surface = (wsi_win32_surface *)icd_surface;
   struct wsi_win32 *wsi =
      (struct wsi_win32 *) wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   assert(create_info->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);

   /* 格式与色彩空间必须是格式表里的一对：合成链与共享纹理的 DXGI 格式、色彩
    * 空间的设置、元数据的转交都按这一行做。dozen 的 DXGI 路线（驱动注册了
    * get_d3d12_command_queue）有自己的格式表，不查。vkCreateSwapchainKHR
    * 的错误码里没有 VK_ERROR_FORMAT_NOT_SUPPORTED，应用给了表外的一对时返回
    * VK_ERROR_INITIALIZATION_FAILED。 */
   int32_t color_row = -1;
   if (wsi->wsi->win32.get_d3d12_command_queue == NULL) {
      color_row = wsi_win32_color_find(create_info->imageFormat,
                                       create_info->imageColorSpace);
      if (color_row < 0) {
         wsi_win32_log_color_unknown(create_info);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   const char *failed_step = NULL;

   /* 设备级建立与选路：第一次建链时做，之后直接用结果。上下文结构分配失败时
    * 这次建链回内存不足，路线留到下次建链再定 */
   VkResult setup_result = wsi_win32_ensure_present(wsi);
   if (setup_result != VK_SUCCESS)
      return setup_result;

   /* 全屏独占的输入：fullScreenExclusive 与 Windows 显示器。缺 Win32Info 时按
    * 窗口所在的显示器处理（规范的 VU 要求应用提供，驱动不崩溃）。 */
   const VkSurfaceFullScreenExclusiveInfoEXT *fse_info =
      (const VkSurfaceFullScreenExclusiveInfoEXT *)vk_find_struct_const(
         create_info->pNext, SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT);
   const int32_t fse_value =
      fse_info != NULL ? (int32_t)fse_info->fullScreenExclusive : 0;
   const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info =
      (const VkSurfaceFullScreenExclusiveWin32InfoEXT *)vk_find_struct_const(
         create_info->pNext, SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT);
   HMONITOR fse_monitor = win32_info != NULL ? win32_info->hmonitor : NULL;

   if (fse_monitor == NULL)
      fse_monitor = MonitorFromWindow(surface->base.hwnd, MONITOR_DEFAULTTONEAREST);

   const bool hw_ok = wsi->d3d11.route.path == WSI_WIN32_PRESENT_D3D11;
   struct wsi_win32_fse_rect output_rect = { 0, 0, 0, 0 };
   bool output_found = false;

   if (fse_value == WSI_WIN32_FSE_APPLICATION_CONTROLLED && hw_ok &&
       fse_monitor != NULL)
      output_found = wsi_win32_fse_output_find(wsi, fse_monitor, NULL,
                                               &output_rect);

   const struct wsi_win32_fse_choice fse_choice = wsi_win32_fse_kind(
      fse_value, hw_ok, output_found, create_info->imageExtent, output_rect,
      win32_info != NULL && win32_info->hmonitor != NULL);

   if (fse_choice.kind == WSI_WIN32_FSE_CHAIN_FAILED) {
      /* 选链失败：四种条件各用一个计数键，行内写出对象与取值。无链可写时
       * window 取建链参数里的 hwnd。 */
      char detail[224];
      enum wsi_win32_fse_note note;
      const char *step;

      if (fse_monitor == NULL) {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_NO_MONITOR;
         step = "no monitor for the window";
      } else if (!hw_ok) {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_HW_ROUTE;
         step = "the hardware route is not available";
      } else if (!output_found) {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_NO_OUTPUT;
         step = "no output of this adapter is the monitor";
      } else {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_EXTENT;
         step = "the image extent differs from the monitor rectangle";
      }

      snprintf(detail, sizeof detail,
               "window %p, fullScreenExclusive %d, hw_ok %s, output_found %s, "
               "imageExtent %ux%u, output rect %dx%d, monitor %p",
               (void *)surface->base.hwnd, (int)fse_value,
               hw_ok ? "true" : "false", output_found ? "true" : "false",
               create_info->imageExtent.width, create_info->imageExtent.height,
               (int)(output_rect.right - output_rect.left),
               (int)(output_rect.bottom - output_rect.top),
               (void *)fse_monitor);

      wsi_win32_log_fse(note, NULL, step, 0, detail, fse_choice.result);
      return fse_choice.result;
   }

   struct wsi_win32_swapchain *fse_old = NULL;
   if (create_info->oldSwapchain != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(wsi_swapchain, old_swapchain, create_info->oldSwapchain);
      fse_old = (struct wsi_win32_swapchain *)old_swapchain;
   }

   bool fse_takeover = false;

   if (fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
      struct wsi_win32_swapchain *current = surface->window_swapchain;

      if (current != NULL && current->fse_retired) {
         surface->window_swapchain = NULL;
         current = NULL;
      }

      if (current != NULL) {
         if (fse_old == NULL) {
            wsi_win32_log_fse(
               WSI_WIN32_FSE_NOTE_NATIVE_IN_USE_NO_OLD, current,
               "oldSwapchain is VK_NULL_HANDLE", 0,
               "the window still has the window swapchain of this surface",
               VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
            return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
         }

         if (fse_old != current) {
            char detail[128];

            snprintf(detail, sizeof detail,
                     "oldSwapchain %p is not the window swapchain %p",
                     (void *)fse_old, (void *)current);

            wsi_win32_log_fse(
               WSI_WIN32_FSE_NOTE_NATIVE_IN_USE_OTHER_OLD, current,
               "oldSwapchain is not the window swapchain of this surface", 0,
               detail, VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
            return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
         }

         /* 旧链持有独占、两条都是窗口链且同一表面时接管（规范：旧链先放掉，
          * 新链自动取得）；否则让旧链退休，再建一条新的窗口链。 */
         if (fse_old->fse_acquired) {
            const struct wsi_win32_fse_handover handover =
               wsi_win32_fse_takeover(fse_old->fse_kind,
                                      fse_old->surface == surface,
                                      fse_choice.kind);
            fse_takeover = handover.take;
         }

         if (!fse_takeover) {
            wsi_win32_fse_retire_window_chain(current);
            surface->window_swapchain = NULL;
         }
      }
   } else {
      /* 合成链：表面上的窗口链先退出独占并放掉 DXGI 对象，再按现有做法绑定
       * DComp（F7：不先清掉视觉时画面属于视觉）。 */
      struct wsi_win32_swapchain *current = surface->window_swapchain;

      if (current != NULL) {
         if (!current->fse_retired)
            wsi_win32_fse_retire_window_chain(current);
         surface->window_swapchain = NULL;
      }
   }

   if (wsi->d3d11.route.path == WSI_WIN32_PRESENT_D3D11) {
      /* 累计设备级各步的返回码，硬件路径那几步由 wsi_win32_create_chain 填 */
      struct wsi_win32_present_steps steps = wsi->d3d11.steps;
      VkResult result = wsi_win32_create_chain(surface, device, wsi_device,
                                               create_info, allocator,
                                               true, color_row, fse_choice.kind,
                                               fse_monitor, fse_old,
                                               fse_takeover, &steps,
                                               &failed_step, swapchain_out);
      if (result == VK_SUCCESS) {
         if (fse_info != NULL) {
            wsi_win32_log_fse(
               fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW ?
                  WSI_WIN32_FSE_NOTE_CHAIN_WINDOW :
                  WSI_WIN32_FSE_NOTE_CHAIN_COMPOSITION,
               (struct wsi_win32_swapchain *)*swapchain_out,
               fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW ?
                  "CreateSwapChainForHwnd or a takeover" :
                  "CreateSwapChainForComposition",
               0, NULL, VK_SUCCESS);
         }
         return VK_SUCCESS;
      }

      /* 失败之后的去向（wsi_win32_hw_chain_fail_next）：主机内存不足原样交回，
       * 不是选路问题，不写退回行也不退回软件路线 */
      const enum wsi_win32_hw_fail_next next = wsi_win32_hw_chain_fail_next(
         result, fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW,
         color_row < 0 || wsi_win32_color_sw_ok(color_row));
      if (next == WSI_WIN32_HW_FAIL_RETURN_RESULT)
         return result;

      if (fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
         /* 独占链不退回软件路线：写失败的那一步与返回码，直接回给应用 */
         char detail[192];

         snprintf(detail, sizeof detail,
                  "window %p, imageExtent %ux%u, minImageCount %u, monitor %p",
                  (void *)surface->base.hwnd, create_info->imageExtent.width,
                  create_info->imageExtent.height,
                  create_info->minImageCount, (void *)fse_monitor);

         wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_BUILD_FAIL_CREATE, NULL,
                           failed_step != NULL ? failed_step :
                              "creating the window swapchain",
                           steps.composition_swapchain, detail, result);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      /* 硬件路径任一步失败：写一行原因，按软件路径重建这条链 */
      const struct wsi_win32_present_route route = wsi_win32_decide_present_route(
         wsi->wsi->sw, wsi->d3d11.session_id, wsi->d3d11.luid_valid,
         wsi->wsi->win32.import_image_memory_d3d11 != NULL, &steps);
      wsi_win32_log_route("swapchain", wsi->d3d11.session_id, &route);

      /* 非 8 位格式的硬件路线失败时不退回软件路线：软件路线按 32 位 8 位通道
       * 逐行拷贝，10 位与 FP16 的内容会变成错误的颜色。写格式、色彩空间、
       * 失败的那一步与返回码：那一步记在 steps 里时取它的返回码，否则取这次
       * 建链的返回码（图像建立失败时 steps 里没有它的位置）。 */
      if (next == WSI_WIN32_HW_FAIL_INIT_FAILED) {
         wsi_win32_log_color_hw_failed(
            create_info,
            failed_step != NULL ? failed_step :
               wsi_win32_present_reason_name(route.reason),
            route.step_result != 0 ? route.step_result : (int32_t)result);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   } else if (color_row >= 0 && !wsi_win32_color_sw_ok(color_row)) {
      /* 选路本身就是软件（会话 0、MESA_VK_WSI_DEBUG=sw 等）：同样不建 */
      wsi_win32_log_color_sw_reject(create_info, &wsi->d3d11.route,
                                    wsi->d3d11.session_id);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   return wsi_win32_create_chain(surface, device, wsi_device, create_info,
                                 allocator, false, color_row, fse_choice.kind,
                                 fse_monitor, fse_old, false, NULL,
                                 &failed_step, swapchain_out);
}

static IDXGIFactory4 *
dxgi_get_factory(bool debug)
{
   HMODULE dxgi_mod = LoadLibraryA("DXGI.DLL");
   if (!dxgi_mod) {
      return NULL;
   }

   typedef HRESULT(WINAPI *PFN_CREATE_DXGI_FACTORY2)(UINT flags, REFIID riid, void **ppFactory);
   PFN_CREATE_DXGI_FACTORY2 CreateDXGIFactory2;

   CreateDXGIFactory2 = (PFN_CREATE_DXGI_FACTORY2)GetProcAddress(dxgi_mod, "CreateDXGIFactory2");
   if (!CreateDXGIFactory2) {
      return NULL;
   }

   UINT flags = 0;
   if (debug)
      flags |= DXGI_CREATE_FACTORY_DEBUG;

   IDXGIFactory4 *factory;
   HRESULT hr = CreateDXGIFactory2(flags, IID_PPV_ARGS(&factory));
   if (FAILED(hr)) {
      return NULL;
   }

   return factory;
}

static IDCompositionDevice *
dcomp_get_device()
{
   HMODULE dcomp_mod = LoadLibraryA("DComp.DLL");
   if (!dcomp_mod) {
      return NULL;
   }

   typedef HRESULT (STDAPICALLTYPE *PFN_DCOMP_CREATE_DEVICE)(IDXGIDevice *, REFIID, void **);
   PFN_DCOMP_CREATE_DEVICE DCompositionCreateDevice;

   DCompositionCreateDevice = (PFN_DCOMP_CREATE_DEVICE)GetProcAddress(dcomp_mod, "DCompositionCreateDevice");
   if (!DCompositionCreateDevice) {
      return NULL;
   }

   IDCompositionDevice *device;
   HRESULT hr = DCompositionCreateDevice(NULL, IID_PPV_ARGS(&device));
   if (FAILED(hr)) {
      return NULL;
   }

   return device;
}

VkResult
wsi_win32_init_wsi(struct wsi_device *wsi_device,
                   const VkAllocationCallbacks *alloc,
                   VkPhysicalDevice physical_device)
{
   struct wsi_win32 *wsi;
   VkResult result;

   wsi = (wsi_win32 *)vk_zalloc(alloc, sizeof(*wsi), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!wsi) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   wsi->physical_device = physical_device;
   wsi->alloc = alloc;
   wsi->wsi = wsi_device;

   /* rk3588gpu-win：硬件呈现的设备级建立与选路推迟到第一次建链
    * （wsi_win32_ensure_present），这里只备好那把锁。会话 0、WARP、任一步失败
    * 都靠选路退回软件路径，WSI 初始化不因此失败。 */
   if (mtx_init(&wsi->present_mutex, mtx_plain) != thrd_success) {
      vk_free(alloc, wsi);
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   if (mtx_init(&wsi->color_mutex, mtx_plain) != thrd_success) {
      mtx_destroy(&wsi->present_mutex);
      vk_free(alloc, wsi);
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   wsi->base.get_support = wsi_win32_surface_get_support;
   wsi->base.get_capabilities2 = wsi_win32_surface_get_capabilities2;
   wsi->base.get_formats = wsi_win32_surface_get_formats;
   wsi->base.get_formats2 = wsi_win32_surface_get_formats2;
   wsi->base.get_present_modes = wsi_win32_surface_get_present_modes;
   wsi->base.get_present_rectangles = wsi_win32_surface_get_present_rectangles;
   wsi->base.create_swapchain = wsi_win32_surface_create_swapchain;

   wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32] = &wsi->base;

   return VK_SUCCESS;

fail:
   wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32] = NULL;

   return result;
}

void
wsi_win32_finish_wsi(struct wsi_device *wsi_device,
                  const VkAllocationCallbacks *alloc)
{
   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];
   if (!wsi)
      return;

   if (wsi->dxgi.factory)
      wsi->dxgi.factory->Release();
   if (wsi->dxgi.dcomp)
      wsi->dxgi.dcomp->Release();
   /* 格式查询用的工厂：没有查询过格式时为空 */
   if (wsi->color_factory)
      wsi->color_factory->Release();

   /* 硬件呈现的即时上下文：每条链的交换链与纹理都已放开，这里放掉 wsi 自己那
    * 一份引用；没有链时它就是最后一份，归零时一并放设备与上下文 */
   wsi_win32_ctx_unref(wsi->d3d11.ctx);
   wsi->d3d11.ctx = NULL;

   mtx_destroy(&wsi->color_mutex);
   mtx_destroy(&wsi->present_mutex);
   vk_free(alloc, wsi);
}

/* rk3588gpu-win：拆出去的自有文件（wsi_win32_*.cpp）要调的三个上游 static 函数的转接。
 * 上游函数照旧 static、一行不改；声明在 wsi_common_win32_private.h。 */
IDXGIFactory4 *
wsi_win32_shim_dxgi_get_factory(bool debug)
{
   return dxgi_get_factory(debug);
}

IDCompositionDevice *
wsi_win32_shim_dcomp_get_device(void)
{
   return dcomp_get_device();
}

void
wsi_win32_shim_set_image_idle(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image)
{
   wsi_win32_set_image_idle(chain, image);
}
