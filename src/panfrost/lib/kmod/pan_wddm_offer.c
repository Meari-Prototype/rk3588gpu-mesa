/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * pan_wddm_kmod.c 按职责拆出的 BO 让出/收回模块：让出、收回与只改状态的入口、
 * 让出阈值环境变量解析、让出/收回计数与逐次日志、提交期已让出 BO 拒绝挂点。
 * 内容自原 pan_wddm_kmod.c L1717-1734(计数)、L5618-6014、L7270-7314 原样搬移。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#ifdef _WIN32
/* 顶层 meson.build 已在命令行定义 WIN32_LEAN_AND_MEAN；加守卫以免宏重定义告警 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>       /* _getpid：预算采样行的进程号 */
#include <winternl.h>      /* NTSTATUS（d3dkmthk.h 用它但自己不定义） */
#include <d3dkmthk.h>
#else
/* Linux 来宾档：类型由 ABI 头提供，不包含 Windows SDK 头 */
#include "pan_wddm_abi_dev.h"
#include "pan_wddm_abi_alloc.h"
#include "pan_wddm_abi_sync.h"
#include <unistd.h>        /* getpid：预算采样行的进程号 */
#endif

#include <assert.h>
#include <errno.h>      /* 让出阈值环境变量解析的 ERANGE；errno 返回码 */
#include <inttypes.h>
#include <stdio.h>      /* snprintf：拼导入成功那一行的前缀 */
#include <stdlib.h>     /* strtoull：解析让出阈值环境变量 */
#include <string.h>

#include "rk3588gpu_wddm.h"   /* Escape 信封/码表、RKG_ALLOC_PRIV2、RKG_PROT_*、QAI 头 */
#include "rk3588gpu_uapi.h"   /* rkgpu_panthor_dev_query 与 DEV_QUERY 四类结构 */
/* 两个 Windows 前端共用的共享描述块（只读包含）VK 导入档按它判"布局由描述块
 * 承担"，有合格描述块时头部字段一个都不核 */
#include "pan_wddm_shared_desc.h"
/* 可共享分配的运行时私有数据（导出时写 D3D12 认得的一份，按全局句柄打开时
 * 从中取键控互斥） */
#include "pan_wddm_rt_priv.h"
#include "pan_wddm_keyed_mutex_status.h"
#include "pan_wddm_rt_version.h"

#include "util/macros.h"
#include "util/os_misc.h"   /* os_get_option：让出阈值的环境变量 */
#include "util/os_time.h"   /* OS_TIMEOUT_INFINITE */
#include "c11/threads.h"    /* 已让出的 BO 被批次引用的线程本地记录 */

#include "pan_kmod.h"
#include "pan_kmod_backend.h"
#include "pan_wddm_kmod.h"
#include "pan_wddm_fence.h"   /* VM 时间线的 monitored fence 原语 */
/* 设备结构 pan_wddm_kmod_dev 与 to_wddm_dev 在私有头里，与
 * pan_wddm_kmod_submit.c（组/提交/tiler heap）共用；本文件的 bo/vm 结构
 * 与 to_wddm_bo/to_wddm_vm 只有本文件用，定义在下面 */
#include "pan_wddm_kmod_priv.h"
/* 置错误态的那一次补读设备状态的日志拼行（纯函数） */
#include "pan_wddm_devstate_log.h"
/* 传输表（struct pan_wddm_xport）与 KMT 传输实例声明 */
#include "pan_wddm_xport.h"
#include "pan_wddm_kmod_video.h"   /* pan_wddm_kmod_video_dev_destroyed */
#include "pan_wddm_kmod_video_paging.h"   /* pan_wddm_kmod_video_forget_paging_fence */
/* 分配日志（ETW）的登记记录与事件——每个 BO 一条记录。
 * Linux 来宾没有 ETW（也无法链接 advapi32），包含与调用都在 Windows 档。 */
#ifdef _WIN32
#include "pan_wddm_umdetw.h"
#endif

/* ---- rk3588gpu-win：BO 级让出与收回的拒绝日志 ----
 * 同一个原因只写第一次全文，之后只累加计数，不再写日志
 * （"拒绝要写原因"）。计数不加锁：多线程下偶尔多写
 * 一行，不影响判读。逐次的让出 / 收回数量由调用方的计数器出。 */
static unsigned offer_invalid_logs;        /* 让出回 0xC000000D */
static unsigned offer_deverr_logs;         /* 让出回设备移除 */
static unsigned offer_other_logs;          /* 让出回其它失败 */
static unsigned offer_repeat_logs;         /* 重复让出 */
static unsigned reclaim_fail_invalid_logs; /* 收回回 0xC000000D */
static unsigned reclaim_fail_deverr_logs;  /* 收回回设备移除 */
static unsigned reclaim_fail_other_logs;   /* 收回回其它失败 */
static unsigned reclaim_no_vm_logs;        /* 收回找不到 VM 记分页点 */
static unsigned reclaim_not_offered_logs;  /* 没让出就收回 */
static unsigned offered_ref_logs;          /* 已让出的 BO 被批次引用 */
static unsigned offered_submit_logs;       /* 因此拒绝提交 */
static unsigned mark_offered_invalid_logs;   /* 只改状态时参数不合法 */
static unsigned mark_reclaimed_invalid_logs; /* 只改状态时参数不合法 */

/* ---- rk3588gpu-win：BO 级让出与收回（/ 的 U2，
 *       让出前先丢 Lock2 映射） ---- */

/* 不加锁：多线程下偶有多写一行、少记一次，不影响判读（同） */
struct pan_wddm_kmod_offer_stats pan_wddm_offer_stats;

/*
 * 让出。顺序固定：先丢常驻的整 BO Lock2 映射，再按分配句柄调传输层——反过来
 * VidMm 会回 0xC000000D。
 * 优先级由调用方给：BO 缓存钩子传 LOW，应用让出传运行时值。Flags 全 0（不
 * AllowDecommit、不 OfferImmediately；开发板无标志的让出成功）。
 *
 * 重复让出直接算成功、不再调内核：同一块 BO 让出两次，VidMm 那边多一条设备命令，
 * 结果一样，UMD 没必要付。失败按"没让出"处理：offered 与 resident 状态不变，GPU
 * 与 CPU 仍然能用（失败只写日志，第一次写全文，之后计数）。但映射已在上面那次
 * wddm_bo_drop_cpu_map_locked 里丢掉，成功失败都一样：调用方必须在让出之后
 * 无条件清 panfrost 的 `bo->ptr.cpu`，失败后再用 CPU 要重新 mmap。
 */
bool
pan_wddm_kmod_bo_offer(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                       unsigned priority)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_kmod_bo *wbo;
   D3DKMT_OFFERALLOCATIONS o;
   D3DKMT_HANDLE h;
   NTSTATUS nt;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops)
      return false;

   wdev = to_wddm_dev(dev);
   wbo = to_wddm_bo(bo);

   /* 丢映射、让出与置位整段在映射锁里：映射线程不会在丢映射与让出之间重新
    * Lock2，让出时分配一定不带映射 */
   simple_mtx_lock(&wbo->map_lock);
   if (wbo->offered) {
      simple_mtx_unlock(&wbo->map_lock);
      if (pan_wddm_log_now(&offer_repeat_logs))
         mesa_loge("pan_wddm_kmod: offer ignored, bo=%p alloc=0x%x is already "
                   "offered", (void *)bo, bo->handle);
      return true;
   }

   /* 让出前先丢映射：带映射的分配 VidMm 回 0xC000000D */
   pan_wddm_bo_drop_cpu_map_locked(wbo);

   h = (D3DKMT_HANDLE)bo->handle;
   memset(&o, 0, sizeof(o));
   o.hDevice = wdev->hDevice;
   o.HandleList = &h;      /* 只按分配句柄：本后端没有资源句柄的映射 */
   o.NumAllocations = 1;
   o.Priority = priority;
   nt = PAN_WDDM_CALL(wdev, offer_allocations, &o);

   if (nt != 0) {
      simple_mtx_unlock(&wbo->map_lock);
      if (nt == PAN_WDDM_NT_INVALID_PARAM) {
         if (pan_wddm_log_now(&offer_invalid_logs))
            mesa_loge("pan_wddm_kmod: offer refused, bo=%p alloc=0x%x size=%" PRIu64
                      " nt=0x%08lX INVALID_PARAMETER (still mapped, or the "
                      "runtime rejected the handle)", (void *)bo, bo->handle,
                      bo->size, (unsigned long)nt);
      } else if (nt == PAN_WDDM_NT_DEVICE_REMOVED) {
         if (pan_wddm_log_now(&offer_deverr_logs))
            mesa_loge("pan_wddm_kmod: offer refused, bo=%p alloc=0x%x size=%" PRIu64
                      " nt=0x%08lX DEVICE_REMOVED", (void *)bo, bo->handle,
                      bo->size, (unsigned long)nt);
      } else {
         if (pan_wddm_log_now(&offer_other_logs))
            mesa_loge("pan_wddm_kmod: offer failed, bo=%p alloc=0x%x size=%" PRIu64
                      " nt=0x%08lX, treated as not offered", (void *)bo,
                      bo->handle, bo->size, (unsigned long)nt);
      }
      return false;
   }

   wbo->offered = true;
   /* 分配已交给 VidMm：驻留作废，下次 MAP 重新 MakeResident */
   wbo->resident = false;
   pan_wddm_resid_note_not_resident(wbo);
   simple_mtx_unlock(&wbo->map_lock);
   return true;
}

/*
 * 收回。STATUS_PENDING 时分页 fence 并进 BO 所在 VM 的 paging_pending——提交前在
 * GPU 上等这一段已经接好（pan_wddm_kmod_vm_paging_point ← pan_csf.c
 * 等待集），这里不重复接。fence 0 = 不用等；比现值小由记点函数的取 max 吸收，
 * 不倒退。返回 0 时出参 fence 不是内核写的，不记（原因写在函数体里记点的那一段）。
 *
 * 没让出就收回：不再调内核，直接回 OK（VidMm 那里本来就是驻留的）。结果一律交给
 * 调用方：DISCARDED 时内容按无效处理，别回读。STATUS_PENDING 表示收回已受理，
 * 内容结果与成功时一样有效，另带要等的 fence，BO 不再算已让出。真正的失败才保持已让出，
 * 调用方按"内容已丢弃"处理最安全，内容可能与 VidMm 的换入赛运行。
 */
enum pan_wddm_kmod_reclaim_result
pan_wddm_bo_reclaim_locked(struct pan_wddm_kmod_dev *wdev,
                       struct pan_wddm_kmod_bo *wbo)
{
   struct pan_kmod_bo *bo = &wbo->base;
   struct pan_wddm_kmod_vm *wvm;
   struct pan_kmod_vm *vm;
   D3DKMT_RECLAIMALLOCATIONS2 r;
   D3DDDI_RECLAIM_RESULT result = D3DDDI_RECLAIM_RESULT_DISCARDED;
   D3DKMT_HANDLE h;
   NTSTATUS nt;

   simple_mtx_assert_locked(&wbo->map_lock);
   if (!wbo->offered) {
      if (pan_wddm_log_now(&reclaim_not_offered_logs))
         mesa_loge("pan_wddm_kmod: reclaim ignored, bo=%p alloc=0x%x was not "
                   "offered", (void *)bo, bo->handle);
      return PAN_WDDM_KMOD_RECLAIM_OK;
   }

   /* 分页队列在 VM 上：独占 VM 的 BO 直接用，其余用最后一次 MAP 记下的 */
   vm = bo->exclusive_vm ? bo->exclusive_vm : wbo->vm;
   if (vm == NULL) {
      if (pan_wddm_log_now(&reclaim_no_vm_logs))
         mesa_loge("pan_wddm_kmod: reclaim refused, bo=%p alloc=0x%x size=%" PRIu64
                   " has no VM to record the paging fence, stays offered",
                   (void *)bo, bo->handle, bo->size);
      return PAN_WDDM_KMOD_RECLAIM_FAILED;
   }
   wvm = to_wddm_vm(vm);

   h = (D3DKMT_HANDLE)bo->handle;
   memset(&r, 0, sizeof(r));
   r.hPagingQueue = wvm->hPagingQueue;
   r.HandleList = &h;
   r.NumAllocations = 1;
   r.pResults = &result;
   nt = PAN_WDDM_CALL(wdev, reclaim_allocations, &r);

   if (!pan_wddm_nt_ok(nt)) {
      /* 真失败时传输层已把 PagingFenceValue 清 0，结果数组不可读 */
      if (nt == PAN_WDDM_NT_INVALID_PARAM) {
         if (pan_wddm_log_now(&reclaim_fail_invalid_logs))
            mesa_loge("pan_wddm_kmod: reclaim failed, bo=%p alloc=0x%x size=%" PRIu64
                      " nt=0x%08lX INVALID_PARAMETER, stays offered",
                      (void *)bo, bo->handle, bo->size, (unsigned long)nt);
      } else if (nt == PAN_WDDM_NT_DEVICE_REMOVED) {
         if (pan_wddm_log_now(&reclaim_fail_deverr_logs))
            mesa_loge("pan_wddm_kmod: reclaim failed, bo=%p alloc=0x%x size=%" PRIu64
                      " nt=0x%08lX DEVICE_REMOVED, stays offered", (void *)bo,
                      bo->handle, bo->size, (unsigned long)nt);
      } else {
         if (pan_wddm_log_now(&reclaim_fail_other_logs))
            mesa_loge("pan_wddm_kmod: reclaim failed, bo=%p alloc=0x%x size=%" PRIu64
                      " nt=0x%08lX, stays offered", (void *)bo, bo->handle,
                      bo->size, (unsigned long)nt);
      }
      return PAN_WDDM_KMOD_RECLAIM_FAILED;
   }

   /* 提交前在 GPU 上等的点，只在 STATUS_PENDING 时记（fence 0 不动账，比现值小
    * 也不倒退）。出参 PagingFenceValue 只有这时是内核写的：VidMm 为仍要换入的
    * 分配排了分页命令才回 STATUS_PENDING 并写这个值；其余成功情形 dxgkrnl 把调用
    * 方传进来的参数结构原样拷回。经运行时回调收回时，传进内核的是运行时在自己栈上
    * 转换出来的 D3DKMT_RECLAIMALLOCATIONS2：32 位 d3d9.dll 不清这个字段，S_OK 时交回
    * 是栈上的残留值（开发板实测 0x08BC0000、0x088C0000、0x02B700C0，都与本进程的
    * 堆地址同形）。把它记成分页点，提交前的 GPU 等待就要等一个分页栅栏永远到不了
    * 值，运行时以 E_INVALIDARG 拒绝，之后的提交全部失败。这条规则对所有传输都
    * 成立：KMT 传输传进去的是本函数清零的结构，成功时拷回的也是 0。 */
   if (nt == PAN_WDDM_NT_PENDING) {
      pan_wddm_vm_record_paging_fence(wvm, r.PagingFenceValue);
      if (++pan_wddm_offer_stats.reclaim_pending == 1)
         mesa_logi("pan_wddm_kmod: reclaim returned STATUS_PENDING, bo=%p "
                   "alloc=0x%x size=%" PRIu64 " paging_fence=0x%" PRIX64
                   ", accepted; submits wait for the paging fence",
                   (void *)bo, bo->handle, bo->size, r.PagingFenceValue);
   } else if (r.PagingFenceValue != 0) {
      const uint64_t n = ++pan_wddm_offer_stats.reclaim_fence_ignored;

      if (n == 1)
         mesa_logi("pan_wddm_kmod: reclaim returned nt=0x%08lX with "
                   "PagingFenceValue=%" PRIu64 " (0x%" PRIX64 "), bo=%p "
                   "alloc=0x%x size=%" PRIu64 " paging fence current=%" PRIu64
                   "; the kernel writes this value only with STATUS_PENDING, "
                   "so it is not recorded as a paging point (later cases only "
                   "counted in the offer stats line)",
                   (unsigned long)nt, r.PagingFenceValue, r.PagingFenceValue,
                   (void *)bo, bo->handle, bo->size,
                   pan_wddm_fence_read(&(struct pan_wddm_fence){
                      .handle = wvm->hQueueSync, .cpu_va = wvm->fence_cpu }));
   }

   wbo->offered = false;
   /* VidMm 刚换入，驻留仍按"没驻留"记账：下次 MAP 再 MakeResident，多一次
    * 幂等调用换掉"换入还挂在分页队列上"的猜测 */
   wbo->resident = false;
   pan_wddm_resid_note_not_resident(wbo);

   return (enum pan_wddm_kmod_reclaim_result)result;
}

enum pan_wddm_kmod_reclaim_result
pan_wddm_kmod_bo_reclaim(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_bo *wbo;
   enum pan_wddm_kmod_reclaim_result result;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops)
      return PAN_WDDM_KMOD_RECLAIM_FAILED;

   /* 收回与映射、让出在同一把映射锁里串行（见 wddm_bo_mmap 前的注释） */
   wbo = to_wddm_bo(bo);
   simple_mtx_lock(&wbo->map_lock);
   result = pan_wddm_bo_reclaim_locked(to_wddm_dev(dev), wbo);
   simple_mtx_unlock(&wbo->map_lock);
   return result;
}

/*
 * 只改 BO 的状态，由让出与收回已经在别处做过的调用方使用（D3D12 的
 * pfnOfferResources 与 pfnReclaimResources 直调运行时的核心层回调，VidMm 那一侧
 * 已经处理过，kmod 不再经传输调一次内核）。让出的前一半与
 * pan_wddm_kmod_bo_offer 相同：先丢常驻的整 BO Lock2 映射，再置已让出位；只是
 * 不调 offer_allocations。收回只清已让出位，不动 VM 的分页点——D3D12 的收回
 * 栅栏属于运行时分页队列，与 kmod 自己的内核分页队列不是同一个对象。
 *
 * 返回值区分"这次刚刚让出"与"本来就让出"：调用方在核心层回调失败时要按它回滚，
 * 把这次刚让出的 BO 恢复为未让出，本来就让出的保持原状。
 */
enum pan_wddm_kmod_offer_mark_result
pan_wddm_kmod_bo_mark_offered(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_bo *wbo;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops) {
      if (pan_wddm_log_now(&mark_offered_invalid_logs))
         mesa_loge("pan_wddm_kmod: offer mark ignored, dev=%p ops=%p bo=%p is "
                   "not a WDDM BO", (void *)dev,
                   dev != NULL ? (void *)dev->ops : NULL, (void *)bo);
      return PAN_WDDM_KMOD_OFFER_MARK_FAILED;
   }

   wbo = to_wddm_bo(bo);
   simple_mtx_lock(&wbo->map_lock);
   if (wbo->offered) {
      simple_mtx_unlock(&wbo->map_lock);
      return PAN_WDDM_KMOD_OFFER_MARK_ALREADY;
   }

   /* 带映射的分配 VidMm 回 0xC000000D；先丢映射再置位，与 pan_wddm_kmod_bo_offer
    * 次序相同，同样在映射锁里。 */
   pan_wddm_bo_drop_cpu_map_locked(wbo);
   wbo->offered = true;
   /* 分配交给 VidMm 之后驻留作废，下次 MAP 重新 MakeResident（驻留归运行时的
    * BO 除外，见 wddm_bo_first_map_resident）。 */
   wbo->resident = false;
   pan_wddm_resid_note_not_resident(wbo);
   simple_mtx_unlock(&wbo->map_lock);
   return PAN_WDDM_KMOD_OFFER_MARK_NEW;
}

/*
 * 收回后清已让出位；没让出就收回按"本来就没让出"处理，回成功、不改 VM 分页点。
 * 分页栅栏值由调用方交给运行时，不记进 wddm_vm_record_paging_fence。
 */
bool
pan_wddm_kmod_bo_mark_reclaimed(struct pan_kmod_dev *dev,
                                struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_bo *wbo;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops) {
      if (pan_wddm_log_now(&mark_reclaimed_invalid_logs))
         mesa_loge("pan_wddm_kmod: reclaim mark ignored, dev=%p ops=%p bo=%p is "
                   "not a WDDM BO", (void *)dev,
                   dev != NULL ? (void *)dev->ops : NULL, (void *)bo);
      return false;
   }

   wbo = to_wddm_bo(bo);
   simple_mtx_lock(&wbo->map_lock);
   if (wbo->offered) {
      wbo->offered = false;
      /* VidMm 刚换入，驻留仍按"没驻留"记账：下次 MAP 再 MakeResident（驻留归
       * 运行时的 BO 除外）。 */
      wbo->resident = false;
      pan_wddm_resid_note_not_resident(wbo);
   }
   simple_mtx_unlock(&wbo->map_lock);
   return true;
}

/* ---- rk3588gpu-win：BO 缓存的可驱逐钩子（U3） ----
 *
 * gallium 的 BO 缓存在放入时调 pan_kmod_bo_make_evictable、取出时调
 * pan_kmod_bo_make_unevictable。
 * 本后端把这两个空钩子接成"按阈值让出"与"收回，结果决定这块 BO 还能不能用"。
 * 只有本后端读这个阈值：Linux panfrost 后端也挂了这两个钩子，但它的让出走
 * MADVISE (panfrost_kmod.c)，不读阈值；PanVK 不调这两个钩子。
 *
 * 阈值：环境变量 PAN_WDDM_OFFER_MIN_BYTES，缺省 1 MiB，0 = 一次都不让出（回退
 * 开关）。每次判定读一次环境变量，所以设了之后下一次 BO 缓存放入就生效。
 * 为什么要阈值：dwm 常驻、缓存里的 BO 小而多，每次让出都是一条内核设备命令
 *
 *
 * 计数：七种事件各一个计数器。普通事件前 PAN_WDDM_OFFER_LOG_FIRST 次连计数写日志，
 * STATUS_PENDING 只写进程第一次，之后只累加。计数器经
 * pan_wddm_kmod_offer_stats_get 读，上板时按差值判读。rk3588gpu-win，
 * 让出跳过、让出成功、收回成功三行是 BO 缓存的正常往返，进详细档
 * （wddm_bo_log_normal）缺省一行不写，开 RK_UMD_VERBOSE=1 或
 * MESA_LOG_LEVEL=debug 才写；收回丢弃与收回失败两行不是正常往返，照旧按
 * 错误级写。
 */

/* 不是大小只写第一次，之后只累加，避免每次放入都刷一行
 * （"拒绝要写原因"） */
static void
wddm_offer_min_bytes_not_a_size(const char *env)
{
   static unsigned logged;

   if (logged++ == 0)
      mesa_loge("pan_wddm_kmod: %s=\"%s\" is not a size, using the default "
                "%" PRIu64 "-byte offer threshold",
                PAN_WDDM_OFFER_MIN_BYTES_ENV, env,
                (uint64_t)PAN_WDDM_OFFER_MIN_BYTES_DEFAULT);
}

/* 解析阈值。环境变量没设、是空串、不是数字、带尾巴或溢出时用缺省值；
 * 不是数字的情形写一次原因（"拒绝要写原因"） */
uint64_t
pan_wddm_kmod_offer_min_bytes(void)
{
   const char *env = os_get_option(PAN_WDDM_OFFER_MIN_BYTES_ENV);
   char *end = NULL;
   unsigned long long value;
   int base;

   if (env == NULL || env[0] == '\0')
      return PAN_WDDM_OFFER_MIN_BYTES_DEFAULT;

   /* 首字符必须是数字。strtoull 把 "-1" 读成 ULLONG_MAX（等于悄悄关掉让出），
    * 还会跳过前导空白、吃掉 "+"：这几种一律按"不是大小"处理 */
   if (env[0] < '0' || env[0] > '9') {
      wddm_offer_min_bytes_not_a_size(env);
      return PAN_WDDM_OFFER_MIN_BYTES_DEFAULT;
   }

   /* 十进制，或 0x 开头的十六进制。不用 base 0：那样 "0100000" 会被读成八进制
    * 32768，而用户写的是十进制 100000 */
   base = (env[0] == '0' && (env[1] == 'x' || env[1] == 'X')) ? 16 : 10;
   errno = 0;
   value = strtoull(env, &end, base);
   if (end == env || *end != '\0' || errno == ERANGE) {
      wddm_offer_min_bytes_not_a_size(env);
      return PAN_WDDM_OFFER_MIN_BYTES_DEFAULT;
   }

   return (uint64_t)value;
}

void
pan_wddm_kmod_offer_stats_get(struct pan_wddm_kmod_offer_stats *out)
{
   if (out)
      *out = pan_wddm_offer_stats;
}

/*
 * 设备销毁时打一次八项总数。普通事件只写前几条日志，STATUS_PENDING 与不记的
 * 分页栅栏值只写第一条，之后没有任何输出，开发板判"日志有让出与收回计数"只能
 * 判到前几条；有这一行就能拿到整个生命期的数量。只读计数器、写一行日志，不动任何
 * 分配 / 释放顺序。八项全为 0（没让出过，PanVK 就是这样）时不写；非零时按 info
 * 写，它是统计，不是错误。rk3588gpu-win  后逐缓冲三行进详细档，缺省口径下这一行
 * 是唯一的让出伴行日志。
 */
void
pan_wddm_offer_stats_log_total(void)
{
   if ((pan_wddm_offer_stats.offered | pan_wddm_offer_stats.offer_failed | pan_wddm_offer_stats.offer_skipped |
        pan_wddm_offer_stats.reclaimed | pan_wddm_offer_stats.discarded | pan_wddm_offer_stats.reclaim_failed |
        pan_wddm_offer_stats.reclaim_pending | pan_wddm_offer_stats.reclaim_fence_ignored) == 0)
      return;

   mesa_logi("pan_wddm_kmod: offer stats at device destroy: offered=%" PRIu64
             " offer_failed=%" PRIu64 " offer_skipped=%" PRIu64
             " reclaimed=%" PRIu64 " discarded=%" PRIu64
             " reclaim_failed=%" PRIu64 " reclaim_pending=%" PRIu64
             " reclaim_fence_ignored=%" PRIu64,
             pan_wddm_offer_stats.offered, pan_wddm_offer_stats.offer_failed,
             pan_wddm_offer_stats.offer_skipped, pan_wddm_offer_stats.reclaimed,
             pan_wddm_offer_stats.discarded, pan_wddm_offer_stats.reclaim_failed,
             pan_wddm_offer_stats.reclaim_pending, pan_wddm_offer_stats.reclaim_fence_ignored);
}


/* ---- rk3588gpu-win：已让出的 BO 被提交引用 → 拒绝提交 ----
 * gallium 在提交之前对批次引用的每块 BO 调 pan_wddm_kmod_note_offered_ref
 * （pan_csf.c 的 csf_submit_collect_wait_ops），之后在同一线程提交。所以挂点用
 * 线程本地记录：这里记下被引用的已让出 BO，
 * 提交路径（pan_wddm_kmod_submit.c）看见就拒，SubmitCommand 不发——BO 的内容
 * 可能已被 VidMm 丢弃，放它进 GPU 会读到垃圾或触发页错误
 * */
static _Thread_local struct pan_kmod_bo *tls_offered_bo;

void
pan_wddm_kmod_note_offered_ref(struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_bo *wbo;

   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return;

   wbo = to_wddm_bo(bo);
   if (!wbo->offered)
      return;

   if (tls_offered_bo != bo && pan_wddm_log_now(&offered_ref_logs))
      mesa_loge("pan_wddm_kmod: bo=%p alloc=0x%x is offered to VidMm and "
                "referenced by a batch, its submit will be refused", (void *)bo,
                bo->handle);

   tls_offered_bo = bo;
}

bool
pan_wddm_kmod_offered_submit_refused(void)
{
   struct pan_kmod_bo *bo = tls_offered_bo;

   if (bo == NULL)
      return false;

   tls_offered_bo = NULL;
   if (pan_wddm_log_now(&offered_submit_logs))
      mesa_loge("pan_wddm_kmod: submit refused, bo=%p alloc=0x%x is offered "
                "to VidMm, reclaim it before using it again", (void *)bo,
                bo->handle);
   return true;
}


#endif /* PAN_WDDM */
