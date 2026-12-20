/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：panvk 的原生 WDDM kmod 后端（rk3588gpu.sys / dxgkrnl，MCDM compute-only）。
 * pan_kmod_ops 19 个真实现，bo_import/export
 * 在 Windows 下 PanVK 已禁用或从未调用，不实现；bo_set_label 标签定分配日志的
 * 内部分配用途，make_(un)evictable 接 gallium 的 BO 缓存（PanVK 不调这两个钩子）panthor 私有导出
 * 里 get_flush_id 恒回 0（刷新号由内核驱动在收下提交时代取）、get_csif_props 从
 * 0xC00 CSIF_INFO 缓存给，vm_sync_* = VM 时间线（见下）BO 级的读写点
 * （attach/get_sync_point）不实现，op 表的 bo_wait 回失败（见 wddm_bo_wait）。
 * 本后端在 Windows 上是唯一的 kmod 后端（panthor/panfrost 的 DRM 后端不编，meson.build 同步），所以这些
 * 导出直接由本文件定义，panvk/gallium 调用点不用改。
 *
 * 传输层范本 = tools/kmtsmoke.c（开发板验证过的 D3DKMT 调用序列）
 *   OpenAdapterFromLuid + CreateDevice
 *   Escape 信封（共享头）                （EscSendCtx）
 *   0xC00 DEV_QUERY（INPLACE，输出区在偏移 48）
 *   CreateAllocation2 + RKG_ALLOC_PRIV2    （填法 k）
 *   MapGpuVirtualAddress                   （-MapAt 指定 VA k）
 *   MakeResident + 等分页 fence            （WaitFence k）
 *   Lock2/Unlock2                          （LockRw）
 *   拆除链（逆序 Free/Destroy）
 * 共享契约：driver/rk3588gpu_wddm.h（ABI 4）、driver/rk3588gpu_uapi.h（DEV_QUERY 四类 ）。
 *
 * rk3588gpu-win：D3DKMT 调用全部抽进传输表 struct pan_wddm_xport
 * （pan_wddm_xport.h），本文件不再直接调 D3DKMT*；唯一的传输实现是 KMT 传输
 * pan_wddm_xport_kmt（pan_wddm_xport_kmt.c，调用原样搬入）。结构填法、错误码、
 * 日志行、重试逻辑留在本文件逐字节不变。 的回调传输（D3DDDI_DEVICECALLBACKS）
 * 经 pan_wddm_kmod_dev_create_with_xport 接入，本文件与 submit.c 不用再改。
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

/* 共享契约头的魔数是四字符常量（'SKGR' 一类）。MSVC、clang-cl 与 gcc 三者取值相同：
 * 首字符放在最高字节，'SKGR' 就是 0x534B4752。Windows 档与 Linux 来宾档共用同一个
 * 契约头，来宾档的 gcc 还对这类常量报 -Wmultichar（meson 在来宾档压掉了），所以取值
 * 是否一致不能靠告警看出来，只能靠断言：本文件两档都编，三种编译器都核这一条。 */
_Static_assert(RKG_SUB_PRIV_MAGIC == 0x534B4752u, "'SKGR' multi-char value");
/* ---- Escape（信封 = 共享头 ；照 kmtsmoke EscSend ，Level 0 渲染级码） ----
 * 与 pan_wddm_kmod_submit.c 共用（原 submit_esc_send 是同形变体，本函数
 * 多了 hcontext 参数后两边合一，声明在 pan_wddm_kmod_priv.h）。D3DKMTEscape 走
 * xport->escape；D3DKMT_ESCAPE.hContext 由传输填（0xC0A 的组上下文是 uint64_t
 * 中立句柄，回调侧是指针宽 HANDLE，xport.h 文件头注）。 */
NTSTATUS
pan_wddm_kmod_esc_send(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext,
                       uint32_t code, uint32_t args_size, void *buf,
                       uint32_t total, int32_t *status)
{
   rkgpu_esc_hdr *h = buf;
   D3DKMT_ESCAPE e;
   NTSTATUS nt;

   h->magic = RKGPU_ESC_MAGIC;
   h->abi = RKGPU_WDDM_ABI_VERSION;
   h->total_size = total;
   h->args_size = args_size;
   h->status = 0;
   h->code = code;
   h->user_tag = 0;
   memset(&e, 0, sizeof(e));
   e.hAdapter = wdev->hAdapter;
   e.hDevice = wdev->hDevice;
   e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   e.pPrivateDriverData = buf;
   e.PrivateDriverDataSize = total;
   nt = PAN_WDDM_CALL(wdev, escape, &e, hcontext);
   *status = (nt == 0) ? h->status : 0;
   return nt;
}

/* Escape 0xC42：见 pan_wddm_kmod.h 的说明。信封与载荷都取自主仓库 driver/ 的
 * 契约头，本层不改布局，只填入参、转发、把四个出参交给调用方。 */
int
pan_wddm_present_duration_query(struct pan_kmod_dev *dev,
                                uint32_t vidpn_source_id,
                                uint32_t desired_present_duration,
                                uint32_t *out_closest_smaller,
                                uint32_t *out_closest_larger,
                                uint32_t *out_reason, uint32_t *out_status,
                                uint32_t *out_nt)
{
   struct pan_wddm_kmod_dev *wdev;
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET +
                      sizeof(RKG_PRESENT_DURATION_QUERY) + 7u) / 8u];
      rkgpu_esc_hdr hdr;
   } buf;
   RKG_PRESENT_DURATION_QUERY *q =
      (RKG_PRESENT_DURATION_QUERY *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   int32_t status = 0;
   NTSTATUS nt;

   if (out_closest_smaller != NULL)
      *out_closest_smaller = 0;
   if (out_closest_larger != NULL)
      *out_closest_larger = 0;
   if (out_reason != NULL)
      *out_reason = 0;
   if (out_status != NULL)
      *out_status = 0;
   if (out_nt != NULL)
      *out_nt = 0;

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops ||
       out_closest_smaller == NULL || out_closest_larger == NULL ||
       out_reason == NULL || out_status == NULL || out_nt == NULL)
      return -EINVAL;

   wdev = to_wddm_dev(dev);
   memset(&buf, 0, sizeof(buf));
   q->Version = RKG_PRESENT_DURATION_QUERY_VERSION;
   q->VidPnSourceId = vidpn_source_id;
   q->DesiredPresentDuration = desired_present_duration;
   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_FN_PRESENT_DURATION_QUERY,
                               (uint32_t)sizeof(*q), &buf, (uint32_t)sizeof(buf),
                               &status);
   *out_status = (uint32_t)status;
   *out_nt = (uint32_t)nt;
   if (nt == PAN_WDDM_NT_DEVICE_REMOVED ||
       nt == PAN_WDDM_NT_GPU_EXCEPTION_ON_DEVICE)
      return -ENODEV;
   if (nt != 0 || status != 0)
      return -1;

   *out_closest_smaller = q->ClosestSmallerDuration;
   *out_closest_larger = q->ClosestLargerDuration;
   *out_reason = q->Reason;
   return 0;
}

#ifdef _WIN32
/* D3DKMTGetDeviceState 按名字从 gdi32.dll 取，不经导入库：libpankmod 链进 D3D
 * 用户态驱动时，静态引用会落到 d3d10umd 软件档的 D3DKMT 桩上（桩与系统导出同名，
 * 固定回 ACTIVE），读到的就不是系统一侧的状态。按名字取到的是系统的同一个入口，
 * 与 KMT 传输取 D3DKMTCloseAdapter / D3DKMTQueryAdapterInfo 的做法相同
 * （pan_wddm_xport_kmt.c 的 kmt_gdi32_proc）。指针取一次后缓存；并发初次取得的
 * 是同一个值。 */
static void *
wddm_gdi32_proc(void **cache, const char *name)
{
   void *fn = *(void *volatile *)cache;

   if (fn == NULL) {
      HMODULE gdi32 = GetModuleHandleA("gdi32.dll");

      if (gdi32 == NULL)
         gdi32 = LoadLibraryA("gdi32.dll");
      fn = gdi32 != NULL ? (void *)GetProcAddress(gdi32, name) : NULL;
      *(void *volatile *)cache = fn;
   }
   return fn;
}

/* 置错误态的那一次补读 D3DKMT 设备状态。按执行状态与页错误
 * 两类各查一次，读数接在原有那行之后写出（pan_wddm_devstate_log.h 拼行）执行
 * 状态是"系统把设备置到了哪一步"的读数（期望 ERROR_DMAPAGEFAULT），页错误类给
 * 出 flags、errorCode 与故障地址。导出缺失或查询失败写一行原因，不影响原有处置。
 * 只在第一次 0xC01E0200 时调用（note_nt 的 cmpxchg 之内），之后不再读。 */
static void
wddm_note_device_state_readout(struct pan_wddm_kmod_dev *wdev)
{
   static void *get_state_fn;
   PFND3DKMT_GETDEVICESTATE get_state;
   D3DKMT_GETDEVICESTATE exec;
   D3DKMT_GETDEVICESTATE pf;
   char line[PAN_WDDM_DEVSTATE_LINE_MAX];
   uint32_t pf_error_code;

   get_state = (PFND3DKMT_GETDEVICESTATE)wddm_gdi32_proc(
      &get_state_fn, "D3DKMTGetDeviceState");
   if (get_state == NULL) {
      mesa_loge("pan_wddm_kmod: D3DKMTGetDeviceState is not exported by "
                "gdi32.dll: no device state readout after the error state");
      return;
   }

   memset(&exec, 0, sizeof(exec));
   exec.hDevice = wdev->hDevice;
   exec.StateType = D3DKMT_DEVICESTATE_EXECUTION;
   const NTSTATUS exec_nt = get_state(&exec);

   memset(&pf, 0, sizeof(pf));
   pf.hDevice = wdev->hDevice;
   pf.StateType = D3DKMT_DEVICESTATE_PAGE_FAULT;
   const NTSTATUS pf_nt = get_state(&pf);

   /* DXGK_FAULT_ERROR_CODE 是两个 4 字节位域结构的联合，没有整数值成员：按原值
    * 读出（低 1 位 IsDeviceSpecific，低 31 位是通用码或设备私有码） */
   memcpy(&pf_error_code, &pf.PageFaultState.FaultErrorCode,
          sizeof(pf_error_code));

   pan_wddm_devstate_log_line(line, sizeof(line), (uint32_t)exec_nt,
                              (uint32_t)exec.ExecutionState, (uint32_t)pf_nt,
                              (uint32_t)pf.PageFaultState.PageFaultFlags,
                              pf_error_code, pf.PageFaultState.FaultedVirtualAddress);
   mesa_loge("pan_wddm_kmod: %s", line);
}
#endif /* _WIN32 */

/* 见 pan_wddm_kmod_priv.h */
NTSTATUS
pan_wddm_kmod_note_nt(struct pan_wddm_kmod_dev *wdev, NTSTATUS nt,
                      const char *what)
{
   if (nt == PAN_WDDM_NT_GPU_EXCEPTION_ON_DEVICE) {
      if (p_atomic_cmpxchg(&wdev->in_error, 0, 1) == 0) {
         wdev->in_error_at = what;
         mesa_loge("pan_wddm_kmod: %s returned "
                   "STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE (0x%08lX): the "
                   "system put this device in the error state, none of its "
                   "contexts runs again; device treated as lost (live "
                   "allocations made by this device: %d, %" PRId64 " bytes); "
                   "CPU waits on it stop with -ENODEV and later calls with "
                   "this code are not logged again",
                   what, (unsigned long)(uint32_t)nt,
                   (int)p_atomic_read(&wdev->live_bo_count),
                   (int64_t)p_atomic_read(&wdev->live_bo_bytes));
#ifdef _WIN32
         /* Linux 来宾档没有 D3DKMTGetDeviceState：读数只在 Windows 档补 */
         wddm_note_device_state_readout(wdev);
#endif
      }
      return nt;
   }

   if (nt != PAN_WDDM_NT_DEVICE_REMOVED)
      return nt;

   p_atomic_inc(&wdev->removed_calls);
   if (p_atomic_cmpxchg(&wdev->removed, 0, 1) == 0) {
      wdev->removed_at = what;
      mesa_loge("pan_wddm_kmod: %s returned STATUS_DEVICE_REMOVED (0x%08lX): "
                "device marked removed; CPU waits on it stop with -ENODEV and "
                "the next check point reports the device as lost",
                what, (unsigned long)(uint32_t)nt);
   }
   return nt;
}

/* 释放类调用各种类在日志里的名字，以及对象一栏的名字（地址或句柄）。 */
static const struct {
   const char *name;
   const char *object;
} wddm_release_kinds[PAN_WDDM_RELEASE_KIND_COUNT] = {
   [PAN_WDDM_RELEASE_UNMAP] = { "unmap", "GPU VA" },
   [PAN_WDDM_RELEASE_VA] = { "GPU VA release", "GPU VA" },
   [PAN_WDDM_RELEASE_ALLOCATION] = { "allocation destroy", "handle" },
   [PAN_WDDM_RELEASE_PAGING_QUEUE] = { "paging queue destroy", "handle" },
   [PAN_WDDM_RELEASE_CONTEXT] = { "context destroy", "handle" },
};

/* 见 pan_wddm_kmod_priv.h */
bool
pan_wddm_kmod_removed_release(struct pan_wddm_kmod_dev *wdev,
                              enum pan_wddm_release_kind kind, NTSTATUS nt,
                              uint64_t object, uint64_t size)
{
   if (!pan_wddm_kmod_nt_on_removed(wdev, nt))
      return false;

   if (p_atomic_inc_return(&wdev->removed_release_calls[kind]) == 1)
      mesa_logi("pan_wddm_kmod: device removed, %s treated as done (%s=0x%" PRIX64
                ", size=0x%" PRIX64 ", nt=0x%08lX): nothing is left to release "
                "on a removed device; later ones on this device are only "
                "counted", wddm_release_kinds[kind].name,
                wddm_release_kinds[kind].object, object, size,
                (unsigned long)(uint32_t)nt);
   return true;
}

/* 设备对上层来说是否已丢失：已移除，或系统已把它置成错误态。两种情形下它的
 * 上下文都不再执行，栅栏不再到点。 */
static inline bool
wddm_dev_lost(const struct pan_wddm_kmod_dev *wdev)
{
   return p_atomic_read(&wdev->removed) != 0 ||
          p_atomic_read(&wdev->in_error) != 0;
}

bool
pan_wddm_kmod_dev_is_removed(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return false;

   return wddm_dev_lost(to_wddm_dev(dev));
}

void
pan_wddm_kmod_dev_mem_usage(const struct pan_kmod_dev *dev,
                            struct pan_wddm_kmod_mem_usage *out)
{
   if (!out)
      return;

   memset(out, 0, sizeof(*out));
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return;

   const struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   const int64_t bytes = p_atomic_read(&wdev->live_bo_bytes);
   const int32_t count = p_atomic_read(&wdev->live_bo_count);

   out->bo_bytes = bytes > 0 ? (uint64_t)bytes : 0;
   out->bo_count = count > 0 ? (uint32_t)count : 0;
}

bool
pan_wddm_kmod_dev_probe_removed(struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return false;

   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);

   if (!wddm_dev_lost(wdev)) {
      /* 回什么都不看：VM 状态与信封 status 与这里无关，移除由 esc_send 记账 */
      uint64_t buf[(RKGPU_ESC_ARGS_OFFSET +
                    sizeof(struct rkgpu_panthor_vm_get_state) + 7) / 8];
      int32_t esc_status;

      memset(buf, 0, sizeof(buf));
      pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_VM_GET_STATE,
                             (uint32_t)sizeof(struct rkgpu_panthor_vm_get_state),
                             buf, (uint32_t)sizeof(buf), &esc_status);
   }
   return wddm_dev_lost(wdev);
}

/* 设备分配器（PanVK 传进来的是包着 VkAllocationCallbacks 的那一个）分不出
 * 对象时写一行日志。PanVK 的分配器在失败时把 errno 置成 -ENOMEM，建对象的
 * 调用方回到 PanVK 之后靠它返回 VK_ERROR_OUT_OF_HOST_MEMORY；写日志要调 C
 * 运行库的输出函数，标准错误不可写时它们会改 errno，所以写完恢复原值。 */
void
pan_wddm_log_host_alloc_failure(const char *what, size_t size)
{
   const int saved_errno = errno;

   mesa_loge("failed to allocate a %s object (%zu bytes from the device "
             "allocator)", what, size);
   errno = saved_errno;
}

/* DEV_QUERY 失败的日志按查询类型各自计数：每类第一次写全文，之后每 1024 次
 * 写一行累计次数。时间戳查询会被反复调用，失败持续时不能每次写一行。 */
static unsigned dev_query_fail_logs[4];

static const char *
wddm_dev_query_name(uint32_t type)
{
   switch (type) {
   case RKGPU_PANTHOR_DEV_QUERY_GPU_INFO:              return "GPU_INFO";
   case RKGPU_PANTHOR_DEV_QUERY_CSIF_INFO:             return "CSIF_INFO";
   case RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO:        return "TIMESTAMP_INFO";
   case RKGPU_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO: return "GROUP_PRIORITIES_INFO";
   default:                                            return "unknown";
   }
}

static void
wddm_dev_query_log_failure(const struct pan_wddm_kmod_dev *wdev, uint32_t type,
                           uint32_t out_size, NTSTATUS nt, int32_t st)
{
   const unsigned slot = MIN2(type, ARRAY_SIZE(dev_query_fail_logs) - 1);
   const unsigned n = p_atomic_inc_return(&dev_query_fail_logs[slot]);

   if (n == 1)
      mesa_loge("pan_wddm_kmod: Escape(PANTHOR_DEV_QUERY) type=%u (%s) failed: "
                "nt=0x%08lX, envelope status=0x%08lX (hAdapter=0x%x "
                "hDevice=0x%x size=%u); later failures of this type are only "
                "counted", (unsigned)type, wddm_dev_query_name(type),
                (unsigned long)nt, (unsigned long)(uint32_t)st,
                (unsigned)wdev->hAdapter, (unsigned)wdev->hDevice,
                (unsigned)out_size);
   else if ((n % 1024) == 0)
      mesa_loge("pan_wddm_kmod: Escape(PANTHOR_DEV_QUERY) type=%u (%s) failed "
                "again (nt=0x%08lX, envelope status=0x%08lX), total %u",
                (unsigned)type, wddm_dev_query_name(type), (unsigned long)nt,
                (unsigned long)(uint32_t)st, n);
}

/* 0xC00 PANTHOR_DEV_QUERY（INPLACE，  #1）参数结构 16 B 在偏移 32，
 * 输出区在偏移 48（>= 32 + args_size、8 对齐；uapi.h），照 kmtsmoke
 * QueryGpuInfo  的形状泛化到四类。返回 1 = 拿到；失败时写出查询类型、
 * nt 与信封里的 status */
bool
pan_wddm_dev_query(struct pan_wddm_kmod_dev *wdev, uint32_t type,
               void *out, uint32_t out_size)
{
   const uint32_t off = RKGPU_ESC_ARGS_OFFSET +
                        (uint32_t)sizeof(struct rkgpu_panthor_dev_query);
   const uint32_t total = ALIGN_POT(off + out_size, 8);
   uint8_t buf[256];
   struct rkgpu_panthor_dev_query q;
   int32_t st;
   NTSTATUS nt;

   if (total > sizeof(buf)) {
      mesa_loge("pan_wddm_kmod: PANTHOR_DEV_QUERY type=%u (%s) not sent: "
                "envelope %u bytes exceeds the %zu-byte buffer",
                (unsigned)type, wddm_dev_query_name(type), (unsigned)total,
                sizeof(buf));
      return false;
   }

   memset(buf, 0, sizeof(buf));
   memset(&q, 0, sizeof(q));
   q.type = type;
   q.size = out_size;
   q.pointer = off;
   memcpy(buf + RKGPU_ESC_ARGS_OFFSET, &q, sizeof(q));
   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_PANTHOR_DEV_QUERY,
                               (uint32_t)sizeof(q), buf, total, &st);
   if (nt != 0 || st != 0) {
      wddm_dev_query_log_failure(wdev, type, out_size, nt, st);
      return false;
   }

   memcpy(out, buf + off, out_size);
   return true;
}

/* allowed_mask 的位值 = 第 1 段 RKGPU_PANTHOR_GROUP_PRIORITY_*（同 panthor 的
 * drm_panthor_group_priority；照 panthor_kmod.c） */
static enum pan_kmod_group_allow_priority_flags
wddm_group_prio_to_kmod(uint8_t rkgpu_mask)
{
   uint32_t kmod_flags = 0;

   if (rkgpu_mask & BITFIELD_BIT(RKGPU_PANTHOR_GROUP_PRIORITY_REALTIME))
      kmod_flags |= PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME;
   if (rkgpu_mask & BITFIELD_BIT(RKGPU_PANTHOR_GROUP_PRIORITY_HIGH))
      kmod_flags |= PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH;
   if (rkgpu_mask & BITFIELD_BIT(RKGPU_PANTHOR_GROUP_PRIORITY_MEDIUM))
      kmod_flags |= PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
   if (rkgpu_mask & BITFIELD_BIT(RKGPU_PANTHOR_GROUP_PRIORITY_LOW))
      kmod_flags |= PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW;

   return (enum pan_kmod_group_allow_priority_flags)kmod_flags;
}

/* 定义在本文件靠后的日志限频小工具 */
static bool pan_wddm_log_now(unsigned *counter);

/* Escape 0xC40 VERSION：INPLACE 码，入出同一块 struct rkgpu_version（152 B，码表
 * 与 uapi.h 同源）。这里只要 caps 一项，用来定 supported_bo_flags（WB_MMAP 报不报）。
 * 查询失败时写出两个状态码，按没有这项能力处理（caps 0），不影响建设备：没有它只是
 * 不报 WB_MMAP，CPU 映射仍是写合并，与改动前相同。 */
static unsigned version_query_fail_logs;

static bool
wddm_dev_query_version(struct pan_wddm_kmod_dev *wdev, uint64_t *caps)
{
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET + sizeof(struct rkgpu_version) + 7u) / 8u];
      rkgpu_esc_hdr hdr;
   } buf;
   struct rkgpu_version *v =
      (struct rkgpu_version *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   int32_t status = 0;
   NTSTATUS nt;

   *caps = 0;
   memset(&buf, 0, sizeof(buf));
   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_VERSION,
                               (uint32_t)sizeof(*v), &buf, (uint32_t)sizeof(buf),
                               &status);
   if (nt != 0 || status != 0) {
      if (pan_wddm_log_now(&version_query_fail_logs))
         mesa_loge("pan_wddm_kmod: Escape(VERSION) failed: nt=0x%08lX, "
                   "envelope status=0x%08lX (hAdapter=0x%x hDevice=0x%x); the "
                   "kernel capabilities stay 0 and cached host mappings are "
                   "not reported (later failures are not logged)",
                   (unsigned long)nt, (unsigned long)(uint32_t)status,
                   (unsigned)wdev->hAdapter, (unsigned)wdev->hDevice);
      return false;
   }

   *caps = v->caps;
   return true;
}

/* ---- props：rkgpu_panthor_gpu_info → pan_kmod_dev_props（照 panthor_kmod.c；
 *      rkgpu_* 结构与 drm_panthor_* 同布局，uapi.h 有同族 static_assert） ---- */

static void
wddm_dev_query_props(struct pan_wddm_kmod_dev *wdev)
{
   struct pan_kmod_dev_props *props = &wdev->base.props;
   const struct rkgpu_panthor_gpu_info *gpu = &wdev->props.gpu;

   *props = (struct pan_kmod_dev_props){
      .gpu_id = gpu->gpu_id,
      .gpu_variant = gpu->core_features & 0xff,
      .shader_present = gpu->shader_present,
      .tiler_features = gpu->tiler_features,
      .mem_features = gpu->mem_features,
      .mmu_features = gpu->mmu_features,

      /* AFBC 寄存器在 v10+ 不存在（同 panthor_kmod.c） */
      .afbc_features = 0,

      /* rk3588gpu-win：GPU 侧时间戳按 KMD 报的频率定。pan_screen.c 要
       * gpu_can_query_timestamp 与 timestamp_frequency 同时成立才打开
       * query_timestamp / query_time_elapsed，pan_gpu_time_to_ns 也只用这个频率
       * 换算。恒报 true（同 panthor_kmod.c），跟 TIMESTAMP_INFO
       * 实际值走：频率为 0 就是没有时间基，报不支持 */
      .gpu_can_query_timestamp = wdev->props.timestamp.timestamp_frequency != 0,

      .timestamp_frequency = wdev->props.timestamp.timestamp_frequency,

      .allowed_group_priorities_mask =
         wddm_group_prio_to_kmod(wdev->props.group_priorities.allowed_mask),

      /* WB_MMAP 与 WB_MMAP_COHERENT 两位按内核报的两项能力位置（RKGPU_CAP_BO_WB_MMAP 与
       * RKGPU_CAP_BO_CPU_SYNC，见 pan_wddm_kmod_supported_bo_flags）：可缓存的 CPU 映射要有
       * 地方做缓存维护才报，维护由内核对可缓存分配按地址做，用户态经 Escape 0xE12 请它做
       * （wddm_flush_bo_map_syncs）。 */
      .supported_bo_flags = pan_wddm_kmod_supported_bo_flags(wdev->kmd_caps),

      /* 照上游 panthor kmod 按内核报的 selected_coherency 取。RK3588 的设备树
       * gpu 节点没有 dma-coherent，Linux panthor 据此选 GPU_COHERENCY_NONE；本项目
       * 内核驱动同样把 GPU_INFO.selected_coherency 报为 NONE，所以本平台取假。
       * 取假之后 PanVK 的主机可见类型是 DEVICE_LOCAL | HOST_VISIBLE |
       * HOST_COHERENT 一种（内核报出 RKGPU_CAP_BO_WB_MMAP 与 RKGPU_CAP_BO_CPU_SYNC
       * 两项能力时另有带 HOST_CACHED 的两种：WB_MMAP 的 BO 的缓存维护由内核按地址做，
       * 用户态在映射边界经 Escape 0xE12 请它做，见 pan_wddm_kmod_supported_bo_flags） */
      .is_io_coherent = pan_wddm_kmod_io_coherent(gpu->selected_coherency),
   };

   STATIC_ASSERT(PAN_WDDM_GPU_COHERENCY_NONE == RKGPU_PANTHOR_GPU_COHERENCY_NONE);
   STATIC_ASSERT(PAN_WDDM_KMD_CAP_BO_WB_MMAP == RKGPU_CAP_BO_WB_MMAP);
   STATIC_ASSERT(PAN_WDDM_KMD_CAP_BO_CPU_SYNC == RKGPU_CAP_BO_CPU_SYNC);
   /* 用户态按 Escape 0xE12 的载荷发：结构与主仓库的 RKG_BO_CPU_SYNC 逐字节相同 */
   STATIC_ASSERT(sizeof(RKG_BO_CPU_SYNC) == 16u);

   STATIC_ASSERT(sizeof(props->texture_features) == sizeof(gpu->texture_features));
   memcpy(props->texture_features, gpu->texture_features,
          sizeof(props->texture_features));

   /* 线程 props（照 panthor_kmod.c）v10+ 无 THREAD_TLS_ALLOC，
    * TLS 实例数 = 每核线程数 */
   props->max_threads_per_wg = gpu->thread_max_workgroup_size;
   props->max_threads_per_core = gpu->max_threads;
   props->max_tasks_per_core = gpu->thread_features >> 24;
   props->num_registers_per_core = gpu->thread_features & 0x3fffff;
   props->max_tls_instance_per_core = props->max_threads_per_core;

   /* timestamp_device_coherent 不置（panthor 要 driver 1.6+；WDDM 报 1.0，保守） */
}

/* UMC-KMOD-HWQ：系统是否为本适配器打开了硬件调度。直接调用 D3DKMT 的路径
 * （Vulkan、OpenCL）在建设备时查一次 KMTQAITYPE_WDDM_2_7_CAPS，结果存在设备
 * 上供本设备全部上下文使用 [SDK: shared/d3dkmthk.h、2470-2476；
 * shared/d3dkmdt.h]。回调传输没有查询入口（hAdapter 恒 0，不进来），
 * 状态保持"未确定"。查询失败按未打开处理并写出状态码与适配器句柄。 */
static void
wddm_dev_query_hw_sch(struct pan_wddm_kmod_dev *wdev)
{
   D3DKMT_WDDM_2_7_CAPS caps;
   D3DKMT_QUERYADAPTERINFO q;
   NTSTATUS nt;

   memset(&caps, 0, sizeof(caps));
   memset(&q, 0, sizeof(q));
   q.hAdapter = wdev->hAdapter;
   q.Type = KMTQAITYPE_WDDM_2_7_CAPS;
   q.pPrivateDriverData = &caps;
   q.PrivateDriverDataSize = (UINT)sizeof(caps);
   nt = wdev->xport->query_adapter_info(wdev->xctx, &q);
   if (nt != 0) {
      pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_DISABLED);
      mesa_loge("pan_wddm_kmod: KMTQAITYPE_WDDM_2_7_CAPS failed "
                "(nt=0x%08lX, hAdapter=0x%x); hardware scheduling treated as off",
                (unsigned long)nt, (unsigned)wdev->hAdapter);
      return;
   }

   pan_wddm_kmod_hw_sch_set(wdev, caps.HwSchEnabled ? PAN_WDDM_HW_SCH_ENABLED
                                                    : PAN_WDDM_HW_SCH_DISABLED);
   mesa_logi("pan_wddm_kmod: hardware scheduling caps: HwSchSupported=%u "
             "HwSchEnabled=%u HwSchEnabledByDefault=%u raw=0x%08lX (hAdapter=0x%x)",
             (unsigned)caps.HwSchSupported, (unsigned)caps.HwSchEnabled,
             (unsigned)caps.HwSchEnabledByDefault, (unsigned long)caps.Value,
             (unsigned)wdev->hAdapter);
}
/* 原 wddm_dev_create_impl 上升为"以 xport + 上下文建设备"的内部入口
 * （回调传输经它接入；声明在 pan_wddm_xport.h）。KMT 传输下
 * kmt_hadapter/kmt_hdevice = 已打开的 D3DKMT 句柄，xctx 恒 NULL */
struct pan_kmod_dev *
pan_wddm_kmod_dev_create_with_xport(const struct pan_wddm_xport *xport, void *xctx,
                                    uint32_t kmt_hadapter, uint32_t kmt_hdevice,
                                    uint64_t luid, uint32_t flags,
                                    const struct pan_kmod_allocator *allocator)
{
   struct pan_wddm_kmod_dev *wdev = pan_kmod_alloc(allocator, sizeof(*wdev));
   drmVersion version = { .version_major = 1, .version_minor = 0 };

   if (!wdev) {
      pan_wddm_log_host_alloc_failure("pan_wddm_kmod_dev", sizeof(*wdev));
      return NULL;
   }

   wdev->xport = xport;
   wdev->xctx = xctx;
   wdev->hAdapter = (D3DKMT_HANDLE)kmt_hadapter;
   wdev->hDevice = (D3DKMT_HANDLE)kmt_hdevice;
   wdev->luid = luid;

   /* Escape 0xC00 × 4（GPU_INFO/CSIF/TIMESTAMP/GROUP_PRIORITIES，  #1；
    * 不走 QueryAdapterInfo(UMDRIVERPRIVATE)——WDDM 2.6 下它是纯输出）。
    * 任一失败都按"适配器不可用"处理 → NULL（panvk 报 INCOMPATIBLE_DRIVER 跳过） */
   if (!pan_wddm_dev_query(wdev, RKGPU_PANTHOR_DEV_QUERY_GPU_INFO,
                       &wdev->props.gpu, (uint32_t)sizeof(wdev->props.gpu)) ||
       !pan_wddm_dev_query(wdev, RKGPU_PANTHOR_DEV_QUERY_CSIF_INFO,
                       &wdev->props.csif, (uint32_t)sizeof(wdev->props.csif)) ||
       !pan_wddm_dev_query(wdev, RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO,
                       &wdev->props.timestamp, (uint32_t)sizeof(wdev->props.timestamp)) ||
       !pan_wddm_dev_query(wdev, RKGPU_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO,
                       &wdev->props.group_priorities,
                       (uint32_t)sizeof(wdev->props.group_priorities))) {
      /* 失败的查询类型、nt 与信封 status 已由 wddm_dev_query 在上一行写出 */
      mesa_loge("PANTHOR_DEV_QUERY failed on the WDDM adapter "
                "(engine not running? run gpudiag bringup)");
      goto err_free_dev;
   }

   /* UMC-KMOD-HWQ：只在直接调用 D3DKMT 的路径（hAdapter 非 0）查询。回调传输
    * 状态保持"未确定"，由建上下文的结果探测。 */
   if (wdev->hAdapter != 0 && xport->query_adapter_info)
      wddm_dev_query_hw_sch(wdev);

   simple_mtx_init(&wdev->hwq_lock, mtx_plain);
   simple_mtx_init(&wdev->hw_sch_lock, mtx_plain);
   simple_mtx_init(&wdev->rt_lock, mtx_plain);
   list_inithead(&wdev->rt_bos);
   /* 驻留管理的锁与 LRU。resid_enabled 由
    * pan_wddm_kmod_dev_create_from_rt（回调传输）置位；其它设备建出后保持关闭 */
   pan_wddm_resid_init(&wdev->resid);

   /* 驻留管理只交给回调传输建出的设备（D3D11 与 D3D9 前端：
    * 它们会收到 pfnTrimResidencySet，提交路径在 pan_csf.c 按批记录引用）。
    * PanVK 的 KMT 设备与 D3D12 的回调传输（pan_wddm_xport_d3d12）没有这两条，
    * 启用后会逐出仍在用的分配，所以不启用。 */
#ifdef _WIN32
   wdev->resid_enabled = xport == &pan_wddm_xport_d3dddi;
#endif

   /* WDDM 无 fd：base.fd 恒 -1；driver.version 报 1.0——它只被 panthor
    * 后端的版本门槛消费，本后端不读 */
   pan_kmod_dev_init(&wdev->base, -1, flags, &version, &pan_wddm_kmod_ops, allocator);
   /* 平台没有用户态缓存操作（Windows，见 util/cache_ops.h 的 util_has_cache_ops）时，
    * WB_MMAP 的 BO 在映射边界的缓存维护一律交给内核：这一位置起来之后
    * pan_kmod_can_sync_bo_map_from_userland 回 false，pan_kmod_queue_bo_map_sync 只
    * 排队、不执行任何缓存指令（连缓存粒度都只取固定值），排到的操作由
    * wddm_flush_bo_map_syncs 经 Escape 0xE12 请内核按地址做。平台允许用户态维护时
    * （Linux 来宾档）保持调用方给的标志不变，用户态那一支照旧。 */
   if (!util_has_cache_ops())
      wdev->base.flags |= PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL;
   /* 只要 caps（能力位决定 supported_bo_flags），查询失败不影响建设备 */
   (void)wddm_dev_query_version(wdev, &wdev->kmd_caps);
   wddm_dev_query_props(wdev);

   /* 一致性判别实验的开关：进程里第一次建成设备时读一次 */
   pan_wddm_coh_diag_init();

   return &wdev->base;

err_free_dev:
   pan_kmod_free(allocator, wdev);
   return NULL;
}

/* 回调传输在建设备时发现运行时的硬件队列回调缺项，按
 * design.md 的"按未打开处理"把设备定为未打开。只在状态仍为"未确定"时写：
 * 直接调用 D3DKMT 的路径在建设备时已经写定结论，不被这里覆盖。 */
void
pan_wddm_kmod_dev_set_hw_sch_disabled(struct pan_kmod_dev *dev)
{
   struct pan_wddm_kmod_dev *wdev;

   if (!dev)
      return;
   wdev = to_wddm_dev(dev);
   if (pan_wddm_kmod_hw_sch_state(wdev) == PAN_WDDM_HW_SCH_UNDETERMINED)
      pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_DISABLED);
}

/* 在已打开的 hAdapter 上建设备 + 采 props。失败时关掉 hDevice，hAdapter 留给调用方 */
static struct pan_kmod_dev *
wddm_dev_create_on_adapter(const struct pan_wddm_xport *xport,
                           D3DKMT_HANDLE hAdapter, uint64_t luid, uint32_t flags,
                           const struct pan_kmod_allocator *allocator)
{
   D3DKMT_CREATEDEVICE cd;
   NTSTATUS nt;

   memset(&cd, 0, sizeof(cd));
   cd.hAdapter = hAdapter;
   nt = xport->create_device(NULL, &cd);
   if (nt != 0) {
      mesa_loge("D3DKMTCreateDevice failed (nt=0x%08lX)", (unsigned long)nt);
      return NULL;
   }

   struct pan_kmod_dev *dev =
      pan_wddm_kmod_dev_create_with_xport(xport, NULL, hAdapter, cd.hDevice,
                                          luid, flags, allocator);
   if (!dev) {
      D3DKMT_DESTROYDEVICE dd = { .hDevice = cd.hDevice };
      xport->destroy_device(NULL, &dd);
   }

   return dev;
}
static void
wddm_dev_destroy(struct pan_kmod_dev *dev)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   const struct pan_wddm_xport *xport = wdev->xport;

   /* 让出与收回的计数只在前几条日志里露头，销毁设备时打一次总数快照；
    * 只写一行日志，不动下面的拆序 */
   pan_wddm_offer_stats_log_total();

   /* 一致性判别实验 zeroed 的全进程汇总；开关关时不写 */
   pan_wddm_coh_diag_log_zeroed_total();

   /* 呈现按运行时上下文句柄找组的硬件队列记录，登记表里的
    * 设备指针必须在设备内存释放之前摘掉。
    * Linux 来宾档不编回调传输（pan_wddm_xport_d3dddi.c），也没有 D3D 运行时：
    * 那张登记表只由回调传输的建立与拆除写入，这里没有要摘的东西；引用该文件
    * 两个符号会留下未定义符号，所以这一段只在 Windows 档编。 */
#ifdef _WIN32
   if (xport == &pan_wddm_xport_d3dddi)
      pan_wddm_xport_d3dddi_dev_destroyed(wdev->xctx);
#endif

   /* 32 位视频映射的登记表以设备指针为键：设备内存释放之前摘掉本设备留下的条目，
    * 之后分到同一指针的新设备才不会误摘它们。只删簿记，钉住随下面的驻留管理一起
    * 释放，地址随分配由系统收回（pan_wddm_kmod_video_dev_destroyed）。视频分页
    * 登记同样以设备指针为键，一并摘掉（pan_wddm_kmod_video_dev_paging_destroyed）。 */
   pan_wddm_kmod_video_dev_destroyed(dev);
   pan_wddm_kmod_video_dev_paging_destroyed(dev);

   /* 错误态只在第一次写了一行；拆设备时再写一行，带上当时还没销毁的分配 */
   if (p_atomic_read(&wdev->in_error))
      mesa_logi("pan_wddm_kmod: device in the error state destroyed: first "
                "STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE from %s; live "
                "allocations made by this device: %d, %" PRId64 " bytes",
                wdev->in_error_at ? wdev->in_error_at : "?",
                (int)p_atomic_read(&wdev->live_bo_count),
                (int64_t)p_atomic_read(&wdev->live_bo_bytes));

   /* 移除只在第一次写了一行，这里补上总次数 */
   if (p_atomic_read(&wdev->removed))
      mesa_logi("pan_wddm_kmod: removed device destroyed: first STATUS_DEVICE_REMOVED "
                "from %s, %u call(s) returned it; releases treated as done: "
                "unmap=%u va=%u allocation=%u paging_queue=%u context=%u",
                wdev->removed_at ? wdev->removed_at : "?",
                (unsigned)p_atomic_read(&wdev->removed_calls),
                (unsigned)p_atomic_read(
                   &wdev->removed_release_calls[PAN_WDDM_RELEASE_UNMAP]),
                (unsigned)p_atomic_read(
                   &wdev->removed_release_calls[PAN_WDDM_RELEASE_VA]),
                (unsigned)p_atomic_read(
                   &wdev->removed_release_calls[PAN_WDDM_RELEASE_ALLOCATION]),
                (unsigned)p_atomic_read(
                   &wdev->removed_release_calls[PAN_WDDM_RELEASE_PAGING_QUEUE]),
                (unsigned)p_atomic_read(
                   &wdev->removed_release_calls[PAN_WDDM_RELEASE_CONTEXT]));

   /* 逆序 DestroyDevice → CloseAdapter（kmtsmoke Teardown k）
    * panthor 的 flush_id munmap 部分无对应（用户态不映射寄存器页，  #1③）。
    * 走 xport；回调传输没有这两条（设备/适配器归运行时拆，
    * 入口置 NULL，跳过） */
   if (wdev->hDevice && xport->destroy_device) {
      D3DKMT_DESTROYDEVICE dd = { .hDevice = wdev->hDevice };
      xport->destroy_device(wdev->xctx, &dd);
   }
   if (wdev->hAdapter && xport->close_adapter) {
      D3DKMT_CLOSEADAPTER ca = { .hAdapter = wdev->hAdapter };
      xport->close_adapter(wdev->xctx, &ca);
   }

   /* UMC-KMOD-HWQ：硬件队列的失败计数只在第一次写了全文，这里补上总次数。
    * submit / submit_no_queue 是打开时提交路径的两类原因（系统拒绝一次队列
    * 提交、记录在提交途中被拆组删掉）。回调传输的能力探测失败另按原因计数 */
   /* destroy 只数真的被传输拒绝的拆请求：D3D12 经核心层 pfnCreateHwQueueCb
    * 建出的队列生命周期归运行时，拆入口返回成功、不计数（见
    * pan_wddm_xport_d3d12.c 的 d12_destroy_hw_queue）；旧式回落路径真拆失败
    * 照旧计入 destroy。字段名与前缀保持不变，判据照旧解析这一行 */
   if (wdev->hwq_create_fail_calls || wdev->hwq_table_full_calls ||
       wdev->hwq_destroy_fail_calls || wdev->hwq_ctx_destroy_fail_calls ||
       wdev->hwq_submit_fail_calls || wdev->hwq_submit_no_queue_calls ||
       wdev->hw_sch_probe_fail_calls)
      mesa_logi("pan_wddm_kmod: hardware queue failures on this device: create=%u "
                "table_full=%u destroy=%u ctx_destroy=%u submit=%u "
                "submit_no_queue=%u probe_retry=%u probe_fail=%u",
                (unsigned)wdev->hwq_create_fail_calls,
                (unsigned)wdev->hwq_table_full_calls,
                (unsigned)wdev->hwq_destroy_fail_calls,
                (unsigned)wdev->hwq_ctx_destroy_fail_calls,
                (unsigned)wdev->hwq_submit_fail_calls,
                (unsigned)wdev->hwq_submit_no_queue_calls,
                (unsigned)wdev->hw_sch_probe_retry_logs,
                (unsigned)wdev->hw_sch_probe_fail_calls);

   /* 带标记的提交丢弃标记数据的总次数。每类只在第一次写全文，
    * 这里补总数；一次都没丢时不写 */
   {
      unsigned drop_total = 0;

      for (unsigned i = 0; i < PAN_WDDM_MARKER_DROP_REASON_COUNT; i++)
         drop_total += wdev->marker_drop_calls[i];
      if (drop_total)
         mesa_logi("pan_wddm_kmod: marker data dropped on this device: "
                   "bad_log_type=%u batch_count=%u batches_null=%u "
                   "low_array_null=%u history_count=%u history_null=%u "
                   "none_payload=%u hw_queue=%u no_xport=%u",
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_BAD_LOG_TYPE],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_BATCH_COUNT],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_BATCHES_NULL],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_LOW_ARRAY_NULL],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_HISTORY_COUNT],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_HISTORY_NULL],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_NONE_PAYLOAD],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_HW_QUEUE],
                   (unsigned)wdev->marker_drop_calls[
                     PAN_WDDM_MARKER_DROP_NO_XPORT]);
   }

   simple_mtx_destroy(&wdev->hwq_lock);
   simple_mtx_destroy(&wdev->hw_sch_lock);
   /* 设备拆除时还挂在链表上的自有 BO 没有放掉（每块 BO 最后一次放时摘链）
    * 它们的分配不由本驱动销毁。写块数与首块分配句柄，供上板核对泄漏 */
   {
      unsigned left = 0;
      uint32_t first = 0;
      simple_mtx_lock(&wdev->rt_lock);
      list_for_each_entry(struct pan_wddm_kmod_bo, wbo, &wdev->rt_bos, rt_link) {
         if (left++ == 0)
            first = wbo->base.handle;
      }
      simple_mtx_unlock(&wdev->rt_lock);
      if (left)
         mesa_loge("pan_wddm_kmod: device destroyed with %u owned allocation(s) "
                   "still named by a runtime resource handle (first allocation "
                   "handle=0x%x); they were never released by this driver",
                   left, (unsigned)first);
   }
   simple_mtx_destroy(&wdev->rt_lock);

   /* 受管对象的统计只逐次计数，设备销毁时写一行汇总。受管对象数的峰值
    * 大于 0 的设备一律写（不再要求有逐出或修剪）只导入而没有驻留活动的设备
    * 计数也是判读需要的。"受管对象数"取销毁前的峰值：注销随 BO 销毁逐个发生，
    * 快照时的计数已经是 0。周期修剪与按预算修剪的逐出数按逐次修剪的结果累加，
    * 与 TrimResidencySet 逐次行的 evicted 之和相等；aged_fixed 是按固定宽限期
    * （只能放在扫描段的对象）老化逐出的计数与字节数。 */
   if (wdev->resid_enabled) {
      struct pan_wddm_resid_stats st;

      pan_wddm_resid_stats_get(&wdev->resid, &st);
      if (pan_wddm_resid_stats_should_log_summary(&st))
         mesa_logi("pan_wddm_kmod: residency of imported shared allocations on this "
                   "device: managed=%u evicted=%" PRIu64 " (%" PRIu64 " bytes) "
                   "re-resident=%" PRIu64 " (%" PRIu64 " bytes) "
                   "aged_evicted=%" PRIu64 " (%" PRIu64 " bytes) "
                   "aged_fixed_evicted=%" PRIu64 " (%" PRIu64 " bytes) "
                   "periodic_trims=%" PRIu64 " (evicted %" PRIu64 ") "
                   "budget_trims=%" PRIu64 " (evicted %" PRIu64 ") "
                   "evict_failed=%" PRIu64 " pins=%" PRIu64 " unpins=%" PRIu64,
                   (unsigned)st.managed_peak, st.evicted, st.evicted_bytes,
                   st.re_resident, st.re_resident_bytes, st.aged_evicted,
                   st.aged_bytes, st.aged_fixed_evicted, st.aged_fixed_bytes,
                   st.periodic_trims, st.periodic_evicted, st.budget_trims,
                   st.budget_evicted, st.evict_failed, st.pins, st.unpins);
   }
   pan_wddm_resid_fini(&wdev->resid);

   pan_kmod_dev_cleanup(dev);
   pan_kmod_free(dev->allocator, wdev);
}

/* 用户 VA 区间（传入 pan_clamp_to_usable_va_range / sparseAddressSpaceSize）
 *   正常运行时报一个整窗的大小——起点 4 GiB（第一窗的起点），大小 4 GiB。
 *     PanVK 用 pan_clamp_to_usable_va_range 取上下界，报到这里它才不会把分到的
 *     窗口截成空区间（旧值 [1 GiB, 4 GiB) 会把窗口截成空）。第二个及以后的
 *     逻辑设备分到更高的窗口，PanVK 建完 VM 后用
 *     pan_wddm_kmod_vm_explicit_va_range 把堆区间改成实际分到的那一窗。
 *   本进程在本适配器上退回 [1 GiB, 4 GiB) 之后报那一段，PanVK 两侧一起回到
 *      区间。
 * 两种预留都失败时不预留，PanVK 的堆就是这里报的一个整窗（[4 GiB, 8 GiB)），
 * 与 "失败照旧不预留"同形 */
static struct pan_kmod_va_range
wddm_dev_query_user_va_range(const struct pan_kmod_dev *dev)
{
   const struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);

   if (pan_wddm_va_share_uses_legacy(pan_wddm_va_share_key(wdev)))
      return (struct pan_kmod_va_range){
         .start = PAN_WDDM_USER_VA_START,
         .size = PAN_WDDM_USER_VA_END - PAN_WDDM_USER_VA_START,
      };

   return (struct pan_kmod_va_range){
      .start = PAN_WDDM_VA_WINDOW_BASE,
      .size = PAN_WDDM_VA_WINDOW_SIZE,
   };
}

/* ---- panthor 私有导出：Windows 上 panthor_kmod.c 不编，由本文件
 *      提供同名符号，panvk 调用点（gpu_queue.c、
 *      device.c、exception_handler.c、utrace.c、cmd_buffer.c）不用改 ---- */

uint32_t
panthor_kmod_get_flush_id(const struct pan_kmod_dev *dev)
{
   /* 恒回 0：用户态不映射 LATEST_FLUSH 寄存器页（GPU 断电期间这一页不可读，
    * panthor 靠缺页处理换成替身页，Windows 的用户映射没有对应的机制）。0 表示
    * 用户态没有取号，内核驱动在收下提交时读一次寄存器，同一次提交的各个子队列
    * 作业用同一个值，效果与 panthor 后端在提交前读寄存器页相同。内核读不到
    * 寄存器（GPU 断电）时保持 0，作业开始前无条件清缓存。 */
   return 0;
}

const struct drm_panthor_csif_info *
panthor_kmod_get_csif_props(const struct pan_kmod_dev *dev)
{
   /* rkgpu_panthor_csif_info 与 drm_panthor_csif_info 布局一致（同族 static_assert
    * 见 uapi.h），指针直转 */
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);

   assert(dev->ops == &pan_wddm_kmod_ops);
   return (const struct drm_panthor_csif_info *)&wdev->props.csif;
}
static void *dz(const struct pan_kmod_allocator *a, size_t s, bool t) { (void)a; (void)t; return calloc(1, s); }
static void df(const struct pan_kmod_allocator *a, void *p) { (void)a; free(p); }
static const struct pan_kmod_allocator dflt_alloc = { .zalloc = dz, .free = df };

struct pan_kmod_dev *
pan_wddm_kmod_dev_create(uint64_t luid, uint32_t flags,
                         const struct pan_kmod_allocator *allocator)
{
   /* 设备建立 = KMT 传输打开（枚举适配器 → OpenAdapterFromLuid →
    * CreateDevice 都经 xport 入口，建/拆路径只有 KMT 传输有） */
   const struct pan_wddm_xport *xport = PAN_WDDM_DEFAULT_XPORT;
   struct pan_kmod_dev *dev;

   if (!allocator)
      allocator = &dflt_alloc;

   if (luid) {
      /* 指定 LUID（枚举钩子认出的适配器）OpenAdapterFromLuid → CreateDevice */
      D3DKMT_OPENADAPTERFROMLUID open;
      NTSTATUS nt;

      memset(&open, 0, sizeof(open));
      u64_to_luid(luid, &open.AdapterLuid);
      nt = xport->open_adapter_from_luid(NULL, &open);
      if (nt != 0) {
         mesa_loge("D3DKMTOpenAdapterFromLuid failed (nt=0x%08lX)", (unsigned long)nt);
         return NULL;
      }

      dev = wddm_dev_create_on_adapter(xport, open.hAdapter, luid, flags, allocator);
      if (!dev) {
         D3DKMT_CLOSEADAPTER ca = { .hAdapter = open.hAdapter };
         xport->close_adapter(NULL, &ca);
      }

      return dev;
   }

   /* 自枚举：取第一个本驱动适配器（pan_kmod_dev_create 的 Win 兼容路径 /
    * 逻辑设备创建落到这里；开发板单适配器）。枚举给的 hAdapter 已是打开状态，
    * 直接在上面 CreateDevice，成功后连 hAdapter 一起归 dev 所有 */
   D3DKMT_ADAPTERINFO *adapters = NULL;
   ULONG count = 0, i;

   if (xport->enum_adapters(NULL, &adapters, &count))
      return NULL;

   dev = NULL;
   for (i = 0; i < count; i++) {
      D3DKMT_HANDLE h = adapters[i].hAdapter;
      uint64_t enum_luid = luid_to_u64(&adapters[i].AdapterLuid);
      struct pan_wddm_adapter_probe probe;
      bool keep = false;

      /* 清零的尾部项不打开、不查询（与 enumerate_adapters 同口径） */
      if (!pan_wddm_kmod_adapter_slot_usable(h, enum_luid))
         continue;

      if (!dev) {
         pan_wddm_adapter_probe(xport, 0, h, enum_luid, &probe);
         if (pan_wddm_kmod_adapter_for_vulkan(probe.kind)) {
            dev = wddm_dev_create_on_adapter(xport, h, enum_luid, flags,
                                             allocator);
            keep = (dev != NULL);   /* 成功后 hAdapter 归 dev 所有，不关 */
         }
      }

      if (!keep) {
         D3DKMT_CLOSEADAPTER ca = { .hAdapter = h };
         xport->close_adapter(NULL, &ca);
      }
   }

   free(adapters);
   return dev;
}

uint64_t
pan_wddm_kmod_dev_get_luid64(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return 0;

   return to_wddm_dev(dev)->luid;
}

/* pan_kmod_ops.dev_create 的入口：pan_kmod.c 的 PAN_WDDM 分支（fd < 0，fd 无对应物）
 * 经它进来，走自枚举 */
static struct pan_kmod_dev *
wddm_dev_create_entry(int fd, uint32_t flags, const drmVersionPtr version,
                      const struct pan_kmod_allocator *allocator)
{
   (void)fd;
   (void)version;
   return pan_wddm_kmod_dev_create(0 /* 自枚举 */, flags, allocator);
}

const struct pan_kmod_ops pan_wddm_kmod_ops = {
   .dev_create = wddm_dev_create_entry,
   .dev_destroy = wddm_dev_destroy,
   .dev_query_user_va_range = wddm_dev_query_user_va_range,
   .bo_alloc = pan_wddm_bo_alloc,
   .bo_free = pan_wddm_bo_free,
   /* bo_wait：不实现 BO 级的读写点，调到时回 false 并写原因（wddm_bo_wait）。
    * bo_import：WDDM 分配句柄导入的构造层是 pan_wddm_kmod_bo_import
    * （pan_wddm_kmod.h），入口 pan_kmod_bo_import_wddm 在 pan_kmod.c——归属 /
    * h_rt_resource 是 WDDM 专有参数，本 ops 槽的 generic 签名带不过来，故不挂
    * （本文件外无调用点）。bo_export：Win 下 PanVK 已禁（#7/#17）。
    * bo_set_label：标签定内部分配的用途（分配日志的 Semantic），
    * 进 BO 缓存时改成缓存用途。
    * make_(un)evictable：gallium 的 BO 缓存放入 / 取出时调，让出闲置的
    * 大 BO、取出时收回（BO 级入口）PanVK 不调这两个钩子。 */
   .bo_wait = pan_wddm_bo_wait,
   .bo_set_label = pan_wddm_bo_set_label,
   .bo_make_evictable = pan_wddm_bo_make_evictable,
   .bo_make_unevictable = pan_wddm_bo_make_unevictable,
   .bo_get_mmap_offset = pan_wddm_bo_get_mmap_offset,
   .bo_mmap = pan_wddm_bo_mmap,
   .flush_bo_map_syncs = pan_wddm_flush_bo_map_syncs,
   .vm_create = pan_wddm_vm_create,
   .vm_destroy = pan_wddm_vm_destroy,
   .vm_bind = pan_wddm_vm_bind,
   .vm_update_va = pan_wddm_vm_update_va,
   .vm_query_state = pan_wddm_vm_query_state,
   .query_timestamp = pan_wddm_query_timestamp,
   .vm_add_va_window = pan_wddm_vm_add_va_window,
   .dev_can_add_va_windows = pan_wddm_dev_can_add_va_windows,
   /* 主动问一次而不是只读标志：系统不保证移除后每个入口都回
    * STATUS_DEVICE_REMOVED，失败的那次调用回别的码时标志还没有置位 */
   .dev_query_removed = pan_wddm_kmod_dev_probe_removed,
};

#endif /* PAN_WDDM */
