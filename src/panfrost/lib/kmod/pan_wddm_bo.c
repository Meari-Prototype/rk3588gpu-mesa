/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * pan_wddm_kmod.c 按职责拆出的 BO 模块：BO 建立（CreateAllocation2 + RKG_ALLOC_PRIV2）、
 * 共享与导入、归属与销毁、CPU 映射（Lock2）、让出/收回适配与提交期拒绝日志。
 * 内容自原 pan_wddm_kmod.c L164-185、L358-363、L1717-1888、L1890-4492 原样搬移。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <assert.h>
#include <errno.h>      /* ENODEV、ETIMEDOUT 返回码 */
#include <inttypes.h>
#include <stdio.h>      /* snprintf：拼拒绝原因与导入日志行 */
#include <stdlib.h>     /* calloc/free：共享私有数据缓冲 */
#include <string.h>

#include "util/os_time.h"   /* os_time_get_nano：分配日志的毫秒时间戳 */
#include "c11/threads.h"    /* mtx_plain：BO 映射锁 */

/* 平台类型、共享契约头、pan_kmod.h、pan_wddm_kmod.h 与驻留管理头都经私有头取 */
#include "pan_wddm_kmod_priv.h"
#include "pan_kmod_backend.h"   /* pan_kmod_bo_init/cleanup、pan_kmod_dev_alloc/free */
/* 两个 Windows 前端共用的共享描述块（只读包含）VK 导入档按它判"布局由描述块
 * 承担"，有合格描述块时头部字段一个都不核 */
#include "pan_wddm_shared_desc.h"
/* 可共享分配的运行时私有数据（导出时写 D3D12 认得的一份，按全局句柄打开时
 * 从中取键控互斥） */
#include "pan_wddm_rt_priv.h"
#include "pan_wddm_keyed_mutex_status.h"   /* 键控互斥 acquire/release 结果分类 */
#include "pan_wddm_rt_version.h"           /* 运行时版本与同族版本记录 */
/* 传输表（struct pan_wddm_xport）与共享、按全局句柄/NT 名字打开、键控互斥的参数结构 */
#include "pan_wddm_xport.h"
/* 共享分配导入（pan_wddm_kmod_bo_import_shared 等本文件定义的入口的原型） */
#include "pan_wddm_shared_import.h"
/* 分配日志（ETW）的登记记录与事件——每个 BO 一条记录。
 * Linux 来宾没有 ETW（也无法链接 advapi32），包含与调用都在 Windows 档。 */
#ifdef _WIN32
#include "pan_wddm_umdetw.h"
#endif

/* D3DKMT_DESTROYALLOCATION2 的 Flags 是 D3DDDICB_DESTROYALLOCATION2FLAGS：32 位的
 * 位域结构，AssumeNotInUse 是 bit0（0x00000001）
 * [SDK: shared/d3dukmdt.h:698-711]；D3DKMT_DESTROYALLOCATION2 的字段次序为
 * hDevice、hResource、phAllocationList、AllocationCount、Flags（64 位 24 字节，
 * 32 位 x86 20 字节）[SDK: shared/d3dkmthk.h:1935-1942]。字段名在下面
 * wddm_destroy_flags_never_in_use 里被引用：头里没有这一项时编译失败，不是运行期才发现。 */
static_assert(sizeof(D3DDDICB_DESTROYALLOCATION2FLAGS) == 4,
              "D3DDDICB_DESTROYALLOCATION2FLAGS 必须是 32 位的标志");
static_assert(sizeof(D3DKMT_DESTROYALLOCATION2) ==
                 4 * sizeof(UINT) + sizeof(const D3DKMT_HANDLE *),
              "D3DKMT_DESTROYALLOCATION2 必须是 hDevice/hResource/phAllocationList/"
              "AllocationCount/Flags 五项（64 位 24 字节 / 32 位 20 字节）");

static D3DDDICB_DESTROYALLOCATION2FLAGS
wddm_destroy_flags_never_in_use(void)
{
   D3DDDICB_DESTROYALLOCATION2FLAGS flags;

   memset(&flags, 0, sizeof(flags));
   flags.AssumeNotInUse = 1;
   return flags;
}

/* 建 BO 时向主机分配器要的对象字节数（见 pan_wddm_kmod_priv.h 的声明）。 */
size_t
pan_wddm_kmod_bo_object_size(void)
{
   return sizeof(struct pan_wddm_kmod_bo);
}
/* ---- rk3588gpu-win：BO 级让出与收回的拒绝日志 ----
 * 同一个原因只写第一次全文，之后只累加计数，不再写日志
 * （"拒绝要写原因"）。计数不加锁：多线程下偶尔多写
 * 一行，不影响判读。逐次的让出 / 收回数量由调用方的计数器出。 */
static unsigned map_while_offered_logs;    /* 让出中又被 mmap */
static unsigned rt_priv_logs;                /* 可共享分配带运行时私有数据 */
static unsigned rt_keyed_malformed_logs;     /* 运行时私有数据的块不合格 */
static unsigned rt_priv_skip_logs;           /* 可共享分配不写运行时私有数据 */
static unsigned rt_priv_align_unknown_logs;  /* 格式块几何未知，资源块 Alignment 写 0 */
static unsigned rt_keyed_no_xport_logs;      /* 传输没有打开键控互斥的入口 */
static unsigned rt_keyed_open_fail_logs;     /* D3DKMTOpenKeyedMutex2 失败 */
static unsigned rt_sync_open_fail_logs;      /* D3DKMTOpenSynchronizationObject 失败 */
/* 系统运行时不在版本表内（表外与读不到），或是同族未核实的修订号而本进程没有
 * 比对一致的结论：导出不写。每次都计，只写第一次 */
static unsigned rt_version_export_logs;
/* 系统运行时不在版本表内，不开键控互斥；或是同族未核实的修订号、按运行时私有
 * 数据打开失败（含传输缺入口）而降级为不带键控互斥导入。每次都计，只写第一次 */
static unsigned rt_version_keyed_logs;
static unsigned rt_family_export_logs;       /* 同族修订号凭比对结论导出 */
static unsigned rt_family_keyed_logs;        /* 同族修订号凭结构校验开键控互斥 */

/*
 * 系统 D3D12 运行时（System32\D3D12Core.dll，32 位进程为 SysWOW64 那一份）在运行时
 * 私有数据的版本表里属于哪一档（pan_wddm_rt_priv_runtime_class）。不是 VERIFIED
 * 时把原因写进 why（版本或读不到的那一步）；*ref 交回核实或同族的那一行，
 * *out_ms、*out_ls 交回读到的版本（读不到为 0），三者都可以为空。第一次调用读文件
 * （pan_wddm_rt_version.h），调用点都不在持锁时。
 * 读版本的 pan_wddm_rt_version.c 要 Windows 的版本资源接口，只在 Windows 档编；
 * Linux 来宾档没有宿主的 D3D12Core.dll 可读，按"读不到版本"回 UNKNOWN 并写明原因。
 */
/* 原因行的长度：两份运行时的路径与说明文字 */
#define WDDM_RT_WHY_BYTES (2u * PAN_WDDM_RT_VERSION_PATH_BYTES + 512u)

#ifndef _WIN32
static enum pan_wddm_rt_runtime_class
wddm_rt_runtime_class(char *why, size_t why_size,
                      const struct pan_wddm_rt_known_runtime **ref,
                      uint32_t *out_ms, uint32_t *out_ls)
{
   if (ref != NULL)
      *ref = NULL;
   if (out_ms != NULL)
      *out_ms = 0;
   if (out_ls != NULL)
      *out_ls = 0;
   snprintf(why, why_size,
            "the version of the D3D12 runtime cannot be read in a Linux guest "
            "(D3D12Core.dll is a host file), the runtime private data format "
            "is treated as not verified");
   return PAN_WDDM_RT_RUNTIME_UNKNOWN;
}

/* 本进程的比对结论：来宾档不编 pan_wddm_rt_version.c，没有结论（PENDING） */
static struct pan_wddm_rt_family_note
wddm_rt_family_get(void)
{
   struct pan_wddm_rt_family_note note;

   memset(&note, 0, sizeof(note));
   return note;
}
#else
/* 另一种位数的那一份在版本表里的档，写进原因行的括号 */
static const char *
wddm_rt_class_text(uint32_t ms, uint32_t ls)
{
   switch (pan_wddm_rt_priv_runtime_class(ms, ls, NULL)) {
   case PAN_WDDM_RT_RUNTIME_VERIFIED:
      return "in the verified table";
   case PAN_WDDM_RT_RUNTIME_SAME_FAMILY:
      return "same family, revision not verified";
   default:
      return "not in the verified table";
   }
}

static enum pan_wddm_rt_runtime_class
wddm_rt_runtime_class(char *why, size_t why_size,
                      const struct pan_wddm_rt_known_runtime **ref,
                      uint32_t *out_ms, uint32_t *out_ls)
{
   const struct pan_wddm_rt_version *v =
      pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_SYSTEM);
   const unsigned bits = (unsigned)(sizeof(void *) * 8);
   const struct pan_wddm_rt_known_runtime *row = NULL;
   enum pan_wddm_rt_runtime_class cls = PAN_WDDM_RT_RUNTIME_UNKNOWN;
   const struct pan_wddm_rt_version *o;
   char other[PAN_WDDM_RT_VERSION_PATH_BYTES + 128];
   int n;

   if (v->found)
      cls = pan_wddm_rt_priv_runtime_class(v->ms, v->ls, &row);
   if (ref != NULL)
      *ref = row;
   if (out_ms != NULL)
      *out_ms = v->found ? v->ms : 0;
   if (out_ls != NULL)
      *out_ls = v->found ? v->ls : 0;
   if (why_size != 0)
      why[0] = '\0';
   if (cls == PAN_WDDM_RT_RUNTIME_VERIFIED)
      return cls;

   /* 打开方的位数不知道：原因行写明本进程按哪一份核，并写出另一种位数的那一份，
    * 不按它取舍（见 pan_wddm_rt_version.h） */
   o = pan_wddm_rt_version_get(PAN_WDDM_RT_VERSION_SYSTEM_OTHER);
   if (o->found)
      snprintf(other, sizeof(other),
               "D3D12 processes of the other bitness load \"%s\" %u.%u.%u.%u "
               "(%s)", o->path, PAN_WDDM_RT_VERSION_PARTS(o->ms, o->ls),
               wddm_rt_class_text(o->ms, o->ls));
   else
      snprintf(other, sizeof(other),
               "the runtime of the other bitness \"%s\" cannot be read (%s "
               "failed, error=%lu)", o->path[0] ? o->path : "D3D12Core.dll",
               o->failed_step ? o->failed_step : "?", o->error);

   if (!v->found)
      n = snprintf(why, why_size,
                   "the version of the system D3D12 runtime \"%s\" cannot be "
                   "read (%s failed, error=%lu)",
                   v->path[0] ? v->path : "D3D12Core.dll",
                   v->failed_step ? v->failed_step : "?", v->error);
   else if (cls == PAN_WDDM_RT_RUNTIME_SAME_FAMILY)
      n = snprintf(why, why_size,
                   "the system D3D12 runtime \"%s\" %u.%u.%u.%u (ms=0x%08X "
                   "ls=0x%08X) is same family as %s, revision not verified",
                   v->path, PAN_WDDM_RT_VERSION_PARTS(v->ms, v->ls),
                   (unsigned)v->ms, (unsigned)v->ls, row->name);
   else
      n = snprintf(why, why_size,
                   "the system D3D12 runtime \"%s\" %u.%u.%u.%u (ms=0x%08X "
                   "ls=0x%08X) is not in the verified table of the runtime "
                   "private data format",
                   v->path, PAN_WDDM_RT_VERSION_PARTS(v->ms, v->ls),
                   (unsigned)v->ms, (unsigned)v->ls);
   if (n > 0 && (size_t)n < why_size)
      snprintf(why + n, why_size - (size_t)n,
               "; this %u-bit process checks the runtime of its own bitness, "
               "and the opening process may be of the other bitness: %s",
               bits, other);
   return cls;
}

static struct pan_wddm_rt_family_note
wddm_rt_family_get(void)
{
   return pan_wddm_rt_family_get();
}
#endif /* _WIN32 */

/*
 * 系统运行时是同族未核实的修订号时，导出可共享分配能不能写运行时私有数据：本进程
 * 的比对结论是 EQUAL、且记下结论时的系统运行时就是现在这一份（ms、ls）才写，写一
 * 次警告行，回真。其余情形（还没有可比对象、比对不同、结论是在另一份系统运行时上
 * 记的）在 why 已有的同族原因之后接上本进程的情形，回假，由调用方照"不写"一支写
 * 原因行。放宽只凭本进程活数据上的逐双字比对，不加别的放行条件（pan_wddm_rt_priv.h
 * 的文件头）。
 */
static bool
wddm_rt_family_allows_export(char *why, size_t why_size, uint32_t ms,
                             uint32_t ls)
{
   const struct pan_wddm_rt_family_note note = wddm_rt_family_get();
   const size_t used = strlen(why);

   if (note.verdict == PAN_WDDM_RT_FAMILY_EQUAL && note.ms == ms &&
       note.ls == ls) {
      if (pan_wddm_log_now(&rt_family_export_logs))
         mesa_logw("pan_wddm_kmod: shared allocations get D3D12 runtime "
                   "private data for an unverified revision: %s; a "
                   "D3D12-created %s imported in this process compared equal "
                   "(%u dwords) (logged once)", why, note.object,
                   (unsigned)note.compared);
      return true;
   }
   if (used + 1 >= why_size)
      return false;
   if (note.verdict == PAN_WDDM_RT_FAMILY_PENDING)
      snprintf(why + used, why_size - used,
               "; no D3D12-created shared object has been compared in this "
               "process yet");
   else if (note.verdict == PAN_WDDM_RT_FAMILY_DIFFERENT)
      snprintf(why + used, why_size - used,
               "; a D3D12-created %s compared different at 0x%03x "
               "(mine=0x%08x runtime=0x%08x)", note.object,
               (unsigned)note.bad_off, (unsigned)note.mine,
               (unsigned)note.theirs);
   else
      snprintf(why + used, why_size - used,
               "; a D3D12-created %s compared equal on system runtime "
               "%u.%u.%u.%u, not on this one", note.object,
               PAN_WDDM_RT_VERSION_PARTS(note.ms, note.ls));
   return false;
}

/* 单测用：两种"版本原因"的累计次数（每次都计，只有第一次写日志）：export_skips
 * 是导出没有写运行时私有数据的次数（表外、读不到，以及同族修订号而本进程没有
 * 比对一致的结论），keyed_skips 是没有按运行时私有数据打开键控互斥的次数（表外、
 * 读不到，以及同族修订号打开失败或传输缺入口而降级） */
void
pan_wddm_kmod_rt_version_skips_for_test(unsigned *export_skips,
                                        unsigned *keyed_skips)
{
   *export_skips = rt_version_export_logs;
   *keyed_skips = rt_version_keyed_logs;
}
/* 驻留取与还的说明行（wddm_bo_first_map_resident 与 wddm_bo_free），各写第一
 * 次：上板时据此看出某块 BO 的驻留归谁，之后的同类情形不再写。 */
static unsigned resid_kmod_release_logs;  /* 取过驻留引用的 BO 销毁 */

/* Unlock2 失败时写原因：第一次写全文，之后每 1024 次写一行累计次数。失败后
 * 映射照旧当作已解除，调用方没有别的补救办法。设备已移除时不写：移除的原因
 * 已经写过一行，此后分配随设备作废，Unlock2 失败是预期结果。 */
static unsigned unlock2_fail_logs;

static void
wddm_log_unlock2_failure(const struct pan_kmod_bo *bo, NTSTATUS nt,
                         const char *when)
{
   if (pan_wddm_kmod_nt_on_removed(to_wddm_dev(bo->dev), nt))
      return;

   const unsigned n = p_atomic_inc_return(&unlock2_fail_logs);

   if (n == 1)
      mesa_loge("pan_wddm_kmod: D3DKMTUnlock2 failed on %s (bo=%p alloc=0x%x "
                "size=%" PRIu64 ", nt=0x%08lX); the CPU mapping is treated "
                "as released, later failures are only counted",
                when, (const void *)bo, bo->handle, bo->size,
                (unsigned long)nt);
   else if ((n % 1024) == 0)
      mesa_loge("pan_wddm_kmod: D3DKMTUnlock2 failed again (nt=0x%08lX), "
                "total %u", (unsigned long)nt, n);
}

/* 丢掉常驻的整 BO Lock2 映射。让出前必做：带映射的分配 VidMm 回
 * 0xC000000D （探针
 * 解除映射再让出就成功，）。Unlock2 之后先前拿到的 CPU 指针立即失效；
 * panfrost 那一层的 `bo->ptr.cpu` 由 BO 缓存放入前清。调用方持映射锁：
 * Unlock2 与清空 cpu_map 之间不能有映射线程读到旧指针。 */
void
pan_wddm_bo_drop_cpu_map_locked(struct pan_wddm_kmod_bo *wbo)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(wbo->base.dev);
   D3DKMT_UNLOCK2 u = {
      .hDevice = wdev->hDevice,
      .hAllocation = (D3DKMT_HANDLE)wbo->base.handle,
   };

   NTSTATUS nt;

   simple_mtx_assert_locked(&wbo->map_lock);
   if (!wbo->cpu_map)
      return;

   nt = PAN_WDDM_CALL(wdev, unlock2, &u);
   if (nt != 0)
      wddm_log_unlock2_failure(&wbo->base, nt, "dropping the CPU mapping");
   wbo->cpu_map = NULL;
}
/* ---- BO：CreateAllocation2 + RKG_ALLOC_PRIV2（48 B，共享头 ；KMD 只收 Version 2） ---- */

/* 一次建分配的私有数据超过一条消息的 128 KB 时写一行原因 */
static unsigned priv_msg_over_logs;

/*
 * 一次建分配的共同部分（不共享与可共享两种建法都走这里）。create_shared 为假
 * 时各字段与引入可共享分配之前逐字节相同：RKG_ALLOC_PRIV2 只随分配走，资源的
 * 私有数据为空、Flags 全 0。为真时另置 CreateResource | CreateShared（要出 NT
 * 句柄时再置 NtSecuritySharing），资源级私有数据挂在这个结构上，成功后 BO 记下
 * 内核回的 32 位资源句柄，最后一次放按资源销毁（见 wddm_bo_free）。
 */
static struct pan_kmod_bo *
wddm_bo_alloc_commit(struct pan_kmod_dev *dev, struct pan_kmod_vm *exclusive_vm,
                     uint64_t size, uint32_t flags, bool create_shared,
                     bool nt_sharing, const void *res_priv,
                     uint32_t res_priv_size, uint32_t *out_global_share,
                     struct pan_kmod_alloc_failure *why)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct pan_wddm_kmod_bo *wbo;
   RKG_ALLOC_PRIV2 priv;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DKMT_CREATEALLOCATION ca;
   uint8_t rt_priv[PAN_WDDM_RT_PRIV_BYTES];
   NTSTATUS nt;

   /* CSF 路径不用 on-fault（只有 arch<=9 的 JM 设备级 tiler heap 用，  #4） */
   if (flags & PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT) {
      mesa_loge("pan_wddm_kmod doesn't support PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT");
      if (why)
         *why = (struct pan_kmod_alloc_failure){
            .reason = PAN_KMOD_ALLOC_FAIL_UNSUPPORTED,
            .what = "PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT",
         };
      return NULL;
   }

   if (!size) {
      mesa_loge("pan_wddm_kmod doesn't support zero-sized BOs");
      if (why)
         *why = (struct pan_kmod_alloc_failure){
            .reason = PAN_KMOD_ALLOC_FAIL_UNSUPPORTED,
            .what = "a zero-sized BO",
         };
      return NULL;
   }

   /* 可共享分配的资源级私有数据是打开方唯一的布局来源（RKG_SURF_PRIV 头部，
    * 通常另接描述块），不能为空、也不能超过打开方接受的上限：写出去再读不回来
    * 分配没有用处 */
   if (create_shared &&
       (res_priv == NULL || res_priv_size < (uint32_t)sizeof(RKG_SURF_PRIV) ||
        res_priv_size > PAN_WDDM_SHARED_PRIV_MAX)) {
      mesa_loge("pan_wddm_kmod_bo_alloc_shared: size=%" PRIu64
                " resource private data=%p size=%u, expected %u..%u bytes "
                "(RKG_SURF_PRIV header plus an optional description)", size,
                res_priv, (unsigned)res_priv_size,
                (unsigned)sizeof(RKG_SURF_PRIV),
                (unsigned)PAN_WDDM_SHARED_PRIV_MAX);
      if (why)
         *why = (struct pan_kmod_alloc_failure){
            .reason = PAN_KMOD_ALLOC_FAIL_UNSUPPORTED,
            .what = "the resource private data of a shared allocation",
         };
      return NULL;
   }

   wbo = pan_kmod_dev_alloc(dev, sizeof(*wbo));
   if (!wbo) {
      pan_wddm_log_host_alloc_failure("pan_wddm_kmod_bo", sizeof(*wbo));
      if (why)
         *why = (struct pan_kmod_alloc_failure){
            .reason = PAN_KMOD_ALLOC_FAIL_HOST_MEMORY,
            .what = "pan_wddm_kmod_bo",
            .host_size = sizeof(*wbo),
         };
      return NULL;
   }
   /* 映射锁在 wddm_bo_free 里销毁；下面建分配失败时直接释放结构，锁没有用过 */
   simple_mtx_init(&wbo->map_lock, mtx_plain);

   /* flag 映射（#4）：私有位由 pan_wddm_kmod_alloc_priv_flags 换算，与单测同一份
    *   NO_MMAP                    → F_NO_CPU_VISIBLE（UMD 不会 Lock2，wddm.h）
    *   GPU_UNCACHED               → F_UNCACHED（GPU 侧 UNCACHED；映射时另配 RKG_PROT_UNCACHED）
    *   WB_MMAP、WB_MMAP_COHERENT  → F_CPU_CACHED（内核按 Cached 建分配，Lock2 的 CPU
    *                                映射是可缓存内存，一致性由 VidMm 负责）
    *   exclusive_vm               → F_EXCLUSIVE 恒不置、ExclusiveVmSeq = 0（⑥，WDDM 无 VM 代号）
    */
   memset(&priv, 0, sizeof(priv));
   priv.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv.Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   priv.Base.Flags = pan_wddm_kmod_alloc_priv_flags(flags);
   priv.Size = size;
   priv.Alignment = 0;   /* 0 = 4 KiB（wddm.h） */

   memset(&ai, 0, sizeof(ai));
   ai.pPrivateDriverData = &priv;
   ai.PrivateDriverDataSize = (UINT)sizeof(priv);

   memset(&ca, 0, sizeof(ca));
   ca.hDevice = wdev->hDevice;
   ca.NumAllocations = 1;
   ca.pAllocationInfo2 = &ai;

   if (create_shared) {
      /* Flags 是 32 位位域结构（没有 .Value），逐位置位。资源级私有数据挂在
       * 本结构上（分配级的是 ai.pPrivateDriverData）。不带 NtSecuritySharing 时
       * 内核回匿名全局句柄（hGlobalShare），带上时只出 NT 句柄。 */
      ca.Flags.CreateResource = 1;
      ca.Flags.CreateShared = 1;
      ca.Flags.NtSecuritySharing = nt_sharing ? 1 : 0;
      ca.pPrivateDriverData = res_priv;
      ca.PrivateDriverDataSize = res_priv_size;

      /* 资源级私有数据带合格的描述块时，另写一份 D3D12 运行时认得的运行时私有
       * 数据：D3D12 的 OpenSharedHandle 按它判定打开成堆还是资源，没有它时把
       * 分配当作二维纹理、按 ID3D12Heap 打开回 E_NOINTERFACE（格式与依据见
       * pan_wddm_rt_priv.h）。只带头部的资源级私有数据不写（打开方按头部认的是
       * D3D 用户态驱动建的纹理）。
       *
       * 格式只对版本表里的运行时核实过：系统运行时核实过时照写；同族未核实的
       * 修订号只在本进程比对一致时写（wddm_rt_family_allows_export）；表外与读
       * 不到时不写。不写时分配照建、导出仍然成功（Vulkan 之间与资源级私有数据的
       * 读者不受影响），写一行原因 */
      char rt_why[WDDM_RT_WHY_BYTES];
      uint32_t rt_ms = 0, rt_ls = 0;
      bool rt_write = false;
      const bool desc_ok =
         res_priv_size >= PAN_WDDM_SHARED_PRIV_BYTES &&
         pan_wddm_shared_desc_check(
            (const uint8_t *)res_priv + PAN_WDDM_SHARED_HEAD_BYTES,
            res_priv_size - PAN_WDDM_SHARED_HEAD_BYTES, size, NULL, NULL, NULL);

      if (desc_ok) {
         switch (wddm_rt_runtime_class(rt_why, sizeof(rt_why), NULL, &rt_ms,
                                       &rt_ls)) {
         case PAN_WDDM_RT_RUNTIME_VERIFIED:
            rt_write = true;
            break;
         case PAN_WDDM_RT_RUNTIME_SAME_FAMILY:
            rt_write = wddm_rt_family_allows_export(rt_why, sizeof(rt_why),
                                                    rt_ms, rt_ls);
            break;
         default:
            break;
         }
      }
      if (desc_ok && !rt_write) {
         if (pan_wddm_log_now(&rt_version_export_logs))
            mesa_loge("pan_wddm_kmod: shared allocation size=%" PRIu64
                      " gets no D3D12 runtime private data: %s; D3D12 "
                      "OpenSharedHandle of this allocation returns "
                      "E_NOINTERFACE for ID3D12Heap and an empty description "
                      "for ID3D12Resource, Vulkan imports are not affected "
                      "(later cases are not logged)", size, rt_why);
      } else if (desc_ok) {
         /* 资源级私有数据是调用方的字节，不保证按结构对齐，拷到局部结构再读 */
         struct pan_wddm_shared_desc desc;
         int packed;

         memcpy(&desc, (const uint8_t *)res_priv + PAN_WDDM_SHARED_HEAD_BYTES,
                sizeof(desc));
         packed = pan_wddm_rt_priv_pack(&desc, nt_sharing, rt_priv,
                                        sizeof(rt_priv));
         if (packed) {
            ca.pPrivateRuntimeData = rt_priv;
            ca.PrivateRuntimeDataSize = (UINT)sizeof(rt_priv);
            /* 资源块的 Alignment 只因格式的块几何未知而写 0（缺省对齐总是有效的
             * 描述，打开仍然成功）写出格式值，便于补全块几何表 */
            if ((packed & PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN) &&
                pan_wddm_log_now(&rt_priv_align_unknown_logs))
               mesa_logw("pan_wddm_kmod: shared texture size=%" PRIu64
                         " %ux%u DXGI format %u: block geometry unknown, D3D12 "
                         "runtime private data writes resource Alignment=0 "
                         "(default alignment) instead of 4096 (later cases "
                         "are not logged)", size, (unsigned)desc.width,
                         (unsigned)desc.height, (unsigned)desc.format);
            if (pan_wddm_log_now(&rt_priv_logs))
               mesa_logi("pan_wddm_kmod: shared allocation size=%" PRIu64
                         " carries %u bytes of D3D12 runtime private data "
                         "(heap %" PRIu64 " bytes, D3D12 opens it as %s; "
                         "later cases are not logged)", size,
                         (unsigned)sizeof(rt_priv), desc.heap_byte_size,
                         pan_wddm_rt_priv_desc_is_texture(&desc)
                            ? "an ID3D12Resource"
                            : "an ID3D12Heap");
         } else if (pan_wddm_log_now(&rt_priv_skip_logs)) {
            /* 描述块不带资源（只建堆的描述块；PanVK 导出不论大小都写覆盖整个堆
             * 缓冲，缓冲大小记在 64 位的 buffer_byte_size）D3D12 用户态驱动
             * 按"描述块不带资源"拒绝打开，写了运行时私有数据也打不开 */
            mesa_loge("pan_wddm_kmod: shared allocation size=%" PRIu64
                      " gets no D3D12 runtime private data: its description "
                      "block carries no resource (flags=0x%x, heap %" PRIu64
                      " bytes), so D3D12 cannot open it (later cases are not "
                      "logged)", size, (unsigned)desc.flags,
                      desc.heap_byte_size);
         }
      }
   }

   /* 本次的私有数据是一个分配 48 B，到不了 128 KB 的消息上限，所以不
    * 拆分；超过时写一行原因照原样调用。上限与字段表见
    * rk3588gpu-win/docs/virtualization/kmd-pv/submit-private/design.md */
   if (pan_wddm_priv_msg_over(ca.NumAllocations, ai.PrivateDriverDataSize,
                              ca.PrivateDriverDataSize) &&
       pan_wddm_log_now(&priv_msg_over_logs)) {
      mesa_loge("pan_wddm_kmod: CreateAllocation private data is %" PRIu64
                " bytes, over the 128 KB message limit (NumAllocations=%u, "
                "per-allocation %u B, resource %u B); sending it as-is",
                pan_wddm_priv_msg_bytes(ca.NumAllocations,
                                        ai.PrivateDriverDataSize,
                                        ca.PrivateDriverDataSize),
                (unsigned)ca.NumAllocations,
                (unsigned)ai.PrivateDriverDataSize,
                (unsigned)ca.PrivateDriverDataSize);
   }

   nt = PAN_WDDM_CALL(wdev, create_allocation2, &ca);
   if (nt != 0 || !ai.hAllocation) {
      /* 显存或内核内存不足时这一行要能定位：申请的字节数、标志，以及本设备
       * 当时还持有的分配。 */
      mesa_loge("D3DKMTCreateAllocation2 failed (nt=0x%08lX, object=allocation "
                "size=%" PRIu64 " flags=0x%x; live allocations made by this "
                "device: %d, %" PRId64 " bytes)",
                (unsigned long)nt, size, flags,
                (int)p_atomic_read(&wdev->live_bo_count),
                (int64_t)p_atomic_read(&wdev->live_bo_bytes));
      pan_kmod_dev_free(dev, wbo);
      if (why)
         *why = (struct pan_kmod_alloc_failure){
            .reason = PAN_KMOD_ALLOC_FAIL_OS_STATUS,
            .what = "D3DKMTCreateAllocation2",
            .os_status = (uint32_t)nt,
         };
      return NULL;
   }

   /* CreateResource 建成的资源必须回资源句柄：最后一次放按它销毁，导出与取全局
    * 句柄也都要它。没回就按句柄表销毁刚建的分配，不留给调用方 */
   if (create_shared && !ca.hResource) {
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = wdev->hDevice,
                                       .phAllocationList =
                                          (const D3DKMT_HANDLE *)&ai.hAllocation,
                                       .AllocationCount = 1 };
      /* 刚建、既没映射进 VM 也没提交过（hResource 都没回来）：不等排队的命令
       * （同 bo_free 的"从未用过"一档）。 */
      da.Flags = wddm_destroy_flags_never_in_use();
      NTSTATUS dnt = PAN_WDDM_CALL(wdev, destroy_allocation2, &da, 0);

      mesa_loge("D3DKMTCreateAllocation2 returned no resource handle for a shared "
                "allocation (nt=%d, hAllocation=%u, size=%" PRIu64
                ", flags=0x%x, nt_sharing=%d); destroying the allocation by "
                "handle list (nt=0x%08lX)", (int)nt, (unsigned)ai.hAllocation,
                size, flags, (int)nt_sharing, (unsigned long)dnt);
      pan_kmod_dev_free(dev, wbo);
      if (why)
         *why = (struct pan_kmod_alloc_failure){
            .reason = PAN_KMOD_ALLOC_FAIL_OS_STATUS,
            .what = "D3DKMTCreateAllocation2 (shared resource without hResource)",
            .os_status = 0,
         };
      return NULL;
   }

   wbo->counted = true;
   p_atomic_add(&wdev->live_bo_bytes, (int64_t)size);
   p_atomic_inc(&wdev->live_bo_count);

   /* 一致性判别实验 zeroed：读系统回填的 Zeroed 位。本函数建分配时不置
    * AllowNotZeroed（上面整个 ca 清零后只置共享三位），系统应给零页 */
   if (pan_wddm_coh_diag_zeroed_enabled())
      pan_wddm_coh_diag_note_zeroed(wdev, (uint32_t)ai.hAllocation, size, flags,
                                ca.Flags.Zeroed != 0);

   /* panthor 的"非 exclusive BO 建 syncobj"分支无对应：Win 下 PanVK 的 BO 全绑
    * 逻辑设备 VM、导出已禁（#4/#6/#7） */
   pan_kmod_bo_init(&wbo->base, dev, exclusive_vm, size, flags, (uint32_t)ai.hAllocation);

   /* 可共享分配：归属改为按资源销毁，记下内核回的两个共享结果 */
   if (create_shared) {
      wbo->origin = PAN_WDDM_BO_CREATED_SHARED;
      wbo->h_kmt_resource = ca.hResource;
      wbo->shared_nt = nt_sharing;
      if (out_global_share != NULL)
         *out_global_share = (uint32_t)ca.hGlobalShare;
   }

   /* 建分配成功后登记这条映射（事件 1） */
   pan_wddm_bo_map(wbo);

   return &wbo->base;
}

/* 不共享的建法：参数与私有数据同引入可共享分配之前 */
struct pan_kmod_bo *
pan_wddm_bo_alloc(struct pan_kmod_dev *dev, struct pan_kmod_vm *exclusive_vm,
              uint64_t size, uint32_t flags, struct pan_kmod_alloc_failure *why)
{
   return wddm_bo_alloc_commit(dev, exclusive_vm, size, flags, false, false,
                               NULL, 0, NULL, why);
}

/* rk3588gpu-win：关掉本进程按 NT 句柄打开出来的资源（不销毁 D3D 侧的分配）。
 * D3DKMTDestroyAllocation2 带 hResource、句柄表为空 = 按资源关，dxgkrnl 对这次
 * 打开发 CloseAllocation。
 * 第三参是回调传输的运行时资源句柄：KMT 传输忽略它，回调侧按它释（只有
 * KMT 传输能走到这里，回调传输没有打开入口）。 */
static void
wddm_close_opened_resource(struct pan_wddm_kmod_dev *wdev,
                           D3DKMT_HANDLE h_resource)
{
   D3DKMT_DESTROYALLOCATION2 da;
   NTSTATUS nt;

   if (!h_resource)
      return;

   memset(&da, 0, sizeof(da));
   da.hDevice = wdev->hDevice;
   da.hResource = h_resource;
   nt = PAN_WDDM_CALL(wdev, destroy_allocation2, &da, (uint64_t)h_resource);
   if (nt != 0 &&
       !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_ALLOCATION, nt,
                                      h_resource, 0)) {
      mesa_loge("D3DKMTDestroyAllocation2 (close opened resource) failed "
                "(nt=0x%08lX, hResource=%u)", (unsigned long)nt,
                (unsigned)h_resource);
   }
}

/* rk3588gpu-win：关掉一次打开另外拿到的键控互斥与同步对象句柄。
 *
 * 两个句柄各有一个销毁入口：键控互斥用 D3DKMTDestroyKeyedMutex
 * [SDK: d3dkmthk.h]，同步对象用 D3DKMTDestroySynchronizationObject
 * [SDK: d3dkmthk.h]。它们按进程的句柄各算各的，关资源
 * （DestroyAllocation2 带 hResource）不代关，所以最后一次放 BO 时自己关。
 *
 * 开发板带键控互斥的导入回了 hKeyedMutex=0x400014C0、hSyncObject=0x40001500
 * 不带
 * 键控互斥的资源（WSI 的交换链纹理）两个都是 0，这里什么都不做。
 *
 * 失败只写一行原因（对象、句柄、返回码），不重试：句柄可能已经无效。两个
 * 句柄各自计数，同一个原因只写第一次。两个句柄取值相同时是同一个句柄，
 * 只关一次（开发板两个值不同，见上）。
 */
static unsigned keyed_close_ok_logs;     /* 第一次关掉键控互斥写一行 */
static unsigned sync_close_ok_logs;      /* 第一次关掉同步对象写一行 */
static unsigned keyed_close_fail_logs;   /* 键控互斥关不掉 */
static unsigned sync_close_fail_logs;    /* 同步对象关不掉 */
static unsigned keyed_close_no_xport_logs; /* 传输没有键控互斥的销毁入口 */
static unsigned sync_close_no_xport_logs;  /* 传输没有同步对象的销毁入口 */

static void
wddm_close_shared_sync(struct pan_wddm_kmod_dev *wdev, D3DKMT_HANDLE h_resource,
                       D3DKMT_HANDLE h_keyed_mutex, D3DKMT_HANDLE h_sync_object)
{
   if (h_keyed_mutex) {
      D3DKMT_DESTROYKEYEDMUTEX d = { .hKeyedMutex = h_keyed_mutex };
      NTSTATUS nt = 0;

      if (!wdev->xport->destroy_keyed_mutex) {
         if (pan_wddm_log_now(&keyed_close_no_xport_logs))
            mesa_loge("destroy_keyed_mutex: this transport has no entry, the "
                      "keyed mutex stays open (hKeyedMutex=%u, hResource=%u)",
                      (unsigned)h_keyed_mutex, (unsigned)h_resource);
      } else {
         nt = PAN_WDDM_CALL(wdev, destroy_keyed_mutex, &d);
         if (nt != 0) {
            if (pan_wddm_log_now(&keyed_close_fail_logs))
               mesa_loge("D3DKMTDestroyKeyedMutex failed (nt=0x%08lX, "
                         "hKeyedMutex=%u, hResource=%u); the handle stays open",
                         (unsigned long)nt, (unsigned)h_keyed_mutex,
                         (unsigned)h_resource);
         } else if (pan_wddm_log_now(&keyed_close_ok_logs)) {
            mesa_logi("pan_wddm_kmod: closed the keyed mutex of the opened "
                      "shared resource (hKeyedMutex=%u, hResource=%u)",
                      (unsigned)h_keyed_mutex, (unsigned)h_resource);
         }
      }
   }

   if (h_sync_object && h_sync_object != h_keyed_mutex) {
      D3DKMT_DESTROYSYNCHRONIZATIONOBJECT d = { .hSyncObject = h_sync_object };
      NTSTATUS nt = 0;

      if (!wdev->xport->destroy_synchronization_object) {
         if (pan_wddm_log_now(&sync_close_no_xport_logs))
            mesa_loge("destroy_synchronization_object: this transport has no "
                      "entry, the sync object stays open (hSyncObject=%u, "
                      "hResource=%u)", (unsigned)h_sync_object,
                      (unsigned)h_resource);
      } else {
         nt = PAN_WDDM_CALL(wdev, destroy_synchronization_object, &d);
         if (nt != 0) {
            if (pan_wddm_log_now(&sync_close_fail_logs))
               mesa_loge("D3DKMTDestroySynchronizationObject failed "
                         "(nt=0x%08lX, hSyncObject=%u, hResource=%u); the "
                         "handle stays open", (unsigned long)nt,
                         (unsigned)h_sync_object, (unsigned)h_resource);
         } else if (pan_wddm_log_now(&sync_close_ok_logs)) {
            mesa_logi("pan_wddm_kmod: closed the sync object of the opened "
                      "shared resource (hSyncObject=%u, hResource=%u)",
                      (unsigned)h_sync_object, (unsigned)h_resource);
         }
      }
   }
}

void
pan_wddm_bo_free(struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(bo->dev);

   /* 先解除映射（事件 3，参数与建立时相同），再动分配——写事件时句柄
    * 仍然有效。这一段只碰登记表（它自己的锁），不增减内核调用、不改下面的
    * 次序：Unlock2 →（自有 / CREATED 时）Deallocate2，与登记表无关。
    * Linux 来宾没有 ETW，登记表不存在，跳过。 */
#ifdef _WIN32
   pan_wddm_umdetw_unmap(&wbo->umdetw);
#endif

   /* 先把它从驻留管理里摘掉（此后的逐出请求不再看到它），再
    * 动内核对象。 */
   if (wdev->resid_enabled && wbo->resid.linked)
      pan_wddm_resid_unregister(&wdev->resid, &wbo->resid);

   /* 第一次映射时取的驻留引用不单独 Evict：分配销毁（或打开句柄关闭）时
    * VidMm 一并去掉。驻留归运行时的 BO 没有这份引用，resident 恒假。 */
   if (wbo->resident && pan_wddm_log_now(&resid_kmod_release_logs))
      mesa_logi("pan_wddm_kmod: allocation handle=0x%x size=%" PRIu64
                " is released by kmod, the residency reference taken at its "
                "first GPU mapping is dropped when the allocation is destroyed "
                "or its open handle is closed (later cases are not logged)",
                bo->handle, bo->size);

   /* 先解 Lock2 引用再销毁（bo_mmap 缓存的映射在这里统一 Unlock2；失败时写
    * 原因，映射照旧当作已解除）。这段在 wddm_bo_drop_cpu_map_locked 里：让出
    * 路径也要丢同一层映射，两处共用一份。最后一次放之后没有别的线程持有这块
    * BO，取锁只为满足那个函数的前提，不会等待。 */
   simple_mtx_lock(&wbo->map_lock);
   pan_wddm_bo_drop_cpu_map_locked(wbo);
   simple_mtx_unlock(&wbo->map_lock);

   if (wbo->counted) {
      p_atomic_add(&wdev->live_bo_bytes, -(int64_t)bo->size);
      p_atomic_dec(&wdev->live_bo_count);
   }

   pan_kmod_bo_cleanup(bo);

   /* rk3588gpu-win：三态销毁（enum pan_wddm_bo_origin）。
    *
    * 借来：只有上面的 Unlock2，不 Deallocate，也不显式 FreeGpuVirtualAddress
    * （借来 BO 的 VA 不在这里 Free，交给运行时关打开侧分配时回收）。原因：gallium 拆序
    * 是 DEFER UNMAP（零内核调用）后紧跟最后一次 bo_put，而 bo_put 可能落在批次
    * 刚提交、GPU 还在访问本 BO 的时候（不加 GPU 等待）。按
    * pfnFreeGpuVirtualAddressCb：UMD 必须保证正在渲染用的分配没有映射在被 Free
    * 区间上，且 Free 返回后该区间立刻可以被新映射占用——立即 Free 会让未完成的
    * GPU 访问落到未映射或别的 BO 的页上，比自建 BO（VA 随 Deallocate2 的推迟
    * 销毁一起回收）更差；bo_put 若晚于运行时关句柄，还会 Free 掉已被别人复用的
    * VA。借来 BO 的 VA 交给运行时关打开侧分配时一起回收（参考
    * D3DKMTMapGpuVirtualAddress："The GPU VA range, which is allocated by the
    * API, is freed when the allocation ... is destroyed"；"关打开侧句柄即算
    * destroyed"是推断， 上板用开 / 关循环核 VA 不涨）。
    *
    * 自有 / CREATED：Deallocate2（Flags 0：VidMm 等已排队命令运行完再毁，VA 随
    * 分配一起回收， DEFER 方案的前提） */
   if (wbo->origin == PAN_WDDM_BO_IMPORTED_OPENED) {
      /* 打开档——只关本进程这次的打开句柄，不调 Deallocate2 按句柄表
       * 销毁（那会毁掉 D3D 侧还在用的分配）。
       * 先关键控互斥与同步对象这两个按进程计的句柄，再关资源句柄；
       * 关资源不代关它们（见 wddm_close_shared_sync 的注） */
      wddm_close_shared_sync(wdev,
                             (D3DKMT_HANDLE)(uintptr_t)wbo->h_rt_resource,
                             wbo->h_keyed_mutex, wbo->h_sync_object);
      wddm_close_opened_resource(wdev, (D3DKMT_HANDLE)(uintptr_t)wbo->h_rt_resource);
   } else if (wbo->origin == PAN_WDDM_BO_CREATED_SHARED) {
      /* 可共享分配：按资源销毁。D3DKMTDestroyAllocation2 的 hResource 非 0 时
       * AllocationCount 与 phAllocationList 都被忽略，dxgkrnl 回收这个资源的
       * 全部与它的 GPU 地址 [SDK: shared/d3dkmthk.h]。 */
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = wdev->hDevice,
                                       .hResource = wbo->h_kmt_resource };
      NTSTATUS nt = PAN_WDDM_CALL(wdev, destroy_allocation2, &da, 0);

      if (nt != 0 &&
          !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_ALLOCATION, nt,
                                         wbo->h_kmt_resource, bo->size))
         mesa_loge("D3DKMTDestroyAllocation2 failed (nt=0x%08lX, hResource=%u, "
                   "size=%" PRIu64 ", a shared allocation)",
                   (unsigned long)nt, (unsigned)wbo->h_kmt_resource, bo->size);
   } else if (wbo->origin != PAN_WDDM_BO_IMPORTED_BORROWED) {
      /* 自有（带 h_rt_resource）按资源销毁：运行时忽略句柄表
       * 传 NULL 的
       * 句柄表；CREATED、"自有但没给 h_rt_resource"（设备分配被导入的退路）与
       * 句柄已被忘掉的自有 BO（pan_wddm_kmod_dev_forget_rt_resource）按句柄表 */
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = wdev->hDevice };
      uint64_t hres = 0;
      NTSTATUS nt;

      bool rt_locked = false;

      if (wbo->origin == PAN_WDDM_BO_IMPORTED_OWNED) {
         /* 读句柄、摘链与按句柄发 Deallocate2 在同一把锁里：忘掉句柄的线程
          * （槽的 DestroyResource 返回之前）要么先改完（这里读到空、按句柄表），
          * 要么等这次 Deallocate2 发完才返回，运行时不会在两者之间回收句柄。
          * 锁里只调传输层的销毁回调，回调不回到本驱动的入口，不形成锁环；
          * 设备移除的判定与日志在锁外。 */
         simple_mtx_lock(&wdev->rt_lock);
         rt_locked = true;
         hres = (uintptr_t)wbo->h_rt_resource;
         if (wbo->rt_linked) {
            list_del(&wbo->rt_link);
            wbo->rt_linked = false;
         }
         if (!hres) {
            simple_mtx_unlock(&wdev->rt_lock);
            rt_locked = false;
         }
      }

      if (!hres) {
         /* 从未进过任何 VM 的自建分配（新建之后 OOM 回滚只走到这里）按
          * AssumeNotInUse 销毁：GPU 命令只按 GPU VA 访问分配，没有 VM 映射
          * （wbo->vm 为空）就没有任何已排队或执行中的命令能引用它，不必等本设备的
          * 排队命令。不置这一位时 DestroyAllocation2 在这里等同一条 hDevice 上的
          * 主上下文排空，而主上下文可能正等视频工作线程的 X（AB-BA）。已提交过
          * GPU 的分配（wbo->vm 非空）保持 Flags 0，让 VidMm 等排队的命令跑完。 */
         if (wbo->origin == PAN_WDDM_BO_CREATED && wbo->vm == NULL)
            da.Flags = wddm_destroy_flags_never_in_use();
         da.phAllocationList = (const D3DKMT_HANDLE *)&bo->handle;
         da.AllocationCount = 1;
      }
      nt = PAN_WDDM_CALL(wdev, destroy_allocation2, &da, hres);
      if (rt_locked)
         simple_mtx_unlock(&wdev->rt_lock);

      if (nt != 0 &&
          !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_ALLOCATION, nt,
                                         bo->handle, bo->size))
         mesa_loge("D3DKMTDestroyAllocation2 failed (nt=0x%08lX, handle=%u, "
                   "%s, h_rt_resource=%p)", (unsigned long)nt, bo->handle,
                   hres ? "by runtime resource" : "by allocation handle list",
                   (void *)(uintptr_t)hres);
   }

   /* 只有 GPU 地址的分配：分配已销毁（Deallocate2 的 Flags 0 等已排队命令
    * 运行完），按预留起点整段放掉。段里可能还留着映射，Free 一并放掉；
    * 这一段只属本 BO，不跨资源。 */
   if (wbo->va_reserve_size) {
      NTSTATUS nt = pan_wddm_free_va(wdev, wbo->va_reserve_start,
                                 wbo->va_reserve_size);

      if (nt != 0 &&
          !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_VA, nt,
                                         wbo->va_reserve_start,
                                         wbo->va_reserve_size))
         mesa_loge("pan_wddm_kmod: releasing the GPU VA reservation [0x%" PRIX64
                   ", 0x%" PRIX64 ") of a GPU-address-only allocation failed "
                   "(nt=0x%08lX, handle=%u)", wbo->va_reserve_start,
                   (uint64_t)(wbo->va_reserve_start + wbo->va_reserve_size),
                   (unsigned long)nt, bo->handle);
   }

   simple_mtx_destroy(&wbo->map_lock);
   pan_kmod_dev_free(bo->dev, wbo);
}

/* rk3588gpu-win：WDDM 导入的构造层——把已存在的 D3DKMT 分配句柄包成
 * pan_kmod_bo。只构造（分配已在，不调 create_allocation2；CPU 映射照旧懒走
 * bo_mmap/Lock2，  已证打开方 Lock2 可用）。去重与引用计数不在本层：
 * 照 DRM 分层，由本文件的 pan_kmod_bo_import_wddm 管 handle_to_bo 表
 * （定 3），本函数须在它持 dev->handle_to_bo.lock 时调用——失败的"不留
 * 残余表项"（invalid 句柄 / size 0）由它保证 *slot 只在成功时写。size 以调用
 * 方传入为准：回调传输（d3dddi，d3d10umd 用的那档）没有查分配大小的回调入口
 * （D3DDDI_DEVICECALLBACKS 里没有对应项），创建/打开侧的 size 都来自前端已知
 * 资源描述（经 winsys_handle.size 带下来）。 */
/* 记下一次导入是哪一侧（自有 / 打开来的；原型与用途见 pan_wddm_kmod.h 的
 * pan_wddm_kmod_bo_note_import）。本文件的 bo_import_wddm_locked 在
 * handle_to_bo.lock 内、每次导入（首次构造与命中加引用都算）调它。 */
void
pan_wddm_kmod_bo_note_import(struct pan_kmod_bo *bo, bool owned)
{
   static unsigned self_open_logs;
   struct pan_wddm_kmod_bo *wbo;
   struct pan_wddm_kmod_dev *wdev;
   bool both;
   unsigned own_n, open_n;

   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return;

   wbo = to_wddm_bo(bo);
   wdev = to_wddm_dev(bo->dev);

   simple_mtx_lock(&wdev->rt_lock);
   if (owned)
      wbo->own_imports++;
   else
      wbo->open_imports++;
   both = wbo->own_imports > 0 && wbo->open_imports > 0;
   own_n = wbo->own_imports;
   open_n = wbo->open_imports;
   simple_mtx_unlock(&wdev->rt_lock);

   if (both && pan_wddm_log_now(&self_open_logs)) {
      mesa_logi("pan_wddm: allocation handle=0x%x is imported as owned and opened "
                "by this process at the same time (%u owned, %u opened imports); "
                "when the creator is released its runtime resource handle is no "
                "longer used for Deallocate2, the last release only unlocks the "
                "allocation", bo->handle, own_n, open_n);
   }
}

struct pan_kmod_bo *
pan_wddm_kmod_bo_import(struct pan_kmod_dev *dev, uint32_t h_allocation,
                        uint64_t size, bool owned, void *h_rt_resource,
                        uint32_t flags)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct pan_wddm_kmod_bo *wbo;

   if (!h_allocation || !size) {
      mesa_loge("pan_wddm_kmod cannot import hAllocation=%u size=%" PRIu64,
                h_allocation, size);
      return NULL;
   }

   wbo = pan_kmod_dev_alloc(dev, sizeof(*wbo));
   if (!wbo) {
      pan_wddm_log_host_alloc_failure("pan_wddm_kmod_bo", sizeof(*wbo));
      return NULL;
   }
   simple_mtx_init(&wbo->map_lock, mtx_plain);

   /* exclusive_vm 恒 NULL（panthor 导入同款，panthor_kmod.c）导入 BO
    * 可绑任意 VM（gallium 绑 dev->kmod.vm）panthor 的"建 syncobj"分支无对应
    * （Windows 无 PRIME / dmabuf sync file，BO 空闲由提交方按上下文记账） */
   pan_kmod_bo_init(&wbo->base, dev, NULL, size,
                    flags | PAN_KMOD_BO_FLAG_IMPORTED, h_allocation);

   /* 归属位（bo_free 的三态销毁消费）h_rt_resource 只在自有时读——
   * 借来的分配生命周期归运行时 / 创建方，Deallocate2 不由 kmod 发；本进程这次
   * 打开的句柄由前端关（见 PAN_WDDM_BO_IMPORTED_BORROWED） */
   wbo->origin = owned ? PAN_WDDM_BO_IMPORTED_OWNED
                       : PAN_WDDM_BO_IMPORTED_BORROWED;
   wbo->h_rt_resource = owned ? h_rt_resource : NULL;
   if (wbo->h_rt_resource) {
      simple_mtx_lock(&wdev->rt_lock);
      list_addtail(&wbo->rt_link, &wdev->rt_bos);
      wbo->rt_linked = true;
      simple_mtx_unlock(&wdev->rt_lock);
   }

   /* 导入分配成功后登记这条映射（事件 1，属性同自建：属主 0、用途取
    * 当时的标签——导入的 BO 还没有标签，报"其它内部"） */
   pan_wddm_bo_map(wbo);

   /* 打开方的导入（另一进程建、本进程打开）进驻留管理。自有
    * 导入是本进程建的分配，归 BO 缓存与让出收回管，不注册。此时还没有映射，
    * 也就不在驻留名单上（on_list = wbo->resident = false）。
    * "只能放在扫描段"取调用方经 BO 标志交下来的判定（PAN_KMOD_BO_FLAG_SCANOUT_ONLY），
    * 不按 NO_MMAP 位推：NO_MMAP 只表示这块分配 CPU 映射不了，单独带
    * RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE 的分配（d3d12 堆 CPUPageProperty 为
    * NOT_AVAILABLE 的一类，见 d3d12_heap_rules.h 的 d3d12_heap_alloc_priv2）
    * 按段规则可放段 1，应按显存压力取宽限期。D3D11、D3D9 打开共享资源与自有
    * 导入改为借来这两条路径拿得到分配的私有标志，按 UmdPolicy.h 的
    * AllocPrivScanoutOnly 判定后经 winsys_handle 与导入参数带到这里；没有这一
    * 信息的调用方（PanVK 的 NT 句柄导入、D3D12 的 memory_open）传假。
    * 驻留归运行时的分配（PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY）不进：它的驻留与
    * 逐出由运行时与应用决定，kmod 的逐出会减掉运行时的那份引用。 */
   if (!owned && wdev->resid_enabled &&
       !(flags & PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY))
      pan_wddm_resid_register(&wdev->resid, &wbo->resid, wbo, h_allocation,
                              size, os_time_get_nano() / 1000000,
                              wbo->resident,
                              (wbo->base.flags &
                               PAN_KMOD_BO_FLAG_SCANOUT_ONLY) != 0);

   return &wbo->base;
}

/* 受管 BO 离开驻留名单时同步管理器的状态（让出、只改状态的让出、
 * 收回之后）。不受管的对象什么都不做。 */
void
pan_wddm_resid_note_not_resident(struct pan_wddm_kmod_bo *wbo)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(wbo->base.dev);

   if (wdev->resid_enabled && wbo->resid.linked)
      pan_wddm_resid_mark_not_resident(&wdev->resid, &wbo->resid);
}

bool
pan_wddm_kmod_bo_disown(struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(bo->dev);
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);

   if (wbo->origin != PAN_WDDM_BO_IMPORTED_OWNED)
      return false;

   wbo->origin = PAN_WDDM_BO_IMPORTED_BORROWED;
   simple_mtx_lock(&wdev->rt_lock);
   wbo->h_rt_resource = NULL;
   if (wbo->rt_linked) {
      list_del(&wbo->rt_link);
      wbo->rt_linked = false;
   }
   simple_mtx_unlock(&wdev->rt_lock);

   /* 改为借来之后这块分配仍可能被本进程提交引用，受管集合按
    * 设备的驻留名单记，所以在这里补注册（自有导入时没有注册）。它此刻可能已经
    * 映射过（resident 为真），按当前状态起步。"只能放在扫描段"取导入时交下的
    * 同一个 BO 标志（PAN_KMOD_BO_FLAG_SCANOUT_ONLY），与导入时的认法相同。
    * 驻留归运行时的分配与导入时一样不注册。 */
   if (wdev->resid_enabled && !wbo->resid.linked &&
       !(wbo->base.flags & PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY))
      pan_wddm_resid_register(&wdev->resid, &wbo->resid, wbo, wbo->base.handle,
                              wbo->base.size, os_time_get_nano() / 1000000,
                              wbo->resident,
                              (wbo->base.flags &
                               PAN_KMOD_BO_FLAG_SCANOUT_ONLY) != 0);
   return true;
}

void
pan_wddm_kmod_bo_mark_opened(struct pan_kmod_bo *bo, uint32_t h_resource,
                             uint32_t h_keyed_mutex, uint32_t h_sync_object)
{
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);

   /* 借来档起步再改成打开档：h_rt_resource 存这次打开的句柄（32 位），
    * 最后一次放只关它；键控互斥与同步对象句柄也存在 BO 上 */
   wbo->origin = PAN_WDDM_BO_IMPORTED_OPENED;
   wbo->h_rt_resource = (void *)(uintptr_t)h_resource;
   wbo->h_keyed_mutex = h_keyed_mutex;
   wbo->h_sync_object = h_sync_object;
}

/* rk3588gpu-win：WDDM 分配句柄导入——pan_kmod.c 里 DRM 版 pan_kmod_bo_import 的 PAN_WDDM 变体（句柄空间不
 * 同：D3DKMT 分配句柄，不是 dmabuf fd；size 由调用方给；多一个归属参数）。
 * 语义与 pan_kmod.c 的 DRM 分支逐条对齐：同一句柄重复导入必须拿到同一个 pan_kmod_bo 并加
 * 引用——不去重的话，gallium pan_bo.c 的 pan_kmod_bo_put 会对重复那份走
 * bo_free = 销毁还在用的共享分配（验收方案 2）。锁与"查到 → 加引用"的
 * 竞态照 pan_kmod.c 里 DRM 版的写法：全程持 handle_to_bo.lock，命中在锁内加引用、未命中在锁内
 * 构造并插槽；pan_kmod_bo_put 的销毁抢同一把锁并重读 refcnt（pan_kmod.c 的 pan_kmod_bo_put）。
 * 表是同 pan_kmod.c 的 DRM 分支那张稀疏数组（定 3：不许按 hAllocation 开
 * 稠密数组），插槽失败/构造失败都不留残余表项。
 *
 * 构造经后端导出 pan_wddm_kmod_bo_import（pan_wddm_kmod.h；PAN_WDDM 下唯一的
 * kmod 后端，与 pan_kmod.c 的 dev_create 直选 wddm 后端同款）归属 / h_rt_resource 是
 * WDDM 专有参数，generic 的 ops->bo_import 签名带不过来，故不走 ops 槽。
 * 该函数的入参约定（调用示例见报告）
 *   h_allocation  = D3DKMT 分配句柄（前端 pfnAllocateCb / OpenResource 拿到）
 *   size          = 分配字节数（前端已知，经 winsys_handle.size 带下来）
 *   owned         = true 创建方（自有）/ false 打开方（借来）
 *   h_rt_resource = owned 时 pfnCreateResource 第 4 参 D3D10DDI_HRTRESOURCE 的
 *                   .handle（与建分配时 D3DDDICB_ALLOCATE.hResource 同值），否则 NULL
 *                   （验收改：hRTResource 不是 D3D10DDIARG_CREATERESOURCE 的成员）
 *   flags         = BO 标志。打开方从分配私有数据判定"只能放在扫描段"时带
 *                   PAN_KMOD_BO_FLAG_SCANOUT_ONLY，没有这一信息的调用方传 0
 * 重复导入以首次的归属与标志为准（参数忽略）——同一进程对同一句柄混用两种归属是
 * 调用方错误（销毁口径会不确定），不做防。
 */
/* 持 handle_to_bo.lock 调用：查到已有 BO 时在锁内加引用，*created 为假；查不到
 * 时构造并插槽，*created 为真。失败回 NULL，不留残余表项。 */
static struct pan_kmod_bo *
bo_import_wddm_locked(struct pan_kmod_dev *dev, uint32_t h_allocation,
                      uint64_t size, bool owned, void *h_rt_resource,
                      uint32_t flags, bool *created)
{
   struct pan_kmod_bo *bo;
   struct pan_kmod_bo **slot;

   *created = false;
   slot = util_sparse_array_get(&dev->handle_to_bo.array, h_allocation);
   if (!slot) {
      mesa_loge("failed to allocate slot in the handle_to_bo array");
      return NULL;
   }

   if (*slot) {
      /* 查到 → 加引用在锁内完成：pan_kmod_bo_put 的销毁也抢这把锁并重读
       * refcnt，两侧不可能交错拆掉还在用的 BO */
      bo = *slot;
      p_atomic_inc(&bo->refcnt);
   } else {
      /* 无效句柄（0）与 size 0 在那里被拒；失败不写 *slot，不留残余表项 */
      bo = pan_wddm_kmod_bo_import(dev, h_allocation, size, owned,
                                   h_rt_resource, flags);
      if (!bo)
         return NULL;

      *slot = bo;
      *created = true;
   }

   /* 记下这次导入是哪一侧（自有 / 打开来的）：同一进程打开自己建的分配时，
    * 运行时可能回同一个分配句柄，命中加引用时归属与销毁句柄仍是创建方的。两侧
    * 都导入过的 BO 在创建方销毁时要交还归属，最后一次放只 Unlock2（实现在
    * 本文件的 pan_wddm_kmod_dev_forget_rt_resource）。 */
   pan_wddm_kmod_bo_note_import(bo, owned);

   assert(p_atomic_read(&bo->refcnt) > 0);
   return bo;
}

struct pan_kmod_bo *
pan_kmod_bo_import_wddm(struct pan_kmod_dev *dev, uint32_t h_allocation,
                        uint64_t size, bool owned, void *h_rt_resource,
                        uint32_t flags)
{
   struct pan_kmod_bo *bo;
   bool created;

   simple_mtx_lock(&dev->handle_to_bo.lock);
   bo = bo_import_wddm_locked(dev, h_allocation, size, owned, h_rt_resource,
                              flags, &created);
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return bo;
}

/* 按共享句柄打开之后的导入（声明处有说明）。是否新建与打开档的三个句柄都在同一
 * 段锁内决定与写入：两个线程同时导入同一分配时，只有构造 BO 的一方 *created 为
 * 真并把这次打开记到 BO 上，另一方关掉自己多余的打开；命中的一方在锁内取到的
 * BO 上，这三个句柄已经写好。 */
struct pan_kmod_bo *
pan_kmod_bo_import_wddm_opened(struct pan_kmod_dev *dev, uint32_t h_allocation,
                               uint64_t size, uint32_t h_resource,
                               uint32_t h_keyed_mutex, uint32_t h_sync_object,
                               bool *created)
{
   struct pan_kmod_bo *bo;

   simple_mtx_lock(&dev->handle_to_bo.lock);
   bo = bo_import_wddm_locked(dev, h_allocation, size, false, NULL, 0, created);
   if (bo && *created)
      pan_wddm_kmod_bo_mark_opened(bo, h_resource, h_keyed_mutex,
                                   h_sync_object);
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return bo;
}

bool
pan_kmod_bo_disown_wddm(struct pan_kmod_bo *bo)
{
   struct pan_kmod_dev *dev = bo->dev;
   bool disowned = false;

   simple_mtx_lock(&dev->handle_to_bo.lock);
   if (p_atomic_read(&bo->refcnt) == 1)
      disowned = pan_wddm_kmod_bo_disown(bo);
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return disowned;
}

bool
pan_wddm_kmod_bo_set_rt_resource(struct pan_kmod_bo *bo, void *h_rt_resource)
{
   if (bo == NULL || h_rt_resource == NULL || bo->dev == NULL ||
       bo->dev->ops != &pan_wddm_kmod_ops)
      return false;

   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(bo->dev);
   bool set = false;

   /* 自有但导入时没给句柄、或句柄已被忘掉的 BO 按句柄表销毁，不在这里补成
    * 按资源 */
   simple_mtx_lock(&wdev->rt_lock);
   if (wbo->origin == PAN_WDDM_BO_IMPORTED_OWNED && wbo->h_rt_resource != NULL) {
      wbo->h_rt_resource = h_rt_resource;
      set = true;
   }
   simple_mtx_unlock(&wdev->rt_lock);
   return set;
}

void *
pan_wddm_kmod_bo_rt_resource(const struct pan_kmod_bo *bo)
{
   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return NULL;

   const struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(bo->dev);
   void *h = NULL;

   simple_mtx_lock(&wdev->rt_lock);
   if (wbo->origin == PAN_WDDM_BO_IMPORTED_OWNED)
      h = wbo->h_rt_resource;
   simple_mtx_unlock(&wdev->rt_lock);
   return h;
}

void
pan_wddm_kmod_bo_set_displayable(struct pan_kmod_bo *bo)
{
   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return;
   to_wddm_bo(bo)->displayable = true;
}

uint32_t
pan_wddm_kmod_bo_written_primary(const struct pan_kmod_bo *bo)
{
   if (bo == NULL || bo->dev == NULL || bo->dev->ops != &pan_wddm_kmod_ops)
      return 0;
   return to_wddm_bo(bo)->displayable ? bo->handle : 0;
}

unsigned
pan_wddm_kmod_dev_forget_rt_resource(struct pan_kmod_dev *dev, void *h_rt_resource)
{
   static unsigned log_n;
   unsigned n = 0;

   if (dev == NULL || h_rt_resource == NULL || dev->ops != &pan_wddm_kmod_ops)
      return 0;

   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);

   /* 第一遍：本进程打开自己建的分配（这块 BO 两侧都有导入）——交还归属，
    * 最后一次放只 Unlock2。不交还的话，创建方这个句柄被运行时回收之后，最后
    * 一次放会拿它（或按句柄表）发 Deallocate2，销毁一份运行时仍持有的分配。
    * 放弃归属要取 rt_lock，所以逐个取出来调；每调一次这块 BO 就从 rt_bos 上
    * 摘下来，循环不会重复选中它。 */
   for (;;) {
      struct pan_wddm_kmod_bo *self_open = NULL;

      simple_mtx_lock(&wdev->rt_lock);
      list_for_each_entry(struct pan_wddm_kmod_bo, wbo, &wdev->rt_bos, rt_link) {
         if (wbo->h_rt_resource != h_rt_resource || wbo->open_imports == 0)
            continue;
         self_open = wbo;
         break;
      }
      simple_mtx_unlock(&wdev->rt_lock);

      if (self_open == NULL)
         break;
      if (!pan_wddm_kmod_bo_disown(&self_open->base))
         break;

      n++;
      /* 前 8 条全写，之后每 256 条一条 */
      const unsigned k = ++log_n;
      if (k <= 8 || (k % 256) == 0) {
         mesa_logi("pan_wddm_kmod: allocation handle=0x%x (%" PRIu64 " bytes) was "
                   "created and opened by this process (%u owned imports, %u "
                   "opened imports); the runtime resource handle %p it was "
                   "created under is released now, so its ownership is given up: "
                   "the last release only unlocks the allocation and does not "
                   "Deallocate2 it (#%u)",
                   self_open->base.handle, self_open->base.size,
                   (unsigned)self_open->own_imports,
                   (unsigned)self_open->open_imports, h_rt_resource, k);
      }
   }

   simple_mtx_lock(&wdev->rt_lock);
   list_for_each_entry_safe(struct pan_wddm_kmod_bo, wbo, &wdev->rt_bos, rt_link) {
      if (wbo->h_rt_resource != h_rt_resource)
         continue;
      wbo->h_rt_resource = NULL;
      list_del(&wbo->rt_link);
      wbo->rt_linked = false;
      n++;
      /* 前 8 条全写，之后每 256 条一条（同一原因只写第一次的口径，次数照记） */
      const unsigned k = ++log_n;
      if (k <= 8 || (k % 256) == 0) {
         mesa_logi("pan_wddm_kmod: runtime resource handle %p is released while "
                   "allocation handle=0x%x (bo %p, size 0x%" PRIx64 ") still names it "
                   "as its destroy handle; the allocation is destroyed by its "
                   "handle instead (#%u)", h_rt_resource, wbo->base.handle,
                   (void *)wbo, wbo->base.size, k);
      }
   }
   simple_mtx_unlock(&wdev->rt_lock);
   return n;
}

/* ---- rk3588gpu-win：共享资源按 NT 句柄打开并导入为不拥有的 BO ----
 * （第 5 行；D3D 用户态驱动侧的同一套私有数据见
 * rk3588gpu-win/docs/d3d-umd/resources/shared-resources/） */

/* 两级私有数据长度的上限（PAN_WDDM_SHARED_PRIV_MAX）在 pan_wddm_xport.h：
 * 打开交回的资源级私有数据也按它定长。这里只写对齐与运行时私有数据的上限。 */

/* RKG_SURF_PRIV.Pitch 的创建口径（契约头 §15 的 RKG_SURF_PITCH_ALIGN，256 B）。
 * 名字带 WDDM_ 前缀，避开两个前端共用的
 * 描述块头里的 PAN_WDDM_SHARED_PITCH_ALIGN（那是描述块布局的 64 B 对齐） */
#define WDDM_SHARED_PITCH_ALIGN   RKG_SURF_PITCH_ALIGN

/* D3D 运行时私有数据长度的上限。D3D11 运行时给每个共享资源存一份自己的描述，
 * 长度由运行时定，本项目不控制；上限只挡明显不对的值，所以放得比两级私有
 * 数据宽 */
#define PAN_WDDM_SHARED_RUNTIME_PRIV_MAX  65536u

/*
 * Open 的入参、出参与 Query 的出参写成一行。dxgkrnl 在调 KMD 的
 * OpenAllocation 之前核对入参，拒绝时 KMD 一条记录都没有，只能靠这一行定位：
 * 每个缓冲的长度与有没有给指针、句柄与分配个数都在里面。tot_in 是调用前的
 * TotalPrivateDriverDataBufferSize（这一项进出同用，调用后是实际写入的长度）。
 */
static void
wddm_log_nt_open(enum mesa_log_level level, const char *what, void *nt_handle,
                 NTSTATUS nt, const D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *qr,
                 const D3DKMT_OPENRESOURCEFROMNTHANDLE *orr,
                 const D3DDDI_OPENALLOCATIONINFO2 *oi, uint32_t tot_in,
                 uint32_t count)
{
   mesa_log(level, MESA_LOG_TAG,
            "%s (handle=%p, nt=0x%08lX, hDevice=0x%X; query out: "
            "NumAllocations=%u PrivateRuntimeDataSize=%u "
            "ResourcePrivateDriverDataSize=%u TotalPrivateDriverDataSize=%u; "
            "open in: NumAllocations=%u PrivateRuntimeDataSize=%u(%s) "
            "ResourcePrivateDriverDataSize=%u(%s) "
            "TotalPrivateDriverDataBufferSize=%u(%s) "
            "KeyedMutexPrivateRuntimeDataSize=%u(%s) "
            "pOpenAllocationInfo2=%s; open out: hResource=0x%X "
            "hAllocation=0x%X hKeyedMutex=0x%X hSyncObject=0x%X "
            "TotalPrivateDriverDataBufferSize=%u "
            "per-allocation PrivateDriverDataSize=%u) (%u times)",
            what, nt_handle, (unsigned long)nt, (unsigned)orr->hDevice,
            (unsigned)qr->NumAllocations, (unsigned)qr->PrivateRuntimeDataSize,
            (unsigned)qr->ResourcePrivateDriverDataSize,
            (unsigned)qr->TotalPrivateDriverDataSize,
            (unsigned)orr->NumAllocations,
            (unsigned)orr->PrivateRuntimeDataSize,
            orr->pPrivateRuntimeData ? "buf" : "null",
            (unsigned)orr->ResourcePrivateDriverDataSize,
            orr->pResourcePrivateDriverData ? "buf" : "null",
            (unsigned)tot_in,
            orr->pTotalPrivateDriverDataBuffer ? "buf" : "null",
            (unsigned)orr->KeyedMutexPrivateRuntimeDataSize,
            orr->pKeyedMutexPrivateRuntimeData ? "buf" : "null",
            orr->pOpenAllocationInfo2 ? "buf" : "null",
            (unsigned)orr->hResource, (unsigned)oi->hAllocation,
            (unsigned)orr->hKeyedMutex, (unsigned)orr->hSyncObject,
            (unsigned)orr->TotalPrivateDriverDataBufferSize,
            (unsigned)oi->PrivateDriverDataSize, (unsigned)count);
}

/* 第 1、10 次与 100 的倍数次写，其余只计数（与 WSI 选路日志同一个写法） */
static bool
wddm_log_nt_open_due(uint32_t n)
{
   return n == 1 || n == 10 || (n % 100) == 0;
}

/*
 * 打开成功后找分配级私有数据（RKG_ALLOC_PRIV2）。入参的 oi 是全 0：
 * Open 的结构里，各分配私有数据的落点只有总缓冲一块
 * [SDK: d3dkmthk.h]；oi 的字段 SDK 都注成 in，但 hAllocation 实际
 * 由内核回填 [SDK: d3dukmdt.h]，开发板验过的 kmtsmoke 也是 oi 全 0、
 * 只给总缓冲。内核可能让 oi 指进总缓冲，
 * 也可能只写总缓冲；指针落在总缓冲以外一律不读。
 */
static const RKG_ALLOC_PRIV2 *
wddm_shared_alloc_priv(const D3DDDI_OPENALLOCATIONINFO2 *oi,
                       const uint8_t *tot_priv, uint32_t tot_buf_size,
                       uint32_t tot_written, uint32_t *out_size)
{
   const uintptr_t p = (uintptr_t)oi->pPrivateDriverData;
   const uintptr_t lo = (uintptr_t)tot_priv;
   const uintptr_t hi = lo + tot_buf_size;
   const uint32_t written = MIN2(tot_written, tot_buf_size);

   if (p && oi->PrivateDriverDataSize >= sizeof(RKG_ALLOC_PRIV2) &&
       p >= lo && p <= hi && oi->PrivateDriverDataSize <= hi - p) {
      *out_size = oi->PrivateDriverDataSize;
      return (const RKG_ALLOC_PRIV2 *)p;
   }

   if (written >= sizeof(RKG_ALLOC_PRIV2)) {
      *out_size = written;
      return (const RKG_ALLOC_PRIV2 *)tot_priv;
   }

   *out_size = 0;
   return NULL;
}

/*
 * 核对打开回来的两级私有数据（资源级 RKG_SURF_PRIV、分配级 RKG_ALLOC_PRIV2）。
 * 通过返回 true 并填 *out（out 可为 NULL）*out_head_valid 交回"头部有效"
 * （false = 头部 56 字节全 0，见 VK 导入档）。每项不过写一行原因：调用名、句柄、
 * 哪一级、哪个字段、实际值与期望值——开不成功就离开调用方，不用限频。
 *
 * 三种调用口径（mode，枚举在 pan_wddm_xport.h）
 *   - NT 导入档（WDDM_SHARED_PRIV_NT_IMPORT，Vulkan、OpenCL 按 NT 句柄导入）
 *     只收单 mip、单层、线性，照旧。每项不过写一行原因，不限频。
 *   - D3D 打开档（WDDM_SHARED_PRIV_D3D_OPEN，D3D 用户态驱动打开共享资源，入口
 *     pan_wddm_kmod_shared_priv_check_d3d_open）多 mip、多层放行——mip 上限 15、
 *     层数 2048，与前端形状判定同源（D3D11_REQ_MIP_LEVELS 与
 *     D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION [SDK: um/d3d11.h]）
 *     Pitch 是 panfrost 隐式布局的第 0 级行距，按 64 B 对齐（不再要求 256 的
 *     倍数）。分配级私有数据不在本档：它的魔数、版本与"Pitch × 高 ≤ Size"由
 *     前端自己核（alloc 为 NULL 时整段跳过）。D3D 打开会被应用反复触发，拒绝行
 *     限频：前 8 次全打，之后每 256 次一条（d3d10umd SharedLogSlot 同口径）。
 *   - VK 导入档（WDDM_SHARED_PRIV_VK_IMPORT，Vulkan 按任意句柄导入）资源级
 *     私有数据里有合格的描述块时，头部一个字段都不核（布局与来源由调用方按
 *     描述块判，本文件不包含 Vulkan 头，也不判句柄类型），只核分配级；头部
 *     56 字节全 0 而没有描述块时同样只核分配级；头部有效而没有描述块时核行距、
 *     单采样与线性（多级 mip 与多层放行，D3D11 用户态驱动建的共享纹理可以是
 *     这样的）头部非 0 又无效时拒绝。
 *
 * 校验的规则来自建侧（D3D 用户态驱动建共享纹理时填的约定）恒线性、无 MSAA，
 * mip 与层数照实写
 * 打开方必须当不可信输入核：
 * 私有数据是对方进程给的。
 */

/* D3D 打开档的拒绝行限频：前 8 次全打，之后每 256 次一条 */
static bool
wddm_d3d_priv_log_due(void)
{
   static uint32_t n;

   n++;
   return n <= 8 || (n % 256) == 0;
}

/* 头部 56 字节是不是全 0。D3D12 建的堆与一部分资源把头写 0、由描述块承担
 * （pan_wddm_shared_desc.h 第一节）长度不足 56 字节时不按全 0 处理，交给下面的
 * "too short"拒绝。 */
static bool
wddm_shared_head_all_zero(const uint8_t *res_priv, uint32_t res_size)
{
   if (res_size < sizeof(RKG_SURF_PRIV))
      return false;
   for (uint32_t i = 0; i < sizeof(RKG_SURF_PRIV); i++) {
      if (res_priv[i] != 0)
         return false;
   }
   return true;
}

static bool
wddm_shared_priv_check(void *handle, const char *call,
                       const uint8_t *res_priv_bytes, uint32_t surf_size,
                       const RKG_ALLOC_PRIV2 *alloc, uint32_t alloc_size,
                       uint64_t expected_size, enum pan_wddm_shared_priv_mode mode,
                       struct pan_wddm_shared_surf *out, bool *out_head_valid)
{
   const bool d3d_open = mode == WDDM_SHARED_PRIV_D3D_OPEN;
   /* D3D 打开档行首没有句柄：应用侧的打开在 d3d10umd 的日志里有带上下文的行，
    * 这里的行只报字段与取值 */
   const bool log_it = !d3d_open || wddm_d3d_priv_log_due();
   const RKG_SURF_PRIV *surf = NULL;
   bool layout_by_desc = false;
   uint64_t desc_size;

   if (out_head_valid)
      *out_head_valid = false;

   if (res_priv_bytes == NULL) {
      mesa_loge("%s: handle=%p has no resource private data buffer", call,
                handle);
      return false;
   }

   if (surf_size < sizeof(RKG_SURF_PRIV)) {
      if (!d3d_open)
         mesa_loge("%s: handle=%p RKG_SURF_PRIV too short "
                   "(size=%u, need %u)", call, handle, (unsigned)surf_size,
                   (unsigned)sizeof(RKG_SURF_PRIV));
      else if (log_it)
         mesa_loge("%s: RKG_SURF_PRIV too short (size=%u, need %u)", call,
                   (unsigned)surf_size, (unsigned)sizeof(RKG_SURF_PRIV));
      return false;
   }

   /* VK 导入档：资源级私有数据里有合格的描述块时，头部一个字段都不核——D3D12
    * 一侧对线性任意 mip/层与 AFBC 0x51 都写有效头部（Modifier=0x51、mips > 1），
    * 布局与来源由调用方按描述块判（本文件不包含 Vulkan 头，也不判句柄类型）。
    * 没有合格描述块、头部 56 字节全 0 时同样只核分配级；其余情形照 NT 导入档核。 */
   if (mode == WDDM_SHARED_PRIV_VK_IMPORT &&
       surf_size >=
          sizeof(RKG_SURF_PRIV) + (uint32_t)sizeof(struct pan_wddm_shared_desc) &&
       pan_wddm_shared_desc_check(res_priv_bytes + sizeof(RKG_SURF_PRIV),
                                  surf_size - (uint32_t)sizeof(RKG_SURF_PRIV),
                                  alloc ? (uint64_t)alloc->Size : 0,
                                  NULL, NULL, NULL)) {
      const RKG_SURF_PRIV *head = (const RKG_SURF_PRIV *)res_priv_bytes;

      layout_by_desc = true;
      /* 头部魔数与版本对得上就把它原样交回（字段不核、不拒绝），否则只交全文 */
      if (head->Magic == RKG_SURF_PRIV_MAGIC &&
          head->Version == RKG_SURF_PRIV_VERSION) {
         surf = head;
         if (out_head_valid)
            *out_head_valid = true;
      }
   } else if (mode != WDDM_SHARED_PRIV_VK_IMPORT ||
              !wddm_shared_head_all_zero(res_priv_bytes, surf_size)) {
      surf = (const RKG_SURF_PRIV *)res_priv_bytes;
   }

   if (surf != NULL && !layout_by_desc) {
      if (surf->Magic != RKG_SURF_PRIV_MAGIC) {
         if (!d3d_open)
            mesa_loge("%s: handle=%p RKG_SURF_PRIV.Magic="
                      "0x%08X, expected 0x%08X", call, handle,
                      (unsigned)surf->Magic, (unsigned)RKG_SURF_PRIV_MAGIC);
         else if (log_it)
            mesa_loge("%s: RKG_SURF_PRIV.Magic=0x%08X, expected 0x%08X", call,
                      (unsigned)surf->Magic, (unsigned)RKG_SURF_PRIV_MAGIC);
         return false;
      }
      if (surf->Version != RKG_SURF_PRIV_VERSION) {
         if (!d3d_open)
            mesa_loge("%s: handle=%p RKG_SURF_PRIV.Version="
                      "%u, expected %u", call, handle, (unsigned)surf->Version,
                      (unsigned)RKG_SURF_PRIV_VERSION);
         else if (log_it)
            mesa_loge("%s: RKG_SURF_PRIV.Version=%u, expected %u", call,
                      (unsigned)surf->Version, (unsigned)RKG_SURF_PRIV_VERSION);
         return false;
      }
      if (surf->Width == 0 || surf->Height == 0) {
         if (!d3d_open)
            mesa_loge("%s: handle=%p RKG_SURF_PRIV size "
                      "%ux%u, expected both non-zero", call, handle,
                      (unsigned)surf->Width, (unsigned)surf->Height);
         else if (log_it)
            mesa_loge("%s: RKG_SURF_PRIV size %ux%u, expected both "
                      "non-zero", call, (unsigned)surf->Width,
                      (unsigned)surf->Height);
         return false;
      }
      if (d3d_open) {
         if (surf->Pitch == 0 || (surf->Pitch % PAN_WDDM_SHARED_PITCH_ALIGN) != 0) {
            if (log_it)
               mesa_loge("%s: RKG_SURF_PRIV.Pitch=%u, expected a "
                         "non-zero multiple of %u", call, (unsigned)surf->Pitch,
                         (unsigned)PAN_WDDM_SHARED_PITCH_ALIGN);
            return false;
         }
         if (surf->MipLevels < 1 || surf->MipLevels > 15 ||
             surf->ArraySize < 1 || surf->ArraySize > 2048 ||
             surf->SampleCount != 1) {
            if (log_it)
               mesa_loge("%s: RKG_SURF_PRIV MipLevels=%u ArraySize=%u "
                         "SampleCount=%u, expected mips 1..15, array 1..2048, "
                         "samples 1", call, (unsigned)surf->MipLevels,
                         (unsigned)surf->ArraySize, (unsigned)surf->SampleCount);
            return false;
         }
      } else {
         if (surf->Pitch == 0 ||
             (surf->Pitch % WDDM_SHARED_PITCH_ALIGN) != 0) {
            mesa_loge("%s: handle=%p RKG_SURF_PRIV.Pitch=%u, "
                      "expected a non-zero multiple of %u", call, handle,
                      (unsigned)surf->Pitch,
                      (unsigned)WDDM_SHARED_PITCH_ALIGN);
            return false;
         }
         if (mode == WDDM_SHARED_PRIV_VK_IMPORT) {
            /* D3D11 用户态驱动建的共享纹理可以有多级 mip 与多层（开发板实测：
             * 256×256、7 级 mip），只收单采样与线性；mip 与层数交给调用方按
             * 导入描述还原 */
            if (surf->SampleCount != 1) {
               mesa_loge("%s: handle=%p RKG_SURF_PRIV SampleCount=%u, expected 1",
                         call, handle, (unsigned)surf->SampleCount);
               return false;
            }
         } else {
            if (surf->MipLevels != 1 || surf->ArraySize != 1 ||
                surf->SampleCount != 1) {
               mesa_loge("%s: handle=%p RKG_SURF_PRIV "
                         "MipLevels=%u ArraySize=%u SampleCount=%u, expected 1/1/1 "
                         "(multi-mip/array resources are D3D-open only)",
                         call, handle, (unsigned)surf->MipLevels,
                         (unsigned)surf->ArraySize, (unsigned)surf->SampleCount);
               return false;
            }
         }
      }
      if (surf->Modifier != 0) {
         if (!d3d_open)
            mesa_loge("%s: handle=%p RKG_SURF_PRIV.Modifier="
                      "0x%" PRIX64 ", expected 0 (DRM_FORMAT_MOD_LINEAR)",
                      call, handle, (uint64_t)surf->Modifier);
         else if (log_it)
            mesa_loge("%s: RKG_SURF_PRIV.Modifier=0x%" PRIX64
                      ", expected 0 (DRM_FORMAT_MOD_LINEAR)", call,
                      (uint64_t)surf->Modifier);
         return false;
      }
      if (out_head_valid)
         *out_head_valid = true;
   }

   /* 分配级（RKG_ALLOC_PRIV2）导入两档必查；D3D 打开档由前端自己核，
    * alloc 为 NULL 时整段跳过 */
   if (alloc) {
      if (alloc_size < sizeof(*alloc)) {
         mesa_loge("%s: handle=%p RKG_ALLOC_PRIV2 too short "
                   "(size=%u, need %u)", call, handle, (unsigned)alloc_size,
                   (unsigned)sizeof(*alloc));
         return false;
      }
      if (alloc->Base.Magic != RKG_ALLOC_PRIV_MAGIC) {
         mesa_loge("%s: handle=%p RKG_ALLOC_PRIV2.Base.Magic="
                   "0x%08X, expected 0x%08X", call, handle,
                   (unsigned)alloc->Base.Magic,
                   (unsigned)RKG_ALLOC_PRIV_MAGIC);
         return false;
      }
      if (alloc->Base.Version != RKG_ALLOC_PRIV_VERSION_2) {
         mesa_loge("%s: handle=%p RKG_ALLOC_PRIV2.Base.Version="
                   "%u, expected %u", call, handle,
                   (unsigned)alloc->Base.Version,
                   (unsigned)RKG_ALLOC_PRIV_VERSION_2);
         return false;
      }
      if (alloc->Size == 0) {
         mesa_loge("%s: handle=%p RKG_ALLOC_PRIV2.Size=0, "
                   "expected the allocation size", call, handle);
         return false;
      }
      /* 表面描述的尺寸不能超过分配本身（建侧同款核对：Pitch × 行数 ≤ Size）。
       * 块压缩格式的 Pitch 是一行 4x4 块的字节数，行数按块行算（开发板实测：
       * D3D11 建的 64x64 BC1 共享纹理 Pitch 256、分配 4096 字节，按像素行算是
       * 16384）。头部全 0 或布局由描述块承担时这一步没有可核的尺寸，跳过 */
      if (surf != NULL && !layout_by_desc) {
         const uint32_t block_h =
            pan_wddm_shared_dxgi_block_height((uint32_t)surf->Format);
         const uint64_t rows =
            ((uint64_t)surf->Height + block_h - 1u) / block_h;

         desc_size = (uint64_t)surf->Pitch * rows;
         if (desc_size > alloc->Size) {
            mesa_loge("%s: handle=%p RKG_SURF_PRIV pitch=%u x "
                      "rows=%" PRIu64 " (height=%u, format=%u, block height "
                      "%u) = %" PRIu64 " > RKG_ALLOC_PRIV2.Size=%" PRIu64,
                      call, handle, (unsigned)surf->Pitch, rows,
                      (unsigned)surf->Height, (unsigned)surf->Format,
                      (unsigned)block_h, desc_size, (uint64_t)alloc->Size);
            return false;
         }
      }
      /* 调用方另有尺寸预期的场合（Vulkan 的 VkMemoryRequirements 一类）要对上：
       * 不符就说明对方给的不是这张纹理 */
      if (expected_size != 0 && expected_size != alloc->Size) {
         mesa_loge("%s: handle=%p size mismatch "
                   "(caller=%" PRIu64 ", RKG_ALLOC_PRIV2.Size=%" PRIu64 ")",
                   call, handle, expected_size, (uint64_t)alloc->Size);
         return false;
      }
   }

   if (out) {
      *out = (struct pan_wddm_shared_surf){
         .width = surf ? surf->Width : 0,
         .height = surf ? surf->Height : 0,
         .pitch = surf ? surf->Pitch : 0,
         .format = surf ? surf->Format : 0,
         .bind_flags = surf ? surf->BindFlags : 0,
         .misc_flags = surf ? surf->MiscFlags : 0,
         .size = alloc ? alloc->Size : 0,
         .modifier = surf ? surf->Modifier : 0,
      };
   }

   return true;
}

/*
 * D3D 用户态驱动打开共享资源时的资源级私有数据核对（上面的
 * D3D 打开档）。与按 NT 句柄导入同一份规则、两种口径：多 mip（1..15）、多层
 * （1..2048）在这一档放行，按 NT 句柄导入照旧只收单 mip、单层。分配级私有
 * 数据不在本入口（前端自己核它的魔数、版本与 Pitch × 高 ≤ Size）。
 * 声明由调用方自写（extern "C"；kmod 的头不声明这个入口）。
 */
bool
pan_wddm_kmod_shared_priv_check_d3d_open(const RKG_SURF_PRIV *surf,
                                         uint32_t surf_size)
{
   return wddm_shared_priv_check(NULL, "OpenResource", (const uint8_t *)surf,
                                 surf_size, NULL, 0, 0,
                                 WDDM_SHARED_PRIV_D3D_OPEN, NULL, NULL);
}

/*
 * 共享资源的三种来源（NT 句柄、全局句柄、按名字）打开并导入。
 * 声明与入参说明在 pan_wddm_xport.h。
 *
 * 三种来源共用同一段后半段（wddm_shared_import_tail）核对两级私有数据 →
 * pan_kmod_bo_import_wddm_opened 按分配句柄导入，新建时在句柄表的锁内改成打开档、
 * 把这次打开的资源句柄与键控互斥、同步对象句柄记在 BO 上（最后一次放只关它们）。
 * 前段只有"问长度 + 打开"的来源不同：
 *   - NT 句柄：D3DKMTQueryResourceInfoFromNtHandle +
 *     D3DKMTOpenResourceFromNtHandle（路，步骤逐项不变）
 *   - 全局句柄：D3DKMTQueryResourceInfo + D3DKMTOpenResource2。全局句柄的打开
 *     没有键控互斥的两个出参（D3DKMT_OPENRESOURCE 结构里没有这两个字段
 *     [SDK: shared/d3dkmthk.h]）带键控互斥的资源把两者的全局句柄
 *     记在运行时私有数据里，按它们另外打开（pan_wddm_rt_priv.h）
 *   - 名字：先 D3DKMTOpenNtHandleFromName 取本进程的 NT 句柄，再走 NT 路径；
 *     该 NT 句柄在函数返回前关掉（成功与失败都关）[参考:
 *     ext-src/ms-ddi-d3dkmt-openresource/nf-d3dkmthk-d3dkmtopenresourcefromnthandle.md]
 *
 * 打开之后任何一步失败都关掉这次的打开（资源句柄，以及带键控互斥时另外回的
 * 键控互斥与同步对象句柄），不销毁分配，不泄漏。同一分配本进程已经导入过时，
 * 这次打开多余，三个句柄立即关掉、复用已有 BO 的归属与尺寸。
 *
 * 开发板 D3D11 建的共享纹理走 NT 路径时第 2 步回 0xC000000D，KMD 没收到
 * OpenAllocation。
 * kmtsmoke 建的资源没有运行时私有数据，D3D11 建的有；改前 Open 恒传 0 字节，
 * 小于 Query 报的长度 [推断]。所以 NT 路径按 Query 报的长度给运行时私有数据缓冲。
 */

/* 关掉按名字取到的 NT 句柄。Windows 之外没有这条路径（传输表里没有入口，
 * 调用方在它前面就拒绝了），这里只留一个空实现。 */
static void
wddm_close_nt_handle(void *h)
{
#ifdef _WIN32
   if (h != NULL)
      CloseHandle((HANDLE)h);
#else
   (void)h;
#endif
}

/*
 * 打开成功之后共用的一段：核两级私有数据、导入成打开档 BO、处理"同一分配已
 * 导入"的多余打开、把键控互斥与同步对象存到 BO 上，并按 out 交回全文。
 *
 * 失败返回 NULL，不关这次打开（调用方 err 路径关）成功时 BO 拥有这次打开的
 * 资源句柄与两个同步句柄，最后一次 pan_kmod_bo_put 依次关它们。
 */
static struct pan_kmod_bo *
wddm_shared_import_tail(struct pan_wddm_kmod_dev *wdev,
                        struct pan_kmod_dev *dev, void *log_handle,
                        const char *call, D3DKMT_HANDLE h_allocation,
                        const uint8_t *res_priv, uint32_t res_size,
                        const RKG_ALLOC_PRIV2 *ap, uint32_t ap_size,
                        D3DKMT_HANDLE h_resource, D3DKMT_HANDLE h_keyed_mutex,
                        D3DKMT_HANDLE h_sync_object, uint64_t expected_size,
                        enum pan_wddm_shared_priv_mode mode,
                        struct pan_wddm_shared_surf *out_surf,
                        struct pan_wddm_shared_import *out)
{
   struct pan_wddm_shared_surf surf;
   struct pan_kmod_bo *bo;
   struct pan_wddm_kmod_bo *wbo;
   uint64_t bo_size;
   bool head_valid = false;
   bool created = false;

   memset(&surf, 0, sizeof(surf));

   /* 1. 核对两级私有数据。头部 56 字节全 0 只在 VK 导入档放行 */
   if (!wddm_shared_priv_check(log_handle, call, res_priv, res_size, ap, ap_size,
                               expected_size, mode, &surf, &head_valid))
      return NULL;

   /* 2. 导入。flags 0：共享纹理不做 CPU 映射，不要求缓存维护。
    *    BO 的大小按 4 KiB 取整：RKG_ALLOC_PRIV2.Size 是请求字节数，KMD 按
    *    4 KiB 向上取整建分配 ，分配实际就有
    *    这么多页。开发板 1920x1061 的纹理请求 0x7C5600、分配 0x7C6000
    *
    *    Vulkan 的线性图像内存需求也按 4 KiB 取整，按请求字节数比就装不下 */
   bo_size = ALIGN_POT((uint64_t)ap->Size, PAN_WDDM_PAGESIZE);

   /*    是否新建在句柄表的锁内决定，新建时打开档的三个句柄在同一段锁内记到
    *    BO 上（pan_kmod_bo_import_wddm_opened）。不能在锁外按引用数判断：两个
    *    线程同时导入同一分配时两方都可能读到 2，都把自己的打开关掉 */
   bo = pan_kmod_bo_import_wddm_opened(dev, (uint32_t)h_allocation, bo_size,
                                       (uint32_t)h_resource,
                                       (uint32_t)h_keyed_mutex,
                                       (uint32_t)h_sync_object, &created);
   if (!bo) {
      mesa_loge("%s: handle=%p hAllocation=0x%X size=%" PRIu64
                " could not be imported", call, log_handle,
                (unsigned)h_allocation, bo_size);
      return NULL;
   }

   wbo = to_wddm_bo(bo);
   if (!created) {
      /* 同一分配本进程已经导入过（句柄表命中）这次打开是多余的，关掉它，
       * 复用已有 BO 的归属与尺寸。日志写出来，避免以为是泄漏。
       * 这次打开另外回的键控互斥与同步对象也一并关掉 */
      mesa_loge("%s: handle=%p hAllocation=0x%X already "
                "imported in this process (refcnt=%d), closed the extra open",
                call, log_handle, (unsigned)h_allocation,
                (int)p_atomic_read(&bo->refcnt));
      wddm_close_shared_sync(wdev, h_resource, h_keyed_mutex, h_sync_object);
      wddm_close_opened_resource(wdev, h_resource);
   }

   if (out != NULL) {
      out->bo = bo;
      out->surf = surf;
      out->head_valid = head_valid;
      out->res_priv_size = res_size;
      memcpy(out->res_priv, res_priv, res_size);
      out->alloc_priv_size = (uint32_t)sizeof(RKG_ALLOC_PRIV2);
      memcpy(out->alloc_priv, ap, sizeof(RKG_ALLOC_PRIV2));
      /* 多余那次打开的两个句柄已关掉；资源本身带的句柄归已有的这块 BO */
      out->h_keyed_mutex = (uint32_t)wbo->h_keyed_mutex;
      out->h_sync_object = (uint32_t)wbo->h_sync_object;
   }

   /* "首次写全，之后计数"的成功行由各来源自己写（两种来源的结构不同） */
   if (out_surf != NULL)
      *out_surf = surf;

   return bo;
}

/*
 * 打开共享资源的两路（NT 句柄、全局句柄）共用的三块私有数据缓冲：运行时私有
 * 数据、资源级私有数据、总缓冲。长度取 Query 报的值，内容全 0，由 Open 回填。
 * 分配失败时三块里已经分到的仍留在这里，由 wddm_shared_open_err 一并放掉；各
 * 路自己写失败原因（调用名与句柄的写法不同）。
 */
struct wddm_shared_priv_bufs {
   RKG_SURF_PRIV *res_priv;
   uint8_t *tot_priv;
   uint8_t *rt_priv;
   uint32_t res_size;
};

static bool
wddm_shared_priv_bufs_alloc(struct wddm_shared_priv_bufs *bufs,
                            uint32_t res_size, uint32_t tot_size,
                            uint32_t rt_size)
{
   memset(bufs, 0, sizeof(*bufs));
   bufs->res_size = res_size;
   bufs->res_priv = calloc(1, res_size);
   bufs->tot_priv = calloc(1, tot_size);
   if (rt_size)
      bufs->rt_priv = calloc(1, rt_size);
   return bufs->res_priv && bufs->tot_priv && (rt_size == 0 || bufs->rt_priv);
}

static void
wddm_shared_priv_bufs_free(struct wddm_shared_priv_bufs *bufs)
{
   free(bufs->rt_priv);
   free(bufs->res_priv);
   free(bufs->tot_priv);
   memset(bufs, 0, sizeof(*bufs));
}

/*
 * 打开成功之后任一步失败的两路共用收尾：键控互斥与同步对象（两路各自传这次
 * 打开回的句柄，全局句柄一路为 0、不调销毁入口）、关这次打开的资源句柄，再放
 * 三块缓冲。不销毁 D3D 侧的分配。
 */
static void
wddm_shared_open_err(struct pan_wddm_kmod_dev *wdev, D3DKMT_HANDLE h_resource,
                     D3DKMT_HANDLE h_keyed_mutex, D3DKMT_HANDLE h_sync_object,
                     struct wddm_shared_priv_bufs *bufs)
{
   wddm_close_shared_sync(wdev, h_resource, h_keyed_mutex, h_sync_object);
   wddm_close_opened_resource(wdev, h_resource);
   wddm_shared_priv_bufs_free(bufs);
}

/*
 * NT 句柄导入成功之后，拿 D3D12 自建对象的描述块打包，与内核交回的运行时私有数据
 * 逐双字比（pan_wddm_rt_priv_compare），第一次可比的比对定下本进程的结论
 * （pan_wddm_rt_family_record，先到先得、之后不变）。系统运行时是同族未核实的
 * 修订号时，导出凭这个结论决定写不写运行时私有数据；核实过的版本同样比对、记结论、
 * 写一行，不改变任何行为，作为活数据上的正对照。全局句柄一路不比（D3D12 只按 NT
 * 句柄共享）。
 *
 * 不比的情形（直接返回）：已有结论；运行时私有数据不是 280 字节或资源级私有数据
 * 短于头部加描述块；描述块不合格（import_tail 成功不代表描述块合格：D3D12 建的堆
 * 与提交缓冲头部全 0 时只核分配级，见 wddm_shared_priv_check）；不可比（不是 D3D12
 * 自建、不在样本库覆盖的两类）；系统运行时表外或读不到。调用方不持 kmod 的锁。
 * Linux 来宾档不编 pan_wddm_rt_version.c，没有结论可记，空函数。
 */
#ifndef _WIN32
static void
wddm_rt_family_note_import(D3DKMT_HANDLE h_allocation, const uint8_t *res_priv,
                           uint32_t res_size, uint64_t alloc_size,
                           const void *rt, uint32_t rt_size)
{
   (void)h_allocation;
   (void)res_priv;
   (void)res_size;
   (void)alloc_size;
   (void)rt;
   (void)rt_size;
}
#else
static void
wddm_rt_family_note_import(D3DKMT_HANDLE h_allocation, const uint8_t *res_priv,
                           uint32_t res_size, uint64_t alloc_size,
                           const void *rt, uint32_t rt_size)
{
   struct pan_wddm_rt_family_note note;
   struct pan_wddm_shared_desc desc;
   struct pan_wddm_rt_cmp cmp;
   enum pan_wddm_rt_cmp_result result;
   enum pan_wddm_rt_runtime_class cls;
   char why[WDDM_RT_WHY_BYTES];
   uint32_t ms = 0, ls = 0;

   if (pan_wddm_rt_family_get().verdict != PAN_WDDM_RT_FAMILY_PENDING)
      return;
   if (rt == NULL || rt_size != PAN_WDDM_RT_PRIV_BYTES || res_priv == NULL ||
       res_size < PAN_WDDM_SHARED_PRIV_BYTES)
      return;
   if (!pan_wddm_shared_desc_check(res_priv + PAN_WDDM_SHARED_HEAD_BYTES,
                                   res_size - PAN_WDDM_SHARED_HEAD_BYTES,
                                   alloc_size, NULL, NULL, NULL))
      return;
   /* 资源级私有数据是内核拷回的字节，不保证按结构对齐，拷到局部结构再读 */
   memcpy(&desc, res_priv + PAN_WDDM_SHARED_HEAD_BYTES, sizeof(desc));
   result = pan_wddm_rt_priv_compare(&desc, rt, rt_size, &cmp);
   if (result == PAN_WDDM_RT_CMP_NOT_COMPARABLE)
      return;
   cls = wddm_rt_runtime_class(why, sizeof(why), NULL, &ms, &ls);
   if (cls == PAN_WDDM_RT_RUNTIME_UNKNOWN)
      return;

   memset(&note, 0, sizeof(note));
   note.verdict = result == PAN_WDDM_RT_CMP_EQUAL ? PAN_WDDM_RT_FAMILY_EQUAL
                                                  : PAN_WDDM_RT_FAMILY_DIFFERENT;
   note.ms = ms;
   note.ls = ls;
   note.compared = cmp.compared;
   note.bad_off = cmp.bad_off;
   note.mine = cmp.mine;
   note.theirs = cmp.theirs;
   snprintf(note.object, sizeof(note.object), "%s",
            cmp.cls == PAN_WDDM_RT_CMP_TEXTURE ? "texture" : "buffer");
   if (!pan_wddm_rt_family_record(&note))
      return;   /* 别的线程先记下了 */

   if (result == PAN_WDDM_RT_CMP_EQUAL)
      mesa_logi("pan_wddm_kmod: runtime private data compare: D3D12-created %s "
                "hAllocation=0x%X system runtime %u.%u.%u.%u class=%s "
                "result=equal compared=%u (logged once)", note.object,
                (unsigned)h_allocation, PAN_WDDM_RT_VERSION_PARTS(ms, ls),
                cls == PAN_WDDM_RT_RUNTIME_VERIFIED ? "verified" : "same-family",
                (unsigned)note.compared);
   else
      mesa_loge("pan_wddm_kmod: runtime private data compare: D3D12-created %s "
                "hAllocation=0x%X system runtime %u.%u.%u.%u class=%s "
                "result=different compared=%u off=0x%03x mine=0x%08x "
                "runtime=0x%08x (logged once)", note.object,
                (unsigned)h_allocation, PAN_WDDM_RT_VERSION_PARTS(ms, ls),
                cls == PAN_WDDM_RT_RUNTIME_VERIFIED ? "verified" : "same-family",
                (unsigned)note.compared, (unsigned)note.bad_off,
                (unsigned)note.mine, (unsigned)note.theirs);
}
#endif /* _WIN32 */

/*
 * 按 NT 句柄打开共享资源。步骤照开发板验过的 kmtsmoke -Share 开侧
 *
 */
static struct pan_kmod_bo *
wddm_shared_open_nt(struct pan_wddm_kmod_dev *wdev, struct pan_kmod_dev *dev,
                    void *nt_handle, uint64_t expected_size,
                    enum pan_wddm_shared_priv_mode mode,
                    struct pan_wddm_shared_import *out)
{
   static uint32_t open_fail_count, import_count;
   D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE qr;
   D3DKMT_OPENRESOURCEFROMNTHANDLE orr;
   D3DDDI_OPENALLOCATIONINFO2 oi;
   struct wddm_shared_priv_bufs bufs;
   const RKG_ALLOC_PRIV2 *ap = NULL;
   struct pan_wddm_shared_surf surf;
   struct pan_kmod_bo *bo;
   uint32_t ap_size = 0, tot_in = 0, n;
   NTSTATUS nt;

   memset(&qr, 0, sizeof(qr));
   memset(&orr, 0, sizeof(orr));
   memset(&oi, 0, sizeof(oi));
   memset(&bufs, 0, sizeof(bufs));
   memset(&surf, 0, sizeof(surf));

   if (!wdev->xport->query_resource_info_from_nt_handle ||
       !wdev->xport->open_resource_from_nt_handle) {
      mesa_loge("OpenResourceFromNtHandle: handle=%p not supported by this "
                "transport (the callback transport has no NT-handle entry)",
                nt_handle);
      return NULL;
   }

   /* 1. 先问长度。pPrivateRuntimeData 为空、PrivateRuntimeDataSize 为 0 时，
    *    PrivateRuntimeDataSize 回运行时私有数据要多大 [SDK: d3dkmthk.h] */
   qr.hDevice = wdev->hDevice;
   qr.hNtHandle = nt_handle;
   nt = PAN_WDDM_CALL(wdev, query_resource_info_from_nt_handle, &qr);
   if (nt != 0) {
      mesa_loge("D3DKMTQueryResourceInfoFromNtHandle failed (handle=%p, "
                "nt=0x%08lX)", nt_handle, (unsigned long)nt);
      return NULL;
   }
   if (qr.NumAllocations != 1) {
      mesa_loge("D3DKMTQueryResourceInfoFromNtHandle: handle=%p "
                "NumAllocations=%u, only single-allocation resources import",
                nt_handle, (unsigned)qr.NumAllocations);
      return NULL;
   }
   if (qr.ResourcePrivateDriverDataSize < sizeof(RKG_SURF_PRIV) ||
       qr.ResourcePrivateDriverDataSize > PAN_WDDM_SHARED_PRIV_MAX) {
      mesa_loge("D3DKMTQueryResourceInfoFromNtHandle: handle=%p "
                "ResourcePrivateDriverDataSize=%u, expected %u..%u", nt_handle,
                (unsigned)qr.ResourcePrivateDriverDataSize,
                (unsigned)sizeof(RKG_SURF_PRIV),
                (unsigned)PAN_WDDM_SHARED_PRIV_MAX);
      return NULL;
   }
   if (qr.TotalPrivateDriverDataSize < sizeof(RKG_ALLOC_PRIV2) ||
       qr.TotalPrivateDriverDataSize > PAN_WDDM_SHARED_PRIV_MAX) {
      mesa_loge("D3DKMTQueryResourceInfoFromNtHandle: handle=%p "
                "TotalPrivateDriverDataSize=%u, expected %u..%u", nt_handle,
                (unsigned)qr.TotalPrivateDriverDataSize,
                (unsigned)sizeof(RKG_ALLOC_PRIV2),
                (unsigned)PAN_WDDM_SHARED_PRIV_MAX);
      return NULL;
   }
   if (qr.PrivateRuntimeDataSize > PAN_WDDM_SHARED_RUNTIME_PRIV_MAX) {
      mesa_loge("D3DKMTQueryResourceInfoFromNtHandle: handle=%p "
                "PrivateRuntimeDataSize=%u, expected 0..%u", nt_handle,
                (unsigned)qr.PrivateRuntimeDataSize,
                (unsigned)PAN_WDDM_SHARED_RUNTIME_PRIV_MAX);
      return NULL;
   }

   if (!wddm_shared_priv_bufs_alloc(&bufs, qr.ResourcePrivateDriverDataSize,
                                    qr.TotalPrivateDriverDataSize,
                                    qr.PrivateRuntimeDataSize)) {
      mesa_loge("OpenResourceFromNtHandle: handle=%p failed to allocate private "
                "data buffers (runtime=%u, resource=%u, total=%u bytes)",
                nt_handle, (unsigned)qr.PrivateRuntimeDataSize,
                (unsigned)qr.ResourcePrivateDriverDataSize,
                (unsigned)qr.TotalPrivateDriverDataSize);
      goto err;
   }

   /* 2. 打开。三块缓冲都按 Query 报的长度给：运行时私有数据、资源级私有数据、
    *    总缓冲（各分配的私有数据依次放在里面）。oi 全 0，内核回填分配句柄
    *    [SDK: d3dkmthk.h；d3dukmdt.h]。键控互斥的初始数据
    *    不给：SDK 允许指针空、长度 0，且对方建的互斥已有数据时不会拷
    *    [SDK: d3dkmthk.h] */
   orr.hDevice = wdev->hDevice;
   orr.hNtHandle = nt_handle;
   orr.NumAllocations = qr.NumAllocations;
   orr.pOpenAllocationInfo2 = &oi;
   orr.pPrivateRuntimeData = bufs.rt_priv;
   orr.PrivateRuntimeDataSize = qr.PrivateRuntimeDataSize;
   orr.pResourcePrivateDriverData = bufs.res_priv;
   orr.ResourcePrivateDriverDataSize = bufs.res_size;
   orr.pTotalPrivateDriverDataBuffer = bufs.tot_priv;
   orr.TotalPrivateDriverDataBufferSize = qr.TotalPrivateDriverDataSize;
   tot_in = orr.TotalPrivateDriverDataBufferSize;
   nt = PAN_WDDM_CALL(wdev, open_resource_from_nt_handle, &orr);
   if (nt != 0 || oi.hAllocation == 0) {
      n = p_atomic_inc_return(&open_fail_count);
      if (wddm_log_nt_open_due(n))
         wddm_log_nt_open(MESA_LOG_ERROR, "D3DKMTOpenResourceFromNtHandle failed",
                          nt_handle, nt, &qr, &orr, &oi, tot_in, n);
      goto err;   /* nt 失败时 hResource 为 0，没有句柄要关 */
   }

   ap = wddm_shared_alloc_priv(&oi, bufs.tot_priv, tot_in,
                               orr.TotalPrivateDriverDataBufferSize, &ap_size);
   if (!ap) {
      mesa_loge("D3DKMTOpenResourceFromNtHandle: handle=%p no RKG_ALLOC_PRIV2 "
                "(per-allocation ptr=%p size=%u, total written=%u of %u bytes)",
                nt_handle, oi.pPrivateDriverData,
                (unsigned)oi.PrivateDriverDataSize,
                (unsigned)orr.TotalPrivateDriverDataBufferSize, (unsigned)tot_in);
      goto err;
   }

   bo = wddm_shared_import_tail(wdev, dev, nt_handle,
                                "OpenResourceFromNtHandle", oi.hAllocation,
                                (const uint8_t *)bufs.res_priv, bufs.res_size,
                                ap, ap_size,
                                orr.hResource, orr.hKeyedMutex, orr.hSyncObject,
                                expected_size, mode, &surf, out);
   if (!bo)
      goto err;

   /* D3D12 自建对象：运行时私有数据与打包逐双字比，记本进程的结论 */
   wddm_rt_family_note_import(oi.hAllocation, (const uint8_t *)bufs.res_priv,
                              bufs.res_size, (uint64_t)ap->Size, bufs.rt_priv,
                              qr.PrivateRuntimeDataSize);

   /* 成功也写一行（首次写全，之后计数）开发板据此确认三块缓冲的实际长度，
    * 以及带键控互斥的资源有没有一并打开互斥 */
   n = p_atomic_inc_return(&import_count);
   if (wddm_log_nt_open_due(n)) {
      char what[128];

      snprintf(what, sizeof(what),
               "OpenResourceFromNtHandle: imported %ux%u pitch %u size %" PRIu64
               " format %u", (unsigned)surf.width, (unsigned)surf.height,
               (unsigned)surf.pitch, surf.size, (unsigned)surf.format);
      wddm_log_nt_open(MESA_LOG_INFO, what, nt_handle, nt, &qr, &orr, &oi,
                       tot_in, n);
   }

   wddm_shared_priv_bufs_free(&bufs);
   return bo;

err:
   /* 打开成功之后的失败都在这里：把这次的打开关掉（不销毁分配），句柄不泄漏。
    * 键控互斥与同步对象也关掉，只关这次打开拿到的 */
   wddm_shared_open_err(wdev, orr.hResource, orr.hKeyedMutex, orr.hSyncObject,
                        &bufs);
   return NULL;
}

/*
 * 按全局句柄打开的资源带键控互斥时，按运行时私有数据里的两个全局句柄打开键控
 * 互斥与同步对象（pan_wddm_rt_priv.h 第 2 项）。没有键控互斥时两个出参为 0、
 * 回真。运行时私有数据的块长度不合格、标了键控互斥而句柄为 0、或系统运行时的
 * 版本表外时写一行原因、当作不带键控互斥（两个出参为 0、回真），原因记进
 * *out_skip：资源本身照样能用，之后带键控互斥的提交按记下的原因写拒绝行
 * （pan_wddm_kmod_bo_keyed_mutex_skip）。
 *
 * 两次打开失败（或传输缺入口）时：系统运行时核实过的，写原因并回假，调用方按
 * 打开失败处理：D3D12 运行时打开同类资源时同样在这两步失败时让打开失败
 * （CDevice::QueryAndOpenSharedResource 对两次打开的返回码都 ThrowFailure）。系统
 * 运行时是同族未核实的修订号时，两个句柄的位置只凭结构校验，打开失败时降级为不带
 * 键控互斥导入（RUNTIME_UNVERIFIED，回真）：放宽之后不能比表外差。已经打开的键控
 * 互斥在同步对象打开失败时关掉。
 */
static bool
wddm_shared_open_global_sync(struct pan_wddm_kmod_dev *wdev, uint32_t h_global,
                             const void *rt_priv, uint32_t rt_size,
                             D3DKMT_HANDLE *out_keyed, D3DKMT_HANDLE *out_sync,
                             enum pan_wddm_keyed_mutex_skip *out_skip)
{
   struct pan_wddm_open_shared_sync_args km = { 0 }, so = { 0 };
   uint32_t g_keyed = 0, g_sync = 0, bad_offset = 0;
   enum pan_wddm_rt_keyed_status st;
   enum pan_wddm_rt_runtime_class rt_class;
   char why[WDDM_RT_WHY_BYTES];
   const char *fallback;
   bool same_family;
   NTSTATUS nt;

   *out_keyed = 0;
   *out_sync = 0;
   *out_skip = PAN_WDDM_KM_SKIP_NONE;

   st = pan_wddm_rt_priv_keyed_mutex(rt_priv, rt_size, &g_keyed, &g_sync,
                                     &bad_offset);
   if (st == PAN_WDDM_RT_KEYED_NONE)
      return true;

   /* 键控互斥两个全局句柄的位置只对版本表里的运行时核实过：系统运行时表外时
    * 不按它们打开，当作不带键控互斥（与块不合格同一处理）。核实与表外两档先判
    * 版本、后判块合格；同族未核实的修订号也先判版本，再凭块合格（下面的
    * MALFORMED 一支）放行 */
   rt_class = wddm_rt_runtime_class(why, sizeof(why), NULL, NULL, NULL);
   if (rt_class == PAN_WDDM_RT_RUNTIME_UNKNOWN) {
      if (pan_wddm_log_now(&rt_version_keyed_logs))
         mesa_loge("OpenResource2: global=0x%08X runtime private data (%u "
                   "bytes) is not read for a keyed mutex: %s; the resource "
                   "is imported without a keyed mutex and submits that "
                   "acquire it are rejected (later cases are not logged)",
                   (unsigned)h_global, (unsigned)rt_size, why);
      *out_skip = PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED;
      return true;
   }
   same_family = rt_class == PAN_WDDM_RT_RUNTIME_SAME_FAMILY;

   if (st == PAN_WDDM_RT_KEYED_MALFORMED) {
      if (pan_wddm_log_now(&rt_keyed_malformed_logs))
         mesa_loge("OpenResource2: global=0x%08X runtime private data (%u "
                   "bytes) is malformed at offset %u: a chunk length is out of "
                   "range, or the keyed mutex flag is set with a zero keyed "
                   "mutex or sync object handle; the resource is imported "
                   "without a keyed mutex (later cases are not logged)",
                   (unsigned)h_global, (unsigned)rt_size, (unsigned)bad_offset);
      *out_skip = PAN_WDDM_KM_SKIP_MALFORMED;
      return true;
   }

   /* 同族未核实的修订号：块的结构校验已经通过（FOUND），按两个全局句柄打开 */
   if (same_family && pan_wddm_log_now(&rt_family_keyed_logs))
      mesa_logw("OpenResource2: global=0x%08X keyed mutex handles are read "
                "from the runtime private data of an unverified revision (%s): "
                "unverified revision, structure check passed (later cases are "
                "not logged)", (unsigned)h_global, why);
   /* 同族一支打开失败时的后缀：降级为不带键控互斥导入，不让导入失败（放宽之后的
    * 行为不能比表外差，表外是"导入成功、不带键控互斥"） */
   fallback = same_family ? "; the runtime revision is not verified, so the "
                            "resource is imported without a keyed mutex"
                          : "";

   if (!wdev->xport->open_keyed_mutex2 ||
       !wdev->xport->open_synchronization_object) {
      if (pan_wddm_log_now(&rt_keyed_no_xport_logs))
         mesa_loge("OpenResource2: global=0x%08X carries a keyed mutex (global "
                   "keyed mutex=0x%08X sync object=0x%08X) but this transport "
                   "has no entry to open it (later cases are not logged)%s",
                   (unsigned)h_global, (unsigned)g_keyed, (unsigned)g_sync,
                   fallback);
      goto open_failed;
   }

   km.h_shared = g_keyed;
   nt = PAN_WDDM_CALL(wdev, open_keyed_mutex2, &km);
   if (nt != 0 || km.h_local == 0) {
      if (pan_wddm_log_now(&rt_keyed_open_fail_logs))
         mesa_loge("D3DKMTOpenKeyedMutex2 failed (resource global=0x%08X, keyed "
                   "mutex global=0x%08X, nt=0x%08lX, hKeyedMutex=0x%X; later "
                   "cases are not logged)%s", (unsigned)h_global,
                   (unsigned)g_keyed, (unsigned long)nt, (unsigned)km.h_local,
                   fallback);
      goto open_failed;
   }

   so.h_shared = g_sync;
   nt = PAN_WDDM_CALL(wdev, open_synchronization_object, &so);
   if (nt != 0 || so.h_local == 0) {
      if (pan_wddm_log_now(&rt_sync_open_fail_logs))
         mesa_loge("D3DKMTOpenSynchronizationObject failed (resource "
                   "global=0x%08X, sync object global=0x%08X, nt=0x%08lX, "
                   "hSyncObject=0x%X); closing the keyed mutex opened before it "
                   "(later cases are not logged)%s", (unsigned)h_global,
                   (unsigned)g_sync, (unsigned long)nt, (unsigned)so.h_local,
                   fallback);
      wddm_close_shared_sync(wdev, 0, (D3DKMT_HANDLE)km.h_local, 0);
      goto open_failed;
   }

   *out_keyed = (D3DKMT_HANDLE)km.h_local;
   *out_sync = (D3DKMT_HANDLE)so.h_local;
   return true;

open_failed:
   if (!same_family)
      return false;
   /* 同族降级：原因行已带后缀（各只写第一次），这里只计数 */
   rt_version_keyed_logs++;
   *out_skip = PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED;
   return true;
}

/*
 * 按全局句柄（IDXGIResource::GetSharedHandle）打开共享资源：
 * D3DKMTQueryResourceInfo 问长度，D3DKMTOpenResource2 打开。打开回来的没有
 * 键控互斥的两个出参（SDK 结构里没有这两个字段），带键控互斥的资源按运行时私有
 * 数据里的全局句柄另外打开（wddm_shared_open_global_sync）其余步骤与 NT 路径
 * 相同（核对、导入、归属改为打开档、最后一次放关这次打开）。
 */
static struct pan_kmod_bo *
wddm_shared_open_global(struct pan_wddm_kmod_dev *wdev, struct pan_kmod_dev *dev,
                        uint32_t h_global, uint64_t expected_size,
                        enum pan_wddm_shared_priv_mode mode,
                        struct pan_wddm_shared_import *out)
{
   static uint32_t open_fail_count, import_count;
   struct pan_wddm_global_resource_info info;
   struct pan_wddm_global_open_args o;
   D3DDDI_OPENALLOCATIONINFO2 oi;
   struct wddm_shared_priv_bufs bufs;
   const RKG_ALLOC_PRIV2 *ap = NULL;
   struct pan_wddm_shared_surf surf;
   struct pan_kmod_bo *bo;
   uint32_t ap_size = 0, tot_in = 0, n;
   D3DKMT_HANDLE h_keyed = 0, h_sync = 0;
   enum pan_wddm_keyed_mutex_skip km_skip = PAN_WDDM_KM_SKIP_NONE;
   NTSTATUS nt;

   memset(&info, 0, sizeof(info));
   memset(&o, 0, sizeof(o));
   memset(&oi, 0, sizeof(oi));
   memset(&bufs, 0, sizeof(bufs));
   memset(&surf, 0, sizeof(surf));

   if (!wdev->xport->query_resource_info || !wdev->xport->open_resource2) {
      mesa_loge("D3DKMTQueryResourceInfo: global=0x%08X not supported by this "
                "transport (the callback transport has no global-handle entry)",
                (unsigned)h_global);
      return NULL;
   }

   info.hdevice = wdev->hDevice;
   info.hglobal_share = h_global;
   nt = PAN_WDDM_CALL(wdev, query_resource_info, &info);
   if (nt != 0) {
      mesa_loge("D3DKMTQueryResourceInfo failed (global=0x%08X, nt=0x%08lX)",
                (unsigned)h_global, (unsigned long)nt);
      return NULL;
   }
   if (info.num_allocations != 1) {
      mesa_loge("D3DKMTQueryResourceInfo: global=0x%08X NumAllocations=%u, "
                "only single-allocation resources import", (unsigned)h_global,
                (unsigned)info.num_allocations);
      return NULL;
   }
   if (info.res_priv_size < sizeof(RKG_SURF_PRIV) ||
       info.res_priv_size > PAN_WDDM_SHARED_PRIV_MAX) {
      mesa_loge("D3DKMTQueryResourceInfo: global=0x%08X "
                "ResourcePrivateDriverDataSize=%u, expected %u..%u",
                (unsigned)h_global, (unsigned)info.res_priv_size,
                (unsigned)sizeof(RKG_SURF_PRIV),
                (unsigned)PAN_WDDM_SHARED_PRIV_MAX);
      return NULL;
   }
   if (info.total_priv_size < sizeof(RKG_ALLOC_PRIV2) ||
       info.total_priv_size > PAN_WDDM_SHARED_PRIV_MAX) {
      mesa_loge("D3DKMTQueryResourceInfo: global=0x%08X "
                "TotalPrivateDriverDataSize=%u, expected %u..%u",
                (unsigned)h_global, (unsigned)info.total_priv_size,
                (unsigned)sizeof(RKG_ALLOC_PRIV2),
                (unsigned)PAN_WDDM_SHARED_PRIV_MAX);
      return NULL;
   }
   if (info.runtime_priv_size > PAN_WDDM_SHARED_RUNTIME_PRIV_MAX) {
      mesa_loge("D3DKMTQueryResourceInfo: global=0x%08X "
                "PrivateRuntimeDataSize=%u, expected 0..%u", (unsigned)h_global,
                (unsigned)info.runtime_priv_size,
                (unsigned)PAN_WDDM_SHARED_RUNTIME_PRIV_MAX);
      return NULL;
   }

   if (!wddm_shared_priv_bufs_alloc(&bufs, info.res_priv_size,
                                    info.total_priv_size,
                                    info.runtime_priv_size)) {
      mesa_loge("OpenResource2: global=0x%08X failed to allocate private "
                "data buffers (runtime=%u, resource=%u, total=%u bytes)",
                (unsigned)h_global, (unsigned)info.runtime_priv_size,
                (unsigned)info.res_priv_size, (unsigned)info.total_priv_size);
      goto err;
   }

   /* 打开：一块分配，三块缓冲按 Query 报的长度给。全局句柄的打开只回资源句柄，
    * 分配句柄由内核回填进 oi（与 NT 路径同） */
   o.hdevice = wdev->hDevice;
   o.hglobal_share = h_global;
   o.alloc_info = &oi;
   o.runtime_priv_size = info.runtime_priv_size;
   o.runtime_priv = bufs.rt_priv;
   o.res_priv_size = bufs.res_size;
   o.res_priv = bufs.res_priv;
   o.total_priv_size = info.total_priv_size;
   o.total_priv = bufs.tot_priv;
   tot_in = o.total_priv_size;
   nt = PAN_WDDM_CALL(wdev, open_resource2, &o);
   if (nt != 0 || oi.hAllocation == 0) {
      n = p_atomic_inc_return(&open_fail_count);
      if (wddm_log_nt_open_due(n))
         mesa_loge("D3DKMTOpenResource2 failed (global=0x%08X, nt=0x%08lX; "
                   "query out: NumAllocations=%u runtime=%u resource=%u "
                   "total=%u; open in: runtime=%u(%s) resource=%u(%s) "
                   "total=%u(%s); open out: hResource=0x%X hAllocation=0x%X "
                   "total written=%u) (%u times)", (unsigned)h_global,
                   (unsigned long)nt, (unsigned)info.num_allocations,
                   (unsigned)info.runtime_priv_size, (unsigned)bufs.res_size,
                   (unsigned)info.total_priv_size,
                   (unsigned)info.runtime_priv_size,
                   bufs.rt_priv ? "buf" : "null", (unsigned)bufs.res_size,
                   bufs.res_priv ? "buf" : "null", (unsigned)tot_in,
                   bufs.tot_priv ? "buf" : "null", (unsigned)o.h_resource,
                   (unsigned)oi.hAllocation, (unsigned)o.total_priv_size, n);
      goto err;   /* nt 失败时 hResource 为 0，没有句柄要关 */
   }

   ap = wddm_shared_alloc_priv(&oi, bufs.tot_priv, tot_in, o.total_priv_size,
                               &ap_size);
   if (!ap) {
      mesa_loge("OpenResource2: global=0x%08X no RKG_ALLOC_PRIV2 "
                "(per-allocation ptr=%p size=%u, total written=%u of %u bytes)",
                (unsigned)h_global, oi.pPrivateDriverData,
                (unsigned)oi.PrivateDriverDataSize, (unsigned)o.total_priv_size,
                (unsigned)tot_in);
      goto err;
   }

   /* 全局句柄的打开不回键控互斥与同步对象句柄（结构里没有这两个出参）。
    * 带键控互斥的资源把两者的全局句柄记在运行时私有数据里，按它们各打开一次
    * （与 D3D12 运行时打开同类资源的做法相同，见 pan_wddm_rt_priv.h） */
   if (!wddm_shared_open_global_sync(wdev, h_global, bufs.rt_priv,
                                     info.runtime_priv_size, &h_keyed,
                                     &h_sync, &km_skip))
      goto err;

   bo = wddm_shared_import_tail(wdev, dev, (void *)(uintptr_t)h_global,
                                "OpenResource2", oi.hAllocation,
                                (const uint8_t *)bufs.res_priv, bufs.res_size,
                                ap, ap_size,
                                o.h_resource, h_keyed, h_sync,
                                expected_size, mode, &surf, out);
   if (!bo)
      goto err;
   /* 同一分配已导入过时 BO 沿用已有的两个句柄，原因只在没有句柄时记 */
   if (to_wddm_bo(bo)->h_keyed_mutex == 0)
      to_wddm_bo(bo)->keyed_mutex_skip = (uint32_t)km_skip;

   n = p_atomic_inc_return(&import_count);
   if (wddm_log_nt_open_due(n))
      mesa_logi("OpenResource2: imported %ux%u pitch %u size %" PRIu64
                " format %u (global=0x%08X, hResource=0x%X hAllocation=0x%X, "
                "runtime=%u resource=%u total=%u of %u bytes) (%u times)",
                (unsigned)surf.width, (unsigned)surf.height,
                (unsigned)surf.pitch, surf.size, (unsigned)surf.format,
                (unsigned)h_global, (unsigned)o.h_resource,
                (unsigned)oi.hAllocation, (unsigned)info.runtime_priv_size,
                (unsigned)bufs.res_size, (unsigned)o.total_priv_size,
                (unsigned)tot_in, n);

   wddm_shared_priv_bufs_free(&bufs);
   return bo;

err:
   wddm_shared_open_err(wdev, o.h_resource, h_keyed, h_sync, &bufs);
   return NULL;
}

/*
 * 按名字取本进程的 NT 句柄（D3DKMTOpenNtHandleFromName），交给 NT 路径打开，
 * 返回前关掉这个 NT 句柄（成功与失败都关）。名字打不开时只写原因，不调后面的
 * 入口。name 是 Win32 名字，KMT 传输把它换成对象管理器的完整路径，换法见
 * pan_wddm_xport.h 的结构注与 pan_wddm_nt_name.h。
 */
#define PAN_WDDM_SHARED_GENERIC_ALL 0x10000000u

static struct pan_kmod_bo *
wddm_shared_open_name(struct pan_wddm_kmod_dev *wdev, struct pan_kmod_dev *dev,
                      const uint16_t *name, uint64_t expected_size,
                      enum pan_wddm_shared_priv_mode mode,
                      struct pan_wddm_shared_import *out)
{
   struct pan_wddm_open_nt_name_args args;
   struct pan_kmod_bo *bo;
   NTSTATUS nt;

   if (!wdev->xport->open_nt_handle_from_name) {
      mesa_loge("D3DKMTOpenNtHandleFromName: name=\"%ls\" not supported by this "
                "transport (the callback transport has no name entry)",
                (const wchar_t *)name);
      return NULL;
   }

   memset(&args, 0, sizeof(args));
   args.desired_access = PAN_WDDM_SHARED_GENERIC_ALL;
   args.name = name;
   nt = PAN_WDDM_CALL(wdev, open_nt_handle_from_name, &args);
   if (nt != 0 || args.nt_handle == NULL) {
      /* session 是传输把 Win32 名字换成对象路径时用的会话号（0 对应
       * \BaseNamedObjects，n 对应 \Sessions\<n>\BaseNamedObjects） */
      mesa_loge("D3DKMTOpenNtHandleFromName failed (name=\"%ls\", session=%u, "
                "desired_access=0x%08X, nt=0x%08lX, hNtHandle=%p)",
                (const wchar_t *)name, (unsigned)args.session_id,
                (unsigned)PAN_WDDM_SHARED_GENERIC_ALL,
                (unsigned long)nt, args.nt_handle);
      wddm_close_nt_handle(args.nt_handle);
      return NULL;
   }

   bo = wddm_shared_open_nt(wdev, dev, args.nt_handle, expected_size, mode, out);
   wddm_close_nt_handle(args.nt_handle);
   return bo;
}

struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared(struct pan_kmod_dev *dev,
                               const struct pan_wddm_shared_src *src,
                               uint64_t expected_size,
                               enum pan_wddm_shared_priv_mode mode,
                               struct pan_wddm_shared_import *out)
{
   struct pan_wddm_kmod_dev *wdev;

   if (out != NULL)
      memset(out, 0, sizeof(*out));

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops || src == NULL) {
      mesa_loge("pan_wddm_kmod_bo_import_shared: bad args (dev=%p src=%p)",
                (void *)dev, (const void *)src);
      return NULL;
   }
   wdev = to_wddm_dev(dev);

   switch (src->type) {
   case PAN_WDDM_SHARED_SRC_NT_HANDLE:
      if (src->nt_handle == NULL) {
         mesa_loge("pan_wddm_kmod_bo_import_shared: NT handle source with a "
                   "null handle");
         return NULL;
      }
      return wddm_shared_open_nt(wdev, dev, src->nt_handle, expected_size, mode,
                                 out);
   case PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE:
      if (src->global_handle == 0) {
         mesa_loge("pan_wddm_kmod_bo_import_shared: global handle source with a "
                   "zero handle");
         return NULL;
      }
      return wddm_shared_open_global(wdev, dev, src->global_handle,
                                     expected_size, mode, out);
   case PAN_WDDM_SHARED_SRC_NAME:
      if (src->name == NULL) {
         mesa_loge("pan_wddm_kmod_bo_import_shared: name source with a null name");
         return NULL;
      }
      return wddm_shared_open_name(wdev, dev, src->name, expected_size, mode,
                                   out);
   default:
      mesa_loge("pan_wddm_kmod_bo_import_shared: unknown source type %d",
                (int)src->type);
      return NULL;
   }
}

/*
 *  入口保留为新入口的包装：来源是 NT 句柄，核对口径是 NT 导入档
 * （头部全 0 仍然拒绝）。行为与日志逐项不变；键控互斥与同步对象照旧记在 BO 上、
 * 最后一次放时关。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared_nt_handle(struct pan_kmod_dev *dev,
                                         void *nt_handle, uint64_t expected_size,
                                         struct pan_wddm_shared_surf *out_surf)
{
   struct pan_wddm_shared_src src;
   struct pan_wddm_shared_import import;
   struct pan_kmod_bo *bo;

   if (!dev || dev->ops != &pan_wddm_kmod_ops || !nt_handle) {
      mesa_loge("pan_wddm_kmod_bo_import_shared_nt_handle: bad args (nt_handle=%p)",
                nt_handle);
      return NULL;
   }

   memset(&src, 0, sizeof(src));
   src.type = PAN_WDDM_SHARED_SRC_NT_HANDLE;
   src.nt_handle = nt_handle;

   /* 交回的表面描述与导入同口径（核对结果从同一份私有数据来）。
    * 只有"头部有效"的资源走到这里：NT 导入档拒绝全 0 的头部 */
   bo = pan_wddm_kmod_bo_import_shared(dev, &src, expected_size,
                                       WDDM_SHARED_PRIV_NT_IMPORT, &import);
   if (bo != NULL && out_surf != NULL)
      *out_surf = import.surf;
   return bo;
}

/*
 * 按全局共享句柄打开 D3D 用户态驱动建的共享资源，交回与 NT 句柄入口同形的
 * 表面描述。D3D10 的 D3D10_RESOURCE_MISC_SHARED 与 D3D9Ex 的 pSharedHandle 给
 * 出的都是这种旧式全局共享句柄，D3D10 没有 NT 句柄的标志。
 *
 * 句柄是 32 位的 D3DKMT_HANDLE，不是进程句柄：这一路任何路径都不 CloseHandle。
 * 调用方把 D3D10、D3D9Ex 接口给出的 HANDLE 截成 32 位，截断前高 32 位不为 0
 * 由调用方拒绝，入口只收截好的值。
 *
 * 与 NT 句柄入口的差别：查询用 D3DKMTQueryResourceInfo，打开用
 * D3DKMTOpenResource2；打开只回资源句柄，没有键控互斥与同步对象两个出参，
 * BO 上这两项恒 0、释放时跳过。核对口径与 NT 句柄入口相同（NT 导入档：线性、
 * 单 mip、单层、单采样，行距 256 字节对齐），因为这条路的私有数据同样由建侧
 * D3D 用户态驱动按同一份约定填写。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared_global_handle(struct pan_kmod_dev *dev,
                                             uint32_t global_handle,
                                             struct pan_wddm_shared_surf *out_surf)
{
   struct pan_wddm_shared_src src;
   struct pan_wddm_shared_import import;
   struct pan_kmod_bo *bo;

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops || global_handle == 0) {
      mesa_loge("pan_wddm_kmod_bo_import_shared_global_handle: bad args "
                "(dev=%p global=0x%08X)", (void *)dev, (unsigned)global_handle);
      return NULL;
   }

   memset(&src, 0, sizeof(src));
   src.type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE;
   src.global_handle = global_handle;

   bo = pan_wddm_kmod_bo_import_shared(dev, &src, 0,
                                       WDDM_SHARED_PRIV_NT_IMPORT, &import);
   if (bo != NULL && out_surf != NULL)
      *out_surf = import.surf;
   return bo;
}

/*
 * 显式关掉按导入资源拿到的键控互斥与同步对象两个句柄，之后最后一次放 BO 不再
 * 关它们。调用方持有 BO 的引用，与最后一次放不会并发。
 */
void
pan_wddm_kmod_bo_close_keyed_mutex(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo)
{
   struct pan_wddm_kmod_bo *wbo;
   struct pan_wddm_kmod_dev *wdev;
   D3DKMT_HANDLE h_keyed, h_sync;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops) {
      mesa_loge("pan_wddm_kmod_bo_close_keyed_mutex: bad args (dev=%p bo=%p)",
                (void *)dev, (void *)bo);
      return;
   }

   wbo = to_wddm_bo(bo);
   wdev = to_wddm_dev(dev);
   h_keyed = wbo->h_keyed_mutex;
   h_sync = wbo->h_sync_object;
   if (!h_keyed && !h_sync)
      return;

   wbo->h_keyed_mutex = 0;
   wbo->h_sync_object = 0;
   wddm_close_shared_sync(wdev,
                          (D3DKMT_HANDLE)(uintptr_t)wbo->h_rt_resource,
                          h_keyed, h_sync);
}

uint32_t
pan_wddm_kmod_bo_keyed_mutex_skip(struct pan_kmod_dev *dev,
                                  const struct pan_kmod_bo *bo)
{
   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops)
      return PAN_WDDM_KM_SKIP_NONE;
   return to_wddm_bo(bo)->keyed_mutex_skip;
}

/*
 * 可共享分配的建（入口说明见 pan_wddm_xport.h）。
 *
 * 与 wddm_bo_alloc 走同一段建法（wddm_bo_alloc_commit），差别只有三项：Flags 置
 * CreateResource | CreateShared（nt 时另置 NtSecuritySharing）、资源级私有数据
 * 挂在 CreateAllocation 上、BO 记下内核回的资源句柄并按它销毁。分配级私有数据
 * 与 BO 标志不变。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_alloc_shared(struct pan_kmod_dev *dev, uint64_t size,
                              uint32_t flags, bool nt, const void *res_priv,
                              uint32_t res_priv_size, uint32_t *out_global_share)
{
   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops) {
      mesa_loge("pan_wddm_kmod_bo_alloc_shared: bad args (dev=%p size=%" PRIu64
                " nt=%d resource private data=%p/%u)", (void *)dev, size,
                (int)nt, res_priv, (unsigned)res_priv_size);
      return NULL;
   }
   if (out_global_share != NULL)
      *out_global_share = 0;

   struct pan_kmod_bo *bo =
      wddm_bo_alloc_commit(dev, NULL, size, flags, true, nt, res_priv,
                           res_priv_size, out_global_share, NULL);
   if (bo == NULL)
      return NULL;

   /* 与 pan_kmod_bo_alloc 建的 BO 一样登记进句柄表：同一进程按分配句柄再导入
    * 时命中这块 BO 并加引用，不另建第二个 BO；最后一次 pan_kmod_bo_put 清的
    * 也是它自己的表项。槽位已被占时说明同一句柄已有别的 BO，按失败处理。 */
   simple_mtx_lock(&dev->handle_to_bo.lock);
   struct pan_kmod_bo **slot =
      util_sparse_array_get(&dev->handle_to_bo.array, bo->handle);
   bool registered = slot != NULL && *slot == NULL;
   if (registered)
      *slot = bo;
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   if (!registered) {
      mesa_loge("pan_wddm_kmod_bo_alloc_shared: allocation handle=0x%x "
                "size=%" PRIu64 " cannot be entered in the handle table "
                "(field=handle_to_bo slot value=%s), the allocation is "
                "destroyed", bo->handle, bo->size,
                slot == NULL ? "out of memory" : "taken by another BO");
      bo->dev->ops->bo_free(bo);
      if (out_global_share != NULL)
         *out_global_share = 0;
      return NULL;
   }
   return bo;
}

 /*
  * 按 NT 共享建的分配共享成一个 NT 句柄（入口说明见 pan_wddm_xport.h）。
  *
  * 只走 KMT 传输：D3DKMTShareObjects 是 D3D 两侧共用的 Windows 互操作入口，回调
  * 传输与 Linux 来宾都没有对应项，缺这一项时写原因拒绝（与共享栅栏的导出同
  * 口径）。链接计数取 1：一次 D3DKMTShareObjects 调用只交回一个对象。
  */
int
pan_wddm_kmod_bo_share_nt(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                          const void *security_attributes, const uint16_t *name,
                          uint32_t access, void **out_nt_handle)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_kmod_bo *wbo;
   struct pan_wddm_share_objects_args args;
   NTSTATUS nt;

   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops ||
       out_nt_handle == NULL) {
      mesa_loge("pan_wddm_kmod_bo_share_nt: bad args (dev=%p bo=%p out=%p)",
                (void *)dev, (void *)bo, out_nt_handle);
      return -1;
   }
   *out_nt_handle = NULL;

   wbo = to_wddm_bo(bo);
   wdev = to_wddm_dev(dev);

   if (wbo->origin != PAN_WDDM_BO_CREATED_SHARED || !wbo->shared_nt ||
       !wbo->h_kmt_resource) {
      mesa_loge("pan_wddm_kmod_bo_share_nt: bo=%p handle=%u hResource=%u "
                "origin=%d shared_nt=%d, the allocation was not created with "
                "CreateResource|CreateShared|NtSecuritySharing (a global-handle "
                "allocation cannot be exported as an NT handle)",
                (void *)bo, bo->handle, (unsigned)wbo->h_kmt_resource,
                (int)wbo->origin, (int)wbo->shared_nt);
      return -1;
   }

   if (!wdev->xport->share_objects) {
      mesa_loge("pan_wddm_kmod_bo_share_nt: bo=%p hResource=%u not supported by "
                "this transport (D3DKMTShareObjects is a Windows D3D interop "
                "entry and the callback transport has none)",
                (void *)bo, (unsigned)wbo->h_kmt_resource);
      return -1;
   }

   memset(&args, 0, sizeof(args));
   /* access 为 0 时取 GENERIC_ALL：VkExportMemoryWin32HandleInfoKHR::dwAccess
    * 允许为 0，导出句柄的作用与全权句柄相同 */
   args.count = 1;
   args.objects = &wbo->h_kmt_resource;
   args.desired_access = access != 0 ? access : PAN_WDDM_SHARED_GENERIC_ALL;
   args.name = name;
   args.security_attributes = security_attributes;
   /* 不置 OBJ_INHERIT，即使 bInheritHandle 为真：这里导出的句柄由驱动留存到
    * vkFreeMemory，应用拿到的是 DuplicateHandle 出的副本，副本的继承位按
    * bInheritHandle 置（panvk_GetMemoryWin32HandleKHR）。留存的句柄若可继承，
    * 应用建任何继承句柄的子进程都会多带走一份，延长共享对象的寿命 */
   args.attributes = 0;

   nt = PAN_WDDM_CALL(wdev, share_objects, &args);
   if (nt != 0 || args.nt_handle == NULL) {
      mesa_loge("D3DKMTShareObjects failed (hResource=%u, nt=0x%08lX, cObjects=1 "
                "name=%ls session=%u dwDesiredAccess=0x%08X SecurityAttributes=%p "
                "Attributes=0x%X nt_handle=%p)", (unsigned)wbo->h_kmt_resource,
                (unsigned long)(uint32_t)nt, (const wchar_t *)name,
                (unsigned)args.session_id,
                (unsigned)args.desired_access, security_attributes,
                (unsigned)args.attributes, args.nt_handle);
      return -1;
   }

   *out_nt_handle = args.nt_handle;
   return 0;
}

/*
 * 键控互斥的两个原语（入口说明见 pan_wddm_xport.h）。超时按 NT 相对时间换：
 * 负的 100 ns 单位，0 表示不等待，UINT32_MAX 表示无限（pTimeout 传 NULL）。
 * 只走 KMT 传输：取得与释放要真正的键控互斥句柄，回调传输没有这两项。
 * 取得与释放的返回状态按 pan_wddm_keyed_mutex_status.h 的表归类。
 */
int
pan_wddm_kmod_keyed_mutex_acquire(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint32_t timeout_ms, uint64_t *out_fence)
{
   struct pan_wddm_keyed_mutex_args args;
   int64_t timeout_100ns = 0;
   NTSTATUS nt;

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops || out_fence == NULL ||
       h_keyed_mutex == 0) {
      mesa_loge("pan_wddm_kmod_keyed_mutex_acquire: bad args (dev=%p "
                "hKeyedMutex=%u key=%" PRIu64 " out_fence=%p)", (void *)dev,
                (unsigned)h_keyed_mutex, key, out_fence);
      return -1;
   }
   if (!to_wddm_dev(dev)->xport->acquire_keyed_mutex2) {
      mesa_loge("pan_wddm_kmod_keyed_mutex_acquire: hKeyedMutex=%u key=%" PRIu64
                " not supported by this transport (keyed mutexes are opened "
                "through KMT only)", (unsigned)h_keyed_mutex, key);
      return -1;
   }

   memset(&args, 0, sizeof(args));
   args.h_keyed_mutex = h_keyed_mutex;
   args.key = key;
   if (timeout_ms == UINT32_MAX) {
      args.timeout_100ns = NULL;   /* pTimeout = NULL：无限等待 */
   } else {
      timeout_100ns = -((int64_t)timeout_ms * 10000);
      args.timeout_100ns = &timeout_100ns;
   }

   nt = PAN_WDDM_CALL(to_wddm_dev(dev), acquire_keyed_mutex2, &args);
   switch (pan_wddm_keyed_mutex_acquire_class((uint32_t)nt)) {
   case PAN_WDDM_KM_ACQUIRED:
      *out_fence = args.fence_value;
      return 0;
   case PAN_WDDM_KM_ACQUIRED_ABANDONED: {
      /* 遗弃之后内核交回的 FenceValue 恒为 0，不是同步对象的当前值，之后每次
       * 取得都回遗弃一段，任一句柄都能同时"取得"。照 D3D11 运行时的做法按
       * 没有取得处理：不写 *out_fence，调用方不等待、不发信号、不释放 */
      static unsigned abandoned_logs;

      if (pan_wddm_log_now(&abandoned_logs))
         mesa_loge("D3DKMTAcquireKeyedMutex2 (hKeyedMutex=%u, key=%" PRIu64
                   ", nt=0x%08lX, FenceValue=%" PRIu64 "): keyed mutex "
                   "abandoned by its previous owner; not acquired (later "
                   "cases are not logged)", (unsigned)h_keyed_mutex, key,
                   (unsigned long)(uint32_t)nt, args.fence_value);
      return -EOWNERDEAD;
   }
   case PAN_WDDM_KM_TIMEOUT:
      return -ETIMEDOUT;
   case PAN_WDDM_KM_DEVICE_REMOVED:
      return -ENODEV;
   case PAN_WDDM_KM_FAILED:
      break;
   }

   mesa_loge("D3DKMTAcquireKeyedMutex2 failed (hKeyedMutex=%u, key=%" PRIu64
             ", timeout=%u ms, nt=0x%08lX): the keyed mutex is not acquired",
             (unsigned)h_keyed_mutex, key, (unsigned)timeout_ms,
             (unsigned long)(uint32_t)nt);
   return -1;
}

int
pan_wddm_kmod_keyed_mutex_release(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint64_t fence)
{
   struct pan_wddm_keyed_mutex_args args;
   NTSTATUS nt;

   if (dev == NULL || dev->ops != &pan_wddm_kmod_ops || h_keyed_mutex == 0) {
      mesa_loge("pan_wddm_kmod_keyed_mutex_release: bad args (dev=%p "
                "hKeyedMutex=%u key=%" PRIu64 " fence=%" PRIu64 ")", (void *)dev,
                (unsigned)h_keyed_mutex, key, fence);
      return -1;
   }
   if (!to_wddm_dev(dev)->xport->release_keyed_mutex2) {
      mesa_loge("pan_wddm_kmod_keyed_mutex_release: hKeyedMutex=%u key=%" PRIu64
                " not supported by this transport (keyed mutexes are opened "
                "through KMT only)", (unsigned)h_keyed_mutex, key);
      return -1;
   }

   memset(&args, 0, sizeof(args));
   args.h_keyed_mutex = h_keyed_mutex;
   args.key = key;
   args.fence_value = fence;

   nt = PAN_WDDM_CALL(to_wddm_dev(dev), release_keyed_mutex2, &args);
   switch (pan_wddm_keyed_mutex_release_class((uint32_t)nt)) {
   case PAN_WDDM_KM_RELEASED:
      return 0;
   case PAN_WDDM_KM_RELEASED_ABANDONED:
      /* 已释放，互斥曾被遗弃。返回状态原值（正数），由调用方写一行警告 */
      return (int)(uint32_t)nt;
   case PAN_WDDM_KM_RELEASE_DEVICE_REMOVED:
      return -ENODEV;
   case PAN_WDDM_KM_RELEASE_FAILED:
      break;
   }

   mesa_loge("D3DKMTReleaseKeyedMutex2 failed (hKeyedMutex=%u, key=%" PRIu64
             ", FenceValue=%" PRIu64 ", nt=0x%08lX)", (unsigned)h_keyed_mutex,
             key, fence, (unsigned long)(uint32_t)nt);
   return -1;
}

/*
 * rk3588gpu-win：pan_kmod_ops::bo_set_label 的 WDDM 实现。panfrost 给每个 BO
 * 标签、进 BO 缓存时标为 "Unused (BO cache)"，每次都经 pan_kmod_set_bo_label
 * 到这里 ——这就是全部改用途的时机。
 * 有变化时 relabel 打"事件 3（旧值）+ 事件 1（新值）"，没变化什么都不打。
 */
void
pan_wddm_bo_set_label(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                  const char *label)
{
#ifdef _WIN32
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);

   (void)dev;

   wbo->label_semantic = pan_wddm_semantic_from_label(label);

   /* BO 缓存 = 不再属于哪个资源：属主与 Renamed 位一起清 0，用途改成缓存
    * [rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"登记表"的资源重命名一行]。不清的话，
    * 缓存里的 BO 会带着上一个资源的句柄报出去。 */
   if (wbo->label_semantic == PAN_UMDETW_SEMANTIC_BO_CACHE) {
      wbo->h_d3d = 0;
      wbo->usage = 0;
   }

   pan_wddm_bo_report(wbo);
#else
   /* Linux 来宾没有 ETW：标签不参与任何记录，保留入口供 ops 表挂接。 */
   (void)dev;
   (void)bo;
   (void)label;
#endif
}

void
pan_wddm_kmod_bo_set_owner(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                           uint64_t h_d3d, bool renamed)
{
   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops)
      return;

#ifdef _WIN32
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);

   wbo->h_d3d = h_d3d;
   wbo->usage = renamed ? PAN_UMDETW_USAGE_RENAMED : 0;
   pan_wddm_bo_report(wbo);
#else
   /* Linux 来宾没有 ETW：属主只用于分配日志，这里不保存。 */
   (void)h_d3d;
   (void)renamed;
#endif
}

uint64_t
pan_wddm_kmod_bo_owner(const struct pan_kmod_dev *dev,
                       const struct pan_kmod_bo *bo)
{
   if (dev == NULL || bo == NULL || dev->ops != &pan_wddm_kmod_ops)
      return 0;

#ifdef _WIN32
   /* 读记录里的值：改属主与改标签都在登记表的锁里做，这里走同一把锁 */
   return pan_wddm_umdetw_rec_owner(&to_wddm_bo(bo)->umdetw);
#else
   /* Linux 来宾没有分配日志，属主没有记录可读。 */
   (void)bo;
   return 0;
#endif
}

off_t
pan_wddm_bo_get_mmap_offset(struct pan_kmod_bo *bo)
{
   /* 有 bo_mmap op 时 wrapper 走不到这里；pan_kmod_ops 把它当必选 op，占位 */
   (void)bo;
   mesa_loge("bo_get_mmap_offset is not supported by pan_wddm_kmod (use bo_mmap/Lock2)");
   return -1;
}


/* CPU 映射 = Lock2（25 -30；kmtsmoke LockRw k）。PanVK 的全部
 * pan_kmod_bo_mmap 调用都是整 BO（#8），子区间/prot 不支持。
 * 同一 BO 的重复 mmap 返回同一映射（缓存），Unlock2 在 bo_free 与让出时做。
 *
 * 整段在 BO 的映射锁里：读缓存、让出中先收回、Lock2、写缓存与让出、收回、丢
 * 映射互斥。于是返回的指针在返回时一定还映射着，同一 BO 也只做一次 Lock2。
 * 锁里调的内核接口都不等 GPU：Lock2 只取 CPU 虚拟地址，CPU 访问与 GPU 的同步
 * 归用户态驱动自己做 [参考: windows-driver-docs-pr/display/
 * allocation-usage-tracking.md、:28]；让出由内核非阻塞地延后 [参考: 同目录
 * offer-and-reclaim-changes.md]；带分页队列的收回是异步的，回分页 fence，
 * 返回后即可 Lock2、不必等这个 fence [参考: 同文件]。 */
void *
pan_wddm_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size, int prot,
             int flags, void *host_addr)
{
   struct pan_wddm_kmod_bo *wbo = to_wddm_bo(bo);
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(bo->dev);
   D3DKMT_LOCK2 l;
   NTSTATUS nt;

   (void)prot;         /* PanVK 恒 PROT_READ | PROT_WRITE */
   (void)flags;        /* PanVK 恒 MAP_SHARED */
   (void)host_addr;    /* PanVK 恒 NULL */

   /* 只有 GPU 地址的分配不建 CPU 映射：内容在平铺池的分配里，本 BO 只是
    * 身份与地址段。Lock2 会把身份分配整块映射出来，内容与段无关。 */
   if (bo->flags & PAN_KMOD_BO_FLAG_GPU_VA_ONLY) {
      static uint32_t no_cpu_map_logs;

      if (pan_wddm_log_now(&no_cpu_map_logs))
         mesa_loge("pan_wddm_kmod: bo=%p alloc=0x%x has no CPU mapping, it "
                   "only carries the GPU address segment [0x%" PRIX64
                   ", +0x%" PRIX64 ")", (void *)bo, bo->handle,
                   to_wddm_bo(bo)->va_reserve_start,
                   to_wddm_bo(bo)->va_reserve_size);
      return MAP_FAILED;
   }

   if (bo_offset != 0 || size != bo->size) {
      mesa_loge("pan_wddm_kmod only supports whole-BO CPU mappings "
                "(offset=%lld size=%zu, BO size=%" PRIu64 ")",
                (long long)bo_offset, size, bo->size);
      return MAP_FAILED;
   }

   simple_mtx_lock(&wbo->map_lock);
   if (wbo->cpu_map) {
      void *cached = wbo->cpu_map;

      simple_mtx_unlock(&wbo->map_lock);
      return cached;
   }

   /* rk3588gpu-win：让出中的 BO 不能直接映射——先收回（收回把 VidMm 的换入
    * 分页 fence 并进 VM 的 paging_pending，Lock2 再由 VidMm 换页）。内容若已
    * 被丢弃，这里没法告知调用方：只有 BO 缓存那条路径能分辨（在取出时
    * 先收回、拿到结果再决定），这条只兜防御性的调用。收回失败仍往下走，让
    * Lock2 自己报错。 */
   if (wbo->offered) {
      if (pan_wddm_log_now(&map_while_offered_logs))
         mesa_loge("pan_wddm_kmod: bo=%p alloc=0x%x was offered and is being "
                   "mapped, reclaimed first", (void *)bo, bo->handle);
      (void)pan_wddm_bo_reclaim_locked(wdev, wbo);
   }

   memset(&l, 0, sizeof(l));
   l.hDevice = wdev->hDevice;
   l.hAllocation = (D3DKMT_HANDLE)bo->handle;
   nt = PAN_WDDM_CALL(wdev, lock2, &l);
   if (nt != 0 || !l.pData) {
      simple_mtx_unlock(&wbo->map_lock);
      mesa_loge("D3DKMTLock2 failed (nt=0x%08lX, handle=%u)",
                (unsigned long)nt, bo->handle);
      return MAP_FAILED;
   }
   wbo->cpu_map = l.pData;
   simple_mtx_unlock(&wbo->map_lock);
   return l.pData;
}

/* 写回映射的 BO（WB_MMAP，内核报出 RKGPU_CAP_BO_WB_MMAP 与 RKGPU_CAP_BO_CPU_SYNC
 * 两项能力时才有）的缓存维护交给内核做：Windows 的用户态既不能读 CTR_EL0 也不能
 * 执行 DC CVAC/DC CIVAC（进程会以 0xC000001D 退出），所以本后端在建设备时置
 * PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL，pan_kmod_queue_bo_map_sync 只排队、
 * 不做任何缓存指令，排到的操作在这里逐段经 Escape 0xE12 请内核按地址做（内核一侧
 * 是 MmProbeAndLockPages + KeInvalidateRangeAllCaches，见 driver/escape.c 的
 * RkgEscBoCpuSync）。
 *
 * 为什么不是靠 VidMm：WDK 的 DXGK_ALLOCATIONINFOFLAGS.Cached 只写缓存分配用在非一致
 * 段上时由视频内存管理器"在适当的时候"清处理器缓存，没有写那些时机；光圈段上的映射
 * 是常驻的（一次 Lock2 活到分配销毁），锁与换页都不发生在提交边界上，于是 CPU 写进
 * 可缓存映射的内容在 GPU 读时还在处理器缓存里——开发板上视频解码首帧就错
 * 。DXGK_SEGMENTFLAGS.CacheCoherent 也不帮忙：本平台报 0，
 * VidMm 因此从不置 MapApertureSegment.Flags.CacheCoherent，按 DxgkDdiBuildPagingBuffer
 * 的 MAP_APERTURE_SEGMENT 一节也就从不要求驱动在映射时保证一致性。
 *
 * 选 Escape 而不是"提交时由内核按分配表做"：内核要对一段内存做按地址的维护就得有一个
 * 本进程里有效的地址，提交路径上只有分配句柄（VidMm 的 MDL 只在 BuildPagingBuffer 内
 * 有效），而用户态在映射边界手里正好有那个地址。位置与 Linux 上 panthor 把
 * DRM_IOCTL_PANTHOR_BO_SYNC 交给内核同一处，时序因此与上游逐点相同。 */
static unsigned bo_map_sync_refused_logs;
static unsigned bo_map_sync_failed_logs;

static void
wddm_bo_sync_one(struct pan_wddm_kmod_dev *wdev,
                 const struct pan_kmod_deferred_bo_sync *sync,
                 uint64_t va, uint32_t bytes, uint32_t *refused, uint32_t *failed)
{
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET + sizeof(RKG_BO_CPU_SYNC) + 7u) / 8u];
      rkgpu_esc_hdr hdr;
   } buf;
   RKG_BO_CPU_SYNC *q = (RKG_BO_CPU_SYNC *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   const uint32_t op = (sync->type == PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH) ?
                          RKGPU_BO_CPU_SYNC_OP_CLEAN :
                          RKGPU_BO_CPU_SYNC_OP_CLEAN_INVALIDATE;
   int32_t status = 0;
   NTSTATUS nt;

   memset(&buf, 0, sizeof(buf));
   q->Va = va;
   q->Bytes = bytes;
   q->Op = op;
   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_FN_BO_CPU_SYNC,
                               (uint32_t)sizeof(*q), &buf, (uint32_t)sizeof(buf),
                               &status);
   if (nt != 0) {
      (*failed)++;
      if (pan_wddm_log_now(&bo_map_sync_failed_logs))
         mesa_loge("pan_wddm_kmod: Escape(BO_CPU_SYNC) failed: nt=0x%08lX, va=0x%" PRIx64
                   " bytes=%u op=%u (hAdapter=0x%x hDevice=0x%x); the cached range "
                   "may stay dirty in the processor caches (later failures are not "
                   "logged)", (unsigned long)nt, va, bytes, (unsigned)op,
                   (unsigned)wdev->hAdapter, (unsigned)wdev->hDevice);
      return;
   }
   if (status != 0) {
      (*refused)++;
      if (pan_wddm_log_now(&bo_map_sync_refused_logs))
         mesa_loge("pan_wddm_kmod: Escape(BO_CPU_SYNC) refused: status=0x%08lX, "
                   "va=0x%" PRIx64 " bytes=%u op=%u; the kernel rejected the range "
                   "(it must be a mapping of this process and no larger than its "
                   "per-call limit)", (unsigned long)(uint32_t)status, va, bytes,
                   (unsigned)op);
   }
}

int
pan_wddm_flush_bo_map_syncs(struct pan_kmod_dev *dev)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   uint32_t refused = 0, failed = 0;

   util_dynarray_foreach(&dev->pending_bo_syncs.array,
                         struct pan_kmod_deferred_bo_sync, sync) {
      uint64_t va, left;

      if (sync->cpu_ptr == NULL || sync->size == 0)
         continue;

      /* 一段按内核一次能接的上限（RKGPU_BO_CPU_SYNC_MAX_BYTES）切开逐条发：队列里的
       * 长度已经按缓存粒度取整，大块映射会比这一个大 */
      va = (uint64_t)(uintptr_t)sync->cpu_ptr;
      left = sync->size;
      while (left != 0) {
         const uint32_t chunk = (uint32_t)MIN2(left, (uint64_t)RKGPU_BO_CPU_SYNC_MAX_BYTES);

         wddm_bo_sync_one(wdev, sync, va, chunk, &refused, &failed);
         va += chunk;
         left -= chunk;
      }
   }

   /* 失败只计数与写第一行；返回值保持 0：pan_kmod_flush_bo_map_syncs_locked 断言它为 0，
    * 而一次维护失败不该让提交失败（图像错与丢一帧的取舍在这里，与上游把 BO_SYNC 的
    * 错误只写日志同一个口径） */
   (void)failed;
   (void)refused;
   return 0;
}

/* BO 级的等待不实现：同一 VM 上可能有几个提交上下文，VM 时间线到点不代表前序
 * 提交全部完成（见 VM 时间线一节），按它判 BO 空闲会提前放行。BO 的空闲由提交方
 * 按每个上下文的提交栅栏记账（gallium/drivers/panfrost/pan_bo_sync.h）gallium 与
 * PanVK 在 Windows 上都不调这一项。调到时回 false（"没等到"），第一次写一行原因，
 * 之后只计数。 */
static unsigned bo_wait_refused_logs;

bool
pan_wddm_bo_wait(struct pan_kmod_bo *bo, int64_t timeout_ns, bool for_read_only_access)
{
   if (pan_wddm_log_now(&bo_wait_refused_logs))
      mesa_loge("pan_wddm_kmod: bo_wait refused (bo=%p alloc=0x%x timeout_ns=%lld "
                "read_only=%d): the WDDM backend keeps no per-BO sync points, "
                "the submitter tracks BO idleness per context", (void *)bo,
                bo->handle, (long long)timeout_ns, for_read_only_access ? 1 : 0);
   return false;
}


#endif /* PAN_WDDM */
