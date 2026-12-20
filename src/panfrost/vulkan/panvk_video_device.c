/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_device.c --
 *     设备级视频对象与任意 VkDeviceMemory 的 32 位视频地址。
 *
 *     视频单元只认 4 GiB 以下的地址。一块内存第一次被视频一侧要地址时，经内核
 *     （pan_wddm_kmod_video_core_map32）把整个 BO 映射成 VidMm 在 32 位范围里自选
 *     起点的一块独立地址，此后这块内存的地址 = 映射起点加内存对象里的偏移。映射
 *     按内存对象一份，记在 panvk_device_memory 的 video 三项里，懒建、失败不缓存、
 *     第一次失败写一行原因（与 D3D12 的堆同一做法）。
 *
 *     映射要一条分页队列与它的同步对象：设备上按需建一块视频命令缓冲
 *     （pan_wddm_kmod_video_cmdbuf_create，本对象的 cmdbuf 一项），只为映射的这一步，
 *     不用于提交。拆设备时它在队列拆完之后、关 kmod 设备之前释放，因为命令缓冲要
 *     用 kmod 设备。
 *
 *     解映射只在 vkFreeMemory 里调，而且在释放 BO 之前：视频作业按这段地址访问分配，
 *     BO 放掉之后地址不再归它。前提由 Vulkan 规范保证——应用不得释放仍被提交使用的
 *     内存，因此调用时视频单元已不再访问这一段、CPU 也已等到最后一个作业（kmod 的
 *     pan_wddm_kmod_video_unmap 说明）。设备已丢失时仍然解映射（视频单元已停）；
 *     内核侧"有等不到的在途作业"的判定由 pan_wddm_kmod_video_unmap 自己做，本文件
 *     不另判。
 *
 *     内核入口经 panvk_video_device_ops 调用：默认是 kmod 的真入口，主机单测换成
 *     假入口，映射流程只编一份。
 */

/* 本文件要看 panvk_video.h 里设备级视频对象的定义（命令缓冲句柄与日志回调结构），
 * 在包含任何头之前打开实现段的开关。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_log.h"

#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_video.h"

/* 默认的调用表：kmod 的视频一层与单步入口。 */
static const struct panvk_video_device_ops panvk_video_device_kmod_ops = {
   .cmdbuf_create = pan_wddm_kmod_video_cmdbuf_create,
   .cmdbuf_destroy = pan_wddm_kmod_video_cmdbuf_destroy,
   .map32 = pan_wddm_kmod_video_core_map32,
   .unmap = pan_wddm_kmod_video_unmap,
};

/* 这一类原因在该设备上是不是第一次出现。第一次写全文，此后只计数。 */
static bool
panvk_video_device_first_failure(struct panvk_video_device *video,
                                 enum panvk_video_device_reason reason)
{
   return p_atomic_inc_return(&video->fail_counts[reason]) == 1;
}

/* kmod 视频一层的日志回调：text 已含结尾换行，去掉再交给 mesa 的日志，避免多一个
 * 空行。 */
static void
panvk_video_device_log_line(void *ctx, const char *text)
{
   (void)ctx;

   size_t n = strlen(text);

   if (n != 0 && text[n - 1] == '\n')
      n--;

   mesa_loge("panvk: video: %.*s", (int)n, text);
}

/* kmod 视频一层的限频回调：前 3 次写，此后每 100 次写一次（与 d3d10umd 的日志槽
 * 同一口径）。回非 0 表示这一次写。 */
static int
panvk_video_device_log_slot(void *ctx, unsigned *counter)
{
   (void)ctx;

   const unsigned n = (unsigned)p_atomic_inc_return(counter);

   return n <= 3 || (n % 100) == 0;
}

/* kmod 视频一层的设备丢失回调：ctx 是逻辑设备。同一个原因是否已经上报过由
 * vk_device_set_lost 自己判（设备已丢失时它直接返回错误码，不再写日志）。 */
static void
panvk_video_device_lost(void *ctx, uint64_t fence_value, uint32_t nt,
                        const char *reason)
{
   struct panvk_device *device = ctx;

   vk_device_set_lost(&device->vk,
                      "video device lost at fence value %" PRIu64
                      ", NT 0x%08x, reason: %s",
                      fence_value, nt, reason != NULL ? reason : "unknown");
}

VkResult
panvk_video_device_create(struct panvk_device *device, uint32_t ready_mask)
{
   const struct panvk_physical_device *physical_device =
      to_panvk_physical_device(device->vk.physical);

   /* 一个格式都没报出时不建：没有视频扩展的设备上这条路径为 NULL，普通程序的
    * 行为不变。 */
   if (panvk_video_reported_codecs(&physical_device->video, ready_mask) == 0)
      return VK_SUCCESS;

   struct panvk_video_device *video =
      vk_zalloc(&device->vk.alloc, sizeof(*video), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   if (video == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   video->device = device;
   video->kmod = device->kmod.dev;
   video->facts = physical_device->video;
   video->ops = &panvk_video_device_kmod_ops;
   simple_mtx_init(&video->cmdbuf.lock, mtx_plain);

   video->log.line = panvk_video_device_log_line;
   video->log.slot = panvk_video_device_log_slot;
   video->log.lost = panvk_video_device_lost;
   video->log.ctx = video;
   video->log.lost_ctx = device;

   device->video = video;

   return VK_SUCCESS;
}

/* 按需建命令缓冲并交出它的句柄。失败不缓存：下一次映射重新建。成功之后句柄的
 * 各项不再改变，因此可以在解锁之后读。 */
static const struct pan_wddm_kmod_video_cmdbuf *
panvk_video_device_get_cmdbuf(struct panvk_video_device *video)
{
   simple_mtx_lock(&video->cmdbuf.lock);

   if (!video->cmdbuf.created) {
      struct pan_wddm_kmod_video_cmdbuf built = { 0 };

      if (video->ops->cmdbuf_create(video->kmod, &built) != 0) {
         if (panvk_video_device_first_failure(
                video, PANVK_VIDEO_DEVICE_REASON_CMDBUF))
            mesa_loge("panvk: video map32: cannot create the video command buffer "
                      "for the paging queue (device %p, kmod device %p)",
                      (const void *)video->device, (const void *)video->kmod);
         simple_mtx_unlock(&video->cmdbuf.lock);
         return NULL;
      }

      video->cmdbuf.cmdbuf = built;
      video->cmdbuf.created = true;
   }

   const struct pan_wddm_kmod_video_cmdbuf *cmdbuf = &video->cmdbuf.cmdbuf;

   simple_mtx_unlock(&video->cmdbuf.lock);

   return cmdbuf;
}

uint64_t
panvk_video_memory_map32(struct panvk_device *device,
                         struct panvk_device_memory *mem, uint64_t offset)
{
   if (device == NULL || mem == NULL || mem->bo == NULL)
      return 0;

   struct panvk_video_device *video = device->video;

   if (video == NULL) {
      /* 没有视频对象的设备不会走到这里；走到时无法映射，第一次写一行原因后回 0。 */
      static uint32_t no_video_count;

      if (p_atomic_inc_return(&no_video_count) == 1)
         mesa_loge("panvk: video map32: device %p has no video device; the memory "
                   "object cannot get a 32-bit video address",
                   (const void *)device);
      return 0;
   }

   simple_mtx_lock(&mem->video.lock);

   if (!mem->video.mapped) {
      const uint64_t bytes = pan_kmod_bo_size(mem->bo);

      const struct pan_wddm_kmod_video_cmdbuf *cmdbuf =
         panvk_video_device_get_cmdbuf(video);

      if (cmdbuf == NULL) {
         simple_mtx_unlock(&mem->video.lock);
         return 0;
      }

      uint64_t va = 0;

      if (video->ops->map32(video->kmod, cmdbuf, mem->bo->handle, bytes,
                            &va) != 0) {
         if (panvk_video_device_first_failure(
                video, PANVK_VIDEO_DEVICE_REASON_MAP32))
            mesa_loge("panvk: video map32: allocation 0x%08x with %" PRIu64
                      " bytes failed to map below 4 GiB (device %p)",
                      mem->bo->handle, bytes, (const void *)device);
         simple_mtx_unlock(&mem->video.lock);
         return 0;
      }

      if (va == 0) {
         if (panvk_video_device_first_failure(
                video, PANVK_VIDEO_DEVICE_REASON_VA_ZERO))
            mesa_loge("panvk: video map32: allocation 0x%08x with %" PRIu64
                      " bytes mapped to video address 0 (device %p)",
                      mem->bo->handle, bytes, (const void *)device);
         simple_mtx_unlock(&mem->video.lock);
         return 0;
      }

      mem->video.va = va;
      mem->video.bytes = bytes;
      mem->video.mapped = true;
   }

   const uint64_t base = mem->video.va;
   const uint64_t address = base + offset;

   /* 视频单元只认 4 GiB 以下的地址。映射范围是整个 BO，应用的偏移加在映射起点
    * 上；越界时回失败并写出两边的值（映射本身留着，下一次用更小的偏移还能取）。 */
   if (address < base || address >= (1ull << 32)) {
      if (panvk_video_device_first_failure(
             video, PANVK_VIDEO_DEVICE_REASON_OFFSET_RANGE))
         mesa_loge("panvk: video map32: address 0x%" PRIx64
                   " plus offset 0x%" PRIx64 " reaches 0x%" PRIx64
                   ", past 4 GiB (device %p, allocation 0x%08x, %" PRIu64
                   " bytes)",
                   base, offset, address, (const void *)device,
                   mem->bo->handle, mem->video.bytes);
      simple_mtx_unlock(&mem->video.lock);
      return 0;
   }

   simple_mtx_unlock(&mem->video.lock);

   return address;
}

void
panvk_video_memory_unmap32(struct panvk_device *device,
                           struct panvk_device_memory *mem)
{
   if (device == NULL || mem == NULL || mem->bo == NULL)
      return;

   simple_mtx_lock(&mem->video.lock);

   if (!mem->video.mapped) {
      /* 没映射过的内存释放时不调内核。 */
      simple_mtx_unlock(&mem->video.lock);
      return;
   }

   struct panvk_video_device *video = device->video;

   if (video == NULL) {
      /* 内存对象都在视频对象之前释放（应用先释放内存再拆设备），正常路径不会
       * 走到这里。走到时没有内核设备可以解映射，写一行原因，字段留着以便排查。 */
      static uint32_t no_video_unmap_count;

      if (p_atomic_inc_return(&no_video_unmap_count) == 1)
         mesa_loge("panvk: video unmap32: device %p has no video device; video "
                   "address 0x%" PRIx64 " of allocation 0x%08x is not unmapped",
                   (const void *)device, mem->video.va, mem->bo->handle);
      simple_mtx_unlock(&mem->video.lock);
      return;
   }

   const uint64_t va = mem->video.va;
   const uint64_t bytes = mem->video.bytes;

   /* paging_queue 不用于解映射（内核的 Free 不经分页队列），与 D3D12 一样传 0。 */
   video->ops->unmap(video->kmod, va, bytes, 0);

   mem->video.va = 0;
   mem->video.bytes = 0;
   mem->video.mapped = false;

   simple_mtx_unlock(&mem->video.lock);
}

void
panvk_video_device_destroy(struct panvk_device *device)
{
   struct panvk_video_device *video = device->video;

   if (video == NULL)
      return;

   device->video = NULL;

   /* 命令缓冲在队列拆完之后、关 kmod 设备之前释放：它要用 kmod 设备，而 kmod
    * 设备在本函数返回之后才拆。 */
   if (video->cmdbuf.created) {
      video->ops->cmdbuf_destroy(video->kmod, &video->cmdbuf.cmdbuf);
      video->cmdbuf.created = false;
   }

   simple_mtx_destroy(&video->cmdbuf.lock);
   vk_free(&device->vk.alloc, video);
}
