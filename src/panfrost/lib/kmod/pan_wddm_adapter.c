/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * pan_wddm_kmod.c 按职责拆出的适配器模块：适配器识别/枚举与显示适配器查找、
 * 导入共享分配的驻留管理（逐出/重驻留/钉住）与按 LUID 的显存预算采样。
 * 内容自原 pan_wddm_kmod.c L7315-8360 原样搬移（struct pan_wddm_adapter_probe 移入 priv.h）。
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

/* ---- 适配器识别与枚举（#1 / ；kmtsmoke QueryAdapter k） ---- */

/* 认适配器时几类拒绝原因各写第一次，之后只计数（同本文件其它限频写法） */
static unsigned adapter_type_failed_logs;
static unsigned adapter_indirect_logs;
static unsigned adapter_display_only_logs;
static unsigned adapter_zeroed_slot_logs;
static unsigned adapter_open_failed_logs;

/*
 * 先查 KMTQAITYPE_ADAPTERTYPE 才能排除间接显示适配器：内置虚拟显示器的宿主适配器
 * （系统里 IndirectDisplayDevice=1，开发板 type=0x342）对私有查询也回本驱动的应答头
 * 'QKGR'，只看 magic 会把它认成第二块 GPU
 * 类型查询成功且该位置位时
 * 一律排除；查询失败时位域不可读，退回只按 magic 判。
 *
 * 来宾把同一块 GPU 报成本驱动的两条适配器：一条 display=1 render=0、一条
 * render=1 display=0，两条都回 'QKGR'，只看 magic 会让 PanVK 建两个设备
 * 类型值非 0 且
 * RenderSupported=0 的归显示适配器一侧；类型值清零时位域不可读，仍按 magic 认。
 */
enum pan_wddm_kmod_adapter_kind
pan_wddm_kmod_adapter_verdict(NTSTATUS open_nt, NTSTATUS type_nt,
                              const D3DKMT_ADAPTERTYPE *type, NTSTATUS priv_nt,
                              uint32_t reply_magic)
{
   /* 打不开就没有句柄可查：按不是本驱动跳过（曾拿 hAdapter=0 去查询） */
   if (open_nt != 0)
      return PAN_WDDM_ADAPTER_NOT_OURS;

   if (type_nt == 0 && type != NULL && type->IndirectDisplayDevice)
      return PAN_WDDM_ADAPTER_INDIRECT;

   if (priv_nt == 0 && reply_magic == RKG_QAI_PRIV_MAGIC) {
      if (type_nt == 0 && type != NULL && type->Value != 0 &&
          !type->RenderSupported)
         return PAN_WDDM_ADAPTER_OURS_DISPLAY;
      return PAN_WDDM_ADAPTER_OURS;
   }

   return PAN_WDDM_ADAPTER_NOT_OURS;
}


static const char *
wddm_adapter_kind_name(enum pan_wddm_kmod_adapter_kind kind)
{
   switch (kind) {
   case PAN_WDDM_ADAPTER_OURS:
      return "ours";
   case PAN_WDDM_ADAPTER_OURS_DISPLAY:
      return "display-only";
   case PAN_WDDM_ADAPTER_INDIRECT:
      return "indirect";
   case PAN_WDDM_ADAPTER_NOT_OURS:
      return "not ours";
   }
   return "?";
}

/* QAI UMDRIVERPRIVATE：请求头 magic 'QKGR'（共享头），应答头同 magic = 本驱动。
 * WDDM 2.6 下它只当适配器识别用（DEV_QUERY 走 0xC00）。
 * 建/拆路径恒走缺省传输（PAN_WDDM_DEFAULT_XPORT：Windows 档是
 * pan_wddm_xport_kmt，Linux 来宾档是 pan_wddm_xport_dxcore），由调用方传入。
 * 打不开时（open_nt 非 0）不发任何查询：0 句柄查不到东西，只会写出误导的日志。 */
void
pan_wddm_adapter_probe(const struct pan_wddm_xport *xport, NTSTATUS open_nt,
                   D3DKMT_HANDLE hAdapter, uint64_t luid,
                   struct pan_wddm_adapter_probe *p)
{
   uint8_t buf[256];
   RKG_QAI_PRIV_HDR h, reply;
   D3DKMT_QUERYADAPTERINFO q;
   uint32_t luid_hi = (uint32_t)(luid >> 32), luid_lo = (uint32_t)luid;

   memset(p, 0, sizeof(*p));
   p->open_nt = open_nt;
   if (open_nt != 0) {
      p->kind = pan_wddm_kmod_adapter_verdict(open_nt, 0, NULL, 0, 0);
      return;
   }

   /* 类型查询在前：它的结果决定要不要理私有应答头（见上面判定函数的注） */
   memset(&q, 0, sizeof(q));
   q.hAdapter = hAdapter;
   q.Type = KMTQAITYPE_ADAPTERTYPE;
   q.pPrivateDriverData = &p->type;
   q.PrivateDriverDataSize = (UINT)sizeof(p->type);
   p->type_nt = xport->query_adapter_info(NULL, &q);
   if (p->type_nt != 0 && pan_wddm_log_now(&adapter_type_failed_logs))
      mesa_loge("pan_wddm_kmod: KMTQAITYPE_ADAPTERTYPE failed (nt=0x%08lX, "
                "hAdapter=0x%x, luid=%08" PRIX32 ":%08" PRIX32 "); identifying "
                "this adapter by the 'QKGR' reply magic only",
                (unsigned long)p->type_nt, (unsigned)hAdapter, luid_hi, luid_lo);

   memset(buf, 0, sizeof(buf));
   memset(&h, 0, sizeof(h));
   h.Magic = RKG_QAI_PRIV_MAGIC;
   h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
   h.Type = (uint16_t)RKG_QAI_VERSION;
   memcpy(buf, &h, sizeof(h));

   memset(&q, 0, sizeof(q));
   q.hAdapter = hAdapter;
   q.Type = KMTQAITYPE_UMDRIVERPRIVATE;
   q.pPrivateDriverData = buf;
   q.PrivateDriverDataSize = (UINT)sizeof(buf);
   p->priv_nt = xport->query_adapter_info(NULL, &q);

   /* 应答头与请求头分开：查询失败时不能把请求里的 magic 当应答读 */
   memset(&reply, 0, sizeof(reply));
   if (p->priv_nt == 0)
      memcpy(&reply, buf, sizeof(reply));
   p->reply_magic = reply.Magic;

   p->kind = pan_wddm_kmod_adapter_verdict(p->open_nt, p->type_nt, &p->type,
                                           p->priv_nt, p->reply_magic);

   /* 间接显示设备与本驱动的显示侧是正常的识别结论（开发板宿主上常驻虚拟显示器
    * 适配器，来宾里有本驱动的显示侧），写信息级；只有一个也交不出时汇总行才是
    * 错误级 */
   if (p->kind == PAN_WDDM_ADAPTER_INDIRECT &&
       pan_wddm_log_now(&adapter_indirect_logs))
      mesa_logi("pan_wddm_kmod: adapter rejected, it is an indirect display "
                "device (hAdapter=0x%x, luid=%08" PRIX32 ":%08" PRIX32
                ", KMTQAITYPE_ADAPTERTYPE type=0x%lX IndirectDisplayDevice=%u); "
                "its private reply is not trusted",
                (unsigned)hAdapter, luid_hi, luid_lo,
                (unsigned long)p->type.Value,
                (unsigned)p->type.IndirectDisplayDevice);

   if (p->kind == PAN_WDDM_ADAPTER_OURS_DISPLAY &&
       pan_wddm_log_now(&adapter_display_only_logs))
      mesa_logi("pan_wddm_kmod: adapter not given to Vulkan, it is the display "
                "side of our driver (luid=%08" PRIX32 ":%08" PRIX32
                ", KMTQAITYPE_ADAPTERTYPE type=0x%lX RenderSupported=%u "
                "DisplaySupported=%u); only render-capable adapters are used",
                luid_hi, luid_lo, (unsigned long)p->type.Value,
                (unsigned)p->type.RenderSupported,
                (unsigned)p->type.DisplaySupported);
}

/* 逐个识别枚举出的适配器时，每一项交给调用方的访问函数。index 是枚举里的下标，
 * info 是枚举项（NumOfSources 等），luid 是它的 LUID，p 是识别的输入与结论。返回
 * 真表示到此为止，不再看后面的项。 */
typedef bool (*wddm_adapter_visit_fn)(ULONG index, const D3DKMT_ADAPTERINFO *info,
                                      uint64_t luid,
                                      const struct pan_wddm_adapter_probe *p,
                                      void *priv);

/* 枚举并逐个识别适配器（enumerate_adapters 与 find_display_adapter 共用这一段）
 * log_count 为真时写一行枚举出的项数；清零项不打开、不查询；其余项按 LUID 另开
 * 一个句柄识别、识别完关闭；枚举给出的句柄是打开状态，访问完立刻关，提前结束时
 * 没有访问的项也关。返回 0 并写出
 * *out_count（枚举出的项数）D3DKMT 枚举失败回 -1，原因由传输写。 */
static int
wddm_adapter_scan(const struct pan_wddm_xport *xport, bool log_count,
                  wddm_adapter_visit_fn visit, void *priv, ULONG *out_count)
{
   D3DKMT_ADAPTERINFO *adapters = NULL;
   ULONG count = 0, i;
   bool stop = false;

   if (xport->enum_adapters(NULL, &adapters, &count))
      return -1;
   *out_count = count;
   /* 枚举的过程与结论是正常信息，每个进程都会写，用信息级；只有没有可用
    * 适配器时汇总行用错误级（见 pan_wddm_kmod_enumerate_adapters） */
   if (log_count)
      mesa_logi("pan_wddm_kmod: adapter enumeration: %lu adapter(s)",
                (unsigned long)count);

   for (i = 0; i < count; i++) {
      uint64_t luid = luid_to_u64(&adapters[i].AdapterLuid);
      D3DKMT_OPENADAPTERFROMLUID open;
      struct pan_wddm_adapter_probe p;
      NTSTATUS open_nt;

      /* 清零项（hAdapter/LUID 都是 0）不是适配器：不打开、不查询 */
      if (!pan_wddm_kmod_adapter_slot_usable(adapters[i].hAdapter, luid)) {
         if (pan_wddm_log_now(&adapter_zeroed_slot_logs))
            mesa_loge("pan_wddm_kmod: adapter[%lu] is a zeroed entry "
                      "(hAdapter=0, luid=00000000:00000000), skipped without a "
                      "query", (unsigned long)i);
         continue;
      }

      if (!stop) {
         /* 不拿枚举给的句柄查询：按 LUID 自己打开一个（kmtsmoke 同做法），查完
          * 关闭；枚举给的句柄仍是打开状态，在下面关 */
         memset(&open, 0, sizeof(open));
         open.AdapterLuid = adapters[i].AdapterLuid;
         open_nt = xport->open_adapter_from_luid(NULL, &open);
         if (open_nt != 0 && pan_wddm_log_now(&adapter_open_failed_logs)) {
            uint32_t hi = (uint32_t)(luid >> 32), lo = (uint32_t)luid;

            mesa_loge("pan_wddm_kmod: D3DKMTOpenAdapterFromLuid failed for "
                      "adapter[%lu] (luid=%08" PRIX32 ":%08" PRIX32
                      ", nt=0x%08lX); not ours, not queried",
                      (unsigned long)i, hi, lo, (unsigned long)open_nt);
         }

         pan_wddm_adapter_probe(xport, open_nt, open.hAdapter, luid, &p);

         if (open_nt == 0) {
            D3DKMT_CLOSEADAPTER ca = { .hAdapter = open.hAdapter };
            xport->close_adapter(NULL, &ca);
         }

         stop = visit(i, &adapters[i], luid, &p, priv);
      }

      /* 枚举给出的 hAdapter 是打开状态：识别完立刻关（kmtsmoke k） */
      {
         D3DKMT_CLOSEADAPTER ca = { .hAdapter = adapters[i].hAdapter };
         xport->close_adapter(NULL, &ca);
      }
   }

   free(adapters);
   return 0;
}

/* enumerate_adapters 的访问状态：调用方的回调、交出的个数与 LUID 列表（日志用）。 */
struct wddm_enum_visit {
   pan_wddm_kmod_enum_cb cb;
   void *priv;
   ULONG given;
   char given_luids[160];
   size_t off;
};

static bool
wddm_enum_visit(ULONG index, const D3DKMT_ADAPTERINFO *info, uint64_t luid,
                const struct pan_wddm_adapter_probe *p, void *priv)
{
   struct wddm_enum_visit *v = priv;

   (void)info;
   mesa_logi("pan_wddm_kmod: adapter[%lu] luid=%08" PRIX32 ":%08" PRIX32
             " open_nt=0x%08lX type_nt=0x%08lX type=0x%lX render=%u "
             "display=%u soft=%u indirect=%u -> %s, %s",
             (unsigned long)index, (uint32_t)(luid >> 32), (uint32_t)luid,
             (unsigned long)p->open_nt, (unsigned long)p->type_nt,
             (unsigned long)p->type.Value, (unsigned)p->type.RenderSupported,
             (unsigned)p->type.DisplaySupported,
             (unsigned)p->type.SoftwareDevice,
             (unsigned)p->type.IndirectDisplayDevice,
             wddm_adapter_kind_name(p->kind),
             pan_wddm_kmod_adapter_for_vulkan(p->kind)
                ? "given to Vulkan" : "not given to Vulkan");

   if (!pan_wddm_kmod_adapter_for_vulkan(p->kind))
      return false;

   v->given++;
   if (v->off < sizeof(v->given_luids)) {
      int n = snprintf(v->given_luids + v->off, sizeof(v->given_luids) - v->off,
                       "%s%08" PRIX32 ":%08" PRIX32,
                       v->given > 1 ? " " : "", (uint32_t)(luid >> 32),
                       (uint32_t)luid);

      v->off = (n > 0 && (size_t)n < sizeof(v->given_luids) - v->off)
                  ? v->off + (size_t)n : sizeof(v->given_luids);
   }
   return v->cb(luid, v->priv) != 0;
}

int
pan_wddm_kmod_enumerate_adapters_with_xport(const struct pan_wddm_xport *xport,
                                            pan_wddm_kmod_enum_cb cb, void *priv)
{
   struct wddm_enum_visit v;
   ULONG count = 0;

   memset(&v, 0, sizeof(v));
   v.cb = cb;
   v.priv = priv;

   if (wddm_adapter_scan(xport, true, wddm_enum_visit, &v, &count))
      return -1;

   mesa_log(v.given ? MESA_LOG_INFO : MESA_LOG_ERROR, MESA_LOG_TAG,
            "pan_wddm_kmod: %lu of %lu adapter(s) given to Vulkan/OpenGL/OpenCL: %s",
            (unsigned long)v.given, (unsigned long)count,
            v.given ? v.given_luids : "none");
   return 0;
}

int
pan_wddm_kmod_enumerate_adapters(pan_wddm_kmod_enum_cb cb, void *priv)
{
   return pan_wddm_kmod_enumerate_adapters_with_xport(PAN_WDDM_DEFAULT_XPORT,
                                                      cb, priv);
}

/* find_display_adapter 的访问状态与几类结果的限频计数（同一原因只写第一次）。
 * seen 逐台记下看过的适配器（下标、LUID、类型值、识别结论、显示源个数），
 * 找不到时写进原因行：别家适配器与本驱动但没有显示源的两类在识别时不写行，
 * 不记就没有出处。 */
struct wddm_display_visit {
   bool found;
   ULONG index;
   uint64_t luid;
   unsigned num_sources;
   enum pan_wddm_kmod_adapter_kind kind;
   char seen[384];
   size_t off;
};

static unsigned display_adapter_found_logs;
static unsigned display_adapter_none_logs;

static bool
wddm_display_visit(ULONG index, const D3DKMT_ADAPTERINFO *info, uint64_t luid,
                   const struct pan_wddm_adapter_probe *p, void *priv)
{
   struct wddm_display_visit *v = priv;

   if (v->off < sizeof(v->seen)) {
      int n = snprintf(v->seen + v->off, sizeof(v->seen) - v->off,
                       "%sadapter[%lu] luid=%08" PRIX32 ":%08" PRIX32
                       " type=0x%lX %s NumOfSources=%u",
                       v->off ? "; " : "", (unsigned long)index,
                       (uint32_t)(luid >> 32), (uint32_t)luid,
                       (unsigned long)p->type.Value,
                       wddm_adapter_kind_name(p->kind),
                       (unsigned)info->NumOfSources);

      /* 写不下时 off 停在缓冲末尾，原因行带 "(truncated)" */
      v->off = (n > 0 && (size_t)n < sizeof(v->seen) - v->off)
                  ? v->off + (size_t)n : sizeof(v->seen);
   }

   if (!pan_wddm_kmod_adapter_for_display(p->kind,
                                          (unsigned)info->NumOfSources))
      return false;
   v->found = true;
   v->index = index;
   v->luid = luid;
   v->num_sources = (unsigned)info->NumOfSources;
   v->kind = p->kind;
   return true;
}

int
pan_wddm_kmod_find_display_adapter_with_xport(const struct pan_wddm_xport *xport,
                                              uint64_t *luid,
                                              unsigned *num_sources)
{
   struct wddm_display_visit v;
   ULONG count = 0;

   memset(&v, 0, sizeof(v));
   if (wddm_adapter_scan(xport, false, wddm_display_visit, &v, &count))
      return -1;

   if (!v.found) {
      if (pan_wddm_log_now(&display_adapter_none_logs))
         mesa_loge("pan_wddm_kmod: no display adapter of this driver: none of "
                   "%lu adapter(s) is ours (render side or display-only side) "
                   "with NumOfSources > 0; seen: %s%s",
                   (unsigned long)count, v.off ? v.seen : "(no adapter queried)",
                   v.off >= sizeof(v.seen) ? " (truncated)" : "");
      return -ENOENT;
   }

   /* 找到是正常结论（dwm 与每个开多平面的 D3D 程序都会走到），用信息级 */
   if (pan_wddm_log_now(&display_adapter_found_logs))
      mesa_logi("pan_wddm_kmod: display adapter is adapter[%lu] of %lu, luid=%08"
                PRIX32 ":%08" PRIX32 " (%s), NumOfSources=%u",
                (unsigned long)v.index, (unsigned long)count,
                (uint32_t)(v.luid >> 32), (uint32_t)v.luid,
                wddm_adapter_kind_name(v.kind), v.num_sources);
   *luid = v.luid;
   *num_sources = v.num_sources;
   return 0;
}

int
pan_wddm_kmod_find_display_adapter(uint64_t *luid, unsigned *num_sources)
{
   return pan_wddm_kmod_find_display_adapter_with_xport(PAN_WDDM_DEFAULT_XPORT,
                                                        luid, num_sources);
}

/* ------------------------------------------------------------------------
 * 导入共享分配的驻留管理（接线部分）。
 *
 * 判定、LRU 与状态机在 pan_wddm_kmod_resid.c；这里只做三件事：
 *   - 管理器回调：逐出、重新驻留（提交路径记 VM 分页点，视频钉住返回分页栅栏
 *     值）、读 VM 时间线的已完成值；
 *   - 三处入口：提交路径的记录引用、TrimResidencySet、视频映射的钉住；
 *   - 显存预算的采样（D3DKMTQueryVideoMemoryInfo，每秒最多一次）。
 *
 * 安全前提：只逐出"GPU 已完成对它最近一次引用"的对象。完成值取该对象最近引用
 * 所在 VM 的时间线（monitored fence 的 CPU 只读映射，pan_wddm_fence_read），不
 * 进内核。同一 VM 上多个提交上下文的完成顺序不保证，这一条与 BO 空闲的既有
 * 口径相同（见 pan_wddm_kmod.h 的 VM 时间线注）。
 * ------------------------------------------------------------------------ */

/* 同一原因只写第一次全文（"拒绝要写原因"） */
static unsigned resid_evict_absent_logs;     /* 传输没有 evict 入口 */
static unsigned resid_evict_fail_logs;       /* 逐出回其它失败码 */
static unsigned resid_resident_no_vm_logs;   /* 重新驻留找不到 VM */
static unsigned resid_resident_fail_logs;    /* 重新驻留失败 */
static unsigned resid_not_wddm_logs;         /* 参数不是 wddm 设备的 BO */

/* 管理器回调：从本设备的驻留名单逐出一块对象。返回 true 表示它此刻不在名单上
 * 或逐出成功；false 时已写过原因，状态由管理器保持不动。 */
static bool
wddm_resid_evict_obj(void *ctx, void *obj)
{
   struct pan_wddm_kmod_dev *wdev = ctx;
   struct pan_kmod_bo *bo = obj;
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_wddm_evict_args args;
   uint32_t h = bo->handle;
   NTSTATUS nt;

   /* 没有映射过、或已经让出给 VidMm：不在名单上，改状态即可 */
   if (!wbo->resident)
      return true;

   if (wdev->xport->evict == NULL) {
      if (pan_wddm_log_now(&resid_evict_absent_logs))
         mesa_loge("pan_wddm_kmod: residency trim cannot evict (object=allocation "
                   "handle=0x%x size=%" PRIu64 " field=xport->evict): this "
                   "transport has no Evict entry, the allocation stays resident",
                   bo->handle, bo->size);
      return false;
   }

   memset(&args, 0, sizeof(args));
   args.hdevice = wdev->hDevice;
   args.allocation_count = 1;
   args.allocation_list = &h;
   args.flags = 0;   /* EvictOnlyIfNecessary=0, NotWrittenTo=0：必须让出 */
   nt = PAN_WDDM_CALL(wdev, evict, &args);
   if (nt != 0) {
      if (pan_wddm_log_now(&resid_evict_fail_logs))
         mesa_loge("pan_wddm_kmod: Evict failed, the allocation stays resident "
                   "(object=allocation handle=0x%x size=%" PRIu64 " nt=0x%08lX "
                   "NumBytesToTrim=%" PRIu64 ")",
                   bo->handle, bo->size, (unsigned long)nt,
                   args.num_bytes_to_trim);
      return false;
   }

   wbo->resident = false;
   return true;
}

/* 管理器回调（提交路径）重新驻留一块已逐出的对象，分页栅栏值并进它所在 VM 的
 * 分页点（提交路径现有的 GPU 等待覆盖）。 */
static bool
wddm_resid_resident_obj(void *ctx, void *obj)
{
   struct pan_wddm_kmod_dev *wdev = ctx;
   struct pan_kmod_bo *bo = obj;
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_kmod_vm *vm = bo->exclusive_vm ? bo->exclusive_vm : wbo->vm;
   struct pan_wddm_kmod_vm *wvm;
   D3DDDI_MAKERESIDENT mr;
   NTSTATUS nt;

   if (vm == NULL) {
      if (pan_wddm_log_now(&resid_resident_no_vm_logs))
         mesa_loge("pan_wddm_kmod: cannot re-resident an evicted imported allocation "
                   "(object=allocation handle=0x%x size=%" PRIu64 " field=vm): the "
                   "BO has no VM, its paging fence cannot be recorded",
                   bo->handle, bo->size);
      return false;
   }
   wvm = to_wddm_vm(vm);

   memset(&mr, 0, sizeof(mr));
   mr.hPagingQueue = wvm->hPagingQueue;
   mr.NumAllocations = 1;
   mr.AllocationList = (const D3DKMT_HANDLE *)&bo->handle;
   nt = PAN_WDDM_CALL(wdev, make_resident, &mr);
   if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
      if (pan_wddm_log_now(&resid_resident_fail_logs))
         mesa_loge("pan_wddm_kmod: re-resident of an evicted imported allocation "
                   "failed, the batch is dropped (object=allocation handle=0x%x "
                   "size=%" PRIu64 " nt=0x%08lX NumBytesToTrim=%" PRIu64 ")",
                   bo->handle, bo->size, (unsigned long)nt,
                   (uint64_t)mr.NumBytesToTrim);
      return false;
   }

   wbo->resident = true;
   if (mr.PagingFenceValue != 0)
      pan_wddm_vm_record_paging_fence(wvm, mr.PagingFenceValue);
   return true;
}

/* 管理器回调（视频钉住）重新驻留，并用提交路径同一口径把分页栅栏值并入该 BO
 * 所在 VM 的分页点。因为必须把栅栏值记进 VM 的待等点，这次 MakeResident 用该
 * VM 自己的分页队列（与 wddm_resid_resident_obj 相同），不用视频映射那条分页队列
 * （不同的栅栏对象，值不能互相比较）。返回的栅栏与点由调用方（视频映射）CPU 等，
 * 视频提交不经过 VM 分页点的等待。 */
struct wddm_resid_pin_ctx {
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_fence fence;   /* 该 VM 的分页栅栏三件套 */
   uint64_t point;                /* 这次驻留在该栅栏上的点（0 = 不用等） */
};

static bool
wddm_resid_pin_make_resident(void *ctx, void *obj)
{
   struct wddm_resid_pin_ctx *pin = ctx;
   struct pan_kmod_bo *bo = obj;
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_kmod_vm *vm = bo->exclusive_vm ? bo->exclusive_vm : wbo->vm;
   struct pan_wddm_kmod_vm *wvm;
   D3DDDI_MAKERESIDENT mr;
   NTSTATUS nt;

   memset(&pin->fence, 0, sizeof(pin->fence));
   pin->point = 0;

   if (vm == NULL) {
      if (pan_wddm_log_now(&resid_resident_no_vm_logs))
         mesa_loge("pan_wddm_kmod: cannot re-resident a pinned imported allocation "
                   "(object=allocation handle=0x%x size=%" PRIu64 " field=vm): the "
                   "BO has no VM, its paging fence cannot be recorded",
                   bo->handle, bo->size);
      return false;
   }
   wvm = to_wddm_vm(vm);

   memset(&mr, 0, sizeof(mr));
   mr.hPagingQueue = wvm->hPagingQueue;
   mr.NumAllocations = 1;
   mr.AllocationList = (const D3DKMT_HANDLE *)&bo->handle;
   nt = PAN_WDDM_CALL(pin->wdev, make_resident, &mr);
   if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
      if (pan_wddm_log_now(&resid_resident_fail_logs))
         mesa_loge("pan_wddm_kmod: re-resident for a video mapping failed, the "
                   "mapping is refused (object=allocation handle=0x%x size=%" PRIu64
                   " nt=0x%08lX NumBytesToTrim=%" PRIu64 ")",
                   bo->handle, bo->size, (unsigned long)nt,
                   (uint64_t)mr.NumBytesToTrim);
      return false;
   }

   wbo->resident = true;
   if (mr.PagingFenceValue != 0) {
      pan_wddm_vm_record_paging_fence(wvm, mr.PagingFenceValue);
      pin->fence = (struct pan_wddm_fence){
         .handle = wvm->hQueueSync,
         .cpu_va = wvm->fence_cpu,
      };
      pin->point = mr.PagingFenceValue;
   }
   return true;
}

/* 管理器回调：该 VM 时间线的已完成值（CPU 直读 monitored fence，不进内核）。
 * 结构可能正被另一个线程懒建，按值拷一份再读，读不到映射时 pan_wddm_fence_read
 * 回 0（低于任何正常的点，调用方按"未完成"处理）。 */
static uint64_t
wddm_resid_completed_obj(void *ctx, const void *vm)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm((struct pan_kmod_vm *)vm);
   struct pan_wddm_fence fence = wvm->sync.fence;

   (void)ctx;
   return pan_wddm_fence_read(&fence);
}

/* 管理器回调：锁外回调期间保证对象存活。用 BO 自身的引用计数（原子比较交换、
 * 不加锁、不进内核）计数为 0 表示对象正在销毁，管理器跳过它。审查约定见
 * pan_wddm_kmod_resid.h 的锁注——retain 在管理器的状态锁内被调用，而对象销毁
 * 路径（wddm_bo_free）先在同一把锁里注销，所以此时对象内存必然还有效。 */
static bool
wddm_resid_retain_obj(void *ctx, void *obj)
{
   struct pan_kmod_bo *bo = obj;
   int32_t rc = p_atomic_read(&bo->refcnt);

   (void)ctx;
   while (rc > 0) {
      int32_t seen = p_atomic_cmpxchg(&bo->refcnt, rc, rc + 1);

      if (seen == rc)
         return true;
      rc = seen;
   }
   return false;
}

/* 与管理器的 retain 成对使用。在两把锁之外调用，可以触发真正的销毁 */
static void
wddm_resid_release_obj(void *ctx, void *obj)
{
   (void)ctx;
   pan_kmod_bo_put(obj);
}

/* ---- 显存预算样本（本地段组）D3DKMTQueryVideoMemoryInfo，每秒最多一次 ---- */

/* Budget 的取值周期（毫秒），与参考实现的 cBudgetQueryPeriod = 1 s 相同 */
#define PAN_WDDM_RESID_BUDGET_PERIOD_MS 1000u

/* 找本驱动的渲染侧适配器（KMT 枚举 + 'QKGR' 应答），取第一个的 LUID */
struct wddm_resid_budget_visit {
   uint64_t luid;
};

static bool
wddm_resid_budget_visit_adapter(ULONG index, const D3DKMT_ADAPTERINFO *info,
                                uint64_t luid,
                                const struct pan_wddm_adapter_probe *p, void *priv)
{
   struct wddm_resid_budget_visit *v = priv;

   (void)index;
   (void)info;
   if (p->kind != PAN_WDDM_ADAPTER_OURS)
      return false;
   v->luid = luid;
   return true;
}

/* 一次预算样本写一行判定（进程号、适配器 LUID、段组、查询状态、Budget、
 * CurrentUsage、压力、得出的宽限期）设备第一次查询、以后每次查询失败、以及压力
 * 跨过 0.7 门限（升或降）时各写一行，逐次查询不写。失败时预算按 0：压力 0、宽限期
 * 无限。多线程并发采样时至多重写一行，不影响判读。 */
static unsigned long
wddm_resid_budget_pid(void)
{
#ifdef _WIN32
   return (unsigned long)_getpid();
#else
   return (unsigned long)getpid();
#endif
}

static void
wddm_resid_budget_log(struct pan_wddm_kmod_dev *wdev, bool failed,
                      const char *status, uint64_t budget, uint64_t usage)
{
   const double pressure = pan_wddm_resid_pressure(usage, budget);
   const uint64_t grace = pan_wddm_resid_grace_ms(usage, budget);
   const bool over = pressure > 0.7;
   const bool write = !wdev->resid_budget_logged || failed ||
                      over != wdev->resid_budget_over;
   char grace_str[24];

   wdev->resid_budget_logged = true;
   wdev->resid_budget_over = over;

   if (!write)
      return;
   if (grace == PAN_WDDM_RESID_GRACE_INFINITE)
      strcpy(grace_str, "infinite");
   else
      snprintf(grace_str, sizeof(grace_str), "%" PRIu64, grace);
   mesa_logi("pan_wddm_kmod: residency budget sample: pid=%lu "
             "luid=%08" PRIX32 ":%08" PRIX32 " segment_group=0 status=%s "
             "budget=%" PRIu64 " current_usage=%" PRIu64
             " pressure=%.3f grace_ms=%s",
             wddm_resid_budget_pid(),
             (uint32_t)(wdev->resid_adapter_luid >> 32),
             (uint32_t)wdev->resid_adapter_luid, status, budget, usage, pressure,
             grace_str);
}

/* 取一次预算样本。失败时把缓存置 0（宽限期按无限处理，不按老化逐出），同一原因
 * 每个设备只写第一次原因行，样本行按 wddm_resid_budget_log 的条件写。回调传输
 * 没有预算查询入口，这里直接用 KMT 传输：UMD 可以从进程内调 D3DKMT，
 * kmtprobe/kmtsmoke 同一条路。 */
void
pan_wddm_kmod_resid_budget_sample_with_xport(
   struct pan_kmod_dev *dev, const struct pan_wddm_xport *xport, uint64_t now_ms)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_OPENADAPTERFROMLUID open;
   struct pan_wddm_memory_info_args info;
   NTSTATUS nt;

   if (wdev->resid_budget_ms != 0 &&
       now_ms - wdev->resid_budget_ms < PAN_WDDM_RESID_BUDGET_PERIOD_MS)
      return;
   /* 时间先记下：失败时也按"这一秒已经取过"，不会每次提交都重试一次内核调用 */
   wdev->resid_budget_ms = now_ms;

   if (!wdev->resid_adapter_known) {
      struct wddm_resid_budget_visit visit = {0};
      ULONG count = 0;

      if (wddm_adapter_scan(xport, false, wddm_resid_budget_visit_adapter, &visit,
                            &count) || visit.luid == 0) {
         if (pan_wddm_log_now(&wdev->resid_budget_fail_logs))
            mesa_loge("pan_wddm_kmod: residency budget: no render adapter of this "
                      "driver was found (%lu adapter(s) enumerated); the "
                      "pressure-based aging grace period is unbounded until a "
                      "later sample succeeds",
                      (unsigned long)count);
         wdev->resid_budget = 0;
         wdev->resid_usage = 0;
         pan_wddm_resid_note_budget(&wdev->resid, 0, 0, now_ms);
         wddm_resid_budget_log(wdev, true, "no_adapter", 0, 0);
         return;
      }
      wdev->resid_adapter_luid = visit.luid;
      wdev->resid_adapter_known = true;
   }

   memset(&open, 0, sizeof(open));
   u64_to_luid(wdev->resid_adapter_luid, &open.AdapterLuid);
   nt = xport->open_adapter_from_luid(NULL, &open);
   if (nt != 0) {
      if (pan_wddm_log_now(&wdev->resid_budget_fail_logs))
         mesa_loge("pan_wddm_kmod: residency budget: cannot open the adapter "
                   "(luid=%08" PRIX32 ":%08" PRIX32 ", nt=0x%08lX); the "
                   "pressure-based aging grace period is unbounded until a "
                   "later sample succeeds",
                   (uint32_t)(wdev->resid_adapter_luid >> 32),
                   (uint32_t)wdev->resid_adapter_luid, (unsigned long)nt);
      wdev->resid_budget = 0;
      wdev->resid_usage = 0;
      pan_wddm_resid_note_budget(&wdev->resid, 0, 0, now_ms);
      wddm_resid_budget_log(wdev, true, "open_failed", 0, 0);
      return;
   }

   memset(&info, 0, sizeof(info));
   info.hadapter = open.hAdapter;
   nt = xport->query_video_memory_info != NULL
           ? xport->query_video_memory_info(NULL, &info)
           : PAN_WDDM_NT_ENTRY_ABSENT;
   {
      D3DKMT_CLOSEADAPTER ca = { .hAdapter = open.hAdapter };
      xport->close_adapter(NULL, &ca);
   }

   if (nt != 0) {
      if (pan_wddm_log_now(&wdev->resid_budget_fail_logs))
         mesa_loge("pan_wddm_kmod: residency budget: D3DKMTQueryVideoMemoryInfo "
                   "failed (object=process field=MemorySegmentGroup value=0 "
                   "nt=0x%08lX); the pressure-based aging grace period is "
                   "unbounded until a later sample succeeds",
                   (unsigned long)nt);
      wdev->resid_budget = 0;
      wdev->resid_usage = 0;
      pan_wddm_resid_note_budget(&wdev->resid, 0, 0, now_ms);
      wddm_resid_budget_log(wdev, true, "query_failed", 0, 0);
      return;
   }

   wdev->resid_budget = info.budget;
   wdev->resid_usage = info.current_usage;
   pan_wddm_resid_note_budget(&wdev->resid, info.budget, info.current_usage, now_ms);
   wddm_resid_budget_log(wdev, false, "ok", info.budget, info.current_usage);
}

static void
wddm_resid_budget_sample(struct pan_wddm_kmod_dev *wdev, uint64_t now_ms)
{
   pan_wddm_kmod_resid_budget_sample_with_xport(&wdev->base,
                                                PAN_WDDM_DEFAULT_XPORT, now_ms);
}

/* 一次调用共用的一组回调 */
static struct pan_wddm_resid_ops
wddm_resid_ops(struct pan_wddm_kmod_dev *wdev)
{
   return (struct pan_wddm_resid_ops){
      .ctx = wdev,
      .evict = wddm_resid_evict_obj,
      .make_resident = wddm_resid_resident_obj,
      .completed_point = wddm_resid_completed_obj,
      .retain = wddm_resid_retain_obj,
      .release = wddm_resid_release_obj,
   };
}

bool
pan_wddm_kmod_note_resid_ref(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                             uint64_t point)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_kmod_bo *wbo;
   struct pan_kmod_vm *vm;
   uint64_t now_ms;

   if (dev == NULL || bo == NULL)
      return true;
   if (dev->ops != &pan_wddm_kmod_ops) {
      if (pan_wddm_log_now(&resid_not_wddm_logs))
         mesa_loge("pan_wddm_kmod: residency reference ignored (object=bo %p "
                   "field=dev->ops value=%p): not a WDDM device", (void *)bo,
                   (const void *)dev->ops);
      return true;
   }
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return true;

   wbo = to_wddm_bo(bo);
   if (!wbo->resid.linked)
      return true;   /* 不受管（本进程自建的分配） */

   vm = bo->exclusive_vm != NULL ? bo->exclusive_vm : wbo->vm;
   if (vm == NULL)
      return true;   /* 没有映射过，本批不可能引用它 */

   now_ms = os_time_get_nano() / 1000000;
   /* point 是本批的实际信号点（调用方在 VM 同步锁内取得）。这里只记账并标
    * resident_pending，不调内核：重新驻留由调用方随后仍在 VM 同步锁内经
    * pan_wddm_kmod_resid_resolve_ref 落实。记录点大于已完成值，修剪不会选中它。 */
   return pan_wddm_resid_touch(&wdev->resid, &wbo->resid, vm, point, now_ms);
}

bool
pan_wddm_kmod_resid_resolve_ref(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_kmod_bo *wbo;
   struct pan_wddm_resid_ops ops;
   struct pan_wddm_resid_out out = {0};

   if (dev == NULL || bo == NULL)
      return true;
   if (dev->ops != &pan_wddm_kmod_ops)
      return true;
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return true;

   wbo = to_wddm_bo(bo);
   if (!wbo->resid.linked)
      return true;   /* 不受管（本进程自建的分配） */

   /* 调用方持 VM 同步锁：这里经 ops_lock 做 MakeResident，并把返回的分页栅栏值
    * 并进该 BO 所在 VM 的分页点，供提交路径的 GPU 等待覆盖。驻留回调不取 VM 同步
    * 锁，锁序是 VM 同步锁 → ops_lock → 状态锁。失败时原因已由
    * wddm_resid_resident_obj 写出。 */
   ops = wddm_resid_ops(wdev);
   return pan_wddm_resid_resolve(&wdev->resid, &wbo->resid, &ops, &out);
}

/* 本批的记录引用全部做完之后调一次：取一次预算样本并运行老化逐出。调用方在 VM
 * 同步锁释放之后调它（本批的驻留记录已落实），老化逐出的内核调用在 resid 的
 * 锁外；占住 VM 同步锁做 VidMm 调用会挡住其他提交。 */
void
pan_wddm_kmod_resid_age_batch(struct pan_kmod_dev *dev)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_resid_ops ops;
   struct pan_wddm_resid_out out = {0};
   uint64_t now_ms;

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops)
      return;
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return;

   now_ms = os_time_get_nano() / 1000000;
   wddm_resid_budget_sample(wdev, now_ms);
   ops = wddm_resid_ops(wdev);
   pan_wddm_resid_age(&wdev->resid, now_ms, &ops, &out);
}

/* pfnTrimResidencySet：三种请求的入口。日志：前 16 次整行，之后只计数；设备
 * 销毁时的汇总行在 wddm_dev_destroy。 */
void
pan_wddm_kmod_resid_trim(struct pan_kmod_dev *dev, uint32_t flags,
                         uint64_t num_bytes_to_trim, uint32_t *out_evicted,
                         uint64_t *out_evicted_bytes, uint32_t *out_failed)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_resid_ops ops;
   struct pan_wddm_resid_out out = {0};
   uint64_t now_ms;
   uint32_t n;

   if (out_evicted != NULL)
      *out_evicted = 0;
   if (out_evicted_bytes != NULL)
      *out_evicted_bytes = 0;
   if (out_failed != NULL)
      *out_failed = 0;

   if (dev == NULL) {
      if (pan_wddm_log_now(&resid_not_wddm_logs))
         mesa_loge("pan_wddm_kmod: TrimResidencySet ignored (object=device value=NULL "
                   "TrimFlags=0x%x NumBytesToTrim=%" PRIu64 ")", (unsigned)flags,
                   num_bytes_to_trim);
      return;
   }
   if (dev->ops != &pan_wddm_kmod_ops) {
      if (pan_wddm_log_now(&resid_not_wddm_logs))
         mesa_loge("pan_wddm_kmod: TrimResidencySet ignored (object=device %p "
                   "field=dev->ops value=%p TrimFlags=0x%x NumBytesToTrim=%" PRIu64
                   "): not a WDDM device", (void *)dev, (const void *)dev->ops,
                   (unsigned)flags, num_bytes_to_trim);
      return;
   }
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return;   /* Vulkan / D3D12 的设备没有受管对象 */

   now_ms = os_time_get_nano() / 1000000;
   ops = wddm_resid_ops(wdev);
   pan_wddm_resid_trim(&wdev->resid, flags, num_bytes_to_trim, now_ms, &ops, &out);

   /* 前 16 次写整行（标志、NumBytesToTrim、逐出的个数与字节数），之后按 1024 的
    * 倍数补一行累计次数 */
   n = ++wdev->resid_trim_logs;
   if (n <= 16 || (n % 1024) == 0)
      mesa_logi("pan_wddm_kmod: TrimResidencySet #%u (TrimFlags=0x%x "
                "PeriodicTrim=%u RestartPeriodicTrim=%u TrimToBudget=%u "
                "NumBytesToTrim=%" PRIu64 "): evicted=%u bytes=%" PRIu64
                " failed=%u",
                n, (unsigned)flags, (unsigned)(flags & 0x1u),
                (unsigned)((flags >> 1) & 0x1u), (unsigned)((flags >> 2) & 0x1u),
                num_bytes_to_trim, out.evicted, out.bytes, out.failed);

   if (out_evicted != NULL)
      *out_evicted = out.evicted;
   if (out_evicted_bytes != NULL)
      *out_evicted_bytes = out.bytes;
   if (out_failed != NULL)
      *out_failed = out.failed;
}

/* 钉住没有调 MakeResident（对象已在驻留名单上）时补取要等的点。"在名单上"只表示
 * MakeResident 已受理：提交路径的重新驻留（wddm_resid_resident_obj）与第一次映射
 * （wddm_bo_first_map_resident）回 STATUS_PENDING 时同样标为在名单上，分页点只记进
 * 该 BO 所在 VM 的待等点，分页可能还没做完。视频单元不经过 VM 的待等点，所以把
 * 该 VM 尚未完成的待等点交给调用方等（它是该 VM 全部分页点的最大值，可能多等，
 * 不会少等）。BO 不在句柄表里、不受管（不在驻留管理的名单里）或没有 VM 时
 * 不改。 */
static void
wddm_resid_pin_pending_point(struct pan_wddm_kmod_dev *wdev,
                             uint32_t h_allocation,
                             struct wddm_resid_pin_ctx *pin)
{
   struct pan_kmod_dev *dev = &wdev->base;
   struct pan_kmod_vm *vm = NULL;
   struct pan_kmod_bo **slot;
   struct pan_wddm_fence fence;
   uint64_t point = 0;

   /* 句柄表的锁内 BO 不会被销毁（最后一次放抢同一把锁） */
   simple_mtx_lock(&dev->handle_to_bo.lock);
   slot = util_sparse_array_get(&dev->handle_to_bo.array, h_allocation);
   if (slot != NULL && *slot != NULL && to_wddm_bo(*slot)->resid.linked) {
      struct pan_kmod_bo *bo = *slot;

      vm = bo->exclusive_vm ? bo->exclusive_vm : to_wddm_bo(bo)->vm;
   }
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   if (vm != NULL && pan_wddm_kmod_vm_paging_point(vm, &fence, &point)) {
      pin->fence = fence;
      pin->point = point;
   }
}

bool
pan_wddm_kmod_resid_pin(struct pan_kmod_dev *dev, uint32_t h_allocation,
                        struct pan_wddm_fence *out_fence, uint64_t *out_point)
{
   struct pan_wddm_kmod_dev *wdev;
   struct wddm_resid_pin_ctx pin;
   struct pan_wddm_resid_ops ops;
   struct pan_wddm_resid_out out = {0};
   bool ok;

   if (out_fence != NULL)
      memset(out_fence, 0, sizeof(*out_fence));
   if (out_point != NULL)
      *out_point = 0;
   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops)
      return true;
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return true;

   pin = (struct wddm_resid_pin_ctx){ .wdev = wdev };
   ops = (struct pan_wddm_resid_ops){
      .ctx = &pin,
      .make_resident = wddm_resid_pin_make_resident,
      .retain = wddm_resid_retain_obj,
      .release = wddm_resid_release_obj,
   };

   ok = pan_wddm_resid_pin_key(&wdev->resid, h_allocation, &ops, &out);
   if (ok && pin.point == 0)
      wddm_resid_pin_pending_point(wdev, h_allocation, &pin);
   if (out_fence != NULL)
      *out_fence = pin.fence;
   if (out_point != NULL)
      *out_point = pin.point;
   return ok;
}

void
pan_wddm_kmod_resid_unpin(struct pan_kmod_dev *dev, uint32_t h_allocation)
{
   struct pan_wddm_kmod_dev *wdev;

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops)
      return;
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return;

   pan_wddm_resid_unpin_key(&wdev->resid, h_allocation);
}

/* 受管 BO 的 MakeResident 成功（vm_bind 首次映射）之后：标回"在驻留名单上" */
void
pan_wddm_kmod_resid_note_resident(struct pan_kmod_dev *dev,
                                  struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_kmod_bo *wbo;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops)
      return;
   wdev = to_wddm_dev(dev);
   if (!wdev->resid_enabled)
      return;
   wbo = to_wddm_bo(bo);
   if (!wbo->resid.linked)
      return;
   pan_wddm_resid_note_resident(&wdev->resid, &wbo->resid);
}

/* allocator 传 NULL 时的缺省（照 pan_wddm_xport_d3dddi.c 的 _from_rt） */

#endif /* PAN_WDDM */
