/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：kmod WDDM 后端各翻译单元（pan_wddm_*.c）共用的私有定义。
 * 只放结构布局与内联换算，不放函数实现。
 *
 * 包含本头即得平台类型（Windows 档是 windows.h/d3dkmthk.h，Linux 来宾档是
 * pan_wddm_abi_*.h）、主仓库共享契约头（driver/rk3588gpu_wddm.h /
 * rk3588gpu_uapi.h，ABI 4）、util/macros.h、util/list.h、pan_kmod.h、
 * pan_wddm_kmod.h 与驻留管理头 pan_wddm_kmod_resid.h，.c 不再重复包含这些。
 * 本头为 BO 结构里的 ETW 记录在 Windows 档包含 pan_wddm_umdetw.h，pan_wddm_kmod.h
 * 又带进 pan_wddm_fence.h：这两个与传输表、共享描述块、运行时私有数据、视频等
 * 专用头一样，由用到其函数与宏的 .c 自己包含。
 * 只对 wddm kmod 后端内部可见；panvk 侧只看 pan_wddm_kmod.h（不引入 Windows 类型）。
 */

#pragma once

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#ifdef _WIN32

/* meson.build 在命令行已定义 WIN32_LEAN_AND_MEAN（起加守卫，
 * 免宏重定义告警） */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>      /* NTSTATUS（d3dkmthk.h 用它但自己不定义；kmtsmoke k） */
#include <d3dkmthk.h>

#else /* Linux 来宾档：类型由 ABI 头提供，不包含 Windows SDK 头 */

#include "pan_wddm_abi_dev.h"
#include "pan_wddm_abi_alloc.h"
#include "pan_wddm_abi_sync.h"

#endif

#include "rk3588gpu_wddm.h"   /* Escape 信封/码表、RKG_CTX_PRIV、RKG_SUB_PRIV、RKG_PROT_* */
#include "rk3588gpu_uapi.h"   /* rkgpu_panthor_* 参数结构（与 drm_panthor_* 同布局） */

#include "util/macros.h"
#include "util/list.h"

#include "pan_kmod.h"
#include "pan_wddm_kmod.h"
#ifdef _WIN32
#include "pan_wddm_umdetw.h"   /* struct pan_wddm_umdetw_rec（BO 结构内的 ETW 记录） */
#endif

/* 导入的共享分配的驻留管理（判定、LRU 与状态机） */
#include "pan_wddm_kmod_resid.h"

struct pan_wddm_xport;   /* ：传输表（pan_wddm_xport.h） */

/* 建分配时写进 RKG_ALLOC_PRIV.Flags 的私有标志（UMD 的 BO 标志 → 内核私有位，
 * 位值在 driver/rk3588gpu_wddm.h）：
 *   NO_MMAP                     → F_NO_CPU_VISIBLE（UMD 不会 Lock2）
 *   GPU_UNCACHED                → F_UNCACHED（GPU 侧 UNCACHED）
 *   WB_MMAP、WB_MMAP_COHERENT   → F_CPU_CACHED（CPU 映射是可缓存内存；内核按
 *                                DXGK_ALLOCATIONINFO.FlagsWddm2.Cached 建分配）
 * 其余私有位（F_EXCLUSIVE 等）本后端不置。纯函数：建分配与单测用同一份。 */
static inline uint16_t
pan_wddm_kmod_alloc_priv_flags(uint32_t bo_flags)
{
   uint32_t priv = 0;

   if (bo_flags & PAN_KMOD_BO_FLAG_NO_MMAP)
      priv |= RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE;
   if (bo_flags & PAN_KMOD_BO_FLAG_GPU_UNCACHED)
      priv |= RKG_ALLOC_PRIV_F_UNCACHED;
   if (bo_flags & (PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT))
      priv |= RKG_ALLOC_PRIV_F_CPU_CACHED;

   return (uint16_t)priv;
}

/* UMC-KMOD-HWQ：本设备是否打开了硬件调度。直接调用 D3DKMT 的路径在建设备时
 * 查一次 KMTQAITYPE_WDDM_2_7_CAPS，写 ENABLED 或 DISABLED；回调传输没有查询
 * 入口（D3DDICB_QUERYADAPTERINFO 没有查询类型字段），保持 UNDETERMINED，由
 * 建上下文的结果探测后写入（探测在回调传输接上建队列入口之后生效）。
 * 建组路径只读。 */
enum pan_wddm_hw_sch_state {
   PAN_WDDM_HW_SCH_UNDETERMINED = 0,
   PAN_WDDM_HW_SCH_PROBING = 1,
   PAN_WDDM_HW_SCH_ENABLED = 2,
   PAN_WDDM_HW_SCH_DISABLED = 3,
};

/* 最多多少个组有硬件队列记录。组的句柄在回调传输里是 32 位序号（上限
 * PAN_WDDM_RT_MAX_CONTEXTS = 64）KMT 传输的句柄是内核给的任意 32 位值，
 * 按 hcontext 线性查找。一个组里的队列数上限用 PAN_WDDM_MAX_GROUP_QUEUES
 * （pan_wddm_kmod.h，与组建参数的队列数上限相同）。 */
#define PAN_WDDM_MAX_HW_QUEUES   64u

/* 一个组里的一条硬件队列：队列句柄、进度栅栏与最近一次发出的进度值。
 * 每条基础 CS 队列各配一条，提交按流的 QueueIndex 选队列。 */
struct pan_wddm_hwq {
   uint64_t hwqueue;          /* 队列句柄，按 64 位保存（回调侧 HANDLE 是指针宽） */
   uint64_t progress_fence;   /* 进度栅栏（监视栅栏）句柄 */
   uint64_t fence_cpu_va;     /* 进度值的 CPU 只读映射 */
   uint64_t fence_gpu_va;     /* 进度值的 GPU 地址 */
   uint64_t progress;         /* 这条队列最近一次发出的进度值 */
};

/* 一个组的硬件队列记录。组 = 上下文；系统打开硬件调度时每组按基础的 CS
 * 队列数建同样多条硬件队列。建组时写入，拆组时删除；提交路径只读队列句柄
 * 与进度值。 */
struct pan_wddm_hwq_rec {
   uint32_t hcontext;         /* 0 = 空位；组句柄（KMT 内核句柄 / 回调侧 32 位 id） */
   uint32_t queue_count;      /* 已建的硬件队列数，1..PAN_WDDM_MAX_GROUP_QUEUES */
   bool     created;          /* 队列已建：拆除时据此先拆队列 */
   struct pan_wddm_hwq queues[PAN_WDDM_MAX_GROUP_QUEUES];
};

/* 释放类调用的种类：设备移除后这些调用无事可做，按种类计数（见
 * pan_wddm_kmod_removed_release）。 */
enum pan_wddm_release_kind {
   PAN_WDDM_RELEASE_UNMAP,          /* 解除一段 GPU 映射 */
   PAN_WDDM_RELEASE_VA,             /* 放掉一段 GPU 地址预留 */
   PAN_WDDM_RELEASE_ALLOCATION,     /* 销毁分配、关闭打开的资源 */
   PAN_WDDM_RELEASE_PAGING_QUEUE,   /* 销毁分页队列 */
   PAN_WDDM_RELEASE_CONTEXT,        /* 销毁组的上下文 */
   PAN_WDDM_RELEASE_KIND_COUNT,
};

/* 带标记的提交在哪些情况下丢弃标记数据。每一类是一个独立的
 * 原因：第一次丢弃时写一行全文（对象、字段与取值），之后只计数；设备拆除时
 * 按类别写一次总数（见 pan_wddm_kmod.c 的 wddm_dev_destroy）。全部情形都仍然
 * 提交，不丢 GPU 工作。 */
enum pan_wddm_marker_drop_reason {
   /* log_type 不是 NONE 与 BATCHED 之一 */
   PAN_WDDM_MARKER_DROP_BAD_LOG_TYPE = 0,
   /* BATCHED 而 batch_count 为 0 */
   PAN_WDDM_MARKER_DROP_BATCH_COUNT,
   /* BATCHED 而 batches 为空 */
   PAN_WDDM_MARKER_DROP_BATCHES_NULL,
   /* BATCHED 而某一项低位个数非 0、低位数组却为空 */
   PAN_WDDM_MARKER_DROP_LOW_ARRAY_NULL,
   /* BATCHED 而 history_buffer_count 不等于 batch_count */
   PAN_WDDM_MARKER_DROP_HISTORY_COUNT,
   /* BATCHED 而 history_buffers 为空 */
   PAN_WDDM_MARKER_DROP_HISTORY_NULL,
   /* NONE 而其余字段不全为 0 */
   PAN_WDDM_MARKER_DROP_NONE_PAYLOAD,
   /* 系统打开了硬件调度：硬件队列的提交入口没有标记字段 */
   PAN_WDDM_MARKER_DROP_HW_QUEUE,
   /* 传输表的 submit_command_markers 为空（KMT、dxcore、离线） */
   PAN_WDDM_MARKER_DROP_NO_XPORT,
   PAN_WDDM_MARKER_DROP_REASON_COUNT,
};

/*  的结构定义（原 pan_wddm_kmod.c），原样挪入供两文件共用 */
struct pan_wddm_kmod_dev {
   struct pan_kmod_dev base;

   /* 传输表 + 传输私有上下文（KMT 传输恒 &pan_wddm_xport_kmt / NULL，
    * 句柄在下面的 hAdapter/hDevice；回调传输= 运行时句柄与回调表） */
   const struct pan_wddm_xport *xport;
   void *xctx;

   D3DKMT_HANDLE hAdapter;
   D3DKMT_HANDLE hDevice;

   /* 适配器 LUID（LowPart | HighPart<<32）deviceLUID 用（G7） */
   uint64_t luid;

   /* dev_create 时 0xC00 DEV_QUERY 缓存（get_csif_props 等从这里给） */
   struct {
      struct rkgpu_panthor_gpu_info gpu;
      struct rkgpu_panthor_csif_info csif;
      struct rkgpu_panthor_timestamp_info timestamp;
      struct rkgpu_panthor_group_priorities_info group_priorities;
   } props;

   /* Escape 0xC40 VERSION 回的 struct rkgpu_version.caps（RKGPU_CAP_*）。查询失败
    * 时为 0，按"内核没有报这项能力"处理：支持的 BO 标志里就没 WB_MMAP，
    * PanVK 也就不建带 HOST_CACHED 的内存类型。 */
   uint64_t kmd_caps;

   /* 按需增配数据窗能力探测的缓存（p_atomic_*）：0 = 还没探测过，1 = 能扩窗，
    * 2 = 运行时没有预留回调（ENTRY_ABSENT，永久不能扩窗）。有预留入口但探测
    * 回别的失败时不缓存，下次再试；退回 [1 GiB, 4 GiB) 的退路不看这个缓存、
    * 每次按进程退路记录判。 */
   int32_t va_extend_cap;

   /* 本设备的内核调用回过 STATUS_DEVICE_REMOVED 就置 1，之后
    * 不清（设备移除不可恢复，运行时会建新设备）。CPU 等待与 gallium 的复位状态
    * 读它。removed_at 是第一次回移除的调用名，removed_calls 是回移除的次数，
    * 拆设备时写进日志。多线程读写，用 p_atomic_*。 */
   int32_t removed;
   uint32_t removed_calls;
   const char *removed_at;
   /* 设备移除后按"已完成"处理的释放类调用，按种类计数；每种第一次写一行，
    * 拆设备时写总数。多线程读写，用 p_atomic_*。 */
   uint32_t removed_release_calls[PAN_WDDM_RELEASE_KIND_COUNT];

   /* 本设备的内核调用回过 STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE 就置 1，之后
    * 不清：系统已把这个设备置成错误态，它的全部上下文都不再执行，只有重建设备
    * 才能继续。与 removed 分开记：错误态只让上层按设备丢失处理
    * （pan_wddm_kmod_dev_is_removed 为真），不改变释放类调用失败时的处理。
    * in_error_at 是第一次回这个码的调用名。多线程读写，用 p_atomic_*。 */
   int32_t in_error;
   const char *in_error_at;

   /* 本设备用 bo_alloc 建出、还没有销毁的分配：字节数与块数。只用于失败时的
    * 日志与 pan_wddm_kmod_dev_mem_usage。多线程读写，用 p_atomic_*。 */
   int64_t live_bo_bytes;
   int32_t live_bo_count;

   /* UMC-KMOD-HWQ：硬件调度状态（PAN_WDDM_HW_SCH_*，多线程读写用
    * p_atomic_*）与每组的硬件队列记录。记录只由建组与拆组改写，两者在
    * PASSIVE 由上层串行调用；hwq_lock 保护记录表与进度值的取号。 */
   int32_t hw_sch;
   struct pan_wddm_hwq_rec hwq[PAN_WDDM_MAX_HW_QUEUES];
   simple_mtx_t hwq_lock;
   /* 回调传输的能力探测：未确定时只由一个线程探测，其余建上下文线程在此锁上
    * 等结论。锁只由建组路径拿，提交路径不碰。 */
   simple_mtx_t hw_sch_lock;
   /* 带运行时资源句柄的自有导入 BO 的链表（pan_wddm_kmod_bo.rt_link），按句柄
    * 找出要改为按句柄表销毁的 BO（pan_wddm_kmod_dev_forget_rt_resource）。锁同时
    * 保护各 BO 的 h_rt_resource 与 rt_link；次序在 handle_to_bo.lock 之后。 */
   simple_mtx_t rt_lock;
   struct list_head rt_bos;
   /* 同一原因只写第一次日志，之后只计数；设备拆除时写一次总数 */
   uint32_t hwq_create_fail_calls;
   uint32_t hwq_table_full_calls;
   uint32_t hwq_destroy_fail_calls;
   /* 建组失败后的清理里拆上下文也失败（与拆队列失败是两个原因） */
   uint32_t hwq_ctx_destroy_fail_calls;
   /* 打开时的提交路径：系统拒绝一次队列提交，与"提交途中记录已被拆组删掉"
    * 是两个原因，同样各写第一次全文、之后只计数 */
   uint32_t hwq_submit_fail_calls;
   uint32_t hwq_submit_no_queue_calls;
   /* 能力探测的两类日志：重试行按第一次写全文；失败次数决定设备拆除时是否
    * 补一行总数 */
   uint32_t hw_sch_probe_retry_logs;
   uint32_t hw_sch_probe_fail_calls;
   /* 带标记的提交丢弃标记数据的原因，一种一个计数。每一类在第一
    * 次丢弃时写一行全文（字段与取值），之后只计数；设备拆除时写一次总数。 */
   uint32_t marker_drop_calls[PAN_WDDM_MARKER_DROP_REASON_COUNT];

   /* 导入的共享分配的驻留管理。只有回调传输建出的设备（D3D11
    * 与 D3D9 前端，pan_wddm_kmod_dev_create_from_rt）启用：那些前端会收到
    * TrimResidencySet，提交路径也按批记录引用。PanVK 的 KMT 设备与 D3D12 的回调
    * 传输没有提交路径的记录引用与修剪入口，启用后受管对象会被误判为"无人使用"，
    * 所以一律不启用。 */
   bool resid_enabled;
   struct pan_wddm_resid resid;

   /* 显存预算样本：按 LUID 识别本驱动的适配器（KMT 枚举 + 'QKGR' 应答），识别
    * 一次后缓存 LUID；Budget / CurrentUsage 每秒最多取一次。值为 0 表示未知，宽限
    * 期按无限处理（不按老化逐出）。 */
   uint64_t resid_adapter_luid;
   bool resid_adapter_known;
   uint64_t resid_budget;
   uint64_t resid_usage;
   uint64_t resid_budget_ms;
   uint32_t resid_budget_fail_logs;
   /* 预算样本行的写行状态：设备的第一次查询是否已写行、上一次样本的压力是否
    * 超过 0.7（跨过门限升或降时再写一行）。只在预算采样里改，采样多线程并发时
    * 至多重写一行，不影响判读。 */
   bool resid_budget_logged;
   bool resid_budget_over;

   /* TrimResidencySet 的前若干次写整行，之后只计数；设备销毁时写一行汇总 */
   uint32_t resid_trim_logs;
};

static inline struct pan_wddm_kmod_dev *
to_wddm_dev(const struct pan_kmod_dev *dev)
{
   return container_of(dev, struct pan_wddm_kmod_dev, base);
}

static inline enum pan_wddm_hw_sch_state
pan_wddm_kmod_hw_sch_state(const struct pan_wddm_kmod_dev *wdev)
{
   return (enum pan_wddm_hw_sch_state)p_atomic_read(&wdev->hw_sch);
}

static inline void
pan_wddm_kmod_hw_sch_set(struct pan_wddm_kmod_dev *wdev,
                         enum pan_wddm_hw_sch_state state)
{
   p_atomic_set(&wdev->hw_sch, (int32_t)state);
}

static inline bool
pan_wddm_kmod_hw_sch_enabled(const struct pan_wddm_kmod_dev *wdev)
{
   return pan_wddm_kmod_hw_sch_state(wdev) == PAN_WDDM_HW_SCH_ENABLED;
}

/* 按组句柄查硬件队列记录。没有（未打开、未建或已拆）返回 NULL。返回的指针
 * 在组被拆之前有效；调用方须保证组没有被同时拆除（上层对组的建拆串行）。 */
struct pan_wddm_hwq_rec *
pan_wddm_kmod_hwq_lookup(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext);

/* 持 hwq_lock 查记录（调用方已持锁）。用于"读进度值与提交在同一个临界区"的
 * 路径：拿到记录后直接读 queues[] 的字段，不再调会自己加锁的
 * pan_wddm_kmod_hwq_lookup。没有记录返回 NULL。 */
struct pan_wddm_hwq_rec *
pan_wddm_kmod_hwq_find_locked(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext);

/*
 * 打开时的一次队列提交：在 hwq_lock 的同一个临界区里取进度值并调 submit。
 * queue_index 选组里的哪一条硬件队列（= 流的 QueueIndex）记录里没有这条
 * 队列时回 false 且不调 submit。
 * 取号规则 = max(读该队列进度栅栏 CPU 地址得到的当前值, 记录里的计数器) + 1；
 * 读到的值已是 TDR 饱和值时照原值提交（加一会回绕到 0，系统必拒）。
 * 取号与提交不可分割，同一队列上的并发提交因此按进度值排序。
 *
 * submit 收到该队列的句柄（64 位原值）与本次取到的进度值，返回 0 表示系统
 * 接受了这次提交；本函数只保证它在临界区内被调一次。submit 返回 0 时才把
 * 进度值存回计数器并写入 out_progress（可为 NULL）返回非 0 时计数器与
 * out_progress 都不变，系统的返回码由调用方经 arg 带出。返回值 true 只表示
 * submit 被调过。
 */
typedef NTSTATUS (*pan_wddm_hwq_submit_fn)(void *arg, uint64_t hhwqueue,
                                           uint64_t progress);

bool
pan_wddm_kmod_hwq_progress_submit(struct pan_wddm_kmod_dev *wdev,
                                  uint32_t hcontext, uint32_t queue_index,
                                  uint64_t *out_progress,
                                  pan_wddm_hwq_submit_fn submit, void *arg);

/*
 * 内核调用结果记账。nt 是 STATUS_DEVICE_REMOVED（0xC00002B6）
 * 时把设备标成已移除（第一次写一行，之后只计数），原样返回 nt。nt 是
 * STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200）时把设备标成错误态
 * （只写第一次），同样原样返回。
 * 设备停掉时（原地升级换映像、重启设备）dxgkrnl 不一定完成在途的栅栏信号，也
 * 不一定把栅栏置成饱和值，只看栅栏值判不出设备没了；建分配、提交、Escape 这些
 * 调用却都回移除。
 * 设备级的内核调用一律经 PAN_WDDM_CALL 发，结果在这里过一遍。
 */
NTSTATUS
pan_wddm_kmod_note_nt(struct pan_wddm_kmod_dev *wdev, NTSTATUS nt,
                      const char *what);

#define PAN_WDDM_CALL(wdev, fn, ...)                                          \
   pan_wddm_kmod_note_nt((wdev), (wdev)->xport->fn((wdev)->xctx, __VA_ARGS__), \
                         #fn)

/* Map/MakeResident/Reclaim：0 或 STATUS_PENDING（分页交给 fence）都算已受理 */
#define PAN_WDDM_NT_PENDING   ((NTSTATUS)0x00000103L)

/* rk3588gpu-win：让出与收回的两个失败码，日志要分开写原因
 * （0xC000000D 就是开发板带映射让出的原值） */
#define PAN_WDDM_NT_INVALID_PARAM   ((NTSTATUS)0xC000000DL)

/* STATUS_DEVICE_REMOVED：设备移除（整卡复位、停掉设备）后内核调用回这个码。 */
#define PAN_WDDM_NT_DEVICE_REMOVED   ((NTSTATUS)0xC00002B6L)

/* STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE：系统已把这个设备置成错误态，之后在
 * 它上面的提交都回这个码 [SDK: shared/ntstatus.h]。开发板实测：读回 1 GiB 图像
 * 进程里，各上下文的监视栅栏先读到饱和值，随后 D3DKMTSubmitCommand 回
 * 0xC01E0200，设备句柄上没有调用回 STATUS_DEVICE_REMOVED。 */
#define PAN_WDDM_NT_GPU_EXCEPTION_ON_DEVICE ((NTSTATUS)0xC01E0200L)

/*
 * 一次失败的内核调用是否发生在已移除的设备上：nt 是 STATUS_DEVICE_REMOVED，或
 * 设备此前已被标成移除。设备移除后系统对各入口回的码不保证都是
 * STATUS_DEVICE_REMOVED，所以已标成移除的设备上的任何失败都按移除处理。
 * nt 须先经 PAN_WDDM_CALL（标记在那里置）。
 */
static inline bool
pan_wddm_kmod_nt_on_removed(const struct pan_wddm_kmod_dev *wdev, NTSTATUS nt)
{
   return nt == PAN_WDDM_NT_DEVICE_REMOVED ||
          p_atomic_read(&wdev->removed) != 0;
}

/*
 * 释放类调用（解除映射、放掉地址、销毁分配与对象）失败之后的判定。设备已移除
 * 时返回 true：设备的地址空间、分配与上下文已随设备作废，这次释放无事可做，
 * 调用方按成功处理，不向上层报失败（上层对释放的返回值断言）。每个设备每个
 * 种类第一次写一行（对象、大小、返回码），之后只计数，拆设备时写总数。
 * 设备没有移除时返回 false，调用方照旧按失败处理并写自己的原因行。
 * object 是地址或句柄，size 是字节数（没有大小的对象传 0）。只在调用失败后调。
 */
bool
pan_wddm_kmod_removed_release(struct pan_wddm_kmod_dev *wdev,
                              enum pan_wddm_release_kind kind, NTSTATUS nt,
                              uint64_t object, uint64_t size);

/* 两翻译单元共用的 Escape 信封助手（定义在 pan_wddm_kmod_util.c；信封填充
 * 同  前的 esc_send / submit_esc_send，D3DKMTEscape 调用走 xport->escape）。
 * hcontext = 0xC0A 的组上下文（GROUP_GET_STATE 按它定位），其余码传 0。
 * 返回通道 NTSTATUS；*status = 信封 status（nt != 0 时写 0）。 */
NTSTATUS
pan_wddm_kmod_esc_send(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext,
                       uint32_t code, uint32_t args_size, void *buf,
                       uint32_t total, int32_t *status);

/*
 * rk3588gpu-win：已让出的 BO 被批次引用 → 下一次提交拒绝。挂点用线程本地的
 * 记录，因为 gallium 打完 batch->bos 的读写点就在同一线程提交
 *   pan_wddm_kmod_note_offered_ref      ← csf_submit_collect_wait_ops（BO 已让出才记）
 *   pan_wddm_kmod_offered_submit_refused ← pan_wddm_kmod_group_submit
 * 每个线程只记一个 BO、且刷新覆盖：提交前最近的引用为准。别的线程的记录不会
 * 让本线程的提交被拒。
 */
void
pan_wddm_kmod_note_offered_ref(struct pan_kmod_bo *bo);

/* true = 本线程的批次摘过已让出的 BO，提交要拒绝（日志在这里写：BO、分配句柄
 * 与原因；同一个原因只写第一次）。取走即清，下一次提交不被连累。 */
bool
pan_wddm_kmod_offered_submit_refused(void);

/* ---- 导入共享分配的驻留管理（实现在 pan_wddm_kmod.c） ----
 * 下面三个只在 kmod 内部用；对外的两个入口（提交路径的记录引用、TrimResidencySet）
 * 在 pan_wddm_kmod.h。 */

/* vm_bind 的 MakeResident 成功之后调：把受管对象标回"在驻留名单上"。
 * 不受管（本进程自建、非 wddm 后端、设备没启用驻留管理）时什么都不做。 */
void
pan_wddm_kmod_resid_note_resident(struct pan_kmod_dev *dev,
                                  struct pan_kmod_bo *bo);

/* 视频映射的钉住：受管对象钉住计数加一；不在驻留名单上（已逐出）或正在逐出时
 * 先 MakeResident（用该 BO 所在 VM 的分页队列，与提交路径同口径把分页栅栏值并进
 * VM 的分页点），并把该栅栏的三件套与点写到 *out_fence / *out_point（0 = 不用
 * 等），由调用方 CPU 等。已在驻留名单上时不调 MakeResident，但该 VM 的分页点
 * 还没完成时（重新驻留或第一次映射回 STATUS_PENDING 之后）同样把它写到出参。
 * 返回 false 表示钉住失败（原因已写），调用方按映射失败处理。不受管的对象回
 * true、出参清零。 */
bool
pan_wddm_kmod_resid_pin(struct pan_kmod_dev *dev, uint32_t h_allocation,
                        struct pan_wddm_fence *out_fence, uint64_t *out_point);

/* 视频解映射：钉住计数减一。对象不受管或计数已为 0 时什么都不做。 */
void
pan_wddm_kmod_resid_unpin(struct pan_kmod_dev *dev, uint32_t h_allocation);

/* 共享资源的资源级私有数据 RKG_SURF_PRIV 按 D3D 打开档核对（定义与规则见
 * pan_wddm_kmod.c）。调用方是 d3d10umd 的 Resource.cpp，它自写 extern "C" 声明，
 * 不引本头；这里的声明让定义所在的文件有原型（来宾档的 gcc 按
 * -Werror=missing-prototypes 核对）。 */
bool
pan_wddm_kmod_shared_priv_check_d3d_open(const RKG_SURF_PRIV *surf,
                                         uint32_t surf_size);

/* ---- ：一条消息的私有数据上限（128 KB） ----
 * 来宾里的建分配、提交、建组各走一条 VMBus 消息，私有数据最多 128 KB。本后端建
 * 分配恒建一个（NumAllocations = 1，每分配 48 B 的 RKG_ALLOC_PRIV2），提交的队列
 * 最多 8 条、建组一份 104 B，都到不了上限，所以不拆分；调用前算一次字节数，超过
 * 时写一行原因照原样调用。字段表与换算见
 * rk3588gpu-win/docs/virtualization/kmd-pv/submit-private/design.md 的"128 KB 上限的换算"。 */
#define PAN_WDDM_PRIV_MSG_MAX_BYTES 131072u

/* 一条消息的私有数据字节数：每个分配的私有数据 + 资源级私有数据 */
static inline uint64_t
pan_wddm_priv_msg_bytes(uint32_t num_allocs, uint32_t alloc_priv_bytes,
                        uint32_t resource_priv_bytes)
{
   return (uint64_t)num_allocs * alloc_priv_bytes + resource_priv_bytes;
}

/* true = 超过 128 KB */
static inline bool
pan_wddm_priv_msg_over(uint32_t num_allocs, uint32_t alloc_priv_bytes,
                       uint32_t resource_priv_bytes)
{
   return pan_wddm_priv_msg_bytes(num_allocs, alloc_priv_bytes,
                                  resource_priv_bytes) >
          PAN_WDDM_PRIV_MSG_MAX_BYTES;
}

/* 一条消息最多装几个这种结构的分配（向下取整） */
static inline uint32_t
pan_wddm_priv_msg_max_allocs(uint32_t alloc_priv_bytes)
{
   return (alloc_priv_bytes == 0) ? 0u :
          PAN_WDDM_PRIV_MSG_MAX_BYTES / alloc_priv_bytes;
}

/* 认适配器的结论（pan_wddm_kmod_adapter_verdict 的返回值） */
enum pan_wddm_kmod_adapter_kind {
   /* 本驱动的渲染侧适配器：交给 PanVK / OpenGL */
   PAN_WDDM_ADAPTER_OURS,
   /* 本驱动的显示适配器一侧：type 可读、RenderSupported=0（来宾把一块 GPU
    * 报成两条本驱动适配器，见判定函数的注） */
   PAN_WDDM_ADAPTER_OURS_DISPLAY,
   /* 间接显示适配器：内置虚拟显示器的宿主，不认 */
   PAN_WDDM_ADAPTER_INDIRECT,
   /* 不是本驱动 */
   PAN_WDDM_ADAPTER_NOT_OURS,
};

/*
 * 认适配器的判定。输入是枚举项（按 LUID）打开的结果、KMTQAITYPE_ADAPTERTYPE
 * 查询的返回码与结果、私有查询的返回码与应答 magic，输出四种结论之一。不发
 * D3DKMT 调用、不打日志，单测直接传入开发板上的原值
 *
 *
 *
 * 打开失败时没有句柄可查，一律不是本驱动（不再拿 0 句柄去查询
 * 类型查询失败时 type 的内容不可信，退回只按 magic 判：kmtprobe 的
 * excluded-indirect 同口径。
 * 类型值非 0 且 RenderSupported=0 的本驱动适配器是显示适配器一侧，不交给
 * PanVK；类型值清零时位域不可读，按原有的 magic 规则认。
 */
enum pan_wddm_kmod_adapter_kind
pan_wddm_kmod_adapter_verdict(NTSTATUS open_nt, NTSTATUS type_nt,
                              const D3DKMT_ADAPTERTYPE *type, NTSTATUS priv_nt,
                              uint32_t reply_magic);

/* Vulkan 与 OpenGL 只接渲染侧：显示适配器一侧、间接显示、别人的适配器都不交 */
static inline bool
pan_wddm_kmod_adapter_for_vulkan(enum pan_wddm_kmod_adapter_kind kind)
{
   return kind == PAN_WDDM_ADAPTER_OURS;
}

/* 多平面叠加要问的显示适配器（pan_wddm_kmod_find_display_adapter 的取法）本驱动
 * 渲染侧或显示适配器一侧，且带显示源。间接显示设备与别家的适配器不取。 */
static inline bool
pan_wddm_kmod_adapter_for_display(enum pan_wddm_kmod_adapter_kind kind,
                                  unsigned num_sources)
{
   return (kind == PAN_WDDM_ADAPTER_OURS ||
           kind == PAN_WDDM_ADAPTER_OURS_DISPLAY) &&
          num_sources > 0;
}

/* 清零的枚举项（hAdapter 与 LUID 都是 0）不是适配器：不打开、不查询 */
static inline bool
pan_wddm_kmod_adapter_slot_usable(D3DKMT_HANDLE h_adapter, uint64_t luid)
{
   return h_adapter != 0 && luid != 0;
}

/* struct pan_wddm_kmod_bo 的大小：建 BO 时向主机分配器要的字节数，也是
 * 主机内存不足的原因里写出的对象大小。结构只在 pan_wddm_kmod.c 里定义，单测
 * 经这个函数取值核对原因里的数。 */
size_t
pan_wddm_kmod_bo_object_size(void);


/* ========================================================================
 * 以下定义/声明从 pan_wddm_kmod.c 移入，供拆分后的各模块共用（原样搬移；
 * 跨文件入口统一带 pan_wddm_ 内部前缀）。
 * ======================================================================== */

/* rk3588gpu-win ， 改判方向 A（①）退路区间 [1 GiB, 4 GiB)。
 *  旧值 [0x10000, 1 GiB) 压在 KMD 预留区 [2 MiB, 258 MiB)（/，
 * AllowUserModeMapping=0）上，且与 VidMm 缺省用户映射区 [0x10000, 1 GiB)
 * （/）重叠；[1 GiB, 4 GiB) 两边都避开。
 * 这一段只在退路里用：4 GiB 以上的整窗预留失败、或那一窗里
 * 第一次显式映射失败之后，本进程逐字回到这里的预留与切分
 * （wddm_vm_share_join 的退路分支） */
#define PAN_WDDM_USER_VA_START   0x40000000ull
#define PAN_WDDM_USER_VA_END     0x100000000ull

/* rk3588gpu-win：每个逻辑设备的 VA 堆放进一个 4 GiB 对齐、位于
 * 4 GiB 以上的整窗。从 [4 GiB, 8 GiB)取第一个能向 VidMm 预留的窗（选址次序
 * 见 wddm_va_share_probe_window）。
 * 由头：单个设备的堆只有 2.5 GiB，llama-completion（上下文 1024）在生成开始时
 * 线程栈池要 0x980000 而堆里最大空洞只剩 0x400000
 *
 * 上游 PanVK 的堆本来就是一个 4 GiB 窗口（下界 32 MiB 不用），这里按同样大小
 * 切：单个设备的堆从 2560 MiB 变成 4288 MiB，第二个设备也是整窗，不再从余量里
 * 切；一个堆整段落在同一个 4 GiB 窗口里，v10"WLS 区间不跨 4 GiB 边界"这一条
 * （pan_desc.c 的断言）自然满足，编译器一侧不用改 */
#define PAN_WDDM_VA_WINDOW_SIZE   (4ull * 1024 * 1024 * 1024)
#define PAN_WDDM_VA_WINDOW_BASE   PAN_WDDM_VA_WINDOW_SIZE

/* 整窗必须全部落在 GPU 地址的前 512 GiB（GPU 页表根表的第 0 项）里。原因在
 * GPU 内核驱动：每个进程的预留区 [2 MiB, 258 MiB) 也在根表第 0 项之下，前
 * 512 GiB 里一个用户映射都不剩时 VidMm 把这一项写成无效，预留区随之不可达、
 * 本进程的组不能绑槽（rk3588gpu-win/docs/kmd/memory/page-tables/design.md"静默释放与 KMD
 * level-1 接回"）。逻辑设备的映射都在自己的整窗里，窗在前 512 GiB 之内，
 * 进程只要还有映射，根表第 0 项就一直有效。按这条约束最多能放
 * (512 GiB - 4 GiB) / 4 GiB = 127 个窗；GPU 的 VA 是 48 位，不构成更紧的限制 */
#define PAN_WDDM_VA_WINDOW_LIMIT  (512ull * 1024 * 1024 * 1024)

/* 每个地址池最多同时持有几个整窗：64 个。上限只决定 pan_wddm_va_share 里两张
 * 整窗表的长度（每窗 12 字节），本身不占地址也不占页表。表项记的是实际预留到
 * 起点由 wddm_va_share_probe_window 在 [4 GiB, 512 GiB) 的
 * PAN_WDDM_VA_WINDOW_SLOTS 个 4 GiB 对齐的位置里选，同一进程里别的驱动或别的
 * 地址池占住的位置被跳过，所以第 N 项不一定是第 N 窗。上限要明显大于一个
 * 进程同时用到的逻辑设备数：一致性测试在一个进程里同时建 9 个（缺省设备加
 * 8 个线程各一个）。
 * 用尽时建 VM 失败并写一行原因 */
#define PAN_WDDM_VA_WINDOW_MAX    64u

/* rk3588gpu-win：单个 VM 除首窗之外最多再持有几个按需增配的 4 GiB 数据窗
 * （pan_wddm_vm_add_va_window）。上限受共享窗口表 PAN_WDDM_VA_WINDOW_MAX（64）
 * 约束，这里只防单个 VM 的定长窗口数组无界；PanVK 的 data_heap 自己封顶在
 * 4 个窗内，这个值只决定 VM 结构里数组的长度。 */
#define PAN_WDDM_VA_DATA_WINDOW_MAX 16u

/* 每窗的下界 32 MiB 留出来不用，与 PanVK 的 PANVK_VA_RESERVE_BOTTOM 相同
 * （panvk_vX_device.c 的 PANVK_VA_RESERVE_BOTTOM） */
#define PAN_WDDM_VA_WINDOW_BOTTOM (32ull * 1024 * 1024)
#define PAN_WDDM_VA_WINDOW_HEAP \
   (PAN_WDDM_VA_WINDOW_SIZE - PAN_WDDM_VA_WINDOW_BOTTOM)

/* rk3588gpu-win：进程级共用预留里分给单个 VM 的子区间下限（32 MiB）。
 * 取 32 MiB 是因为 PanVK 自己就在堆底留这么多不许用
 * （panvk_vX_device.c 的 PANVK_VA_RESERVE_BOTTOM），小于它的堆没有意义 */
#define PAN_WDDM_VA_GRANT_MIN   (32ull * 1024 * 1024)

/* rk3588gpu-win：退路里第一个 VM 分到的子区间大小（2.5 GiB）。开发板
 * llama.cpp（qwen2.5 1.5B Q4_0）在"取一半"切出的 1.5 GiB 堆上耗尽：llama-bench
 * 已用 0x579F1AC0 后还要 0x9800000 的共用 TLS，Ollama 已用 0x5B378EC0 后还要
 * 0x4C0000，两者差一点没分上
 * 2.5 GiB 覆盖两者
 * （约 1.43 GiB）并留 1 GiB 余量。正常运行走 4 GiB 以上的
 * 整窗，这个定值只在退路里用 */
#define PAN_WDDM_VA_GRANT_FIRST   (2560ull * 1024 * 1024)

/* 退路里放回的子区间条数上限。每段不小于 PAN_WDDM_VA_GRANT_MIN，3 GiB 里不
 * 相邻的空闲段最多 48 个，64 用不满（防御值） */
#define PAN_WDDM_VA_FREE_MAX   64

/* 4 KiB：KMD 按 4 KiB 取整分配/页（wddm.h，RKG_ALLOC_PRIV2.Size 注） */
#define PAN_WDDM_PAGESIZE   4096ull

/* 预留起点的对齐：开发板显式 BaseAddress 要 64 KiB 对齐才接受
 * 平铺资源的段按
 * 这个粒度向上取整，每段只属一块 BO。 */
#define PAN_WDDM_RESV_ALIGN 0x10000ull
/* rk3588gpu-win：BO 背后的 WDDM 分配归谁（bo_free 的销毁口径）。
 * 分配句柄有三个来源：kmod 自建、前端 pfnAllocateCb 建（创建方）、运行时
 * OpenResource 代开（打开方）——最后一个的销毁权不在本 UMD。 */
enum pan_wddm_bo_origin {
   /* wddm_bo_alloc 自己 create_allocation2 建的：bo_free = Unlock2 +
    * Deallocate2 按句柄表 */
   PAN_WDDM_BO_CREATED = 0,

   /* 自有导入（创建方：前端 pfnAllocateCb 建的分配再经 from_handle 进来）
    * bo_free = Unlock2 + Deallocate2 按资源（h_rt_resource，见下） */
   PAN_WDDM_BO_IMPORTED_OWNED,

   /* 借来导入（打开方：OpenResource 时运行时代开、pOpenAllocationInfo2 给的
    * 句柄）bo_free = 只 Unlock2，不销毁分配、也不显式 Free GPU VA——分配的
    * 生命周期归运行时 / 创建方；本进程这次打开的句柄由前端关（D3D12 前端在放掉
    * 内存对象之后按 hRTHeap 调 pfnDeallocateCb）。VA 的回收见 wddm_bo_free
    * 借来分支注 */
   PAN_WDDM_BO_IMPORTED_BORROWED,

   /* rk3588gpu-win：按 NT 句柄自己打开得到（OpenResourceFromNtHandle）。与
    * 借来档的区别只有收尾：bo_free = Unlock2 + 关本进程这次的打开句柄
    * （DestroyAllocation2 带 hResource、句柄表为空）。底层分配仍归创建方，
    * 一个字节都不动；关句柄之后 dxgkrnl 对本进程的这次打开发 CloseAllocation
    * */
   PAN_WDDM_BO_IMPORTED_OPENED,

   /* 建时带 CreateResource | CreateShared[| NtSecuritySharing] 的可共享分配
    * （pan_wddm_kmod_bo_alloc_shared 建）bo_free = Unlock2 + Deallocate2 按
    * 资源（h_kmt_resource 是建时内核回的 32 位资源句柄），内核一并回收分配、
    * GPU 地址与这份共享。与上面的三种导入无关。 */
   PAN_WDDM_BO_CREATED_SHARED,
};

struct pan_wddm_kmod_bo {
   struct pan_kmod_bo base;

   /* kmod 已取过驻留引用（首次 MAP 时做，一次就够；WDDM 分配缺省不驻留，
    * kmtsmoke k）。带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 的 BO 驻留归运行时，
    * kmod 不取引用，本位恒假（wddm_bo_first_map_resident）。 */
   bool resident;

   /* Lock2 的整 BO CPU 映射（bo_mmap 缓存：PanVK 反复 mmap/munmap 同一 BO 时
    * 返回同一指针；Unlock2 在 bo_free 与让出时做。panvk 侧的 os_munmap 对该指针是空操作，
    * 映射随 allocation 销毁一起回收，残点归  清） */
   void *cpu_map;

   /* rk3588gpu-win：已让出给 VidMm（内容可能已被丢弃）。让出时先丢上面那层
    * Lock2 映射再调传输层；收回前这块 BO 不允许进提交（提交被拒并写原因），
    * 也不允许直接 mmap（wddm_bo_mmap 先收回）。 */
   bool offered;

   /* 映射锁：CPU 映射（wddm_bo_mmap）、丢映射、让出、收回与只改状态的两个标记
    * 入口在这把锁里整段执行，cpu_map 与 offered 只在锁内改。没有它时，让出线程
    * Unlock2 之后、清空 cpu_map 之前，映射线程会拿到已经解除的指针；两个线程也
    * 会一个丢映射、一个重新 Lock2，让出时分配仍带着映射。锁内调用的 Lock2、
    * Unlock2、让出与收回都不等 GPU（理由见 wddm_bo_mmap 前的注释）。锁次序：
    * 本锁在驻留管理的状态锁之外（让出与收回在锁内调
    * wddm_resid_note_not_resident），在 VM 同步锁之内；锁内不取 VM 同步锁与
    * ops_lock。提交路径与 BO 缓存取出时对 offered 的读不加锁，只作预判。 */
   simple_mtx_t map_lock;

   /* 这块分配计进了设备的 live_bo_bytes / live_bo_count（bo_alloc 建的），
    * bo_free 时减掉。导入的分配不计。 */
   bool counted;

   /* 可显示分配（翻页模型交换链的后备缓冲与主表面）前端建资源时按
    * MISC_DISPLAYABLE_SURFACE 标（pan_wddm_kmod_bo_set_displayable），写它的提交
    * 把分配句柄填进 WrittenPrimaries（pan_wddm_kmod_group_submit_primaries）。
    * 建资源时写一次，资源交给应用之前已写好，之后只读，不加锁。 */
   bool displayable;

   /* rk3588gpu-win：最后一次 MAP 进哪个 VM。收回的分页 fence 并进它的
    * paging_pending（分页队列每 VM 一个，wddm_vm_create），所以收回要知道 VM。
    * exclusive_vm 有值时优先用它；没有（共享 / 导入的 BO）靠这个记下的。 */
   struct pan_kmod_vm *vm;

   /* rk3588gpu-win：分配归属（pan_wddm_kmod_bo_import 定、bo_free 消费；
    * CREATED = 0，bo_alloc 的 zalloc 路径天然落到它） */
   enum pan_wddm_bo_origin origin;

   /* 自有导入的运行时资源句柄（hRTResource，指针宽），Deallocate2 按资源销毁
    * 时用； 的打开档存本进程开出来的 D3DKMT 资源句柄（32 位，
    * DestroyAllocation2 按它关）。CREATED / 借来恒 NULL。自有导入时读写都在
    * wdev->rt_lock 下（轮换、忘掉句柄与最后一次放可能在不同线程）。 */
   void *h_rt_resource;
   /* 自有导入且 h_rt_resource 非空时挂在 wdev->rt_bos 上（rt_lock 保护） */
   struct list_head rt_link;
   bool rt_linked;

   /* 这块分配上"自有导入"与"打开来的导入"各有几次引用（pan_wddm_bo.c 的
    * bo_import_wddm_locked 每次导入都调 pan_wddm_kmod_bo_note_import 记一次）。
    * 两侧都非 0 = 本进程打开自己建的分配：创建方销毁时不能再拿它的
    * hRTResource 发 Deallocate2（运行时随即回收那个句柄）：归属要交还，最后一次
    * 放只 Unlock2（见 pan_wddm_kmod_dev_forget_rt_resource）。rt_lock 保护。 */
   unsigned own_imports;
   unsigned open_imports;

   /* rk3588gpu-win：按 NT 句柄打开带键控互斥的资源时，Open 另外回两个本进程
    * 句柄（键控互斥、同步对象）。两者归这次打开所有，bo_free 时逐个关掉。
    * 不带键控互斥的资源（WSI 的交换链纹理）两者恒 0 */
   D3DKMT_HANDLE h_keyed_mutex;
   D3DKMT_HANDLE h_sync_object;
   /* 按全局句柄打开、资源带键控互斥而没有打开它时的原因（enum
    * pan_wddm_keyed_mutex_skip）两个句柄非 0 时恒为 NONE */
   uint32_t keyed_mutex_skip;

   /* 可共享分配（建时带 CreateResource | CreateShared）的内核资源句柄（32 位）。
    * 最后一次放按它销毁整个资源。shared_nt 记建时有没有带 NtSecuritySharing：
    * 带了只能导出 NT 句柄，没带只能取全局句柄，两者互斥。其余归属的两项恒 0
    * 与假。 */
   D3DKMT_HANDLE h_kmt_resource;
   bool shared_nt;

   /* 只有 GPU 地址的分配（PAN_KMOD_BO_FLAG_GPU_VA_ONLY）独占的预留段。
    * va_reserve_size 非 0 时，wddm_bo_free 在销毁分配之后按起点整段 Free；
    * 一段只属一块 BO，不跨资源。普通 BO 两个字段恒 0。 */
   uint64_t va_reserve_start;
   uint64_t va_reserve_size;

   /* rk3588gpu-win：分配日志（ETW，provider Microsoft-Windows-D3DUmdLogging）。
    * umdetw 是登记表里的一条记录（负载的六个字段就是它），生命周期跟着本 BO；
    * 下面三个是算负载时用的状态，与记录一起改、一起读（都在登记表的锁或本 BO
    * 单线程上下文里）
    *   h_d3d         属主：D3D 资源句柄（CreateResource 的 hResource），0 = 内部分配
    *   usage         PAN_UMDETW_USAGE_*，只有重命名出来的实例置 Renamed
    *   label_semantic 最近一次标签对应的内部用途（属主清 0 之后回到它）
    * Linux 来宾没有 ETW，记录与状态都不占 BO 的空间。 */
#ifdef _WIN32
   struct pan_wddm_umdetw_rec umdetw;
   uint64_t h_d3d;
   uint32_t usage;
   uint32_t label_semantic;
#endif

   /* 这块 BO 在"导入共享分配的驻留管理"里的记录（只有导入的
    * 共享分配受管；本进程自建的 BO 不注册，resid.linked 恒假）。 */
   struct pan_wddm_resid_entry resid;
};
struct pan_wddm_kmod_vm {
   struct pan_kmod_vm base;

   /* Map/MakeResident 的同步对象（CreatePagingQueue 出参，kmtsmoke k）。
    * WDDM 的 VA 空间每进程一张（dxgkrnl 隐式建，  #12），pan_kmod_vm
    * 退化为"分页队列 + fence 簿记"，handle 恒 0 */
   D3DKMT_HANDLE hPagingQueue;
   D3DKMT_HANDLE hQueueSync;
   volatile UINT64 *fence_cpu;

   /* rk3588gpu-win：本 VM 分页 fence 的最大待同步点。vm_bind 的 Map/MakeResident
    * 出参 PagingFenceValue 取 max 单调记入（cmpxchg，无锁——bind 可能多线程进），
    * 不再 CPU 等；提交前由 gallium / PanVK 的 GPU 侧等待消费（查询接口
    * pan_wddm_kmod_vm_paging_point）。分页 fence 与分页队列一样是每 VM 一个
    * （wddm_vm_create 建队列时拿到），点值记在 VM 上口径正好——跨 VM 无意义、
    * 也不用设备级锁。0 = 从未有待同步的分页 */
   uint64_t paging_pending;

   /* rk3588gpu-win：VM 时间线（定 1：一个 D3D 设备一个 pan_screen、一个 VM 一个 fence
    * 时间线）= 懒建的 monitored fence（原语）+ 点值 UMD 记账（unlock 记回） */
   struct {
      struct pan_wddm_fence fence;   /* handle 0 = 还没建 */
      uint64_t last_point;
      simple_mtx_t lock;
   } sync;

   /* 自管 VA 区间的预留（只有不带 AUTO_VA 的 VM，即 PanVK 的逻辑设备）。
    * rk3588gpu-win：同一进程、同一适配器上的所有 VM 共用一份记账
    * （pan_wddm_va_share）。每个 VM 分到一个 4 GiB 对齐、位于
    * 4 GiB 以上的整窗（window 是窗口下标加一，0 = 不在窗口里），start/size 是
    * 本 VM 拿到的堆区间 [窗起点 + 32 MiB, 窗起点 + 4 GiB)。退路生效时它是一个
    * 子区间，与  相同。share = NULL 表示不参与（预留失败退回不
    * 预留、或传输没有预留入口），那时 start/size 无效。share、window、start、
    * size 建后不变 */
   struct {
      struct pan_wddm_va_share *share;
      uint32_t window;         /* 窗口下标 + 1；0 = 不在窗口里 */
      uint64_t start;          /* 本 VM 分到的堆区间 */
      uint64_t size;
      uint32_t unmap_logged;   /* 预留区里第一次解除映射时写一行 info */
      /* 按需增配的数据窗（pan_wddm_vm_add_va_window）：每个都是本 VM 向 VidMm
       * 预留的 4 GiB 对齐整窗，起点记在这里、在共用池的窗口表里也占一个表项
       * （window_start/window_owner，归本 VM 独占）。n_data_windows 用原子读，
       * 写数组项在改计数之前。VM 销毁时逐个 Free 并归还表项（不泄漏槽位） */
      uint64_t data_windows[PAN_WDDM_VA_DATA_WINDOW_MAX];
      uint32_t n_data_windows;
   } resv;
};

/* 预留的三种状态（进程级，见 pan_wddm_va_share.state）。UNPROVEN：已预留、
 * 还没有映射成功过。往大预留里映射一段，驱动包  在开发板已验过
 *
 * 第一次就失败时放掉预留、
 * 退回不预留的做法这条退路留着，防别的 VidMm 版本不接受。放掉的前提是这份
 * 预留没有别的 VM 在用 */
enum pan_wddm_vm_resv_state {
   PAN_WDDM_VM_RESV_NONE = 0,
   PAN_WDDM_VM_RESV_UNPROVEN,
   PAN_WDDM_VM_RESV_ACTIVE,
};

/* rk3588gpu-win：同一进程在同一适配器（LUID）上的 GPU VA 记账，每份管一整段
 * 地址。第一个不带 AUTO_VA 的 VM 建立时创建，后来的 VM 并进同一份，最后一个
 * VM 销毁时销毁。同一进程的多个 PanVK 逻辑设备本来各自把同一段整段预留，第二个
 * 预留必失败、两个设备的显式地址映射互相覆盖（zink 建的设备与程序自建的
 * 设备同进程时就是这么撞的）
 *
 *
 * 两种模式：
 *   整窗：每个 VM 取一个 4 GiB 对齐、位于 4 GiB 以上的整窗，从 [4 GiB, 8 GiB)
 * 取第一个能预留的窗（同进程里别的驱动或别的池已占的窗由 VidMm 回
 *      "区间不空闲"，跳过）一个窗整段向 VidMm 预留一次
 *      （NO_ACCESS），设备销毁时窗口放回池里给下一个设备复用，最后一个设备销毁
 *      时逐个放掉。窗口互不重叠，单个设备的堆因此互不重叠。
 *   退路（legacy）4 GiB 以上的预留失败、或整窗里第一次显式映射失败之后，
 *      本进程逐字回到  的做法——整段预留 [1 GiB, 4 GiB)，第一个
 *      VM 按定值 PAN_WDDM_VA_GRANT_FIRST（2.5 GiB）分，之后的 VM 从未分量里取
 *      一半、越来越少；VM 销毁时子区间放回 free_grants（相邻合并，与余量相邻时
 *      并回余量），新 VM 先用放回的整段里最大的一块，再用余量；每段不小于
 *      PAN_WDDM_VA_GRANT_MIN，余量的一半小于它时整段给出去；分尽时建 VM 失败
 *      ——比"照建但地址必撞"诚实。退路每个进程只走一次。
 *
 * state 是"当前这段预留还没验证过"的意思，两种模式共用：UNPROVEN 时第一次显式
 * 映射在锁里做，成功置 ACTIVE，失败且没有别的 VM 在用（vm_count == 1）时放掉
 * 那段预留、按原参数重试一次并置 NONE（之后不再预留）。放掉整窗时顺带把
 * legacy 置位：本进程之后改用退路。
 *
 * 锁次序：va_shares_lock → share->lock；持 share->lock 期间不拿 va_shares_lock
 * （第一次映射失败、放掉预留后的摘链在 share->lock 之外做）。最后一个 VM
 * 销毁时两把锁按这个次序都拿着：引用归零与摘链之间不放锁，建 VM 的一侧在
 * 链表里查不到一份正在释放的池。state 用原子读写，热路径不加锁
 */
struct pan_wddm_va_share {
   struct pan_wddm_va_share *next;   /* 链表 va_shares，va_shares_lock 保护 */
   uint64_t key;                     /* 适配器的记账键：LUID 非 0 用 LUID，为 0
                                      * 时用运行时适配器句柄；不同键各一份 */
   uint32_t vm_count;                /* 引用本池的 VM 数 */
   uint32_t joined_total;            /* 建立以来加入过的 VM 总数（日志里的第几个） */
   uint32_t state;                   /* enum pan_wddm_vm_resv_state */
   bool unlinked;                    /* 已从链表摘除（预留放掉后 / 引用归零） */
   bool exhausted_logged;            /* "没有窗口可分"只写第一次 */
   bool fallback_exhausted_logged;   /* 退路"整段没有区间可分"只写第一次 */

   /* 整窗模式：window_start[i] 非 0 表示表项 i 已向 VidMm 预留，值是实际预留到
    * 起点（别的驱动占了低处的窗时不等于 4 GiB + i × 4 GiB）。window_owner[i]
    * 的语义按窗种类分：首窗（VM 建时分到的显式堆窗）记引用它的 VM 数，降到 0
    * 表示已放回池里等下一个设备复用；按需增配的数据窗（pan_wddm_vm_add_va_window）
    * 归单个 VM 独占，owner 恒 1，VM 销毁时立即整窗 Free 并把 window_start[i] 与
    * owner[i] 清 0，空槽由后续新窗复用。n_windows 是预留过的窗口个数，新窗优先
    * 复用空槽，没有空槽才从这一下标往后开 */
   uint32_t n_windows;
   uint64_t window_start[PAN_WDDM_VA_WINDOW_MAX];
   uint32_t window_owner[PAN_WDDM_VA_WINDOW_MAX];

   /* 退路模式：整段预留与切分（原样） */
   uint64_t start, size;             /* 整段预留 */
   uint64_t rem_start;               /* 还没分出去的余量 [rem_start, start + size) */
   struct {
      uint64_t start, size;          /* VM 销毁时放回的子区间 */
   } free_grants[PAN_WDDM_VA_FREE_MAX];
   uint32_t free_n;
   simple_mtx_t lock;                /* 本结构除 state 原子读外的全部 */
};
static inline struct pan_wddm_kmod_bo *
to_wddm_bo(const struct pan_kmod_bo *bo)
{
   return container_of(bo, struct pan_wddm_kmod_bo, base);
}

static inline struct pan_wddm_kmod_vm *
to_wddm_vm(const struct pan_kmod_vm *vm)
{
   return container_of(vm, struct pan_wddm_kmod_vm, base);
}
static inline uint64_t
luid_to_u64(const LUID *luid)
{
   /* LUID {DWORD LowPart; LONG HighPart} 的 8 字节内存序 == 小端 u64。
    * VkPhysicalDeviceIDProperties.deviceLUID 的 8 字节就是这个内存序（dzn 同款拷法） */
   uint64_t v;
   STATIC_ASSERT(sizeof(v) == sizeof(*luid));
   memcpy(&v, luid, sizeof(v));
   return v;
}

static inline void
u64_to_luid(uint64_t v, LUID *luid)
{
   memcpy(luid, &v, sizeof(*luid));
}

/* 第一次遇到该原因返回 true（调用方写全文），之后只计数 */
static inline bool
pan_wddm_log_now(unsigned *counter)
{
   return ++(*counter) == 1;
}

/* Map / MakeResident / Reclaim 的返回码是否算已受理（0 或 STATUS_PENDING） */
static inline bool
pan_wddm_nt_ok(NTSTATUS nt)
{
   return nt == 0 || nt == PAN_WDDM_NT_PENDING;
}

/* 让出阈值：环境变量 PAN_WDDM_OFFER_MIN_BYTES，缺省 1 MiB */
#define PAN_WDDM_OFFER_MIN_BYTES_DEFAULT (1024ull * 1024ull)
#define PAN_WDDM_OFFER_MIN_BYTES_ENV     "PAN_WDDM_OFFER_MIN_BYTES"

/* 每种事件写几条日志。dwm 每天上千次让出与收回，全写会淹掉别的行 */
#define PAN_WDDM_OFFER_LOG_FIRST 8

/* 让出与收回计数（pan_wddm_offer.c 定义；读时只做快照/累加） */
extern struct pan_wddm_kmod_offer_stats pan_wddm_offer_stats;

/* 一次识别用的全部输入与结论：结论由上面的判定函数给，输入留着给逐适配器日志 */
struct pan_wddm_adapter_probe {
   NTSTATUS open_nt;   /* 0 = 句柄可用；非 0 = 枚举项打不开 */
   NTSTATUS type_nt;
   D3DKMT_ADAPTERTYPE type;
   NTSTATUS priv_nt;
   uint32_t reply_magic;
   enum pan_wddm_kmod_adapter_kind kind;
};

/* ---- 拆分后各模块之间共享的内部入口 ---- */

/* pan_wddm_diag.c */
void pan_wddm_coh_diag_init(void);
void pan_wddm_coh_diag_log_zeroed_total(void);
void pan_wddm_coh_diag_note_zeroed(const struct pan_wddm_kmod_dev *wdev,
                                   uint32_t handle, uint64_t size,
                                   uint32_t bo_flags, bool zeroed);
bool pan_wddm_coh_diag_zeroed_enabled(void);
uint32_t pan_wddm_semantic_from_label(const char *label);
void pan_wddm_bo_report(struct pan_wddm_kmod_bo *wbo);
void pan_wddm_bo_map(struct pan_wddm_kmod_bo *wbo);
void pan_wddm_bo_make_evictable(struct pan_kmod_bo *bo);
bool pan_wddm_bo_make_unevictable(struct pan_kmod_bo *bo);
uint64_t pan_wddm_map_driver_protection(uint32_t bo_flags);
NTSTATUS pan_wddm_bo_first_map_resident(struct pan_wddm_kmod_dev *wdev,
                                        struct pan_wddm_kmod_vm *wvm,
                                        struct pan_kmod_bo *bo,
                                        UINT64 *out_fence,
                                        UINT64 *out_bytes_to_trim);
int pan_wddm_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
                     struct pan_kmod_vm_op *ops, uint32_t op_count);

/* pan_wddm_bo.c */
struct pan_kmod_bo *pan_wddm_bo_alloc(struct pan_kmod_dev *dev,
                                      struct pan_kmod_vm *exclusive_vm,
                                      uint64_t size, uint32_t flags,
                                      struct pan_kmod_alloc_failure *why);
void pan_wddm_bo_free(struct pan_kmod_bo *bo);
bool pan_wddm_bo_wait(struct pan_kmod_bo *bo, int64_t timeout_ns,
                      bool for_read_only_access);
void pan_wddm_bo_set_label(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                           const char *label);
off_t pan_wddm_bo_get_mmap_offset(struct pan_kmod_bo *bo);
void *pan_wddm_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size,
                       int prot, int flags, void *host_addr);
int pan_wddm_flush_bo_map_syncs(struct pan_kmod_dev *dev);
void pan_wddm_bo_drop_cpu_map_locked(struct pan_wddm_kmod_bo *wbo);
void pan_wddm_resid_note_not_resident(struct pan_wddm_kmod_bo *wbo);

/* pan_wddm_vm.c */
bool pan_wddm_va_share_uses_legacy(uint64_t key);
uint64_t pan_wddm_va_share_key(const struct pan_wddm_kmod_dev *wdev);
NTSTATUS pan_wddm_free_va(struct pan_wddm_kmod_dev *wdev, uint64_t base,
                          uint64_t size);
NTSTATUS pan_wddm_vm_map(struct pan_wddm_kmod_dev *wdev,
                         struct pan_wddm_kmod_vm *wvm,
                         D3DDDI_MAPGPUVIRTUALADDRESS *m, bool auto_va);
bool pan_wddm_vm_resv_covers(const struct pan_wddm_kmod_vm *wvm, uint64_t va,
                             uint64_t size);
NTSTATUS pan_wddm_vm_resv_unmap(struct pan_wddm_kmod_dev *wdev,
                                struct pan_wddm_kmod_vm *wvm,
                                uint64_t va, uint64_t size, UINT64 *fence);
int pan_wddm_vm_add_va_window(struct pan_kmod_vm *vm, uint64_t *out_start,
                              uint64_t *out_size);
int pan_wddm_vm_add_va_window_at(struct pan_kmod_vm *vm, uint64_t window_start,
                                 uint64_t *out_size);
bool pan_wddm_dev_can_add_va_windows(struct pan_kmod_dev *dev);
struct pan_kmod_vm *pan_wddm_vm_create(struct pan_kmod_dev *dev,
                                       uint32_t flags, uint64_t va_start,
                                       uint64_t va_range);
void pan_wddm_vm_destroy(struct pan_kmod_vm *vm);
void pan_wddm_vm_record_paging_fence(struct pan_wddm_kmod_vm *wvm, UINT64 value);

/* pan_wddm_offer.c */
enum pan_wddm_kmod_reclaim_result
pan_wddm_bo_reclaim_locked(struct pan_wddm_kmod_dev *wdev,
                           struct pan_wddm_kmod_bo *wbo);
void pan_wddm_offer_stats_log_total(void);

/* pan_wddm_tiled.c */
int pan_wddm_vm_update_va(struct pan_kmod_vm *vm,
                          const struct pan_kmod_va_update *update,
                          uint64_t *out_done_fence);
enum pan_kmod_vm_state pan_wddm_vm_query_state(struct pan_kmod_vm *vm);
uint64_t pan_wddm_query_timestamp(const struct pan_kmod_dev *dev);

/* pan_wddm_adapter.c */
void pan_wddm_adapter_probe(const struct pan_wddm_xport *xport,
                            NTSTATUS open_nt, D3DKMT_HANDLE hAdapter,
                            uint64_t luid, struct pan_wddm_adapter_probe *p);

/* pan_wddm_kmod_util.c */
void pan_wddm_log_host_alloc_failure(const char *what, size_t size);
bool pan_wddm_dev_query(struct pan_wddm_kmod_dev *wdev, uint32_t type,
                        void *out, uint32_t out_size);

#endif /* PAN_WDDM */
