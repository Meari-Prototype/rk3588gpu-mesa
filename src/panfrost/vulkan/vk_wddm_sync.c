/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * vk_wddm_sync.c：D3DKMT monitored fence（NoGPUAccess）上的 vk_sync 类型——时间线
 * 信号量用的时间线类型与 VkFence 用的栅栏类型。结构照 dozen 的 dzn_sync.c（每个
 * 回调对应一个 D3D12 栅栏操作，这里换成对应的 D3DKMT 同步对象操作）。
 *
 * 内核调用全部走 lib/kmod 的 monitored fence 原语（kmod/pan_wddm_fence.h，经传输表
 * 进内核）：结构填法、错误分类、日志串与超时换算在原语层，出处注释在
 * pan_wddm_fence.c。本文件只做 vk_sync 一侧：类型判定、二值换算
 * （vk_wddm_sync_resolve）、返回值映射（fence_st_to_vkresult）与 Windows 档的三个
 * Win32 句柄回调（导出参数、导出副本、导入替换载荷）。
 */
// 文档：VK-DEV-SYNC
#include "vk_wddm_sync.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>   /* snprintf：读数行的两行文本 */
#include <wchar.h>   /* wcslen：按名字导入时的对象名长度 */

#include "util/u_atomic.h"   /* p_atomic_*：视频队列的两个计数 */
#include "util/log.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/stack_array.h"
#include "vk_device.h"
#include "vk_sync_binary.h"

static VkResult
vk_wddm_sync_init(struct vk_device *device, struct vk_sync *sync, uint64_t initial_value);

#ifdef _WIN32
static VkResult
vk_wddm_fence_init(struct vk_device *device, struct vk_sync *sync, uint64_t initial_value);
#endif

static bool
vk_sync_type_is_wddm_sync(const struct vk_sync_type *type)
{
   return type->init == vk_wddm_sync_init;
}

#ifdef _WIN32
static bool
vk_sync_type_is_wddm_fence(const struct vk_sync_type *type)
{
   return type->init == vk_wddm_fence_init;
}
#endif

/* 两个 WDDM 类型的载荷都是 struct vk_wddm_sync（同一个结构、同一套导出状态），
 * 只有 vk_sync_type 的回调不同：时间线（信号量）与共享栅栏（VkFence 的
 * Win32 句柄）。finish、导出与导入这三段对两种类型是同一份代码，按 vk_sync
 * 指针取回载荷时两种类型都接受。 */
static struct vk_wddm_sync *
to_wddm_sync(struct vk_sync *sync)
{
   assert(vk_sync_type_is_wddm_sync(sync->type)
#ifdef _WIN32
          || vk_sync_type_is_wddm_fence(sync->type)
#endif
          );
   return container_of(sync, struct vk_wddm_sync, base);
}

/* 取类型工厂的 get_kmod_dev 回调（约定见 vk_wddm_sync.h）；init 记进
 * sync->kmod_dev，之后的原语调用都用存下的 dev（move 只用它建新 fence，
 * 不改两边的 kmod_dev——同一 vk_device） */
static struct pan_kmod_dev *
get_kmod_dev(struct vk_device *device, const struct vk_sync *sync)
{
   return container_of(sync->type, struct vk_wddm_sync_type, base)->get_kmod_dev(device);
}

/* 原语层返回值（pan_wddm_fence.h：0/-ENODEV/-ETIMEDOUT/-ENOMEM/-1；-1 的失败
 * 日志已在原语内打过）→ VkResult。原语按 NTSTATUS 分类：0xC00002B6
 * DEVICE_REMOVED → -ENODEV → DEVICE_LOST，STATUS_TIMEOUT → -ETIMEDOUT →
 * VK_TIMEOUT；等待事件无法创建的 -ENOMEM → OUT_OF_HOST_MEMORY（原语不写日志，
 * 这里也不写） */
static VkResult
fence_st_to_vkresult(int st)
{
   switch (st) {
   case 0:
      return VK_SUCCESS;
   case -ENODEV:
      return VK_ERROR_DEVICE_LOST;
   case -ETIMEDOUT:
      return VK_TIMEOUT;
   case -ENOMEM:
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   default:
      return VK_ERROR_UNKNOWN;
   }
}

/* 应用侧 CPU 等待的一片（毫秒）：每片之后核一次设备是否丢失。
 *
 * 应用给 UINT64_MAX（无限等）时这条等待是整条路径上唯一没有上限的等待点。视频队列
 * 等内部等待等满上限会置设备丢失（panvk_video_queue_wait_fence），但一次把整段时间
 * 交给原语时，已经进内核等的线程不会因为别处置了设备丢失而返回：原语的整段等待只在
 * 栅栏到点、读到 TDR 饱和值或 kmod 设备被移除时回来（pan_wddm_fence.c 的
 * fence_wait_event）。规范要求设备丢失时无限等待的命令在有限时间内返回
 * [参考: ext-src/vulkan-docs/chapters/devsandqueues.adoc:3449-3450、3496-3504]，
 * 所以这里按片等、片间核一次设备丢失，丢失即回 VK_ERROR_DEVICE_LOST。 */
#define VK_WDDM_WAIT_LOST_SLICE_MS 100

struct vk_wddm_sync_activity vk_wddm_sync_activity;

const char *
vk_wddm_wait_source_name(enum vk_wddm_wait_source source)
{
   switch (source) {
   case VK_WDDM_WAIT_SOURCE_FENCE:
      return "the application's VkFence wait";
   case VK_WDDM_WAIT_SOURCE_SEMAPHORE:
      return "the application's VkSemaphore wait";
   default:
      return "?";
   }
}

uint32_t
vk_wddm_wait_summary_text(char *buf, size_t size, uint32_t count, bool wait_any,
                          enum vk_wddm_wait_source source, uint64_t waited_ns)
{
   const int n = snprintf(
      buf, size, "still waiting after %llu ms for %u synchronization object(s) "
      "(%s, %s): no submission of this process moved them; the video queue "
      "took %u submission(s) and ran %u segment(s) so far",
      (unsigned long long)(waited_ns / 1000000ull), count,
      wait_any ? "any" : "all", vk_wddm_wait_source_name(source),
      p_atomic_read(&vk_wddm_sync_activity.video_submitted),
      p_atomic_read(&vk_wddm_sync_activity.video_run));

   return n > 0 && (size_t)n < size ? (uint32_t)n : 0;
}

uint32_t
vk_wddm_wait_object_text(char *buf, size_t size, uint32_t index,
                         const struct pan_wddm_fence *fence, uint64_t value)
{
   /* 现在值（C）与“已排进信号包的最大值”（H）两个数一起写：H 是用户态进内核之前记的账，
    * 失败不回滚，只说明“本进程曾把一个这么大的点交给内核”。C 是这条栅栏当前的真值，于是
    *   C <  V：那个值根本还没到（信号排上了没执行，或者没人排过）；
    *   C >= V：值已经到了，是这个等待入口自己没有回来。
    * 这两种在旧行里分不开（旧行只有 V 与 H，而板上 V == H 同时成立），卡在哪一层的判断
    * 因此没法下——视频解码卡死在应用侧等待上的那一轮就卡在这一格。
    *
    * 调用方可能给 NULL 对象（“没有对象”的读数行）：原语层的读函数只保证“句柄为空时回 0”，
    * 这里先避开解引用，不依赖它。 */
   const uint64_t now = fence != NULL ? pan_wddm_fence_read(fence) : 0;
   const int n = snprintf(
      buf, size, "object %u: waiting for value %llu (handle 0x%x); its current "
      "value is %llu and the highest value submitted to the kernel on it is "
      "%llu (0 = no signal was ever scheduled on it); %s",
      index, (unsigned long long)value,
      fence != NULL ? (unsigned)fence->handle : 0u,
      (unsigned long long)now,
      (unsigned long long)pan_wddm_fence_submitted_max(fence),
      now >= value ? "the value has arrived, so this wait entry itself did not "
                     "return"
                   : "the value has not arrived yet");

   return n > 0 && (size_t)n < size ? (uint32_t)n : 0;
}

const char *
vk_wddm_video_handed_name(uint32_t handed)
{
   switch (handed) {
   case VK_WDDM_VIDEO_HANDED_NO:
      return "it stopped in the driver before its packets reached the kernel";
   case VK_WDDM_VIDEO_HANDED_YES:
      return "its packets are scheduled on the main context";
   case VK_WDDM_VIDEO_HANDED_RAN:
      return "the worker ran that segment";
   case VK_WDDM_VIDEO_HANDED_FAILED:
      return "a step of it failed, the queue is lost";
   default:
      return "?";
   }
}

uint32_t
vk_wddm_wait_submit_text(char *buf, size_t size,
                         const struct vk_wddm_sync_video_submit *last)
{
   if (last == NULL || last->segment == 0)
      return 0;

   const int n = snprintf(
      buf, size, "the video queue's last submission is segment %u: the "
      "application waits %u value(s) (first: object 0x%x >= %llu) and signals "
      "%u value(s) (first: object 0x%x = %llu); %s",
      last->segment, last->wait_count, last->wait_handle,
      (unsigned long long)last->wait_value, last->signal_count,
      last->signal_handle, (unsigned long long)last->signal_value,
      vk_wddm_video_handed_name(last->handed));

   return n > 0 && (size_t)n < size ? (uint32_t)n : 0;
}

const struct pan_wddm_fence *
vk_wddm_sync_fence_of(const struct vk_sync *sync)
{
   /* 主机单测用的占位 vk_sync 没有类型（type 为 NULL），导出的时间线也可以不是本驱动
    * 的 WDDM 类型：两种都按"没有句柄"处理（读数里印 0），不在这里断言 */
   if (sync == NULL || sync->type == NULL)
      return NULL;

   if (!vk_sync_type_is_wddm_sync(sync->type)
#ifdef _WIN32
       && !vk_sync_type_is_wddm_fence(sync->type)
#endif
       )
      return NULL;

   return &to_wddm_sync((struct vk_sync *)(void *)sync)->fence;
}

/* 取快照（读数行用）：各项按原子读取值，取到的几项可能来自相邻的两次提交（写的那一侧
 * 是视频队列的提交线程与工作线程，在队列自己的互斥量里成组写），行文因此可能旧一步，
 * 但不会把"有没有人排过这个值"说反——段号只增，handed 只前进。 */
static void
vk_wddm_video_last_snapshot(struct vk_wddm_sync_video_submit *copy)
{
   copy->segment = p_atomic_read(&vk_wddm_sync_activity.video_last.segment);
   copy->wait_count =
      p_atomic_read(&vk_wddm_sync_activity.video_last.wait_count);
   copy->signal_count =
      p_atomic_read(&vk_wddm_sync_activity.video_last.signal_count);
   copy->wait_handle =
      p_atomic_read(&vk_wddm_sync_activity.video_last.wait_handle);
   copy->wait_value = p_atomic_read(&vk_wddm_sync_activity.video_last.wait_value);
   copy->signal_handle =
      p_atomic_read(&vk_wddm_sync_activity.video_last.signal_handle);
   copy->signal_value =
      p_atomic_read(&vk_wddm_sync_activity.video_last.signal_value);
   copy->handed = p_atomic_read(&vk_wddm_sync_activity.video_last.handed);
}

/* CPU 等：按 VK_WDDM_WAIT_LOST_SLICE_MS 分片调用原语，片间核设备丢失。
 * abs_timeout_ns 为 0（只查一次）时照旧一次调用；为 OS_TIMEOUT_INFINITE 时每片之后
 * 只看设备丢失；有限时每片的截止时刻不越过应用的截止时刻，到点回 VK_TIMEOUT。 */
static VkResult
vk_wddm_wait_sliced(struct vk_device *device, struct pan_kmod_dev *kmod,
                    uint32_t count, const struct pan_wddm_fence *fences,
                    const uint64_t *values, bool wait_any,
                    enum vk_wddm_wait_source source, uint64_t abs_timeout_ns)
{
   const int64_t slice_ns = (int64_t)VK_WDDM_WAIT_LOST_SLICE_MS * 1000000ll;
   uint64_t start_ns = 0;
   uint64_t reported_ns = 0;

   for (;;) {
      int64_t slice_deadline;

      if (abs_timeout_ns == 0) {
         slice_deadline = 0;
      } else {
         slice_deadline = os_time_get_nano() + slice_ns;
         if (abs_timeout_ns != OS_TIMEOUT_INFINITE &&
             slice_deadline > (int64_t)abs_timeout_ns)
            slice_deadline = (int64_t)abs_timeout_ns;
      }

      const int st = pan_wddm_fence_wait_from_cpu(kmod, count, fences, values,
                                                  wait_any,
                                                  (uint64_t)slice_deadline);

      if (st != -ETIMEDOUT)
         return fence_st_to_vkresult(st);

      /* 只查一次（超时 0）与应用给的上限到了都按超时回，最后一次查询由调用方决定
       * 要不要再试；否则先核设备丢失（丢失时无限等必须回设备丢失），再等下一片 */
      if (abs_timeout_ns == 0)
         return VK_TIMEOUT;

      if (device != NULL && vk_device_is_lost_no_report(device))
         return VK_ERROR_DEVICE_LOST;

      if (abs_timeout_ns != OS_TIMEOUT_INFINITE &&
          os_time_get_nano() >= (int64_t)abs_timeout_ns)
         return VK_TIMEOUT;

      /* 等满 VK_WDDM_WAIT_REPORT_MS 写读数：一条摘要行加每个对象一行，再一条视频队列
       * 最后一次提交的快照。应用给 UINT64_MAX 时这条等待没有上限，卡住时这几行是用户态
       * 唯一能说出"在等哪一个对象的哪一个值、那个值有没有人排进过信号包、带了那个值的
       * 提交走到哪一步"的地方：已排进的最大值小于等的值时，是没有任何一次提交该发这个
       * 值（摘要行的两个视频队列计数说应用还提不提交）；不小于而栅栏没走到它时，是信号
       * 排上了却没被执行，读数要往内核一侧看；快照的段号与句柄把"那一笔提交带的是不是
       * 这个对象"对上。设备已丢失时不写：下一片复查直接回 VK_ERROR_DEVICE_LOST。 */
      {
         const uint64_t now = os_time_get_nano();

         if (start_ns == 0)
            start_ns = now;

         const uint64_t waited_ns = now - start_ns;

         if (vk_wddm_wait_report_due(waited_ns, reported_ns)) {
            char line[512];

            reported_ns = waited_ns;
            if (vk_wddm_wait_summary_text(line, sizeof line, count, wait_any,
                                          source, waited_ns) != 0)
               mesa_logi("vk_wddm_sync: %s", line);
            for (uint32_t i = 0; i < count; i++) {
               if (vk_wddm_wait_object_text(line, sizeof line, i, &fences[i],
                                            values[i]) != 0)
                  mesa_logi("vk_wddm_sync:   %s", line);
            }
            struct vk_wddm_sync_video_submit last;

            vk_wddm_video_last_snapshot(&last);
            if (vk_wddm_wait_submit_text(line, sizeof line, &last) != 0)
               mesa_logi("vk_wddm_sync:   %s", line);
         }
      }
   }
}

/* 建载荷：带 VK_SYNC_IS_SHAREABLE 的（带导出或导入句柄类型的时间线信号量）用可共享
 * 的建法（多 Shared 与 NtSecuritySharing 两位，见 pan_wddm_fence.h）；其余照旧走
 * pan_wddm_fence_create（建法逐字节不变，现有单测按它核对）。导出状态在这里清空——
 * vk_sync_create 分配的内存不归零，导出字段必须显式置初值 */
static VkResult
vk_wddm_sync_init(struct vk_device *device, struct vk_sync *sync, uint64_t initial_value)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   int st;

   s->kmod_dev = get_kmod_dev(device, sync);
   s->min_value = initial_value;
#ifdef _WIN32
   s->export_handle = NULL;
   s->export_inherit = false;
#endif
   if (sync->flags & VK_SYNC_IS_SHAREABLE)
      st = pan_wddm_fence_create_shared(s->kmod_dev, initial_value, &s->fence);
   else
      st = pan_wddm_fence_create(s->kmod_dev, initial_value, &s->fence);
   return fence_st_to_vkresult(st);
}

static void
vk_wddm_sync_finish(struct vk_device *device, struct vk_sync *sync)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   /* destroy 返回 NTSTATUS 原值：失败日志的措辞属于调用方（这里是对象清理
    * 场景；move 里另有一行） */
   int32_t nt = pan_wddm_fence_destroy(s->kmod_dev, &s->fence);

#ifdef _WIN32
   /* 导出的 NT 句柄：留下来的是本对象的那一份，交出去的是副本，应用自己关副本 */
   if (s->export_handle != NULL) {
      if (!CloseHandle((HANDLE)s->export_handle))
         mesa_loge("vk_wddm_sync finish: CloseHandle of the retained export handle "
                   "failed: handle=%p gle=%lu", s->export_handle,
                   (unsigned long)GetLastError());
      s->export_handle = NULL;
   }
#endif

   if (nt != 0) {
      static struct pan_wddm_fence_fail_site site;

      if (pan_wddm_fence_fail_first(&site, "D3DKMTDestroySynchronizationObject", nt))
         mesa_loge("D3DKMTDestroySynchronizationObject failed: nt=0x%08lX hSyncObject=0x%X",
                   (unsigned long)(uint32_t)nt, (unsigned)s->fence.handle);
   }
   /* destroy 已释放记账：清掉指针，再次 finish 时 destroy 只拿到 NULL */
   s->fence.handle = 0;
   s->fence.cpu_va = NULL;
   s->fence.queued_max = NULL;
}

static VkResult
vk_wddm_sync_signal(struct vk_device *device, struct vk_sync *sync, uint64_t value)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);

   if (!(sync->flags & VK_SYNC_IS_TIMELINE))
      value = 1;   /* 防御（dzn_sync.c 同款）；本类型恒 timeline，binary 走包装 */

   return fence_st_to_vkresult(
      pan_wddm_fence_signal_from_cpu(s->kmod_dev, &s->fence, value));
}

static VkResult
vk_wddm_sync_signal_many(struct vk_device *device, uint32_t signal_count,
                         const struct vk_sync_signal *signals)
{
   /* 逐个 SignalFromCpu（vk_sync 的 can_signal_many 保证同一类型） */
   for (uint32_t i = 0; i < signal_count; i++) {
      VkResult result = vk_wddm_sync_signal(device, signals[i].sync, signals[i].signal_value);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

static VkResult
vk_wddm_sync_get_value(struct vk_device *device, struct vk_sync *sync, uint64_t *value)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);

   *value = pan_wddm_fence_read(&s->fence);   /* 直读 CPU 映射不进内核（kmtsmoke.c ReadFenceCpu） */
   /* TDR 饱和值不是合法时间线点：按设备丢失上抛（vkGetSemaphoreCounterValue
    * 原样带给应用）；值照给，调用方打日志用 */
   return *value == PAN_WDDM_FENCE_TDR_VALUE ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static VkResult
vk_wddm_sync_move(struct vk_device *device, struct vk_sync *dst, struct vk_sync *src)
{
   struct vk_wddm_sync *d = to_wddm_sync(dst);
   struct vk_wddm_sync *s = to_wddm_sync(src);
   struct pan_wddm_fence fence = {0};
   struct pan_kmod_dev *kmod_dev = get_kmod_dev(device, dst);

   /* 给 src 建初值 0 的新 fence，dst 拿走 src 的旧句柄（dzn_sync.c 同构）。
    * src 带 VK_SYNC_IS_SHAREABLE 时新载荷按可共享的建法建（与 init 同一条规则），
    * 移动之后 src 仍能导出。已排队值的记账在句柄的 queued_max 上，随句柄一起交给
    * dst；src 的新载荷带自己的新记账。本函数不取锁：运行时只在 src 上的信号已经
    * 交给内核之后才移动（vk_queue.c 移动前先等 VK_SYNC_WAIT_PENDING），dst 是刚
    * 建的临时对象 */
   VkResult result = fence_st_to_vkresult(
      (src->flags & VK_SYNC_IS_SHAREABLE)
         ? pan_wddm_fence_create_shared(kmod_dev, 0, &fence)
         : pan_wddm_fence_create(kmod_dev, 0, &fence));
   if (result != VK_SUCCESS)
      return result;
   int32_t nt = pan_wddm_fence_destroy(d->kmod_dev, &d->fence);
   if (nt != 0) {   /* 旧对象只记不拦 */
      static struct pan_wddm_fence_fail_site site;

      if (pan_wddm_fence_fail_first(&site, "D3DKMTDestroySynchronizationObject in move",
                                    nt))
         mesa_loge("D3DKMTDestroySynchronizationObject in move failed: nt=0x%08lX "
                   "hSyncObject=0x%X", (unsigned long)(uint32_t)nt,
                   (unsigned)d->fence.handle);
   }
   d->fence = s->fence;
   s->fence = fence;
   d->min_value = s->min_value;
   s->min_value = 0;
#ifdef _WIN32
   /* 导出状态跟着载荷走：dst 拿到 src 的旧对象，src 换成了新建的未导出对象 */
   if (d->export_handle != NULL) {
      CloseHandle((HANDLE)d->export_handle);
      d->export_handle = NULL;
   }
   d->export_handle = s->export_handle;
   d->export_inherit = s->export_inherit;
   s->export_handle = NULL;
   s->export_inherit = false;
#endif
   return VK_SUCCESS;
}

#ifdef _WIN32
/* 收下导出参数并当场导出。VkExportSemaphoreWin32HandleInfoKHR::pAttributes 与
 * name 的生命周期只到 vkCreateSemaphore 这次调用结束（与 dozen 的
 * dzn_sync_prep_win32_export 同一口径：那里也当场调 CreateSharedHandle），因此不
 * 留待首次导出再解引用；只记下 bInheritHandle，交副本时用。
 *
 * 导出失败（名字已被别的对象占用、名字换不成对象路径、内核拒绝等）时回
 * VK_ERROR_OUT_OF_DEVICE_MEMORY，运行时随之销毁对象，vkCreateSemaphore 与
 * vkCreateFence 失败。返回码与 dozen 相同；vkCreateSemaphore、vkCreateFence 的
 * 错误码只有 OUT_OF_HOST_MEMORY、OUT_OF_DEVICE_MEMORY 与 UNKNOWN
 * [参考: ext-src/vulkan-docs/xml/vk.xml:15027、15059]。
 *
 * 对象不是按可共享建出来的时拒绝：图形内核的导出要求建时带 Shared 与
 * NtSecuritySharing（pan_wddm_fence.h） */
static VkResult
vk_wddm_sync_set_win32_export_params(struct vk_device *device, struct vk_sync *sync,
                                     const void *security_attributes,
                                     uint32_t access, const wchar_t *name)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   const SECURITY_ATTRIBUTES *sa = security_attributes;
   void *nt_handle = NULL;
   int st;

   if (!(sync->flags & VK_SYNC_IS_SHAREABLE)) {
      mesa_loge("vk_wddm_sync: set_win32_export_params on a sync created without "
                "VK_SYNC_IS_SHAREABLE: fence=0x%X", (unsigned)s->fence.handle);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }

   st = pan_wddm_fence_export_nt_handle_ex(s->kmod_dev, &s->fence,
                                           security_attributes, access, name,
                                           &nt_handle);
   if (st != 0) {
      /* 原语已写系统入口的返回码与对象路径；这里写创建因此失败 */
      mesa_loge("vk_wddm_sync: the Win32 export at creation failed, the object is "
                "not created: status=%d name=%ls dwAccess=0x%X "
                "pAttributes=%p bInheritHandle=%d fence=0x%X "
                "(VK_ERROR_OUT_OF_DEVICE_MEMORY)",
                st, name, (unsigned)access, security_attributes,
                sa != NULL ? (int)sa->bInheritHandle : 0,
                (unsigned)s->fence.handle);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   s->export_handle = nt_handle;
   s->export_inherit = sa != NULL && sa->bInheritHandle;
   return VK_SUCCESS;
}

/* 导出：句柄在创建时已经做好，这里只 DuplicateHandle 出一份副本交给应用（与
 * dozen 的 dzn_sync_export_win32_handle 相同；dozen 的副本恒不可继承，这里不同）。
 * 留存的那一份不可继承（pan_wddm_fence_export_nt_handle_ex 不置 OBJ_INHERIT），
 * 副本的继承位按创建时
 * pAttributes->bInheritHandle 置：规范规定 pAttributes 为空时子进程不继承句柄，
 * 给了时按其中的设置 [参考: ext-src/vulkan-docs/chapters/synchronization.adoc:
 * 2238-2246、3785-3792]。创建时没给导出参数（应用没带
 * VkExportSemaphoreWin32HandleInfoKHR）的，按默认参数（匿名、GENERIC_ALL、不继承）
 * 在这里导出一次：这一路没有生命周期问题，参数都是常量。
 *
 * 返回码：缺省导出失败是运行时失败，回 VK_ERROR_UNKNOWN
 * （vkGetFenceWin32HandleKHR 与 vkGetSemaphoreWin32HandleKHR 的错误码只有
 * TOO_MANY_OBJECTS、OUT_OF_HOST_MEMORY 与 UNKNOWN [规范: xml/vk.xml:16481、
 * 16521]）；DuplicateHandle 失败回 OUT_OF_HOST_MEMORY。载荷不是按可共享建的
 * 属于应用的使用错误，运行时入口已先按判定函数拒绝，这里是回调自己的防线 */
static VkResult
vk_wddm_sync_export_win32_handle(struct vk_device *device, struct vk_sync *sync,
                                 void **handle)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);

   if (!(sync->flags & VK_SYNC_IS_SHAREABLE)) {
      mesa_loge("vk_wddm_sync: export_win32_handle on a sync created without "
                "VK_SYNC_IS_SHAREABLE: fence=0x%X", (unsigned)s->fence.handle);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }

   if (s->export_handle == NULL) {
      void *nt_handle = NULL;
      int st = pan_wddm_fence_export_nt_handle_ex(s->kmod_dev, &s->fence,
                                                  NULL, 0, NULL, &nt_handle);

      if (st != 0) {
         mesa_loge("vk_wddm_sync: export_win32_handle: the default export failed: "
                   "status=%d fence=0x%X (creation info had no Win32 export params)",
                   (int)st, (unsigned)s->fence.handle);
         return VK_ERROR_UNKNOWN;
      }
      s->export_handle = nt_handle;
      s->export_inherit = false;
   }

   HANDLE copy = NULL;

   if (!DuplicateHandle(GetCurrentProcess(), (HANDLE)s->export_handle,
                        GetCurrentProcess(), &copy, 0,
                        s->export_inherit ? TRUE : FALSE,
                        DUPLICATE_SAME_ACCESS)) {
      mesa_loge("vk_wddm_sync: DuplicateHandle of the export handle failed: "
                "handle=%p bInheritHandle=%d gle=%lu", s->export_handle,
                (int)s->export_inherit, (unsigned long)GetLastError());
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   *handle = copy;
   return VK_SUCCESS;
}

/* 替换载荷（vk_sync.h 的约定：导入把 vk_sync 的内部换成句柄那一侧的）。按名字或
 * 按句柄打开（两种都给是应用的使用错误：VUID-VkImportFenceWin32HandleInfoKHR-handle-01462、
 * VUID-VkImportSemaphoreWin32HandleInfoKHR-handle-01469 要求 handle 非空时 name 为空
 * [规范: chapters/synchronization.adoc:3236-3237、5095-5096]）。
 *
 * 先打开、再拆旧载荷：打开失败或被拒时旧载荷原样保留，对象仍可等待、复位与
 * 销毁（规范要求导入失败时以 VK_ERROR_INVALID_EXTERNAL_HANDLE 拒绝，且实现
 * 不得让对象进入会导致程序终止或设备丢失的状态
 * [规范: chapters/synchronization.adoc:3147-3156、4988-4999]）。
 *
 * 返回码一律是 VK_ERROR_INVALID_EXTERNAL_HANDLE，打开时设备已移除（原语回
 * -ENODEV）也是：vkImportFenceWin32HandleKHR 与 vkImportSemaphoreWin32HandleKHR
 * 的错误码只有 OUT_OF_HOST_MEMORY、INVALID_EXTERNAL_HANDLE 与 UNKNOWN，不含
 * VK_ERROR_DEVICE_LOST [规范: xml/vk.xml:16487、16527]。
 *
 * 读到 TDR 饱和值（UINT64_MAX）时拒绝导入并关掉刚打开的对象：这个值是设备
 * 丢失的标记，不能当成可等的值。打开的对象在内核里是按可共享建的，换上后导出状态
 * 清空（继承标志回到假）：再导出时按缺省参数（匿名、GENERIC_ALL、不继承）导出一次、
 * 留存，之后交应用的都是它的副本。dozen 的做法不同：导入时关掉留存的句柄，之后每次
 * 导出都调 ID3D12Device::CreateSharedHandle 新建一个句柄直接交给应用、不留存
 * [参考: ext-src/mesa-main/src/microsoft/vulkan/dzn_sync.c]；本驱动
 * 只导出一次，是为了与带导出参数的对象走同一条"留存一份、交副本"的路径 */
static VkResult
vk_wddm_sync_import_win32_handle(struct vk_device *device, struct vk_sync *sync,
                                 void *handle, const wchar_t *name)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   struct pan_kmod_dev *dev = get_kmod_dev(device, sync);
   struct pan_wddm_fence opened = {0};
   bool by_name = name != NULL && name[0] != L'\0';
   uint64_t value;
   int st;

   if (handle != NULL && by_name) {
      mesa_loge("vk_wddm_sync: import rejected: both handle=%p and name=%ls "
                "are given (only one may be given), the payload "
                "hSyncObject=0x%X is kept", handle, name,
                (unsigned)s->fence.handle);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }
   if (handle == NULL && !by_name) {
      mesa_loge("vk_wddm_sync: import rejected: neither a handle nor a name "
                "is given, the payload hSyncObject=0x%X is kept",
                (unsigned)s->fence.handle);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }

   /* 打开失败的原因（句柄或名字、返回码）由 kmod 的原语写出 */
   st = by_name ? pan_wddm_fence_open_shared_by_name(dev, name, &opened)
                : pan_wddm_fence_open_shared(dev, handle, &opened);
   if (st != 0)
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;

   value = pan_wddm_fence_read(&opened);
   if (value == PAN_WDDM_FENCE_TDR_VALUE) {
      mesa_loge("vk_wddm_sync: import rejected: the opened fence reads "
                "UINT64_MAX (TDR saturation = device lost), hSyncObject=0x%X; "
                "the payload hSyncObject=0x%X is kept "
                "(VK_ERROR_INVALID_EXTERNAL_HANDLE)",
                (unsigned)opened.handle, (unsigned)s->fence.handle);
      pan_wddm_fence_destroy(dev, &opened);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }

   vk_wddm_sync_finish(device, sync);
   s->fence = opened;
   s->kmod_dev = dev;
   s->min_value = 0;
#ifdef _WIN32
   s->export_inherit = false;
#endif
   return VK_SUCCESS;
}
#endif

#ifdef _WIN32
/* ---- 栅栏类型（VkFence，含 Win32 句柄）：计数值的奇偶编码 ----
 *
 * 载荷是一个 monitored fence，计数值奇数 = 已发信号、偶数 = 未发信号（纯函数
 * vk_wddm_fence_parity_* 在 vk_wddm_sync.h）。本类型是全部 VkFence 的类型：它在
 * 同步类型表里排在二值包装之前，不带导出信息的栅栏也选到它，因此任何栅栏都能
 * 永久导入 Win32 句柄。
 *
 * 无参考，本驱动的设计。dozen 的 dzn_sync_type 只报时间线，不带 BINARY 与
 * CPU_RESET，栅栏落到它外面的二值包装（vk_sync_binary）上
 * [参考: ext-src/mesa-main/src/microsoft/vulkan/dzn_sync.c、
 * dzn_device.c]；二值包装没有 Win32 导入回调，那样不带导出信息的栅栏
 * 不能永久导入。本驱动因此另设一个直接满足 BINARY | CPU_WAIT | CPU_RESET、并带
 * Win32 句柄回调的栅栏类型，二值语义用计数值的奇偶表示（时间线只进不退，复位
 * 改为推到下一个偶数）。
 *
 * 建法按 VK_SYNC_IS_SHAREABLE 二选一：带导出信息的栅栏用可共享的
 * pan_wddm_fence_create_shared；不带的用不共享的 pan_wddm_fence_create，不为每个
 * 栅栏建可共享对象。两种建法得到的都是 NoGPUAccess 的 monitored fence，奇偶编码
 * 相同；永久导入时载荷整个换成打开的共享栅栏。 */

/* 共享页读数与 min_value 取大的有效值（见 vk_wddm_sync.h）；min_value 用原子读，
 * 多线程查询与 CPU 信号并发时不撕裂。 */
static uint64_t
vk_wddm_fence_read_effective(const struct vk_wddm_sync *s)
{
   return vk_wddm_fence_effective_value(pan_wddm_fence_read(&s->fence),
                                        p_atomic_read(&s->min_value));
}

/* 单个写者推进、多线程可读的单调更新：把 min_value 提到至少 value（只增不减） */
static void
vk_wddm_fence_raise_min_value(struct vk_wddm_sync *s, uint64_t value)
{
   uint64_t old = p_atomic_read(&s->min_value);

   while (old < value) {
      uint64_t prev = p_atomic_cmpxchg(&s->min_value, old, value);

      if (prev == old)
         return;
      old = prev;
   }
}

static VkResult
vk_wddm_fence_init(struct vk_device *device, struct vk_sync *sync,
                   uint64_t initial_value)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   /* 未发信号取 0；VK_FENCE_CREATE_SIGNALED_BIT 由运行时以 initial_value = 1
    * 交来，取 1 */
   const uint64_t value = initial_value ? 1 : 0;
   int st;

   s->kmod_dev = get_kmod_dev(device, sync);
   s->min_value = value;
   s->export_handle = NULL;
   s->export_inherit = false;

   if (sync->flags & VK_SYNC_IS_SHAREABLE)
      st = pan_wddm_fence_create_shared(s->kmod_dev, value, &s->fence);
   else
      st = pan_wddm_fence_create(s->kmod_dev, value, &s->fence);
   return fence_st_to_vkresult(st);
}

/* 栅栏的原因行：写出场景、对象（hSyncObject）、当前值与返回码。每个调用场景
 * 用自己的静态站点去重（pan_wddm_fence_fail_first，按返回码区分）：同一场景、
 * 同一返回码只写第一次，之后计数（累计次数到 2 的幂时由该函数补一行）。
 * TDR 之后应用轮询栅栏时，这里不会每次都写一行。 */
static void
vk_wddm_fence_log_reject(struct pan_wddm_fence_fail_site *site, const char *what,
                         const struct vk_wddm_sync *s, uint64_t current,
                         int32_t code)
{
   if (pan_wddm_fence_fail_first(site, what, code))
      mesa_loge("vk_wddm_fence: %s: hSyncObject=0x%X current=%llu code=%d",
                what, (unsigned)s->fence.handle, (unsigned long long)current,
                (int)code);
}

/* CPU 信号：与 GPU 信号同一条奇偶规则。应用没有 CPU 发信号的栅栏入口；驱动
 * 自己会用：稀疏绑定队列在绑定完成后用 vk_sync_signal 在 CPU 上发提交里的
 * 信号（csf/panvk_vX_bind_queue.c），其中可以有栅栏。value 对二值对象恒为 0。
 * 已发信号（奇数）时的处理与 GPU 信号相同，见 vk_wddm_fence_gpu_signal。 */
static VkResult
vk_wddm_fence_signal(struct vk_device *device, struct vk_sync *sync,
                     uint64_t value)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   uint64_t current = vk_wddm_fence_read_effective(s);
   uint64_t target;

   /* 二值对象没有点：signal_value 恒为 0（vk_sync_signal 已断言） */
   (void)value;

   VkResult result = vk_wddm_fence_parity_signal(current, &target);
   if (unlikely(result == VK_ERROR_UNKNOWN && (current & 1))) {
      static struct pan_wddm_fence_fail_site site;

      vk_wddm_fence_log_reject(&site, "CPU signal skipped, already signaled",
                               s, current, result);
      return VK_SUCCESS;
   }
   if (unlikely(result != VK_SUCCESS)) {
      static struct pan_wddm_fence_fail_site site;

      vk_wddm_fence_log_reject(&site, "CPU signal rejected", s, current,
                               result);
      return result;
   }

   int st = pan_wddm_fence_signal_from_cpu(s->kmod_dev, &s->fence, target);

   if (st == 0)
      vk_wddm_fence_raise_min_value(s, target);
   return fence_st_to_vkresult(st);
}

/* GPU 信号（队列提交）：读当前值取奇偶目标点。
 *
 * 栅栏已发信号（奇数）时再提交信号是应用的使用错误（规范要求提交时栅栏未发
 * 信号且没有排队的信号）。这时写一次原因、不排信号、回 VK_SUCCESS：栅栏本来
 * 就处于已发信号状态，结果与排一次信号相同；回错误会让队列按设备丢失处理，
 * 而二值包装（本类型之前的栅栏类型）在这种情况下仍然发信号、不丢设备。
 * 读到 TDR 饱和值时仍按设备丢失；目标点会算成 UINT64_MAX（当前值
 * 0xFFFFFFFFFFFFFFFE）时回 VK_ERROR_UNKNOWN，不排信号。 */
/* 一个二值栅栏的 GPU 信号目标点：读当前值按奇偶编码算出要发的点（见
 * vk_wddm_fence_parity_signal 的说明）。已经发过信号（奇数，调用方错误）时跳过：
 * 写一次原因、*skip_out = true、回 VK_SUCCESS——与逐个发时的处理相同。
 * 单对象入口与批量入口共用这一份，批量入口把算出来的对象与值攒进数组。 */
static VkResult
vk_wddm_fence_gpu_target(struct vk_sync *sync, struct pan_wddm_fence *out_fence,
                         uint64_t *out_value, bool *skip_out)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   uint64_t current = vk_wddm_fence_read_effective(s);
   uint64_t target;

   *skip_out = false;

   VkResult result = vk_wddm_fence_parity_signal(current, &target);
   if (unlikely(result == VK_ERROR_UNKNOWN && (current & 1))) {
      static struct pan_wddm_fence_fail_site site;

      vk_wddm_fence_log_reject(&site, "GPU signal skipped, already signaled",
                               s, current, result);
      *skip_out = true;
      return VK_SUCCESS;
   }
   if (unlikely(result != VK_SUCCESS)) {
      static struct pan_wddm_fence_fail_site site;

      vk_wddm_fence_log_reject(&site, "GPU signal rejected", s, current,
                               result);
      return result;
   }

   *out_fence = s->fence;
   *out_value = target;
   return VK_SUCCESS;
}

static VkResult
vk_wddm_fence_gpu_signal(D3DKMT_HANDLE hContext, struct vk_sync *sync)
{
   struct pan_wddm_fence fence;
   uint64_t value;
   bool skip;
   VkResult result = vk_wddm_fence_gpu_target(sync, &fence, &value, &skip);

   if (result != VK_SUCCESS || skip)
      return result;

   return fence_st_to_vkresult(pan_wddm_fence_signal_from_gpu(
      to_wddm_sync(sync)->kmod_dev, hContext, &fence, value));
}

/* 复位：奇数时 CPU 信号到 v + 1，偶数时不变（不排信号）。
 *
 * 设备丢失时复位仍回 VK_SUCCESS：vkResetFences 的返回码不含
 * VK_ERROR_DEVICE_LOST（见 vk_wddm_fence_parity_reset）。读到 TDR 饱和值时
 * 不排信号，栅栏保持饱和值；CPU 信号因设备已移除失败（原语回 -ENODEV，失败行
 * 已由原语写出）时这里再写一次原因，同样回 VK_SUCCESS。两种情况之后的等待与
 * 查状态都报设备丢失。比二值包装多出的开销是复位已发信号的栅栏时一次
 * D3DKMTSignalSynchronizationObjectFromCpu。 */
static VkResult
vk_wddm_fence_reset(struct vk_device *device, struct vk_sync *sync)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);
   uint64_t current = vk_wddm_fence_read_effective(s);
   uint64_t target;

   VkResult result = vk_wddm_fence_parity_reset(current, &target);
   if (unlikely(result != VK_SUCCESS)) {
      static struct pan_wddm_fence_fail_site site;

      vk_wddm_fence_log_reject(&site, "reset rejected", s, current, result);
      return result;
   }
   if (target == current)
      return VK_SUCCESS;

   int st = pan_wddm_fence_signal_from_cpu(s->kmod_dev, &s->fence, target);

   if (st == 0)
      vk_wddm_fence_raise_min_value(s, target);
   if (st == -ENODEV) {
      static struct pan_wddm_fence_fail_site site;

      vk_wddm_fence_log_reject(&site, "reset skipped, device lost (the fence "
                               "keeps its value, waits report device lost)",
                               s, current, st);
      return VK_SUCCESS;
   }
   return fence_st_to_vkresult(st);
}

/* 读原始计数（不是时间线点）：运行时按 flags 不会对二值对象调本回调，
 * 这里给单测与诊断读当前值用，TDR 饱和值按设备丢失。 */
static VkResult
vk_wddm_fence_get_value(struct vk_device *device, struct vk_sync *sync,
                        uint64_t *value)
{
   struct vk_wddm_sync *s = to_wddm_sync(sync);

   *value = vk_wddm_fence_read_effective(s);
   return *value == PAN_WDDM_FENCE_TDR_VALUE ? VK_ERROR_DEVICE_LOST
                                             : VK_SUCCESS;
}

/* CPU 等：每个对象按开始等时读到的值取"不小于它的最小奇数"作为等待点。 */
static VkResult
vk_wddm_fence_wait_many(struct vk_device *device, uint32_t wait_count,
                        const struct vk_sync_wait *waits,
                        enum vk_sync_wait_flags wait_flags,
                        uint64_t abs_timeout_ns)
{
   VkResult result = VK_SUCCESS;
   struct vk_wddm_sync *first = NULL;

   if (wait_count == 0)
      return VK_SUCCESS;
   STACK_ARRAY(struct pan_wddm_fence, fences, wait_count);
   STACK_ARRAY(uint64_t, vals, wait_count);

   for (uint32_t i = 0; i < wait_count; i++) {
      struct vk_wddm_sync *s = to_wddm_sync(waits[i].sync);
      uint64_t current = vk_wddm_fence_read_effective(s);

      /* 只在读到 TDR 饱和值时失败（设备丢失）。这里不写行：TDR 不是拒绝，
       * 等待原语读到同一个值时也只回设备丢失、不写行；应用在 TDR 之后轮询
       * 栅栏时不重复行占满 */
      result = vk_wddm_fence_parity_wait(current, &vals[i]);
      if (unlikely(result != VK_SUCCESS))
         goto out;
      fences[i] = s->fence;
      if (first == NULL)
         first = s;
   }

   result = vk_wddm_wait_sliced(device, first->kmod_dev, wait_count, fences, vals,
                                (wait_flags & VK_SYNC_WAIT_ANY) != 0,
                                VK_WDDM_WAIT_SOURCE_FENCE, abs_timeout_ns);

out:
   STACK_ARRAY_FINISH(fences);
   STACK_ARRAY_FINISH(vals);
   return result;
}
#endif /* _WIN32 */

static VkResult
vk_wddm_sync_wait_many(struct vk_device *device, uint32_t wait_count,
                       const struct vk_sync_wait *waits,
                       enum vk_sync_wait_flags wait_flags, uint64_t abs_timeout_ns)
{
   VkResult result = VK_SUCCESS;
   struct vk_wddm_sync *first = NULL;

   if (wait_count == 0)
      return VK_SUCCESS;
   STACK_ARRAY(struct pan_wddm_fence, fences, wait_count);
   STACK_ARRAY(uint64_t, vals, wait_count);

   for (uint32_t i = 0; i < wait_count; i++) {
      struct vk_wddm_sync *s;

      result = vk_wddm_sync_resolve(waits[i].sync, waits[i].wait_value, &s, &vals[i]);
      if (result != VK_SUCCESS)
         goto out;
      fences[i] = s->fence;
      if (first == NULL)
         first = s;
   }

   /* 快路径（直读已满足不进内核）、TDR 判定、WaitFromCpu + 异步事件 + 超时
    * 换算、事后 TDR 复核都在原语里（pan_wddm_fence_wait_from_cpu）；分片与片间的
    * 设备丢失检查在 vk_wddm_wait_sliced */
   result = vk_wddm_wait_sliced(device, first->kmod_dev, wait_count, fences, vals,
                                (wait_flags & VK_SYNC_WAIT_ANY) != 0,
                                VK_WDDM_WAIT_SOURCE_SEMAPHORE, abs_timeout_ns);

out:
   STACK_ARRAY_FINISH(fences);
   STACK_ARRAY_FINISH(vals);
   return result;
}

VkResult
vk_wddm_sync_resolve(struct vk_sync *sync, uint64_t value_in,
                     struct vk_wddm_sync **out, uint64_t *out_value)
{
   struct vk_sync_binary *binary = vk_sync_as_binary(sync);

   if (binary != NULL) {
      if (!vk_sync_type_is_wddm_sync(binary->timeline.type)) {
         mesa_loge("vk_wddm_sync: vk_sync_binary wraps a foreign timeline type");
         return VK_ERROR_UNKNOWN;
      }
      /* binary 的 wait/signal 都落在 next_point（vk_sync_binary.c） */
      *out = container_of(&binary->timeline, struct vk_wddm_sync, base);
      *out_value = binary->next_point;
      return VK_SUCCESS;
   }
   if (!vk_sync_type_is_wddm_sync(sync->type)) {
      mesa_loge("vk_wddm_sync: sync is neither vk_wddm_sync nor vk_sync_binary over it");
      return VK_ERROR_UNKNOWN;
   }
   *out = to_wddm_sync(sync);
   *out_value = value_in;
   return VK_SUCCESS;
}

VkResult
vk_wddm_sync_gpu_wait(D3DKMT_HANDLE hContext, uint32_t count,
                      struct vk_sync *const *syncs, const uint64_t *values)
{
   VkResult result = VK_SUCCESS;
   struct vk_wddm_sync *first = NULL;

   if (count == 0)
      return VK_SUCCESS;
   STACK_ARRAY(struct pan_wddm_fence, fences, count);
   STACK_ARRAY(uint64_t, vals, count);

   for (uint32_t i = 0; i < count; i++) {
      struct vk_wddm_sync *s;

      result = vk_wddm_sync_resolve(syncs[i], values[i], &s, &vals[i]);
      if (result != VK_SUCCESS)
         goto out;
      fences[i] = s->fence;
      if (first == NULL)
         first = s;
   }

   /* 一次 WaitFromGpu 带全部对象；等 0 = no-op 在原语里跳过（原 hContext 填法
    * 由 KMT 传输按 uint64 参数写回，32 位无损） */
   result = fence_st_to_vkresult(
      pan_wddm_fence_wait_from_gpu(first->kmod_dev, hContext, count, fences, vals));

out:
   STACK_ARRAY_FINISH(fences);
   STACK_ARRAY_FINISH(vals);
   return result;
}

VkResult
vk_wddm_sync_gpu_signal(D3DKMT_HANDLE hContext, struct vk_sync *sync, uint64_t value)
{
#ifdef _WIN32
   /* 共享栅栏：二值对象没有时间线点（signal_value 恒 0），目标点按奇偶在
    * vk_wddm_fence_gpu_signal 里取。队列提交的对栅栏信号经这里进来
    * （csf/panvk_vX_gpu_queue.c 的 panvk_queue_submit_process_signals 调本函数） */
   if (vk_sync_type_is_wddm_fence(sync->type))
      return vk_wddm_fence_gpu_signal(hContext, sync);
#endif

   struct vk_wddm_sync *s;
   uint64_t v;

   VkResult result = vk_wddm_sync_resolve(sync, value, &s, &v);
   if (result != VK_SUCCESS)
      return result;
   return fence_st_to_vkresult(
      pan_wddm_fence_signal_from_gpu(s->kmod_dev, hContext, &s->fence, v));
}

/* 同一提交里的多个 GPU 信号：先逐个换算成 (monitored fence, 目标点)，再一次排进
 * 一个信号包（pan_wddm_fence_signal_many_from_gpu）。换算规则与单对象入口
 * （vk_wddm_sync_gpu_signal）相同：时间线按给定的点、二值栅栏按奇偶取目标点，
 * "已经发过信号"的二值对象照单对象路径跳过（不排信号、回成功）。
 *
 * 一个对象都没剩下（全部是跳过）时不动；碰到不是本后端类型的 sync 时退回逐个调
 * 单对象入口，语义与改动前相同（Windows 档上不会出现这种 sync）。 */
VkResult
vk_wddm_sync_gpu_signal_many(D3DKMT_HANDLE hContext, uint32_t count,
                             struct vk_sync *const *syncs,
                             const uint64_t *values)
{
   VkResult result = VK_SUCCESS;
   struct pan_kmod_dev *kmod_dev = NULL;
   uint32_t n = 0;

   if (count == 0)
      return VK_SUCCESS;

   STACK_ARRAY(struct pan_wddm_fence, fences, count);
   STACK_ARRAY(uint64_t, vals, count);

   for (uint32_t i = 0; i < count; i++) {
      struct vk_sync *sync = syncs[i];

#ifdef _WIN32
      if (vk_sync_type_is_wddm_fence(sync->type)) {
         bool skip;

         result = vk_wddm_fence_gpu_target(sync, &fences[n], &vals[n], &skip);
         if (result != VK_SUCCESS)
            goto out;
         if (skip)
            continue;
         if (kmod_dev == NULL)
            kmod_dev = to_wddm_sync(sync)->kmod_dev;
         n++;
         continue;
      }
#endif

      /* 二值包装（vk_sync_binary 套在时间线类型上）与裸时间线都走
       * vk_wddm_sync_resolve：binary 的信号点就是 next_point，与逐个发的路径
       * （vk_wddm_sync_gpu_signal 的慢路径）同一份。别的类型（Windows 档上不该
       * 出现）退回逐个调单对象入口，语义与改动前相同。 */
      if (!vk_sync_type_is_wddm_sync(sync->type)) {
         struct vk_sync_binary *binary = vk_sync_as_binary(sync);

         if (binary == NULL ||
             !vk_sync_type_is_wddm_sync(binary->timeline.type)) {
            result = vk_wddm_sync_gpu_signal(hContext, sync, values[i]);
            if (result != VK_SUCCESS)
               goto out;
            continue;
         }
      }

      struct vk_wddm_sync *s;

      result = vk_wddm_sync_resolve(sync, values[i], &s, &vals[n]);
      if (result != VK_SUCCESS)
         goto out;
      fences[n] = s->fence;
      if (kmod_dev == NULL)
         kmod_dev = s->kmod_dev;
      n++;
   }

   if (n > 0) {
      result = fence_st_to_vkresult(pan_wddm_fence_signal_many_from_gpu(
         kmod_dev, hContext, n, fences, vals));
   }

out:
   STACK_ARRAY_FINISH(fences);
   STACK_ARRAY_FINISH(vals);
   return result;
}

struct vk_wddm_sync_type
vk_wddm_sync_get_type(struct pan_kmod_dev *(*get_kmod_dev)(struct vk_device *device))
{
   assert(get_kmod_dev != NULL);

   return (struct vk_wddm_sync_type) {
      .base = {
         .size = sizeof(struct vk_wddm_sync),
         .features = (enum vk_sync_features)
            (VK_SYNC_FEATURE_TIMELINE |
             VK_SYNC_FEATURE_GPU_WAIT |
             VK_SYNC_FEATURE_CPU_WAIT |
             VK_SYNC_FEATURE_CPU_SIGNAL |
             VK_SYNC_FEATURE_WAIT_ANY |
             VK_SYNC_FEATURE_WAIT_BEFORE_SIGNAL),   /* 先等后发：开发板实测成立，见
                                                     * vk_wddm_sync.h 的 GPU 等待说明 */
         .init = vk_wddm_sync_init,
         .finish = vk_wddm_sync_finish,
         .signal = vk_wddm_sync_signal,
         .signal_many = vk_wddm_sync_signal_many,
         .get_value = vk_wddm_sync_get_value,
         .move = vk_wddm_sync_move,
         .wait_many = vk_wddm_sync_wait_many,
#ifdef _WIN32
         /* 时间线信号量的 Win32 句柄（OPAQUE_WIN32 与 D3D12_FENCE 由运行时按这两个
          * 回调与 TIMELINE 特征算出，见 vk_semaphore.c 的句柄类型函数）；二值包装
          * 类型没有本组 */
         .import_win32_handle = vk_wddm_sync_import_win32_handle,
         .export_win32_handle = vk_wddm_sync_export_win32_handle,
         .set_win32_export_params = vk_wddm_sync_set_win32_export_params,
#endif
         /* reset 不挂（fence 单调，binary 的 reset 走 next_point 不落内核）；fd 的
          * import/export 全 NULL */
      },
      .get_kmod_dev = get_kmod_dev,
   };
}

#ifdef _WIN32
struct vk_wddm_sync_type
vk_wddm_fence_get_type(struct pan_kmod_dev *(*get_kmod_dev)(struct vk_device *device))
{
   assert(get_kmod_dev != NULL);

   return (struct vk_wddm_sync_type) {
      .base = {
         .size = sizeof(struct vk_wddm_sync),
         /* 不带 GPU_WAIT（二值信号量要求它，因此信号量不会选到这里），不带
          * TIMELINE（时间线信号量不会选到这里）。CPU_SIGNAL：稀疏绑定队列用
          * vk_sync_signal 发栅栏的信号，运行时按这一位断言。WAIT_ANY：
          * vkWaitForFences(waitAll = VK_FALSE) 一次等多个栅栏时交给 wait_many
          * 的"任一"等待，不退回逐个轮询。 */
         .features = (enum vk_sync_features)
            (VK_SYNC_FEATURE_BINARY |
             VK_SYNC_FEATURE_CPU_WAIT |
             VK_SYNC_FEATURE_CPU_RESET |
             VK_SYNC_FEATURE_CPU_SIGNAL |
             VK_SYNC_FEATURE_WAIT_ANY),
         .init = vk_wddm_fence_init,
         .finish = vk_wddm_sync_finish,
         .signal = vk_wddm_fence_signal,
         .get_value = vk_wddm_fence_get_value,
         .reset = vk_wddm_fence_reset,
         .wait_many = vk_wddm_fence_wait_many,
         /* 三个 Win32 回调与时间线类型是同一份实现：载荷结构相同，句柄来自
          * 同一个可共享的 monitored fence */
         .import_win32_handle = vk_wddm_sync_import_win32_handle,
         .export_win32_handle = vk_wddm_sync_export_win32_handle,
         .set_win32_export_params = vk_wddm_sync_set_win32_export_params,
      },
      .get_kmod_dev = get_kmod_dev,
   };
}
#endif /* _WIN32 */
