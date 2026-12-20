/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * pan_wddm_kmod.c 按职责拆出的诊断模块：CPU/GPU 一致性判别实验（零页统计）、
 * ETW 分配日志挂点、逐缓冲详细日志与 BO 缓存让出/收回钩子、vm_bind。
 * 内容自原 pan_wddm_kmod.c L1127-1263、L1603-1715、L6015-6440 原样搬移。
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

/* ---- CPU 与 GPU 一致性的判别实验（PAN_WDDM_COHERENCY_DIAG，标志的含义见
 * pan_wddm_kmod.h）----
 * 状态是进程级的，与让出计数 offer_stats 相同：开关是进程的环境变量，PanVK 的物理
 * 设备与逻辑设备、D3D12 前端的内部设备共用一份。zeroed 一项的计数按全进程累计，
 * 每个设备销毁时写一次汇总，进程里最后一行汇总就是全进程的总数。开关关时只多读一次
 * 进程级的标志字，不加锁、不写日志。 */
#define WDDM_COH_DIAG_NOT_ZEROED_LOGS 8u

static uint32_t coh_diag_flags;
static once_flag coh_diag_once = ONCE_FLAG_INIT;
static simple_mtx_t coh_diag_lock = SIMPLE_MTX_INITIALIZER;
static struct pan_wddm_zeroed_count coh_diag_zeroed;
static bool coh_diag_unreported_logged;

/* zeroed：进程正常退出时写一行全进程累计的汇总。不加锁：退出时别的线程可能已被
 * 终止在持锁的位置上，这里只读三个计数，读到中间值只影响这一行的准确性 */
static void
wddm_coh_diag_log_zeroed_at_exit(void)
{
   const struct pan_wddm_zeroed_count c = coh_diag_zeroed;

   mesa_logi("wddm: coherency diag: zeroed %u of %u allocation(s), not zeroed %u "
             "(at process exit)",
             (unsigned)c.zeroed, (unsigned)c.total, (unsigned)c.not_zeroed);
}

/* 读一次环境变量。打开了标志时写一行标志列表；有不能识别的名字时写一行警告 */
static void
wddm_coh_diag_read_env(void)
{
   const char *env = os_get_option(PAN_WDDM_COHERENCY_DIAG_ENV);
   const struct pan_wddm_coherency_diag_parsed p =
      pan_wddm_coherency_diag_parse(env);

   if (p.unknown_count != 0)
      mesa_logw("wddm: coherency diag: %s=\"%s\" has %u unknown name(s), the "
                "first is \"%.*s\"; known names are desc_uncached, submit_dsb, "
                "zeroed, pool_poison, heap_chunks3/4/5/8, tiling_wait_all, "
                "frag_end_wait_all, frag_sync_log, frag_plist_snap, "
                "frag_start_delay and vt_sync_system, unknown names are "
                "ignored",
                PAN_WDDM_COHERENCY_DIAG_ENV, env, (unsigned)p.unknown_count,
                (int)p.first_unknown_len, p.first_unknown);

   if (p.flags != 0) {
      unsigned name_count;
      const struct pan_wddm_coherency_diag_name *names =
         pan_wddm_coherency_diag_names(&name_count);
      char list[256];
      size_t len = 0;

      /* 打开的标志按对照表的次序用逗号连起来；表里的名字带分隔符合计不到 256
       * 字节（十四个名字共 178 字节，十三条分隔符 13 字节） */
      list[0] = 0;
      for (unsigned i = 0; i < name_count; i++) {
         if (!(p.flags & names[i].flag))
            continue;
         len += (size_t)snprintf(list + len, sizeof(list) - len, "%s%s",
                                 len ? "," : "", names[i].name);
         if (len >= sizeof(list))
            break;
      }
      mesa_logi("wddm: coherency diag: %s", list);
   }

   coh_diag_flags = p.flags;

   /* zeroed 的汇总行在设备销毁时写；不销毁设备就退出的进程写不出这一行。进程正常
    * 退出时再写一次，使每次运行的输出里都有汇总 */
   if (p.flags & PAN_WDDM_COHERENCY_DIAG_ZEROED)
      atexit(wddm_coh_diag_log_zeroed_at_exit);
}

uint32_t
pan_wddm_kmod_coherency_diag(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return 0;

   return coh_diag_flags;
}

/*
 * zeroed：记一个刚建成的分配的 D3DKMT_CREATEALLOCATIONFLAGS.Zeroed（输出位，
 * "out: set when allocation fulfilled by zero pages" [SDK: shared/d3dkmthk.h]）。
 * 只有直接调用 D3DKMT 的传输（hAdapter 非 0）拿得到这一位：回调传输经
 * pfnAllocateCb 建分配，回调的参数结构没有这一位，入参结构上的 Flags 保持建分配前
 * 取值，按"不报告"处理，不计数，只写第一次。
 */
void
pan_wddm_coh_diag_note_zeroed(const struct pan_wddm_kmod_dev *wdev, uint32_t handle,
                          uint64_t size, uint32_t bo_flags, bool zeroed)
{
   uint32_t ordinal;

   if (wdev->hAdapter == 0) {
      bool first;

      simple_mtx_lock(&coh_diag_lock);
      first = !coh_diag_unreported_logged;
      coh_diag_unreported_logged = true;
      simple_mtx_unlock(&coh_diag_lock);
      if (first)
         mesa_logi("wddm: coherency diag: allocation 0x%x size %" PRIu64
                   " flags 0x%x was made through the runtime callbacks, which "
                   "do not return D3DKMT_CREATEALLOCATIONFLAGS.Zeroed; such "
                   "allocations are not counted (later ones are not logged)",
                   (unsigned)handle, size, (unsigned)bo_flags);
      return;
   }

   simple_mtx_lock(&coh_diag_lock);
   ordinal = pan_wddm_zeroed_count_add(&coh_diag_zeroed, zeroed);
   simple_mtx_unlock(&coh_diag_lock);

   if (ordinal != 0 && ordinal <= WDDM_COH_DIAG_NOT_ZEROED_LOGS)
      mesa_logi("wddm: coherency diag: allocation 0x%x size %" PRIu64
                " flags 0x%x not zeroed", (unsigned)handle, size,
                (unsigned)bo_flags);
}

/* zeroed：设备销毁时写一行全进程累计的汇总。开关关时不写 */
void
pan_wddm_coh_diag_log_zeroed_total(void)
{
   struct pan_wddm_zeroed_count c;

   if (!(coh_diag_flags & PAN_WDDM_COHERENCY_DIAG_ZEROED))
      return;

   simple_mtx_lock(&coh_diag_lock);
   c = coh_diag_zeroed;
   simple_mtx_unlock(&coh_diag_lock);

   mesa_logi("wddm: coherency diag: zeroed %u of %u allocation(s), not zeroed %u",
             (unsigned)c.zeroed, (unsigned)c.total, (unsigned)c.not_zeroed);
}
/* 进程里第一次建成设备时读一次开关（原 call_once 留在本模块） */
void
pan_wddm_coh_diag_init(void)
{
   call_once(&coh_diag_once, wddm_coh_diag_read_env);
}

/* zeroed 实验是否打开：建分配处据此决定是否记账 */
bool
pan_wddm_coh_diag_zeroed_enabled(void)
{
   return (coh_diag_flags & PAN_WDDM_COHERENCY_DIAG_ZEROED) != 0;
}

/* ---- rk3588gpu-win：分配日志（ETW）的用途表与属性变更 ---- */

#ifdef _WIN32

/*
 * 标签 → 内部分配的用途（Semantic）。表的行与
 * rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"内部分配的用途"一致；标签字符串取自
 * gallium 侧的实际调用点（逐处标出）。表里没有的标签落到"其它内部"（7）。
 * 资源标签由 panfrost_resource_new_label 拼成 "<类型> format=…"
 * 落到"资源还没
 * 设属主"（8）等前端设属主后 Semantic 变 0。
 */
uint32_t
pan_wddm_semantic_from_label(const char *label)
{
   static const struct {
      const char *label;
      uint32_t semantic;
   } table[] = {
      /* 1 = DMA 缓冲：命令流与 CS 缓冲 */
      { "Temporary CS buffer", PAN_UMDETW_SEMANTIC_DMA_BUFFER },  /* pan_csf.c、2180 */
      { "CS chunk pool", PAN_UMDETW_SEMANTIC_DMA_BUFFER },        /* pan_csf.c */
      { "Batch pool", PAN_UMDETW_SEMANTIC_DMA_BUFFER },           /* pan_job.c */
      /* 4 = 上下文保存区 */
      { "reg save bo", PAN_UMDETW_SEMANTIC_CONTEXT_SAVE },        /* pan_csf.c */
      /* 5 = BO 缓存 */
      { "Unused (BO cache)", PAN_UMDETW_SEMANTIC_BO_CACHE },      /* pan_bo.c */
      /* 6 = tiler 堆（代码里两处拼法不同） */
      { "Tiler Heap", PAN_UMDETW_SEMANTIC_TILER_HEAP },           /* pan_csf.c */
      { "Tiler heap", PAN_UMDETW_SEMANTIC_TILER_HEAP },           /* pan_device.c */
      /* 7 = 其它内部：池、临时 BO、同步簿记 */
      { "Descriptors", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },      /* pan_context.c */
      { "Shaders", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },          /* pan_context.c */
      { "Printf Buffer", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },    /* pan_context.c */
      { "Temporary Geometry buffer",                              /* pan_csf.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Sample positions", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER }, /* pan_device.c */
      { "Varyings", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },         /* pan_job.c */
      { "Thread local storage",                                   /* pan_job.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Workgroup shared memory",                                /* pan_job.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Preload shaders", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },  /* pan_screen.c */
      { "Preload RSDs", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },     /* pan_screen.c */
      { "Geometry shader heap",                                   /* pan_gs.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Polygon list", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },     /* pan_cmdstream.c */
      { "AFBC-P payload layout",                                  /* pan_resource.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
   };
   unsigned i;

   if (label == NULL)
      return PAN_UMDETW_SEMANTIC_INTERNAL_OTHER;

   for (i = 0; i < ARRAY_SIZE(table); i++) {
      if (!strcmp(label, table[i].label))
         return table[i].semantic;
   }

   /* 资源标签的每种类型串后面都接 " format=" */
   if (strstr(label, " format=") != NULL)
      return PAN_UMDETW_SEMANTIC_RESOURCE_UNOWNED;

   return PAN_UMDETW_SEMANTIC_INTERNAL_OTHER;
}

/* 把 BO 当前的（属主、Usage、标签用途）报给登记表。属主非 0（D3D 资源）时
 * Semantic 恒 0，否则按标签的用途；值没变 relabel 自己不会打事件。 */
void
pan_wddm_bo_report(struct pan_wddm_kmod_bo *wbo)
{
   uint32_t semantic =
      wbo->h_d3d ? PAN_UMDETW_SEMANTIC_NONE : wbo->label_semantic;

   pan_wddm_umdetw_relabel(&wbo->umdetw, wbo->h_d3d, wbo->usage, semantic);
}

/*
 * 建 / 导入分配成功后登记一条映射（事件 1）每个 BO 一个 WDDM 分配，句柄就是
 * hDxgAllocation，Offset 恒 0、Size 是 BO 大小、不置 Packed；属主 0，用途取当时
 * 标签。BO 的标签由 panfrost_bo_create 在建好之后才设 ，
 * 所以这里报"其它内部"，随后那次 bo_set_label 会把它改成实际用途。
 *
 * 锁次序：导入与释放都持 dev->handle_to_bo.lock 进来，所以登记表的锁总在它
 * 之内拿。登记表这一侧从不回调 kmod，没有反向次序，不会死锁。
 */
void
pan_wddm_bo_map(struct pan_wddm_kmod_bo *wbo)
{
   wbo->label_semantic = PAN_UMDETW_SEMANTIC_INTERNAL_OTHER;
   pan_wddm_umdetw_rec_init(&wbo->umdetw);
   pan_wddm_umdetw_map(&wbo->umdetw, 0, wbo->base.handle, 0, wbo->base.size, 0,
                       wbo->label_semantic);
}

#else /* !_WIN32 */

/* Linux 来宾没有 ETW：登记表与事件都不存在，这两个助手什么都不做。
 * 调用点与 Windows 档相同，行为只剩 BO 的建/拆本身。 */
void
pan_wddm_bo_report(struct pan_wddm_kmod_bo *wbo)
{
   (void)wbo;
}

void
pan_wddm_bo_map(struct pan_wddm_kmod_bo *wbo)
{
   (void)wbo;
}

#endif /* _WIN32 */

/* ---- rk3588gpu-win：逐缓冲的正常往返行进详细档 ----
 * 让出跳过、让出成功、收回成功是 BO 缓存的正常往返，不是错误：Godot 运行一次
 * 就写了上千行 MESA: error 的 not offered
 * 缺省一行不写，打开开关才写：
 *   RK_UMD_VERBOSE=1     D3D 用户态驱动的详细开关（d3d10umd/Debug.cpp 检查同名变量）
 *   MESA_LOG_LEVEL=debug mesa 的日志级别开关
 * 级别：mesa 先按级别过滤再出 logger（mesa_log_v），非调试构建缺省收到 info
 * （log.h 的 MESA_DEFAULT_LOG_LEVEL），调试级平时到不了 logger。所以
 * MESA_LOG_LEVEL=debug 时按调试级写（MESA: debug: 前缀）只开 RK_UMD_VERBOSE
 * 时退到 info（MESA: info: 前缀），否则写了也看不见。两种前缀都不是错误/警告。
 * 开关只在第一次调用读一次：进程内改环境变量不生效，重启进程生效。两个开关
 * 都是进程级的，多线程下最多各读两次、结果相同，不加锁（同上面的计数器）。
 * 逐次限频（每种只写前 PAN_WDDM_OFFER_LOG_FIRST 条）与计数不变。
 */
static void PRINTFLIKE(1, 2)
wddm_bo_log_normal(const char *fmt, ...)
{
   static signed char mode = -1;   /* -1 开关未读，0 关，1 按 info 写，2 按 debug 写 */
   va_list va;

   if (mode < 0) {
      const char *verbose = os_get_option("RK_UMD_VERBOSE");
      const char *level = os_get_option("MESA_LOG_LEVEL");

      if (level != NULL && strcmp(level, "debug") == 0)
         mode = 2;
      else if (verbose != NULL && strcmp(verbose, "1") == 0)
         mode = 1;
      else
         mode = 0;
   }

   if (mode == 0)
      return;

   va_start(va, fmt);
   mesa_log_v(mode == 2 ? MESA_LOG_DEBUG : MESA_LOG_INFO, MESA_LOG_TAG, fmt, va);
   va_end(va);
}

/*
 * pan_kmod_ops::bo_make_evictable 的 WDDM 实现：BO 放进缓存时调（持
 * bo_cache.lock）。钩子没有返回值，让出成功、被拒与没发三种结果下这块 BO 都
 * 仍然可用；让出失败的具体原因由 pan_wddm_kmod_bo_offer 写日志。
 */
void
pan_wddm_bo_make_evictable(struct pan_kmod_bo *bo)
{
   uint64_t min_bytes;

   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return;

   /* 只有 GPU 地址的分配不是缓存块：它随平铺资源生存，段也不跨资源。
    * 让出会把它从段里换走，后续的页表更新对不上，因此不调内核。 */
   if (bo->flags & PAN_KMOD_BO_FLAG_GPU_VA_ONLY) {
      if (++pan_wddm_offer_stats.offer_skipped <= PAN_WDDM_OFFER_LOG_FIRST)
         wddm_bo_log_normal("pan_wddm_kmod: bo=%p alloc=0x%x size=%" PRIu64
                            " not offered, GPU-address-only allocation "
                            "(skipped %" PRIu64 ")",
                            (void *)bo, bo->handle, bo->size,
                            pan_wddm_offer_stats.offer_skipped);
      return;
   }

   min_bytes = pan_wddm_kmod_offer_min_bytes();

   /* 阈值为 0 = 关掉让出；比阈值小的 BO 不值得一次内核往返。两种都是"没发" */
   if (min_bytes == 0 || bo->size < min_bytes) {
      if (++pan_wddm_offer_stats.offer_skipped <= PAN_WDDM_OFFER_LOG_FIRST)
         wddm_bo_log_normal("pan_wddm_kmod: bo=%p alloc=0x%x size=%" PRIu64
                            " not offered, %s=%" PRIu64 " (skipped %" PRIu64 ")",
                            (void *)bo, bo->handle, bo->size, PAN_WDDM_OFFER_MIN_BYTES_ENV,
                            min_bytes, pan_wddm_offer_stats.offer_skipped);
      return;
   }

   if (pan_wddm_kmod_bo_offer(bo->dev, bo, D3DKMT_OFFER_PRIORITY_LOW)) {
      if (++pan_wddm_offer_stats.offered <= PAN_WDDM_OFFER_LOG_FIRST)
         wddm_bo_log_normal("pan_wddm_kmod: bo=%p alloc=0x%x size=%" PRIu64
                            " offered, threshold=%" PRIu64 " (offered %" PRIu64 ")",
                            (void *)bo, bo->handle, bo->size, min_bytes,
                            pan_wddm_offer_stats.offered);
   } else {
      pan_wddm_offer_stats.offer_failed++;
   }
}

/*
 * pan_kmod_ops::bo_make_unevictable 的 WDDM 实现：BO 从缓存取出时调，回 false
 * 时调用方立刻 panfrost_bo_free 这块 BO。
 *
 *   OK                            → true，内容完好
 *   DISCARDED / NOT_COMMITTED     → true，内容按无效处理（缓存取出的 BO 本来
 *                                   就不带内容，调用方当新分配的用）
 *   FAILED                        → false，交给调用方释放
 *
 * 没让出过的 BO（小于阈值、让出被拒）不调内核：它本来就驻留。
 */
bool
pan_wddm_bo_make_unevictable(struct pan_kmod_bo *bo)
{
   enum pan_wddm_kmod_reclaim_result result;

   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return true;

   /* 只有 GPU 地址的分配从不进缓存，也就没让出过；直接按内容完好交出 */
   if (bo->flags & PAN_KMOD_BO_FLAG_GPU_VA_ONLY)
      return true;

   if (!to_wddm_bo(bo)->offered)
      return true;

   result = pan_wddm_kmod_bo_reclaim(bo->dev, bo);
   switch (result) {
   case PAN_WDDM_KMOD_RECLAIM_OK:
      if (++pan_wddm_offer_stats.reclaimed <= PAN_WDDM_OFFER_LOG_FIRST)
         wddm_bo_log_normal("pan_wddm_kmod: bo=%p alloc=0x%x reclaimed, contents intact "
                            "(reclaimed %" PRIu64 ")", (void *)bo, bo->handle,
                            pan_wddm_offer_stats.reclaimed);
      return true;
   case PAN_WDDM_KMOD_RECLAIM_DISCARDED:
   case PAN_WDDM_KMOD_RECLAIM_NOT_COMMITTED:
      /* 两种结果合用一个计数器，日志按名字分开写：上板要能分辨 VidMm 是丢弃了
       * 内容，还是这块分配已经没有提交量 */
      if (++pan_wddm_offer_stats.discarded <= PAN_WDDM_OFFER_LOG_FIRST)
         mesa_loge("pan_wddm_kmod: bo=%p alloc=0x%x size=%" PRIu64
                   " reclaimed with result %s, "
                   "contents are invalid and the BO stays usable (discarded "
                   "%" PRIu64 ")", (void *)bo, bo->handle, bo->size,
                   result == PAN_WDDM_KMOD_RECLAIM_DISCARDED ? "DISCARDED" :
                   "NOT_COMMITTED", pan_wddm_offer_stats.discarded);
      return true;
   case PAN_WDDM_KMOD_RECLAIM_FAILED:
   default:
      /* 失败原因（返回码）已由 pan_wddm_kmod_bo_reclaim 写过，这里只写后果 */
      if (++pan_wddm_offer_stats.reclaim_failed <= PAN_WDDM_OFFER_LOG_FIRST)
         mesa_loge("pan_wddm_kmod: bo=%p alloc=0x%x size=%" PRIu64 " reclaim "
                   "failed, the BO cache frees it (failed %" PRIu64 ")",
                   (void *)bo, bo->handle, bo->size,
                   pan_wddm_offer_stats.reclaim_failed);
      return false;
   }
}

uint64_t
pan_wddm_map_driver_protection(uint32_t bo_flags)
{
   /* RKG_PROT_*（共享头）EXECUTABLE BO 的 GPU 映射写保护（panthor 语义，
    * panthor_kmod.c），其余 NOEXEC；UNCACHED 独立位。KMD 侧
    * RkgPteFromDxgk（driver/paging.c）按位并进 PTE */
   uint64_t prot = 0;

   if (bo_flags & PAN_KMOD_BO_FLAG_EXECUTABLE)
      prot |= RKG_PROT_READONLY;
   else
      prot |= RKG_PROT_NOEXEC;

   if (bo_flags & PAN_KMOD_BO_FLAG_GPU_UNCACHED)
      prot |= RKG_PROT_UNCACHED;

   return prot;
}

/* 驻留取与还的说明行（pan_wddm_bo_first_map_resident 与 pan_wddm_bo_free），各写第一次：
 * 上板时据此看出某块 BO 的驻留归谁，之后的同类情形不再写。 */
static unsigned resid_runtime_skip_logs;  /* 归运行时的 BO 第一次映射不驻留 */
static unsigned resid_kmod_take_logs;     /* 内部 BO 第一次映射时驻留 */

/* BO 第一次 GPU 映射时的驻留，vm_bind 与页表更新的立即映射退路共用。
 *
 * WDDM 分配缺省不驻留。VidMm 对同一设备上的
 * 同一分配只有一个驻留计数，不区分分页队列：每次 MakeResident 加一、每次 Evict
 * 减一 [SDK: shared/d3dukmdt.h 的 D3DDDI_MAKERESIDENT]。所以每个分配的驻留只归一方：
 *   - 带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 的 BO（D3D12 运行时的堆）由运行时在
 *     建立与打开时驻留、应用逐出；kmod 不取引用，否则应用的一次 Evict 只减到 1，
 *     分配一直驻留到销毁。resident 保持假，让出、收回之后再映射也不驻留。
 *   - 其余 BO（kmod 自建与驱动内部的堆）在这里经本 VM 的分页队列驻留一次，
 *     引用随分配销毁归还。
 * 已驻留的 BO 什么都不做。成功（含 STATUS_PENDING）时 *out_fence 是要等的分页点
 * （不驻留时为 0）、回 0 或 PAN_WDDM_NT_PENDING；失败时回内核的码，
 * *out_bytes_to_trim 是内核给出的要让出的字节数，由调用方写原因。 */
NTSTATUS
pan_wddm_bo_first_map_resident(struct pan_wddm_kmod_dev *wdev,
                           struct pan_wddm_kmod_vm *wvm,
                           struct pan_kmod_bo *bo, UINT64 *out_fence,
                           UINT64 *out_bytes_to_trim)
{
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   D3DDDI_MAKERESIDENT mr;
   NTSTATUS nt;

   *out_fence = 0;
   *out_bytes_to_trim = 0;
   if (wbo->resident)
      return 0;

   if (bo->flags & PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY) {
      if (pan_wddm_log_now(&resid_runtime_skip_logs))
         mesa_logi("pan_wddm_kmod: allocation handle=0x%x size=%" PRIu64
                   " is made resident by the D3D12 runtime "
                   "(PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY), the first GPU "
                   "mapping takes no residency reference (later cases are "
                   "not logged)", bo->handle, bo->size);
      return 0;
   }

   memset(&mr, 0, sizeof(mr));
   mr.hPagingQueue = wvm->hPagingQueue;
   mr.NumAllocations = 1;
   mr.AllocationList = (const D3DKMT_HANDLE *)&bo->handle;
   nt = PAN_WDDM_CALL(wdev, make_resident, &mr);
   if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
      *out_bytes_to_trim = mr.NumBytesToTrim;
      return nt;
   }

   *out_fence = mr.PagingFenceValue;
   wbo->resident = true;
   wbo->vm = &wvm->base;
   pan_wddm_kmod_resid_note_resident(&wdev->base, bo);
   if (pan_wddm_log_now(&resid_kmod_take_logs))
      mesa_logi("pan_wddm_kmod: the first GPU mapping of internal allocation "
                "handle=0x%x size=%" PRIu64 " takes a residency reference "
                "through the kmod paging queue, it is released when the "
                "allocation is destroyed (later cases are not logged)",
                bo->handle, bo->size);
   return nt;
}

int
pan_wddm_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
             struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm(vm);
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(vm->dev);
   bool defer = mode == PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT;
   UINT64 max_fence = 0;
   uint32_t i;
   int ret = 0;

   /* /：WDDM 没有异步 VM_BIND，ASYNC（与未知模式）回 -1、日志串不变（bind
    * queue 的同步化在  完成）。DEFER（rk3588gpu-win）只改下方 UNMAP、
    * MAP 照 IMMEDIATE 执行；照 panthor_kmod.c 要求 TRACK_ACTIVITY */
   if (mode != PAN_KMOD_VM_OP_MODE_IMMEDIATE && !defer) {
      mesa_loge("pan_wddm_kmod only supports PAN_KMOD_VM_OP_MODE_IMMEDIATE (mode=%d)",
                (int)mode);
      return -1;
   }
   if (defer && !(vm->flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY)) {
      mesa_loge("PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT requires PAN_KMOD_VM_FLAG_TRACK_ACTIVITY");
      return -1;
   }

   for (i = 0; i < op_count && !ret; i++) {
      switch (ops[i].type) {
      case PAN_KMOD_VM_OP_TYPE_MAP: {
         struct pan_kmod_bo *bo = ops[i].map.bo;
         struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
         D3DDDI_MAPGPUVIRTUALADDRESS m;
         NTSTATUS nt;

         /* rk3588gpu-win：记下这块 BO 映射在哪个 VM——收回的分页 fence 要并进
          * 它的 paging_pending。exclusive_vm 为 NULL 的 BO（共享 / 导入）没有
          * 别的来源，只能在这里记 */
         wbo->vm = vm;

         /*  方向 A（①）PanVK CSF 的 VM 不带 AUTO_VA
          * （panvk_vX_device.c），所有 GPU 映射的 VA 都从 UMD 堆
          * panvk_as_alloc 取显式值——va.start 非 AUTO 时按指定 BaseAddress
          * 映射（① 开发板已验：指定 BaseAddress + OffsetInPages/
          * SizeInPages 子区间被接受且 GPU 访问正确；同一 allocation 可映
          * 多个 VA，ringbuf 双映射 gpu_queue.c 靠这个）。
          * va.start == PAN_KMOD_VM_MAP_AUTO_VA 才 BaseAddress = 0 让 VidMm
          * 选、回填 ops[i].va.start（退路，PanVK v10 不走； 旧行为） */
         uint64_t req_va = ops[i].va.start;
         bool auto_va = req_va == PAN_KMOD_VM_MAP_AUTO_VA;

         memset(&m, 0, sizeof(m));
         m.hPagingQueue = wvm->hPagingQueue;
         m.BaseAddress = auto_va ? 0 : req_va;
         m.hAllocation = (D3DKMT_HANDLE)bo->handle;
         m.OffsetInPages = (UINT)((uint64_t)ops[i].map.bo_offset / PAN_WDDM_PAGESIZE);
         m.SizeInPages = (UINT)(ALIGN_POT(ops[i].va.size, PAN_WDDM_PAGESIZE) /
                                PAN_WDDM_PAGESIZE);
         m.Protection.Write = 1;
         /*  上板返工：D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE.Execute
          * = 1 才允许 GPU 取指（d3dukmdt.h；kmtprobe/kmtsmoke 的 CS 页用
          * protection=0x3 = Write|Execute 一直是通的）。之前写反成"EXECUTABLE
          * 给 0"，dxgkrnl 对 CS 池下发 Pte.NoExecute=1，KMD paging.c 照填
          * XN，第一条 dispatch 的 CS 取指就 PERMISSION_FAULT（status 0x1cb，
          * access 1 = EXECUTE，va 落在 exec 池；31  .1223 那轮） */
         m.Protection.Execute = (bo->flags & PAN_KMOD_BO_FLAG_EXECUTABLE) ? 1u : 0u;
         m.DriverProtection = pan_wddm_map_driver_protection(bo->flags);

         nt = pan_wddm_vm_map(wdev, wvm, &m, auto_va);
         if ((nt != 0 && nt != PAN_WDDM_NT_PENDING) || !m.VirtualAddress) {
            mesa_loge("D3DKMTMapGpuVirtualAddress failed (nt=0x%08lX, handle=%u, "
                      "va=0x%llX, object=allocation size=%" PRIu64 "; live "
                      "allocations made by this device: %d, %" PRId64 " bytes)",
                      (unsigned long)nt, bo->handle, (unsigned long long)req_va,
                      bo->size, (int)p_atomic_read(&wdev->live_bo_count),
                      (int64_t)p_atomic_read(&wdev->live_bo_bytes));
            ret = -1;
            break;
         }

         /* 显式 VA：dxgkrnl 不改址，返回值必须等于请求值，不等说明后端
          * 语义被破坏（UMD 拿到的 GPU 地址会整体错位），按失败处理 */
         if (!auto_va && m.VirtualAddress != req_va) {
            mesa_loge("D3DKMTMapGpuVirtualAddress returned 0x%llX, requested 0x%llX",
                      (unsigned long long)m.VirtualAddress,
                      (unsigned long long)req_va);
            ret = -1;
            break;
         }
         max_fence = MAX2(max_fence, m.PagingFenceValue);

         /* 第一次映射时的驻留（驻留归运行时的 BO 不驻留，见
          * wddm_bo_first_map_resident） */
         {
            UINT64 fence = 0, bytes_to_trim = 0;

            nt = pan_wddm_bo_first_map_resident(wdev, wvm, bo, &fence,
                                            &bytes_to_trim);
            if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
               /* 不带 MustSucceed 的驻留在显存预算不足时以返回码失败，并在
                * NumBytesToTrim 里给出要让出多少字节 [SDK: shared/d3dukmdt.h
                * D3DDDI_MAKERESIDENT]；这一行据此写全。 */
               mesa_loge("D3DKMTMakeResident failed (nt=0x%08lX, handle=%u, "
                         "object=allocation size=%" PRIu64 " NumBytesToTrim=%"
                         PRIu64 "; live allocations made by this device: %d, %"
                         PRId64 " bytes)",
                         (unsigned long)nt, bo->handle, bo->size,
                         (uint64_t)bytes_to_trim,
                         (int)p_atomic_read(&wdev->live_bo_count),
                         (int64_t)p_atomic_read(&wdev->live_bo_bytes));
               ret = -1;
               break;
            }
            max_fence = MAX2(max_fence, fence);
         }

         /* 只有 AUTO 分支回填实际 VA（panthor 后端 auto_va 回填形状，
          * panthor_kmod.c）显式分支 va.start 本来就是请求值 */
         if (auto_va)
            ops[i].va.start = m.VirtualAddress;
         break;
      }

      case PAN_KMOD_VM_OP_TYPE_UNMAP: {
         /* rk3588gpu-win （验收方案 B）DEFER 不 Free、零内核调用，VA 交给随后的
          * DestroyAllocation2 收回（借来导入 BO 不发 Deallocate2，VA 由运行时
          * 关打开侧分配时收回，见 wddm_bo_free 借来分支注）。依据（Map 页 Remarks）API 分配的 VA 随分配销毁释放，
          * 另行 Free 须与销毁同步；Flags 0（AssumeNotInUse=FALSE）时销毁推迟到已排队命令运行完。
          * https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtmapgpuvirtualaddress
          * 前提：gallium 唯一的 DEFER 调用者紧跟最后一次 bo_put（pan_bo.c）引用
          * 计数 > 1 时 VA 只是晚收、不会拆错。未验[推断]VA 在推迟后的真正销毁时才收回，
          * 开发板用 kmtsmoke 忙时销毁实验验 */
         if (defer)
            break;

         /* Size 按映射粒度 4 KiB 取整（Map 建的是整页区间）。落在预留区里的段
          * 按 NoAccess 重新映射，仍留在预留里（wddm_vm_resv_unmap）不能 Free：
          * VidMm 回 0xC000000D，而起点正好是预留起点时会把整段预留连同别的映射
          * 一起放掉。预留只在"第一次映射失败且没有别的 VM 在用"时被放掉，那时
          * 预留区里还没有映射（state UNPROVEN = 没有一次映射成功过），所以不加
          * 锁读状态即可。别的 VM 的映射在它自己的子区间里，本 VM 的堆分不到那
          * 里的地址，解除不会踩到它们。
          * 设备已移除时两条路的失败都按已解除处理、返回 0：地址空间随设备
          * 作废，没有可解除的映射，而上层对 UNMAP 的返回值断言
          * （pan_wddm_kmod_removed_release） */
         const uint64_t unmap_size = ALIGN_POT(ops[i].va.size, PAN_WDDM_PAGESIZE);
         NTSTATUS nt;

         if (wvm->resv.share &&
             p_atomic_read(&wvm->resv.share->state) != PAN_WDDM_VM_RESV_NONE &&
             pan_wddm_vm_resv_covers(wvm, ops[i].va.start, unmap_size)) {
            UINT64 fence = 0;

            nt = pan_wddm_vm_resv_unmap(wdev, wvm, ops[i].va.start, unmap_size, &fence);
            if (!pan_wddm_nt_ok(nt)) {
               ret = -1;
               break;
            }
            max_fence = MAX2(max_fence, fence);
            break;
         }

         /* 不在预留区里的映射是独立的块：FreeGpuVirtualAddress 按起点整块放掉
          * （kmtsmoke k） */
         nt = pan_wddm_free_va(wdev, ops[i].va.start, unmap_size);
         if (nt != 0 &&
             !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_UNMAP, nt,
                                            ops[i].va.start, unmap_size)) {
            mesa_loge("D3DKMTFreeGpuVirtualAddress failed (nt=0x%08lX, va=0x%" PRIx64
                      ", size=0x%" PRIx64 "; VidMm frees whole blocks by their "
                      "start address only)",
                      (unsigned long)nt, (uint64_t)ops[i].va.start, unmap_size);
            ret = -1;
            break;
         }
         break;
      }

      default:
         /* SYNC_ONLY 无对应（等待/信号是上下文级排序点， 接提交时处理） */
         mesa_loge("pan_wddm_kmod doesn't support VM op type %d", (int)ops[i].type);
         ret = -1;
         break;
      }
   }

   /* rk3588gpu-win：不再 CPU 等分页 fence（GPU 忙/挂死时分页包排在未完成批后面，
    * CPU 会拖到批结束或 TDR—— 根因的另一半）只把本批 Map/MakeResident
    * 最大分页点记下，提交前由 GPU 侧等待同步（WDK d3dukmdt.h）。
    * 取最大值一次即可：分页 fence 单调（kmtsmoke  的"取最大后一次
    * 等待"同形态）。批次失败（ret != 0）不记：已成功的映射留着不回滚（下方注），
    * 但没有提交会用到它们——gallium 全是单 op，失败即释放 BO；PanVK bind 队列失败
    * 整批反向 UNMAP 并标 lost（panvk_bind_queue_submit_flush）。 验收勘误：
    * 原注"随下一次成功的 bind / 查询重记"不准——查询不记账；之后任一成功 bind 记的
    * 点按同一分页队列单调 >= 它们，覆盖是顺带的 */
   if (!ret && max_fence)
      pan_wddm_vm_record_paging_fence(wvm, max_fence);

   /* 批内失败时先前已成功的映射留着不回滚：priv_bo 全是单 op（失败时 UMD 走
    * err_return_va/as_free），多 op 批（sparse）的回滚语义归  */
   return ret;
}


#endif /* PAN_WDDM */
