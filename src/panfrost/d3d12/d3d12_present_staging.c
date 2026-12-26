/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Blt 呈现的中转资源（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/ 的
 * "Blt 呈现"）。
 *
 * 映射层（D3D9On12、D3D11On12）交来的窗口 Blt 呈现，源是应用的普通纹理：一般是
 * AFBC 或分块布局，内核也没有它的表面记录。内核的 Blt 类呈现由登记过的拷贝程序
 * 按线性内存读源，宽高、行距与格式取自分配的表面记录（资源级私有数据
 * RKG_SURF_PRIV）。因此 pfnPresent 先把源经 GPU 拷进本文件管的中转资源：线性、
 * 行距 256 字节对齐、带 RKG_SURF_PRIV 的二维纹理，再把它的分配交给运行时。
 *
 * 每条命令队列一张表，按（格式、宽、高）缓存至多 D3D12_PRESENT_STAGING_SLOTS 份
 * （D3D12 的 DDI 不给窗口句柄；D3D12TranslationLayer 按窗口缓存，同一条队列上可能
 * 有几条交换链交替呈现，例如 D3D9 的附加交换链与 D3D11 的多个窗口）。命中就复用；
 * 没有命中时建一份，表满时把最久没用的那一份换下。换下时记下队列的下一个提交点，
 * 之后每次取中转资源时按 0 超时查它是否完成，完成才释放；拆队列时后端已等到最后
 * 一个提交点，剩下的一并释放，等待超时（GPU 可能还在读）时留下不放。
 *
 * 这个点完成为什么说明内核已读完被换下那一份（ISS-D12-LAYR-ON12-T525 核过）：内核
 * 不按上下文串行，一次提交的各条子队列流各进各的环，内核写的 Blt 只是子队列 0
 * 环上的一个作业，"同一上下文的作业按序执行"并不成立。成立的是下面三条：
 *   - 下一个提交点就是这次 pfnPresent 所在列表的那次提交（同一条队列上的两次
 *     pfnPresent 不并发、列表录完由运行时紧接着交出，见下文的前提 [推断]）；
 *   - 带 Blt 呈现的列表置了三流模式（后端的 cmd_present_order），这次提交一定有
 *     子队列 0 的流，它在子队列 0 的环上排在被换下那一份最后一次的 Blt 之后；
 *   - 提交点的信号等齐这次提交的各条流：开硬件调度时信号发在组的最后一条硬件
 *     队列上，先等其余每条队列走到它最近一次提交的进度（pan_wddm_fence.c 的
 *     fence_hwq_signal_objects），子队列 0 的进度就是上一条里那条流的；各点的
 *     信号在同一条硬件队列上按序执行，后面的点完成说明前面的也完成了。
 * 三流模式之前，纯计算的呈现列表不出子队列 0 的流，信号不等子队列 0，提交点可能
 * 先于旧的 Blt 完成。前提不成立（呈现与它的列表提交之间插进一张不带呈现、不出
 * 子队列 0 流的列表）时同样可能提前，那时要改成等"换下之后第一次带呈现的提交"。
 *
 * 锁：设备的 present_kit_lock 只在读写表时持有。建与拆中转资源要经运行时的
 * pfnAllocateCb 与 pfnDeallocateCb，查提交点要经 PanVK 的等待，这几步都在锁外做：
 * 持锁调用运行时的回调会与运行时自己的锁互等。
 *
 * 换下的时机依赖一条前提：同一条队列上的两次 pfnPresent 不并发（运行时按队列
 * 依次调用呈现，前一次的命令列表与呈现都已交出之后才有下一次）[推断]。换下时读的
 * "下一个提交点"因此排在被换下那一份最后一次使用的命令列表与呈现之后。
 *
 * 对象的私有内存由本文件分配（运行时不知道中转资源）：堆与资源对象按
 * d3d12_heap_private_size 与 d3d12_resource_private_size 申请清零的内存，建法走
 * 驱动自己建的堆（d3d12_heap_create_runtime，运行时堆句柄为空，由 kmod 驻留）与
 * 可显示资源的纹理路线（d3d12_texture_create_at 带线性计划：建成后核行距）。
 *
 * 文档：D12-PRES-FLIP
 */

#include "d3d12_present.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_displayable.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"
#include "d3d12_present_backend.h"
#include "d3d12_present_rules.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"

/* 建立、换下与释放三种行：前 8 次逐条写，之后每 64 次写一行计数（应用换尺寸
 * 或几条交换链交替时会反复出现）。 */
#define STAGING_LOG_FIRST 8
#define STAGING_LOG_EVERY 64

/* 一份中转资源。last_use 是表内的使用时钟（越大越近）；retire_point 只在换下之后
 * 有意义：等这个提交点完成再释放。 */
struct d3d12_present_staging {
   struct d3d12_heap *heap;
   struct d3d12_resource *resource;
   unsigned format;
   unsigned width;
   unsigned height;
   uint64_t last_use;
   uint64_t retire_point;
   struct d3d12_present_staging *next;
};

/* 挂在队列上的一张表：在用的几份与换下待释放的链。 */
struct d3d12_present_stagings {
   struct d3d12_present_staging *slots[D3D12_PRESENT_STAGING_SLOTS];
   unsigned slot_count;
   struct d3d12_present_staging *retired;
   unsigned retired_count;
   uint64_t clock;
   /* 队列的上下文已登记拷贝模板（一条队列一个上下文，只登记一次）。 */
   bool registered;
};

/* 累计次数（全部队列合计），单测读，日志节奏也按它。 */
static volatile LONG staging_created;
static volatile LONG staging_destroyed;
static volatile LONG staging_retired;

static bool
staging_log_due(LONG n)
{
   return n <= STAGING_LOG_FIRST || n % STAGING_LOG_EVERY == 0;
}

static D3D12DDI_HDEVICE
staging_device_handle(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   return hDevice;
}

/* 拆一份：先拆资源（放图像），再拆堆（放分配），最后放私有内存。不持锁调用。 */
static void
staging_destroy(struct d3d12_device *dev, struct d3d12_present_staging *s)
{
   D3D12DDI_HDEVICE hDevice = staging_device_handle(dev);
   D3D12DDI_HRESOURCE hResource;
   D3D12DDI_HHEAP hHeap;
   LONG n;

   if (s == NULL)
      return;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = s->resource;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = s->heap;
   if (s->resource != NULL)
      d3d12_resource_destroy(hDevice, hResource);
   if (s->heap != NULL)
      d3d12_heap_destroy(hDevice, hHeap);
   n = InterlockedIncrement(&staging_destroyed);
   if (staging_log_due(n)) {
      d3d12_log("pfnPresent: blt staging %p released: format %u, %ux%u, retire "
                "point %llu (release #%ld)",
                (void *)s, s->format, s->width, s->height,
                (unsigned long long)s->retire_point, (long)n);
   }
   free(s->resource);
   free(s->heap);
   free(s);
}

/* 建一份：计划 → 查询图像大小 → 建堆（带 RKG_SURF_PRIV）→ 在偏移 0 建图像并核
 * 行距。失败时已建的部分按相反次序拆掉，回失败的 HRESULT。不持锁调用。 */
static HRESULT
staging_create(struct d3d12_device *dev, unsigned format, unsigned width,
               unsigned height, struct d3d12_present_staging **out)
{
   D3D12DDI_HDEVICE hDevice = staging_device_handle(dev);
   struct d3d12_present_staging_plan sp;
   struct d3d12_heap_alloc_extras extras;
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   struct d3d12_present_staging *s;
   D3D12DDI_HRTRESOURCE no_rt;
   D3D12DDI_HHEAP hHeap;
   HRESULT hr;
   LONG n;

   *out = NULL;
   sp = d3d12_present_staging_plan(format, width, height);
   if (!sp.plan.displayable) {
      D3D12_LOG_ONCE("blt staging plan",
                     "pfnPresent: blt staging rejected: %s=%llu (%s), format "
                     "%u, %ux%u, the present is not prepared, return 0x%08x",
                     sp.plan.error.field != NULL ? sp.plan.error.field
                                                 : "resource",
                     sp.plan.error.value,
                     sp.plan.error.reason != NULL ? sp.plan.error.reason
                                                  : "not a staging format",
                     format, width, height, (unsigned)sp.plan.error.hr);
      return sp.plan.error.hr != S_OK ? sp.plan.error.hr : E_INVALIDARG;
   }
   if (dev->backend == NULL || dev->backend->image_query == NULL) {
      D3D12_LOG_ONCE("blt staging no image query",
                     "pfnPresent: this build has no image query backend, the "
                     "blt staging of format %u, %ux%u is not created, return "
                     "E_FAIL (0x80004005)",
                     format, width, height);
      return E_FAIL;
   }

   /* 查询图像大小在建分配之前：分配大小取它与计划最小大小中的大者。 */
   d3d12_displayable_image_params(&sp.plan, &sp.resource_desc, &params);
   hr = dev->backend->image_query(dev, &params, &info);
   if (FAILED(hr) || info.size == 0 || info.layout != D3D12_IMAGE_LAYOUT_LINEAR) {
      D3D12_LOG_ONCE("blt staging query",
                     "pfnPresent: blt staging: the backend answered HRESULT "
                     "0x%08x, size=%llu, layout=0x%x for format %u, %ux%u, "
                     "pitch=%u (a linear image is asked), no allocation was "
                     "made, return 0x%08x",
                     (unsigned)hr, (unsigned long long)info.size, info.layout,
                     format, width, height, sp.plan.pitch,
                     (unsigned)(FAILED(hr) ? hr : E_FAIL));
      return FAILED(hr) ? hr : E_FAIL;
   }

   s = calloc(1, sizeof(*s));
   if (s != NULL) {
      s->heap = calloc(1, d3d12_heap_private_size());
      s->resource = calloc(1, d3d12_resource_private_size());
   }
   if (s == NULL || s->heap == NULL || s->resource == NULL) {
      D3D12_LOG_ONCE("blt staging host memory",
                     "pfnPresent: blt staging: allocating the heap and resource "
                     "objects (%u + %u bytes) failed, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned)d3d12_heap_private_size(),
                     (unsigned)d3d12_resource_private_size());
      if (s != NULL) {
         free(s->resource);
         free(s->heap);
         free(s);
      }
      return E_OUTOFMEMORY;
   }
   s->format = format;
   s->width = width;
   s->height = height;

   /* 资源级私有数据只有 56 字节的表面描述：中转资源不共享，不带共享描述块。 */
   memset(&extras, 0, sizeof(extras));
   extras.resource_private_data = &sp.plan.surface;
   extras.resource_private_data_size = (unsigned)sizeof(sp.plan.surface);
   extras.priv_flags = sp.plan.priv_flags;
   extras.allocation_primary = 0;
   extras.vidpn_source_id = 0;
   extras.min_size = info.size > sp.plan.size ? info.size : sp.plan.size;

   memset(&no_rt, 0, sizeof(no_rt));
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = s->heap;
   hr = d3d12_heap_create_runtime(hDevice, hHeap, no_rt, &sp.heap_desc,
                                  &extras);
   if (FAILED(hr)) {
      /* E_OUTOFMEMORY 等原因由堆模块写出；这里补一行中转资源的对象。 */
      D3D12_LOG_ONCE("blt staging heap",
                     "pfnPresent: blt staging: the heap for format %u, %ux%u "
                     "(%llu bytes) was not created (HRESULT 0x%08x), the "
                     "present is not prepared",
                     format, width, height,
                     (unsigned long long)extras.min_size, (unsigned)hr);
      free(s->resource);
      free(s->heap);
      free(s);
      return hr;
   }

   hr = d3d12_texture_create_at(dev, s->heap, &sp.resource_desc, true, 0,
                                s->resource, &sp.plan);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("blt staging texture",
                     "pfnPresent: blt staging: the linear image for format %u, "
                     "%ux%u was not created (HRESULT 0x%08x), the present is "
                     "not prepared",
                     format, width, height, (unsigned)hr);
      d3d12_heap_destroy(hDevice, hHeap);
      free(s->resource);
      free(s->heap);
      free(s);
      return hr;
   }

   n = InterlockedIncrement(&staging_created);
   if (staging_log_due(n)) {
      d3d12_log("pfnPresent: blt staging %p created: format %u, %ux%u, "
                "pitch=%u, size=%llu, hAllocation=0x%08x, resource %p "
                "(creation #%ld)",
                (void *)s, format, width, height, sp.plan.pitch,
                (unsigned long long)extras.min_size,
                (unsigned)d3d12_heap_allocation(s->heap), (void *)s->resource,
                (long)n);
   }
   *out = s;
   return S_OK;
}

/* 逐份查换下链上的提交点：完成（或设备已移除）的拆掉，其余接成新链交回。不持锁
 * 调用：链已从表上摘下，只有本线程能看到。 */
static struct d3d12_present_staging *
staging_reap(struct d3d12_device *dev, struct d3d12_queue *queue,
             struct d3d12_present_staging *list, unsigned *out_kept)
{
   struct d3d12_present_staging *kept = NULL;

   *out_kept = 0;
   while (list != NULL) {
      struct d3d12_present_staging *s = list;
      HRESULT done = S_FALSE;

      list = s->next;
      if (dev->backend != NULL && dev->backend->queue_point_done != NULL)
         done = dev->backend->queue_point_done(
            dev, d3d12_queue_backend_queue(queue), s->retire_point);
      if (d3d12_present_staging_releasable(done)) {
         staging_destroy(dev, s);
         continue;
      }
      if (FAILED(done)) {
         D3D12_LOG_ONCE("blt staging point",
                        "pfnPresent: blt staging %p: reading completion point "
                        "%llu of queue %p failed (HRESULT 0x%08x), the staging "
                        "is kept until the queue is destroyed",
                        (void *)s, (unsigned long long)s->retire_point,
                        (void *)queue, (unsigned)done);
      }
      s->next = kept;
      kept = s;
      (*out_kept)++;
   }
   return kept;
}

/* 队列槽上的表，没有时建。调用方持 present_kit_lock。 */
static struct d3d12_present_stagings *
staging_set(struct d3d12_queue *queue)
{
   void **slot = d3d12_queue_present_staging_slot(queue);
   struct d3d12_present_stagings *set;

   if (slot == NULL)
      return NULL;
   set = (struct d3d12_present_stagings *)*slot;
   if (set == NULL) {
      set = calloc(1, sizeof(*set));
      if (set == NULL) {
         D3D12_LOG_ONCE("blt staging set",
                        "pfnPresent: blt staging: allocating %u bytes for "
                        "queue %p failed, return E_OUTOFMEMORY (0x8007000e)",
                        (unsigned)sizeof(*set), (void *)queue);
         return NULL;
      }
      *slot = set;
   }
   return set;
}

HRESULT
d3d12_present_blt_register(struct d3d12_device *dev, struct d3d12_queue *queue)
{
   struct d3d12_present_stagings *set;
   bool registered;
   uint32_t nt = 0;
   HRESULT hr;

   if (dev == NULL || d3d12_queue_present_staging_slot(queue) == NULL) {
      D3D12_LOG_ONCE("blt register queue",
                     "pfnPresent: blt present: device %p, queue %p is not a "
                     "created queue, the copy program is not registered, "
                     "return E_FAIL (0x80004005)",
                     (void *)dev, (void *)queue);
      return E_FAIL;
   }
   AcquireSRWLockExclusive(&dev->present_kit_lock);
   set = staging_set(queue);
   registered = set != NULL && set->registered;
   ReleaseSRWLockExclusive(&dev->present_kit_lock);
   if (set == NULL)
      return E_OUTOFMEMORY;
   if (registered)
      return S_OK;

   if (dev->backend == NULL || dev->backend->present->present_blt_register == NULL) {
      D3D12_LOG_ONCE("blt register backend",
                     "pfnPresent: this build has no present_blt_register "
                     "backend: the kernel runs a blt present only on a context "
                     "with a registered copy program (Escape 0xC41), queue %p, "
                     "return E_FAIL (0x80004005)",
                     (void *)queue);
      return E_FAIL;
   }
   /* 登记在锁外：要建拷贝程序（申请 BO）与发 Escape，都经运行时的回调。 */
   hr = dev->backend->present->present_blt_register(
      dev, d3d12_queue_backend_queue(queue), &nt);
   if (FAILED(hr)) {
      /* 拷贝程序建不成（nt 为 0，原因由后端写出）或内核拒绝登记：内核会以
       * STATUS_NOT_SUPPORTED 拒这一帧，下一帧再试；原因只写第一次。 */
      D3D12_LOG_ONCE("blt register failed",
                     "pfnPresent: blt present: the copy program is not "
                     "registered with the context of queue %p (escape 0xc41 "
                     "status 0x%08x, HRESULT 0x%08x%s): the kernel refuses a "
                     "blt present on a context without a registration "
                     "(STATUS_NOT_SUPPORTED), this frame is handed over and "
                     "dropped by the kernel, the device is kept",
                     (void *)queue, (unsigned)nt, (unsigned)hr,
                     nt == 0 ? ", the copy program was not built" : "");
      return hr;
   }
   AcquireSRWLockExclusive(&dev->present_kit_lock);
   set->registered = true;
   ReleaseSRWLockExclusive(&dev->present_kit_lock);
   d3d12_log("pfnPresent: blt present: queue %p: the copy program is "
             "registered with its context",
             (void *)queue);
   return S_OK;
}

/* 表里与（格式、宽、高）相同的那一份；没有时返回 NULL。调用方持锁。 */
static struct d3d12_present_staging *
staging_find(struct d3d12_present_stagings *set, unsigned format,
             unsigned width, unsigned height)
{
   unsigned i;

   for (i = 0; i < set->slot_count; i++) {
      struct d3d12_present_staging *s = set->slots[i];

      if (d3d12_present_staging_reusable(s->format, s->width, s->height,
                                         format, width, height))
         return s;
   }
   return NULL;
}

HRESULT
d3d12_present_staging_acquire(struct d3d12_device *dev,
                              struct d3d12_queue *queue, unsigned format,
                              unsigned width, unsigned height,
                              struct d3d12_resource **out)
{
   void **slot = d3d12_queue_present_staging_slot(queue);
   struct d3d12_present_stagings *set;
   struct d3d12_present_staging *hit, *fresh = NULL, *old = NULL;
   struct d3d12_present_staging *retired, *kept;
   unsigned kept_count = 0;
   HRESULT hr = S_OK;
   LONG n;

   *out = NULL;
   if (dev == NULL || slot == NULL) {
      D3D12_LOG_ONCE("blt staging queue",
                     "pfnPresent: blt staging: device %p, queue %p (%s): no "
                     "staging can be attached, return E_FAIL (0x80004005)",
                     (void *)dev, (void *)queue,
                     slot == NULL ? "not a created queue" : "created");
      return E_FAIL;
   }

   /* 查表并摘下换下链（锁内只动指针）。 */
   AcquireSRWLockExclusive(&dev->present_kit_lock);
   set = staging_set(queue);
   if (set == NULL) {
      ReleaseSRWLockExclusive(&dev->present_kit_lock);
      return E_OUTOFMEMORY;
   }
   hit = staging_find(set, format, width, height);
   if (hit != NULL) {
      hit->last_use = ++set->clock;
      *out = hit->resource;
   }
   retired = set->retired;
   set->retired = NULL;
   set->retired_count = 0;
   ReleaseSRWLockExclusive(&dev->present_kit_lock);

   /* 锁外：释放提交点已完成的旧资源；没有命中时建一份。 */
   kept = staging_reap(dev, queue, retired, &kept_count);
   if (hit == NULL)
      hr = staging_create(dev, format, width, height, &fresh);

   AcquireSRWLockExclusive(&dev->present_kit_lock);
   while (kept != NULL) {
      struct d3d12_present_staging *s = kept;

      kept = s->next;
      s->next = set->retired;
      set->retired = s;
   }
   set->retired_count += kept_count;
   if (fresh != NULL) {
      if (set->slot_count < D3D12_PRESENT_STAGING_SLOTS) {
         set->slots[set->slot_count++] = fresh;
      } else {
         unsigned i, lru = 0;

         for (i = 1; i < set->slot_count; i++) {
            if (set->slots[i]->last_use < set->slots[lru]->last_use)
               lru = i;
         }
         /* 换下最久没用的一份：下一个提交点是这次呈现所在列表的提交，它的
          * 子队列 0 流排在这一份最后一次的 Blt 之后（文件头"这个点完成为什么
          * 说明内核已读完"）。 */
         old = set->slots[lru];
         old->retire_point = d3d12_queue_last_point(queue) + 1;
         old->next = set->retired;
         set->retired = old;
         set->retired_count++;
         set->slots[lru] = fresh;
      }
      fresh->last_use = ++set->clock;
      *out = fresh->resource;
   }
   ReleaseSRWLockExclusive(&dev->present_kit_lock);

   if (old != NULL) {
      n = InterlockedIncrement(&staging_retired);
      if (staging_log_due(n)) {
         d3d12_log("pfnPresent: blt staging %p retired: format %u, %ux%u "
                   "(least recently used of %u) -> format %u, %ux%u, "
                   "released after point %llu of queue %p (retirement #%ld)",
                   (void *)old, old->format, old->width, old->height,
                   D3D12_PRESENT_STAGING_SLOTS, format, width, height,
                   (unsigned long long)old->retire_point, (void *)queue,
                   (long)n);
      }
   }
   return hit != NULL || fresh != NULL ? S_OK : hr;
}

void
d3d12_present_staging_release_queue(struct d3d12_device *dev,
                                    struct d3d12_queue *queue,
                                    bool gpu_may_read)
{
   void **slot = d3d12_queue_present_staging_slot(queue);
   struct d3d12_present_stagings *set;
   unsigned i, count;

   if (dev == NULL || slot == NULL)
      return;
   AcquireSRWLockExclusive(&dev->present_kit_lock);
   set = (struct d3d12_present_stagings *)*slot;
   *slot = NULL;
   ReleaseSRWLockExclusive(&dev->present_kit_lock);
   if (set == NULL)
      return;

   count = set->slot_count + set->retired_count;
   if (gpu_may_read) {
      /* 拆队列等最后一个提交点超时：GPU 可能仍在读这些资源，释放之后那段显存会
       * 被别的分配复用。留下不放（随进程退出回收），写一行对象与个数。 */
      if (count != 0) {
         D3D12_LOG_ONCE("blt staging kept",
                        "pfnDestroyCommandQueue: queue %p: waiting for the last "
                        "submission point timed out, the GPU may still read "
                        "its %u blt staging resource(s) (%u in use, %u "
                        "retired), they are not released",
                        (void *)queue, count, set->slot_count,
                        set->retired_count);
      }
      free(set);
      return;
   }
   while (set->retired != NULL) {
      struct d3d12_present_staging *s = set->retired;

      set->retired = s->next;
      staging_destroy(dev, s);
   }
   for (i = 0; i < set->slot_count; i++)
      staging_destroy(dev, set->slots[i]);
   free(set);
}

void
d3d12_present_staging_counts_for_test(const struct d3d12_queue *queue,
                                      struct d3d12_present_staging_counts *out)
{
   void **slot = d3d12_queue_present_staging_slot((struct d3d12_queue *)queue);
   const struct d3d12_present_stagings *set =
      slot != NULL ? (const struct d3d12_present_stagings *)*slot : NULL;

   out->created = (unsigned)staging_created;
   out->destroyed = (unsigned)staging_destroyed;
   out->retired = set != NULL ? set->retired_count : 0;
   out->in_use = set != NULL ? set->slot_count : 0;
}
