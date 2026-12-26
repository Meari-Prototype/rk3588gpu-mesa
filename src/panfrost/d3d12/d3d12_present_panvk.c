/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PRES-DXGI
 *
 * 后端表"呈现"一节的两项（d3d12_present_backend.h 的 struct d3d12_present_backend）。
 * display_adapter：多平面叠加要问的显示适配器，转给 kmod 的
 * pan_wddm_kmod_find_display_adapter。
 * cmd_blit_image：把前端的 blit 区域换成 VkImageBlit2，两端
 * 布局统一写 VK_IMAGE_LAYOUT_GENERAL，随后调 panvk_d3d12.h"呈现"一节的
 * panvk_d3d12_internal_cmd_blit_image，并把 VkResult 折算成 HRESULT。
 *
 * 区域按字段逐个对应：两端的子资源层、各自的矩形角点。区域个数与次序原样
 * 交，不合并、不拆分；区域数组放堆上，分配失败返回 E_OUTOFMEMORY。尺寸、格式
 * 与旋转的换算与拒绝在前端（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 的 Blt
 * 一节与 rk3588gpu-win/docs/d3d12/draw/texture-copy/），过滤方式按原值交，表外取值由 PanVK
 * 一侧写原因拒绝。
 *
 * 失败原因由 PanVK 一侧与这里写出，本文件只回答返回码。本文件与
 * d3d12_device_panvk.c 编在同一份静态库
 * （src/panfrost/d3d12/meson.build 的 libd3d12_panvk_dev），只给 D3D12 驱动
 * 用：Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include "lib/kmod/pan_wddm_kmod.h"
#include "panvk_physical_device.h"
#include "util/macros.h"

#include <stdlib.h>

/* 前端的 aspect 位与 Vulkan 的 VkImageAspectFlags 相等：blit 的子资源按 aspect
 * 一位交给分发表，不等时同一取值到 PanVK 一侧就是另一个面。 */
static_assert(D3D12_IMAGE_ASPECT_COLOR == VK_IMAGE_ASPECT_COLOR_BIT,
              "color aspect differs");
static_assert(D3D12_IMAGE_ASPECT_DEPTH == VK_IMAGE_ASPECT_DEPTH_BIT,
              "depth aspect differs");
static_assert(D3D12_IMAGE_ASPECT_STENCIL == VK_IMAGE_ASPECT_STENCIL_BIT,
              "stencil aspect differs");

/* 图像之间的 blit：区域个数为 0 或数组为空时不分配，空数组交下去由 PanVK
 * 一侧写原因拒绝；分配失败返回 E_OUTOFMEMORY。 */
HRESULT
d3d12_panvk_cmd_blit_image(struct d3d12_device *dev, void *cmdbuf,
                           void *src_image, void *dst_image,
                           uint32_t region_count,
                           const struct d3d12_present_image_blit *regions,
                           uint32_t filter)
{
   VkImageBlit2 *vulkan_regions = NULL;
   VkBlitImageInfo2 info;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (region_count > 0 && regions != NULL) {
      vulkan_regions = malloc(region_count * sizeof(*vulkan_regions));
      if (vulkan_regions == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u blit region(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, region_count);
         return E_OUTOFMEMORY;
      }

      for (uint32_t i = 0; i < region_count; i++) {
         vulkan_regions[i] = (VkImageBlit2){
            .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
            .srcSubresource = {.aspectMask = regions[i].src_aspects,
                               .mipLevel = regions[i].src_mip_level,
                               .baseArrayLayer =
                                  regions[i].src_base_array_layer,
                               .layerCount = regions[i].src_layer_count},
            .srcOffsets = {{.x = regions[i].src_rect[0][0],
                            .y = regions[i].src_rect[0][1],
                            .z = regions[i].src_rect[0][2]},
                           {.x = regions[i].src_rect[1][0],
                            .y = regions[i].src_rect[1][1],
                            .z = regions[i].src_rect[1][2]}},
            .dstSubresource = {.aspectMask = regions[i].dst_aspects,
                               .mipLevel = regions[i].dst_mip_level,
                               .baseArrayLayer =
                                  regions[i].dst_base_array_layer,
                               .layerCount = regions[i].dst_layer_count},
            .dstOffsets = {{.x = regions[i].dst_rect[0][0],
                            .y = regions[i].dst_rect[0][1],
                            .z = regions[i].dst_rect[0][2]},
                           {.x = regions[i].dst_rect[1][0],
                            .y = regions[i].dst_rect[1][1],
                            .z = regions[i].dst_rect[1][2]}},
         };
      }
   }

   info = (VkBlitImageInfo2){
      .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
      .srcImage = D3D12_PANVK_TO_VK(VkImage, src_image),
      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .dstImage = D3D12_PANVK_TO_VK(VkImage, dst_image),
      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .regionCount = region_count,
      .pRegions = vulkan_regions,
      .filter = (VkFilter)filter,
   };

   hr = d3d12_panvk_hr(
      panvk_d3d12_internal_cmd_blit_image(dev->logical_device, cmdbuf, &info));
   free(vulkan_regions);
   return hr;
}

/* 多平面叠加要问的显示适配器：kmod 的找显示适配器入口（与 D3D 用户态驱动同一个），
 * 枚举与识别的原因由 kmod 写出。不用设备的内核对象，dev 只作入口的统一参数。 */
HRESULT
d3d12_panvk_display_adapter(struct d3d12_device *dev, LUID *out_luid,
                            unsigned *out_num_sources)
{
   uint64_t luid = 0;
   unsigned num_sources = 0;

   (void)dev;
   if (pan_wddm_kmod_find_display_adapter(&luid, &num_sources) != 0)
      return E_FAIL;
   out_luid->LowPart = (DWORD)(luid & 0xffffffffu);
   out_luid->HighPart = (LONG)(uint32_t)(luid >> 32);
   *out_num_sources = num_sources;
   return S_OK;
}

/* 设备的内核设备（声明与用途见 d3d12_device.h）：建设备期间挂在
 * dev->kmod_device，交进内部物理设备之后归物理设备，从那里读回。PanVK 的物理设备
 * 结构只在 PanVK 一侧的文件里可见，本文件引入 panvk_physical_device.h（不定义
 * PAN_ARCH 也能包含：那一头只把按架构的原型包在 #ifdef PAN_ARCH 里）；视频的几份
 * 文件（d3d12_video_res_panvk.c、d3d12_video_queue_panvk.c、d3d12_video_enc_exec.c、
 * d3d12_vp_iep2.c）都经本入口取，不再各写一份。设备为空或两个指针都没有时返回
 * NULL。 */
struct pan_kmod_dev *
d3d12_panvk_kmod_device(struct d3d12_device *dev)
{
   if (dev == NULL)
      return NULL;
   if (dev->kmod_device != NULL)
      return dev->kmod_device;
   if (dev->physical_device == NULL)
      return NULL;
   return dev->physical_device->kmod.dev;
}
