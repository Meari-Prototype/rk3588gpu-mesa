/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 图像实际使用的采样数。
 *
 * 硬件的帧缓冲描述符按固定的采样模式渲染，v10 只有 1、4、8、16 倍四种模式，
 * 没有 2 倍（见 src/panfrost/genxml/v10.xml 的 Sample Pattern 枚举与
 * src/panfrost/lib/pan_desc.h 的 pan_sample_pattern）。设备因此不报 2 倍
 * （panvk_get_sample_counts），应用按规范不应创建 2 倍的图像。
 *
 * 一致性测试的 binding_model.unused_invalid_descriptor.write.invalid.* 不查
 * 设备报的采样数，直接创建 2 倍的图像并对它调用 vkCmdClearColorImage
 * [参考: external/vulkancts/modules/vulkan/binding_model/
 * vktBindingUnusedInvalidDescriptorTests.cpp:177-215、:515]。清除按图像的采样数
 * 建帧缓冲，2 倍没有采样模式，带断言的构建里进程在 pan_sample_pattern 终止。
 *
 * 处理：创建图像时，设备对这个格式不报的采样数向上取到设备报的最近一个采样数，
 * 图像从此按取到的采样数分配、渲染与采样。多出来的采样点应用读不到；清除、
 * 拷贝与解析对全部采样点一起做，结果与应用请求的采样数一致。判定写成纯函数，
 * 驱动与离线单测共用。
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_SAMPLE_COUNT_H
#define PANVK_SAMPLE_COUNT_H

#include <stdint.h>

#include "vulkan/vulkan_core.h"

/* requested 是应用请求的采样数（单独一位），supported 是设备对这个格式报的
 * 采样数集合。requested 在集合里时原样返回；不在时返回集合里比它大的最小一个；
 * 集合里没有更大的采样数时原样返回，由调用方按原有的路径处理。 */
static inline VkSampleCountFlagBits
panvk_image_storage_samples(VkSampleCountFlagBits requested,
                            VkSampleCountFlags supported)
{
   if ((uint32_t)requested & supported)
      return requested;

   for (uint32_t s = (uint32_t)requested << 1;
        s != 0 && s <= (uint32_t)VK_SAMPLE_COUNT_64_BIT; s <<= 1) {
      if (s & supported)
         return (VkSampleCountFlagBits)s;
   }

   return requested;
}

#endif /* PANVK_SAMPLE_COUNT_H */
