/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_queue.c --
 *     Vulkan 视频队列（解码与编码共用）：上下文组、三条组栅栏、一个工作线程与一次
 *     提交的五步。
 *
 *     结构与理由写在 panvk_video_queue.h。本文件实现四件：
 *
 *       1. 建与拆：种类按应用给的族号换算（解码或编码），角色的上下文按种类的角色
 *          表与节点映射建立（解码要求 VDPU381 的节点在，VDPU981 的节点在才加
 *          SHADOW_AUX；编码要求 VEPU580 的节点在），三条组栅栏 P、X、A 初值 0，工作
 *          线程在建队列时即建出。任一角色无法创建时按相反次序拆掉已建的部分。
 *
 *       2. 提交（vk_queue::driver_submit）：应用给的等待与信号排在主上下文上，
 *          一次带命令缓冲的提交按五步走——① GPU 等应用的等待、② GPU 信号 P = k、
 *          ③ GPU 等 X ≥ k、④ 任务入队、⑤ GPU 信号应用的信号与 A = k。没有命令缓冲的提交
 *          只做 ①⑤。vkQueueSubmit 的调用线程不调公共层、不做 CPU 等待：①③⑤ 都是
 *          排进主上下文的包（VidSch 扣住该上下文的后续包直到满足），② 也该上下文
 *          的 GPU 信号，④ 只入队；本线程随后返回。
 *
 *          为什么 P 与 X 要单独成两条栅栏：公共层要 CPU 等待，而 Vulkan 的等待必须
 *          先于信号提交（同一线程信号时间线的用法会死锁）。应用的时间线只由主上下文
 *          的 GPU 信号放行；工作线程在 CPU 上等 P、执行任务、在 CPU 上信号 X，主上下文
 *          的 ⑤ 排在"等 X ≥ k"之后，可见次序与一条队列串行执行相同。
 *
 *       3. 工作线程：从任务链表取出下一段，CPU 等 P ≥ k（分片 100 毫秒，每片之后核
 *          设备是否丢失、队列是否已在拆除），执行任务，CPU 信号 X = k，再等本段的
 *          应用信号 A ≥ k（同一上限）。任务失败、设备丢失、拆除时同样信号 X——不信号
 *          会使主上下文停在"等 X ≥ k"上；A 等满上限说明主上下文没有走到 ⑤，应用
 *          停在自己的等待上，此时写原因并置队列丢失。
 *
 *       4. 拆除：停止接收 → 唤醒 → 等工作线程结束（结束前把仍在排队的段的 X 按段号
 *          顺序信号）→ 各上下文 CPU 等自己已提交的最高值（设备丢失时跳过）→ 三条组
 *          栅栏 → 上下文逆序 → vk_queue_finish。
 *
 *     内核入口经设备上的 panvk_video_device_queue_ops 调用：缺省是 kmod 的视频一层与
 *     vk_wddm_sync，主机单测换成假入口，队列的提交与工作线程只编一份。
 */

/* 本文件要看 panvk_video.h 与 panvk_video_queue.h 的实现段（视频上下文、组栅栏与
 * 队列结构），在包含任何头之前打开实现段的开关。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

/* vk_wddm_sync.h 带进 windows.h/d3dkmthk.h，两个宏必须先于任何可能引入它的头
 *（照 csf/panvk_vX_gpu_queue.c 的文件头）。本文件是 Windows 档的 .c，可以包含它；
 * 构建的命令行本来也定义这两个宏。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_log.h"
#include "vk_queue.h"

#include "vk_wddm_sync.h"   /* vk_wddm_sync_gpu_wait / _gpu_signal */

#include "util/list.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_atomic.h"

#include "c11/threads.h"

#include "panvk_device.h"
#include "panvk_macros.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"
#include "panvk_video_gpu.h"
#include "panvk_video_queue.h"

#include "pan_props.h"   /* pan_arch：按架构分派查询池的写入 */

#include "kmod/pan_kmod.h"   /* pan_kmod_flush_bo_map_syncs */
#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_kmod.h"               /* pan_wddm_kmod_dev_is_removed */
#include "kmod/pan_wddm_kmod_video.h"
#include "kmod/pan_wddm_kmod_video_core.h"
#include "kmod/pan_wddm_kmod_video_paging.h"  /* pan_wddm_kmod_video_note_paging */

/* 结果状态查询与编码反馈查询的写入、查询复位在按架构的那一份里实现
 * （panvk_vX_query_pool.c，只在这个 Windows 段编）。本文件只编一次，因此在这里
 * 声明各架构原型，再按设备的架构经 panvk_arch_dispatch 调用（写法与
 * panvk_video_gpu.c 调 create_gpu_queue 相同）。 */
#define PANVK_VIDEO_QUERY_PER_ARCH(_ver)                                       \
   int panvk_v##_ver##_query_video_store(VkQueryPool pool, uint32_t query,     \
                                         int32_t status);                      \
   int panvk_v##_ver##_query_video_store_encode(                               \
      VkQueryPool pool, uint32_t query, int32_t status, uint32_t offset,       \
      uint32_t bytes, uint32_t override_bits);                                 \
   int panvk_v##_ver##_query_video_reset(VkQueryPool pool, uint32_t first_query,\
                                         uint32_t query_count)

PANVK_VIDEO_QUERY_PER_ARCH(6);
PANVK_VIDEO_QUERY_PER_ARCH(7);
PANVK_VIDEO_QUERY_PER_ARCH(10);
PANVK_VIDEO_QUERY_PER_ARCH(12);
PANVK_VIDEO_QUERY_PER_ARCH(13);

/* vk_wddm_sync 的 GPU 等待与信号按 32 位句柄取上下文（KMT 的 D3DKMT_HANDLE 零扩展
 * 到 uint64，见 pan_wddm_fence.h 的文件头）。 */
static VkResult
panvk_video_kmod_app_gpu_wait(uint64_t hcontext, uint32_t count,
                              const struct vk_sync_wait *waits)
{
   VkResult result;

   if (count == 0)
      return VK_SUCCESS;

   STACK_ARRAY(struct vk_sync *, syncs, count);
   STACK_ARRAY(uint64_t, values, count);

   for (uint32_t i = 0; i < count; i++) {
      syncs[i] = waits[i].sync;
      values[i] = waits[i].wait_value;
   }

   result = vk_wddm_sync_gpu_wait((D3DKMT_HANDLE)hcontext, count, syncs, values);

   /* 读数（送出）：应用的等待已经交给内核（主上下文上的一个包），带第一个对象的句柄、
    * 点与内核的回应。与提交一侧的"排上"成对：排上了而这里没有行 = 停在提交一侧。 */
   {
      const struct pan_wddm_fence *f = vk_wddm_sync_fence_of(waits[0].sync);

      mesa_logi("panvk: video: handed to the kernel: the main context 0x%" PRIx64
                " takes %u application wait(s) (first: object 0x%x >= %" PRIu64
                "); the kernel answered %d",
                hcontext, count, f != NULL ? (unsigned)f->handle : 0u,
                waits[0].wait_value, (int)result);
   }

   STACK_ARRAY_FINISH(values);
   STACK_ARRAY_FINISH(syncs);

   return result;
}

static VkResult
panvk_video_kmod_app_gpu_signal(uint64_t hcontext,
                                const struct vk_sync_signal *signal)
{
   const VkResult result = vk_wddm_sync_gpu_signal((D3DKMT_HANDLE)hcontext,
                                                  signal->sync,
                                                  signal->signal_value);

   /* 读数（送出）：应用的信号已交给内核（主上下文上的一个包），带对象的句柄、值与内核
    * 的回应。信号没有这一行、而对象行说"已排进的最大值小于等的值"时，卡在提交一侧。 */
   {
      const struct pan_wddm_fence *f = vk_wddm_sync_fence_of(signal->sync);

      mesa_logi("panvk: video: handed to the kernel: the main context 0x%" PRIx64
                " signals application object 0x%x = %" PRIu64
                "; the kernel answered %d",
                hcontext, f != NULL ? (unsigned)f->handle : 0u,
                signal->signal_value, (int)result);
   }

   return result;
}

static int
panvk_video_kmod_fence_gpu_signal(struct pan_kmod_dev *dev, uint64_t hcontext,
                                  const struct pan_wddm_fence *fence,
                                  uint64_t value)
{
   return pan_wddm_fence_signal_from_gpu(dev, hcontext, fence, value);
}

static int
panvk_video_kmod_fence_gpu_wait(struct pan_kmod_dev *dev, uint64_t hcontext,
                                uint32_t count,
                                const struct pan_wddm_fence *fences,
                                const uint64_t *values)
{
   return pan_wddm_fence_wait_from_gpu(dev, hcontext, count, fences, values);
}

static int
panvk_video_kmod_fence_cpu_signal(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence,
                                  uint64_t value)
{
   return pan_wddm_fence_signal_from_cpu(dev, fence, value);
}

static int
panvk_video_kmod_fence_cpu_wait_slice(struct pan_kmod_dev *dev,
                                      const struct pan_wddm_fence *fence,
                                      uint64_t point, uint64_t abs_timeout_ns)
{
   return pan_wddm_fence_wait_from_cpu(dev, 1, fence, &point, false,
                                      abs_timeout_ns);
}

/* 栅栏读到 TDR 饱和值：dxgkrnl 在 TDR 时把被 TDR 上下文的监视栅栏置成这个值，
 * 设备在上一次作业里丢失了（pan_wddm_fence.h 的 PAN_WDDM_FENCE_TDR_VALUE）。 */
static bool
panvk_video_fence_is_saturated(uint64_t value)
{
   return value == PAN_WDDM_FENCE_TDR_VALUE;
}

/* 缺省的入口表：kmod 的视频一层，加上 vk_wddm_sync 的两个应用侧入口。 */
static const struct panvk_video_device_queue_ops panvk_video_queue_kmod_ops = {
   .ctx_create = pan_wddm_kmod_video_core_ctx_create,
   .ctx_destroy = pan_wddm_kmod_video_core_ctx_destroy,
   .fence_create = pan_wddm_fence_create,
   .fence_destroy = pan_wddm_fence_destroy,
   .fence_cpu_signal = panvk_video_kmod_fence_cpu_signal,
   .fence_cpu_wait = pan_wddm_kmod_video_core_cpu_wait,
   .fence_cpu_wait_slice = panvk_video_kmod_fence_cpu_wait_slice,
   .fence_gpu_signal = panvk_video_kmod_fence_gpu_signal,
   .fence_gpu_wait = panvk_video_kmod_fence_gpu_wait,
   .app_gpu_wait = panvk_video_kmod_app_gpu_wait,
   .app_gpu_signal = panvk_video_kmod_app_gpu_signal,
   .task_execute = panvk_video_worker_execute,
};

const char *
panvk_video_role_name(enum panvk_video_role role)
{
   switch (role) {
   case PANVK_VIDEO_ROLE_MAIN:
      return "MAIN";
   case PANVK_VIDEO_ROLE_SHADOW_MAIN:
      return "SHADOW_MAIN";
   case PANVK_VIDEO_ROLE_SHADOW_AUX:
      return "SHADOW_AUX";
   case PANVK_VIDEO_ROLE_SHADOW_ENC:
      return "SHADOW_ENC";
   default:
      return "?";
   }
}

/* 种类的名字（日志用）。越界时回 "?"。 */
static const char *
panvk_video_queue_kind_name(enum panvk_video_queue_kind kind)
{
   switch (kind) {
   case PANVK_VIDEO_QUEUE_KIND_DECODE:
      return "decode";
   case PANVK_VIDEO_QUEUE_KIND_ENCODE:
      return "encode";
   default:
      return "?";
   }
}

/* 这一类原因在本队列上是不是第一次出现。第一次写全文，此后只计数（两个线程都会
 * 调，计数按原子操作递增）。 */
static bool
panvk_video_queue_first_failure(struct panvk_video_queue *queue,
                                enum panvk_video_queue_reason reason)
{
   return p_atomic_inc_return(&queue->diag.count[reason]) == 1;
}

/* ------------------------------------------------------------------ */
/* 读数：一次提交的"排上"与它的快照                                    */
/* ------------------------------------------------------------------ */

/* 按这一笔提交填快照：段号、两条时间线对象（各取第一条，见 vk_wddm_sync.h 的说明）与
 * handed 的初值（NO：取过段号，主上下文上的包一步也没排上）。纯函数，主机单测直接核对。 */
static void
panvk_video_submit_note_fill(struct vk_wddm_sync_video_submit *note,
                             uint32_t segment,
                             const struct vk_queue_submit *submit)
{
   memset(note, 0, sizeof(*note));

   note->segment = segment;
   note->handed = VK_WDDM_VIDEO_HANDED_NO;

   if (submit->wait_count != 0) {
      const struct pan_wddm_fence *f = vk_wddm_sync_fence_of(submit->waits[0].sync);

      note->wait_count = submit->wait_count;
      note->wait_handle = f != NULL ? f->handle : 0u;
      note->wait_value = submit->waits[0].wait_value;
   }

   if (submit->signal_count != 0) {
      const struct pan_wddm_fence *f =
         vk_wddm_sync_fence_of(submit->signals[0].sync);

      note->signal_count = submit->signal_count;
      note->signal_handle = f != NULL ? f->handle : 0u;
      note->signal_value = submit->signals[0].signal_value;
   }
}

/* 把快照写进全局读数（vk_wddm_sync_activity.video_last）。读的那一侧在别的线程上逐项
 * 原子读，因此这里也逐项原子写；成组写因此在队列的互斥量里（读到的几项最多旧一步）。 */
static void
panvk_video_submit_note_store(struct panvk_video_queue *queue,
                              const struct vk_wddm_sync_video_submit *note)
{
   mtx_lock(&queue->worker.mutex);
   p_atomic_set(&vk_wddm_sync_activity.video_last.segment, note->segment);
   p_atomic_set(&vk_wddm_sync_activity.video_last.wait_count, note->wait_count);
   p_atomic_set(&vk_wddm_sync_activity.video_last.signal_count,
                note->signal_count);
   p_atomic_set(&vk_wddm_sync_activity.video_last.wait_handle,
                note->wait_handle);
   p_atomic_set(&vk_wddm_sync_activity.video_last.wait_value, note->wait_value);
   p_atomic_set(&vk_wddm_sync_activity.video_last.signal_handle,
                note->signal_handle);
   p_atomic_set(&vk_wddm_sync_activity.video_last.signal_value,
                note->signal_value);
   p_atomic_set(&vk_wddm_sync_activity.video_last.handed, note->handed);
   mtx_unlock(&queue->worker.mutex);
}

/* 推进快照的 handed（只对快照里那一段生效：期间可能已经有更晚的提交覆盖了它）。 */
static void
panvk_video_submit_handed(struct panvk_video_queue *queue, uint32_t segment,
                          enum vk_wddm_sync_video_handed handed)
{
   mtx_lock(&queue->worker.mutex);
   if (p_atomic_read(&vk_wddm_sync_activity.video_last.segment) == segment)
      p_atomic_set(&vk_wddm_sync_activity.video_last.handed, (uint32_t)handed);
   mtx_unlock(&queue->worker.mutex);
}

/* 读数：这一笔提交里既等某个对象到 V、又信号同一个对象到 V' ≤ V。
 *
 * 主上下文按序执行：第一步排的等待在前，第五步排的信号在后，两者在同一个上下文里，等
 * 待永远等不到那个信号——队列里没有任何人会解开它，内核也不会（它不是作业）。Vulkan
 * 要求这种等待由此前提交过的信号满足（VUID-vkQueueSubmit-pWaitSemaphores-03238 对二值
 * 信号量的同款约束），别的驱动上同样卡住。等待与信号一律不改，这里只在第一笔这样的提交
 * 上写一行原因，点名对象、等的值、信号的值与段号——卡住时不必再从两个数字猜。
 *
 * 回 true 表示找到了这样一对（对同一笔提交是确定性的）。 */
static bool
panvk_video_submit_self_wait(struct panvk_video_queue *queue,
                             const struct vk_queue_submit *submit,
                             uint32_t segment)
{
   for (uint32_t i = 0; i < submit->wait_count; i++) {
      const struct pan_wddm_fence *wf =
         vk_wddm_sync_fence_of(submit->waits[i].sync);

      for (uint32_t j = 0; j < submit->signal_count; j++) {
         if (submit->waits[i].sync != submit->signals[j].sync)
            continue;

         if (submit->signals[j].signal_value > submit->waits[i].wait_value)
            continue;

         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_SELF_WAIT))
            mesa_loge("panvk: video queue %p: segment %u: the application waits "
                      "for object 0x%x to reach %" PRIu64 " and signals the "
                      "same object to %" PRIu64 " in the same submission; the "
                      "wait is scheduled on the main context before that "
                      "signal, so neither of them can run (Vulkan requires the "
                      "signal to come from a submission made earlier)",
                      (const void *)queue, segment, wf != NULL ? wf->handle : 0u,
                      submit->waits[i].wait_value,
                      submit->signals[j].signal_value);
         return true;
      }
   }

   return false;
}

/* 影子角色：作业只从工作线程提交到这些上下文。 */
static bool
panvk_video_role_is_shadow(enum panvk_video_role role)
{
   return role == PANVK_VIDEO_ROLE_SHADOW_MAIN ||
          role == PANVK_VIDEO_ROLE_SHADOW_AUX ||
          role == PANVK_VIDEO_ROLE_SHADOW_ENC;
}

/* 一种队列的角色表：每项是角色与它所在的视频单元，节点序按单元号从事实里查。数组
 * 的次序即建立次序，拆按相反次序。两种队列的主上下文都是第一项。 */
struct panvk_video_role_plan_entry {
   enum panvk_video_role role;
   uint32_t unit;
};

struct panvk_video_role_plan {
   uint32_t count;
   const struct panvk_video_role_plan_entry *entries;
};

/* 解码：主上下文与主影子都在 VDPU381 的节点上；AV1 的影子在 VDPU981 的节点上，
 * 那个节点不在时这一格不建（没有 AV1 的设备照旧建解码队列）。 */
static const struct panvk_video_role_plan_entry panvk_video_decode_roles[] = {
   { PANVK_VIDEO_ROLE_MAIN, VCORE_C_UNIT_VDPU381 },
   { PANVK_VIDEO_ROLE_SHADOW_MAIN, VCORE_C_UNIT_VDPU381 },
   { PANVK_VIDEO_ROLE_SHADOW_AUX, VCORE_C_UNIT_VDPU981 },
};

/* 编码：主上下文与影子都在 VEPU580 的节点上。没有这个节点时两者都无法创建，编码族
 * 也就不报（panvk_video_enc_rules.h 的门槛），队列无法创建时写一行。 */
static const struct panvk_video_role_plan_entry panvk_video_encode_roles[] = {
   { PANVK_VIDEO_ROLE_MAIN, VCORE_C_UNIT_VEPU580 },
   { PANVK_VIDEO_ROLE_SHADOW_ENC, VCORE_C_UNIT_VEPU580 },
};

static const struct panvk_video_role_plan
   panvk_video_role_plans[PANVK_VIDEO_QUEUE_KIND_COUNT] = {
      [PANVK_VIDEO_QUEUE_KIND_DECODE] = {
         .count = ARRAY_SIZE(panvk_video_decode_roles),
         .entries = panvk_video_decode_roles,
      },
      [PANVK_VIDEO_QUEUE_KIND_ENCODE] = {
         .count = ARRAY_SIZE(panvk_video_encode_roles),
         .entries = panvk_video_encode_roles,
      },
   };

/* 一种队列的角色表。种类越界时回 NULL（建队列时已拒绝，走到这里说明调用方漏了
 * 那一步）。 */
static const struct panvk_video_role_plan *
panvk_video_role_plan_of(enum panvk_video_queue_kind kind)
{
   if ((uint32_t)kind >= PANVK_VIDEO_QUEUE_KIND_COUNT)
      return NULL;

   return &panvk_video_role_plans[kind];
}

/* 单元号在节点映射里的节点序；单元号越界或没有该单元的节点时为 0。 */
static uint32_t
panvk_video_node_of(const struct panvk_video_facts *facts, uint32_t unit)
{
   if (unit == 0 || unit > (uint32_t)VCORE_C_UNIT_COUNT)
      return 0;

   return facts->node_ordinal[unit - 1];
}

static struct pan_kmod_dev *
panvk_video_queue_kmod(struct panvk_video_queue *queue)
{
   return queue->video->kmod;
}

/* ------------------------------------------------------------------ */
/* 任务                                                                */
/* ------------------------------------------------------------------ */

/* 一段的任务：结构体与命令缓冲指针数组一次分配，失败回 NULL。分配发生在取段号与排
 * 任何包之前，失败时队列上没有任何东西要撤回。 */
static struct panvk_video_task *
panvk_video_task_create(struct panvk_video_queue *queue,
                        const struct vk_queue_submit *submit)
{
   const uint32_t count = submit->command_buffer_count;
   const size_t bytes =
      sizeof(struct panvk_video_task) +
      (size_t)count * sizeof(struct vk_command_buffer *);

   struct panvk_video_task *task =
      vk_alloc(&queue->video->device->vk.alloc, bytes, 8,
               VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   if (task == NULL)
      return NULL;

   memset(task, 0, sizeof(*task));
   list_inithead(&task->link);
   task->command_buffer_count = count;

   if (count != 0) {
      task->command_buffers =
         (struct vk_command_buffer **)(task + 1);
      typed_memcpy(task->command_buffers, submit->command_buffers, count);
   }

   return task;
}

static void
panvk_video_task_destroy(struct panvk_video_queue *queue,
                         struct panvk_video_task *task)
{
   vk_free(&queue->video->device->vk.alloc, task);
}

/* ------------------------------------------------------------------ */
/* 队列上的一次提交                                                     */
/* ------------------------------------------------------------------ */

/* 把任务接到虚线表的尾上并唤醒工作线程。任务按段号递增入队，工作线程按同一次序出队，
 * X 因此按段号顺序信号。 */
static void
panvk_video_queue_enqueue(struct panvk_video_queue *queue,
                          struct panvk_video_task *task)
{
   mtx_lock(&queue->worker.mutex);
   list_addtail(&task->link, &queue->worker.tasks);
   queue->worker.queued++;
   cnd_signal(&queue->worker.push);
   mtx_unlock(&queue->worker.mutex);
}

/* 取过段号之后某一步失败：这一段仍要入队（任务标为不执行），由工作线程按序信号 X，
 * 然后把队列置丢失。task 已经入队时不再重复入队（第 ⑤ 步失败的情形）。 */
static VkResult
panvk_video_queue_segment_failed(struct panvk_video_queue *queue,
                                 struct panvk_video_task *task,
                                 bool enqueued)
{
   if (!enqueued) {
      task->skip = true;
      panvk_video_queue_enqueue(queue, task);
   }

   /* 读数：快照说这一段没能把包都排上（卡住时读数行的 handed 一项）。 */
   panvk_video_submit_handed(queue, task->segment,
                             VK_WDDM_VIDEO_HANDED_FAILED);

   return vk_queue_set_lost(&queue->vk,
                            "video queue %p: segment %u failed, the segment is "
                            "queued and its X is signalled by the worker",
                            (const void *)queue, task->segment);
}

/* 没有命令缓冲的提交：只做 ①⑤（排应用等待与应用的信号），不取段号、不排 P/X、不
 * 入队。vkQueueWaitIdle 走的就是这一条（运行时的 QueueWaitIdle 信号一个内部二值
 * 同步，没有命令缓冲）：信号排在主上下文此前所有"等 X ≥ k"之后，等它到点即等于等到
 * 此前每一段完成。 */
static VkResult
panvk_video_queue_submit_empty(struct panvk_video_queue *queue,
                               const struct vk_queue_submit *submit)
{
   const uint64_t hcontext =
      queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].ctx.hcontext;
   const struct panvk_video_device_queue_ops *ops = queue->ops;

   if (submit->wait_count != 0) {
      VkResult wait_result =
         ops->app_gpu_wait(hcontext, submit->wait_count, submit->waits);

      if (wait_result != VK_SUCCESS) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_APP_WAIT))
            mesa_loge("panvk: video queue %p: GPU waiting %u application "
                      "semaphore(s) on the main context 0x%" PRIx64 " failed: "
                      "%d; no segment is taken (the submission has no command "
                      "buffer)",
                      (const void *)queue, submit->wait_count, hcontext,
                      (int)wait_result);
         return vk_queue_set_lost(&queue->vk,
                                  "video queue %p: application wait failed (%d)",
                                  (const void *)queue, (int)wait_result);
      }
   }

   for (uint32_t i = 0; i < submit->signal_count; i++) {
      VkResult signal_result =
         ops->app_gpu_signal(hcontext, &submit->signals[i]);

      if (signal_result != VK_SUCCESS) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_APP_SIGNAL))
            mesa_loge("panvk: video queue %p: GPU signalling application "
                      "semaphore %u (value %" PRIu64 ") on the main context "
                      "0x%" PRIx64 " failed: %d; no segment is taken (the "
                      "submission has no command buffer)",
                      (const void *)queue, i, submit->signals[i].signal_value,
                      hcontext, (int)signal_result);
         return vk_queue_set_lost(&queue->vk,
                                  "video queue %p: application signal %u failed "
                                  "(%d)",
                                  (const void *)queue, i,
                                  (int)signal_result);
      }
   }

   return VK_SUCCESS;
}

VkResult
panvk_video_queue_submit(struct vk_queue *vk_queue,
                         struct vk_queue_submit *submit)
{
   struct panvk_video_queue *queue =
      container_of(vk_queue, struct panvk_video_queue, vk);
   const struct panvk_video_device_queue_ops *ops = queue->ops;
   const uint64_t hcontext =
      queue->ctxs.slot[PANVK_VIDEO_ROLE_MAIN].ctx.hcontext;

   if (vk_queue_is_lost(&queue->vk))
      return VK_ERROR_DEVICE_LOST;

   /* 视频队列不接收稀疏绑定（队列族上没有 SPARSE_BINDING 位，运行时不会走到这里；
    * 走到时拒绝并写出三项计数）。 */
   if (vk_queue_submit_has_bind(submit)) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_SPARSE_BIND))
         mesa_loge("panvk: video queue %p: sparse binding is not accepted on a "
                   "video queue: buffer binds %u, opaque image binds %u, image "
                   "binds %u",
                   (const void *)queue, submit->buffer_bind_count,
                   submit->image_opaque_bind_count, submit->image_bind_count);
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   if (submit->command_buffer_count == 0)
      return panvk_video_queue_submit_empty(queue, submit);

   /* 任务节点在排第一步之前分配：失败时还没有排任何东西，也就没有段要信号 X。 */
   struct panvk_video_task *task =
      panvk_video_task_create(queue, submit);

   if (task == NULL)
      return panvk_error(queue->video->device, VK_ERROR_OUT_OF_HOST_MEMORY);

   /* 段号从 1 起。只有提交线程取它（Vulkan 规定同一条队列的提交由应用串行化）。 */
   const uint32_t segment = ++queue->next_segment;

   task->segment = segment;

   /* 读数：应用又提交了一段带命令缓冲的提交。与工作线程执行段的计数（
    * panvk_video_queue_worker_main）一起进"还在等"的摘要行：两个数相等且不再增加 =
    * 应用停在自己的等待上，卡点不在本队列的提交上。 */
   p_atomic_inc_return(&vk_wddm_sync_activity.video_submitted);

   /* 读数（排上）与它的快照：这一笔提交进了驱动，带的是哪些时间线点。与下面主轴里两个
    * kmod 入口的"送出"行、以及卡住时读数行里的同一份快照对上——排上了却没有"送出"行、
    * 而对象行说"已排进的最大值小于等的值"，就是停在驱动里。 */
   struct vk_wddm_sync_video_submit note;

   panvk_video_submit_note_fill(&note, segment, submit);
   panvk_video_submit_note_store(queue, &note);

   mesa_logi("panvk: video queue %p (%s): segment %u queued with %u command "
             "buffer(s): the application waits %u value(s) (first: object 0x%x "
             ">= %" PRIu64 ") and signals %u value(s) (first: object 0x%x = "
             "%" PRIu64 ")",
             (const void *)queue, panvk_video_queue_kind_name(queue->kind),
             segment, submit->command_buffer_count, note.wait_count,
             note.wait_handle, note.wait_value, note.signal_count,
             note.signal_handle, note.signal_value);

   (void)panvk_video_submit_self_wait(queue, submit, segment);

   /* ① 主上下文 GPU 等应用的等待。等待的阶段掩码不区分。 */
   if (submit->wait_count != 0) {
      VkResult wait_result =
         ops->app_gpu_wait(hcontext, submit->wait_count, submit->waits);

      if (wait_result != VK_SUCCESS) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_APP_WAIT))
            mesa_loge("panvk: video queue %p: segment %u: GPU waiting %u "
                      "application semaphore(s) on the main context 0x%" PRIx64
                      " failed: %d; the segment is queued without running and "
                      "its X is signalled",
                      (const void *)queue, segment, submit->wait_count, hcontext,
                      (int)wait_result);
         return panvk_video_queue_segment_failed(queue, task, false);
      }
   }

   /* ② 主上下文 GPU 信号 P = k */
   if (ops->fence_gpu_signal(queue->video->kmod, hcontext, &queue->fences.p,
                             segment) != 0) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_P_SIGNAL))
         mesa_loge("panvk: video queue %p: segment %u: GPU signalling P=%u on "
                   "the main context 0x%" PRIx64 " failed; the segment is "
                   "queued without running and its X is signalled",
                   (const void *)queue, segment, segment, hcontext);
      return panvk_video_queue_segment_failed(queue, task, false);
   }

   /* ③ 主上下文 GPU 等 X ≥ k */
   {
      const uint64_t point = segment;

      if (ops->fence_gpu_wait(queue->video->kmod, hcontext, 1, &queue->fences.x,
                              &point) != 0) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_X_WAIT))
            mesa_loge("panvk: video queue %p: segment %u: GPU waiting X>=%u on "
                      "the main context 0x%" PRIx64 " failed; the segment is "
                      "queued without running and its X is signalled",
                      (const void *)queue, segment, segment, hcontext);
         return panvk_video_queue_segment_failed(queue, task, false);
      }
   }

   /* ④ 任务入队 */
   panvk_video_queue_enqueue(queue, task);

   /* ⑤ 主上下文 GPU 信号应用的信号。已经入队的段不再标为不执行：工作线程可能已经
    * 取走它，信号 X 仍然恰好一次。 */
   for (uint32_t i = 0; i < submit->signal_count; i++) {
      VkResult signal_result =
         ops->app_gpu_signal(hcontext, &submit->signals[i]);

      if (signal_result != VK_SUCCESS) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_APP_SIGNAL))
            mesa_loge("panvk: video queue %p: segment %u: GPU signalling "
                      "application semaphore %u (value %" PRIu64 ") on the main "
                      "context 0x%" PRIx64 " failed: %d; the segment is already "
                      "queued, its X is signalled",
                      (const void *)queue, segment, i,
                      submit->signals[i].signal_value, hcontext,
                      (int)signal_result);
         return panvk_video_queue_segment_failed(queue, task, true);
      }
   }

   /* ⑤ 之后主上下文 GPU 信号这一段的应用信号 A = k。它排在应用的每一条信号之后：
    * A ≥ k 因此表示本段的每一条应用信号都排上并执行了。工作线程在信号 X 之后等它
    *（见 panvk_video_queue_wait_app_signal）：应用拿回本段工作的唯一通路是这些信号，
    * 主上下文没有走到这里时没有任何人再看这一段，应用会停在自己的 vkWaitForFences 上
    * 等到步骤超时。 */
   if (ops->fence_gpu_signal(queue->video->kmod, hcontext, &queue->fences.app,
                             segment) != 0) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_APP_SIGNAL))
         mesa_loge("panvk: video queue %p: segment %u: GPU signalling the "
                   "segment's application fence A=%u on the main context 0x%"
                   PRIx64 " failed; the segment is already queued, its X is "
                   "signalled", (const void *)queue, segment, segment, hcontext);
      return panvk_video_queue_segment_failed(queue, task, true);
   }

   /* 读数（送出）：五步都排到了主上下文上，任务已入队。卡住时读数行据此说"这一笔的包都
    * 在主上下文上"，再由对象行判那个值有没有排进去。 */
   panvk_video_submit_handed(queue, segment, VK_WDDM_VIDEO_HANDED_YES);

   return VK_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* 工作线程                                                            */
/* ------------------------------------------------------------------ */

/* 调用线程就是本队列的工作线程。工作线程一侧的入口（写表提交、取命令缓冲）只许在
 * 任务里调：别的线程调用会让工作线程与提交线程同时用一个上下文。 */
static bool
panvk_video_queue_on_worker(struct panvk_video_queue *queue, const char *what)
{
   if (queue->worker.thread_created &&
       thrd_equal(thrd_current(), queue->worker.thread))
      return true;

   if (panvk_video_queue_first_failure(
          queue, PANVK_VIDEO_QUEUE_REASON_NOT_WORKER))
      mesa_loge("panvk: video queue %p: cannot %s: this entry runs on the worker "
                "thread only (the call is not on the worker thread)",
                (const void *)queue, what);

   return false;
}

/* 拆队列或设备丢失之后，工作线程不再等下去。两样都看：队列丢失经 vk_queue_set_lost
 * 同时把设备的丢失计数加一，因此核设备是否丢失也覆盖队列已丢失的情形。 */
static bool
panvk_video_queue_worker_should_stop(struct panvk_video_queue *queue)
{
   if (p_atomic_read(&queue->worker.accepting) == 0)
      return true;

   return vk_device_is_lost_no_report(&queue->video->device->vk);
}

/* 一次等待的上限（毫秒），主机单测可缩短（见 panvk_video_queue_test_wait_limit）。 */
static uint32_t wait_limit_override_ms;

/* CPU 等 fence 到 point，等满一次等待的上限就回 -ETIMEDOUT。
 *
 * 分片等（PANVK_VIDEO_QUEUE_WAIT_SLICE_MS 一片），每片之后核一次设备丢失，
 * stop_on_teardown 为真时还核一次队列是否在拆除。回 0 到点；-ETIMEDOUT 等满上限；
 * -ENODEV 设备丢失；-ECANCELED 队列在拆除（值也不会再来，但应用已在拆，不写原因）；
 * 其它非 0 是分片入口的返回。point 为 0 时不等。
 *
 * 为什么要有上限：视频栅栏的值由内核在作业之后写、由工作线程在段起点上写。作业没有
 * 执行（例如它前面在视频上下文上排的那份分页等待没有完成）时这个值永远不来，再等
 * 下去没有任何一件事能改变它：开发板上的表现是应用停在 vkWaitForFences 上、内核
 * 日志里没有故障行与超时恢复行，整条切片等到步骤超时被强杀。等满上限按超时回报，
 * 把"停在哪一个等待上"写进日志，应用的等待拿到 VK_ERROR_DEVICE_LOST。 */
static int
panvk_video_queue_wait_points(struct panvk_video_queue *queue,
                              const struct pan_wddm_fence *fence, uint64_t point,
                              bool stop_on_teardown)
{
   if (point == 0u)
      return 0;

   const uint32_t limit_ms =
      wait_limit_override_ms != 0 ? wait_limit_override_ms
                                  : (uint32_t)PANVK_VIDEO_WAIT_LIMIT_MS;
   const int64_t start = os_time_get_nano();
   const int64_t limit = (int64_t)limit_ms * 1000000ll;

   for (;;) {
      if (pan_wddm_fence_read(fence) >= point)
         return 0;

      if (stop_on_teardown && panvk_video_queue_worker_should_stop(queue))
         return -ECANCELED;

      if (vk_device_is_lost_no_report(&queue->video->device->vk))
         return -ENODEV;

      /* 一片的绝对时刻 = 现在 + 分片长度，但不越过上限。到期回 -ETIMEDOUT，
       * 不算失败。 */
      const int64_t now = os_time_get_nano();
      const int64_t waited = now - start;

      if (waited >= limit)
         return -ETIMEDOUT;

      int64_t slice = now + (int64_t)PANVK_VIDEO_QUEUE_WAIT_SLICE_MS * 1000000ll;

      if (slice > start + limit)
         slice = start + limit;

      const int ret = queue->ops->fence_cpu_wait_slice(
         panvk_video_queue_kmod(queue), fence, point, (uint64_t)slice);

      if (ret == 0)
         return 0;

      if (ret != -ETIMEDOUT)
         return ret;
   }
}

void
panvk_video_queue_test_wait_limit(uint32_t limit_ms)
{
   wait_limit_override_ms = limit_ms;
}

int
panvk_video_queue_wait_fence(struct panvk_video_queue *queue,
                             const struct pan_wddm_fence *fence, uint64_t point,
                             const char *where)
{
   const char *w = where != NULL ? where : "video";

   if (queue == NULL)
      return -1;

   const int ret = panvk_video_queue_wait_points(queue, fence, point, false);

   if (ret == 0) {
      /* CPU 等的对象已经到点：把排着的缓存维护发出去（Windows 上经 Escape 0xE12），
       * 调用方随后读到的就是 GPU 写完的内存。没有排着的操作时什么都不做。 */
      pan_kmod_flush_bo_map_syncs(panvk_video_queue_kmod(queue));
      return 0;
   }

   if (ret == -ENODEV)
      return ret;

   if (ret == -ETIMEDOUT) {
      const uint32_t limit_ms = wait_limit_override_ms != 0
                                   ? wait_limit_override_ms
                                   : (uint32_t)PANVK_VIDEO_WAIT_LIMIT_MS;

      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT))
         mesa_loge("panvk: video queue %p: waiting for %s to reach fence "
                   "%" PRIu64 " did not finish within %u ms: the fence reads "
                   "%" PRIu64 " and no submission of this device can move it "
                   "any more (the job either never ran or its fence signal "
                   "never executed); the queue is lost and the wait returns a "
                   "failure instead of hanging",
                   (const void *)queue, w, point, limit_ms,
                   pan_wddm_fence_read(fence));
      vk_queue_set_lost(&queue->vk,
                        "video queue %p: %s did not reach fence %" PRIu64
                        " within %u ms",
                        (const void *)queue, w, point, limit_ms);
      return -ETIMEDOUT;
   }

   if (panvk_video_queue_first_failure(
          queue, PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT))
      mesa_loge("panvk: video queue %p: waiting for %s to reach fence "
                "%" PRIu64 " failed: %d",
                (const void *)queue, w, point, ret);

   return ret;
}

/* CPU 等本段的段起点 P ≥ segment。先读栅栏，已到点时不进等待；未到点时等一片
 *（100 毫秒），每片之后核一次拆除与设备丢失。回 false 表示这一段不再等：任务不执行，
 * X 仍然信号（拆除与设备丢失时不能无限等，拆队列要等工作线程结束；P 等满一次等待的
 * 上限时同样不再等，见 panvk_video_queue_wait_points）。 */
static bool
panvk_video_queue_wait_segment_start(struct panvk_video_queue *queue,
                                     uint32_t segment)
{
   const int ret = panvk_video_queue_wait_points(queue, &queue->fences.p,
                                                 segment, true);

   if (ret == 0)
      return true;

   if (ret == -ECANCELED || ret == -ENODEV)
      return false;

   if (ret != -ETIMEDOUT) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_P_WAIT))
         mesa_loge("panvk: video queue %p: segment %u: CPU waiting P>=%u failed: "
                   "%d; the segment is not run and its X is signalled",
                   (const void *)queue, segment, segment, ret);
      return false;
   }

   if (panvk_video_queue_first_failure(
          queue, PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT))
      mesa_loge("panvk: video queue %p: segment %u: waiting for P>=%u did not "
                "finish in time (P reads %" PRIu64 "): the segment is not run "
                "and its X is signalled; the queue is lost",
                (const void *)queue, segment, segment,
                pan_wddm_fence_read(&queue->fences.p));
   vk_queue_set_lost(&queue->vk,
                    "video queue %p: segment %u: P did not reach %u in time",
                    (const void *)queue, segment, segment);
   return false;
}

/* CPU 信号 X = segment。只有工作线程信号 X（拆除前的排空也在工作线程里），因此这里
 * 不再与别的线程比"已发出的最大段号"；仍按记录的最大值核对一次，保证不换成更小的
 * 值。失败写一行：主上下文此时停在"等 X ≥ k"上，信号失败只能置队列丢失。 */
static void
panvk_video_queue_signal_done(struct panvk_video_queue *queue, uint32_t segment)
{
   if (segment <= queue->x_signalled)
      return;

   queue->x_signalled = segment;

   const int ret = queue->ops->fence_cpu_signal(panvk_video_queue_kmod(queue),
                                                &queue->fences.x, segment);

   if (ret != 0) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_X_SIGNAL))
         mesa_loge("panvk: video queue %p: segment %u: CPU signalling X=%u "
                   "failed: %d; the main context waits this point forever",
                   (const void *)queue, segment, segment, ret);
      vk_queue_set_lost(&queue->vk,
                        "video queue %p: CPU signalling X=%u failed (%d)",
                        (const void *)queue, segment, ret);
   }
}

/* CPU 等这一段的应用信号 A ≥ segment（工作线程在信号 X 之后调）。应用拿回本段工作
 * 的唯一通路是主上下文上第 ⑤ 步排的那些信号：它们排在"等 X ≥ k"之后，X 信号出去
 * 之后主上下文才会走到它们。这一段的应用信号没有走到时，队列里没有任何人再看这一段，
 * 应用停在自己的 vkWaitForFences／vkWaitSemaphores 上，直到步骤超时被强杀——等下去
 * 没有任何一件事能把它变来，因此等满一次等待的上限（见 panvk_video_queue_wait_points）
 * 就写一行原因、置队列丢失（应用随后的等待在 vk_wddm_sync 一侧的分片里看到设备丢失，
 * 拿到 VK_ERROR_DEVICE_LOST）。
 *
 * 拆除与设备丢失时直接返回：那两种情形下丢下这一段，X 已经信号，应用也不该再等。 */
static void
panvk_video_queue_wait_app_signal(struct panvk_video_queue *queue,
                                  uint32_t segment)
{
   const int ret = panvk_video_queue_wait_points(queue, &queue->fences.app,
                                                 segment, true);

   if (ret == 0 || ret == -ECANCELED || ret == -ENODEV)
      return;

   if (ret != -ETIMEDOUT) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT))
         mesa_loge("panvk: video queue %p: segment %u: CPU waiting for the "
                   "segment's application signal failed: %d",
                   (const void *)queue, segment, ret);
      return;
   }

   if (panvk_video_queue_first_failure(
          queue, PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT))
      mesa_loge("panvk: video queue %p: segment %u: the main context did not "
                "reach the segment's application signal in time (A reads %"
                PRIu64 "): the application's wait for this segment can never "
                "be satisfied; the queue is lost",
                (const void *)queue, segment,
                pan_wddm_fence_read(&queue->fences.app));
   vk_queue_set_lost(&queue->vk,
                     "video queue %p: segment %u: the application signal did "
                     "not run in time", (const void *)queue, segment);
}

/* ------------------------------------------------------------------ */
/* 查询与事件（查询池的写入口径见 panvk_vX_query_pool.c）              */
/* ------------------------------------------------------------------ */

/* 每类拒绝在进程里第一次出现时写全文，此后只计数（各条队列的工作线程都会进来，
 * 计数按原子操作递增）。 */
static uint32_t query_store_refused;
static uint32_t query_scope_overflow;
static uint32_t query_end_unmatched;
static uint32_t query_begin_left_open;
static uint32_t event_call_failed;
static uint32_t event_status_failed;
static uint32_t wait_events_abandoned;

static bool
panvk_video_first(uint32_t *counter)
{
   return p_atomic_inc_return(counter) == 1;
}

static unsigned
panvk_video_queue_arch(const struct panvk_video_queue *queue)
{
   return pan_arch(queue->video->kmod->props.gpu_id);
}

/* 一条结果的状态：公共层的结局是 OK 时写 COMPLETE，其余写
 * ERROR。还没执行过（NONE，例如换算块缺失）同样按 ERROR：视频队列上这类记录不
 * 会产生结果。 */
static int32_t
panvk_video_decode_status(const struct panvk_video_cmd_decode *decode)
{
   return panvk_video_decode_record_result(decode) ==
                 PANVK_VIDEO_DEC_RECORD_COMPLETE
             ? (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR
             : (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR;
}

/* 写一条结果状态查询（工作线程执行 RESET_QUERY 之外的查询命令时调）。拒绝的原因
 * 由按架构的一侧写出（池子为空、类型不是结果状态查询、查询号越界）。 */
static void
panvk_video_query_store(struct panvk_video_queue *queue, VkQueryPool pool,
                        uint32_t query, int32_t status)
{
   int ret = -1;

   panvk_arch_dispatch_ret(panvk_video_queue_arch(queue), query_video_store, ret,
                           pool, query, status);

   if (ret != 0 && panvk_video_first(&query_store_refused))
      mesa_loge("panvk: video queue %p: writing query %u of pool %p is refused "
                "(the query pool side wrote the reason); the query stays "
                "unavailable",
                (const void *)queue, query, (const void *)pool);
}

/* 编码一侧的一次编码命令给查询的反馈值：换算块头里的三项（码流偏移、写进缓冲的
 * 字节数、覆盖位）。范围内一条编码命令都没有时三项为 0。 */
struct panvk_video_query_feedback {
   uint32_t offset;
   uint32_t bytes;
   uint32_t override_bits;
};

/* 写一条编码一侧的查询（工作线程执行编码记录的内联查询与 END_QUERY 时调）：结果
 * 状态查询写状态，编码反馈查询另写反馈报告。拒绝的原因由按架构的一侧写出。 */
static void
panvk_video_query_store_encode(struct panvk_video_queue *queue, VkQueryPool pool,
                               uint32_t query, int32_t status,
                               const struct panvk_video_query_feedback *feedback)
{
   int ret = -1;

   panvk_arch_dispatch_ret(panvk_video_queue_arch(queue), query_video_store_encode,
                           ret, pool, query, status, feedback->offset,
                           feedback->bytes, feedback->override_bits);

   if (ret != 0 && panvk_video_first(&query_store_refused))
      mesa_loge("panvk: video queue %p: writing query %u of pool %p is refused "
                "(the query pool side wrote the reason); the query stays "
                "unavailable",
                (const void *)queue, query, (const void *)pool);
}

/* 清一段查询的可用标志（视频队列上的 RESET_QUERY 记录）。原因同上一项。 */
static void
panvk_video_query_reset(struct panvk_video_queue *queue, VkQueryPool pool,
                        uint32_t first_query, uint32_t query_count)
{
   int ret = -1;

   panvk_arch_dispatch_ret(panvk_video_queue_arch(queue), query_video_reset, ret,
                           pool, first_query, query_count);
   (void)ret; /* 拒绝的计数在按架构的一侧 */
}

/* 事件的内存 CPU 可写，SET_EVENT／RESET_EVENT 按 CPU 侧的 vkSetEvent／
 * vkResetEvent 同一写法写：经设备分派表的同一入口，工作线程
 * 因此与应用的 CPU 调用走一份代码。 */
static VkDevice
panvk_video_queue_device_handle(struct panvk_video_queue *queue)
{
   return panvk_device_to_handle(queue->video->device);
}

static void
panvk_video_event_set(struct panvk_video_queue *queue, VkEvent event)
{
   const VkResult result = queue->video->device->vk.dispatch_table.SetEvent(
      panvk_video_queue_device_handle(queue), event);

   if (result != VK_SUCCESS && panvk_video_first(&event_call_failed))
      mesa_loge("panvk: video queue %p: vkSetEvent on event %p failed: %d; "
                "the command continues (a lost device stops the following "
                "commands)",
                (const void *)queue, (const void *)event, (int)result);
}

static void
panvk_video_event_reset(struct panvk_video_queue *queue, VkEvent event)
{
   const VkResult result = queue->video->device->vk.dispatch_table.ResetEvent(
      panvk_video_queue_device_handle(queue), event);

   if (result != VK_SUCCESS && panvk_video_first(&event_call_failed))
      mesa_loge("panvk: video queue %p: vkResetEvent on event %p failed: %d; "
                "the command continues (a lost device stops the following "
                "commands)",
                (const void *)queue, (const void *)event, (int)result);
}

/* WAIT_EVENTS：工作线程轮询（1 毫秒一次，先读后睡）。回 0 全部到点；-ENODEV 设备
 * 丢失；-1 队列在拆除（不再无限等下去，X 仍然信号）。不占 vkQueueSubmit 的调用
 * 线程。 */
static int
panvk_video_event_wait(struct panvk_video_queue *queue, uint32_t count,
                       const VkEvent *events)
{
   const VkDevice device = panvk_video_queue_device_handle(queue);
   const struct vk_device_dispatch_table *dispatch =
      &queue->video->device->vk.dispatch_table;

   for (;;) {
      bool all_set = true;

      for (uint32_t i = 0; i < count; i++) {
         const VkResult status = dispatch->GetEventStatus(device, events[i]);

         if (status == VK_EVENT_SET)
            continue;

         if (status != VK_EVENT_RESET &&
             panvk_video_first(&event_status_failed))
            mesa_loge("panvk: video queue %p: reading the status of event %p "
                      "failed: %d; the command keeps polling and stops if the "
                      "device is lost",
                      (const void *)queue, (const void *)events[i], (int)status);

         all_set = false;
         break;
      }

      if (all_set)
         return 0;

      if (vk_device_is_lost_no_report(&queue->video->device->vk))
         return -ENODEV;

      if (panvk_video_queue_worker_should_stop(queue)) {
         if (panvk_video_first(&wait_events_abandoned))
            mesa_logw("panvk: video queue %p: waiting %u event(s) is abandoned "
                      "because the queue is torn down; the segment's X is "
                      "signalled",
                      (const void *)queue, count);
         return -1;
      }

      /* 1 毫秒：先读后睡，事件由别的线程置位时下一次读即看到 */
      os_time_sleep(1000);
   }
}

static int
panvk_video_queue_worker_main(void *data)
{
   struct panvk_video_queue *queue = data;
   struct pan_kmod_dev *kmod = panvk_video_queue_kmod(queue);

   (void)kmod;

   for (;;) {
      mtx_lock(&queue->worker.mutex);
      while (list_is_empty(&queue->worker.tasks) &&
             p_atomic_read(&queue->worker.accepting) != 0) {
         if (cnd_wait(&queue->worker.push, &queue->worker.mutex) == thrd_error) {
            mtx_unlock(&queue->worker.mutex);
            /* 内部 GPU 队列在工作线程上建，也在这里拆（线程退出之前） */
            panvk_video_gpu_destroy(queue);
            vk_queue_set_lost(&queue->vk,
                              "video queue %p: the worker's condition variable "
                              "failed",
                              (const void *)queue);
            return 1;
         }
      }

      if (list_is_empty(&queue->worker.tasks)) {
         /* 不再接收且已排空：线程结束。内部 GPU 队列在工作线程上建，也在线程结束
          * 之前拆（它挂进设备队列链表的时刻与 vkDeviceWaitIdle 的遍历并发，拆之前
          * 挂回由 panvk_video_gpu_destroy 做）。 */
         mtx_unlock(&queue->worker.mutex);
         panvk_video_gpu_destroy(queue);
         break;
      }

      struct panvk_video_task *task =
         list_first_entry(&queue->worker.tasks, struct panvk_video_task, link);

      list_del(&task->link);
      queue->worker.queued--;
      const bool teardown = p_atomic_read(&queue->worker.accepting) == 0;
      mtx_unlock(&queue->worker.mutex);

      /* 执行：任务没标不执行、队列没在拆除、设备没丢失，并且等到了本段的 P。拆除时
       * 仍在排队的段不再执行（应用应在拆设备之前等空闲），只按序信号 X。 */
      bool run = !task->skip && !teardown &&
                 !vk_device_is_lost_no_report(&queue->video->device->vk);

      if (run)
         run = panvk_video_queue_wait_segment_start(queue, task->segment);

      if (run) {
         const int ret = queue->ops->task_execute(queue, task);

         /* 读数：这一段真的执行了（与提交一侧的 video_submitted 成对，见提交的说明） */
         p_atomic_inc_return(&vk_wddm_sync_activity.video_run);
         panvk_video_submit_handed(queue, task->segment,
                                   VK_WDDM_VIDEO_HANDED_RAN);

         if (ret != 0) {
            if (panvk_video_queue_first_failure(
                   queue, PANVK_VIDEO_QUEUE_REASON_TASK_FAILED))
               mesa_loge("panvk: video queue %p: segment %u: running the task "
                         "failed: %d; X is signalled and the following segments "
                         "still run",
                         (const void *)queue, task->segment, ret);
         }

         queue->tasks_run++;
      }

      panvk_video_queue_signal_done(queue, task->segment);

      /* 主上下文上的 ⑤ 排在"等 X ≥ k"之后，X 信号出去之后它才会走到，因此这一段
       * 的应用信号的等待排在信号 X 之后。只有执行过的段才有 ⑤ 可等：跳过、拆除与
       * 设备丢失的段没有排应用的信号，只信号 X。 */
      if (run)
         panvk_video_queue_wait_app_signal(queue, task->segment);

      panvk_video_task_destroy(queue, task);
   }

   return 0;
}

/* 一次执行里同时在进行的 BEGIN_QUERY／END_QUERY 范围。Vulkan 规定同一命令缓冲上
 * 同类型的查询不能同时进行（VUID-vkCmdBeginQuery-queryPool-01922），正常用法下只有
 * 一项（结果状态查询）；留几格给不同类型同时进行的情形，超出时写一行、丢弃后面的
 * BEGIN。 */
#define PANVK_VIDEO_QUERY_SCOPES 4

struct panvk_video_query_scope {
   VkQueryPool pool;
   uint32_t query;
   /* 范围内解码与编码命令的合并结局：有一条 ERROR 即为 ERROR；一条也没有时是
    * COMPLETE。 */
   int32_t status;
   /* rk3588gpu-win：范围内最后一条编码命令给的反馈值（编码反馈查询用；
    * 范围内没有编码命令时为 0）。 */
   struct panvk_video_query_feedback feedback;
};

/* 一段任务里的视频命令：按命令缓冲、按记录的次序解释。记录的种类与载荷在
 * panvk_video_cmd.h；BEGIN_CODING 建立编码范围（本段内的会话），CONTROL 交给按会话
 * 种类选的一段（解码只认 RESET，编码另有码率与质量级别），DECODE 交给
 * panvk_video_decode.c 的八步，ENCODE 交给 panvk_video_enc_exec.c 的十四步。查询与
 * 事件在下面各一项：RESET_QUERY 清可用标志；BEGIN_QUERY／END_QUERY 之间的解码与编码
 * 结局在 END_QUERY 时写；两条记录自己的内联查询在执行完这条命令后即写；
 * SET_EVENT／RESET_EVENT 按 CPU 侧的同一写法写事件；WAIT_EVENTS 在 CPU 上轮询。屏障
 * 只留作按序的占位，不做事。
 *
 * 不是视频命令缓冲的一条（3D 命令缓冲）原样跳过：它们由 3D 队列执行，不在这条
 * 视频队列上。 */
static int
panvk_video_worker_run_cmd_buffer(struct panvk_video_queue *queue,
                                  struct vk_command_buffer *vk_cmd)
{
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_session *session = NULL;
   struct panvk_video_query_scope scopes[PANVK_VIDEO_QUERY_SCOPES];
   uint32_t scope_count = 0;
   const struct panvk_video_cmd_record *record;

   if (vk_cmd == NULL || vk_cmd->ops != &panvk_video_cmd_buffer_ops)
      return 0;
   cmd = (struct panvk_video_cmd_buffer *)vk_cmd;

   for (record = cmd->records.head; record != NULL; record = record->next) {
      switch (record->kind) {
      case PANVK_VIDEO_CMD_BEGIN_CODING: {
         const struct panvk_video_cmd_begin_coding *begin =
            panvk_video_cmd_record_payload(record);

         session = begin->session != VK_NULL_HANDLE
                      ? (struct panvk_video_session *)vk_video_session_from_handle(
                           begin->session)
                      : NULL;
         if (panvk_video_decode_begin(queue, session) != 0)
            return -ENODEV;
         break;
      }
      case PANVK_VIDEO_CMD_CONTROL: {
         const struct panvk_video_cmd_control *control =
            panvk_video_cmd_record_payload(record);
         int ret;

         /* 编码会话的 CONTROL 在 panvk_video_enc_exec.c：RESET 把码率状态置回初值、
          * 清空参考状态；ENCODE_RATE_CONTROL 把记录的码率状态换算成编码库的配置写进
          * 会话；ENCODE_QUALITY_LEVEL 只有 0 级，不做事。解码会话照旧只认 RESET。 */
         if (session != NULL && session->enc != NULL)
            ret = panvk_video_enc_control(queue, session, control);
         else
            ret = panvk_video_decode_control(queue, session,
                                             (uint32_t)control->flags, 0u);
         if (ret != 0)
            return -ENODEV;
         break;
      }
      case PANVK_VIDEO_CMD_DECODE: {
         const struct panvk_video_cmd_decode *decode =
            panvk_video_cmd_record_payload(record);
         const int ret = panvk_video_decode_frame(queue, session, decode);

         /* 设备丢失：本段后面的命令不再执行（工作线程仍然信号 X） */
         if (ret != 0)
            return ret;

         {
            const int32_t status = panvk_video_decode_status(decode);
            uint32_t i;

            /* 内联查询（VkVideoInlineQueryInfoKHR）：录制时按一条解码命令一个操作
             * 记下了查询池、首个查询与个数，执行完这条命令即写。 */
            if (decode->query.present) {
               for (i = 0; i < decode->query.count; i++)
                  panvk_video_query_store(queue, decode->query.pool,
                                          decode->query.first + i, status);
            }

            /* BEGIN_QUERY 与 END_QUERY 之间的解码：结局并入范围内每条查询 */
            if (status != (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR) {
               for (i = 0; i < scope_count; i++)
                  scopes[i].status = status;
            }
         }
         break;
      }
      case PANVK_VIDEO_CMD_END_CODING:
         session = NULL;
         break;
      case PANVK_VIDEO_CMD_ENCODE: {
         const struct panvk_video_cmd_encode *encode =
            panvk_video_cmd_record_payload(record);
         const int ret = panvk_video_encode_frame(queue, session, encode);

         /* 设备丢失：本段后面的命令不再执行（工作线程仍然信号 X） */
         if (ret != 0)
            return ret;

         {
            const int32_t status = panvk_video_encode_status(encode);
            struct panvk_video_query_feedback feedback = { 0 };
            struct panvk_video_enc_exec_head head;
            uint32_t i;

            /* 反馈值取自记录的执行上下文（换算块的头，执行一帧时写），不另算：
             * 码流偏移恒为 0，字节数是结果判定给的片 NAL 字节数，覆盖位是录制时比
             * 出来的位掩码。记录没有换算块时三项为 0，状态同样是 ERROR。 */
            if (panvk_video_encode_feedback(encode, &head)) {
               feedback.offset = head.feedback_offset;
               feedback.bytes = head.feedback_bytes;
               feedback.override_bits = head.override_bits;
            }

            /* 内联查询与解码一侧同一写法：录制时按一条编码命令一个操作记下了查询池、
             * 首个查询与个数，执行完这条命令即写（结局已在执行一侧写进记录的执行上下
             * 文，因此这里写在它之后）。 */
            if (encode->query.present) {
               for (i = 0; i < encode->query.count; i++)
                  panvk_video_query_store_encode(queue, encode->query.pool,
                                                 encode->query.first + i, status,
                                                 &feedback);
            }

            /* BEGIN_QUERY 与 END_QUERY 之间的编码：结局与反馈值并入范围内每条
             * 查询（反馈值取最后一条编码命令的，编码反馈查询每条查询只有一份结果）。 */
            for (i = 0; i < scope_count; i++) {
               if (status != (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR)
                  scopes[i].status = status;
               scopes[i].feedback = feedback;
            }
         }
         break;
      }
      case PANVK_VIDEO_CMD_SET_EVENT: {
         const struct panvk_video_cmd_set_event *set_event =
            panvk_video_cmd_record_payload(record);

         panvk_video_event_set(queue, set_event->event);
         break;
      }
      case PANVK_VIDEO_CMD_RESET_EVENT: {
         const struct panvk_video_cmd_reset_event *reset_event =
            panvk_video_cmd_record_payload(record);

         panvk_video_event_reset(queue, reset_event->event);
         break;
      }
      case PANVK_VIDEO_CMD_WAIT_EVENTS: {
         const struct panvk_video_cmd_wait_events *wait =
            panvk_video_cmd_record_payload(record);
         const int ret =
            panvk_video_event_wait(queue, wait->event_count, wait->events);

         /* 设备丢失或队列在拆除：本段后面的命令不再执行，X 仍然信号 */
         if (ret != 0)
            return ret;
         break;
      }
      case PANVK_VIDEO_CMD_RESET_QUERY: {
         const struct panvk_video_cmd_reset_query *reset_query =
            panvk_video_cmd_record_payload(record);

         panvk_video_query_reset(queue, reset_query->pool,
                                 reset_query->first_query,
                                 reset_query->query_count);
         break;
      }
      case PANVK_VIDEO_CMD_BEGIN_QUERY: {
         const struct panvk_video_cmd_begin_query *begin_query =
            panvk_video_cmd_record_payload(record);

         if (scope_count == PANVK_VIDEO_QUERY_SCOPES) {
            if (panvk_video_first(&query_scope_overflow))
               mesa_logw("panvk: video command buffer %p: vkCmdBeginQuery(pool "
                         "%p, query %u) is ignored: %u queries are already "
                         "active, more than this queue tracks at once; the "
                         "query stays unavailable",
                         (const void *)cmd, (const void *)begin_query->pool,
                         begin_query->query, (unsigned)PANVK_VIDEO_QUERY_SCOPES);
            break;
         }

         scopes[scope_count++] = (struct panvk_video_query_scope){
            .pool = begin_query->pool,
            .query = begin_query->query,
            .status = (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
         };
         break;
      }
      case PANVK_VIDEO_CMD_END_QUERY: {
         const struct panvk_video_cmd_end_query *end_query =
            panvk_video_cmd_record_payload(record);
         uint32_t i;

         for (i = 0; i < scope_count; i++) {
            if (scopes[i].pool == end_query->pool &&
                scopes[i].query == end_query->query)
               break;
         }

         if (i == scope_count) {
            /* 没有配对的 BEGIN：应用违反了"查询必须处于进行中"
             * （VUID-vkCmdEndQuery-None-01923）。不写结果，写一行原因。 */
            if (panvk_video_first(&query_end_unmatched))
               mesa_logw("panvk: video command buffer %p: vkCmdEndQuery(pool "
                         "%p, query %u) has no matching vkCmdBeginQuery in this "
                         "command buffer; the query stays unavailable",
                         (const void *)cmd, (const void *)end_query->pool,
                         end_query->query);
            break;
         }

         panvk_video_query_store_encode(queue, scopes[i].pool, scopes[i].query,
                                        scopes[i].status,
                                        &scopes[i].feedback);

         /* 取出这一项：把最后一项挪过来，保持次序无关 */
         scopes[i] = scopes[--scope_count];
         break;
      }
      default:
         break;
      }
   }

   /* 命令缓冲结束时还有进行中的查询：应用违反了同一对规则。结果不写，写一行。 */
   if (scope_count != 0 && panvk_video_first(&query_begin_left_open))
      mesa_logw("panvk: video command buffer %p: %u quer(ies) began with "
                "vkCmdBeginQuery are still active at the end of the command "
                "buffer; no result is written for them",
                (const void *)cmd, scope_count);

   return 0;
}

int
panvk_video_worker_execute(struct panvk_video_queue *queue,
                           const struct panvk_video_task *task)
{
   uint32_t i;

   if (queue == NULL || task == NULL)
      return -1;

   for (i = 0; i < task->command_buffer_count; i++) {
      const int ret =
         panvk_video_worker_run_cmd_buffer(queue, task->command_buffers[i]);

      if (ret != 0)
         return ret;
   }
   return 0;
}

/* 只供单测：按任务执行函数运行一段（panvk_video_dec.h 的声明；单测是 C++ 文件，
 * panvk_video_queue.h 没有 extern "C"，这里经 C 的一份入口到同一条路）。 */
int
panvk_video_decode_test_run(struct panvk_video_queue *queue,
                            const struct panvk_video_task *task)
{
   return panvk_video_worker_execute(queue, task);
}

/* 只供主机单测的写表提交假入口：NULL 时走 kmod 的一层（见下面的提交函数）。 */
static panvk_video_queue_test_submit_fn panvk_video_queue_submit_hook;

void
panvk_video_queue_test_submit_hook(panvk_video_queue_test_submit_fn fn)
{
   panvk_video_queue_submit_hook = fn;
}

/* 两个提交入口的共同部分：线程与角色的核对、分页点的交接与一次提交。table_bytes 由
 * 调用方给（解码一侧按单元的私有数据长度、编码一帧是 16408 字节），原样交给 kmod
 * 一层的同一字段。 */
static int
panvk_video_worker_submit_table(struct panvk_video_queue *queue,
                                enum panvk_video_role role, const void *table,
                                uint32_t table_bytes, uint32_t frame,
                                uint32_t slot, const char *tag,
                                uint64_t *out_fence)
{
   if (out_fence != NULL)
      *out_fence = 0;

   if (queue == NULL)
      return -EINVAL;

   if (!panvk_video_queue_on_worker(queue, "submit a frame to a shadow context"))
      return -EINVAL;

   /* 角色号越界时按"不在计划里"处理，不按下标取槽位 */
   if ((uint32_t)role >= PANVK_VIDEO_ROLE_COUNT) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_ROLE_ABSENT))
         mesa_loge("panvk: video queue %p: cannot submit a frame to role %d: "
                   "the role index is out of range (0..%u)",
                   (const void *)queue, (int)role,
                   (uint32_t)PANVK_VIDEO_ROLE_COUNT - 1u);
      return -EINVAL;
   }

   const struct panvk_video_ctx_slot *ctx_slot = &queue->ctxs.slot[role];

   if (!panvk_video_role_is_shadow(role) || !ctx_slot->created) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_ROLE_ABSENT))
         mesa_loge("panvk: video queue %p: cannot submit a frame to role %s "
                   "(node %u, unit %u): this role is not in the %s queue's plan "
                   "(only the shadow contexts take frames)",
                   (const void *)queue, panvk_video_role_name(role),
                   ctx_slot->node_ordinal, ctx_slot->unit,
                   panvk_video_queue_kind_name(queue->kind));
      return -EINVAL;
   }

   struct pan_wddm_kmod_video_core_ctx *ctx = &queue->ctxs.slot[role].ctx;
   struct panvk_video_device *video = queue->video;

   /* 这一帧交给 VEPU580 / VDPU381 之前，先把排着的缓存维护发出去：视频的输入
    * 图像、重建帧与写表都在写合并（WB）映射上由 CPU 写过，GPU 读之前必须写回，
    * 否则读到的是处理器缓存里的旧内容（Windows 上经 Escape 0xE12 做，见
    * pan_wddm_kmod.c 的 wddm_flush_bo_map_syncs）。没有排着的操作时这一句什么都不
    * 做（pan_kmod_flush_bo_map_syncs 先看队列是否为空）。 */
   pan_kmod_flush_bo_map_syncs(video->kmod);

   /* 主机单测的假入口取代 kmod 的一层（连分页点一并：单测没有进程 VM）。 */
   enum pan_wddm_kmod_video_core_outcome outcome;

   if (panvk_video_queue_submit_hook != NULL) {
      outcome = panvk_video_queue_submit_hook(queue, role, table, table_bytes,
                                              frame, slot, tag, out_fence);

      if (outcome == PAN_WDDM_VIDEO_CORE_OK)
         ctx->fence_value = *out_fence;
   } else {
      /* 写表提交之前把进程 VM 的分页点交给 kmod：此后本设备的每一次视频提交在分页
       * 完成之前先在视频上下文上 GPU 等它。没有待同步的分页点时不交。 */
      struct pan_wddm_fence paging_fence = { 0 };
      uint64_t paging_point = 0;

      if (pan_wddm_kmod_vm_paging_point(video->device->kmod.vm, &paging_fence,
                                        &paging_point))
         pan_wddm_kmod_video_note_paging(video->kmod, &paging_fence,
                                         paging_point);

      outcome = pan_wddm_kmod_video_core_submit(
         video->kmod, ctx->hcontext, ctx->cmdbuf.gpu_va, ctx->cmdbuf.size,
         (const RKG_VID_SUB_PRIV *)table, table_bytes, &ctx->fence,
         &ctx->fence_value, &queue->diag.submit_log_mask, 1u << (uint32_t)role,
         frame, slot, tag, out_fence, &video->log);
   }

   switch (outcome) {
   case PAN_WDDM_VIDEO_CORE_OK:
      return 0;

   case PAN_WDDM_VIDEO_CORE_DEVICE_LOST:
      vk_queue_set_lost(&queue->vk,
                        "video queue %p: submitting a frame to role %s lost "
                        "the device",
                        (const void *)queue, panvk_video_role_name(role));
      return -ENODEV;

   case PAN_WDDM_VIDEO_CORE_FAILED:
   default:
      return -1;
   }
}

int
panvk_video_worker_submit_bytes(struct panvk_video_queue *queue,
                                enum panvk_video_role role,
                                const void *table, uint32_t table_bytes,
                                uint32_t frame, uint32_t slot, const char *tag,
                                uint64_t *out_fence)
{
   return panvk_video_worker_submit_table(queue, role, table, table_bytes, frame,
                                          slot, tag, out_fence);
}

int
panvk_video_worker_submit(struct panvk_video_queue *queue,
                          enum panvk_video_role role,
                          const RKG_VID_SUB_PRIV *table, uint32_t frame,
                          uint32_t slot, const char *tag, uint64_t *out_fence)
{
   /* 解码单元的私有数据长度：VDPU381 与 VDPU981 都回 3088 字节
    *（RKG_VID_SUB_PRIV_SIZE），与引入带字节数的入口之前相同。 */
   const uint32_t table_bytes =
      (uint32_t)pan_wddm_kmod_video_sub_priv_bytes(
         queue != NULL && (uint32_t)role < PANVK_VIDEO_ROLE_COUNT
            ? queue->ctxs.slot[role].unit
            : 0u);

   return panvk_video_worker_submit_table(queue, role, table, table_bytes, frame,
                                          slot, tag, out_fence);
}

/* ------------------------------------------------------------------ */
/* 建与拆                                                              */
/* ------------------------------------------------------------------ */

/* 按种类的角色表与节点映射排角色，并逐个建上下文。失败时按相反次序拆掉已建的
 * 上下文并回 VK_ERROR_INITIALIZATION_FAILED（原因行写步名与角色）。主上下文所在的
 * 单元没有节点时整条队列无法创建：主上下文是应用的等待与信号的落点，没有它队列上
 * 没有次序可言（解码要求 VDPU381 的节点、编码要求 VEPU580 的节点）。 */
static VkResult
panvk_video_queue_build_contexts(struct panvk_video_queue *queue)
{
   const struct panvk_video_facts *facts = &queue->video->facts;
   const struct panvk_video_role_plan *plan =
      panvk_video_role_plan_of(queue->kind);

   if (plan == NULL) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_FAMILY_KIND))
         mesa_loge("panvk: video queue %p: cannot build the context group: the "
                   "queue kind is %u, out of range (0..%u)",
                   (const void *)queue, (unsigned)queue->kind,
                   (uint32_t)PANVK_VIDEO_QUEUE_KIND_COUNT - 1u);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   for (uint32_t i = 0; i < plan->count; i++) {
      const struct panvk_video_role_plan_entry *entry = &plan->entries[i];

      queue->ctxs.slot[entry->role] = (struct panvk_video_ctx_slot){
         .role = entry->role,
         .name = panvk_video_role_name(entry->role),
         .node_ordinal = panvk_video_node_of(facts, entry->unit),
         .unit = entry->unit,
      };
   }

   /* 主上下文是第一项：它的单元没有节点时整条队列无法创建。 */
   {
      const struct panvk_video_ctx_slot *main_slot =
         &queue->ctxs.slot[plan->entries[0].role];

      if (main_slot->node_ordinal == 0) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_NO_MAIN_NODE))
            mesa_loge("panvk: video queue %p: cannot build the %s queue's "
                      "context group: unit %u has no node (node ordinal 0); the "
                      "main context has no node to run on",
                      (const void *)queue,
                      panvk_video_queue_kind_name(queue->kind), main_slot->unit);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   for (uint32_t i = 0; i < plan->count; i++) {
      struct panvk_video_ctx_slot *slot = &queue->ctxs.slot[plan->entries[i].role];

      if (slot->node_ordinal == 0)
         continue;

      queue->ctxs.count++;

      if (queue->ops->ctx_create(queue->video->kmod, slot->node_ordinal,
                                 slot->unit, &slot->ctx,
                                 &queue->video->log) != 0) {
         if (panvk_video_queue_first_failure(
                queue, PANVK_VIDEO_QUEUE_REASON_CTX_CREATE))
            mesa_loge("panvk: video queue %p: building role %s (node %u, unit "
                      "%u) failed in step ctx-create; tearing down the %u "
                      "context(s) already built",
                      (const void *)queue, slot->name, slot->node_ordinal,
                      slot->unit, queue->ctxs.created);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      slot->created = true;
      queue->ctxs.created++;
   }

   return VK_SUCCESS;
}

/* 按相反次序拆掉已建的部分（建队列失败与拆队列共用）：三条组栅栏先拆（主上下文上
 * 排在它们上的包随上下文一起消失），再按角色表的相反次序拆上下文。 */
static void
panvk_video_queue_teardown_built(struct panvk_video_queue *queue)
{
   const struct panvk_video_role_plan *plan =
      panvk_video_role_plan_of(queue->kind);

   if (queue->fences.created) {
      queue->ops->fence_destroy(panvk_video_queue_kmod(queue),
                                &queue->fences.app);
      queue->ops->fence_destroy(panvk_video_queue_kmod(queue),
                                &queue->fences.x);
      queue->ops->fence_destroy(panvk_video_queue_kmod(queue),
                                &queue->fences.p);
      queue->fences.created = false;
   }

   if (plan == NULL)
      return;

   for (uint32_t i = plan->count; i-- > 0;) {
      struct panvk_video_ctx_slot *slot = &queue->ctxs.slot[plan->entries[i].role];

      if (!slot->created)
         continue;

      queue->ops->ctx_destroy(&slot->ctx);
      slot->created = false;
      queue->ctxs.created--;
   }
}

VkResult
panvk_video_queue_create(struct panvk_device *device,
                         const VkDeviceQueueCreateInfo *create_info,
                         uint32_t queue_idx, struct vk_queue **out_queue)
{
   struct panvk_video_device *video = device->video;

   if (video == NULL) {
      /* 没有视频对象的设备不会报到视频队列族，应用走不到这里。走到时写一行原因
       *（进程内第一次），仍按无法创建处理。 */
      static uint32_t no_device_count;

      if (p_atomic_inc_return(&no_device_count) == 1)
         mesa_loge("panvk: video queue: cannot create queue %u of family %u: "
                   "device %p has no video object (no video codec is reported, "
                   "so this family is not reported either)",
                   queue_idx, create_info->queueFamilyIndex,
                   (const void *)device);
      return panvk_error(device, VK_ERROR_INITIALIZATION_FAILED);
   }

   /* 种类由应用给的族号换算：解码族建解码队列、编码族建编码队列。panvk_queue_create
    * 已按种类分派到这里，换不出这两个族时说明调用方漏了那一步：写一行并拒绝。 */
   enum panvk_video_queue_kind kind;

   switch (panvk_queue_family_kind(
      to_panvk_physical_device(device->vk.physical),
      create_info->queueFamilyIndex)) {
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
      kind = PANVK_VIDEO_QUEUE_KIND_DECODE;
      break;
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE:
      kind = PANVK_VIDEO_QUEUE_KIND_ENCODE;
      break;
   default:
      /* 同一原因只在进程内第一次写全文。 */
      {
         static uint32_t family_count;

         if (p_atomic_inc_return(&family_count) == 1)
            mesa_loge("panvk: video queue: cannot create queue %u: family index "
                      "%u is not a video family (object=device %p, "
                      "field=queueFamilyIndex); only the video decode and video "
                      "encode families build video queues",
                      queue_idx, create_info->queueFamilyIndex,
                      (const void *)device);
      }
      return panvk_error(device, VK_ERROR_INITIALIZATION_FAILED);
   }

   struct panvk_video_queue *queue =
      vk_zalloc(&device->vk.alloc, sizeof(*queue), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   if (queue == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result = vk_queue_init(&queue->vk, &device->vk, create_info,
                                   queue_idx);

   if (result != VK_SUCCESS) {
      vk_free(&device->vk.alloc, queue);
      return result;
   }

   queue->video = video;
   queue->kind = kind;
   queue->ops = video->queue_ops != NULL ? video->queue_ops
                                         : &panvk_video_queue_kmod_ops;

   if (mtx_init(&queue->worker.mutex, mtx_plain) == thrd_error) {
      result = panvk_error(device, VK_ERROR_INITIALIZATION_FAILED);
      goto err_finish_queue;
   }

   if (cnd_init(&queue->worker.push) == thrd_error) {
      result = panvk_error(device, VK_ERROR_INITIALIZATION_FAILED);
      goto err_free_mutex;
   }

   list_inithead(&queue->worker.tasks);
   p_atomic_set(&queue->worker.accepting, 1);

   result = panvk_video_queue_build_contexts(queue);
   if (result != VK_SUCCESS)
      goto err_teardown_built;

   if (queue->ops->fence_create(queue->video->kmod, 0,
                                &queue->fences.p) != 0) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_FENCE_CREATE))
         mesa_loge("panvk: video queue %p: creating the segment start fence P "
                   "failed (device %p); tearing down the %u context(s) and %u "
                   "fence(s) already built",
                   (const void *)queue, (const void *)queue->video->device,
                   queue->ctxs.created, 0u);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto err_teardown_built;
   }

   if (queue->ops->fence_create(queue->video->kmod, 0,
                                &queue->fences.x) != 0) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_FENCE_CREATE))
         mesa_loge("panvk: video queue %p: creating the segment done fence X "
                   "failed (device %p); tearing down the %u context(s) and 1 "
                   "fence(s) already built",
                   (const void *)queue, (const void *)queue->video->device,
                   queue->ctxs.created);
      queue->ops->fence_destroy(queue->video->kmod, &queue->fences.p);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto err_teardown_built;
   }

   if (queue->ops->fence_create(queue->video->kmod, 0,
                                &queue->fences.app) != 0) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_FENCE_CREATE))
         mesa_loge("panvk: video queue %p: creating the segment application "
                   "fence A failed (device %p); tearing down the %u context(s) "
                   "and 2 fence(s) already built",
                   (const void *)queue, (const void *)queue->video->device,
                   queue->ctxs.created);
      queue->ops->fence_destroy(queue->video->kmod, &queue->fences.x);
      queue->ops->fence_destroy(queue->video->kmod, &queue->fences.p);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto err_teardown_built;
   }

   queue->fences.created = true;

   /* 队列建立时就建线程：没有启用视频队列的设备没有线程。线程启动后等任务，队列
    * 上还没有任何段。 */
   if (thrd_create(&queue->worker.thread, panvk_video_queue_worker_main,
                     queue) != thrd_success) {
      if (panvk_video_queue_first_failure(
             queue, PANVK_VIDEO_QUEUE_REASON_THREAD))
         mesa_loge("panvk: video queue %p: creating the worker thread failed; "
                   "tearing down the %u context(s) and the three fences",
                   (const void *)queue, queue->ctxs.created);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto err_teardown_built;
   }

   queue->worker.thread_created = true;

   queue->vk.driver_submit = panvk_video_queue_submit;
   *out_queue = &queue->vk;

   return VK_SUCCESS;

err_teardown_built:
   panvk_video_queue_teardown_built(queue);
   cnd_destroy(&queue->worker.push);
err_free_mutex:
   mtx_destroy(&queue->worker.mutex);
err_finish_queue:
   vk_queue_finish(&queue->vk);
   vk_free(&device->vk.alloc, queue);
   return result;
}

VkResult
panvk_video_queue_check_status(struct vk_queue *vk_queue)
{
   struct panvk_video_queue *queue =
      container_of(vk_queue, struct panvk_video_queue, vk);
   const uint64_t p = pan_wddm_fence_read(&queue->fences.p);
   const uint64_t x = pan_wddm_fence_read(&queue->fences.x);
   const uint64_t app = pan_wddm_fence_read(&queue->fences.app);

   if (vk_queue_is_lost(&queue->vk))
      return VK_ERROR_DEVICE_LOST;

   if (panvk_video_fence_is_saturated(p) ||
       panvk_video_fence_is_saturated(x) ||
       panvk_video_fence_is_saturated(app))
      return vk_queue_set_lost(&queue->vk,
                               "video queue %p: a fence read the TDR saturated "
                               "value (P=%" PRIu64 ", X=%" PRIu64 ", A=%" PRIu64
                               "), the device was lost in an earlier segment",
                               (const void *)queue, p, x, app);

   if (pan_wddm_kmod_dev_is_removed(queue->video->kmod))
      return vk_queue_set_lost(&queue->vk,
                               "video queue %p: the kmod device %p is removed "
                               "(P=%" PRIu64 ", X=%" PRIu64 ", A=%" PRIu64 ")",
                               (const void *)queue,
                               (const void *)queue->video->kmod, p, x, app);

   return VK_SUCCESS;
}

void
panvk_video_queue_destroy(struct vk_queue *vk_queue)
{
   struct panvk_video_queue *queue =
      container_of(vk_queue, struct panvk_video_queue, vk);
   struct panvk_device *device = queue->video->device;
   struct pan_kmod_dev *kmod = panvk_video_queue_kmod(queue);

   /* 1. 停止接收并唤醒工作线程 */
   mtx_lock(&queue->worker.mutex);
   p_atomic_set(&queue->worker.accepting, 0);
   cnd_broadcast(&queue->worker.push);
   mtx_unlock(&queue->worker.mutex);

   /* 2. 等工作线程结束。线程在结束前把仍在排队的段的 X 按段号顺序信号：主上下文
    * 上排在"等 X ≥ k"之后的包靠它放行。设备丢失时线程只信号 X、不执行任务，
    * 拆除因此不会挂在等不到的 P 上。 */
   if (queue->worker.thread_created) {
      thrd_join(queue->worker.thread, NULL);
      queue->worker.thread_created = false;
   }

   /* 3. 各上下文 CPU 等自己已提交的最高值。设备丢失时跳过（栅栏不再到点，等下去
    * 会挂住）。这一步是拆除，不在解码路径上：应用的解码等待走
    * panvk_video_queue_wait_fence（有上限），这里沿用 kmod 一层的整段等待。 */
   if (!vk_device_is_lost_no_report(&device->vk)) {
      for (uint32_t i = 0; i < PANVK_VIDEO_ROLE_COUNT; i++) {
         const struct panvk_video_ctx_slot *slot = &queue->ctxs.slot[i];

         if (!slot->created || slot->ctx.fence_value == 0)
            continue;

         queue->ops->fence_cpu_wait(kmod, &slot->ctx.fence,
                                    slot->ctx.fence_value, &queue->video->log,
                                    "video queue destroy");
      }
   }

   /* 4. 三条组栅栏，再逆序拆上下文 */
   panvk_video_queue_teardown_built(queue);

   cnd_destroy(&queue->worker.push);
   mtx_destroy(&queue->worker.mutex);

   vk_queue_finish(&queue->vk);
   vk_free(&device->vk.alloc, queue);
}
