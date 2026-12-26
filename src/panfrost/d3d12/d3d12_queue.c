/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令队列对象的实现（模块文档 rk3588gpu-win/docs/d3d12/queues/command-queues/）。
 *
 * 一个 D3D12 命令队列是内部逻辑设备上的一条 PanVK GPU 队列，它的内核上下文由
 * 传输在按队列区段内建出。本文件实现三个设备核心表项：算私有内存大小、建队列、
 * 拆队列，以及命令队列表的 pfnExecuteCommandLists。队列对象就地构造在运行时给的
 * 私有内存里，本模块不另行分配。
 *
 * 建队列的次序：校验描述（纯函数头 d3d12_queue_rules.h）→ 创建标志映射出优先级
 * （当前一律 MEDIUM，全局实时退回普通）→ 后端表 queue_create（运行时命令队列
 * 句柄、映射出的优先级）→ 上下文与同步对象两类计数各加一 → 读时间戳频率与当前
 * 计数 → 写建成行。后端失败时返回它的 HRESULT，计数不变；对象保持零值，失败路径上
 * 运行时再调 pfnDestroyCommandQueue 时什么也不做。时间戳取不到时只写一行原因，
 * 队列仍然建成（模块文档 queues/timestamps/）。全局实时优先级置位时另写一行退回
 * 行，第一次（模块文档 queues/priority/）。
 *
 * 队列对象记魔数、设备、运行时命令队列句柄、类型、后端队列、一把提交锁、提交
 * 次数与最后一个信号点。本文件既建对象、拆对象，也实现提交入口
 * pfnExecuteCommandLists（模块文档 queues/submission/）：提交在锁内更新后两个
 * 字段，并在锁内认领各列表记下的时间戳查询堆，认领到的堆由后端在本批最前面
 * 初始化（模块文档 commands/timestamp-queries/）。队列一侧不加新锁：认领是一次
 * 原子交换，锁的次序不变。提交之前在同一把锁内先执行设备上待做的保留资源零页
 * 绑定（d3d12_queue_run_reserved_pending_locked），锁的次序是 本队列的提交锁 →
 * 设备的保留资源链表锁，没有反序的路径。待做绑定之后写待写的保留资源驻留表，层级
 * 2 时应用的批交出之后清可写保留资源的零页；两者都是驱动在本队列上自录的一段
 * 命令（d3d12_queue_internal_*，每条队列一个命令池），走同一个后端 queue_submit。
 *
 * 3D、计算与复制队列建成后挂上设备的队列链表，拆队列时先摘下：拆堆没有队列
 * 参数，堆仍被保留资源的块映射时要借一条队列改页表（d3d12_queue_borrow_any）。
 * 借用只在链表锁内给这条队列的借用计数加一、随即放锁，然后在不持链表锁时取
 * 提交锁（借用期间只持提交锁）；拆队列摘链后等借用计数归零才拆后端队列。锁次序
 * 是 本队列的提交锁 → 设备的保留资源链表锁 → 堆的块映射锁；提交锁内也可取
 * queue_list_lock 共享读提交点槽/队列链表，独占侧（摘链、标槽、借用计数）都是
 * 叶子，没有反序。
 *
 * 日志：每个拒绝写出对象、字段与取值，按"只写一次再计数"登记；建成行与销毁行
 * 供开发板上核对（模块文档 reference.md 的"日志行"）。
 *
 * 文档：D12-QUE-QUEUE
 */

#include "d3d12_queue.h"
#include "d3d12_present.h"

#include <stdio.h>
#include <string.h>

#include "../lib/kmod/pan_wddm_markers.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_present_backend.h"
#include "d3d12_query_heap.h"
#include "d3d12_queue_internal.h"
#include "d3d12_queue_rules.h"
#include "d3d12_removed_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_queue_rules.h"
#include "d3d12_vp_hw.h"

/* 队列对象的魔数。建出时置上，拆掉时清掉；pfnDestroyCommandQueue 与查询函数
 * 据此判断对象是否建出。取 "QUEU" 的 ASCII 值。 */
#define D3D12_QUEUE_MAGIC 0x51554555u

/* 队列对象：字段对模块外不透明。submit_lock 保护 submissions 与 last_point：
 * 同一条队列的提交由提交入口串行化，不同队列的提交可以并行。video_group 是视频
 * 队列的上下文组（解码、编码与带可用硬件单元的视频处理队列由后端表
 * group_create 交回，其余队列为 NULL）；拆队列时按它走 group_destroy，建组时交回
 * 的伴随 PanVK 队列另存在 backend_queue 里。 */
struct d3d12_queue {
   uint32_t magic;
   struct d3d12_device *dev;
   void *h_rt_command_queue;
   D3D12DDI_COMMAND_QUEUE_FLAGS flags;
   void *backend_queue;
   void *video_group;
   SRWLOCK submit_lock;
   uint64_t submissions;
   uint64_t last_point;
   /* rk3588gpu-win（UMC-KMOD.T564）：last_point 的无锁原子副本，提交线程在写
    * last_point 的同一处发布（InterlockedExchange64）；提交点提供者
    * d3d12_retire_points 只读它，不再取 submit_lock（提交线程已独占该锁，SRW
    * 不可重入会自死锁）。 */
   volatile LONG64 last_point_atomic;
   /* 视频队列的段号计数器（建有上下文组的解码、编码与视频处理队列使用，其余队列恒
    * 为 0）：每开一段加一，由执行器在提交锁内取下一个值（d3d12_video_exec.c），三
    * 条组栅栏的值都取它。跨批递增，拆队列时随对象消失。 */
   uint32_t video_segment;
   /* 建出时记进设备未释放计数的个数（上下文与同步对象），拆队列时按同值减回。
    * 视频队列按实际建出的个数记，其余队列各 1。 */
   uint32_t live_contexts;
   uint32_t live_sync_objects;
   /* Blt 呈现的中转资源（d3d12_present_staging.c 的对象，本模块不解释）。 */
   void *present_staging;
   /* 视频处理硬件段执行累计与"无上下文组走后备"一次性日志标志。 */
   struct d3d12_vp_hw_totals vp_hw_totals;
   bool vp_hw_no_context_logged;
   /* 设备上 3D、计算与复制队列链表（dev->queue_list_head）的前后项与是否在链上；
    * 三项在 dev->queue_list_lock 内读写。视频上下文组的队列不挂。 */
   struct d3d12_queue *list_next;
   struct d3d12_queue *list_prev;
   bool listed;
   /* 设备提交点稳定槽（键 = 槽地址，见 d3d12_device.h 的 struct
    * d3d12_retire_slot）：建队列时占槽，拆队列时先标 GONE 再交给后端拆队列；
    * 视频上下文组队列不挂链表但同样占槽（命令池点表要稳定键）。 */
   struct d3d12_retire_slot *retire_slot;
   /* 借这条队列改页表的借用者个数（d3d12_queue_borrow_any 增、return 减）：
    * 拆队列先摘链再等它归零，借用期间不长期持 queue_list_lock。 */
   volatile LONG borrow_count;
   /* 驱动自录命令（写保留资源的驻留表、清零页）用的命令池与命令缓冲：池在第一次
    * 用时建，每张命令缓冲记它最后一次交出的点；GPU 执行完的那张下次复用。几项都
    * 在提交锁内读写，拆队列时在后端拆队列（等空闲）之后拆池。internal_open 是正在
    * 录制的那一张的下标，没有时为 UINT32_MAX。 */
   void *internal_pool;
   struct d3d12_queue_internal_cmdbuf *internal;
   uint32_t internal_count;
   uint32_t internal_capacity;
   uint32_t internal_open;
   /* 本队列已处理到的保留资源初始化点记录序号（设备的 reserved_init_serial）：
    * 序号不大于它的记录已在本队列的上下文上 GPU 等过。3D、计算与复制队列在提交锁
    * 内由 d3d12_reserved_run_pending 读写；视频上下文组的队列每个要等的上下文各记
    * 一份（reserved_init_seen 记 MAIN，reserved_init_seen_companion 记伴随队列），
    * 由视频执行器经 d3d12_queue_video_init_seen 在提交锁内读写。队列建成时为 0。 */
   uint64_t reserved_init_seen;
   uint64_t reserved_init_seen_companion;
};

/* 一张驱动命令缓冲：句柄、最后一次交出的点（0 表示没有在途的执行）与是否在用
 * （录制中或已交出、还没确认执行完）。 */
struct d3d12_queue_internal_cmdbuf {
   void *cmdbuf;
   uint64_t point;
   bool busy;
};

/* 挂上与摘下设备的队列链表（拆堆时借队列改页表用，见 d3d12_queue_borrow_any）。
 * 链表锁（独占）只保护链表与提交点稳定槽，是叶子锁；调用方不持本队列的提交锁。 */
static void
queue_list_link(struct d3d12_queue *queue)
{
   struct d3d12_device *dev = queue->dev;

   AcquireSRWLockExclusive(&dev->queue_list_lock);
   queue->list_prev = NULL;
   queue->list_next = dev->queue_list_head;
   if (dev->queue_list_head != NULL)
      dev->queue_list_head->list_prev = queue;
   dev->queue_list_head = queue;
   queue->listed = true;
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
}

static void
queue_list_unlink(struct d3d12_queue *queue)
{
   struct d3d12_device *dev = queue->dev;

   AcquireSRWLockExclusive(&dev->queue_list_lock);
   if (queue->listed) {
      if (queue->list_prev != NULL)
         queue->list_prev->list_next = queue->list_next;
      else
         dev->queue_list_head = queue->list_next;
      if (queue->list_next != NULL)
         queue->list_next->list_prev = queue->list_prev;
      queue->list_next = NULL;
      queue->list_prev = NULL;
      queue->listed = false;
   }
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
}

/* 拆队列在摘链之后、拆后端队列之前等这条队列的借用者全部归还：借用者可能
 * 持着本队列的提交锁在跑后端提交，不能拆。等待用设备级条件变量，等待期间
 * 不持链表锁。 */
static void
queue_wait_borrowers(struct d3d12_queue *queue)
{
   struct d3d12_device *dev = queue->dev;

   AcquireSRWLockExclusive(&dev->queue_list_lock);
   while (queue->borrow_count > 0)
      SleepConditionVariableSRW(&dev->queue_list_cv, &dev->queue_list_lock,
                                INFINITE, 0);
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
}

/* 取一个提交点稳定槽并填上本条队列的后端队列与完成时间线句柄。调用方在建好
 * 后端队列之后调；没有空闲槽（同时活着的队列超过 64 条，超出前提）时返回 NULL，
 * 这条队列的提交点就不进快照（按 B6 的截断口径处理）。 */
static struct d3d12_retire_slot *
retire_slot_acquire(struct d3d12_device *dev, void *backend_queue,
                    void *completion)
{
   struct d3d12_retire_slot *slot = NULL, *gone = NULL;
   unsigned i;

   AcquireSRWLockExclusive(&dev->queue_list_lock);
   for (i = 0; i < D3D12_RETIRE_SLOT_COUNT; i++) {
      struct d3d12_retire_slot *cand = &dev->retire_slots[i];

      if (cand->state == D3D12_RETIRE_SLOT_FREE) {
         slot = cand;
         break;
      }
      if (cand->state == D3D12_RETIRE_SLOT_GONE && gone == NULL)
         gone = cand;
   }
   if (slot == NULL)
      slot = gone;
   if (slot != NULL) {
      slot->state = D3D12_RETIRE_SLOT_ACTIVE;
      slot->backend_queue = backend_queue;
      slot->completion = completion;
   }
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
   return slot;
}

/* 把本条队列的槽标成 GONE 并清掉句柄：此后判该槽的点直接按已完成，不再碰
 * 后端队列与完成时间线（随后后端拆队列会释放它们）。须在后端 queue_destroy /
 * group_destroy 之前调用；在它之前先做完 forget_queue 的等点与清点表。 */
static void
retire_slot_retire(struct d3d12_device *dev, struct d3d12_retire_slot *slot)
{
   if (slot == NULL)
      return;
   AcquireSRWLockExclusive(&dev->queue_list_lock);
   slot->state = D3D12_RETIRE_SLOT_GONE;
   slot->backend_queue = NULL;
   slot->completion = NULL;
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
}

/* 取后端队列的完成时间线句柄（真 PanVK 后端才有；单测假后端的哨兵队列不解
 * 引用）。建队列时取一次存进稳定槽，判点不再经后端队列对象取。 */
static void *
queue_completion_handle(struct d3d12_device *dev, void *backend_queue)
{
   extern void *panvk_d3d12_internal_queue_completion(void *queue);

   if (dev == NULL || backend_queue == NULL ||
       !d3d12_device_backend_is_panvk(dev))
      return NULL;
   return panvk_d3d12_internal_queue_completion(backend_queue);
}

/* 拆队列在把稳定槽标 GONE、交给后端拆之前，先用槽直读等到这条队列最后提交点
 * 完成（正常很快完成；已达上限按超时回真，由调用方把设备置为移除）。这样槽
 * 标 GONE 之后旧快照里这条队列的点按已完成放行 BO 时，GPU 确实已读完；设备
 * 已移除/跳过等待时不等。返回是否超时。 */
static bool
queue_wait_last_point_before_destroy(struct d3d12_queue *queue, bool skip_wait)
{
   struct d3d12_device *dev = queue->dev;
   uint64_t pt;
   unsigned long waited = 0;

   if (queue->video_group != NULL || queue->retire_slot == NULL || skip_wait)
      return false;
   pt = (uint64_t)InterlockedCompareExchange64(&queue->last_point_atomic, 0, 0);
   if (pt == 0)
      return false;
   for (;;) {
      HRESULT hr = d3d12_queue_point_done_key(dev, queue->retire_slot, pt);

      if (hr != S_FALSE)
         return false;
      if (d3d12_device_is_removed(dev) ||
          (dev->backend != NULL && dev->backend->device_lost != NULL &&
           dev->backend->device_lost(dev)))
         return false;
      if (waited >= 10000u)
         return true;
      Sleep(1);
      waited++;
   }
}

SIZE_T
d3d12_queue_private_size(void)
{
   return sizeof(struct d3d12_queue);
}

SIZE_T APIENTRY
d3d12_queue_calc_private_size(D3D12DDI_HDEVICE hDevice,
                              const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null queue desc",
                     "pfnCalcPrivateCommandQueueSize: invalid argument: pArgs "
                     "is NULL, return 0");
      return 0;
   }
   return d3d12_queue_private_size();
}

HRESULT APIENTRY
d3d12_queue_create(D3D12DDI_HDEVICE hDevice,
                   const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *pArgs,
                   D3D12DDI_HCOMMANDQUEUE hQueue,
                   D3D12DDI_HRTCOMMANDQUEUE hRTQueue)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_queue *queue;
   struct d3d12_queue_rules_error err;
   struct d3d12_queue_priority priority;
   D3D12DDI_COMMAND_QUEUE_FLAGS type;
   void *backend_queue = NULL;
   uint64_t timestamp_frequency = 0, timestamp_counter = 0;
   bool have_timestamp;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateCommandQueue: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hQueue.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null queue private memory",
                     "pfnCreateCommandQueue: invalid argument: "
                     "hQueue.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   queue = (struct d3d12_queue *)hQueue.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyCommandQueue，零值让它什么
    * 也不做。提交锁的零值就是 SRWLOCK_INIT。 */
   memset(queue, 0, sizeof(*queue));
   InitializeSRWLock(&queue->submit_lock);
   queue->internal_open = UINT32_MAX;

   if (!d3d12_queue_desc_valid(pArgs, &err)) {
      /* 以原因短语作键：同一字段可能有多种原因（例如 QueueFlags 的未知位、
       * PAGING 与视频队列），各写第一次；同一原因才只写第一次、之后计数。 */
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateCommandQueue: queue desc rejected: %s=%llu "
                     "(%s), return E_INVALIDARG (0x80070057)",
                     err.field, err.value, err.reason);
      return E_INVALIDARG;
   }

   /* 创建标志映射到优先级：DDI 只有全局实时一位，所有队列按 MEDIUM 建；置位时
    * 记下退回，建成功后写一行退回行（模块文档 queues/priority/）。 */
   priority = d3d12_queue_priority_from_creation_flags(pArgs->QueueCreationFlags);

   type = d3d12_queue_flags_type(pArgs->QueueFlags);

   if (type == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE ||
       type == D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE ||
       type == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS) {
      bool is_process = type == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS;
      const struct d3d12_video_facts *facts =
         dev->adapter != NULL ? d3d12_adapter_video_facts(dev->adapter) : NULL;
      bool rga3_ok =
         is_process && d3d12_vp_hw_available(facts, D3D12_VIDEO_UNIT_RGA3);
      bool iep2_ok =
         is_process && d3d12_vp_hw_available(facts, D3D12_VIDEO_UNIT_IEP2);

      if (!is_process || rga3_ok || iep2_ok) {
         struct d3d12_video_group_plan plan;
         struct d3d12_video_classes classes;
         struct d3d12_video_node_map nodes;
         struct d3d12_video_group_info info;
         const char *reason = NULL;
         void *group = NULL;
         uint32_t contexts, sync_objects, video_contexts, panvk_queues, i;
         bool have_info;

         do {
            /* 视频事实（节点映射）与三类判定：解码、编码与带可用硬件单元的处
             * 理队列的节点与能力由这两份输入算出计划。 */
            memset(&nodes, 0, sizeof(nodes));
            if (facts != NULL) {
               if (!is_process) {
                  nodes.vdpu381 =
                     facts->node_ordinal[D3D12_VIDEO_UNIT_VDPU381 - 1];
                  nodes.vdpu981 =
                     facts->node_ordinal[D3D12_VIDEO_UNIT_VDPU981 - 1];
                  nodes.vepu580 =
                     facts->node_ordinal[D3D12_VIDEO_UNIT_VEPU580 - 1];
                  nodes.vdpu121 =
                     facts->node_ordinal[D3D12_VIDEO_UNIT_VDPU121 - 1];
                  nodes.rkjpegd =
                     facts->node_ordinal[D3D12_VIDEO_UNIT_RKJPEGD - 1];
               } else {
                  if (rga3_ok)
                     nodes.rga3 =
                        facts->node_ordinal[D3D12_VIDEO_UNIT_RGA3 - 1];
                  if (iep2_ok)
                     nodes.iep2 =
                        facts->node_ordinal[D3D12_VIDEO_UNIT_IEP2 - 1];
               }
            }
            d3d12_video_caps_classes(dev, &classes);

            if (!d3d12_video_group_plan_build(type, &nodes, &classes, &plan,
                                              &reason)) {
               /* 计划被拒：解码、编码按原协议直接返回 E_INVALIDARG；处理队列退
                * 回单 PanVK 队列，写出原因行后继续向下建队列。 */
               if (is_process) {
                  d3d12_log("d3d12: video-hw process queue %p: the video "
                            "context group is not built (%s), the queue has "
                            "one PanVK queue",
                            (void *)queue,
                            reason != NULL ? reason : "plan rejected");
                  break;
               }
               D3D12_LOG_ONCE(reason != NULL ? reason
                                             : "video group plan rejected",
                              "pfnCreateCommandQueue: queue %p: QueueFlags=0x%x "
                              "(%s) is rejected: %s, the video context group is "
                              "not built, return E_INVALIDARG (0x80070057)",
                              (void *)queue, (unsigned)pArgs->QueueFlags,
                              d3d12_queue_type_name(pArgs->QueueFlags),
                              reason != NULL ? reason : "the plan was rejected");
               return E_INVALIDARG;
            }
            if (is_process && plan.count == 0 && !plan.companion)
               break;

            if (dev->backend == NULL || dev->backend->video == NULL ||
                dev->backend->video->group_create == NULL ||
                dev->backend->video->group_info == NULL) {
               if (is_process) {
                  d3d12_log("d3d12: video-hw process queue %p: the video "
                            "context group is not built (no video group "
                            "backend), the queue has one PanVK queue",
                            (void *)queue);
                  break;
               }
               D3D12_LOG_ONCE("no video group backend",
                              "pfnCreateCommandQueue: this build has no video "
                              "context group backend, hRTCommandQueue=%p "
                              "type=%s is not created, return E_FAIL "
                              "(0x80004005)",
                              hRTQueue.handle,
                              d3d12_queue_type_name(pArgs->QueueFlags));
               return E_FAIL;
            }

            hr = dev->backend->video->group_create(dev, hRTQueue.handle, &plan,
                                                   priority.priority, &group);
            if (FAILED(hr)) {
               if (is_process) {
                  d3d12_log("d3d12: video-hw process queue %p: the video "
                            "context group is not built (group_create "
                            "returned 0x%08lx), the queue has one PanVK queue",
                            (void *)queue, (unsigned long)hr);
                  break;
               }
               D3D12_LOG_ONCE("backend video group create failed",
                              "pfnCreateCommandQueue: queue %p not created: "
                              "hRTCommandQueue=%p type=%s, backend "
                              "group_create returned HRESULT 0x%08lx",
                              (void *)queue, hRTQueue.handle,
                              d3d12_queue_type_name(pArgs->QueueFlags),
                              (unsigned long)hr);
               return hr;
            }

            /* 伴随队列作为这条队列的后端队列：提交走它。取不到时拆掉组。 */
            have_info = dev->backend->video->group_info(group, &info);
            backend_queue = NULL;
            if (have_info) {
               for (i = 0; i < info.role_count; i++) {
                  if (info.role[i].role == D3D12_VIDEO_ROLE_COMPANION) {
                     backend_queue = info.role[i].context;
                     break;
                  }
               }
            }
            if (!have_info || backend_queue == NULL) {
               if (dev->backend->video->group_destroy != NULL)
                  dev->backend->video->group_destroy(dev, group, true);
               backend_queue = NULL;
               if (is_process) {
                  d3d12_log("d3d12: video-hw process queue %p: the video "
                            "context group is not built (%s), the queue has "
                            "one PanVK queue",
                            (void *)queue,
                            have_info ? "no companion queue"
                                      : "group_info failed");
                  break;
               }
               D3D12_LOG_ONCE("video group has no companion queue",
                              "pfnCreateCommandQueue: queue %p: the video "
                              "context group %p %s, the companion queue is %s, "
                              "the group is destroyed, return E_FAIL "
                              "(0x80004005)",
                              (void *)queue, group,
                              have_info ? "was built" : "reports no info",
                              backend_queue == NULL ? "NULL" : "present");
               return E_FAIL;
            }

            /* 计数按组查询报出的角色算：每个角色一个内核上下文（视频上下文、
             * 伴随队列与 W 专用队列）；同步对象是每个视频上下文的监视栅栏、三
             * 条组栅栏与每条 PanVK 队列的完成时间线。 */
            video_contexts = 0;
            panvk_queues = 0;
            for (i = 0; i < info.role_count; i++) {
               if (info.role[i].role == D3D12_VIDEO_ROLE_COMPANION ||
                   info.role[i].role == D3D12_VIDEO_ROLE_WORKER_QUEUE)
                  panvk_queues++;
               else
                  video_contexts++;
            }
            contexts = info.role_count;
            sync_objects = video_contexts + 3u + panvk_queues;

            queue->magic = D3D12_QUEUE_MAGIC;
            queue->dev = dev;
            queue->h_rt_command_queue = hRTQueue.handle;
            queue->flags = pArgs->QueueFlags;
            queue->backend_queue = backend_queue;
            queue->video_group = group;
            queue->retire_slot = retire_slot_acquire(
               dev, backend_queue, queue_completion_handle(dev, backend_queue));
            queue->live_contexts = contexts;
            queue->live_sync_objects = sync_objects;
            d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_CONTEXT, contexts);
            d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT,
                                  sync_objects);

            /* 全局实时优先级退回普通：队列已按 MEDIUM 建成，写一行退回行。第
             * 一次写一行，之后只计数（模块文档 queues/priority/）。 */
            if (priority.fallback) {
               D3D12_LOG_ONCE("global realtime priority",
                              "global realtime priority requested, not "
                              "supported (caps 1062 reports 0), created at "
                              "normal priority");
            }

            /* 时间戳频率与当前计数：与 3D 队列同一取法，取不到时两项写 0。 */
            have_timestamp =
               dev->backend->timestamp_info != NULL &&
               dev->backend->timestamp_info(dev, &timestamp_frequency,
                                            &timestamp_counter);
            if (!have_timestamp) {
               D3D12_LOG_ONCE("timestamp info unavailable",
                              "pfnCreateCommandQueue: queue %p: timestamp "
                              "frequency and counter are unavailable: backend "
                              "timestamp_info is %s, the created line "
                              "reports 0",
                              (void *)queue,
                              dev->backend->timestamp_info == NULL
                                 ? "NULL (no backend item)"
                                 : "present but returned false");
               timestamp_frequency = 0;
               timestamp_counter = 0;
            }

            d3d12_log("pfnCreateCommandQueue: queue %p created: type %s, "
                      "queue flags 0x%x, node mask 0x%x, creation flags 0x%x, "
                      "priority %s, timestamp frequency %llu, counter %llu",
                      (void *)queue, d3d12_queue_type_name(pArgs->QueueFlags),
                      (unsigned)pArgs->QueueFlags, (unsigned)pArgs->NodeMask,
                      (unsigned)pArgs->QueueCreationFlags,
                      d3d12_queue_priority_name(priority.priority),
                      (unsigned long long)timestamp_frequency,
                      (unsigned long long)timestamp_counter);

            /* 组的内容：每个角色一行（角色、节点序、单元号、句柄与建成耗时），
             * 再写三条栅栏的当前值。 */
            for (i = 0; i < info.role_count; i++) {
               d3d12_log("pfnCreateCommandQueue: queue %p video group %p role "
                         "%s: node %u, unit %u, context %p, create %llu ns",
                         (void *)queue, group,
                         d3d12_video_role_name(info.role[i].role),
                         (unsigned)info.role[i].node,
                         (unsigned)info.role[i].unit, info.role[i].context,
                         (unsigned long long)info.role[i].create_ns);
            }
            d3d12_log("pfnCreateCommandQueue: queue %p video group %p fences: "
                      "seg_start %llu, deferred_done %llu, companion_done %llu",
                      (void *)queue, group, (unsigned long long)info.seg_start,
                      (unsigned long long)info.deferred_done,
                      (unsigned long long)info.companion_done);
            return S_OK;
         } while (0);
      }
   }

   /* 3D、计算、复制与不建硬件组的视频处理队列：一条 PanVK 队列。 */
   if (dev->backend == NULL || dev->backend->queue_create == NULL) {
      D3D12_LOG_ONCE("no queue backend",
                     "pfnCreateCommandQueue: this build has no queue backend, "
                     "hRTCommandQueue=%p type=%s is not created, return E_FAIL "
                     "(0x80004005)",
                     hRTQueue.handle,
                     d3d12_queue_type_name(pArgs->QueueFlags));
      return E_FAIL;
   }

   hr = dev->backend->queue_create(dev, hRTQueue.handle,
                                   priority.priority, &backend_queue);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend queue create failed",
                     "pfnCreateCommandQueue: queue %p not created: "
                     "hRTCommandQueue=%p type=%s, backend queue_create returned "
                     "HRESULT 0x%08lx",
                     (void *)queue, hRTQueue.handle,
                     d3d12_queue_type_name(pArgs->QueueFlags), (unsigned long)hr);
      return hr;
   }

   queue->magic = D3D12_QUEUE_MAGIC;
   queue->dev = dev;
   queue->h_rt_command_queue = hRTQueue.handle;
   queue->flags = pArgs->QueueFlags;
   queue->backend_queue = backend_queue;
   queue->live_contexts = 1;
   queue->live_sync_objects = 1;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_CONTEXT, 1);
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);
   /* 提交点稳定槽：键不随这条队列拆掉而失效。 */
   queue->retire_slot = retire_slot_acquire(
      dev, backend_queue, queue_completion_handle(dev, backend_queue));
   /* 这条队列有后端时间线上的信号点，拆堆时可以借来改页表。 */
   queue_list_link(queue);

   /* 全局实时优先级退回普通：队列已按 MEDIUM 建成，写一行退回行。第一次写一行，
    * 之后只计数（模块文档 queues/priority/）。 */
   if (priority.fallback) {
      D3D12_LOG_ONCE("global realtime priority",
                     "global realtime priority requested, not supported (caps "
                     "1062 reports 0), created at normal priority");
   }

   /* 时间戳频率与当前计数：建成行写出，供开发板上与运行时报的频率对照。取不到
    * 时只写一行原因，队列仍然建成，两项写 0（模块文档 queues/timestamps/）。 */
   have_timestamp = dev->backend->timestamp_info != NULL &&
                    dev->backend->timestamp_info(dev, &timestamp_frequency,
                                                 &timestamp_counter);
   if (!have_timestamp) {
      D3D12_LOG_ONCE("timestamp info unavailable",
                     "pfnCreateCommandQueue: queue %p: timestamp frequency and "
                     "counter are unavailable: backend timestamp_info is %s, "
                     "the created line reports 0",
                     (void *)queue,
                     dev->backend->timestamp_info == NULL
                        ? "NULL (no backend item)"
                        : "present but returned false");
      timestamp_frequency = 0;
      timestamp_counter = 0;
   }

   /* 建成行：类型、QueueFlags 的原值、节点掩码、创建标志、优先级与时间戳两项。
    * 类型只是原值里最高的类型位，原值另写出来供开发板上核对运行时给每类队列
    * 的能力集。 */
   d3d12_log("pfnCreateCommandQueue: queue %p created: type %s, queue flags "
             "0x%x, node mask 0x%x, creation flags 0x%x, priority %s, "
             "timestamp frequency %llu, counter %llu",
             (void *)queue, d3d12_queue_type_name(pArgs->QueueFlags),
             (unsigned)pArgs->QueueFlags, (unsigned)pArgs->NodeMask,
             (unsigned)pArgs->QueueCreationFlags,
             d3d12_queue_priority_name(priority.priority),
             (unsigned long long)timestamp_frequency,
             (unsigned long long)timestamp_counter);
   return S_OK;
}

void APIENTRY
d3d12_queue_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDQUEUE hQueue)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_queue *queue;
   bool wait_timed_out = false;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyCommandQueue: invalid argument: hDevice is "
                     "NULL, the queue is not destroyed");
      return;
   }
   if (hQueue.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null queue private memory",
                     "pfnDestroyCommandQueue: invalid argument: "
                     "hQueue.pDrvPrivate is NULL, the queue is not destroyed");
      return;
   }
   queue = (struct d3d12_queue *)hQueue.pDrvPrivate;
   if (queue->magic != D3D12_QUEUE_MAGIC) {
      D3D12_LOG_ONCE("queue not created",
                     "pfnDestroyCommandQueue: queue %p was not created "
                     "(magic 0x%08x), the queue is not destroyed",
                     (void *)queue, queue->magic);
      return;
   }

   /* 先从设备的队列链表摘下：此后拆堆不再借这条队列；再等已借出的借用者全部
    * 归还（两者都不持提交锁）。 */
   queue_list_unlink(queue);
   queue_wait_borrowers(queue);

   /* 处理队列拆除前：四个硬件段合计计数不全为 0 时写出一行合计，供开发板上与
    * 会话统计核对。 */
   if (queue->vp_hw_totals.rga3_segs != 0 ||
       queue->vp_hw_totals.iep2_runs != 0 ||
       queue->vp_hw_totals.iep2_reuse != 0 ||
       queue->vp_hw_totals.fallback != 0) {
      d3d12_log("d3d12: video-hw totals queue=%p rga3-segs=%llu iep2-runs=%llu "
                "iep2-reuse=%llu fallback=%llu",
                (void *)queue,
                (unsigned long long)queue->vp_hw_totals.rga3_segs,
                (unsigned long long)queue->vp_hw_totals.iep2_runs,
                (unsigned long long)queue->vp_hw_totals.iep2_reuse,
                (unsigned long long)queue->vp_hw_totals.fallback);
   }

   /* 设备已移除时把这一点告诉后端：视频队列作 skip_wait，PanVK 一侧据此跳过等
    * 最后一个信号点。视频队列按组的相反次序拆（伴随队列 → 三条栅栏 → 视频上下文
    * 逆序），group_destroy 没有返回值；其余队列经 queue_destroy，交回的移除码或
    * 等待超时说明队列已不再完成，把设备置为已移除。拆队列属 NoErrors 一类，不调
    * pfnSetErrorCb（报任何码都会被运行时当作驱动的关键错误）。 */
   if (queue->video_group != NULL) {
      /* 延后段的工作线程先停收、排空并结束：它的提交与 CPU 信号要用上下文组，
       * 必须排在拆组之前；设备已移除时只按段号信号 X，不执行剩余任务。 */
      d3d12_video_exec_shutdown(queue, d3d12_device_is_removed(dev));
      /* 工作线程已排空：绑在这条队列上的解码器堆在这里解绑（等最后一个作业、清
       * 作业槽环、换空句柄），此后它们的等待按"全部完成"回答，拆堆不再碰这个组。 */
      d3d12_video_dec_queue_gone(queue);
      /* 伴随队列随组一起释放：先清掉保留资源里指向它的完成点记录（理由同下面
       * 非视频队列一支的注释）。 */
      d3d12_reserved_forget_queue(dev, queue->backend_queue,
                                  d3d12_device_is_removed(dev),
                                  "pfnDestroyCommandQueue");
      d3d12_cmd_pool_forget_queue(dev, (void *)queue->retire_slot,
                                  d3d12_device_is_removed(dev),
                                  "pfnDestroyCommandQueue");
      /* 点表清完、等点做完之后再把稳定槽标 GONE，随后组拆掉伴随队列与完成
       * 时间线；此后任何对该槽的判点都按已完成，不再解引用已释放对象。 */
      retire_slot_retire(dev, queue->retire_slot);
      if (dev->backend != NULL && dev->backend->video != NULL &&
          dev->backend->video->group_destroy != NULL) {
         dev->backend->video->group_destroy(dev, queue->video_group,
                                            d3d12_device_is_removed(dev));
      }
      d3d12_vp_hw_queue_gone(queue->video_group);
      queue->video_group = NULL;
   } else if (dev->backend != NULL && dev->backend->queue_destroy != NULL) {
      bool removed = d3d12_device_is_removed(dev);
      bool pre_wait_timed_out;
      HRESULT destroy_hr;

      /* 保留资源记着执行绑定的后端队列与完成点（每份资源一条，设备上还有最近
       * 一次初始化点），后端拆队列时释放这个对象。应用先放队列、再放资源是
       * 合法次序，所以交给后端之前先等这些点完成并在设备锁内清掉记录，此后
       * 销毁资源与别的队列提交不再访问它。点已完成，清记录不丢次序。 */
      d3d12_reserved_forget_queue(dev, queue->backend_queue, removed,
                                  "pfnDestroyCommandQueue");
      d3d12_cmd_pool_forget_queue(dev, (void *)queue->retire_slot, removed,
                                  "pfnDestroyCommandQueue");
      /* 先把本队列最后提交点等到（正常很快），再把稳定槽标 GONE：标 GONE 后
       * 旧快照按已完成放行 BO 时 GPU 已读完；超时按拆队列惯例置设备移除并让
       * 后端跳过等待。随后后端拆队列释放 PanVK 队列与完成时间线，此后任何对
       * 该槽的判点都按已完成，不再解引用它们。 */
      pre_wait_timed_out = queue_wait_last_point_before_destroy(queue, removed);
      retire_slot_retire(dev, queue->retire_slot);
      destroy_hr = dev->backend->queue_destroy(dev, queue->backend_queue,
                                               removed || pre_wait_timed_out);
      if (pre_wait_timed_out && destroy_hr == S_OK)
         destroy_hr = DXGI_ERROR_WAIT_TIMEOUT;

      if (d3d12_removed_destroy_marks(destroy_hr))
         d3d12_device_mark_removed(dev, "pfnDestroyCommandQueue", destroy_hr);
      wait_timed_out = destroy_hr == DXGI_ERROR_WAIT_TIMEOUT;
   }

   /* Blt 呈现的中转资源：后端已等到最后一个提交点（或设备已移除、GPU 不再读）时
    * 释放；等待超时说明队列已不再完成，GPU 可能仍在读，留下不放。 */
   d3d12_present_staging_release_queue(dev, queue, wait_timed_out);

   /* 驱动命令的池：后端拆队列时已等到最后一个提交点（或设备已移除），池里的命令
    * 缓冲不再执行，可以拆；等待超时时 GPU 可能仍在执行，留下不拆（与延后段工作
    * 线程的命令池同一处理）。 */
   if (queue->internal_pool != NULL) {
      if (wait_timed_out)
         d3d12_log("pfnDestroyCommandQueue: queue %p: the driver command pool %p "
                   "is left: the queue did not become idle, its command buffers "
                   "may still run",
                   (void *)queue, queue->internal_pool);
      else if (dev->backend != NULL && dev->backend->cmd->cmd_pool_destroy != NULL)
         dev->backend->cmd->cmd_pool_destroy(dev, queue->internal_pool);
      queue->internal_pool = NULL;
   }
   if (queue->internal != NULL)
      HeapFree(GetProcessHeap(), 0, queue->internal);
   queue->internal = NULL;
   queue->internal_count = 0;
   queue->internal_capacity = 0;

   d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_CONTEXT,
                            queue->live_contexts);
   d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT,
                            queue->live_sync_objects);

   d3d12_log("pfnDestroyCommandQueue: queue %p destroyed: submissions %llu, "
             "last point %llu",
             (void *)queue, (unsigned long long)queue->submissions,
             (unsigned long long)queue->last_point);

   queue->magic = 0;
   queue->backend_queue = NULL;
   queue->video_group = NULL;
   queue->retire_slot = NULL;
}

/* ---- 提交（pfnExecuteCommandLists） -------------------------------------- */

/* 校验一张命令列表的可提交对象。收下返回 1；拒绝返回 0，并写出字段、原值与原因。
 * 次序固定：句柄、魔数、已关闭、列表类型与队列类型（交给纯函数头）、命令缓冲
 * 数组与条数是否一致。 */
static int
command_list_valid(const struct d3d12_queue_submittable *list,
                   D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                   struct d3d12_queue_rules_error *err)
{
   if (list == NULL) {
      d3d12_queue_rules_reject(err, "hCommandList", 0, "is NULL");
      return 0;
   }
   if (list->magic != D3D12_QUEUE_SUBMITTABLE_MAGIC) {
      d3d12_queue_rules_reject(err, "magic", list->magic,
                               "does not match the submittable magic");
      return 0;
   }
   if (!list->closed) {
      d3d12_queue_rules_reject(err, "closed", 0, "is false");
      return 0;
   }
   if (!d3d12_queue_accepts_command_list(queue_flags, list->type,
                                         list->queue_flags, err))
      return 0;
   if (list->cmdbuf_count != 0 && list->cmdbufs == NULL) {
      d3d12_queue_rules_reject(err, "cmdbufs", 0,
                               "is NULL while cmdbuf_count is not 0");
      return 0;
   }
   if (list->vp_hw_seg_count != 0 && list->vp_hw_segs == NULL) {
      d3d12_queue_rules_reject(err, "vp_hw_segs", 0,
                               "is NULL while vp_hw_seg_count is not 0");
      return 0;
   }
   if (list->vp_hw_seg_count != 0) {
      uint32_t s, prev_before = 0;

      for (s = 0; s < list->vp_hw_seg_count; s++) {
         const struct d3d12_vp_hw_seg *seg = list->vp_hw_segs[s];

         if (seg == NULL) {
            d3d12_queue_rules_reject(err, "vp_hw_segs", s,
                                     "contains a NULL segment record");
            return 0;
         }
         if (seg->before > list->cmdbuf_count) {
            d3d12_queue_rules_reject(err, "vp_hw_seg.before", seg->before,
                                     "exceeds cmdbuf_count");
            return 0;
         }
         if (s != 0 && seg->before < prev_before) {
            d3d12_queue_rules_reject(err, "vp_hw_seg.before", seg->before,
                                     "is out of order");
            return 0;
         }
         if (seg->fallback_cmdbuf == NULL) {
            d3d12_queue_rules_reject(err, "vp_hw_seg.fallback_cmdbuf", s,
                                     "is NULL");
            return 0;
         }
         prev_before = seg->before;
      }
   }
   return 1;
}

/* 队列没有上下文组时按主线与各段 before 位置把后备命令缓冲插回原位，拼成一次
 * queue_submit 要交出的命令缓冲数组。 */
static uint32_t
collect_with_fallback(UINT count, const D3D12DDI_HCOMMANDLIST *cmd_lists,
                      void **out_cmdbufs)
{
   uint32_t at = 0;
   UINT i;

   for (i = 0; i < count; i++) {
      const struct d3d12_queue_submittable *sub =
         (const struct d3d12_queue_submittable *)cmd_lists[i].pDrvPrivate;
      uint32_t seg_idx = 0;
      uint32_t m;

      for (m = 0; m < sub->cmdbuf_count; m++) {
         while (seg_idx < sub->vp_hw_seg_count &&
                sub->vp_hw_segs[seg_idx]->before == m) {
            out_cmdbufs[at++] = sub->vp_hw_segs[seg_idx++]->fallback_cmdbuf;
         }
         out_cmdbufs[at++] = sub->cmdbufs[m];
      }
      while (seg_idx < sub->vp_hw_seg_count)
         out_cmdbufs[at++] = sub->vp_hw_segs[seg_idx++]->fallback_cmdbuf;
   }
   return at;
}

/* ---- 带标记的提交（模块文档 integration/etw-markers/） ---------------------- */

/* 一次带标记的提交要交出的一组数据。batches、history_buffers 与 maps 同数同序，
 * 按列表次序；maps 只为提交前写历史缓冲的 16 字节头。整块从 CPU 堆分配，在队列
 * 的提交锁内建、提交返回后释放（pfnSubmitCommandCb 同步返回之前一直有效）。 */
struct d3d12_queue_marker_submit {
   struct pan_wddm_submit_markers markers;
   struct pan_wddm_batched_marker *batches;
   uint32_t *history_buffers;
   const void **maps;
   void *block;
   uint32_t list_count;   /* 本次调用里带历史缓冲的列表个数 */
   uint32_t marker_count; /* 这些列表的标记总数 */
};

static void
queue_marker_submit_free(struct d3d12_queue_marker_submit *ms)
{
   if (ms->block != NULL)
      HeapFree(GetProcessHeap(), 0, ms->block);
   memset(ms, 0, sizeof(*ms));
}

/* 一张列表是不是本次调用里第一次出现（按对象地址比，前面已经出现过的不再算）。 */
static bool
queue_list_first_seen(const D3D12DDI_HCOMMANDLIST *cmd_lists, UINT index)
{
   UINT j;

   for (j = 0; j < index; j++) {
      if (cmd_lists[j].pDrvPrivate == cmd_lists[index].pDrvPrivate)
         return false;
   }
   return true;
}

/* 这张列表本次录制带不带历史缓冲。只看 DIRECT 列表：视频处理列表没有标记状态，
 * 其余类型不在本路径。值不可提交的对象不在收集范围（调用方已校验过）。 */
static bool
queue_list_has_history(const struct d3d12_queue_submittable *list)
{
   struct d3d12_cmd_list_marker_view view;

   if (list->type != D3D12DDI_COMMAND_LIST_TYPE_DIRECT)
      return false;
   if (!d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list, &view))
      return false;
   return view.history;
}

/* 按列表次序收集本次调用里带历史缓冲、且这是本次调用里第一次出现的列表。一张也
 * 没有时回假；有但取不到主机内存时写一行原因（只写第一次）并回假，调用方按不带标记的
 * queue_submit 路径提交。收集到的数据在 out 里，提交返回后由调用方释放。 */
static bool
queue_marker_submit_collect(const D3D12DDI_HCOMMANDLIST *cmd_lists, UINT count,
                            struct d3d12_queue_marker_submit *out)
{
   struct d3d12_cmd_list_marker_view view;
   const struct d3d12_queue_submittable *list;
   uint32_t entries = 0, markers = 0;
   size_t bytes;
   unsigned char *p;
   UINT i;

   memset(out, 0, sizeof(*out));
   for (i = 0; i < count; i++) {
      list = (const struct d3d12_queue_submittable *)
         cmd_lists[i].pDrvPrivate;
      if (list->type != D3D12DDI_COMMAND_LIST_TYPE_DIRECT)
         continue;
      if (!queue_list_first_seen(cmd_lists, i))
         continue;
      if (!queue_list_has_history(list))
         continue;
      if (!d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list,
                                      &view))
         continue;
      entries++;
      markers += view.count;
   }
   if (entries == 0)
      return false;

   bytes = (size_t)entries * sizeof(void *) +
           (size_t)entries * sizeof(struct pan_wddm_batched_marker) +
           (size_t)entries * sizeof(uint32_t);
   out->block = HeapAlloc(GetProcessHeap(), 0, bytes);
   if (out->block == NULL) {
      D3D12_LOG_ONCE("no host memory for the marker data",
                     "markers: %u command list(s) carry a history buffer but "
                     "there is no host memory for the marker data (%llu bytes); "
                     "the batch is submitted without the marker data", entries,
                     (unsigned long long)bytes);
      return false;
   }
   p = (unsigned char *)out->block;
   out->maps = (const void **)p;
   p += (size_t)entries * sizeof(void *);
   out->batches = (struct pan_wddm_batched_marker *)p;
   p += (size_t)entries * sizeof(struct pan_wddm_batched_marker);
   out->history_buffers = (uint32_t *)p;

   entries = 0;
   for (i = 0; i < count; i++) {
      list = (const struct d3d12_queue_submittable *)
         cmd_lists[i].pDrvPrivate;
      if (list->type != D3D12DDI_COMMAND_LIST_TYPE_DIRECT)
         continue;
      if (!queue_list_first_seen(cmd_lists, i))
         continue;
      if (!d3d12_cmd_list_marker_view((const struct d3d12_cmd_list *)list,
                                      &view))
         continue;
      if (!view.history)
         continue;
      out->maps[entries] = view.map;
      out->batches[entries].rt_command_list = view.h_rt_command_list.handle;
      out->batches[entries].apiseq_high = view.high;
      out->batches[entries].apiseq_low_count = view.count;
      out->batches[entries].apiseq_low = view.count != 0 ? view.lows : NULL;
      out->history_buffers[entries] = view.allocation;
      entries++;
   }
   out->list_count = entries;
   out->marker_count = markers;
   out->markers.log_type = PAN_WDDM_MARKER_LOG_BATCHED;
   out->markers.batch_count = entries;
   out->markers.batches = out->batches;
   out->markers.history_buffer_count = entries;
   out->markers.history_buffers = out->history_buffers;
   return true;
}

/* 提交前写每块历史缓冲的头：RenderCbSequence 与 NumTimestamps（开始、结束与本次
 * 录制的标记数），PrivateDataSize 与 Reserved 为 0。映射指针为空时跳过（历史缓冲
 * 建出时映射一定在，这里只防御）。 */
static void
queue_marker_write_headers(struct d3d12_queue_marker_submit *ms,
                           uint32_t render_cb_sequence)
{
   uint32_t i;

   for (i = 0; i < ms->list_count; i++) {
      if (ms->maps[i] != NULL)
         d3d12_marker_header(render_cb_sequence,
                             ms->batches[i].apiseq_low_count,
                             (unsigned char *)(uintptr_t)ms->maps[i]);
   }
}

/* 交给后端：本次调用里有一张列表带历史缓冲时走 queue_submit_markers，否则与改动
 * 前一样走 queue_submit（参数相同）。后端表没有带标记的入口时按不带标记的提交并写
 * 一行原因（只写第一次）。标记数据只挂在这次提交的最后一个包上（PanVK 一侧）。 */
static HRESULT
queue_submit_batch(struct d3d12_device *dev, struct d3d12_queue *queue,
                   void *const *init_pools, uint32_t init_count,
                   void *const *cmdbufs, uint32_t count,
                   const D3D12DDI_HCOMMANDLIST *cmd_lists, UINT list_count,
                   uint64_t *out_point)
{
   struct d3d12_queue_marker_submit ms;
   uint32_t render_cb_sequence;
   HRESULT hr;

   if (queue_marker_submit_collect(cmd_lists, list_count, &ms)) {
      if (dev->backend->queue_submit_markers == NULL) {
         D3D12_LOG_ONCE("no queue markers backend",
                        "markers: queue %p: the backend table has no "
                        "queue_submit_markers entry, the %u command list(s) "
                        "with a history buffer are submitted without the marker "
                        "data", (void *)queue, ms.list_count);
         queue_marker_submit_free(&ms);
      } else {
         render_cb_sequence = d3d12_marker_next_render_cb_sequence(dev);
         ms.markers.render_cb_sequence = render_cb_sequence;
         queue_marker_write_headers(&ms, render_cb_sequence);
         d3d12_log_first("markers", "queue submit",
                         "markers: queue %p: submit RenderCBSequence %u: %u "
                         "command list(s), %u history buffer(s), %u marker(s)",
                         (void *)queue, (unsigned)render_cb_sequence,
                         (unsigned)ms.list_count, (unsigned)ms.list_count,
                         (unsigned)ms.marker_count);
         hr = dev->backend->queue_submit_markers(
            dev, queue->backend_queue, init_pools, init_count, cmdbufs, count,
            &ms.markers, out_point);
         queue_marker_submit_free(&ms);
         return hr;
      }
   }
   return dev->backend->queue_submit(dev, queue->backend_queue, init_pools,
                                     init_count, cmdbufs, count, out_point);
}

/* 把本批提交点记到本批各列表所属的命令池上（ISS-UMC-KMOD-T564）：池复位与销毁
 * 据此等 GPU 读完再回收命令缓冲与 BO。同一池在一批里出现多次只更新同一个点；
 * 列表没有池（Bundle 或测试的假对象）时跳过。本批成功交出之后，已 Close 未提交
 * 的列表不再算未提交：池的计数减掉自己那一份（B2 的诊断计数）。调用方持有本
 * 队列的提交锁。 */
static void
queue_note_pool_points(const D3D12DDI_HCOMMANDLIST *cmd_lists, UINT count,
                       void *queue_key, uint64_t point)
{
   UINT i;

   for (i = 0; i < count; i++) {
      struct d3d12_queue_submittable *list =
         (struct d3d12_queue_submittable *)cmd_lists[i].pDrvPrivate;

      if (list == NULL)
         continue;
      if (list->pool_closed_counted) {
         if (list->pool != NULL)
            d3d12_cmd_pool_closed_drop(list->pool, list->pool_reset_gen);
         list->pool_closed_counted = false;
      }
      if (queue_key != NULL && point != 0u && list->pool != NULL)
         d3d12_cmd_pool_note_submit(list->pool, queue_key, point);
   }
}

/* 本次调用里带历史缓冲的列表个数（视频处理队列的硬件段一路据此写丢弃原因）。
 * 与收集同口径：只数 DIRECT 列表、同一张列表只数一次。 */
static uint32_t
queue_count_history_lists(const D3D12DDI_HCOMMANDLIST *cmd_lists, UINT count)
{
   uint32_t n = 0;
   UINT i;

   for (i = 0; i < count; i++) {
      if (!queue_list_first_seen(cmd_lists, i))
         continue;
      if (queue_list_has_history((const struct d3d12_queue_submittable *)
                                    cmd_lists[i].pDrvPrivate))
         n++;
   }
   return n;
}

/* 经核心层回调把错误交给运行时。回调缺失时只写一行原因：本档没有核心层回调表，
 * 运行时也收不到错误。
 *
 * 只报 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 两种：ExecuteCommandLists 返回
 * VOID，属于可能内存不足的一类 DDI，经 pfnSetErrorCb 只允许这两种；其余错误码被
 * 运行时判为驱动的关键错误，写 Dr. Watson 记录后移除设备
 * [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 * handling-errors.md:15-17、44-45]。微软 D3D12 计算示例的提交同样只报这两种
 * [参考: ext-src/graphics-driver-samples/compute-only-sample/cosumd12/
 * CosUmd12CommandList.cpp:84、296]。
 *
 * 设备移除之后只报一次：移除码由 report_removed 认领后报第一次，之后的提交入口
 * 整批丢弃，认领失败的只计数。依据是 AllowDeviceRemoved 一类的说明原文 "The
 * driver is not required to return DEVICEMOVED if the device has been removed.
 * However, the runtime allows the driver to return DEVICEMOVED"
 * [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 * handling-errors.md:41]。参数不合格、没有后端与后端失败都按移除一类报；原因由
 * 调用方的日志行写出。 */
static void
report_error(struct d3d12_device *dev, HRESULT hr)
{
   if (dev->um_callbacks.pfnSetErrorCb != NULL)
      dev->um_callbacks.pfnSetErrorCb(dev->hRTDevice, hr);
   else
      D3D12_LOG_ONCE("no pfnSetErrorCb",
                     "pfnExecuteCommandLists: cannot report HRESULT 0x%08lx: "
                     "the core layer callback table has no pfnSetErrorCb",
                     (unsigned long)hr);
}

/* 报一次设备移除：认领成功的这一次经 pfnSetErrorCb 报 D3DDDIERR_DEVICEREMOVED，
 * 其余什么都不写（没再报的次数在 d3d12_device_claim_removed_report 里加一）。
 * 调用方保证在队列锁外调用。 */
static void
report_removed(struct d3d12_device *dev)
{
   if (d3d12_device_claim_removed_report(dev))
      report_error(dev, D3DDDIERR_DEVICEREMOVED);
}

/* 执行设备上待做的保留资源零页绑定（d3d12_reserved_run_pending），排在本队列
 * 最后一个信号点之后，完成点写回 last_point。调用方持有本队列的提交锁，并在
 * 本入口提交 GPU 工作或改页表之前调用；失败时调用方不再提交，在锁外按
 * d3d12_removed_submit_report 报告。块映射的两个队列入口照同一约定调用（声明
 * 在 d3d12_reserved.h：队列对象对外不透明，实现只能放在本文件）。
 *
 * 绑定在本队列上排在当前提交点之后，只排队、不在 CPU 上等完成点；别的队列执行
 * 过的整份绑定由本队列的上下文 GPU 等，本队列的点随之加一（写回 last_point）。
 * 本队列已等过的那一版记录记在 reserved_init_seen，不重复等（做法见
 * d3d12_reserved.c 的 d3d12_reserved_run_pending）。
 *
 * 视频上下文组的队列（解码、编码与带硬件单元的视频处理）不执行绑定。解码与编码
 * 队列的 last_point 是段号，不是后端队列时间线上的点，拿它作同步点会让监视栅栏
 * 倒退。带硬件单元的视频处理队列的 last_point 是主线片段在伴随队列上
 * queue_submit 交回的点（d3d12_vp_hw.c 的 vp_hw_flush_mainline），但硬件段交在组里
 * RGA3、IEP2 角色的上下文上，不推进这条时间线：一批以硬件段结尾时，这个点之后
 * 还有未完成的硬件段。这类队列也没有驱动自录命令的通道
 * （d3d12_queue_internal_begin_locked 拒绝视频上下文组的队列），绑定之后要写的
 * 驻留表交不出。
 * 经本函数提交的视频队列只有带硬件单元的视频处理队列（解码与编码走视频执行器
 * d3d12_video_exec_execute，由执行器在段起点等）：它这一批的主线片段直接交在
 * 后端队列（伴随队列）上，硬件段的上下文都等伴随队列信号的段起点。因此在交任何
 * 工作之前，在伴随队列的上下文上 GPU 等初始化点的记录
 * （d3d12_video_exec_init_wait），不在 CPU 上等；此后的主线片段与硬件段都排在
 * 这些等待之后。仍有待做的绑定时，链表留给下一条 3D、计算或复制队列，并写一行
 * 原因（第一次）：视频队列访问刚建的保留资源之前，须有一条 3D、计算或复制队列
 * 先提交过。 */
HRESULT
d3d12_queue_run_reserved_pending_locked(struct d3d12_queue *queue,
                                        const char *entry)
{
   struct d3d12_device *dev;
   HRESULT hr;

   if (entry == NULL)
      entry = "queue entry";
   if (queue == NULL || queue->magic != D3D12_QUEUE_MAGIC) {
      D3D12_LOG_ONCE("run reserved pending queue",
                     "%s: reserved zero-page bindings not run: queue %p is %s "
                     "(magic 0x%08x, expected 0x%08x), return E_INVALIDARG "
                     "(0x80070057)", entry, (void *)queue,
                     queue == NULL ? "NULL" : "not a created queue",
                     queue == NULL ? 0u : (unsigned)queue->magic,
                     (unsigned)D3D12_QUEUE_MAGIC);
      return E_INVALIDARG;
   }
   dev = queue->dev;
   if (queue->video_group != NULL) {
      struct d3d12_video_exec ex;

      d3d12_video_exec_init(&ex, dev, queue,
                            d3d12_queue_flags_type(queue->flags),
                            D3D12_VIDEO_ROLE_COMPANION);
      return d3d12_video_exec_init_wait(&ex, D3D12_VIDEO_ROLE_COMPANION,
                                        entry);
   }
   hr = d3d12_reserved_run_pending(dev, queue->backend_queue,
                                   &queue->last_point,
                                   &queue->reserved_init_seen, entry);
   /* 待做的整份绑定之后写待写的驻留表：拆堆借不到队列时改过的表，在重绑之后才
    * 写进去。 */
   if (SUCCEEDED(hr))
      hr = d3d12_reserved_residency_flush(dev, queue, entry);
   return hr;
}

/* 块映射入口在提交锁内读写最后一个信号点（声明在 d3d12_reserved.h）。
 * d3d12_queue_last_point 取共享锁，调用方已持独占锁时不能用它（SRW 锁不可
 * 重入）。 */
uint64_t
d3d12_queue_last_point_locked(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->last_point : 0u;
}

void
d3d12_queue_note_point_locked(struct d3d12_queue *queue, uint64_t point)
{
   if (d3d12_queue_is_created(queue) && point > queue->last_point) {
      queue->last_point = point;
      InterlockedExchange64(&queue->last_point_atomic, (LONG64)point);
   }
}

/* 拆堆时借一条队列改页表（声明在 d3d12_reserved.h）。在队列链表锁内找链上
 * 第一条建出的队列（链上只有 3D、计算与复制队列：它们的 last_point 是后端时间
 * 线上的点），给它的借用计数加一并马上放链表锁；再在**不持链表锁**时取它的
 * 提交锁。借用期间只持有提交锁（与普通提交同一条锁），提交锁内 panvk 池的
 * 提交点快照/判点会取队列链表锁与稳定槽；不再长期持链表锁跨越后端提交（那会
 * 在遇到拆/建队列的排队写者时与快照的再次共享取锁自死锁）。拆队列摘链后等借用
 * 计数归零才拆后端队列，因此借到的队列对象在归还之前不会释放。链上没有队列时
 * 返回 NULL。 */
struct d3d12_queue *
d3d12_queue_borrow_any(struct d3d12_device *dev)
{
   struct d3d12_queue *queue;

   if (dev == NULL)
      return NULL;
   AcquireSRWLockExclusive(&dev->queue_list_lock);
   for (queue = dev->queue_list_head; queue != NULL;
        queue = queue->list_next) {
      if (queue->magic == D3D12_QUEUE_MAGIC && queue->video_group == NULL &&
          queue->backend_queue != NULL)
         break;
   }
   if (queue == NULL) {
      ReleaseSRWLockExclusive(&dev->queue_list_lock);
      return NULL;
   }
   InterlockedIncrement(&queue->borrow_count);
   ReleaseSRWLockExclusive(&dev->queue_list_lock);

   /* 不持链表锁等提交锁：提交线程会在提交锁内取链表锁/稳定槽（判点与快照）。 */
   AcquireSRWLockExclusive(&queue->submit_lock);
   return queue;
}

void
d3d12_queue_return_borrowed(struct d3d12_queue *queue)
{
   struct d3d12_device *dev;

   if (queue == NULL)
      return;
   ReleaseSRWLockExclusive(&queue->submit_lock);
   dev = queue->dev;
   AcquireSRWLockExclusive(&dev->queue_list_lock);
   if (InterlockedDecrement(&queue->borrow_count) == 0)
      WakeAllConditionVariable(&dev->queue_list_cv);
   ReleaseSRWLockExclusive(&dev->queue_list_lock);
}

/* ---- 驱动自录的命令（声明在 d3d12_reserved.h） --------------------------- */

/* 在 buf 的串尾接上一个空格与 word；装不下时截断（buf 恒以 '\0' 结尾）。 */
static void
queue_append_word(char *buf, size_t size, const char *word)
{
   size_t used = strlen(buf);

   if (used + 1u < size)
      snprintf(buf + used, size - used, " %s", word);
}

/* 驱动在队列上自录一小段命令再交出（写驻留表、清零页），做法与延后段工作线程的
 * 命令缓冲相同（d3d12_video_deferred.c：自己的命令池、取用时复用已执行完的那张、
 * 录完结束再提交），提交走与 pfnExecuteCommandLists 同一个后端 queue_submit，因此
 * 排在本队列最后一个信号点之后、完成点写回 last_point。调用方持提交锁。 */
HRESULT
d3d12_queue_internal_begin_locked(struct d3d12_queue *queue, const char *entry,
                                  void **out_cmdbuf)
{
   struct d3d12_device *dev;
   const struct d3d12_device_backend *b;
   struct d3d12_queue_internal_cmdbuf *slot = NULL;
   void *cmdbuf = NULL;
   uint32_t i;
   HRESULT hr;

   if (entry == NULL)
      entry = "queue entry";
   *out_cmdbuf = NULL;
   if (!d3d12_queue_is_created(queue) || queue->video_group != NULL ||
       queue->internal_open != UINT32_MAX) {
      const char *why = !d3d12_queue_is_created(queue) ? "not created"
                        : queue->video_group != NULL
                           ? "a video context group queue"
                           : "already recording a driver command buffer";
      char key[96];

      /* 三种原因各用一个去重键。 */
      snprintf(key, sizeof(key), "internal cmdbuf queue: %s", why);
      d3d12_log_once(entry, key,
                     "%s: queue %p: no driver command buffer: the queue is %s, "
                     "return E_INVALIDARG (0x80070057)", entry, (void *)queue,
                     why);
      return E_INVALIDARG;
   }
   dev = queue->dev;
   b = dev->backend;
   if (b == NULL || b->cmd->cmd_pool_create == NULL || b->cmd->cmdbuf_acquire == NULL ||
       b->cmd->cmdbuf_end == NULL || b->cmd->cmd_barrier == NULL ||
       b->queue_submit == NULL || b->queue_point_done == NULL ||
       queue->backend_queue == NULL) {
      /* 逐项写出缺的入口（或没有后端队列），去重键取同一串：缺的组合不同，键
       * 就不同。 */
      char missing[192];
      char key[224];

      missing[0] = '\0';
      if (b == NULL) {
         queue_append_word(missing, sizeof(missing), "backend table");
      } else {
         if (b->cmd->cmd_pool_create == NULL)
            queue_append_word(missing, sizeof(missing), "cmd_pool_create");
         if (b->cmd->cmdbuf_acquire == NULL)
            queue_append_word(missing, sizeof(missing), "cmdbuf_acquire");
         if (b->cmd->cmdbuf_end == NULL)
            queue_append_word(missing, sizeof(missing), "cmdbuf_end");
         if (b->cmd->cmd_barrier == NULL)
            queue_append_word(missing, sizeof(missing), "cmd_barrier");
         if (b->queue_submit == NULL)
            queue_append_word(missing, sizeof(missing), "queue_submit");
         if (b->queue_point_done == NULL)
            queue_append_word(missing, sizeof(missing), "queue_point_done");
      }
      if (queue->backend_queue == NULL)
         queue_append_word(missing, sizeof(missing), "backend queue");
      snprintf(key, sizeof(key), "internal cmdbuf backend: missing%s", missing);
      d3d12_log_once(entry, key,
                     "%s: queue %p: no driver command buffer: missing%s, return "
                     "E_FAIL (0x80004005)", entry, (void *)queue, missing);
      return E_FAIL;
   }
   if (queue->internal_pool == NULL) {
      hr = b->cmd->cmd_pool_create(dev, &queue->internal_pool);
      if (FAILED(hr)) {
         queue->internal_pool = NULL;
         d3d12_log_once(entry, "internal cmdbuf pool",
                        "%s: queue %p: creating the driver command pool failed "
                        "(HRESULT 0x%08lx)", entry, (void *)queue,
                        (unsigned long)hr);
         return hr;
      }
   }

   /* 复用一张不在用的、或交出的点已执行完的命令缓冲。 */
   for (i = 0; i < queue->internal_count; i++) {
      struct d3d12_queue_internal_cmdbuf *c = &queue->internal[i];

      if (!c->busy ||
          (c->point != 0u &&
           (queue->retire_slot != NULL
              ? d3d12_queue_point_done_key(dev, queue->retire_slot, c->point)
              : b->queue_point_done(dev, queue->backend_queue, c->point)) ==
              S_OK)) {
         slot = c;
         break;
      }
   }
   if (slot == NULL) {
      if (queue->internal_count == queue->internal_capacity) {
         uint32_t capacity =
            queue->internal_capacity != 0u ? queue->internal_capacity * 2u : 4u;
         void *grown =
            queue->internal == NULL
               ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                           (SIZE_T)capacity * sizeof(*queue->internal))
               : HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, queue->internal,
                             (SIZE_T)capacity * sizeof(*queue->internal));

         if (grown == NULL) {
            d3d12_log_error("%s: queue %p: no host memory for %u driver command "
                            "buffer record(s)", entry, (void *)queue, capacity);
            return E_OUTOFMEMORY;
         }
         queue->internal = grown;
         queue->internal_capacity = capacity;
      }
      slot = &queue->internal[queue->internal_count++];
      slot->cmdbuf = NULL;
      slot->point = 0u;
      slot->busy = false;
   }

   hr = b->cmd->cmdbuf_acquire(dev, queue->internal_pool, slot->cmdbuf, &cmdbuf);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "internal cmdbuf acquire",
                     "%s: queue %p: taking a driver command buffer from pool %p "
                     "(reuse %p) failed (HRESULT 0x%08lx)", entry, (void *)queue,
                     queue->internal_pool, slot->cmdbuf, (unsigned long)hr);
      return hr;
   }
   slot->cmdbuf = cmdbuf;
   slot->point = 0u;
   slot->busy = true;
   queue->internal_open = (uint32_t)(slot - queue->internal);
   *out_cmdbuf = cmdbuf;
   return S_OK;
}

HRESULT
d3d12_queue_internal_submit_locked(struct d3d12_queue *queue, const char *entry,
                                   uint64_t *out_point)
{
   struct d3d12_device *dev;
   struct d3d12_queue_internal_cmdbuf *slot;
   uint64_t point = 0u;
   HRESULT hr;

   if (entry == NULL)
      entry = "queue entry";
   *out_point = 0u;
   if (!d3d12_queue_is_created(queue) || queue->internal_open == UINT32_MAX) {
      const bool created = d3d12_queue_is_created(queue);

      /* 队列未建成与没有在录制的命令缓冲各用一个去重键。 */
      d3d12_log_once(entry,
                     created ? "internal cmdbuf submit: nothing recorded"
                             : "internal cmdbuf submit: queue not created",
                     "%s: queue %p: %s, nothing is submitted, return "
                     "E_INVALIDARG (0x80070057)", entry, (void *)queue,
                     created ? "no driver command buffer is being recorded"
                             : "the queue is not created");
      return E_INVALIDARG;
   }
   dev = queue->dev;
   slot = &queue->internal[queue->internal_open];
   queue->internal_open = UINT32_MAX;

   hr = dev->backend->cmd->cmdbuf_end(dev, slot->cmdbuf);
   if (FAILED(hr)) {
      slot->busy = false;
      d3d12_log_once(entry, "internal cmdbuf end",
                     "%s: queue %p: ending driver command buffer %p failed "
                     "(HRESULT 0x%08lx), it is not submitted", entry,
                     (void *)queue, slot->cmdbuf, (unsigned long)hr);
      return hr;
   }
   hr = dev->backend->queue_submit(dev, queue->backend_queue, NULL, 0u,
                                   &slot->cmdbuf, 1u, &point);
   if (FAILED(hr)) {
      slot->busy = false;
      d3d12_log_once(entry, "internal cmdbuf submit failed",
                     "%s: queue %p: submitting driver command buffer %p after "
                     "point %llu failed (HRESULT 0x%08lx)", entry, (void *)queue,
                     slot->cmdbuf, (unsigned long long)queue->last_point,
                     (unsigned long)hr);
      return hr;
   }
   slot->point = point;
   queue->last_point = point;
   InterlockedExchange64(&queue->last_point_atomic, (LONG64)point);
   *out_point = point;
   return S_OK;
}

void
d3d12_queue_internal_cancel_locked(struct d3d12_queue *queue)
{
   struct d3d12_queue_internal_cmdbuf *slot;

   if (!d3d12_queue_is_created(queue) || queue->internal_open == UINT32_MAX)
      return;
   slot = &queue->internal[queue->internal_open];
   queue->internal_open = UINT32_MAX;
   /* 结束录制后句柄可复用（cmdbuf_acquire 的 reuse 要求已结束录制）。 */
   (void)queue->dev->backend->cmd->cmdbuf_end(queue->dev, slot->cmdbuf);
   slot->busy = false;
   slot->point = 0u;
}

void APIENTRY
d3d12_queue_execute_command_lists(D3D12DDI_HCOMMANDQUEUE hQueue, UINT Count,
                                  const D3D12DDI_HCOMMANDLIST *pCommandLists)
{
   struct d3d12_queue *queue;
   struct d3d12_device *dev;
   struct d3d12_queue_rules_error err;
   const struct d3d12_queue_submittable *list;
   void **collected = NULL;
   uint32_t total = 0, seg_total = 0, collect_total = 0, at;
   struct d3d12_query_heap **claimed = NULL;
   void **init_pools = NULL;
   uint32_t heap_total = 0, claimed_count = 0, init_pool_count = 0;
   uint64_t point = 0, init_point = 0;
   bool have_backend;
   bool init_sent = false, any_point = false;
   UINT i;
   HRESULT hr = E_FAIL;
   HRESULT bind_hr = S_OK;
   HRESULT clear_hr = S_OK;

   if (hQueue.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null queue",
                     "pfnExecuteCommandLists: invalid argument: "
                     "hQueue.pDrvPrivate is NULL, the batch is not submitted");
      return;
   }
   queue = (struct d3d12_queue *)hQueue.pDrvPrivate;
   if (queue->magic != D3D12_QUEUE_MAGIC) {
      D3D12_LOG_ONCE("queue not created",
                     "pfnExecuteCommandLists: queue %p was not created "
                     "(magic 0x%08x), the batch is not submitted",
                     (void *)queue, queue->magic);
      return;
   }
   dev = queue->dev;

   /* 0 张列表什么都不做：不提交、不推进完成时间线。 */
   if (Count == 0)
      return;

   /* 设备已移除：整批丢弃，不再校验列表。丢弃的批数加一；"第一次丢弃"的一行由设备
    * 上的标志认领，只有认领成功的线程写它。回报在队列锁外，每台设备只报一次。 */
   if (d3d12_device_is_removed(dev)) {
      d3d12_device_note_removed_drop(dev);
      if (d3d12_device_claim_removed_drop_log(dev))
         d3d12_log("pfnExecuteCommandLists: queue %p: device %p is removed, "
                   "%u command list(s) dropped",
                   (void *)queue, (void *)dev, Count);
      report_removed(dev);
      return;
   }

   if (pCommandLists == NULL) {
      D3D12_LOG_ONCE("null command list array",
                     "pfnExecuteCommandLists: invalid argument: Count=%u but "
                     "pCommandLists is NULL, the batch is not submitted, "
                     "reported D3DDDIERR_DEVICEREMOVED (0x%08lx) via "
                     "pfnSetErrorCb",
                     Count, (unsigned long)D3DDDIERR_DEVICEREMOVED);
      d3d12_device_mark_removed(dev,
                                "pfnExecuteCommandLists: pCommandLists is NULL",
                                D3DDDIERR_DEVICEREMOVED);
      report_removed(dev);
      return;
   }

   /* 先逐张校验，任一张不合格时整批不交。 */
   for (i = 0; i < Count; i++) {
      list = (const struct d3d12_queue_submittable *)
         pCommandLists[i].pDrvPrivate;
      if (!command_list_valid(list, queue->flags, &err)) {
         /* 队列的 QueueFlags 原值每次都写：类型不符时与列表一方的原值对照。 */
         D3D12_LOG_ONCE(err.reason,
                        "pfnExecuteCommandLists: command list %u rejected: "
                        "%s=%llu (%s), queue QueueFlags=0x%x, the batch is not "
                        "submitted, reported D3DDDIERR_DEVICEREMOVED (0x%08lx) "
                        "via pfnSetErrorCb",
                        i, err.field, err.value, err.reason,
                        (unsigned)queue->flags,
                        (unsigned long)D3DDDIERR_DEVICEREMOVED);
         d3d12_device_mark_removed(dev,
                                   "pfnExecuteCommandLists: command list "
                                   "rejected",
                                   D3DDDIERR_DEVICEREMOVED);
         report_removed(dev);
         return;
      }
      /* 列表所属的池在录制之后被 pfnResetCommandPool 复位过（或池已销毁）：
       * 池的复位已把命令缓冲收回/作废，这张旧列表再提交是违约，整批不交
       * （ISS-UMC-KMOD-T564 的 B2）。校验只经进程注册表查池，不解引用可能悬空
       * 的 submit.pool；list->pool 为空时跳过（Bundle 列表与测试假对象）。 */
      if (list->pool != NULL &&
          !d3d12_cmd_pool_generation_current(list->pool,
                                             list->pool_reset_gen)) {
         char key[128];

         snprintf(key, sizeof(key), "pool %p stale command list",
                  (void *)list->pool);
         if (d3d12_log_count("pfnExecuteCommandLists", key) <= 1)
            d3d12_log_error(
               "pfnExecuteCommandLists: command list %u rejected: its command "
               "pool %p was reset or destroyed after the list was recorded "
               "(recorded generation %u), the reset discarded the command "
               "buffer(s): the batch is not submitted, reported "
               "D3DDDIERR_DEVICEREMOVED (0x%08lx) via pfnSetErrorCb",
               i, (void *)list->pool, (unsigned)list->pool_reset_gen,
               (unsigned long)D3DDDIERR_DEVICEREMOVED);
         d3d12_device_mark_removed(dev,
                                   "pfnExecuteCommandLists: command list pool "
                                   "was reset",
                                   D3DDDIERR_DEVICEREMOVED);
         report_removed(dev);
         return;
      }
      if (list->query_heap_count != 0 && list->query_heaps == NULL) {
         D3D12_LOG_ONCE("query heap array is NULL",
                        "pfnExecuteCommandLists: command list %u rejected: "
                        "query_heaps=NULL while query_heap_count=%u, the batch "
                        "is not submitted, reported D3DDDIERR_DEVICEREMOVED "
                        "(0x%08lx) via pfnSetErrorCb",
                        i, list->query_heap_count,
                        (unsigned long)D3DDDIERR_DEVICEREMOVED);
         d3d12_device_mark_removed(dev,
                                   "pfnExecuteCommandLists: command list "
                                   "rejected",
                                   D3DDDIERR_DEVICEREMOVED);
         report_removed(dev);
         return;
      }
      total += list->cmdbuf_count;
      heap_total += list->query_heap_count;
      seg_total += list->vp_hw_seg_count;
   }

   collect_total =
      total + (seg_total != 0 && queue->video_group == NULL ? seg_total : 0u);
   if (collect_total != 0) {
      collected = HeapAlloc(GetProcessHeap(), 0,
                            (SIZE_T)collect_total * sizeof(*collected));
      if (collected == NULL) {
         D3D12_LOG_ONCE("no host memory for the command buffer array",
                        "pfnExecuteCommandLists: cannot collect %u command "
                        "buffer(s): no host memory, the batch is not submitted",
                        collect_total);
         report_error(dev, E_OUTOFMEMORY);
         return;
      }
   }
   /* 认领名单的两个数组按各列表记下的堆数之和预先分配（认领在锁内，锁内不分配
    * 内存）。池的数组按每个堆最多两个池分配：管线统计 1 的堆带统计池与网格图元
    * 池两个。 */
   if (heap_total != 0) {
      claimed = HeapAlloc(GetProcessHeap(), 0,
                          (SIZE_T)heap_total * sizeof(*claimed) +
                             (SIZE_T)heap_total * 2u * sizeof(*init_pools));
      if (claimed == NULL) {
         D3D12_LOG_ONCE("no host memory for the query heap init list",
                        "pfnExecuteCommandLists: cannot collect %u query "
                        "heap(s) to initialize: no host memory, the batch is "
                        "not submitted, reported E_OUTOFMEMORY via "
                        "pfnSetErrorCb",
                        heap_total);
         if (collected != NULL)
            HeapFree(GetProcessHeap(), 0, collected);
         report_error(dev, E_OUTOFMEMORY);
         return;
      }
      init_pools = (void **)(claimed + heap_total);
   }

   /* 没有队列后端时不认领：这一批交不出去，堆留给之后能交出的一批初始化。 */
   have_backend = dev->backend != NULL && dev->backend->queue_submit != NULL;

   /* 同一条队列的提交在锁内串行化：收集、认领、取点与提交都在锁内。 */
   AcquireSRWLockExclusive(&queue->submit_lock);

   for (i = 0; i < Count; i++) {
      uint32_t j;

      list = (const struct d3d12_queue_submittable *)
         pCommandLists[i].pDrvPrivate;
      /* 逐张列表认领堆的初始化，认领的做法取自 vkd3d-proton
       * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:25168-25193]：原子交换
       * 换出 0 的才进本批的初始化名单，因此同一个堆在一批的几张列表里、或在
       * 两条队列同时提交时都只初始化一次。一个堆带来的池写几个由该堆决定：管线
       * 统计 1 的堆带统计池与网格图元池（后者没有建出时不带），其余堆带一个。 */
      for (j = 0; have_backend && j < list->query_heap_count; j++) {
         struct d3d12_query_heap *heap = list->query_heaps[j];
         void *mesh_pool;

         if (d3d12_query_heap_claim_init(heap)) {
            claimed[claimed_count] = heap;
            init_pools[init_pool_count++] =
               d3d12_query_heap_backend_pool(heap);
            mesh_pool = d3d12_query_heap_mesh_pool(heap);
            if (mesh_pool != NULL)
               init_pools[init_pool_count++] = mesh_pool;
            claimed_count++;
         }
      }
   }

   /* 保留资源待做的零页绑定排在本批之前：本批的命令可能访问刚建的保留资源，
    * 它的段在绑定之前没有页表项。失败时整批不交，撤回本批的查询堆认领。 */
   if (have_backend)
      bind_hr = d3d12_queue_run_reserved_pending_locked(
         queue, "pfnExecuteCommandLists");
   if (FAILED(bind_hr)) {
      for (at = 0; at < claimed_count; at++)
         d3d12_query_heap_release_init(claimed[at]);
      claimed_count = 0;
   } else if (seg_total == 0) {
      /* 没有任何硬件段时与起点路径逐行相同：按列表次序拼成一份数组一次提交。 */
      at = 0;
      for (i = 0; i < Count; i++) {
         uint32_t j;

         list = (const struct d3d12_queue_submittable *)
            pCommandLists[i].pDrvPrivate;
         for (j = 0; j < list->cmdbuf_count; j++)
            collected[at++] = list->cmdbufs[j];
      }
      if (have_backend) {
         hr = queue_submit_batch(dev, queue, init_pools, init_pool_count,
                                 collected, total, pCommandLists, Count, &point);
         if (SUCCEEDED(hr)) {
            queue->submissions++;
            queue->last_point = point;
            InterlockedExchange64(&queue->last_point_atomic, (LONG64)point);
            queue_note_pool_points(pCommandLists, Count,
                                   (void *)queue->retire_slot, point);
            init_sent = init_pool_count != 0;
            init_point = point;
         } else if (hr == E_OUTOFMEMORY) {
            for (at = 0; at < claimed_count; at++)
               d3d12_query_heap_release_init(claimed[at]);
         }
      }
   } else if (queue->video_group == NULL) {
      /* 有段、队列没有组：把每段的后备插在它的 before 位置，拼成一份数组一次提交；
       * 原因行 no-context 每条队列只写一次。 */
      at = collect_with_fallback(Count, pCommandLists, collected);
      if (!queue->vp_hw_no_context_logged) {
         queue->vp_hw_no_context_logged = true;
         d3d12_log("d3d12: video-hw queue %p: no-context fallback for %u "
                   "segment(s)",
                   (void *)queue, seg_total);
      }
      if (have_backend) {
         hr = queue_submit_batch(dev, queue, init_pools, init_pool_count,
                                 collected, at, pCommandLists, Count, &point);
         if (SUCCEEDED(hr)) {
            queue->submissions++;
            queue->last_point = point;
            InterlockedExchange64(&queue->last_point_atomic, (LONG64)point);
            queue_note_pool_points(pCommandLists, Count,
                                   (void *)queue->retire_slot, point);
            queue->vp_hw_totals.fallback += seg_total;
            init_sent = init_pool_count != 0;
            init_point = point;
         } else if (hr == E_OUTOFMEMORY) {
            for (at = 0; at < claimed_count; at++)
               d3d12_query_heap_release_init(claimed[at]);
         }
      }
   } else if (have_backend) {
      /* 有段、队列有组：在提交锁内按段次序交替运行主线片段与段执行表。每次
       * queue_submit 成功都更新 last_point，整批成功 submissions 加一。
       *
       * 这一路把命令按段拆成几次提交，带历史缓冲的列表的标记数据没法知道该挂
       * 在哪一个包上（系统在包完成时读它）：丢弃标记、照原样提交，写一行原因
       * （只写第一次）。视频处理列表不挂钩标记，这里只可能来自 DIRECT 列表。 */
      {
         uint32_t history_lists =
            queue_count_history_lists(pCommandLists, Count);

         if (history_lists != 0)
            D3D12_LOG_ONCE("video hardware segments",
                           "markers: queue %p: %u command list(s) carry a "
                           "history buffer, the video hardware segment path "
                           "submits without the marker data", (void *)queue,
                           history_lists);
      }
      hr = d3d12_vp_hw_execute_batch(dev, queue, queue->backend_queue,
                                     pCommandLists, Count, collected,
                                     init_pools, init_pool_count, &init_point,
                                     &point, &any_point, &init_sent);
      if (any_point) {
         queue->last_point = point;
         InterlockedExchange64(&queue->last_point_atomic, (LONG64)point);
         queue_note_pool_points(pCommandLists, Count,
                                (void *)queue->retire_slot, point);
      }
      if (SUCCEEDED(hr)) {
         queue->submissions++;
      } else if (hr == E_OUTOFMEMORY && !init_sent) {
         for (at = 0; at < claimed_count; at++)
            d3d12_query_heap_release_init(claimed[at]);
      }
   }

   /* 层级 2 的 NULL 块读 0：这一批可能写过保留资源的零页（带可写标志的资源经
    * 描述符写，以及各列表录制时记下的拷贝、解析、块拷贝与查询解析的目的），交出
    * 之后在同一队列上把这些零页填回 0。视频上下文组的队列不做：这里的清零经驱动
    * 自录的命令缓冲交出，d3d12_queue_internal_begin_locked 拒绝这类队列。解码与编码
    * 列表的立即写入在伴随段里就地清零（d3d12_video_aux.c），处理列表的输出写在
    * 录制时就地清零（d3d12_video_vp_record.c 的 pfnProcessFrame），三路都经
    * d3d12_reserved_record_zero_page_clear，清零因此在这类队列上同样录进交出的命令
    * 缓冲。 */
   if (have_backend && SUCCEEDED(bind_hr) && SUCCEEDED(hr) &&
       queue->video_group == NULL)
      clear_hr = d3d12_reserved_zero_pages_clear(dev, queue, pCommandLists,
                                                 Count,
                                                 "pfnExecuteCommandLists");

   ReleaseSRWLockExclusive(&queue->submit_lock);

   if (claimed_count != 0) {
      if (init_sent) {
         for (at = 0; at < claimed_count; at++)
            d3d12_log_verbose("pfnExecuteCommandLists: queue %p: query heap "
                              "%p initialized at the front of submission "
                              "point %llu: %u queries reset and written once",
                              (void *)queue, (void *)claimed[at],
                              (unsigned long long)init_point,
                              (unsigned)d3d12_query_heap_query_count(
                                 claimed[at]));
      } else {
         /* 初始化与这一批一起失败：一批写一行，列出前 4 个堆与各自的下标数、
          * 堆的总数、返回码与堆是否撤回认领。键带第一个堆的地址与返回码（日志
          * 模块登记时复制键的内容），不同的堆与不同的失败各写一行。 */
         char heaps[4 * 40];
         char key[64];
         size_t used = 0;

         heaps[0] = '\0';
         for (at = 0; at < claimed_count && at < 4; at++) {
            int n = snprintf(heaps + used, sizeof(heaps) - used, "%s%p (%u)",
                             at != 0 ? ", " : "", (void *)claimed[at],
                             (unsigned)d3d12_query_heap_query_count(
                                claimed[at]));

            if (n < 0 || (size_t)n >= sizeof(heaps) - used)
               break;
            used += (size_t)n;
         }
         snprintf(key, sizeof(key), "query heap init failed %p 0x%08lx",
                  (void *)claimed[0], (unsigned long)hr);
         d3d12_log_once("pfnExecuteCommandLists", key,
                        "pfnExecuteCommandLists: queue %p: %u query heap(s) "
                        "were not initialized: %s%s; the batch failed, backend "
                        "returned HRESULT 0x%08lx, %s",
                        (void *)queue, claimed_count, heaps,
                        claimed_count > 4 ? ", ..." : "", (unsigned long)hr,
                        hr == E_OUTOFMEMORY
                           ? "the claims are released and the next submission "
                             "initializes the heaps"
                           : "the heaps stay claimed");
      }
   }

   /* 回报放在锁外：pfnSetErrorCb 是运行时的回调，不在持有队列锁时调用。两条失败
    * 路径都先把设备置为已移除，再按认领只报一次；认领失败的只计数。 */
   if (FAILED(bind_hr)) {
      HRESULT reported;
      bool mark;

      /* 零页绑定失败与提交失败同一口径：内存不足照旧报 E_OUTOFMEMORY（资源留在
       * 链表上，下一批重试），其余置移除后按认领报一次。资源与返回码的原因行
       * 已由 d3d12_reserved.c 写出。 */
      reported = d3d12_removed_submit_report(bind_hr, &mark);
      D3D12_LOG_ONCE("reserved pending failed",
                     "pfnExecuteCommandLists: queue %p: the pending zero-page "
                     "bindings of reserved resources failed (HRESULT 0x%08lx), "
                     "%u command buffer(s) are not submitted, %s 0x%08lx via "
                     "pfnSetErrorCb",
                     (void *)queue, (unsigned long)bind_hr, collect_total,
                     mark ? "reporting" : "reported", (unsigned long)reported);
      if (mark) {
         d3d12_device_mark_removed(dev, "reserved zero-page binding", bind_hr);
         report_removed(dev);
      } else {
         report_error(dev, reported);
      }
   } else if (!have_backend) {
      D3D12_LOG_ONCE("no queue backend",
                     "pfnExecuteCommandLists: this build has no queue backend, "
                     "%u command buffer(s) are not submitted, reported "
                     "D3DDDIERR_DEVICEREMOVED (0x%08lx) via pfnSetErrorCb",
                     collect_total, (unsigned long)D3DDDIERR_DEVICEREMOVED);
      d3d12_device_mark_removed(dev,
                                "pfnExecuteCommandLists: no queue backend",
                                D3DDDIERR_DEVICEREMOVED);
      report_removed(dev);
   } else if (FAILED(hr)) {
      HRESULT reported;
      bool mark;

      /* 后端失败按纯函数折算：要报 E_OUTOFMEMORY 时照旧直接报；要报移除码时先
       * 置位，再按认领报一次。两个线程同时失败时只有一个置位成功，也只有一个认
       * 领成功。 */
      reported = d3d12_removed_submit_report(hr, &mark);
      D3D12_LOG_ONCE("submit failed",
                     "pfnExecuteCommandLists: queue %p submit of %u command "
                     "buffer(s) failed: backend returned HRESULT 0x%08lx, "
                     "%s 0x%08lx via pfnSetErrorCb (a removal is reported at "
                     "most once per device)",
                     (void *)queue, collect_total, (unsigned long)hr,
                     mark ? "reporting" : "reported", (unsigned long)reported);
      if (mark) {
         d3d12_device_mark_removed(dev, "queue_submit", hr);
         report_removed(dev);
      } else {
         report_error(dev, reported);
      }
   } else if (FAILED(clear_hr)) {
      HRESULT reported;
      bool mark;

      /* 应用的批已交出；零页没有清返回 0 时之后读 NULL 块可能读到写进去的数据，
       * 与提交失败同一口径报告（原因行已由 d3d12_reserved.c 写出）。 */
      reported = d3d12_removed_submit_report(clear_hr, &mark);
      D3D12_LOG_ONCE("zero page clear failed",
                     "pfnExecuteCommandLists: queue %p: clearing the zero pages "
                     "of reserved resources after the batch failed (HRESULT "
                     "0x%08lx), %s 0x%08lx via pfnSetErrorCb",
                     (void *)queue, (unsigned long)clear_hr,
                     mark ? "reporting" : "reported", (unsigned long)reported);
      if (mark) {
         d3d12_device_mark_removed(dev, "reserved zero page clear", clear_hr);
         report_removed(dev);
      } else {
         report_error(dev, reported);
      }
   }

   if (collected != NULL)
      HeapFree(GetProcessHeap(), 0, collected);
   if (claimed != NULL)
      HeapFree(GetProcessHeap(), 0, claimed);
}

bool
d3d12_queue_is_created(const struct d3d12_queue *queue)
{
   return queue != NULL && queue->magic == D3D12_QUEUE_MAGIC;
}

D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_queue_flags(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->flags
                                        : (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
}

void *
d3d12_queue_rt_handle(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->h_rt_command_queue : NULL;
}

void *
d3d12_queue_backend_queue(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->backend_queue : NULL;
}

void *
d3d12_queue_video_group(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->video_group : NULL;
}

uint64_t
d3d12_queue_submissions(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->submissions : 0;
}

void **
d3d12_queue_present_staging_slot(struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? &queue->present_staging : NULL;
}

/* 在提交锁内读：提交线程在同一把锁内写 last_point，64 位值在 32 位架构上不能保证
 * 一次读完。调用方不得持有提交锁（SRW 锁不可重入）。 */
uint64_t
d3d12_queue_last_point(const struct d3d12_queue *queue)
{
   struct d3d12_queue *q = (struct d3d12_queue *)queue;
   uint64_t point;

   if (!d3d12_queue_is_created(queue))
      return 0;
   AcquireSRWLockShared(&q->submit_lock);
   point = q->last_point;
   ReleaseSRWLockShared(&q->submit_lock);
   return point;
}

/* ---- 交给视频执行器、块映射与视频解码核心的六项 ---------------------------- */

/* 执行器（d3d12_video_exec.c）要读队列的设备、在队列的提交锁内执行、取下一个
 * 视频段号、记一次视频提交并取各上下文已等到的初始化点记录序号；块映射
 * （d3d12_tile_map.c）与视频解码核心（d3d12_video_dec_core.cpp）用其中的设备与
 * 提交锁。队列对象对外不透明，这六项放在这里实现；声明在 d3d12_queue_internal.h
 * （理由见那个头），不进公开的 d3d12_queue.h。 */
struct d3d12_device *
d3d12_queue_device(const struct d3d12_queue *queue)
{
   return d3d12_queue_is_created(queue) ? queue->dev : NULL;
}

void
d3d12_queue_lock_submit(struct d3d12_queue *queue)
{
   if (queue == NULL)
      return;
   AcquireSRWLockExclusive(&queue->submit_lock);
}

void
d3d12_queue_unlock_submit(struct d3d12_queue *queue)
{
   if (queue == NULL)
      return;
   ReleaseSRWLockExclusive(&queue->submit_lock);
}

/* 下一个段号：从 1 起，每调一次加一。调用方持有提交锁。 */
uint32_t
d3d12_queue_next_video_segment(struct d3d12_queue *queue)
{
   if (queue == NULL)
      return 0;
   return ++queue->video_segment;
}

/* 记一次视频提交：提交次数加一、最后一个信号点写本批最后一段的段号。视频批的
 * "点"就是段号，拆队列的销毁行据此写出这条队列交了多批、最后一段是第几段。 */
void
d3d12_queue_note_video_submission(struct d3d12_queue *queue, uint64_t point)
{
   if (queue == NULL)
      return;
   queue->submissions++;
   queue->last_point = point;
   InterlockedExchange64(&queue->last_point_atomic, (LONG64)point);
}

/* 视频上下文组的队列在 role 的上下文上已处理到的初始化点记录序号（视频执行器用，
 * 声明在 d3d12_queue_internal.h）：伴随队列一份，其余角色（MAIN）一份。调用方持有
 * 提交锁。队列为空时返回 NULL。 */
uint64_t *
d3d12_queue_video_init_seen(struct d3d12_queue *queue,
                            enum d3d12_video_role role)
{
   if (queue == NULL)
      return NULL;
   return role == D3D12_VIDEO_ROLE_COMPANION
             ? &queue->reserved_init_seen_companion
             : &queue->reserved_init_seen;
}

void
d3d12_vp_hw_queue_totals(const struct d3d12_queue *queue,
                         struct d3d12_vp_hw_totals *out)
{
   struct d3d12_queue *q = (struct d3d12_queue *)queue;

   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   if (!d3d12_queue_is_created(queue))
      return;
   AcquireSRWLockShared(&q->submit_lock);
   *out = q->vp_hw_totals;
   ReleaseSRWLockShared(&q->submit_lock);
}

struct d3d12_vp_hw_totals *
d3d12_queue_vp_hw_totals_rw(struct d3d12_queue *queue)
{
   if (!d3d12_queue_is_created(queue))
      return NULL;
   return &queue->vp_hw_totals;
}

HRESULT
d3d12_queue_present_handles(const struct d3d12_queue *queue,
                            void **out_rt_context, uint64_t *out_hw_queue,
                            bool *out_has_hw_queue)
{
   struct d3d12_device *dev;

   if (out_rt_context != NULL)
      *out_rt_context = NULL;
   if (out_hw_queue != NULL)
      *out_hw_queue = 0;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = false;

   if (!d3d12_queue_is_created(queue) || queue->dev == NULL ||
       out_rt_context == NULL || out_hw_queue == NULL ||
       out_has_hw_queue == NULL) {
      D3D12_LOG_ONCE("present handles params",
                     "pfnPresent: cannot read the queue present handles: queue "
                     "is %s, device is %s, out_rt_context is %s, out_hw_queue "
                     "is %s, out_has_hw_queue is %s; the present context and "
                     "queue stay empty",
                     d3d12_queue_is_created(queue) ? "created" : "not created",
                     (queue != NULL && queue->dev != NULL) ? "valid" : "NULL",
                     out_rt_context == NULL ? "NULL" : "valid",
                     out_hw_queue == NULL ? "NULL" : "valid",
                     out_has_hw_queue == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   dev = queue->dev;
   if (dev->backend == NULL || dev->backend->present->queue_present_handles == NULL) {
      D3D12_LOG_ONCE("no present handles backend",
                     "pfnPresent: queue %p: this build has no present handles "
                     "backend, the present context and queue stay empty",
                     (void *)queue);
      return E_FAIL;
   }

   /* 只读查询：后端转给 PanVK 一侧，失败原因由那一侧写出，这里只回答返回码。 */
   return dev->backend->present->queue_present_handles(dev, queue->backend_queue,
                                              out_rt_context, out_hw_queue,
                                              out_has_hw_queue);
}

/* ---- 私有 BO 延迟释放表的提交点提供者（UMC-KMOD.T564） --------------------
 * panvk 层的私有 BO 延迟释放表与 BO 缓存要知道"各 GPU 队列已提交的最大点"以及
 * "是否已完成"。D3D12 前端持有队列对象与各队列的完成时间线：这里把两个回调注册给
 * 内部 PanVK 逻辑设备。点 = 非视频队列提交时原子发布的 last_point（d3d12_retire_points
 * 不取提交锁、只读 last_point_atomic）；键是设备级稳定槽的地址（&dev->retire_slots[i]，
 * 建队列时占槽、拆队列时只标 GONE 并清掉句柄，不随 PanVK 队列释放而失效）；视频
 * 队列的 last_point 是段号不是后端时间线点，不纳入快照。完成判据 = 槽里存下的该队列
 * 完成时间线句柄直读 monitored fence 值（panvk_priv_bo_semaphore_done，不进内核；
 * 单测假后端没有真时间线时回退到假后端的 queue_point_done 替身）；槽已 GONE 时
 * 按已完成，不再解引用已拆队列。判点取 queue_list_lock 共享（只读槽与纯 CPU 直读
 * 都在锁内，不嵌套其它锁）。借用队列期间不再长期持 queue_list_lock（见
 * d3d12_queue_borrow_any），提交内对快照/判点的共享取锁不会与排队写者自死锁。
 *
 * 结构布局与 panvk 的 struct panvk_retire_point 相同（const void *key; uint64_t
 * point）。d3d12 层不 include panvk 头，用 d3d12_queue_install_points_provider 在
 * 建完逻辑设备后把两个回调交给 panvk 库。
 *
 * 队列数前提：快照缓冲上限 PANVK_RETIRE_MAX_POINTS=64（panvk_priv_bo_retire.h）
 * 与稳定槽数 D3D12_RETIRE_SLOT_COUNT=64 一致，D3D12 前端同设备的常用队列上限为 32
 * （命令 + 视频，非视频更少），64 足够且留余量；同一设备同时建超过 64 条非视频队列
 * 属超出前提，本函数按 max 截断超出部分（见 handback.md 的"没做完"）。 */
struct d3d12_retire_point_key {
   const void *key;
   uint64_t point;
};

static unsigned
d3d12_retire_points(void *ctx, void *out, unsigned max)
{
   struct d3d12_device *dev = ctx;
   struct d3d12_retire_point_key *points = out;
   unsigned n = 0;

   if (dev == NULL || out == NULL || max == 0)
      return 0;

   AcquireSRWLockShared(&dev->queue_list_lock);
   for (struct d3d12_queue *q = dev->queue_list_head; q != NULL && n < max;
        q = q->list_next) {
      uint64_t pt;

      if (q->video_group != NULL || q->backend_queue == NULL ||
          q->retire_slot == NULL)
         continue;
      pt = (uint64_t)InterlockedCompareExchange64(&q->last_point_atomic, 0, 0);
      if (pt == 0)
         continue;
      points[n].key = q->retire_slot;
      points[n].point = pt;
      n++;
   }
   ReleaseSRWLockShared(&dev->queue_list_lock);
   return n;
}

/* 键是不是本设备的稳定槽（按地址区间与对齐判定，不解引用调用方给的键）。 */
static struct d3d12_retire_slot *
device_retire_slot_for_key(struct d3d12_device *dev, const void *key)
{
   uintptr_t base, off;

   if (dev == NULL || key == NULL)
      return NULL;
   base = (uintptr_t)&dev->retire_slots[0];
   if ((uintptr_t)key < base)
      return NULL;
   off = (uintptr_t)key - base;
   if (off >= sizeof(dev->retire_slots) ||
       off % sizeof(dev->retire_slots[0]) != 0)
      return NULL;
   return &dev->retire_slots[off / sizeof(dev->retire_slots[0])];
}

/* 按提交点键判完成（命令池点表、拆队列 forget、等全部点与 panvk 提供者共用）。
 * 键是稳定槽时：槽 GONE/FREE 按已完成（不再解引用已释放的后端队列/时间线）；
 * 槽 ACTIVE 且是真 PanVK 设备时直读槽里存下的完成时间线（纯 CPU，锁内完成）；
 * 单测假后端没有完成时间线时回退到假的 queue_point_done（用槽里记的后端队列）。
 * 不是稳定槽的键：只在假后端单测里走假的 queue_point_done 替身（调用方直接给假
 * 队列指针），生产路径不认识的键按已完成、不解引用。 */
HRESULT
d3d12_queue_point_done_key(struct d3d12_device *dev, const void *key,
                           uint64_t point)
{
   extern bool panvk_priv_bo_semaphore_done(void *panvk_device,
                                             const void *sem_handle,
                                             uint64_t point);
   struct d3d12_retire_slot *slot;
   HRESULT hr;

   if (dev == NULL || key == NULL)
      return S_OK;
   slot = device_retire_slot_for_key(dev, key);
   if (slot != NULL) {
      AcquireSRWLockShared(&dev->queue_list_lock);
      if (slot->state != D3D12_RETIRE_SLOT_ACTIVE) {
         hr = S_OK;
      } else if (slot->completion != NULL) {
         bool done = panvk_priv_bo_semaphore_done(dev->logical_device,
                                                  slot->completion, point);
         hr = done ? S_OK : S_FALSE;
      } else if (dev->backend != NULL &&
                 dev->backend->queue_point_done != NULL) {
         hr = dev->backend->queue_point_done(dev, slot->backend_queue, point);
      } else {
         hr = S_FALSE;
      }
      ReleaseSRWLockShared(&dev->queue_list_lock);
      return hr;
   }
   if (!d3d12_device_backend_is_panvk(dev) && dev->backend != NULL &&
       dev->backend->queue_point_done != NULL)
      return dev->backend->queue_point_done(dev, (void *)(uintptr_t)key,
                                            point);
   return S_OK;
}

static bool
d3d12_retire_point_done(void *ctx, const void *key, uint64_t point)
{
   if (ctx == NULL || key == NULL)
      return true;
   return d3d12_queue_point_done_key((struct d3d12_device *)ctx, key, point) ==
          S_OK;
}

void
d3d12_queue_install_points_provider(struct d3d12_device *dev)
{
   /* 同一 DLL 里的 panvk 库符号（panvk_priv_bo.h 的同一签名，按 void* 参数写，
    * 两个头不互相包含）。 */
   extern void panvk_priv_bo_set_points_provider(
      void *panvk_device, void *ctx,
      unsigned (*points)(void *ctx, void *out, unsigned max),
      bool (*done)(void *ctx, const void *key, uint64_t point));

   if (dev == NULL || dev->logical_device == NULL ||
       !d3d12_device_backend_is_panvk(dev))
      return;
   /* done 由 d3d12 层给：key 是稳定槽 → 槽里的完成时间线句柄 → panvk 直读
    * （不进内核）。只给真 PanVK 后端注册：单测假后端没有真的 panvk_device。 */
   panvk_priv_bo_set_points_provider(dev->logical_device, dev, d3d12_retire_points,
                                     d3d12_retire_point_done);
}

/* 提交点提供者的只读测试入口：直接调注册给 panvk 的同一对函数（行为与
 * pfnExecuteCommandLists 成功处更新的队列 last_point 完全一致）。 */
unsigned
d3d12_queue_retire_points_for_test(struct d3d12_device *dev,
                                   struct d3d12_retire_point *out,
                                   unsigned max)
{
   return d3d12_retire_points(dev, out, max);
}

bool
d3d12_queue_retire_point_done_for_test(struct d3d12_device *dev,
                                       const void *key, uint64_t point)
{
   return d3d12_retire_point_done(dev, key, point);
}

/* 等本设备全部非视频队列的当前最后提交点完成（0 超时外的 1 ms 轮询，最多
 * timeout_ms）。应用堆销毁前调用：heap destroy 之后它的 BO 会 UNMAP 并销毁，
 * 必须等已提交工作完成（WDDM 的页表更新是立即的）。全完成/没有可查入口/设备
 * 移除回 true；超时回 false。不持队列链表锁做睡眠。 */
bool
d3d12_queue_wait_all_points(struct d3d12_device *dev, unsigned timeout_ms)
{
   unsigned long waited = 0;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->queue_point_done == NULL)
      return true;

   for (;;) {
      struct {
         const void *key;
         uint64_t point;
      } snap[D3D12_RETIRE_SLOT_COUNT];
      unsigned n = 0;
      bool all_done = true;

      /* 锁内只取快照（稳定槽键 + 原子读的 last_point）；判点在锁外用稳定槽键
       * 走 d3d12_queue_point_done_key（生产直读时间线、不持锁进内核；槽在并发拆
       * 队列后仍是有效键，见 GONE 按已完成）。 */
      AcquireSRWLockShared(&dev->queue_list_lock);
      for (struct d3d12_queue *q = dev->queue_list_head; q != NULL;
           q = q->list_next) {
         uint64_t pt;

         if (q->video_group != NULL || q->backend_queue == NULL)
            continue;
         if (q->retire_slot == NULL) {
            /* 稳定槽耗尽（同时活着的队列超过 64 条，超出前提）：保守按未完成。 */
            all_done = false;
            continue;
         }
         pt = (uint64_t)InterlockedCompareExchange64(&q->last_point_atomic, 0, 0);
         if (pt == 0)
            continue;
         if (n == D3D12_RETIRE_SLOT_COUNT) {
            all_done = false;
            break;
         }
         snap[n].key = q->retire_slot;
         snap[n].point = pt;
         n++;
      }
      ReleaseSRWLockShared(&dev->queue_list_lock);

      if (all_done) {
         for (unsigned i = 0; i < n; i++) {
            if (d3d12_queue_point_done_key(dev, snap[i].key, snap[i].point) !=
                S_OK) {
               all_done = false;
               break;
            }
         }
      }

      if (all_done)
         return true;
      if (waited >= timeout_ms)
         return false;
      Sleep(1);
      waited++;
   }
}
