/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-ENUM

/*
 * 枚举物理设备与建逻辑设备共用的判定与常量：
 *   1. 一个适配器的物理设备初始化失败后，枚举是跳过它还是整次失败；
 *   2. kmod 提交层的返回值、建设备内部步骤的 VkResult 怎样换成返回给应用的
 *      VkResult；
 *   3. CSF 上每个队列的 tiler 堆的块大小与块数。
 * 只依赖标准头与 vulkan_core.h，主机单测直接包含本文件。
 */

#ifndef PANVK_DEVICE_INIT_H
#define PANVK_DEVICE_INIT_H

#include <errno.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* 枚举回调对一个适配器的处理 */
enum panvk_enum_adapter_action {
   /* 物理设备建成，挂进实例的链表，继续枚举 */
   PANVK_ENUM_ADAPTER_ADD,
   /* 这个适配器用不了（内核驱动没有运行、不是本驱动支持的 GPU），不挂，继续
    * 枚举其余适配器 */
   PANVK_ENUM_ADAPTER_SKIP,
   /* 主机内存不足：停止枚举，vkEnumeratePhysicalDevices 返回
    * VK_ERROR_OUT_OF_HOST_MEMORY */
   PANVK_ENUM_ADAPTER_ABORT_OOM,
};

/* 按物理设备初始化的结果决定枚举回调的处理。
 *
 * 主机内存不足不能当作"适配器用不了"跳过：跳过之后本驱动报 0 个物理设备并返回
 * VK_SUCCESS，加载器在所有驱动都没有设备时返回 VK_ERROR_INITIALIZATION_FAILED，
 * 应用得不到"内存不足、可以重试"的结论。其余错误仍然跳过：加载器把任一驱动的
 * 失败当成整次枚举失败，同机其它驱动的物理设备也会随之不可 */
static inline enum panvk_enum_adapter_action
panvk_enum_adapter_action(VkResult init_result)
{
   switch (init_result) {
   case VK_SUCCESS:
      return PANVK_ENUM_ADAPTER_ADD;
   case VK_ERROR_OUT_OF_HOST_MEMORY:
      return PANVK_ENUM_ADAPTER_ABORT_OOM;
   default:
      return PANVK_ENUM_ADAPTER_SKIP;
   }
}

/* kmod 提交层的返回值（pan_wddm_kmod.h 的约定：0、-ENODEV、-EACCES、-ENOMEM、
 * -1）换成建对象失败时返回给应用的 VkResult。建组、建 tiler 堆、提交初始化命令流
 * 都用这一张表，不各自改写。
 *
 * -ENOMEM 是内核驱动一侧分不出内存或内核对象的地址预留区，属于设备资源，返回
 * VK_ERROR_OUT_OF_DEVICE_MEMORY；主机分配失败不走这里，由 panvk_error 按 errno
 * 换成 VK_ERROR_OUT_OF_HOST_MEMORY。 */
static inline VkResult
panvk_kmod_ret_to_result(int ret)
{
   switch (ret) {
   case 0:
      return VK_SUCCESS;
   case -ENODEV:
      return VK_ERROR_DEVICE_LOST;
   case -ENOMEM:
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   default:
      return VK_ERROR_INITIALIZATION_FAILED;
   }
}

/* 建设备途中一个返回 VkResult 的内部步骤（发信号、等待初始化命令流）失败时
 * 返回给应用的 VkResult：内存不足与设备丢失原样返回；其余（VK_TIMEOUT、
 * VK_ERROR_UNKNOWN 等 vkCreateDevice 不应返回的码）换成
 * VK_ERROR_INITIALIZATION_FAILED。 */
static inline VkResult
panvk_create_step_result(VkResult step_result)
{
   switch (step_result) {
   case VK_SUCCESS:
   case VK_ERROR_OUT_OF_HOST_MEMORY:
   case VK_ERROR_OUT_OF_DEVICE_MEMORY:
   case VK_ERROR_DEVICE_LOST:
      return step_result;
   default:
      return VK_ERROR_INITIALIZATION_FAILED;
   }
}

/* CSF 上每个 GPU 队列一个 tiler 堆。
 *
 * 初始块在建堆时就由内核驱动分好并常驻，之后几何数据超出时由内核驱动逐块增长到
 * 块数上限，用过的块留在堆里复用，因此初始块数只决定第一次用到的那几块是建堆时
 * 分还是第一次渲染时分，不限制场景的几何量。
 *
 * Windows 上这些块的 GPU 地址取自内核驱动给每个进程的内核对象地址预留区
 * （256 MiB，大于等于 2 MiB 的对象按 2 MiB 对齐），同一进程的所有逻辑设备共用
 * 这一段。初始 5 块（10 MiB）时一个进程建到第 26 台逻辑设备预留区用尽，建堆失败
 * （开发板实测：一致性测试同时保有 34 台逻辑设备的用例在第 26 台失败）。初始 2 块
 * （4 MiB）时 34 台共占 136 MiB，余下的留给增长；不渲染的设备（只做计算、只查询
 * 能力）也不再各占 10 MiB 常驻内存。 */
#define PANVK_CSF_TILER_CHUNK_SIZE     (2u * 1024u * 1024u)
#define PANVK_CSF_TILER_INITIAL_CHUNKS 2u
#define PANVK_CSF_TILER_MAX_CHUNKS     64u

#endif
