/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 跨进程同步与提交收尾在 GPU 等待或信号失败时的记账，以及上下文记过失败之后的收尾
 * （复位状态、拆上下文的次序）。pan_context.c 的 panfrost_fence_server_sync、
 * panfrost_fence_server_signal、panfrost_context_reinit，pan_csf_wddm.c 的
 * csf_wddm_submit_finish 与 pan_csf.c 的 update_reset_status、get_device_reset_status、
 * csf_cleanup_context 调这一份，x64 主机单测 pan_sync_account_test 按各种成败组合
 * 逐组断言。
 *
 * 三条规则：
 *   - 排 GPU 等待之前先交出本上下文未提交的批次。GPU 等待排进上下文后，VidSch
 *     扣住本上下文此后的全部提交；留在上下文里的批次（图像拷贝、图像填充等经
 *     blitter 的命令不在派发时冲刷）若在等待之后才交出，队列顺序上位于等待之前的
 *     命令也要等这个栅栏。应用在主机上等这些命令、之后才让对方发信号时，两边互相
 *     等待。信号一侧本来就这样做，等待一侧与它对称。
 *   - 等待失败、信号失败、等待前读到 TDR 饱和值时记上下文失败（随后交出的快照带
 *     error，前端的事件报 CL_OUT_OF_RESOURCES）。信号失败时还要由 CPU 把栅栏推到
 *     要信号的点：等这个点的一方（另一条 OpenCL 队列、另一个进程、D3D11 一侧的
 *     Wait）否则永远等不到。
 *   - 作业已经交给 GPU 之后，一次信号失败也按已提交记账：本批的 BO 记上本批的完成
 *     点，且这个点必须会到（pan_submit_account）。不记点时 BO 留着更早的记录，回共用
 *     缓存后在本批执行完之前就被判空闲。
 *
 * 与 Windows 头无关：x64 主机单测在 linux 口径的编译选项下也能编。
 */
// 文档：CMP-FEAT-EXTM、D3D-GAL-FLUSH

#ifndef PAN_SYNC_ACCOUNT_H
#define PAN_SYNC_ACCOUNT_H

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "pipe/p_defines.h"

/* 栅栏读数饱和：TDR 后系统把监视栅栏置成这个值（pan_wddm_fence.h 的
 * PAN_WDDM_FENCE_TDR_VALUE），表示设备已丢。与 pan_fence_wait.h 一样单独写一份，
 * 避免判定依赖 WDDM 头 */
#define PAN_SYNC_VALUE_LOST UINT64_MAX

/*
 * 信号失败后 CPU 等本上下文已交出的作业做完的时限（纳秒）。调用线程在这里同步
 * 阻塞，D3D 的每次 Flush 与 OpenCL 的每次信号都可能走到；运行时若在本上下文上排过
 * 一个要由同一线程之后的调用才满足的 GPU 等待，这些作业永远不会执行完，无限等待就
 * 永远阻塞。真正在执行的作业在 TdrDelay（缺省 2 秒）内没有进展时，系统先发抢占
 * （约 1 秒）再复位，栅栏随之被置成饱和值、等待返回 -ENODEV；5 秒大于这段时间，
 * 超过它仍没到点，说明作业被一个不会到点的等待扣住。超时按组级失败处理。
 */
#define PAN_SYNC_FALLBACK_WAIT_NS (5ull * 1000 * 1000 * 1000)

/*
 * pipe_context::fence_server_sync（GPU 等一个栅栏）的记账。
 *
 * 排等待之前读一次栅栏当前值。读到饱和值时设备已丢：等待会当场满足，后面的作业
 * 读到对方没有写完的数据，所以不排等待，记上下文失败。排等待失败时后面的作业不再
 * 与对方同步，同样记上下文失败。两种失败都不推进信号量的 next（本侧没有配对对方
 * 的信号）。
 */
struct pan_server_sync_account {
   /* 先交出本上下文未提交的批次 */
   bool flush_first;
   /* 把 GPU 等待排进上下文 */
   bool queue_wait;
   /* 记上下文失败 */
   bool note_failed;
   /* 等待已经排进 GPU：上下文另持快照的一个引用，推过排入点 + 1 再放（pan_fence_life.h） */
   bool waited;
};

/* 排等待之前：current 是栅栏当前值 */
static inline struct pan_server_sync_account
pan_server_sync_plan(uint64_t current)
{
   struct pan_server_sync_account a = {0};

   if (current == PAN_SYNC_VALUE_LOST) {
      a.note_failed = true;
      return a;
   }
   a.flush_first = true;
   a.queue_wait = true;
   return a;
}

/* 排等待之后：wait_ret 是 pan_wddm_fence_wait_from_gpu 的返回值 */
static inline struct pan_server_sync_account
pan_server_sync_done(struct pan_server_sync_account a, int wait_ret)
{
   if (!a.queue_wait)
      return a;
   if (wait_ret != 0)
      a.note_failed = true;
   else
      a.waited = true;
   return a;
}

/*
 * pipe_context::fence_server_signal（GPU 信号一个栅栏）的记账。
 *
 * GPU 信号失败时，等这个点的一方永远等不到。改为 CPU 先等本上下文已交出的作业做完
 * （本上下文的点由排在作业之后的 GPU 信号推进），再把栅栏推到这个点，并记上下文
 * 失败：本侧随后交出的快照带 error，前端的事件报 CL_OUT_OF_RESOURCES。这个等待有
 * 时限（PAN_SYNC_FALLBACK_WAIT_NS）：超时说明作业被一个不会到点的等待扣住，按组级
 * 失败处理（先销毁组，再推上下文栅栏与这个栅栏，重建上下文），不在调用线程上永远
 * 阻塞。CPU 等本上下文失败（设备已丢）时照样推，不让等待方挂住，读到的结果由本侧
 * 的失败报出。CPU 推也失败时等待方仍等不到，只能写出原因；这时信号量的 next 与
 * 快照的点都不推进。
 */
struct pan_server_signal_account {
   /* 用 CPU 把栅栏推到点 */
   bool cpu_push;
   /* 推之前先按组级失败销毁组（等本上下文超时） */
   bool stop_group;
   /* 栅栏会到点：推进信号量的 next 与快照的点 */
   bool advance;
   /* 记上下文失败 */
   bool note_failed;
};

/* GPU 信号之后：gpu_ret 是 pan_wddm_fence_signal_from_gpu 的返回值 */
static inline struct pan_server_signal_account
pan_server_signal_after_gpu(int gpu_ret)
{
   struct pan_server_signal_account a = {0};

   if (gpu_ret == 0) {
      a.advance = true;
      return a;
   }
   a.cpu_push = true;
   a.note_failed = true;
   return a;
}

/* CPU 等本上下文之后：wait_ret 是等上下文点（时限 PAN_SYNC_FALLBACK_WAIT_NS）的
 * 返回值。到点或设备已丢时直接推；超时等其余失败时先按组级失败销毁组 */
static inline struct pan_server_signal_account
pan_server_signal_after_wait(struct pan_server_signal_account a, int wait_ret)
{
   if (a.cpu_push)
      a.stop_group = wait_ret != 0 && wait_ret != -ENODEV;
   return a;
}

/* CPU 推之后：cpu_ret 是 pan_wddm_fence_signal_from_cpu 的返回值 */
static inline struct pan_server_signal_account
pan_server_signal_after_cpu(struct pan_server_signal_account a, int cpu_ret)
{
   if (a.cpu_push)
      a.advance = cpu_ret == 0;
   return a;
}

/*
 * 一次提交的收尾（pan_csf_wddm.c 的 csf_wddm_submit_finish）的记账。
 *
 * 提交之后发两次 GPU 信号：先发 VM 时间线栅栏（点 vm_cur + 1），再发本上下文栅栏
 * （点 ctx_cur + 1，本上下文的等待与 BO 记录的原上下文点）。两次信号都排在这一批之后。
 * 记账要满足三条：
 *   - 作业已经交给 GPU，就必须为本批的 BO 挂点：不挂点时 BO 留着更早的记录，回共用缓存
 *     后在本批执行完之前就被判空闲，别的上下文取出后写入。
 *   - 已经排进 GPU 的 VM 点不能再分给下一批：放 VM 锁时记回这个点，否则下一批再发同一个
 *     值会被系统拒绝。BO 记的是上下文点（pan_bo_sync.h），不随 VM 点判空闲。
 *   - 上下文点与 BO 记录的点都必须会到：要么有排在本批之后的 GPU 信号，要么由 CPU 在
 *     确认本批执行完或组已停下之后推到。只记一个没有信号的点，等它的调用方会永远等；
 *     本批还在执行时就推到，BO 会在作业用完之前被判空闲。
 *
 * 只有上下文信号可以作本批的完成标志：上下文栅栏只由本上下文的组推进。VM 时间线由同一
 * 进程的所有组共同推进，别的组较大的点先到也会让"等 VM 点"满足，本批却还在执行。因此：
 *   - VM 信号失败、上下文信号成功：CPU 等上下文点到，再把 VM 栅栏推到本批的 VM 点。这个
 *     等待有时限（PAN_SYNC_FALLBACK_WAIT_NS），超时按组级失败处理。
 *   - 上下文信号失败（先在 GPU 上再发一次，第二次带上第一次登记的排队值，系统按已排队值
 *     拒绝的情形会通过）：没有确切的完成标志，按组级失败处理：先销毁组（内核驱动发
 *     TERMINATE 并等固件应答，之后组的作业不再执行），再由 CPU 把上下文栅栏推到新的
 *     上下文点、VM 栅栏推到本批的 VM 点，记上下文失败、置复位状态，随后重建上下文。
 *     组已经停下，按这些点判空闲不会把仍在执行的作业用的 BO 交出去。
 */
enum pan_submit_fallback {
   PAN_SUBMIT_FALLBACK_NONE = 0,
   /* VM 信号没有排进：CPU 等上下文点到（有时限），再把 VM 栅栏推到本批的 VM 点 */
   PAN_SUBMIT_FALLBACK_VM_AFTER_CTX,
   /* 没有确切的完成标志：组级失败（先停组，再推上下文栅栏与 VM 栅栏） */
   PAN_SUBMIT_FALLBACK_STOP_GROUP,
};

struct pan_submit_account {
   /* 作业已经交给 GPU：本批的 BO 要挂点 */
   bool submitted;
   /* 放 VM 锁时记回的点（下一批取它加一） */
   uint64_t vm_unlock_point;
   /* 本上下文的新点（ctx->point），也是本批 BO 记录的原上下文点 */
   uint64_t ctx_point;
   /* 记上下文失败：随后交出的快照带 error */
   bool note_failed;
   enum pan_submit_fallback fallback;
};

/* 上下文信号失败、VM 信号成功时，是否在 GPU 上再发一次上下文信号。设备已移除时再发
 * 也会失败，不发 */
static inline bool
pan_submit_retry_ctx_signal(int vm_ret, int ctx_ret)
{
   return vm_ret == 0 && ctx_ret != 0 && ctx_ret != -ENODEV;
}

/* 一次提交的记账。noop 为真时不发信号（前端 no-op 上下文），submit_ret 是 GROUP_SUBMIT
 * 的返回值，vm_ret 与 ctx_ret 是两次 GPU 信号的返回值（上下文信号已按
 * pan_submit_retry_ctx_signal 重发过），提交失败时不看。vm_cur 与 ctx_cur 是提交前的
 * VM 点与上下文点 */
static inline struct pan_submit_account
pan_submit_account(bool noop, int submit_ret, int vm_ret, int ctx_ret,
                   uint64_t vm_cur, uint64_t ctx_cur)
{
   struct pan_submit_account a = {
      .vm_unlock_point = vm_cur,
      .ctx_point = ctx_cur,
   };

   if (submit_ret != 0) {
      /* 作业没有交出：点不动，BO 不挂点 */
      a.note_failed = !noop;
      return a;
   }

   a.submitted = true;
   /* 点都前进：信号已排进的点不再分给下一批；没排进的点由 CPU 推到——VM 信号失败而上下文
    * 信号成功时 csf_signal_fallback 补推 VM 点，其余情形在组级失败时推两个点 */
   a.vm_unlock_point = vm_cur + 1;
   if (noop)
      return a;

   a.ctx_point = ctx_cur + 1;
   if (ctx_ret != 0) {
      a.fallback = PAN_SUBMIT_FALLBACK_STOP_GROUP;
      a.note_failed = true;
   } else if (vm_ret != 0) {
      a.fallback = PAN_SUBMIT_FALLBACK_VM_AFTER_CTX;
      a.note_failed = true;
   }
   return a;
}

/* VM_AFTER_CTX 之后：wait_ret 是等上下文点（时限 PAN_SYNC_FALLBACK_WAIT_NS）的返回值。
 * 到点时保持 VM_AFTER_CTX，调用方推 VM 栅栏；设备已丢（-ENODEV）时不推，饱和值已让
 * 等待方放行；超时等其余失败按组级失败处理 */
static inline struct pan_submit_account
pan_submit_after_ctx_wait(struct pan_submit_account a, int wait_ret)
{
   if (a.fallback != PAN_SUBMIT_FALLBACK_VM_AFTER_CTX || wait_ret == 0)
      return a;
   a.fallback = wait_ret == -ENODEV ? PAN_SUBMIT_FALLBACK_NONE
                                    : PAN_SUBMIT_FALLBACK_STOP_GROUP;
   return a;
}

/*
 * 上下文记过提交失败之后的收尾：复位状态与拆上下文的次序。
 *
 * 复位状态：组故障之后 csf_check_ctx_state_and_reinit 先记下这次复位（GUILTY 或
 * INNOCENT），再重建上下文。前端在检查点读 get_device_reset_status，读到非
 * PIPE_NO_RESET 才把这次复位报给上层，状态只在读走时清（pan_csf_reset_take）。
 * 重建成功不能把它清掉：csf_init_context 成功时按上游写法把状态写回 PIPE_NO_RESET，
 * 不补记的话前端看不到这次复位，被丢掉的工作按成功继续（panfrost_context_reinit
 * 在重建成功之后把重建之前记下的状态重新记一遍）。
 *
 * 拆解次序：清理先等本上下文栅栏。记过提交失败时只等有限的时间
 * （pan_csf_wddm.h 的 CSF_CLEANUP_FAILED_WAIT_NS），超时之后继续拆，这时在途作业可能
 * 仍在用 tiler heap，所以先销毁组：内核销毁在槽的组时发 TERMINATE 并等固件应答
 * （driver/group.c 的 RkgGroupDestroyWddm → RkgGroupKillLocked），应答之后这个组
 * 不再执行、不再访问 tiler heap（应答超时时组留在槽里等复位）；内核销毁 tiler heap
 * 时立即释放全部块，不查是否仍在使用（driver/heap.c 的 RkgHeapDestroyLocked）。
 * 上游 panthor 的清理先销毁 tiler heap，是因为那里等上下文栅栏没有时限且断言成功
 * （GPU 已空闲），次序无关。
 */

/* 记一次复位状态。GUILTY 覆盖一切，UNKNOWN 覆盖 INNOCENT，INNOCENT 只覆盖"没有
 * 复位"；PIPE_NO_RESET 不清（复位状态由 pan_csf_reset_take 读走时清）。source 是
 * 这次状态的来源串（编译期字面量），只在状态真的被改写时记下 */
static inline void
pan_csf_reset_note(enum pipe_reset_status *status, const char **source,
                   enum pipe_reset_status new_status, const char *new_source)
{
   switch (new_status) {
   case PIPE_GUILTY_CONTEXT_RESET:
      /* Guilty reset overrides everything. */
      *status = new_status;
      *source = new_source;
      break;
   case PIPE_UNKNOWN_CONTEXT_RESET:
      /* Preserve guilty reset, override otherwise. */
      if (*status != PIPE_GUILTY_CONTEXT_RESET) {
         *status = new_status;
         *source = new_source;
      }
      break;
   case PIPE_INNOCENT_CONTEXT_RESET:
      /* Preserve guilty/unknown resets, override otherwise. */
      if (*status != PIPE_GUILTY_CONTEXT_RESET &&
          *status != PIPE_UNKNOWN_CONTEXT_RESET) {
         *status = new_status;
         *source = new_source;
      }
      break;
   case PIPE_NO_RESET:
      break;
   default:
      assert(!"Invalid reset status");
      break;
   }
}

/* 前端读走复位状态：返回并清成 PIPE_NO_RESET。来源串不清：前端读到非零状态之后才
 * 取它（pan_csf.h 的 reset_source 注释） */
static inline enum pipe_reset_status
pan_csf_reset_take(enum pipe_reset_status *status)
{
   const enum pipe_reset_status taken = *status;

   *status = PIPE_NO_RESET;
   return taken;
}

/* 拆上下文时销毁组与 tiler heap 的两步。次序固定：组在 tiler heap 之前（理由见上面
 * 文件头的"拆解次序"）。csf_cleanup_context 按这一份执行，x64 主机单测按假的销毁
 * 函数记录调用次序 */
struct pan_csf_teardown_ops {
   void (*destroy_group)(void *cookie);
   void (*destroy_tiler_heap)(void *cookie);
};

static inline void
pan_csf_teardown_run(const struct pan_csf_teardown_ops *ops, void *cookie)
{
   ops->destroy_group(cookie);
   ops->destroy_tiler_heap(cookie);
}

#endif /* PAN_SYNC_ACCOUNT_H */
