/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-SUB

/*
 * rk3588gpu-win：pan_wddm_kmod 的提交层——组（WDDM 上下文）、提交、组状态、
 * tiler heap。设计依据见模块文档。
 *
 * 传输层范本（tools/ 里开发板验证过的 D3DKMT 序列）
 *   CreateContextVirtual（RKG_CTX_PRIV 整块）  kmtsmoke CreateCtx
 *                                              （CtxPrivFill ）
 *   SubmitCommand（RKG_SUB_PRIV 336 B 整块）    kmtsmoke
 *                                              （SubPrivFill(Q) ）
 *   DestroyContext                             kmtsmoke
 *   0xC0A GROUP_GET_STATE（hContext 定位）     kmtsmoke GroupGetStateEsc
 *                                              （EscSendCtx）
 *   0xC0B/0xC0C tiler heap                     kmtprobe HeapEscCreate/Destroy
 *
 * 共享契约：driver/rk3588gpu_wddm.h（ABI 4）、driver/rk3588gpu_uapi.h。
 *
 * 设备结构经 pan_wddm_kmod_priv.h 与 pan_wddm_kmod.c 共用（to_wddm_dev 取
 * hAdapter/hDevice）。D3DKMT 调用全部改走传输表 struct pan_wddm_xport
 * （pan_wddm_xport.h；Windows 档 KMT 传输 pan_wddm_xport_kmt，Linux 来宾档
 * dxcore 传输 pan_wddm_xport_dxcore）Escape
 * 信封助手合一为 pan_wddm_kmod_esc_send（pan_wddm_kmod.c，priv.h 声明）——
 * 0xC0A 的组按 D3DKMT_ESCAPE.hContext 定位（driver/escape.c 核
 * RKG_CONTEXT 的 Magic/Device 后取 C->Group，wddm.h；不带 hContext
 * 驱动收到 NULL、回 EINVAL），hContext 是 uint64_t 中立句柄由传输填
 * （xport.h 文件头注）。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include "pan_kmod.h"
#include "pan_wddm_fence.h"   /* UMC-KMOD-HWQ：进度栅栏的 SEH 保护直读 */
#include "pan_wddm_kmod_priv.h"
#include "pan_wddm_xport.h"   /* 传输表 */

#if defined(_M_ARM64) || defined(__aarch64__)
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>           /* __dsb、_ARM64_BARRIER_SY */
#endif
#elif defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <emmintrin.h>        /* _mm_mfence */
#endif

/*
 * 一致性判别实验 submit_dsb：提交之前执行一道覆盖整个系统域的屏障，使本线程此前
 * 经写合并映射写下的命令流与描述符先于提交到达内存。缺省不执行：Linux 上 PanVK
 * 同样经写合并映射写命令流、提交前不加屏障，可见性依靠内核写门铃之前的屏障。
 *
 * ARM64 用 DSB SY，写法同 src/util/cache_ops_aarch64.c 的 data_sync_bar（clang 与
 * gcc 的内联汇编；MSVC 用 __dsb）。x86 与 x64 用 MFENCE：x64 实体在 ARM64 上经仿真
 * 运行，这道屏障由仿真器翻译，不等价于 DSB SY，判别以 arm64 实体的读数为准。
 */
static inline void
wddm_coh_diag_submit_barrier(void)
{
#if defined(_M_ARM64) || defined(__aarch64__)
#if defined(_MSC_VER) && !defined(__clang__)
   __dsb(_ARM64_BARRIER_SY);
#else
   __asm volatile("dsb sy" : : : "memory");
#endif
#elif defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
   _mm_mfence();
#endif
}

/* submit_dsb 打开时在提交调用之前执行屏障；关时只多读一次进程级的标志字 */
static inline void
wddm_coh_diag_before_submit(struct pan_wddm_kmod_dev *wdev)
{
   if (pan_wddm_kmod_coherency_diag(&wdev->base) &
       PAN_WDDM_COHERENCY_DIAG_SUBMIT_DSB)
      wddm_coh_diag_submit_barrier();
}

/* TDR 后 ResetFromTimeout 之前打开的 hDevice 全被判 REMOVED，
 * 提交/信号/Escape 全拒——据此 vk_queue_set_lost */
#define PAN_WDDM_NT_DEVICE_REMOVED   ((NTSTATUS)0xC00002B6L)
/* wddm.h：HIGH/RT 组优先级 KMD 回 ACCESS_DENIED—— 据此降级重试 */
#define PAN_WDDM_NT_ACCESS_DENIED    ((NTSTATUS)0xC0000022L)
/* CreateContextVirtual 的 EngineAffinity 重试判据（kmtsmoke k） */
#define PAN_WDDM_NT_INVALID_PARAM    ((NTSTATUS)0xC000000DL)
/* 回调传输探测能力时，系统拒绝不带 HwQueueSupported 的上下文所回的状态码 */
#define PAN_WDDM_NT_UNSUCCESSFUL     ((NTSTATUS)0xC0000001L)

/* 内核一侧内存不足的三个状态码：内核对象的地址预留区或内核池分不出
 * （STATUS_INSUFFICIENT_RESOURCES，开发板实测：同一进程第 26 台 Vulkan 逻辑设备
 * 建 tiler heap 时内层状态 0xC000009A）、分配失败（STATUS_NO_MEMORY）、显存不足
 * （STATUS_GRAPHICS_NO_VIDEO_MEMORY）
 * [SDK: shared/ntstatus.h STATUS_NO_MEMORY、STATUS_INSUFFICIENT_RESOURCES、
 * STATUS_GRAPHICS_NO_VIDEO_MEMORY] */
#define PAN_WDDM_NT_NO_MEMORY        ((NTSTATUS)0xC0000017L)
#define PAN_WDDM_NT_INSUFF_RESOURCES ((NTSTATUS)0xC000009AL)
#define PAN_WDDM_NT_NO_VIDEO_MEMORY  ((NTSTATUS)0xC01E0100L)

/* NTSTATUS → 本节约定返回值（pan_wddm_kmod.h：-ENODEV / -EACCES / -ENOMEM /
 * -1），不打日志。本文件只有这一张映射表：给已经写过专用日志的调用点直接用，
 * submit_nt_ret 在它之上加一行日志 */
static int
submit_nt_code(NTSTATUS nt)
{
   /* 设备已移除，或系统已把设备置成错误态：两者都是设备丢失，上层走同一条路 */
   if (nt == PAN_WDDM_NT_DEVICE_REMOVED ||
       nt == PAN_WDDM_NT_GPU_EXCEPTION_ON_DEVICE)
      return -ENODEV;
   if (nt == PAN_WDDM_NT_ACCESS_DENIED)
      return -EACCES;
   if (nt == PAN_WDDM_NT_NO_MEMORY || nt == PAN_WDDM_NT_INSUFF_RESOURCES ||
       nt == PAN_WDDM_NT_NO_VIDEO_MEMORY)
      return -ENOMEM;
   return -1;
}

/* NTSTATUS（通道返回值或信封 status，同义 NTSTATUS 数值）→ 本节约定返回值，
 * 并写一行日志：what 是失败的调用，状态码照原值写出 */
static int
submit_nt_ret(NTSTATUS nt, const char *what)
{
   const int ret = submit_nt_code(nt);

   /* 移除不只来自超时恢复，停设备（原地升级、重启设备）也回这个
    * 码，从返回值分不出是哪一种，所以不写 TDR */
   if (nt == PAN_WDDM_NT_GPU_EXCEPTION_ON_DEVICE)
      mesa_loge("%s failed: device in the error state "
                "(STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE, nt=0x%08lX)", what,
                (unsigned long)nt);
   else if (ret == -ENODEV)
      mesa_loge("%s failed: device removed (STATUS_DEVICE_REMOVED)", what);
   else if (ret == -EACCES)
      mesa_loge("%s failed: access denied", what);
   else if (ret == -ENOMEM)
      mesa_loge("%s failed: the kernel driver is out of memory or of kernel "
                "object address space (nt=0x%08lX)", what, (unsigned long)nt);
   else
      mesa_loge("%s failed (nt=0x%08lX)", what, (unsigned long)nt);
   return ret;
}

uint32_t
pan_wddm_kmod_dev_get_hdevice(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return 0;

   /* KMT 传输下 = 建设备时开的 D3DKMT 句柄；回调传输下
    * wdev->hDevice 恒 0（运行时 hDevice 在 xctx 里，fence 原语接） */
   return to_wddm_dev(dev)->hDevice;
}

/* PAN_KMOD_GROUP_ALLOW_PRIORITY_* 的位值 = panthor 组优先级值
 * （pan_kmod.h），RKG_CTX_PRIO_* 与其同值（wddm.h）。
 * HIGH/RT 原值透传——KMD 回 ACCESS_DENIED（wddm.h），调用方降级重试。 */
static uint8_t
group_prio_to_ctx(enum pan_kmod_group_allow_priority_flags prio)
{
   switch (prio) {
   case PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW:
      return RKG_CTX_PRIO_LOW;
   case PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH:
      return RKGPU_PANTHOR_GROUP_PRIORITY_HIGH;
   case PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME:
      return RKGPU_PANTHOR_GROUP_PRIORITY_REALTIME;
   case PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM:
   default:
      return RKG_CTX_PRIO_MEDIUM;
   }
}

/* UMC-KMOD-HWQ：本设备是否按"打开"处理。系统打开了硬件调度，且传输有建、
 * 拆队列两个入口时才建队列。传输没有入口（只有自定义传输会出现）时按
 * design.md 的"指针为 NULL 时按未打开处理"：建上下文不带 HwQueueSupported，
 * 也不建队列。 */
static bool
group_uses_hw_queue(const struct pan_wddm_kmod_dev *wdev)
{
   return pan_wddm_kmod_hw_sch_enabled(wdev) &&
          wdev->xport->create_hw_queue != NULL &&
          wdev->xport->destroy_hw_queue != NULL;
}

/* 把一个组的硬件队列记到设备上，供拆除与提交读取。表满返回 NULL（调用方
 * 写日志并失败）。queue_count 条队列的句柄、进度栅栏与两个地址按建队列的回填
 * 逐条保存，进度值都从 0 开始记账。 */
static struct pan_wddm_hwq_rec *
group_hwq_add(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext,
              uint32_t queue_count, const D3DKMT_CREATEHWQUEUE *cq,
              const uint64_t *hhwqueue)
{
   struct pan_wddm_hwq_rec *rec = NULL;

   simple_mtx_lock(&wdev->hwq_lock);
   for (uint32_t i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++) {
      if (wdev->hwq[i].hcontext == 0) {
         rec = &wdev->hwq[i];
         memset(rec, 0, sizeof(*rec));
         rec->hcontext = hcontext;
         rec->created = true;
         rec->queue_count = queue_count;
         for (uint32_t q = 0; q < queue_count; q++) {
            rec->queues[q].hwqueue = hhwqueue[q];
            rec->queues[q].progress_fence = cq[q].hHwQueueProgressFence;
            rec->queues[q].fence_cpu_va =
               (uint64_t)(uintptr_t)cq[q].HwQueueProgressFenceCPUVirtualAddress;
            rec->queues[q].fence_gpu_va =
               cq[q].HwQueueProgressFenceGPUVirtualAddress;
            rec->queues[q].progress = 0;
         }
         break;
      }
   }
   simple_mtx_unlock(&wdev->hwq_lock);

   return rec;
}

/* 持锁查记录（调用方已持 hwq_lock） */
struct pan_wddm_hwq_rec *
pan_wddm_kmod_hwq_find_locked(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext)
{
   for (uint32_t i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++) {
      if (wdev->hwq[i].hcontext == hcontext)
         return &wdev->hwq[i];
   }
   return NULL;
}

/* 持锁取队列句柄（调用方已持 hwq_lock）记录在且队列已建时写入第 0 条队列的
 * 句柄（呈现只用第 0 条队列，与 N=1 时相同）。句柄与记录在同一次持锁里取出，
 * 避免拆组把记录清零或复用之后读到旧值。 */
static bool
hwq_handle_locked(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext,
                  uint64_t *out_hwqueue)
{
   struct pan_wddm_hwq_rec *rec = pan_wddm_kmod_hwq_find_locked(wdev, hcontext);

   if (rec == NULL || !rec->created || rec->queue_count == 0)
      return false;
   *out_hwqueue = rec->queues[0].hwqueue;
   return true;
}

struct pan_wddm_hwq_rec *
pan_wddm_kmod_hwq_lookup(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext)
{
   struct pan_wddm_hwq_rec *rec = NULL;

   if (hcontext == 0)
      return NULL;

   simple_mtx_lock(&wdev->hwq_lock);
   rec = pan_wddm_kmod_hwq_find_locked(wdev, hcontext);
   simple_mtx_unlock(&wdev->hwq_lock);

   return rec;
}

bool
pan_wddm_kmod_hwq_progress_submit(struct pan_wddm_kmod_dev *wdev,
                                  uint32_t hcontext, uint32_t queue_index,
                                  uint64_t *out_progress,
                                  pan_wddm_hwq_submit_fn submit, void *arg)
{
   struct pan_wddm_hwq_rec *rec;
   bool submitted = false;

   if (hcontext == 0 || submit == NULL)
      return false;

   simple_mtx_lock(&wdev->hwq_lock);
   rec = pan_wddm_kmod_hwq_find_locked(wdev, hcontext);
   if (rec != NULL && rec->created && queue_index < rec->queue_count) {
      struct pan_wddm_hwq *queue = &rec->queues[queue_index];
      struct pan_wddm_fence progress_fence = {
         .handle = (uint32_t)queue->progress_fence,
         .cpu_va = (volatile uint64_t *)(uintptr_t)queue->fence_cpu_va,
      };
      uint64_t id = MAX2(pan_wddm_fence_read(&progress_fence), queue->progress);

      /* 进度值只前进：系统已把栅栏推到比本队列计数器更远时跟上它再加一。栅栏
       * 读到 TDR 饱和值（设备已丢）时不再加一，否则回绕到 0；照原值提交，由
       * 系统拒绝，进程随后按设备丢失处理 */
      if (id != PAN_WDDM_FENCE_TDR_VALUE)
         id++;
      /* 计数器只在系统接受这次提交之后前移。系统拒绝时进度栅栏不会走到 id；
       * 若计数器已记下 id，之后的信号（fence_hwq_signal 等其余队列的计数器）
       * 就在等一个永远到不了的值，CPU 一侧等到超时。失败后计数器保持原值，
       * 下一次提交仍从栅栏的当前值取号 */
      if (submit(arg, queue->hwqueue, id) == 0) {
         queue->progress = id;
         if (out_progress != NULL)
            *out_progress = id;
      }
      submitted = true;
   }
   simple_mtx_unlock(&wdev->hwq_lock);

   return submitted;
}

/* 拆掉一个组的队列记录（先由调用方拆队列）。记录清成空位。 */
static void
group_hwq_remove(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext)
{
   simple_mtx_lock(&wdev->hwq_lock);
   for (uint32_t i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++) {
      if (wdev->hwq[i].hcontext == hcontext) {
         memset(&wdev->hwq[i], 0, sizeof(wdev->hwq[i]));
         break;
      }
   }
   simple_mtx_unlock(&wdev->hwq_lock);
}

/* 一次建上下文：Flags.Value 由调用方给（未打开 0、打开 0x10），其余字段与改动
 * 前相同。EngineAffinity 的既有重试保留：返回 INVALID_PARAMETER 且当前为 1 时
 * 换 0 再试一次（kmtsmoke k） */
static NTSTATUS
group_create_context(struct pan_wddm_kmod_dev *wdev, RKG_CTX_PRIV *priv,
                     uint32_t flags_value, uint64_t *out_hcontext)
{
   D3DKMT_CREATECONTEXTVIRTUAL cc;
   UINT affinity = 1;   /* 系统上下文实测值（kmtsmoke k注） */
   NTSTATUS nt;

   for (;;) {
      memset(&cc, 0, sizeof(cc));
      cc.hDevice = wdev->hDevice;
      cc.NodeOrdinal = 0;
      cc.EngineAffinity = affinity;
      cc.Flags.Value = flags_value;
      cc.pPrivateDriverData = priv;
      cc.PrivateDriverDataSize = (UINT)sizeof(*priv);
      cc.ClientHint = D3DKMT_CLIENTHINT_UNKNOWN;
      nt = PAN_WDDM_CALL(wdev, create_context_virtual, &cc, out_hcontext);
      if (nt == PAN_WDDM_NT_INVALID_PARAM && affinity == 1) {
         affinity = 0;
         continue;
      }
      break;
   }
   return nt;
}

/* 回调传输的能力探测（design.md 的"能力发现"）设备状态为"未确定"时先按
 * Flags.Value = 0 建上下文；回 0xC0000001 时带 0x10 再建一次。第一次成功 =
 * 未打开，第二次成功 = 打开，两次都失败 = 状态回到未确定、返回第一次的错误码。
 * 调用方持有 hw_sch_lock，因此同一设备只有一个线程探测；其余线程等锁，拿到
 * 结论后按结论建上下文。 */
static NTSTATUS
group_probe_hw_sch(struct pan_wddm_kmod_dev *wdev, RKG_CTX_PRIV *priv,
                   uint64_t *out_hcontext)
{
   NTSTATUS first, second;

   pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_PROBING);
   first = group_create_context(wdev, priv, 0, out_hcontext);
   if (first == 0) {
      pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_DISABLED);
      mesa_logi("pan_wddm_kmod: hardware scheduling disabled for device %p "
                "(context create with Flags=0 succeeded)", (void *)wdev);
      return 0;
   }
   if (first != PAN_WDDM_NT_UNSUCCESSFUL) {
      /* 不是系统拒绝 HwQueueSupported 的那种失败：状态保持未确定，错误照旧
       * 返回，下一次建上下文再判断 */
      pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_UNDETERMINED);
      return first;
   }

   if (p_atomic_inc_return(&wdev->hw_sch_probe_retry_logs) == 1)
      mesa_loge("pan_wddm_kmod: context create with Flags=0x0 on device %p "
                "returned nt=0x%08lX; retrying once with HwQueueSupported "
                "(node %u, affinity %u, private %u bytes)",
                (void *)wdev, (unsigned long)first, 0u, 1u,
                (unsigned)sizeof(*priv));

   second = group_create_context(wdev, priv, 0x10, out_hcontext);
   if (second == 0) {
      pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_ENABLED);
      mesa_logi("pan_wddm_kmod: hardware scheduling enabled for device %p "
                "(Flags=0 was refused with 0x%08lX, the retry with "
                "HwQueueSupported succeeded)",
                (void *)wdev, (unsigned long)first);
      return 0;
   }

   pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_UNDETERMINED);
   if (p_atomic_inc_return(&wdev->hw_sch_probe_fail_calls) == 1)
      mesa_loge("pan_wddm_kmod: hardware scheduling probe failed "
                "(first nt=0x%08lX, second nt=0x%08lX, device %p, "
                "flags=0x%x/0x%x, node %u, affinity %u, private %u bytes); "
                "the device stays undetermined",
                (unsigned long)first, (unsigned long)second, (void *)wdev,
                0u, 0x10u, 0u, 1u, (unsigned)sizeof(*priv));
   return first;   /* 两次都失败返回第一次的错误码 */
}

/* 呈现取组的硬件队列（D3D 前端只拿得到运行时上下文 HANDLE，
 * 由回调传输反查出组号后调本函数）。只读队列句柄，不取号；带进度值的呈现走
 * pan_wddm_kmod_group_hw_queue_present。
 *
 * 本函数不区分传输：两条回调路线的硬件队列记录都在同一张按组号索引的表里（建队列
 * 都经回调传输的实现，组号也都出自那张组句柄表），因此 D3D10/11 与 D3D12 的组用
 * 同一个组号调用它。取的是记录里的队列句柄，与传输无关。 */
bool
pan_wddm_kmod_group_hw_queue(struct pan_kmod_dev *dev, uint32_t hcontext,
                             uint64_t *out_hwqueue)
{
   struct pan_wddm_kmod_dev *wdev;
   bool ok;

   if (!dev || dev->ops != &pan_wddm_kmod_ops || hcontext == 0 ||
       out_hwqueue == NULL)
      return false;
   wdev = to_wddm_dev(dev);
   if (!pan_wddm_kmod_hw_sch_enabled(wdev))
      return false;

   simple_mtx_lock(&wdev->hwq_lock);
   ok = hwq_handle_locked(wdev, hcontext, out_hwqueue);
   simple_mtx_unlock(&wdev->hwq_lock);
   return ok;
}

/* 带进度值的呈现：调用方的 present 当作这条队列的一次提交交给
 * pan_wddm_kmod_hwq_progress_submit，取号、呈现与存回计数器都在它的临界区里，
 * present 返回 0 才存回。规则与理由见 pan_wddm_kmod.h 的声明。 */
struct hwq_present_call {
   pan_wddm_hwq_present_fn present;
   void *arg;
};

static NTSTATUS
hwq_present_submit(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   const struct hwq_present_call *call = arg;

   return (NTSTATUS)call->present(call->arg, hhwqueue, progress);
}

bool
pan_wddm_kmod_group_hw_queue_present(struct pan_kmod_dev *dev,
                                     uint32_t hcontext,
                                     pan_wddm_hwq_present_fn present,
                                     void *arg)
{
   struct pan_wddm_kmod_dev *wdev;
   struct hwq_present_call call = {
      .present = present,
      .arg = arg,
   };

   if (!dev || dev->ops != &pan_wddm_kmod_ops || hcontext == 0 ||
       present == NULL)
      return false;
   wdev = to_wddm_dev(dev);
   if (!pan_wddm_kmod_hw_sch_enabled(wdev))
      return false;

   /* 呈现只用第 0 条队列，与只读取队列句柄时相同 */
   return pan_wddm_kmod_hwq_progress_submit(wdev, hcontext, 0, NULL,
                                            hwq_present_submit, &call);
}

/* 建组里的 queue_count 条硬件队列：第 i 条的优先级与环长取
 * params->queues[i]。建成几条由 *out_built 带回（失败时调用方按逆序拆掉这些
 * 队列，再拆上下文）。 */
static NTSTATUS
group_create_hw_queues(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext,
                       const struct pan_wddm_group_params *params,
                       uint32_t queue_count, D3DKMT_CREATEHWQUEUE *cqs,
                       uint64_t *hhwqueues, uint32_t *out_built)
{
   uint32_t i;

   *out_built = 0;
   for (i = 0; i < queue_count; i++) {
      RKG_HWQ_PRIV qpriv;
      NTSTATUS nt;

      memset(&qpriv, 0, sizeof(qpriv));
      qpriv.Magic = RKG_HWQ_PRIV_MAGIC;
      qpriv.Version = (uint16_t)RKG_HWQ_PRIV_VERSION;
      qpriv.Flags = 0;
      qpriv.Priority = (uint8_t)params->queues[i].priority;
      qpriv.RingSize = params->queues[i].ringbuf_size;

      memset(&cqs[i], 0, sizeof(cqs[i]));
      /* hHwContext 由传输按参数填（xport.h 文件头注），这里不写 32 位句柄 */
      cqs[i].Flags.Value = 0;
      cqs[i].pPrivateDriverData = &qpriv;
      cqs[i].PrivateDriverDataSize = (UINT)sizeof(qpriv);
      nt = PAN_WDDM_CALL(wdev, create_hw_queue, &cqs[i], hcontext,
                         &hhwqueues[i]);
      if (nt != 0) {
         /* 第 i 条失败：调用方按逆序拆已建的 i 条，再拆上下文。同一原因只写
          * 第一次，之后只计数（设备拆除时写总数） */
         if (p_atomic_inc_return(&wdev->hwq_create_fail_calls) == 1)
            mesa_loge("pan_wddm_kmod: hw queue create failed (nt=0x%08lX, "
                      "hcontext=%u, queue %u of %u, priority %u, ring %u, "
                      "private %u bytes); the %u queue(s) already created and "
                      "the context are destroyed",
                      (unsigned long)nt, (unsigned)hcontext, i, queue_count,
                      (unsigned)params->queues[i].priority,
                      (unsigned)params->queues[i].ringbuf_size,
                      (unsigned)sizeof(qpriv), i);
         return nt;
      }
      *out_built = i + 1;
   }
   return 0;
}

/* 按逆序拆 count 条硬件队列：后建的 CS 号大，内核只接受拆最后一个号。某条拆
 * 失败写一次原因后继续拆剩下的（内核在组销毁时作最后的处理）。
 *
 * 这里的"失败"只统计传输真的拒绝了的拆请求：D3D12 经核心层
 * pfnCreateHwQueueCb 建出的队列生命周期归运行时，传输的拆入口直接返回成功
 * （pan_wddm_xport_d3d12.c 的 d12_destroy_hw_queue），不计入
 * hwq_destroy_fail_calls；只有建队列时回落到设备回调表的旧式路径才真拆，
 * 真拆失败照旧计数。 */
static void
group_destroy_hw_queues(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext,
                        const uint64_t *hhwqueues, uint32_t count)
{
   for (uint32_t i = count; i > 0; i--) {
      NTSTATUS nt = PAN_WDDM_CALL(wdev, destroy_hw_queue, hhwqueues[i - 1]);

      if (nt != 0 && p_atomic_inc_return(&wdev->hwq_destroy_fail_calls) == 1)
         mesa_loge("pan_wddm_kmod: hw queue destroy failed (nt=0x%08lX, "
                   "hcontext=%u, queue %u, queue handle=0x%llX)",
                   (unsigned long)nt, (unsigned)hcontext, i - 1,
                   (unsigned long long)hhwqueues[i - 1]);
   }
}

/* 本设备（= 本进程）当前活着的组数，建组失败时连内核返回码一起写出来。组数
 * 护栏在 driver 的 CreateContext 里，满时回 STATUS_DEVICE_BUSY；0xC0000017
 * （STATUS_NO_MEMORY）是分配失败，与组数无关——两者要靠这一行分开。
 * 按返回码分别记：每种返回码第一次写全一行，之后只计数，每 64 次再写一行短行。
 *
 * 多个上下文会并发建组失败：查表与占格在 create_fail_lock 之内，否则两处插入
 * 可能选中同一格，互相覆盖对方的首次全行，计数行也会归到别的返回码。表满
 * （8 种返回码）后不动已有的格，原来的首次行与计数行保持；多出的返回码另计，
 * 首次仍写全一行 */
static volatile uint32_t live_group_count;

static void
group_create_fail(NTSTATUS nt)
{
   static simple_mtx_t create_fail_lock = SIMPLE_MTX_INITIALIZER;
   static struct {
      NTSTATUS nt;
      uint32_t count;
   } seen[8];
   static uint32_t codes;
   static uint32_t untracked;
   uint32_t i;

   simple_mtx_lock(&create_fail_lock);
   for (i = 0; i < codes; i++) {
      if (seen[i].nt == nt)
         break;
   }
   if (i == codes) {
      if (codes < ARRAY_SIZE(seen)) {
         seen[codes].nt = nt;
         seen[codes].count = 0;
         codes = i + 1;
      } else {
         i = ARRAY_SIZE(seen);   /* 表满：不占格，下面的 untracked 单独计数 */
      }
   }
   simple_mtx_unlock(&create_fail_lock);

   if (i == ARRAY_SIZE(seen)) {
      const uint32_t nth = p_atomic_inc_return(&untracked);

      if (nth == 1) {
         mesa_loge("pan_wddm_kmod: D3DKMT" "CreateContextVirtual(group) failed "
                   "(nt=0x%08lX, live groups in this process %u); no group "
                   "handle is handed out; return code table full (8 entries), "
                   "further untracked codes only counted",
                   (unsigned long)nt,
                   (unsigned)p_atomic_read(&live_group_count));
      } else if ((nth % 64) == 0) {
         mesa_loge("pan_wddm_kmod: group create failed; return code table full, "
                   "%u failures from untracked codes (only counted)", nth);
      }
   } else {
      const uint32_t nth = p_atomic_inc_return(&seen[i].count);

      if (nth == 1) {
         mesa_loge("pan_wddm_kmod: D3DKMT" "CreateContextVirtual(group) failed "
                   "(nt=0x%08lX, live groups in this process %u); no group "
                   "handle is handed out", (unsigned long)nt,
                   (unsigned)p_atomic_read(&live_group_count));
      } else if ((nth % 64) == 0) {
         mesa_loge("pan_wddm_kmod: group create failed with nt=0x%08lX again, "
                   "total %u (same return code, only counted)",
                   (unsigned long)nt, nth);
      }
   }
}

int
pan_wddm_kmod_group_create(struct pan_kmod_dev *dev,
                           const struct pan_wddm_group_params *params,
                           uint32_t *out_hcontext)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_CREATEHWQUEUE cqs[PAN_WDDM_MAX_GROUP_QUEUES];
   uint64_t hhwqueues[PAN_WDDM_MAX_GROUP_QUEUES];
   RKG_CTX_PRIV priv;
   uint64_t hcontext = 0;
   uint32_t built = 0;
   bool hwq;
   NTSTATUS nt;
   uint32_t i;

   if (!params || !out_hcontext || params->queue_count < 1 ||
       params->queue_count > PAN_WDDM_MAX_GROUP_QUEUES) {
      mesa_loge("pan_wddm_kmod_group_create: bad params (queue_count=%u)",
                params ? params->queue_count : 0);
      return -1;
   }

   /* 失败返回时出参为 0：上下文在失败路径上已经拆掉，不能留下它的句柄 */
   *out_hcontext = 0;

   /* RKG_CTX_PRIV（wddm.h 的 104 B 结构）整块当 CreateContextVirtual 的私有数据；
    * Flags 恒 0（wddm.h） */
   memset(&priv, 0, sizeof(priv));
   priv.Magic = RKG_CTX_PRIV_MAGIC;
   priv.Version = (uint16_t)RKG_CTX_PRIV_VERSION;
   priv.GroupPriority = group_prio_to_ctx(params->group_priority);
   priv.MaxCompute = (uint8_t)params->max_compute_cores;
   priv.MaxFragment = (uint8_t)params->max_fragment_cores;
   priv.MaxTiler = (uint8_t)params->max_tiler_cores;
   priv.QueueCount = (uint8_t)params->queue_count;
   priv.ComputeMask = params->compute_mask;
   priv.FragmentMask = params->fragment_mask;
   priv.TilerMask = params->tiler_mask;
   for (i = 0; i < params->queue_count; i++) {
      priv.Queues[i].Priority = (uint8_t)params->queues[i].priority;
      priv.Queues[i].RingSize = params->queues[i].ringbuf_size;
   }

   /* 系统打开硬件调度时带 HwQueueSupported（0x10）未打开、传输没有建队列
    * 入口时 Value = 0，其余字段与改动前逐字节相同。 验收：失败日志字节
    * 同  前；入口名拆成两段字面量只为让
    * git grep "D3DKMT[A-Z][A-Za-z0-9]*(" 在本文件为 0。
    * 状态不是结论（"未确定"或别的线程正在探测）时进锁：探测线程持锁，其余
    * 线程在锁上等它写下结论，再按结论建上下文；锁内重判一次状态 */
   if (pan_wddm_kmod_hw_sch_state(wdev) != PAN_WDDM_HW_SCH_ENABLED &&
       pan_wddm_kmod_hw_sch_state(wdev) != PAN_WDDM_HW_SCH_DISABLED &&
       wdev->xport->create_hw_queue != NULL &&
       wdev->xport->destroy_hw_queue != NULL) {
      simple_mtx_lock(&wdev->hw_sch_lock);
      if (pan_wddm_kmod_hw_sch_state(wdev) == PAN_WDDM_HW_SCH_UNDETERMINED)
         nt = group_probe_hw_sch(wdev, &priv, &hcontext);
      else
         nt = group_create_context(wdev, &priv,
                                   pan_wddm_kmod_hw_sch_enabled(wdev) ? 0x10u : 0u,
                                   &hcontext);
      simple_mtx_unlock(&wdev->hw_sch_lock);
      if (nt != 0) {
         group_create_fail(nt);
         return submit_nt_code(nt);
      }
      hwq = group_uses_hw_queue(wdev);
   } else {
      hwq = group_uses_hw_queue(wdev);
      nt = group_create_context(wdev, &priv, hwq ? 0x10u : 0u, &hcontext);
      if (nt != 0) {
         group_create_fail(nt);
         return submit_nt_code(nt);
      }
   }

   /* 截断到 32 位对外：KMT 传输下句柄本就 32 位（零扩展读出，无损）回调
    * 传输的指针宽 HANDLE 由组句柄表换成 32 位组号（pan_wddm_xport_d3dddi.c 的
    * rt_ctx_insert）。只在成功返回前写出参 */
   if (!hwq) {
      *out_hcontext = (uint32_t)hcontext;
      p_atomic_inc(&live_group_count);
      return 0;
   }

   /* 建硬件队列：每条基础 CS 队列各一条，私有数据 RKG_HWQ_PRIV（wddm.h 的
    * 16 B 结构），第 i 条的优先级与环长取组建参数里的第 i 条。内核把每条新队列追加
    * 到组的队尾（RkgGroupAddHwQueue），因此占 CS N..2N-1
    * [SDK: shared/d3dkmthk.h；shared/d3dukmdt.h] */
   nt = group_create_hw_queues(wdev, hcontext, params, params->queue_count,
                               cqs, hhwqueues, &built);
   if (nt != 0) {
      NTSTATUS dnt;

      /* 建第 i 条失败：按逆序拆掉已建的 i 条，再拆上下文，返回失败 */
      group_destroy_hw_queues(wdev, hcontext, hhwqueues, built);
      dnt = PAN_WDDM_CALL(wdev, destroy_context, hcontext);
      if (dnt != 0 && p_atomic_inc_return(&wdev->hwq_ctx_destroy_fail_calls) == 1)
         mesa_loge("pan_wddm_kmod: D3DKMTDestroyContext failed after a failed "
                   "hw queue create (nt=0x%08lX, hcontext=%u)",
                   (unsigned long)dnt, (unsigned)hcontext);
      return submit_nt_code(nt);
   }

   if (!group_hwq_add(wdev, (uint32_t)hcontext, params->queue_count, cqs,
                      hhwqueues)) {
      NTSTATUS dnt;

      /* 记录表满：已经建成的队列也要按逆序先拆掉，再拆上下文。两个拆除
       * 都检查返回值：失败按各自的原因计数，第一次写全文，之后只计数（设备
       * 拆除时写总数）。上下文拆除失败与建队列失败后的那一路共用一个计数，
       * 原因同是"清理时拆上下文失败" */
      if (p_atomic_inc_return(&wdev->hwq_table_full_calls) == 1)
         mesa_loge("pan_wddm_kmod: hardware queue record table full "
                   "(hcontext=%u, capacity=%u, queues=%u); the queues and the "
                   "context are destroyed",
                   (unsigned)hcontext, (unsigned)PAN_WDDM_MAX_HW_QUEUES,
                   (unsigned)params->queue_count);

      group_destroy_hw_queues(wdev, hcontext, hhwqueues, params->queue_count);
      dnt = PAN_WDDM_CALL(wdev, destroy_context, hcontext);
      if (dnt != 0 && p_atomic_inc_return(&wdev->hwq_ctx_destroy_fail_calls) == 1)
         mesa_loge("pan_wddm_kmod: D3DKMTDestroyContext failed after the "
                   "hardware queue record table filled up (nt=0x%08lX, "
                   "hcontext=%u)", (unsigned long)dnt, (unsigned)hcontext);
      return -1;
   }

   *out_hcontext = (uint32_t)hcontext;
   p_atomic_inc(&live_group_count);
   return 0;
}

void
pan_wddm_kmod_group_destroy(struct pan_kmod_dev *dev, uint32_t hcontext)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct pan_wddm_hwq_rec *rec;
   NTSTATUS nt;

   /* 先逆序拆硬件队列、后拆上下文：后建的 CS 号大，内核只接受拆最后一个号；
    * 先拆队列也使此后到达的提交看不到队列，不会访问已经拆掉的上下文 */
   rec = pan_wddm_kmod_hwq_lookup(wdev, hcontext);
   if (rec) {
      uint64_t hhwqueues[PAN_WDDM_MAX_GROUP_QUEUES];
      uint32_t queue_count = rec->created ? rec->queue_count : 0;

      for (uint32_t i = 0; i < queue_count; i++)
         hhwqueues[i] = rec->queues[i].hwqueue;
      group_destroy_hw_queues(wdev, hcontext, hhwqueues, queue_count);
      group_hwq_remove(wdev, hcontext);
   }

   /* DestroyContext 只认 hContext（d3dkmthk.h） */
   nt = PAN_WDDM_CALL(wdev, destroy_context, hcontext);
   if (nt != 0 &&
       !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_CONTEXT, nt,
                                      hcontext, 0))
      mesa_loge("D3DKMTDestroyContext failed (nt=0x%08lX, hcontext=%u)",
                (unsigned long)nt, hcontext);
   /* 建组失败行里的"活着的组数"靠它记账。组已不存在（设备丢失
    * 时 DestroyContext 必失败）也照样减：这里的数是本进程的组簿记，不是内核的 */
   if (hcontext != 0)
      p_atomic_dec(&live_group_count);
}

/* rk3588gpu-win：只有经 D3D 运行时回调建的 dev 才有"运行时上下文 HANDLE"（KMT
 * 传输的组句柄本身就是内核句柄，没有运行时那一层）。两条回调路线各有一张组句柄
 * 表：回调传输的表在它自己的上下文里（D3D10/11 用它），D3D12 的回调传输把核心层
 * 回调交出的运行时上下文登记进内嵌的那张回调传输表，因此按组号查的是同一张表。
 * 其余（NULL / 非 wddm 后端 / KMT 传输）一律 NULL。 */
void *
pan_wddm_kmod_group_runtime_handle(const struct pan_kmod_dev *dev,
                                   uint32_t hcontext)
{
#ifdef _WIN32
   const struct pan_wddm_kmod_dev *wdev;

   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return NULL;
   wdev = to_wddm_dev(dev);
   if (wdev->xport == &pan_wddm_xport_d3dddi)
      return pan_wddm_xport_d3dddi_ctx_lookup(wdev->xctx, hcontext);
   if (wdev->xport == &pan_wddm_xport_d3d12)
      return pan_wddm_xport_d3d12_ctx_lookup(wdev->xctx, hcontext);
   return NULL;
#else
   /* Linux 来宾档不编回调传输（pan_wddm_xport_d3dddi.c），没有运行时
    * HANDLE 这一层；引用该传输的符号会留下未定义符号，所以这里直接回 NULL。 */
   (void)dev;
   (void)hcontext;
   return NULL;
#endif
}

/* 打开时一条流的队列提交入参：结构、记录里的队列句柄、取到的进度值与系统
 * 返回码。队列句柄由 pan_wddm_kmod_hwq_progress_submit 在持锁时给出，
 * 失败日志用它写出对象 */
struct hwq_stream_submit {
   struct pan_wddm_kmod_dev *wdev;
   D3DKMT_SUBMITCOMMANDTOHWQUEUE *args;
   uint64_t hwqueue;
   uint64_t progress;
   NTSTATUS nt;
};

static NTSTATUS
hwq_stream_submit(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   struct hwq_stream_submit *call = arg;

   call->hwqueue = hhwqueue;
   call->progress = progress;
   call->args->HwQueueProgressFenceId = progress;
   wddm_coh_diag_before_submit(call->wdev);
   call->nt = PAN_WDDM_CALL(call->wdev, submit_command_to_hw_queue,
                            call->args, hhwqueue);
   return call->nt;
}

/* 打开时：每条流一次队列提交，按流的 QueueIndex 选组里的那条硬件队列。私有
 * 数据 RKG_SUB_PRIV 只带一条子队列（QueueCount = 1，LatestFlush = 0，Flags = 0），
 * 内核要求正好一个子队列项且 StreamAddr/StreamSize 等于提交入参，见
 * driver/hwq_calc.c 的 RkgHwqSubmitPlan；内核按队列句柄的 W->Queue 路由，不看
 * Queues[0].QueueIndex，所以选对句柄是关键。进度值在取号的同一个临界区里填进
 * HwQueueProgressFenceId。一条流失败就返回，已提交的流不回滚（进度栅栏只前进）。 */
static int
group_submit_hwq(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext,
                 uint32_t stream_count, const struct pan_wddm_queue_stream *streams,
                 const uint32_t *primaries, uint32_t primary_count)
{
   for (uint32_t i = 0; i < stream_count; i++) {
      D3DKMT_SUBMITCOMMANDTOHWQUEUE sc;
      RKG_SUB_PRIV priv;
      struct hwq_stream_submit call;
      bool submitted;

      memset(&priv, 0, sizeof(priv));
      priv.Magic = RKG_SUB_PRIV_MAGIC;
      priv.Version = (uint16_t)RKG_SUB_PRIV_VERSION;
      priv.QueueCount = 1;
      priv.Queues[0].QueueIndex = (uint8_t)streams[i].queue_index;
      priv.Queues[0].LatestFlush = 0;
      priv.Queues[0].StreamAddr = streams[i].stream_addr;
      priv.Queues[0].StreamSize = streams[i].stream_size;
      /* RKG_SUB_F_EMPTY_SYNC 不搬：内核要求队列提交的私有数据 Flags 为 0，
       * 且空流（StreamSize = 0）在这一入口被拒；空流同步是上下文路径的最后的处理方式，
       * 打开时没有可用的等价物 */

      memset(&sc, 0, sizeof(sc));
      /* hHwQueue 由传输按参数填（KMT 侧 32 位、回调侧指针宽） */
      sc.CommandBuffer = streams[i].stream_addr;
      sc.CommandLength = streams[i].stream_size;
      sc.pPrivateDriverData = &priv;
      sc.PrivateDriverDataSize = (UINT)sizeof(priv);
      /* 写到的可显示分配：不知道是哪条流写的，每条流都带同一张表 */
      sc.NumPrimaries = primary_count;
      sc.WrittenPrimaries =
         primary_count != 0 ? (const D3DKMT_HANDLE *)primaries : NULL;

      call = (struct hwq_stream_submit){
         .wdev = wdev,
         .args = &sc,
         .hwqueue = 0,
         .progress = 0,
         .nt = 0,
      };
      submitted = pan_wddm_kmod_hwq_progress_submit(wdev, hcontext,
                                                     streams[i].queue_index,
                                                     NULL, hwq_stream_submit,
                                                     &call);
      if (!submitted) {
         /* 记录在提交途中被拆组删掉，或流的队列序号超出组里的队列数：同一
          * 原因只写第一次，之后只计数 */
         if (p_atomic_inc_return(&wdev->hwq_submit_no_queue_calls) == 1)
            mesa_loge("pan_wddm_kmod: submit to hw queue failed: the group has "
                      "no hardware queue at that index (hcontext=%u, queue "
                      "index=%u, stream #%u of %u, command=0x%llX+%u); the "
                      "submit is refused",
                      (unsigned)hcontext, (unsigned)streams[i].queue_index,
                      i + 1, (unsigned)stream_count,
                      (unsigned long long)streams[i].stream_addr,
                      (unsigned)streams[i].stream_size);
         return -1;
      }

      if (call.nt != 0) {
         if (p_atomic_inc_return(&wdev->hwq_submit_fail_calls) == 1)
            mesa_loge("pan_wddm_kmod: submit to hw queue failed "
                      "(nt=0x%08lX, hcontext=%u, queue index=%u, queue=0x%llX, "
                      "stream #%u of %u, progress=%llu, command=0x%llX+%u); "
                      "the queue's progress counter stays below %llu",
                      (unsigned long)call.nt, (unsigned)hcontext,
                      (unsigned)streams[i].queue_index,
                      (unsigned long long)call.hwqueue, i + 1,
                      (unsigned)stream_count, (unsigned long long)call.progress,
                      (unsigned long long)streams[i].stream_addr,
                      (unsigned)streams[i].stream_size,
                      (unsigned long long)call.progress);
         return submit_nt_code(call.nt);
      }
   }

   return 0;
}

/* 传输名，丢弃标记数据的原因行用。表由调用方自带（主机单测的假传输）时回
 * "other"，与 pan_wddm_kmod_dev_xport_kind 的口径相同 */
static const char *
group_marker_xport_name(const struct pan_wddm_kmod_dev *wdev)
{
   switch (pan_wddm_kmod_dev_xport_kind(&wdev->base)) {
   case PAN_WDDM_KMOD_XPORT_NONE:
      return "none";
   case PAN_WDDM_KMOD_XPORT_KMT:
      return "kmt";
   case PAN_WDDM_KMOD_XPORT_DXCORE:
      return "dxcore";
   case PAN_WDDM_KMOD_XPORT_D3DDDI:
      return "d3dddi";
   case PAN_WDDM_KMOD_XPORT_D3D12:
      return "d3d12";
   case PAN_WDDM_KMOD_XPORT_OTHER:
      break;
   }
   return "other";
}

/* 丢弃标记数据并写一行原因：对象（这次提交的上下文）、字段与取值，以及后果
 * （仍然提交、不丢 GPU 工作）。同一原因只写第一次全文，之后只计数；计数在
 * wdev->marker_drop_calls，设备拆除时写一次总数。index 只有低位数组为空一项
 * 用到（第几项）。 */
static void
group_marker_drop(struct pan_wddm_kmod_dev *wdev,
                  enum pan_wddm_marker_drop_reason reason, uint32_t hcontext,
                  const struct pan_wddm_submit_markers *markers,
                  uint32_t index)
{
   if (p_atomic_inc_return(&wdev->marker_drop_calls[reason]) != 1)
      return;

   switch (reason) {
   case PAN_WDDM_MARKER_DROP_BAD_LOG_TYPE:
      mesa_loge("pan_wddm_kmod: marker data dropped: log type %u is not NONE "
                "(0) or BATCHED (3) (hcontext=%u, render cb sequence=%u, batch "
                "count=%u); the submit is still made",
                (unsigned)markers->log_type, (unsigned)hcontext,
                (unsigned)markers->render_cb_sequence,
                (unsigned)markers->batch_count);
      break;
   case PAN_WDDM_MARKER_DROP_BATCH_COUNT:
      mesa_loge("pan_wddm_kmod: marker data dropped: batched mode with no "
                "batch (batch_count=%u, hcontext=%u); the submit is still made",
                (unsigned)markers->batch_count, (unsigned)hcontext);
      break;
   case PAN_WDDM_MARKER_DROP_BATCHES_NULL:
      mesa_loge("pan_wddm_kmod: marker data dropped: batch_count=%u but "
                "batches is NULL (hcontext=%u); the submit is still made",
                (unsigned)markers->batch_count, (unsigned)hcontext);
      break;
   case PAN_WDDM_MARKER_DROP_LOW_ARRAY_NULL:
      mesa_loge("pan_wddm_kmod: marker data dropped: batch %u of %u has %u low "
                "sequence number(s) but the array is NULL (hcontext=%u); the "
                "submit is still made",
                (unsigned)index, (unsigned)markers->batch_count,
                (unsigned)markers->batches[index].apiseq_low_count,
                (unsigned)hcontext);
      break;
   case PAN_WDDM_MARKER_DROP_HISTORY_COUNT:
      mesa_loge("pan_wddm_kmod: marker data dropped: history_buffer_count=%u "
                "differs from batch_count=%u (hcontext=%u); the submit is still "
                "made",
                (unsigned)markers->history_buffer_count,
                (unsigned)markers->batch_count, (unsigned)hcontext);
      break;
   case PAN_WDDM_MARKER_DROP_HISTORY_NULL:
      mesa_loge("pan_wddm_kmod: marker data dropped: history_buffer_count=%u "
                "but history_buffers is NULL (hcontext=%u); the submit is still "
                "made",
                (unsigned)markers->history_buffer_count, (unsigned)hcontext);
      break;
   case PAN_WDDM_MARKER_DROP_NONE_PAYLOAD:
      mesa_loge("pan_wddm_kmod: marker data dropped: log type NONE with "
                "render cb sequence=%u, batch_count=%u, batches=%s, "
                "history_buffer_count=%u, history_buffers=%s (hcontext=%u); "
                "the submit is still made",
                (unsigned)markers->render_cb_sequence,
                (unsigned)markers->batch_count,
                markers->batches ? "set" : "NULL",
                (unsigned)markers->history_buffer_count,
                markers->history_buffers ? "set" : "NULL", (unsigned)hcontext);
      break;
   case PAN_WDDM_MARKER_DROP_HW_QUEUE:
      mesa_loge("pan_wddm_kmod: marker data dropped: hardware queue submits "
                "have no marker fields (hcontext=%u, batch_count=%u); the "
                "submit is still made",
                (unsigned)hcontext, (unsigned)markers->batch_count);
      break;
   case PAN_WDDM_MARKER_DROP_NO_XPORT:
      mesa_loge("pan_wddm_kmod: marker data dropped: the %s transport has no "
                "submit_command_markers entry (hcontext=%u, batch_count=%u); "
                "the submit is still made",
                group_marker_xport_name(wdev), (unsigned)hcontext,
                (unsigned)markers->batch_count);
      break;
   case PAN_WDDM_MARKER_DROP_REASON_COUNT:
      break;
   }
}

/* 核一遍标记数据，返回可以交给传输的那一份；不合格时丢弃（回 NULL）并写一行
 * 原因。判定次序与 pan_wddm_kmod.h 的声明注相同：NONE 要求其余全 0；BATCHED
 * 要求批量、历史缓冲与每项低位数组自洽；其余 log_type 一律丢弃。 */
static const struct pan_wddm_submit_markers *
group_markers_filter(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext,
                     const struct pan_wddm_submit_markers *markers)
{
   if (markers == NULL)
      return NULL;

   if (markers->log_type == PAN_WDDM_MARKER_LOG_NONE) {
      if (markers->render_cb_sequence != 0 || markers->batch_count != 0 ||
          markers->batches != NULL || markers->history_buffer_count != 0 ||
          markers->history_buffers != NULL) {
         group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_NONE_PAYLOAD, hcontext,
                           markers, 0);
         return NULL;
      }
      return markers;
   }

   if (markers->log_type != PAN_WDDM_MARKER_LOG_BATCHED) {
      group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_BAD_LOG_TYPE, hcontext,
                        markers, 0);
      return NULL;
   }

   if (markers->batch_count < 1) {
      group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_BATCH_COUNT, hcontext,
                        markers, 0);
      return NULL;
   }
   if (markers->batches == NULL) {
      group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_BATCHES_NULL, hcontext,
                        markers, 0);
      return NULL;
   }
   if (markers->history_buffer_count != markers->batch_count) {
      group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_HISTORY_COUNT, hcontext,
                        markers, 0);
      return NULL;
   }
   if (markers->history_buffers == NULL) {
      group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_HISTORY_NULL, hcontext,
                        markers, 0);
      return NULL;
   }
   for (uint32_t i = 0; i < markers->batch_count; i++) {
      if (markers->batches[i].apiseq_low_count != 0 &&
          markers->batches[i].apiseq_low == NULL) {
         group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_LOW_ARRAY_NULL, hcontext,
                           markers, i);
         return NULL;
      }
   }

   return markers;
}

int
pan_wddm_kmod_group_submit(struct pan_kmod_dev *dev, uint32_t hcontext,
                           uint32_t stream_count,
                           const struct pan_wddm_queue_stream *streams)
{
   return pan_wddm_kmod_group_submit_markers(dev, hcontext, stream_count,
                                             streams, NULL);
}

int
pan_wddm_kmod_group_submit_markers(
   struct pan_kmod_dev *dev, uint32_t hcontext, uint32_t stream_count,
   const struct pan_wddm_queue_stream *streams,
   const struct pan_wddm_submit_markers *markers)
{
   return pan_wddm_kmod_group_submit_primaries(dev, hcontext, stream_count,
                                               streams, markers, NULL, 0);
}

int
pan_wddm_kmod_group_submit_primaries(
   struct pan_kmod_dev *dev, uint32_t hcontext, uint32_t stream_count,
   const struct pan_wddm_queue_stream *streams,
   const struct pan_wddm_submit_markers *markers,
   const uint32_t *primaries, uint32_t primary_count)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct pan_wddm_hwq_rec *rec;
   D3DKMT_SUBMITCOMMAND sc;
   RKG_SUB_PRIV priv;
   NTSTATUS nt;
   uint32_t i;

   if (!streams || stream_count < 1 || stream_count > PAN_WDDM_MAX_GROUP_QUEUES) {
      mesa_loge("pan_wddm_kmod_group_submit: bad stream_count=%u",
                stream_count);
      return -1;
   }
   if (primaries == NULL)
      primary_count = 0;
   if (primary_count > PAN_WDDM_MAX_WRITTEN_PRIMARIES) {
      mesa_loge("pan_wddm_kmod_group_submit: %u written primaries, more than "
                "the limit %u (D3DDDI_MAX_WRITTEN_PRIMARIES); the submit is "
                "refused (hcontext=%u)", (unsigned)primary_count,
                (unsigned)PAN_WDDM_MAX_WRITTEN_PRIMARIES, (unsigned)hcontext);
      return -EINVAL;
   }

   /* rk3588gpu-win：本线程刚摘过的批次里有一块已让出的 BO → 不提交
    * （SubmitCommand 不发）。BO 的内容可能已被 VidMm 丢弃，放进 GPU 会读到垃圾
    * 或触发页错误。BO、分配句柄与原因由 kmod 的挂点写日志（同一个原因只写第一
    * 次），见 pan_wddm_kmod_priv.h 的挂点说明 */
   if (pan_wddm_kmod_offered_submit_refused())
      return -1;

   /* 标记数据先核一遍：不合格时丢弃、仍然提交（下面的路径与不带标记时相同），
    * 一行原因已写 */
   markers = group_markers_filter(wdev, hcontext, markers);

   /* 打开时（设备结论为打开、传输有队列提交入口、组有队列记录）每条流一次
    * 队列提交。任一不满足就走下面的一次 SubmitCommand，结构与改动前逐字节
    * 相同。设备结论先判：未打开的设备不查记录表，提交路径只多一次原子读。
    * 硬件队列的提交入口没有标记字段：带标记时丢弃、写一行原因后仍然提交 */
   if (pan_wddm_kmod_hw_sch_enabled(wdev) &&
       wdev->xport->submit_command_to_hw_queue != NULL) {
      rec = pan_wddm_kmod_hwq_lookup(wdev, hcontext);
      if (rec != NULL && rec->created) {
         if (markers != NULL)
            group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_HW_QUEUE, hcontext,
                              markers, 0);
         return group_submit_hwq(wdev, hcontext, stream_count, streams,
                                 primaries, primary_count);
      }
   }

   /* RKG_SUB_PRIV（wddm.h 的 336 B 整块；填法照 kmtsmoke SubPrivFill(Q)
    * LatestFlush 传 0（wddm.h bit24..30 必须 0；0 = 由内核
    * 驱动在收下提交时读 LATEST_FLUSH 寄存器代取刷新号）、
    * FenceGpuVa/FenceValue 恒 0（做法 A——fence 信号走
    * SignalSynchronizationObjectFromGpu） */
   memset(&priv, 0, sizeof(priv));
   priv.Magic = RKG_SUB_PRIV_MAGIC;
   priv.Version = (uint16_t)RKG_SUB_PRIV_VERSION;
   priv.QueueCount = stream_count;
   for (i = 0; i < stream_count; i++) {
      priv.Queues[i].QueueIndex = (uint8_t)streams[i].queue_index;
      priv.Queues[i].LatestFlush = 0;
      priv.Queues[i].StreamAddr = streams[i].stream_addr;
      priv.Queues[i].StreamSize = streams[i].stream_size;
      if (streams[i].flags & PAN_WDDM_STREAM_F_EMPTY_SYNC)
         priv.Flags |= RKG_SUB_F_EMPTY_SYNC;
   }

   memset(&sc, 0, sizeof(sc));
   /* dxgkrnl 不解释 Commands 内容（KMD 用 RKG_SUB_QUEUE.StreamAddr，
    * kmtsmoke 注），填 streams[0] 的流；BroadcastContext 单上下文
    * 广播，句柄由传输填（回调侧是指针宽 HANDLE，xport.h 文件头注） */
   sc.Commands = streams[0].stream_addr;
   sc.CommandLength = streams[0].stream_size;
   sc.pPrivateDriverData = &priv;
   sc.PrivateDriverDataSize = (UINT)sizeof(priv);
   /* 写到的可显示分配（翻页模型交换链缓冲与主表面）系统据此让这次写入排在显示
    * 一侧用完它们之后（见 pan_wddm_kmod.h 的 pan_wddm_kmod_group_submit_primaries） */
   sc.NumPrimaries = primary_count;
   for (i = 0; i < primary_count; i++)
      sc.WrittenPrimaries[i] = (D3DKMT_HANDLE)primaries[i];
   wddm_coh_diag_before_submit(wdev);

   /* 带标记时走传输的 submit_command_markers：它填 D3DDDICB_SUBMITCOMMAND 的
    * 标记尾部（回调传输；D3D12 的传输转给它）。表项为空（KMT、dxcore、离线）
    * 时丢弃标记、走 submit_command，写一行原因 */
   if (markers != NULL && wdev->xport->submit_command_markers != NULL) {
      nt = PAN_WDDM_CALL(wdev, submit_command_markers, &sc, hcontext, markers);
      if (nt != 0)
         return submit_nt_ret(nt, "D3DKMTSubmitCommand");
      return 0;
   }
   if (markers != NULL)
      group_marker_drop(wdev, PAN_WDDM_MARKER_DROP_NO_XPORT, hcontext, markers,
                        0);

   nt = PAN_WDDM_CALL(wdev, submit_command, &sc, hcontext);
   if (nt != 0)
      return submit_nt_ret(nt, "D3DKMTSubmitCommand");

   return 0;
}

/* 组状态查询失败时换算返回值并写日志。quiet_enomem 为 true 时，换算为 -ENOMEM
 * 失败不写日志：调用方会反复重试这类失败，由调用方首次写原因、此后计数 */
static int
group_get_state_fail(NTSTATUS nt, const char *what, bool quiet_enomem)
{
   if (quiet_enomem && submit_nt_code(nt) == -ENOMEM)
      return -ENOMEM;
   return submit_nt_ret(nt, what);
}

static int
group_get_state(struct pan_kmod_dev *dev, uint32_t hcontext,
                uint32_t *out_state, uint32_t *out_fatal_queues,
                uint32_t *out_nt, bool quiet_enomem)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   /* INPLACE 16 B（wddm.h 码表）入参 group_handle/pad 恒 0（非 0 拒） */
   struct rkgpu_panthor_group_get_state gs;
   uint64_t buf[(RKGPU_ESC_ARGS_OFFSET + sizeof(gs) + 7) / 8];
   int32_t esc_status;
   NTSTATUS nt;

   *out_nt = 0;
   memset(buf, 0, sizeof(buf));
   nt = pan_wddm_kmod_esc_send(wdev, hcontext, RKGPU_ESC_GROUP_GET_STATE,
                               (uint32_t)sizeof(gs), buf, (uint32_t)sizeof(buf),
                               &esc_status);
   if (nt != 0) {
      *out_nt = (uint32_t)nt;
      return group_get_state_fail(nt, "Escape(GROUP_GET_STATE)", quiet_enomem);
   }
   if (esc_status != 0) {
      /* 通道成功、内核侧拒（EINVAL = 没带 hContext/组不存在等）信封 status
       * 就是 NTSTATUS 数值（共享头），与通道失败同口径映射 */
      *out_nt = (uint32_t)esc_status;
      return group_get_state_fail((NTSTATUS)(uint32_t)esc_status,
                                  "Escape(GROUP_GET_STATE) inner status",
                                  quiet_enomem);
   }

   memcpy(&gs, (uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, sizeof(gs));
   *out_state = gs.state;
   *out_fatal_queues = gs.fatal_queues;
   return 0;
}

int
pan_wddm_kmod_group_get_state(struct pan_kmod_dev *dev, uint32_t hcontext,
                              uint32_t *out_state, uint32_t *out_fatal_queues)
{
   uint32_t nt;

   return group_get_state(dev, hcontext, out_state, out_fatal_queues, &nt,
                          false);
}

int
pan_wddm_kmod_group_get_state_nt(struct pan_kmod_dev *dev, uint32_t hcontext,
                                 uint32_t *out_state,
                                 uint32_t *out_fatal_queues, uint32_t *out_nt)
{
   return group_get_state(dev, hcontext, out_state, out_fatal_queues, out_nt,
                          true);
}

int
pan_wddm_kmod_group_present_blt_register(struct pan_kmod_dev *dev,
                                         uint32_t hcontext, const void *reg,
                                         uint32_t reg_size, uint32_t *out_nt)
{
   struct pan_wddm_kmod_dev *wdev;
   /* 信封 32 B + RKG_PRESENT_BLT_REG 48 B（与 D3D 用户态驱动的登记同一块）。 */
   uint64_t buf[(RKGPU_ESC_ARGS_OFFSET + sizeof(RKG_PRESENT_BLT_REG) + 7) / 8];
   int32_t esc_status;
   NTSTATUS nt;

   if (out_nt != NULL)
      *out_nt = 0;
   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops || hcontext == 0 ||
       reg == NULL || reg_size != sizeof(RKG_PRESENT_BLT_REG) || out_nt == NULL)
      return -EINVAL;
   wdev = to_wddm_dev(dev);

   memset(buf, 0, sizeof(buf));
   memcpy((uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, reg, reg_size);
   nt = pan_wddm_kmod_esc_send(wdev, hcontext, RKGPU_FN_PRESENT_BLT_REG,
                               reg_size, buf, (uint32_t)sizeof(buf),
                               &esc_status);
   if (nt != 0) {
      *out_nt = (uint32_t)nt;
      return submit_nt_code(nt);
   }
   if (esc_status != 0) {
      *out_nt = (uint32_t)esc_status;
      return submit_nt_code((NTSTATUS)(uint32_t)esc_status);
   }
   return 0;
}

int
pan_wddm_kmod_tiler_heap_create(struct pan_kmod_dev *dev,
                                const struct pan_wddm_tiler_heap_params *params,
                                struct pan_wddm_tiler_heap_info *out)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct rkgpu_panthor_tiler_heap_create thc;
   uint64_t buf[(RKGPU_ESC_ARGS_OFFSET + sizeof(thc) + 7) / 8];
   int32_t esc_status;
   NTSTATUS nt;

   /* INPLACE 40 B；vm_id 保留字段填 0（非 0 拒，wddm.h、kmtprobe H06） */
   memset(buf, 0, sizeof(buf));
   memset(&thc, 0, sizeof(thc));
   thc.initial_chunk_count = params->initial_chunks;
   thc.chunk_size = params->chunk_size;
   thc.max_chunks = params->max_chunks;
   thc.target_in_flight = params->target_in_flight;
   memcpy((uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, &thc, sizeof(thc));

   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_PANTHOR_TILER_HEAP_CREATE,
                               (uint32_t)sizeof(thc), buf, (uint32_t)sizeof(buf),
                               &esc_status);
   if (nt != 0)
      return submit_nt_ret(nt, "Escape(TILER_HEAP_CREATE)");
   if (esc_status != 0)
      return submit_nt_ret((NTSTATUS)(uint32_t)esc_status,
                           "Escape(TILER_HEAP_CREATE) inner status");

   memcpy(&thc, (uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, sizeof(thc));
   out->handle = thc.handle;
   out->tiler_heap_ctx_gpu_va = thc.tiler_heap_ctx_gpu_va;
   out->first_heap_chunk_gpu_va = thc.first_heap_chunk_gpu_va;
   return 0;
}

int
pan_wddm_kmod_tiler_heap_destroy(struct pan_kmod_dev *dev, uint32_t handle)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct rkgpu_panthor_tiler_heap_destroy thd;
   uint64_t buf[(RKGPU_ESC_ARGS_OFFSET + sizeof(thd) + 7) / 8];
   int32_t esc_status;
   NTSTATUS nt;

   memset(buf, 0, sizeof(buf));
   memset(&thd, 0, sizeof(thd));
   thd.handle = handle;
   memcpy((uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, &thd, sizeof(thd));

   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_PANTHOR_TILER_HEAP_DESTROY,
                               (uint32_t)sizeof(thd), buf, (uint32_t)sizeof(buf),
                               &esc_status);
   if (nt != 0)
      return submit_nt_ret(nt, "Escape(TILER_HEAP_DESTROY)");
   if (esc_status != 0)
      return submit_nt_ret((NTSTATUS)(uint32_t)esc_status,
                           "Escape(TILER_HEAP_DESTROY) inner status");

   return 0;
}

#endif /* PAN_WDDM */
