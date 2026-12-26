/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-DEV-SYNC、VK-CMD-COMP、VK-DEV-ENUM、D12-INTG-ETW、VK-CMD-LOST、VK-CMD-GFX
 */

/* panvk_vX_gpu_queue.c 的 WDDM 实现（第一期＋第二期）：调度组创建/优先级/销毁、提交前在
 * GPU 侧等分页点、建 tiler 堆失败的日志、D3D12 提交标记的两个入口，以及从函数体内的
 * PAN_WDDM 分支收成的 11 个钩子。本文件只由 meson 在 PAN_WDDM 成立的两档
 * （Windows、Linux 来宾档）编入，所以不写平台条件。
 *
 * include 照抄 panvk_vX_gpu_queue.c（含它 PAN_WDDM 块里的那几条），搬过来的代码
 * 的编译上下文因此与原处相同；不抄那边文件开头的 WIN32_LEAN_AND_MEAN/NOMINMAX 一块：
 * Windows 档由编译命令行给这两个宏，来宾档不包含 windows.h。 */

#include "drm-uapi/panthor_drm.h"

#include "genxml/cs_builder.h"
#include "genxml/decode.h"

#include "panvk_buffer.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_device_init.h"
#include "panvk_device_memory.h"
#include "panvk_frag_diag.h"
#include "panvk_macros.h"
#include "panvk_queue.h"
#include "panvk_tiler_oom_diag.h"
#include "panvk_utrace.h"

#include "poly/geometry.h"

#include <inttypes.h>
#include <string.h>

#include "util/bitscan.h"
#include "util/log.h"
#include "util/os_misc.h"
#include "util/os_time.h"
#include "util/stack_array.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"
#include "vk_drm_syncobj.h"
#include "vk_log.h"

/* rk3588gpu-win：WDDM 提交层（组/提交/组状态/tiler heap）
 * 与上下文级同步助手（顺序纪律 = waits → SubmitCommand → signals，
 * 开发板已验） */
#include <errno.h>

#include "util/log.h"
#include "util/os_time.h"

#include "vk_wddm_sync.h"
#include "panvk_keyed_mutex.h"

#include "lib/kmod/pan_wddm_kmod.h"

#include "panvk_group_state.h"
#include "panvk_submit_batch.h"

#include "panvk_gpu_queue_wddm.h"

/* rk3588gpu-win：提交前在 GPU 侧等分页点。vm_bind（MAP/MakeResident）不再 CPU
 * 等分页 fence（lib/kmod 只记最大点），本批流引用的 BO 映射在 SubmitCommand
 * 之前等生效——WDK d3dukmdt.h：分页 fence 是"提交使用这些资源的命令
 * 之前"要同步的点。查询回 false（没有点/已完成/TDR 饱和）时零内核调用。
 * 0 = 不用等或等已排上；负值 = WaitFromGpu 失败（-ENODEV 等） */
int
panvk_gpu_queue_wait_paging(const struct panvk_device *dev,
                            uint32_t group_handle)
{
   struct pan_wddm_fence paging_fence;
   uint64_t paging_point = 0;

   if (!pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence,
                                      &paging_point))
      return 0;

   return pan_wddm_fence_wait_from_gpu(dev->kmod.dev, group_handle, 1,
                                       &paging_fence, &paging_point);
}

VkResult
create_group(struct panvk_gpu_queue *queue, panvk_group_priority group_priority)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(queue->vk.base.device->physical);

   STATIC_ASSERT(PANVK_SUBQUEUE_COUNT <= PAN_WDDM_MAX_GROUP_QUEUES);

   /* params = Linux 分支填 drm_panthor_group_create 的那组值
    * */
   struct pan_wddm_group_params params = {
      .group_priority = group_priority,
      .queue_count = PANVK_SUBQUEUE_COUNT,
      .compute_mask = phys_dev->compute_core_mask,
      .fragment_mask = phys_dev->fragment_core_mask,
      .tiler_mask = 1,
      .max_compute_cores = util_bitcount64(phys_dev->compute_core_mask),
      .max_fragment_cores = util_bitcount64(phys_dev->fragment_core_mask),
      .max_tiler_cores = 1,
   };
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      params.queues[i].priority = 1;
      params.queues[i].ringbuf_size = 64 * 1024;
   }

   int ret = pan_wddm_kmod_group_create(dev->kmod.dev, &params,
                                        &queue->group_handle);
   if (ret == -EACCES &&
       group_priority != PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM) {
      /* HIGH/RT 被 KMD 拒（wddm.h）→ 降 MEDIUM 重试一次
       *（-EACCES 归 4b 降级，kmod 层不代劳） */
      mesa_logw("panvk: group priority 0x%x denied by KMD, retrying MEDIUM",
                group_priority);
      params.group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
      ret = pan_wddm_kmod_group_create(dev->kmod.dev, &params,
                                       &queue->group_handle);
   }

   /* -ENODEV = DEVICE_REMOVED。返回别的值而内核设备
    * 已移除时，由 panvk_kmod_errorf 查出，同样报设备丢失。-ENOMEM 是内核驱动
    * 分不出组的命令环或同步对象，报设备内存不足。 */
   if (ret == -ENODEV)
      return panvk_kmod_errorf(
         dev, VK_ERROR_DEVICE_LOST,
         "Device removed when creating a scheduling group");
   if (ret)
      return panvk_kmod_errorf(
         dev, panvk_kmod_ret_to_result(ret),
         "Failed to create a scheduling group (priority 0x%x, %u queues, "
         "ring %u bytes each, kmod ret %d)",
         (unsigned)params.group_priority, (unsigned)params.queue_count,
         (unsigned)params.queues[0].ringbuf_size, ret);

   return VK_SUCCESS;
}

panvk_group_priority
get_group_priority(const VkDeviceQueueCreateInfo *create_info)
{
   const VkDeviceQueueGlobalPriorityCreateInfoKHR *priority_info =
      vk_find_struct_const(create_info->pNext,
                           DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR);
   const VkQueueGlobalPriorityKHR priority =
      priority_info ? priority_info->globalPriority
                    : VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;

   switch (priority) {
   case VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW;
   case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
   case VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH;
   case VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME;
   default:
      UNREACHABLE("Invalid global priority");
   }
}

void
destroy_group(struct panvk_gpu_queue *queue)
{
   const struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   /* rk3588gpu-win：= D3DKMTDestroyContext（pan_wddm_kmod.h；
    * 失败只 mesa_loge，无回滚可做） */
   pan_wddm_kmod_group_destroy(dev->kmod.dev, queue->group_handle);
}

/* 建 tiler 堆失败的次数。发布构建里 panvk_errorf 的文字只交给应用登记的调试
 * 回调，不进标准错误，所以原因另写一行：进程里第一次写全，之后只计数。 */
static uint32_t tiler_heap_fail_count;

void
log_tiler_heap_failure(const struct pan_wddm_tiler_heap_params *thp, int ret,
                       VkResult result)
{
   const uint32_t n = p_atomic_inc_return(&tiler_heap_fail_count);

   if (n == 1)
      mesa_loge("panvk: tiler heap not created (chunk size %u, initial chunks "
                "%u, max chunks %u, kmod ret %d); vkCreateDevice returns "
                "VkResult %d; later occurrences of this reason are only "
                "counted",
                (unsigned)thp->chunk_size, (unsigned)thp->initial_chunks,
                (unsigned)thp->max_chunks, ret, (int)result);
   else if (n % 64 == 0)
      mesa_loge("panvk: tiler heap creation failed %u times", n);
}

/* D3D12 一侧在 QueueSubmit2 之前记下这次提交的标记数据，之后清空。本函数只写
 * 队列对象的字段，不加锁：同一条队列的提交由 D3D12 前端串行化。 */
void
panvk_per_arch(gpu_queue_set_submit_markers)(
   struct vk_queue *vk_queue, const struct pan_wddm_submit_markers *markers)
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   queue->submit_markers = markers;
}

uint32_t
panvk_per_arch(gpu_queue_submit_markers_dropped_for_test)(
   struct vk_queue *vk_queue)
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   return p_atomic_read(&queue->submit_markers_dropped);
}

/* init_subqueue 的 WDDM 分支：提交 init CS 并等内部时间线完成（W3-9 第二期）。 */
VkResult
panvk_per_arch(gpu_queue_wddm_init_subqueue_submit)(
   struct panvk_device *dev, struct panvk_gpu_queue *queue,
   enum panvk_subqueue_id subqueue, uint64_t init_stream_addr,
   uint32_t init_stream_size)
{
   /* rk3588gpu-win：init CS = 一条流
    * group_submit → gpu_signal 内部时间线新点 → CPU vk_sync_wait 等该点
    * */
   struct pan_wddm_queue_stream init_stream = {
      .stream_addr = init_stream_addr,
      .queue_index = subqueue,
      .stream_size = init_stream_size,
   };

   /* TDR 窗口里（-ENODEV = DEVICE_REMOVED、fence 饱和
    * UINT64_MAX → DEVICE_LOST）原样上抛 VK_ERROR_DEVICE_LOST
    *（vkCreateDevice 允许回它），应用才知道该重建设备；内存不足同样原样
    * 上抛；其它失败仍 INITIALIZATION_FAILED（开发板专项：
    * 之前一律改写成 INITIALIZATION_FAILED，vkcompute -r 不走重建）。三处的
    * 错误码都由 panvk_device_init.h 的两张表给出，不各自改写。 */
   /* rk3588gpu-win：init CS 的流刚经 vm_bind 映射（分页可能未完成），先在
    * GPU 侧等分页点再提交（建队列路径，一次性，不在提交/Flush 热路径上） */
   int ret = panvk_gpu_queue_wait_paging(dev, queue->group_handle);
   if (!ret)
      ret = pan_wddm_kmod_group_submit(dev->kmod.dev, queue->group_handle, 1,
                                       &init_stream);
   /* 以下三处失败时，内核设备已移除而返回值不是 -ENODEV / VK_ERROR_DEVICE_LOST
    * 的情况由 panvk_kmod_errorf 查出，同样报设备丢失。 */
   if (ret)
      return panvk_kmod_errorf(
         dev, panvk_kmod_ret_to_result(ret),
         "Failed to initialized subqueue (group_submit: %d)", ret);

   VkResult sres =
      vk_wddm_sync_gpu_signal(queue->group_handle, queue->internal_sync,
                              ++queue->internal_point);
   if (sres != VK_SUCCESS)
      return panvk_kmod_errorf(dev, panvk_create_step_result(sres),
                               "Failed to signal the init CS fence (%d)", sres);

   sres = vk_sync_wait(&dev->vk, queue->internal_sync, queue->internal_point,
                       VK_SYNC_WAIT_COMPLETE, OS_TIMEOUT_INFINITE);
   if (sres != VK_SUCCESS)
      return panvk_kmod_errorf(dev, panvk_create_step_result(sres),
                               "Failed to wait for the init CS fence (%d)", sres);

   return VK_SUCCESS;
}

/* init_queue 的 WDDM 分支：读一致性判别实验的两个分片诊断标志（W3-9 第二期）。 */
void
panvk_per_arch(gpu_queue_wddm_frag_diag_flags)(struct panvk_device *dev,
                                                bool *plist_snap,
                                                bool *start_delay)
{
   const uint32_t coh_diag = pan_wddm_kmod_coherency_diag(dev->kmod.dev);

   (*plist_snap) = (coh_diag & PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP) != 0;
   /* 快照的对照空转（frag_start_delay）用同一块内存与同样的大小；与快照同开时
    * 只做快照 */
   (*start_delay) = !(*plist_snap) &&
                 (coh_diag & PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY) != 0;
}

/* init_tiler 的 WDDM 分支：创建 tiler heap 上下文并返回首 chunk GPU VA（W3-9 第二期）。 */
VkResult
panvk_per_arch(gpu_queue_wddm_tiler_heap_create)(
   struct panvk_device *dev, const struct panvk_physical_device *phys_dev,
   struct panvk_tiler_heap *tiler_heap, uint64_t *first_chunk_gpu_va)
{
   VkResult result;

   /* rk3588gpu-win：Escape 0xC0B（vm_id 无对应由
    * kmod 层填 0）；出参三值 = handle / heap ctx VA / 首 chunk VA */
   struct pan_wddm_tiler_heap_params thp = {
      .chunk_size = tiler_heap->chunk_size,
      .initial_chunks = phys_dev->csf.tiler.initial_chunks,
      .max_chunks = phys_dev->csf.tiler.max_chunks,
      .target_in_flight = 65535,
   };
   struct pan_wddm_tiler_heap_info thi = {0};

   int ret = pan_wddm_kmod_tiler_heap_create(dev->kmod.dev, &thp, &thi);
   if (ret) {
      /* 内核设备已移除时报设备丢失，应用才知道应当销毁重建：返回 -ENODEV 的
       * 直接按丢失报，返回别的值的由 panvk_kmod_errorf 查出。-ENOMEM 是内核
       * 驱动分不出初始块（本进程的内核对象地址预留区或内存用尽），报设备
       * 内存不足。 */
      result = panvk_kmod_errorf(
         dev, panvk_kmod_ret_to_result(ret),
         "Failed to create a tiler heap context (chunk size %u, initial "
         "chunks %u, max chunks %u, kmod ret %d)",
         (unsigned)thp.chunk_size, (unsigned)thp.initial_chunks,
         (unsigned)thp.max_chunks, ret);
      log_tiler_heap_failure(&thp, ret, result);
      return result;
   }

   tiler_heap->context.handle = thi.handle;
   tiler_heap->context.dev_addr = thi.tiler_heap_ctx_gpu_va;
   (*first_chunk_gpu_va) = thi.first_heap_chunk_gpu_va;

   return VK_SUCCESS;
}

/* cleanup_tiler 的 WDDM 分支：销毁 tiler heap 上下文（W3-9 第二期）。 */
void
panvk_per_arch(gpu_queue_wddm_tiler_heap_destroy)(
   struct panvk_device *dev, struct panvk_tiler_heap *tiler_heap)
{
   /* rk3588gpu-win：Escape 0xC0C，destroy 传回 create 出参的 handle。
    * 失败不 assert——TDR 后同进程 hDevice 全判 REMOVED，
    * Escape 必回 0xC00002B6，heap 随 VM/设备一起没了；开发板
    * 撞上 vkCreateDevice 时这里 assert
    * 把进程 abort 了。kmod 层已 mesa_loge，这里只补一条 debug */
   int ret = pan_wddm_kmod_tiler_heap_destroy(dev->kmod.dev,
                                              tiler_heap->context.handle);
   if (ret)
      mesa_logd("panvk: tiler heap destroy failed (%d), ignored", ret);
}

/* panvk_queue_submit_init_waits 的 WDDM 分支：把等待列表拆成并行数组（W3-9 第二期）。 */
void
panvk_per_arch(gpu_queue_wddm_init_waits)(
   const struct vk_queue_submit *vk_submit, struct vk_sync **wait_syncs,
   uint64_t *wait_values, uint32_t *wait_count)
{
   /* rk3588gpu-win：sync-only qsubmit 不建；
    * waits 拆成两数组，提交前一次 vk_wddm_sync_gpu_wait 带全部对象
    * */
   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      wait_syncs[i] = vk_submit->waits[i].sync;
      wait_values[i] = vk_submit->waits[i].wait_value;
   }
   (*wait_count) = vk_submit->wait_count;
}

/* panvk_queue_submit_ioctl 的 WDDM 分支前段：在 GPU 侧等外部等待对象（W3-9 第二期）。 */
VkResult
panvk_per_arch(gpu_queue_wddm_submit_waits)(struct panvk_gpu_queue *queue,
                                            uint32_t wait_count,
                                            struct vk_sync **wait_syncs,
                                            uint64_t *wait_values)
{
   /* rk3588gpu-win：顺序纪律 = waits（GPU 等）→ SubmitCommand → signals
    *（先于信号的 WaitFromGpu 被接受，VidSch 扣住
    * 该上下文后续提交）。等待一次调用带全部对象（d3dkmthk.h） */
   if (wait_count) {
      VkResult wres = vk_wddm_sync_gpu_wait(queue->group_handle,
                                            wait_count,
                                            (struct vk_sync *const *)
                                               wait_syncs,
                                            wait_values);
      if (wres != VK_SUCCESS)
         return vk_queue_set_lost(&queue->vk, "WaitFromGpu failed: %d", wres);
   }

   return VK_SUCCESS;
}

/* panvk_queue_submit_ioctl 的 WDDM 分支后段：分包提交命令流并挂标记（W3-9 第二期）。 */
VkResult
panvk_per_arch(gpu_queue_wddm_submit_streams)(
   const struct panvk_device *dev, struct panvk_gpu_queue *queue,
   uint32_t qsubmit_count, bool *cut_after,
   struct pan_wddm_queue_stream *streams)
{
   int ret;

   /* 一次 SubmitCommand 至多 PAN_WDDM_MAX_GROUP_QUEUES(=8) 条流，
    * > 8 按顺序分多次。
    * rk3588gpu-win：有段时在段末也分包，一段一个包，让系统的进展与超时按段计 */
   /* 这次提交一个包也没有（例如零条命令缓冲的提交）：标记没有提交包可挂，
    * 丢弃并写一次原因。 */
   if (qsubmit_count == 0 && queue->submit_markers != NULL) {
      if (p_atomic_inc_return(&queue->submit_markers_dropped) == 1)
         mesa_loge("panvk: queue %p (hContext=0x%x): markers dropped: this "
                   "submission has no packet (log type %u, "
                   "RenderCBSequence %u, %u batch(es), %u history buffer(s)); "
                   "later drops for this reason are only counted",
                   (void *)queue, queue->group_handle,
                   queue->submit_markers->log_type,
                   queue->submit_markers->render_cb_sequence,
                   queue->submit_markers->batch_count,
                   queue->submit_markers->history_buffer_count);
      queue->submit_markers = NULL;
   }

   for (uint32_t off = 0; off < qsubmit_count;) {
      const uint32_t n = panvk_submit_packet_streams(
         cut_after, qsubmit_count, off,
         PAN_WDDM_MAX_GROUP_QUEUES);
      /* 标记数据只挂在这次提交的最后一个包上：系统在一个包完成的 DPC 里读这个
       * 包所带历史缓冲的时间戳，挂在前面的包上时后面的包还没写（模块文档
       * rk3588gpu-win/docs/d3d12/integration/etw-markers/）。最后一个包是 off + n 到达
       * qsubmit_count 的那一个。用过即清空：同一次 QueueSubmit2 被拆成几次驱动
       * 提交时，标记不会挂两次。 */
      const bool last = off + n == qsubmit_count;
      const struct pan_wddm_submit_markers *markers =
         last ? queue->submit_markers : NULL;

      if (last)
         queue->submit_markers = NULL;

      ret = markers != NULL
               ? pan_wddm_kmod_group_submit_markers(
                    dev->kmod.dev, queue->group_handle, n,
                    &streams[off], markers)
               : pan_wddm_kmod_group_submit(dev->kmod.dev,
                                            queue->group_handle, n,
                                            &streams[off]);
      if (ret)
         return vk_queue_set_lost(&queue->vk, "GROUP_SUBMIT failed: %d", ret);

      off += n;
   }

   return VK_SUCCESS;
}

/* panvk_queue_submit_process_signals 的 WDDM 分支：在 GPU 侧发信号（W3-9 第二期）。 */
void
panvk_per_arch(gpu_queue_wddm_process_signals)(
   struct panvk_device *dev, struct panvk_gpu_queue *queue,
   const struct vk_queue_submit *vk_submit, bool force_sync,
   uint32_t utrace_queue_mask)
{
   /* rk3588gpu-win：信号直挂用户对象（drmSyncobjTransfer/Reset 块整删）。顺序纪律：
    * 全在 SubmitCommand 之后，VidSch 保证排在本次各流之后执行
    */
   if (force_sync) {
      /* 原 :1183-1187 的 TimelineWait = gpu_signal 内部时间线新点 + CPU 等 */
      VkResult res = vk_wddm_sync_gpu_signal(queue->group_handle,
                                             queue->internal_sync,
                                             ++queue->internal_point);
      if (res != VK_SUCCESS) {
         vk_queue_set_lost(&queue->vk, "force_sync signal failed: %d", res);
         return;
      }
      res = vk_sync_wait(&dev->vk, queue->internal_sync,
                         queue->internal_point, VK_SYNC_WAIT_COMPLETE,
                         OS_TIMEOUT_INFINITE);
      /* TDR 后 fence 饱和 → DEVICE_LOST，不 assert */
      if (res != VK_SUCCESS) {
         vk_queue_set_lost(&queue->vk, "force_sync wait failed: %d", res);
         return;
      }
   }

   /* 同一次提交里要发的信号合并成一个信号包（一次 syscall；换算与"已发信号"
    * 跳过见 vk_wddm_sync_gpu_signal_many，最终落到
    * pan_wddm_fence_signal_many_from_gpu）。失败时仍照原来的口径按队列丢失上报。 */
   if (vk_submit->signal_count > 0) {
      STACK_ARRAY(struct vk_sync *, syncs, vk_submit->signal_count);
      STACK_ARRAY(uint64_t, values, vk_submit->signal_count);

      for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
         syncs[i] = vk_submit->signals[i].sync;
         values[i] = vk_submit->signals[i].signal_value;
      }

      VkResult res = vk_wddm_sync_gpu_signal_many(
         queue->group_handle, vk_submit->signal_count, syncs, values);

      STACK_ARRAY_FINISH(syncs);
      STACK_ARRAY_FINISH(values);

      if (res != VK_SUCCESS)
         vk_queue_set_lost(&queue->vk, "SignalFromGpu failed: %d", res);
   }

   if (utrace_queue_mask) {
      /* 点值同原 :1202-1206（utrace.next_value 递增；flush data 的 CPU 等走
       * 通用 vk_sync_wait，panvk_utrace.c 不需要改） */
      VkResult res = vk_wddm_sync_gpu_signal(queue->group_handle,
                                             queue->utrace.sync,
                                             queue->utrace.next_value++);
      if (res != VK_SUCCESS)
         vk_queue_set_lost(&queue->vk, "SignalFromGpu(utrace) failed: %d", res);

      /* process flushed events after the syncobj is set up */
      u_trace_context_process(&dev->utrace.utctx, false);
   }
}

/* panvk_per_arch(gpu_queue_submit) 的 WDDM 分支：信号 prelude 完成点（W3-9 第二期）。 */
VkResult
panvk_per_arch(gpu_queue_wddm_signal_prelude)(struct panvk_gpu_queue *queue,
                                              uint64_t prelude_fence_point)
{
   VkResult result;

   VkResult sres = vk_wddm_sync_gpu_signal(
      queue->group_handle, queue->prelude.sync,
      prelude_fence_point);
   if (sres != VK_SUCCESS) {
      /* 信号未发出：这个点永远不会被 signal，不能挂进可等待的退休项。
       * 队列已按丢失标记，直接回退本次点并让 cleanup 释放 prelude 内存。 */
      result = vk_queue_set_lost(
         &queue->vk, "prelude fence signal failed: %d", sres);
      if (queue->prelude.point == prelude_fence_point)
         queue->prelude.point--;
      return result;
   }

   return VK_SUCCESS;
}

/* panvk_per_arch(destroy_gpu_queue) 的 WDDM 分支：汇总组状态查询未知次数（W3-9 第二期）。 */
void
panvk_per_arch(gpu_queue_wddm_log_group_state_unknown)(
   struct panvk_gpu_queue *queue)
{
   const uint32_t unknown = p_atomic_read(&queue->group_state_unknown_count);
   if (unknown > 1)
      mesa_logw("panvk: queue %p (hContext=0x%x): group state query failed "
                "with err=-ENOMEM %u times in total",
                (void *)queue, queue->group_handle, unknown);
}

/* panvk_per_arch(gpu_queue_check_status) 的 WDDM 分支：查询并判定调度组状态（W3-9 第二期）。 */
VkResult
panvk_per_arch(gpu_queue_wddm_check_group_state)(struct panvk_device *dev,
                                                 struct panvk_gpu_queue *queue)
{
   /* rk3588gpu-win：Escape 0xC0A 按 hContext 定位（见 driver/escape.c）
    * RKGPU_PANTHOR_GROUP_STATE_* 与 DRM_PANTHOR_GROUP_STATE_*
    * 同值（rk3588gpu_uapi.h） */
   uint32_t state = 0, fatal_queues = 0, nt = 0;
   int ret = pan_wddm_kmod_group_get_state_nt(dev->kmod.dev,
                                              queue->group_handle, &state,
                                              &fatal_queues, &nt);

   /* 三种结果的取舍见 panvk_group_state.h。运行时要求返回 VK_ERROR_DEVICE_LOST
    * 之前已标记丢失，所以判丢的分支一律经 vk_queue_set_lost 返回。 */
   switch (panvk_group_state_judge(ret, state)) {
   case PANVK_GROUP_STATE_OK:
      return VK_SUCCESS;

   case PANVK_GROUP_STATE_UNKNOWN:
      panvk_group_state_note_unknown(&queue->group_state_unknown_count, queue,
                                     queue->group_handle, ret, nt);
      return VK_SUCCESS;

   case PANVK_GROUP_STATE_LOST:
   default:
      return vk_queue_set_lost(&queue->vk,
                               "group state: hContext=0x%x, err=%d, nt=0x%08x, "
                               "state=0x%x, fatal_queues=0x%x",
                               queue->group_handle, ret, nt, state,
                               fatal_queues);
   }
}
