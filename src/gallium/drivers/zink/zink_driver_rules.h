/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * zink 按驱动与平台的取舍里能单独测的纯函数（rk3588gpu-win）。只依赖 Vulkan 头，
 * 单测 zink_driver_rules_test.c 直接 include 本文件。
 * 文档：GL-ZINK-XLAT
 */

#ifndef ZINK_DRIVER_RULES_H
#define ZINK_DRIVER_RULES_H

#include <stdbool.h>

#include <vulkan/vulkan_core.h>

/*
 * zink 是否使用驱动的 VK_EXT_multisampled_render_to_single_sampled。
 *
 * 用的时候，init_ici 给每个单采样、非修饰符排布的图像都加
 * VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT，以便日后
 * GL_EXT_multisampled_render_to_texture 能把任何纹理当多采样附件。PanVK 给带这个
 * 标志的图像按每种支持的采样数（4、8、16）各建一份多采样图像，并把它们排进同一块
 * 内存：可渲染的 2048×2048 RGBA8 纹理因此要 464 MiB（16 + 64 + 128 + 256），是
 * 单采样的 29 倍。杀戮尖塔加载时 10 张这样的纹理占掉 4.6 GB，随后建描述符池失败，
 * zink 断言 "out of descriptor memory!"。
 *
 * 不用时，zink 自带的退路在真正用到多采样附件时才建临时多采样图像
 * （zink_context.c 里 has_msrtss 为假的分支），功能不变，内存只在用到时付出。
 * 驱动的扩展仍随设备启用（扩展表在这之前已定），只是 zink 不再给图像加标志、
 * 不再走这条路。
 */
static inline bool
zink_driver_uses_msrtss(VkDriverId driver_id)
{
   return driver_id != VK_DRIVER_ID_MESA_PANVK;
}

/*
 * kopper 建交换链用的 compositeAlpha。
 *
 * X11/Wayland 上 has_alpha 来自窗口视觉的 alpha 位（ARGB 视觉的窗口本来就按 alpha
 * 参与合成），表面支持预乘时用 PRE_MULTIPLIED。Windows 上普通 GL 窗口是不透明的：
 * 像素格式里的 alpha 位只决定后缓冲有没有 alpha 通道，DWM 合成时不看它。WGL 前端
 * 总是传 has_alpha = true（stw_st_fill_private_loader_data），而本项目的 Win32 WSI
 * 报支持 PRE_MULTIPLIED，并按它建 DXGI 合成链（DXGI_ALPHA_MODE_PREMULTIPLIED），
 * 后缓冲 alpha 不为 1 的地方就透出窗口后面的桌面：杀戮尖塔整个窗口半透明。
 * 所以 Win32 表面一律用 OPAQUE（DXGI_ALPHA_MODE_IGNORE），与原生 WGL 驱动一致。
 */
static inline VkCompositeAlphaFlagBitsKHR
zink_kopper_composite_alpha(bool is_win32, bool has_alpha, bool present_opaque,
                            VkCompositeAlphaFlagsKHR supported)
{
   if (is_win32 || !has_alpha || present_opaque ||
       !(supported & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR))
      return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
   return VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
}

#endif /* ZINK_DRIVER_RULES_H */
