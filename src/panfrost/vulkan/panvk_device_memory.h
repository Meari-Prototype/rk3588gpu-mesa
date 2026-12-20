/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_DEVICE_MEMORY_H
#define PANVK_DEVICE_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

#include "vk_device_memory.h"

#include "util/simple_mtx.h"

#include "panvk_ext_mem_win32.h"
#include "panvk_keyed_mutex.h"

struct panvk_priv_bo;

struct panvk_device_memory {
   struct vk_device_memory vk;
   struct pan_kmod_bo *bo;
   struct {
      uint64_t dev;
      void *host;
   } addr;

   /* 视频单元用的 32 位地址（panvk_video_device.c 的 map32/unmap32）。第一次被
    * 要时把整个 BO 映射一次：va 是映射起点、bytes 是映射时的字节数、mapped 表示
    * 已经映射。锁只保护这三项与内核的映射、解映射两步，不持设备锁；多个线程同时
    * 要同一块内存的地址时在这里串行化，只映射一次。
    *
    * 零值就是未映射、未加锁的状态（SIMPLE_MTX_INITIALIZER 的取值），因此经 D3D12
    * 内部接口（panvk_d3d12_memory.c）建出的内存对象同样不必另做初始化。 */
   struct {
      simple_mtx_t lock;
      uint64_t va;
      uint64_t bytes;
      bool mapped;
   } video;

   /* 按 Win32 句柄导入的分配记下来的来源、表面描述与键控互斥句柄。不是导入的
    * 内存时 valid 为 false。用法见 panvk_ext_mem_win32.h。 */
   struct panvk_ext_mem_win32_import win32_import;

   /* VK_KHR_win32_keyed_mutex 的持有状态：是否已被某个提交取得、取得时的
    * FenceValue。旧式栅栏没有 CPU 映射，读不到同步对象的当前值，状态必须
    * 跨提交保留（见 panvk_keyed_mutex.h）。 */
   struct panvk_keyed_mutex_state keyed_mutex;

   /* 按 Win32 句柄导出的分配。handle_type 为建时 VkExportMemoryAllocateInfo 选的
    * 那一位（0 = 不是导出建的分配）。global_share 是 KMT 导出时内核给的全局共享
    * 句柄，不需要关；nt_handle 是由 D3DKMTShareObjects 得到的 NT 句柄：建时带
    * VkExportMemoryWin32HandleInfoKHR 的在 vkAllocateMemory 里共享，不带的在
    * 第一次 vkGetMemoryWin32HandleKHR 时共享；留在内存对象上，vkFreeMemory 时关。
    * nt_inherit 记下建时 VkExportMemoryWin32HandleInfoKHR::pAttributes 的
    * bInheritHandle（没给结构或 pAttributes 为空时为 false），交给应用的每份
    * NT 句柄副本按它决定子进程能否继承。用法见 panvk_ext_mem_win32.h 的"导出：描述块的打包"。成员不叫 export：它是 C++ 的关键字，
    * 本头也被 C++ 单测（panvk_video_decode_test.cpp）包含。 */
   struct {
      uint32_t handle_type;
      uint32_t global_share;
      void *nt_handle;
      bool nt_inherit;
   } w32_export;

   struct {
      /* Don't use this pointer, it's only to have user memory dumped when
       * PANVK_DEBUG=dump. */
      void *host_mapping;
   } debug;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_device_memory, vk.base, VkDeviceMemory,
                               VK_OBJECT_TYPE_DEVICE_MEMORY)

/* 按 VkDeviceMemory 取导入记录与键控互斥状态。不是导入的内存也能取（记录的
 * valid 为 false）；调用方自己判 */
static inline const struct panvk_ext_mem_win32_import *
panvk_device_memory_win32_import(const struct panvk_device_memory *mem)
{
   return &mem->win32_import;
}

static inline struct panvk_keyed_mutex_state *
panvk_device_memory_keyed_mutex_state(struct panvk_device_memory *mem)
{
   return &mem->keyed_mutex;
}

#endif
