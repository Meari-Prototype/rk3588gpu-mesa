/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_BUFFER_H
#define PANVK_BUFFER_H

#include <stdint.h>

/* PAN_WDDM 不在编译命令行上：这个头在 Windows 上按 _WIN32 定义它（pan_kmod.h
 * 同样引入）。下面的稀疏身份 BO 字段据此判断，因此要在它之后写。 */
#include "lib/kmod/pan_wddm_abi.h"

#include "vk_buffer.h"

#define PANVK_MAX_BUFFER_SIZE UINT32_MAX

struct panvk_priv_bo;
struct panvk_device_memory;
struct pan_kmod_bo;

struct panvk_buffer {
   struct vk_buffer vk;

#ifdef PAN_WDDM
   /* 稀疏缓冲的身份 BO：建立时向 VidMm 预留一段 GPU 地址，这块分配只承载身份
    * （没有任何内容），对象的 GPU 地址是该段的起点。销毁时 pan_kmod_bo_put 放掉
    * 它，段里的页表映射随之消失。非稀疏缓冲为 NULL。 */
   struct pan_kmod_bo *sparse_bo;
#endif

   /* 绑定内存时记下的内存对象与它在内存里的偏移（只在非稀疏的一支记；没有绑定时
    * 为 NULL 与 0）。视频单元读写的缓冲（编码的码流缓冲）要的是内存对象的 32 位
    * 视频地址：那是 VidMm 在 4 GiB 以下另分的映射，与 vk_buffer 的 device_address
    * 不是一回事（后者可能越过 4 GiB，也不在视频单元的地址空间里）。
    * 缓冲只持指针：不持有引用，也不负责释放；内存对象由应用分配与释放，解映射由
    * vkFreeMemory 一侧按内存对象做。 */
   struct panvk_device_memory *mem;
   uint64_t mem_offset;

   /* 建缓冲时 VkExternalMemoryBufferCreateInfo 给的句柄类型（没给为 0）。
    * vkGetBufferMemoryRequirements2 按它回答专用分配要求：运行时公共代码把缓冲
    * 换成建缓冲参数时不带这个结构 */
   uint32_t ext_mem_handle_types;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_buffer, vk.base, VkBuffer,
                               VK_OBJECT_TYPE_BUFFER)

static inline uint64_t
panvk_buffer_gpu_ptr(const struct panvk_buffer *buffer, uint64_t offset)
{
   if (!buffer->vk.device_address)
      return 0;

   return vk_buffer_address(&buffer->vk, offset);
}

static inline uint64_t
panvk_buffer_range(const struct panvk_buffer *buffer, uint64_t offset,
                   uint64_t range)
{
   if (!buffer->vk.device_address)
      return 0;

   return vk_buffer_range(&buffer->vk, offset, range);
}

#endif
