/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV、D3D-GAL-LOST

/*
 * rk3588gpu-win：WDDM kmod 后端设备核心的叶子原语（自 pan_wddm_kmod.c 原样搬入）：
 *   - Escape 信封的拼装与发送（pan_wddm_kmod_esc_send）；
 *   - 内核调用结果的记账（pan_wddm_kmod_note_nt，PAN_WDDM_CALL 经它过一遍；Windows
 *     档第一次置错误态时补读 D3DKMT 设备状态）与释放类调用在已移除设备上的判定
 *     （pan_wddm_kmod_removed_release）；
 *   - 设备移除判定（pan_wddm_kmod_dev_is_removed、pan_wddm_kmod_dev_probe_removed）；
 *   - DEV_QUERY（pan_wddm_dev_query）与设备分配器的分配失败日志
 *     （pan_wddm_log_host_alloc_failure）；
 *   - PanVK 视频事实用的三个公开入口（pan_wddm_kmod.h）：查适配器
 *     （pan_wddm_kmod_query_adapter_info）、发调用方已填好信封头的 Escape
 *     （pan_wddm_kmod_adapter_escape）、取适配器句柄（pan_wddm_kmod_dev_get_hadapter）。
 *
 * 本文件只调本文件的函数、私有头里的宏与内联（PAN_WDDM_CALL、to_wddm_dev、
 * pan_wddm_kmod_nt_on_removed）、pan_wddm_devstate_log.h 的内联、util 与传输表的
 * 函数指针，不调本目录别的 .c：kmod 目录的调用环靠这一条拆开，往这里加函数时照守。
 * 判"是不是 wddm 后端"读 pan_wddm_kmod_ops 的地址，那是数据引用，不是调用。
 * Windows 档与 Linux 来宾档都编（kmod/meson.build 两张列表）。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <errno.h>      /* 分配失败日志写完恢复 errno */
#include <inttypes.h>
#include <string.h>

/* 平台类型、共享契约头、pan_kmod.h、pan_wddm_kmod.h 与驻留管理头都经私有头取；设备结构
 * pan_wddm_kmod_dev、to_wddm_dev、PAN_WDDM_CALL 与 NTSTATUS 取值也在私有头 */
#include "pan_wddm_kmod_priv.h"
/* 置错误态的那一次补读设备状态的日志拼行（纯函数） */
#include "pan_wddm_devstate_log.h"
/* 传输表（struct pan_wddm_xport）：PAN_WDDM_CALL 经它的函数指针发调用 */
#include "pan_wddm_xport.h"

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

/* 见 pan_wddm_kmod.h。填法照 panvk_video_facts.cpp 搬来之前的那一份：调用方按 type
 * 的 WDK 布局填好私有数据，这里只补适配器句柄与类型。 */
int32_t
pan_wddm_kmod_query_adapter_info(struct pan_kmod_dev *dev, uint32_t type,
                                 void *data, uint32_t size)
{
   struct pan_wddm_kmod_dev *wdev;
   D3DKMT_QUERYADAPTERINFO q;

   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return (int32_t)PAN_WDDM_NT_INVALID_PARAM;

   wdev = to_wddm_dev(dev);
   /* 回调传输在运行时没给查询回调时这一项可能为空（建设备时同样先判再查） */
   if (wdev->xport->query_adapter_info == NULL)
      return (int32_t)PAN_WDDM_NT_ENTRY_ABSENT;

   memset(&q, 0, sizeof(q));
   q.hAdapter = wdev->hAdapter;
   q.Type = (KMTQUERYADAPTERINFOTYPE)type;
   q.pPrivateDriverData = data;
   q.PrivateDriverDataSize = size;
   return (int32_t)PAN_WDDM_CALL(wdev, query_adapter_info, &q);
}

/* 见 pan_wddm_kmod.h。信封头由调用方写好（例如 vcore_c_e08_request），这里不碰缓冲，
 * 只填 D3DKMT_ESCAPE；pan_wddm_kmod_esc_send 会重写信封头，所以不走它。 */
int32_t
pan_wddm_kmod_adapter_escape(struct pan_kmod_dev *dev, void *buf, uint32_t size)
{
   struct pan_wddm_kmod_dev *wdev;
   D3DKMT_ESCAPE e;

   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return (int32_t)PAN_WDDM_NT_INVALID_PARAM;

   wdev = to_wddm_dev(dev);
   memset(&e, 0, sizeof(e));
   e.hAdapter = wdev->hAdapter;
   e.hDevice = wdev->hDevice;
   e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   e.pPrivateDriverData = buf;
   e.PrivateDriverDataSize = size;
   e.hContext = 0;
   return (int32_t)PAN_WDDM_CALL(wdev, escape, &e, 0);
}

uint32_t
pan_wddm_kmod_dev_get_hadapter(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return 0;

   /* KMT 传输下 = 建设备时按 LUID 打开的 D3DKMT 适配器句柄；回调传输下
    * wdev->hAdapter 恒 0（运行时的适配器在 xctx 里） */
   return to_wddm_dev(dev)->hAdapter;
}

#endif /* PAN_WDDM */
