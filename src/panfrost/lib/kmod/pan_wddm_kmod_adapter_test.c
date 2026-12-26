/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 认适配器判定的 PC 单测（meson test，仅 x64 host）。判定函数
 * pan_wddm_kmod_adapter_verdict 不发 D3DKMT 调用、不打日志，这里直接传入它的五个
 * 输入：按 LUID 打开的结果、KMTQAITYPE_ADAPTERTYPE 的返回码与结果、私有查询的
 * 返回码与应答 magic。枚举计数的修正、清零项、交给 Vulkan 的条件用同目录的
 * 纯函数（pan_wddm_kmod_enum_size / pan_wddm_kmod_adapter_slot_usable /
 * pan_wddm_kmod_adapter_for_vulkan）单独传入。
 *
 * 覆盖：
 *   1. 内置虚拟显示器的宿主适配器：type=0x342、IndirectDisplayDevice=1、私有查询
 *      成功且回 'QKGR' → 排除。它也会回本驱动的应答头，所以要按类型先排除。
 *   2. GPU 自己：type=0x10B、IndirectDisplayDevice=0、回 'QKGR' → 认。
 *   3. 类型查询失败 → 位域不可读，按 magic 判（magic 对就认）。
 *   4. 私有查询失败或 magic 不对 + 类型正常 → 不认。
 *   5. 类型查询成功但值清零 → 不排除，按 magic 判（原有语义，显示一侧的过滤只对
 *      类型值非 0 的适配器生效）。
 *   6. 来宾把同一块 GPU 报成两条本驱动适配器：display=1 render=0 的一侧归
 *      display-only、不交给 PanVK；render=1 display=0 的一侧照旧认。
 *   7. 宿主的 Basic Render（type=0x105、SoftwareDevice=1）不是本驱动。
 *   8. 枚举两次调用的个数修正（sizing 多算一个）与清零项（hAdapter/LUID 0）。
 *   9. 按 LUID 打不开时按不是本驱动跳过，不再用 0 句柄查询。
 *  10. 多平面叠加要问的显示适配器：本驱动且带显示源（pan_wddm_kmod_adapter_for_display）。
 *  11. 枚举与识别的整段（wddm_adapter_scan）：用假传输调两个带传输参数的内部入口
 *      （pan_wddm_kmod_find_display_adapter_with_xport、
 *      pan_wddm_kmod_enumerate_adapters_with_xport），核对多台时取第一台、枚举失败
 *      回 -1、没有带源的本驱动适配器时回 -ENOENT、清零项不打开也不关闭、提前结束
 *      时没有访问的枚举句柄也关闭，以及每个句柄恰好关闭一次。
 *  12. 本地预算采样：从真实采样路径截获最终 KMT 结构，核对本地段组、开发板实测
 *      的 64 位预算与零用量、构造的非零用量、采样日志、失败清零、限频和打开 /
 *      关闭配平。
 *  13. 设备一致性与 BO 标志：内核报 selected_coherency=NONE（开发板）时设备不 IO
 *      一致，ACE_LITE、ACE 与其它取值时 IO 一致；只报 RKGPU_CAP_BO_WB_MMAP 一项
 *      能力位时仍不支持 WB_MMAP（可缓存映射还要有按地址维护的入口）。
 *  14. 缓存维护的两条规则与 Escape 0xE12：粒度是 2 的幂且 Windows 的 aarch64 档取
 *      固定 64 字节；Windows 上没有用户态缓存操作（有内核标志的设备因此不走用户态
 *      维护）；两项能力位缺一项都不报可缓存标志；Escape 载荷 RKG_BO_CPU_SYNC 的
 *      码、大小、字段偏移与操作码。
 *
 * 输入按开发板原值：虚拟显示器适配器 type=0x342、宿主 GPU type=0x10B
；来宾两条适配器
 * 的 LUID 0x1E677/0x1E81E 与 render/display 位
；宿主 Basic Render
 * type=0x105 soft=1；
 * 清零项的 hAdapter=0、luid=00000000:00000000
。D3DKMT_ADAPTERTYPE
 * 按整值填，位域布局由 SDK 头保证 [SDK: d3dkmthk.h 的 D3DKMT_ADAPTERTYPE]。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：UMC-KMOD-DEV
 */

#include "pan_wddm_kmod_priv.h"
#include "pan_wddm_xport.h"

/* 缓存维护的两条规则：粒度与"没有用户态缓存操作"的判定在纯头里，x64 主机上直接断言 */
#include "util/cache_ops.h"
#include "util/cache_ops_windows.h"

#include <errno.h>
#include <inttypes.h>
#include <io.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 开发板的 KMTQAITYPE_ADAPTERTYPE 原值 */
#define BOARD_IDD_TYPE 0x342u /* display=1 indirect=1 acg=1 settimings=1 */
#define BOARD_GPU_TYPE 0x10Bu /* render=1 display=1 post=1 acg=1 */
/* 来宾的两条本驱动适配器：开发板只给出 render/display 位，其它位按宿主同款驱动
 * （acg=1）推 [推断]，判定只用 render 位与类型值是否为 0 */
#define GUEST_DISPLAY_TYPE 0x102u /* display=1 acg=1, render=0 */
#define GUEST_RENDER_TYPE  0x101u /* render=1 acg=1, display=0 */
/* 宿主 Basic Render：render=1 soft=1 acg=1。私有查询回成功但应答头清零
 * [推断] */
#define HOST_SOFT_TYPE 0x105u

/* 开发板见过的两个返回码：0 = 成功，0xC0000001 = STATUS_UNSUCCESSFUL */
#define NT_OK   ((NTSTATUS)0)
#define NT_FAIL ((NTSTATUS)0xC0000001L)

/* WARP 一类适配器回成功但把应答头清零 */
#define NO_MAGIC 0u

/* 宿主枚举第二次调用后报 2 个适配器；来宾报 3 个 */
#define HOST_ENUM_FILLED 2u
#define GUEST_ENUM_FILLED 3u

static unsigned fails;

/* ---- 第 11 组的假传输 ----
 * 每台假适配器写枚举给出的句柄、LUID、显示源个数与识别要用的查询结果。按 LUID
 * 打开时给出句柄 FAKE_OPEN_BASE + 下标；关闭逐个句柄计数，核对每个句柄恰好关一次。 */
#define FAKE_MAX 4
#define FAKE_OPEN_BASE 0x1000u

struct fake_adapter {
   D3DKMT_HANDLE enum_h;  /* 枚举给出的句柄；0 与 luid 0 一起表示清零项 */
   uint64_t luid;
   ULONG sources;         /* D3DKMT_ADAPTERINFO.NumOfSources */
   NTSTATUS open_nt;
   NTSTATUS type_nt;
   uint32_t type;         /* KMTQAITYPE_ADAPTERTYPE 的整值 */
   NTSTATUS priv_nt;
   uint32_t magic;        /* 私有应答头的 Magic */
};

static struct fake_adapter fake[FAKE_MAX];
static unsigned fake_n;
static bool fake_enum_fail;
static unsigned fake_opens;
static unsigned fake_enum_closed[FAKE_MAX];
static unsigned fake_open_closed[FAKE_MAX];
static unsigned fake_bad_closes;
static D3DKMT_QUERYVIDEOMEMORYINFO fake_memory_q;
static unsigned fake_memory_queries;
static NTSTATUS fake_memory_nt;
static uint64_t fake_memory_budget;
static uint64_t fake_memory_usage;

static void
fake_reset(const struct fake_adapter *list, unsigned n, bool enum_fail)
{
   memset(fake, 0, sizeof(fake));
   if (n)
      memcpy(fake, list, n * sizeof(*list));
   fake_n = n;
   fake_enum_fail = enum_fail;
   fake_opens = 0;
   memset(fake_enum_closed, 0, sizeof(fake_enum_closed));
   memset(fake_open_closed, 0, sizeof(fake_open_closed));
   fake_bad_closes = 0;
   memset(&fake_memory_q, 0, sizeof(fake_memory_q));
   fake_memory_queries = 0;
   fake_memory_nt = NT_OK;
   fake_memory_budget = 5565833319ull;
   fake_memory_usage = 0;
}

static uint64_t
fake_luid_u64(const LUID *l)
{
   return ((uint64_t)(uint32_t)l->HighPart << 32) | l->LowPart;
}

static int
fake_enum_adapters(void *ctx, D3DKMT_ADAPTERINFO **out, ULONG *out_count)
{
   D3DKMT_ADAPTERINFO *a;
   unsigned i;

   (void)ctx;
   if (fake_enum_fail)
      return -1;
   /* 调用方 free()；0 台时也给出可 free 的指针 */
   a = calloc(fake_n ? fake_n : 1, sizeof(*a));
   if (!a)
      return -1;
   for (i = 0; i < fake_n; i++) {
      a[i].hAdapter = fake[i].enum_h;
      a[i].AdapterLuid.LowPart = (DWORD)fake[i].luid;
      a[i].AdapterLuid.HighPart = (LONG)(fake[i].luid >> 32);
      a[i].NumOfSources = fake[i].sources;
   }
   *out = a;
   *out_count = fake_n;
   return 0;
}

static NTSTATUS
fake_open(void *ctx, D3DKMT_OPENADAPTERFROMLUID *args)
{
   uint64_t luid = fake_luid_u64(&args->AdapterLuid);
   unsigned i;

   (void)ctx;
   for (i = 0; i < fake_n; i++) {
      if (fake[i].luid != luid)
         continue;
      if (fake[i].open_nt != 0)
         return fake[i].open_nt;
      args->hAdapter = FAKE_OPEN_BASE + i;
      fake_opens++;
      return 0;
   }
   return NT_FAIL;
}

static NTSTATUS
fake_close(void *ctx, D3DKMT_CLOSEADAPTER *args)
{
   unsigned i;

   (void)ctx;
   if (args->hAdapter >= FAKE_OPEN_BASE &&
       args->hAdapter < FAKE_OPEN_BASE + fake_n) {
      fake_open_closed[args->hAdapter - FAKE_OPEN_BASE]++;
      return 0;
   }
   for (i = 0; i < fake_n; i++) {
      if (fake[i].enum_h != 0 && fake[i].enum_h == args->hAdapter) {
         fake_enum_closed[i]++;
         return 0;
      }
   }
   fake_bad_closes++;
   return NT_FAIL;
}

static NTSTATUS
fake_query(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   unsigned i;

   (void)ctx;
   if (args->hAdapter < FAKE_OPEN_BASE ||
       args->hAdapter >= FAKE_OPEN_BASE + fake_n)
      return NT_FAIL;
   i = args->hAdapter - FAKE_OPEN_BASE;

   if (args->Type == KMTQAITYPE_ADAPTERTYPE) {
      D3DKMT_ADAPTERTYPE t;

      if (fake[i].type_nt != 0)
         return fake[i].type_nt;
      memset(&t, 0, sizeof(t));
      t.Value = fake[i].type;
      memcpy(args->pPrivateDriverData, &t, sizeof(t));
      return 0;
   }
   if (args->Type == KMTQAITYPE_UMDRIVERPRIVATE) {
      RKG_QAI_PRIV_HDR h;

      if (fake[i].priv_nt != 0)
         return fake[i].priv_nt;
      memcpy(&h, args->pPrivateDriverData, sizeof(h));
      h.Magic = fake[i].magic;
      memcpy(args->pPrivateDriverData, &h, sizeof(h));
      return 0;
   }
   return NT_FAIL;
}

static NTSTATUS APIENTRY
fake_d3dkmt_query_video_memory_info(D3DKMT_QUERYVIDEOMEMORYINFO *args)
{
   fake_memory_q = *args;
   fake_memory_queries++;
   if (fake_memory_nt != NT_OK) {
      /* 失败时也写坏输出，验证调用方不会沿用这次或上一次的字节值 */
      args->Budget = UINT64_MAX;
      args->CurrentUsage = UINT64_MAX - 1;
      return fake_memory_nt;
   }
   if (args->MemorySegmentGroup == D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL) {
      /* 开发板上的错误调用就是这个结果：成功不能证明选中了本地段组 */
      args->Budget = 0;
      args->CurrentUsage = 0;
      return NT_OK;
   }
   if (args->MemorySegmentGroup != D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL)
      return NT_FAIL;
   args->Budget = fake_memory_budget;
   args->CurrentUsage = fake_memory_usage;
   return NT_OK;
}

static NTSTATUS
fake_query_video_memory_info(void *ctx, struct pan_wddm_memory_info_args *args)
{
   (void)ctx;
   return pan_wddm_xport_kmt_query_video_memory_info_with_fn(
      args, fake_d3dkmt_query_video_memory_info);
}

static const struct pan_wddm_xport fake_xport = {
   .enum_adapters = fake_enum_adapters,
   .open_adapter_from_luid = fake_open,
   .close_adapter = fake_close,
   .query_adapter_info = fake_query,
   .query_video_memory_info = fake_query_video_memory_info,
};

/* 每个非清零的枚举句柄与每个打开的句柄都恰好关一次；清零项不打开、不关 */
static void
check_closes(const char *name, unsigned want_opens)
{
   bool pass = fake_opens == want_opens && fake_bad_closes == 0;
   unsigned closed = 0;
   unsigned i;

   for (i = 0; i < fake_n; i++) {
      /* 枚举失败时没有交出句柄，一个也不该关 */
      unsigned want_enum = !fake_enum_fail && fake[i].enum_h != 0 ? 1 : 0;

      if (fake_enum_closed[i] != want_enum || fake_open_closed[i] > 1)
         pass = false;
      closed += fake_open_closed[i];
   }
   if (closed != fake_opens)
      pass = false;

   printf("%s  %-38s opens=%u (want %u) open handles closed=%u "
          "bad_closes=%u\n",
          pass ? "PASS" : "FAIL", name, fake_opens, want_opens, closed,
          fake_bad_closes);
   if (!pass)
      fails++;
}

static void
check_display(const char *name, const struct fake_adapter *list, unsigned n,
              bool enum_fail, int want_ret, uint64_t want_luid,
              unsigned want_sources, unsigned want_opens)
{
   uint64_t luid = 0;
   unsigned sources = 0;
   int ret;
   bool pass;

   fake_reset(list, n, enum_fail);
   ret = pan_wddm_kmod_find_display_adapter_with_xport(&fake_xport, &luid,
                                                       &sources);
   pass = ret == want_ret &&
          (ret != 0 || (luid == want_luid && sources == want_sources));
   printf("%s  %-38s ret=%d luid=0x%llX sources=%u (want %d 0x%llX %u)\n",
          pass ? "PASS" : "FAIL", name, ret, (unsigned long long)luid,
          sources, want_ret, (unsigned long long)want_luid, want_sources);
   if (!pass)
      fails++;
   check_closes(name, want_opens);
}

/* 枚举回调：记下交出的 LUID；交出 stop_after 台之后回非 0 让枚举提前结束 */
static uint64_t enum_first;
static unsigned enum_given_n;
static unsigned enum_stop_after;

static int
enum_cb(uint64_t luid, void *priv)
{
   (void)priv;
   if (enum_given_n == 0)
      enum_first = luid;
   enum_given_n++;
   return enum_given_n >= enum_stop_after ? 1 : 0;
}

static void
check_enumerate(const char *name, const struct fake_adapter *list, unsigned n,
                unsigned stop_after, unsigned want_given, uint64_t want_first,
                unsigned want_opens)
{
   int ret;
   bool pass;

   fake_reset(list, n, false);
   enum_first = 0;
   enum_given_n = 0;
   enum_stop_after = stop_after;
   ret = pan_wddm_kmod_enumerate_adapters_with_xport(&fake_xport, enum_cb, NULL);
   pass = ret == 0 && enum_given_n == want_given &&
          (want_given == 0 || enum_first == want_first);
   printf("%s  %-38s ret=%d given=%u first=0x%llX (want %u 0x%llX)\n",
          pass ? "PASS" : "FAIL", name, ret, enum_given_n,
          (unsigned long long)enum_first, want_given,
          (unsigned long long)want_first);
   if (!pass)
      fails++;
   check_closes(name, want_opens);
}

static const char *
kind_name(enum pan_wddm_kmod_adapter_kind kind)
{
   switch (kind) {
   case PAN_WDDM_ADAPTER_OURS:
      return "ours";
   case PAN_WDDM_ADAPTER_OURS_DISPLAY:
      return "display-only";
   case PAN_WDDM_ADAPTER_INDIRECT:
      return "indirect";
   case PAN_WDDM_ADAPTER_NOT_OURS:
      return "not-ours";
   }
   return "?";
}

static void
check(const char *name, enum pan_wddm_kmod_adapter_kind want, NTSTATUS open_nt,
      NTSTATUS type_nt, uint32_t type_value, NTSTATUS priv_nt, uint32_t magic)
{
   D3DKMT_ADAPTERTYPE type;
   enum pan_wddm_kmod_adapter_kind got;
   bool pass;

   memset(&type, 0, sizeof(type));
   type.Value = type_value;

   got = pan_wddm_kmod_adapter_verdict(open_nt, type_nt, &type, priv_nt, magic);
   pass = got == want;

   printf("%s  %-38s open_nt=0x%08lX type_nt=0x%08lX type=0x%03lX indirect=%u "
          "priv_nt=0x%08lX magic=0x%08lX -> %s (want %s)\n",
          pass ? "PASS" : "FAIL", name, (unsigned long)open_nt,
          (unsigned long)type_nt, (unsigned long)type_value,
          (unsigned)type.IndirectDisplayDevice, (unsigned long)priv_nt,
          (unsigned long)magic, kind_name(got), kind_name(want));

   if (!pass)
      fails++;
}

static void
check_bool(const char *name, bool got, bool want)
{
   bool pass = got == want;

   printf("%s  %-38s got=%u (want %u)\n", pass ? "PASS" : "FAIL", name,
          (unsigned)got, (unsigned)want);

   if (!pass)
      fails++;
}

static void
check_u64(const char *name, uint64_t got, uint64_t want)
{
   bool pass = got == want;

   printf("%s  %-38s got=%" PRIu64 " want=%" PRIu64 "\n",
          pass ? "PASS" : "FAIL", name, got, want);
   if (!pass)
      fails++;
}

/* 设备一致性与 BO 标志：wddm_dev_query_props 按 pan_wddm_kmod_io_coherent 与
 * pan_wddm_kmod_supported_bo_flags 填 is_io_coherent 与 supported_bo_flags，这里
 * 直接传入这两个纯函数。输入取 rk3588gpu_uapi.h 的三个取值：NONE（31，开发板实测
 * GPU_COHERENCY_PROTOCOL 与内核驱动报的 selected_coherency 都是它）、ACE_LITE（0，
 * 假内核未填该字段时的取值）、ACE（1）。另取协议号之外的 2 与 0xFFFFFFFF：上游
 * 只认 NONE 为不一致，其余都按一致 */
static void
check_coherency(void)
{
   /* 旧内核（没有 RKGPU_CAP_BO_WB_MMAP）：与改动前逐项相同 */
   const uint32_t bo_flags = pan_wddm_kmod_supported_bo_flags(0);
   /* 本平台（内核同时报出 RKGPU_CAP_BO_WB_MMAP 与 RKGPU_CAP_BO_CPU_SYNC）：多出两位
    * 可缓存映射的标志。只报前一位的旧包按没有报（见
    * check_cache_ops_and_mmap_sync 与 pan_wddm_kmod_supported_bo_flags） */
   const uint32_t bo_flags_cached = pan_wddm_kmod_supported_bo_flags(
      PAN_WDDM_KMD_CAP_BO_WB_MMAP | PAN_WDDM_KMD_CAP_BO_CPU_SYNC);
   /* 能力位之外的位不影响结论 */
   const uint32_t bo_flags_other =
      pan_wddm_kmod_supported_bo_flags(RKGPU_CAP_HISTORY_BUFFER |
                                       RKGPU_CAP_KMD_CPU_EVENT);

   check_bool("coherency: NONE (board) not IO coherent",
              pan_wddm_kmod_io_coherent(RKGPU_PANTHOR_GPU_COHERENCY_NONE), false);
   check_bool("coherency: 31 not IO coherent", pan_wddm_kmod_io_coherent(31u),
              false);
   check_bool("coherency: ACE_LITE IO coherent",
              pan_wddm_kmod_io_coherent(RKGPU_PANTHOR_GPU_COHERENCY_ACE_LITE),
              true);
   check_bool("coherency: ACE IO coherent",
              pan_wddm_kmod_io_coherent(RKGPU_PANTHOR_GPU_COHERENCY_ACE), true);
   check_bool("coherency: 2 IO coherent", pan_wddm_kmod_io_coherent(2u), true);
   check_bool("coherency: 0xFFFFFFFF IO coherent",
              pan_wddm_kmod_io_coherent(0xFFFFFFFFu), true);

   check_bool("bo flags: no WB_MMAP",
              (bo_flags & PAN_KMOD_BO_FLAG_WB_MMAP) != 0, false);
   check_bool("bo flags: no IO_COHERENT",
              (bo_flags & PAN_KMOD_BO_FLAG_IO_COHERENT) != 0, false);
   check_u64("bo flags: value", bo_flags,
             PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP |
                PAN_KMOD_BO_FLAG_GPU_UNCACHED);
   check_bool("bo flags: no WB_MMAP_COHERENT without the kernel cap",
              (bo_flags & PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT) != 0, false);

   check_bool("bo flags: WB_MMAP with the kernel cap",
              (bo_flags_cached & PAN_KMOD_BO_FLAG_WB_MMAP) != 0, true);
   check_bool("bo flags: WB_MMAP_COHERENT with the kernel cap",
              (bo_flags_cached & PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT) != 0, true);
   check_u64("bo flags: value with the kernel cap", bo_flags_cached,
             PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP |
                PAN_KMOD_BO_FLAG_GPU_UNCACHED | PAN_KMOD_BO_FLAG_WB_MMAP |
                PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT);
   check_u64("bo flags: other caps do not add the cached ones", bo_flags_other,
             PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP |
                PAN_KMOD_BO_FLAG_GPU_UNCACHED);

   /* 私有位的换算：WB_MMAP 与 WB_MMAP_COHERENT 都换算成 F_CPU_CACHED（内核按
    * Cached 建分配），NO_MMAP/GPU_UNCACHED 各有自己的位，其余不带 */
   check_u64("priv flags: none", pan_wddm_kmod_alloc_priv_flags(0), 0);
   check_u64("priv flags: NO_MMAP", pan_wddm_kmod_alloc_priv_flags(
                PAN_KMOD_BO_FLAG_NO_MMAP),
             RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE);
   check_u64("priv flags: GPU_UNCACHED", pan_wddm_kmod_alloc_priv_flags(
                PAN_KMOD_BO_FLAG_GPU_UNCACHED),
             RKG_ALLOC_PRIV_F_UNCACHED);
   check_u64("priv flags: WB_MMAP", pan_wddm_kmod_alloc_priv_flags(
                PAN_KMOD_BO_FLAG_WB_MMAP),
             RKG_ALLOC_PRIV_F_CPU_CACHED);
   check_u64("priv flags: WB_MMAP_COHERENT", pan_wddm_kmod_alloc_priv_flags(
                PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT),
             RKG_ALLOC_PRIV_F_CPU_CACHED);
   check_u64("priv flags: both cached flags are one bit",
             pan_wddm_kmod_alloc_priv_flags(PAN_KMOD_BO_FLAG_WB_MMAP |
                                            PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT),
             RKG_ALLOC_PRIV_F_CPU_CACHED);
   check_u64("priv flags: NO_MMAP + cached", pan_wddm_kmod_alloc_priv_flags(
                PAN_KMOD_BO_FLAG_NO_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT),
             RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE | RKG_ALLOC_PRIV_F_CPU_CACHED);
   check_u64("priv flags: F_CPU_CACHED does not collide with the older bits",
             RKG_ALLOC_PRIV_F_CPU_CACHED & (RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE |
                                            RKG_ALLOC_PRIV_F_EXCLUSIVE |
                                            RKG_ALLOC_PRIV_F_UNCACHED |
                                            RKG_ALLOC_PRIV_F_SCANOUT |
                                            RKG_ALLOC_PRIV_F_SCANOUT_TEST |
                                            RKG_ALLOC_PRIV_F_DISPLAYABLE |
                                            RKG_ALLOC_PRIV_F_HISTORY_BUFFER |
                                            RKG_ALLOC_PRIV_F_SHARE_KMD),
             0);
}

/* 缓存维护的两条规则（可缓存映射的两处根因各一条）：
 *   1. 可缓存的 BO 标志要内核"按 Cached 建分配"与"有按地址维护的入口"两项能力一起
 *      才报——只报前一项的包在开发板上把整条 Vulkan 线弄坏过。
 *   2. Windows 上用户态一条缓存指令都不执行：粒度取固定 64 字节（Cortex-A76/A55 的
 *      CTR_EL0.CWG/DminLine = 0b0100），util_has_cache_ops() 回 false，WDDM 后端因此
 *      把排队的 BO 同步交给内核（Escape 0xE12）。这几条在 x64 主机上就能编、能断言：
 *      粒度常量与"没有用户态缓存操作"的判定在纯头 cache_ops_windows.h 里，Escape 的
 *      载荷结构在主仓库的 uapi 头里。 */
static void
check_cache_ops_and_mmap_sync(void)
{
   const size_t gran = util_cache_granularity();
   const uint64_t both = PAN_WDDM_KMD_CAP_BO_WB_MMAP |
                         PAN_WDDM_KMD_CAP_BO_CPU_SYNC;
   /* 设备标志 → 能不能在用户态做维护（WDDM 后端建设备时按 util_has_cache_ops() 置） */
   struct pan_kmod_dev user_sync = {0};
   struct pan_kmod_dev kernel_sync = {0};

   /* 粒度：0 会让 pan_kmod_queue_bo_map_sync 的取整对齐到 0；必须是 2 的幂且不小于
    * 一个缓存行。x64 主机档取 CPU 的缓存行，Windows 的 aarch64 档取固定值 */
   check_bool("cache ops: granularity is a power of two >= 16",
              gran >= 16 && (gran & (gran - 1)) == 0, true);
   check_u64("cache ops: the Windows arm64 granule is 64 bytes",
             util_cache_granularity_windows(), 64);
   check_u64("cache ops: the Windows arm64 granule matches the header constant",
             UTIL_CACHE_OPS_WINDOWS_GRANULE, util_cache_granularity_windows());
   /* Windows 上没有用户态缓存操作：调用方（pan_kmod_can_sync_bo_map_from_userland）
    * 据此走内核一支，no-op 的 flush 一个都调不到 */
   check_bool("cache ops: Windows reports no user cache ops",
              util_has_user_cache_ops_windows(), false);
   check_bool("cache ops: util_has_cache_ops() agrees on this host build",
              util_has_cache_ops(), util_has_user_cache_ops_windows() ? true : false);

   /* 设备标志与用户态维护的判定 */
   kernel_sync.flags = PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL;
   check_bool("mmap sync: the kernel flag keeps the sync out of userland",
              pan_kmod_can_sync_bo_map_from_userland(&kernel_sync), false);
   check_bool("mmap sync: without the flag the host build decides",
              pan_kmod_can_sync_bo_map_from_userland(&user_sync),
              util_has_cache_ops());

   /* 两项能力位缺一项都不报可缓存映射 */
   check_bool("bo flags: WB_MMAP alone does not report the cached flags",
              (pan_wddm_kmod_supported_bo_flags(PAN_WDDM_KMD_CAP_BO_WB_MMAP) &
               (PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT)) != 0,
              false);
   check_bool("bo flags: BO_CPU_SYNC alone does not report the cached flags",
              (pan_wddm_kmod_supported_bo_flags(PAN_WDDM_KMD_CAP_BO_CPU_SYNC) &
               (PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT)) != 0,
              false);
   check_bool("bo flags: both caps report the cached flags",
              (pan_wddm_kmod_supported_bo_flags(both) &
               (PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT)) ==
                 (PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT),
              true);
   check_u64("bo flags: other caps plus both cached ones",
             pan_wddm_kmod_supported_bo_flags(both | RKGPU_CAP_HISTORY_BUFFER |
                                              RKGPU_CAP_KMD_CPU_EVENT),
             PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP |
                PAN_KMOD_BO_FLAG_GPU_UNCACHED | PAN_KMOD_BO_FLAG_WB_MMAP |
                PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT);

   /* Escape 0xE12 的载荷：与主仓库 rk3588gpu_uapi.h 的 RKG_BO_CPU_SYNC 同一份 */
   check_u64("mmap sync: escape code is 0xE12", RKGPU_FN_BO_CPU_SYNC, 0xE12);
   check_u64("mmap sync: escape payload is 16 bytes", sizeof(RKG_BO_CPU_SYNC), 16);
   check_u64("mmap sync: payload Va at 0", offsetof(RKG_BO_CPU_SYNC, Va), 0);
   check_u64("mmap sync: payload Bytes at 8", offsetof(RKG_BO_CPU_SYNC, Bytes), 8);
   check_u64("mmap sync: payload Op at 12", offsetof(RKG_BO_CPU_SYNC, Op), 12);
   check_u64("mmap sync: clean op is 0", RKGPU_BO_CPU_SYNC_OP_CLEAN, 0);
   check_u64("mmap sync: clean+invalidate op is 1",
             RKGPU_BO_CPU_SYNC_OP_CLEAN_INVALIDATE, 1);
   check_u64("mmap sync: per-call limit is 4 MiB",
             RKGPU_BO_CPU_SYNC_MAX_BYTES, 4u << 20);
   /* 常用的一块 64 KiB 描述符池块只发一条：上限要远大于它 */
   check_bool("mmap sync: one call covers a 64 KiB pool chunk",
              RKGPU_BO_CPU_SYNC_MAX_BYTES >= (64u << 10), true);
}

/* 一致性判别实验的开关解析：PAN_WDDM_COHERENCY_DIAG 的取值进
 * pan_wddm_coherency_diag_parse，核对置位、未知名的个数与第一个未知名 */
static void
check_coherency_diag_parse(void)
{
   struct pan_wddm_coherency_diag_parsed p;

   p = pan_wddm_coherency_diag_parse("desc_uncached,submit_dsb");
   check_u64("diag: desc_uncached,submit_dsb flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_DESC_UNCACHED |
                PAN_WDDM_COHERENCY_DIAG_SUBMIT_DSB);
   check_u64("diag: desc_uncached,submit_dsb unknown", p.unknown_count, 0);

   p = pan_wddm_coherency_diag_parse("zeroed");
   check_u64("diag: zeroed flags", p.flags, PAN_WDDM_COHERENCY_DIAG_ZEROED);
   check_u64("diag: zeroed unknown", p.unknown_count, 0);

   p = pan_wddm_coherency_diag_parse("");
   check_u64("diag: empty flags", p.flags, 0);
   check_u64("diag: empty unknown", p.unknown_count, 0);

   p = pan_wddm_coherency_diag_parse(NULL);
   check_u64("diag: unset flags", p.flags, 0);
   check_u64("diag: unset unknown", p.unknown_count, 0);

   p = pan_wddm_coherency_diag_parse("desc_uncached,bogus");
   check_u64("diag: desc_uncached,bogus flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_DESC_UNCACHED);
   check_u64("diag: desc_uncached,bogus unknown", p.unknown_count, 1);
   check_bool("diag: first unknown is bogus",
              p.first_unknown != NULL && p.first_unknown_len == 5 &&
                 strncmp(p.first_unknown, "bogus", 5) == 0,
              true);

   /* 名字的前缀与 parse_debug_string 的 "all" 都不算：每项须单独写出 */
   p = pan_wddm_coherency_diag_parse("all,zero,submit_dsb,");
   check_u64("diag: all,zero,submit_dsb flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_SUBMIT_DSB);
   check_u64("diag: all,zero,submit_dsb unknown", p.unknown_count, 2);

   /* 上板实验的两项：池哨兵与分块堆初始块数。名字须整个相同，heap_chunks 与
    * heap_chunks=8 都不算 */
   p = pan_wddm_coherency_diag_parse("pool_poison");
   check_u64("diag: pool_poison flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_POOL_POISON);
   check_u64("diag: pool_poison unknown", p.unknown_count, 0);

   p = pan_wddm_coherency_diag_parse("heap_chunks8");
   check_u64("diag: heap_chunks8 flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS8);
   check_u64("diag: heap_chunks8 unknown", p.unknown_count, 0);
   check_u64("diag: heap_chunks8 value", PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS, 8);

   /* 中间块数：各自的标志位，换算出的块数；几项同开取最大；都没开回 0 */
   p = pan_wddm_coherency_diag_parse("heap_chunks3");
   check_u64("diag: heap_chunks3 flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS3);
   check_u64("diag: heap_chunks3 count",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 3);
   p = pan_wddm_coherency_diag_parse("heap_chunks4");
   check_u64("diag: heap_chunks4 unknown", p.unknown_count, 0);
   check_u64("diag: heap_chunks4 count",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 4);
   p = pan_wddm_coherency_diag_parse("heap_chunks5");
   check_u64("diag: heap_chunks5 flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS5);
   check_u64("diag: heap_chunks5 unknown", p.unknown_count, 0);
   check_u64("diag: heap_chunks5 count",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 5);
   p = pan_wddm_coherency_diag_parse("heap_chunks4,heap_chunks5");
   check_u64("diag: heap_chunks4+5 count",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 5);
   p = pan_wddm_coherency_diag_parse("heap_chunks5,heap_chunks8");
   check_u64("diag: heap_chunks5+8 count",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 8);
   p = pan_wddm_coherency_diag_parse("heap_chunks3,heap_chunks8");
   check_u64("diag: heap_chunks3+8 count",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 8);
   p = pan_wddm_coherency_diag_parse("tiling_wait_all");
   check_u64("diag: tiling_wait_all flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL);
   check_u64("diag: tiling_wait_all unknown", p.unknown_count, 0);
   check_u64("diag: tiling_wait_all is not a heap flag",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 0);
   /* 页错误的两个片元一侧诊断标志：各自一位，与分块堆的块数无关 */
   p = pan_wddm_coherency_diag_parse("frag_end_wait_all");
   check_u64("diag: frag_end_wait_all flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_END_WAIT_ALL);
   check_u64("diag: frag_end_wait_all unknown", p.unknown_count, 0);
   check_u64("diag: frag_end_wait_all is not a heap flag",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 0);
   p = pan_wddm_coherency_diag_parse("tiling_wait_all,frag_end_wait_all");
   check_u64("diag: tiling_wait_all+frag_end_wait_all flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL |
                PAN_WDDM_COHERENCY_DIAG_FRAG_END_WAIT_ALL);
   check_u64("diag: tiling_wait_all+frag_end_wait_all unknown",
             p.unknown_count, 0);
   /* 片元与分块两侧均已默认等全部迭代槽：frag_end_wait_all 与 tiling_wait_all
    * 名字与解析保留（便于对照旧驱动包的日志），表项均标为只写日志。 */
   p = pan_wddm_coherency_diag_parse("frag_end_wait_all");
   check_bool("diag: frag_end_wait_all is log only",
              pan_wddm_coherency_diag_log_only(p.flags), true);
   check_bool("diag: tiling_wait_all is log only",
              pan_wddm_coherency_diag_log_only(
                 PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL),
              true);
   check_bool("diag: tiling_wait_all+frag_end_wait_all is log only",
              pan_wddm_coherency_diag_log_only(
                 PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL |
                    PAN_WDDM_COHERENCY_DIAG_FRAG_END_WAIT_ALL),
              true);
   check_bool("diag: vt_sync_system is not log only",
              pan_wddm_coherency_diag_log_only(
                 PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM),
              false);
   check_bool("diag: tiling_wait_all+vt_sync_system is not log only",
              pan_wddm_coherency_diag_log_only(
                 PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL |
                    PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM),
              false);
   check_bool("diag: no flags is not log only",
              pan_wddm_coherency_diag_log_only(0), false);
   p = pan_wddm_coherency_diag_parse("frag_sync_log");
   check_u64("diag: frag_sync_log flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG);
   check_u64("diag: frag_sync_log unknown", p.unknown_count, 0);
   check_u64("diag: frag_sync_log is not a heap flag",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 0);
   /* 片元作业开始时分块指针表的快照（csf/panvk_frag_diag.h）：只读、只写诊断记录，
    * 不是只写日志的旧名字，也不改初始块数。与 frag_sync_log 同开时两位都置 */
   p = pan_wddm_coherency_diag_parse("frag_plist_snap");
   check_u64("diag: frag_plist_snap flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP);
   check_u64("diag: frag_plist_snap unknown", p.unknown_count, 0);
   check_u64("diag: frag_plist_snap is not a heap flag",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 0);
   check_bool("diag: frag_plist_snap is not log only",
              pan_wddm_coherency_diag_log_only(p.flags), false);
   p = pan_wddm_coherency_diag_parse("frag_sync_log,frag_plist_snap");
   check_u64("diag: frag_sync_log+frag_plist_snap flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG |
                PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP);
   check_u64("diag: frag_sync_log+frag_plist_snap unknown", p.unknown_count, 0);
   p = pan_wddm_coherency_diag_parse("frag_plist");
   check_u64("diag: frag_plist (prefix) flags", p.flags, 0);
   check_u64("diag: frag_plist (prefix) unknown", p.unknown_count, 1);
   /* 快照的对照空转（csf/panvk_frag_diag.h）：只在同步对象数组那块分配里读写，
    * 不是只写日志的旧名字，也不改初始块数。与快照同开时两位都置（由驱动决定只做
    * 快照） */
   p = pan_wddm_coherency_diag_parse("frag_start_delay");
   check_u64("diag: frag_start_delay flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY);
   check_u64("diag: frag_start_delay unknown", p.unknown_count, 0);
   check_u64("diag: frag_start_delay is not a heap flag",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 0);
   check_bool("diag: frag_start_delay is not log only",
              pan_wddm_coherency_diag_log_only(p.flags), false);
   p = pan_wddm_coherency_diag_parse("frag_plist_snap,frag_start_delay");
   check_u64("diag: frag_plist_snap+frag_start_delay flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP |
                PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY);
   /* 分块之后那次信号的作用域：单独解析、与 frag_start_delay 组合，前缀不认 */
   p = pan_wddm_coherency_diag_parse("vt_sync_system");
   check_u64("diag: vt_sync_system flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM);
   check_u64("diag: vt_sync_system unknown", p.unknown_count, 0);
   check_bool("diag: vt_sync_system is not log only",
              pan_wddm_coherency_diag_log_only(p.flags), false);
   p = pan_wddm_coherency_diag_parse("frag_start_delay,vt_sync_system");
   check_u64("diag: frag_start_delay+vt_sync_system flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY |
                PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM);
   p = pan_wddm_coherency_diag_parse("vt_sync");
   check_u64("diag: vt_sync (prefix) unknown", p.unknown_count, 1);
   p = pan_wddm_coherency_diag_parse("frag_start");
   check_u64("diag: frag_start (prefix) flags", p.flags, 0);
   check_u64("diag: frag_start (prefix) unknown", p.unknown_count, 1);
   check_u64("diag: no heap flag count",
             pan_wddm_coherency_diag_heap_chunks(
                PAN_WDDM_COHERENCY_DIAG_POOL_POISON),
             0);
   /* tiler OOM 处理程序的交接次序（ISS-VK-CMD-GFX-T560 的板上对照）：都不写是 b，
    * 只写 oom_order_a 是 a，写了 oom_order_old 不论另一项都是 old；不是只写日志的
    * 旧名字，不改初始块数，前缀不认 */
   p = pan_wddm_coherency_diag_parse("oom_order_old");
   check_u64("diag: oom_order_old flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_OLD);
   check_u64("diag: oom_order_old unknown", p.unknown_count, 0);
   check_u64("diag: oom_order_old order",
             pan_wddm_coherency_diag_oom_order(p.flags),
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD);
   check_bool("diag: oom_order_old is not log only",
              pan_wddm_coherency_diag_log_only(p.flags), false);
   check_u64("diag: oom_order_old is not a heap flag",
             pan_wddm_coherency_diag_heap_chunks(p.flags), 0);
   p = pan_wddm_coherency_diag_parse("oom_order_a");
   check_u64("diag: oom_order_a flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_A);
   check_u64("diag: oom_order_a order",
             pan_wddm_coherency_diag_oom_order(p.flags),
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_A);
   p = pan_wddm_coherency_diag_parse("oom_order_a,oom_order_old");
   check_u64("diag: oom_order_a+oom_order_old order is old",
             pan_wddm_coherency_diag_oom_order(p.flags),
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD);
   p = pan_wddm_coherency_diag_parse("heap_max16,oom_order_a");
   check_u64("diag: heap_max16+oom_order_a flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_A);
   check_u64("diag: heap_max16+oom_order_a unknown", p.unknown_count, 0);
   check_u64("diag: heap_max16+oom_order_a heap max",
             pan_wddm_coherency_diag_heap_max("heap_max16,oom_order_a", NULL),
             16);
   p = pan_wddm_coherency_diag_parse("heap_max16");
   check_u64("diag: no oom_order name is b",
             pan_wddm_coherency_diag_oom_order(p.flags),
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_B);
   check_u64("diag: empty is b", pan_wddm_coherency_diag_oom_order(0),
             PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_B);
   p = pan_wddm_coherency_diag_parse("oom_order,oom_order_b");
   check_u64("diag: oom_order and oom_order_b are unknown", p.unknown_count,
             2);
   check_u64("diag: oom_order and oom_order_b set no flag", p.flags, 0);
   check_bool("diag: oom order names",
              strcmp(pan_wddm_coherency_diag_oom_order_name(
                        PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_B), "b") == 0 &&
                 strcmp(pan_wddm_coherency_diag_oom_order_name(
                           PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_A), "a") == 0 &&
                 strcmp(pan_wddm_coherency_diag_oom_order_name(
                           PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD),
                        "old") == 0,
              true);

   p = pan_wddm_coherency_diag_parse("heap_chunks,heap_chunks=8,pool_poison");
   check_u64("diag: heap_chunks,heap_chunks=8,pool_poison flags", p.flags,
             PAN_WDDM_COHERENCY_DIAG_POOL_POISON);
   check_u64("diag: heap_chunks,heap_chunks=8,pool_poison unknown",
             p.unknown_count, 2);

   /* 十六个标志位互不重叠，对照表与宏一致 */
   {
      unsigned n;
      const struct pan_wddm_coherency_diag_name *names =
         pan_wddm_coherency_diag_names(&n);
      uint32_t seen = 0;
      bool distinct = true;

      for (unsigned i = 0; i < n; i++) {
         if (seen & names[i].flag)
            distinct = false;
         seen |= names[i].flag;
      }
      check_u64("diag: name table size", n, 16);
      check_bool("diag: flags distinct", distinct, true);
      check_u64("diag: all flags", seen, 0xffff);
   }

   /* heap_max<N>（ISS-VK-CMD-GFX-T560 的一次性探针）：数值项，不置位、不算未知；
    * N 在 8..127 时生效，越界与非数字不生效并报坏值 */
   {
      bool bad = true;

      check_u64("diag: heap_max16", pan_wddm_coherency_diag_heap_max("heap_max16", &bad), 16);
      check_bool("diag: heap_max16 not bad", bad, false);
      check_u64("diag: heap_max8", pan_wddm_coherency_diag_heap_max("heap_max8", &bad), 8);
      check_bool("diag: heap_max8 not bad", bad, false);
      check_u64("diag: heap_max127", pan_wddm_coherency_diag_heap_max("heap_max127", &bad), 127);
      check_bool("diag: heap_max127 not bad", bad, false);
      check_u64("diag: heap_max7 out of range", pan_wddm_coherency_diag_heap_max("heap_max7", &bad), 0);
      check_bool("diag: heap_max7 bad", bad, true);
      check_u64("diag: heap_max128 out of range", pan_wddm_coherency_diag_heap_max("heap_max128", &bad), 0);
      check_bool("diag: heap_max128 bad", bad, true);
      check_u64("diag: heap_max99999 out of range", pan_wddm_coherency_diag_heap_max("heap_max99999", &bad), 0);
      check_bool("diag: heap_max99999 bad", bad, true);
      check_u64("diag: heap_maxx not a number", pan_wddm_coherency_diag_heap_max("heap_maxx", &bad), 0);
      check_bool("diag: heap_maxx bad", bad, true);
      check_u64("diag: heap_max empty", pan_wddm_coherency_diag_heap_max("heap_max", &bad), 0);
      check_bool("diag: heap_max empty bad", bad, true);
      check_u64("diag: heap_max16x", pan_wddm_coherency_diag_heap_max("heap_max16x", &bad), 0);
      check_bool("diag: heap_max16x bad", bad, true);
      check_u64("diag: no heap_max", pan_wddm_coherency_diag_heap_max("zeroed,heap_chunks8", &bad), 0);
      check_bool("diag: no heap_max not bad", bad, false);
      check_u64("diag: heap_max NULL", pan_wddm_coherency_diag_heap_max(NULL, &bad), 0);
      check_u64("diag: heap_max NULL bad out", pan_wddm_coherency_diag_heap_max("heap_max16", NULL), 16);
      check_u64("diag: mixed with other names",
                pan_wddm_coherency_diag_heap_max("zeroed, heap_max16,frag_sync_log", &bad), 16);
      check_bool("diag: mixed not bad", bad, false);
      check_u64("diag: last valid wins",
                pan_wddm_coherency_diag_heap_max("heap_max16,heap_max200,heap_max32", &bad), 32);
      check_bool("diag: one bad among valid", bad, true);

      p = pan_wddm_coherency_diag_parse("heap_max16");
      check_u64("diag: heap_max16 sets no flag", p.flags, 0);
      check_u64("diag: heap_max16 is not unknown", p.unknown_count, 0);
      p = pan_wddm_coherency_diag_parse("heap_max7,heap_max128");
      check_u64("diag: out of range heap_max is not unknown", p.unknown_count, 0);
      p = pan_wddm_coherency_diag_parse("zeroed,heap_max16,frag_sync_log");
      check_u64("diag: mixed flags", p.flags,
                PAN_WDDM_COHERENCY_DIAG_ZEROED | PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG);
      check_u64("diag: mixed unknown", p.unknown_count, 0);
      p = pan_wddm_coherency_diag_parse("heap_maxx,heap_max");
      check_u64("diag: heap_maxx and heap_max are unknown", p.unknown_count, 2);
      check_bool("diag: first unknown is heap_maxx",
                 p.first_unknown != NULL && p.first_unknown_len == 9 &&
                    strncmp(p.first_unknown, "heap_maxx", 9) == 0,
                 true);
   }
}

/* zeroed 的计数：三个分配的 Zeroed 依次为 1、0、1。Zeroed 位按 SDK 的位域读：
 * 整值 0x4000 是该位（[SDK: shared/d3dkmthk.h] 注释的位值），
 * 0x40000 是 AllowNotZeroed（同一结构 :1576），不算 Zeroed */
static void
check_zeroed_count(void)
{
   const uint32_t raw[3] = { 0x4000u, 0x40000u, 0x4003u };
   const uint32_t want_ordinal[3] = { 0, 1, 0 };
   struct pan_wddm_zeroed_count c = { 0, 0, 0 };

   for (unsigned i = 0; i < 3; i++) {
      D3DKMT_CREATEALLOCATIONFLAGS f;
      char name[48];

      memcpy(&f, &raw[i], sizeof(f));
      snprintf(name, sizeof(name), "zeroed: allocation %u ordinal", i);
      check_u64(name, pan_wddm_zeroed_count_add(&c, f.Zeroed != 0),
                want_ordinal[i]);
   }
   check_u64("zeroed: a (zeroed)", c.zeroed, 2);
   check_u64("zeroed: b (not zeroed)", c.not_zeroed, 1);
   check_u64("zeroed: n (total)", c.total, 3);
}

/* 日志抓取与设备层其他单测相同：mesa 的文件 logger 写 stderr */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[8192];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      fprintf(stdout, "log capture setup failed\n");
      exit(1);
   }
   cap_buf[0] = 0;
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

static void
check_log(const char *name, const char *expected)
{
   bool pass = strstr(cap_buf, expected) != NULL;

   printf("%s  %-38s %s\n", pass ? "PASS" : "FAIL", name, expected);
   if (!pass) {
      printf("captured log:\n%s", cap_buf);
      fails++;
   }
}

static void
check_enum_size(const char *name, ULONG sizing, ULONG filled, ULONG want)
{
   ULONG got = pan_wddm_kmod_enum_size(sizing, filled);
   bool pass = got == want;

   printf("%s  %-38s sizing=%lu filled=%lu -> %lu (want %lu)\n",
          pass ? "PASS" : "FAIL", name, (unsigned long)sizing,
          (unsigned long)filled, (unsigned long)got, (unsigned long)want);

   if (!pass)
      fails++;
}

static void
budget_setup(struct pan_wddm_kmod_dev *wdev, uint64_t usage)
{
   const struct fake_adapter board = {
      0, 0x7892C6u, 0, NT_OK, NT_OK, BOARD_GPU_TYPE, NT_OK,
      RKG_QAI_PRIV_MAGIC };

   memset(wdev, 0, sizeof(*wdev));
   fake_reset(&board, 1, false);
   pan_wddm_resid_init(&wdev->resid);
   wdev->resid_adapter_luid = 0x7892C6u; /* 开发板实测的适配器 LUID */
   wdev->resid_adapter_known = true;
   fake_memory_usage = usage;
}

static void
check_budget_calls(const char *name, unsigned want)
{
   bool pass = fake_opens == want && fake_open_closed[0] == want &&
               fake_memory_queries == want && fake_bad_closes == 0;

   printf("%s  %-38s opens=%u closes=%u queries=%u want=%u bad_closes=%u\n",
          pass ? "PASS" : "FAIL", name, fake_opens, fake_open_closed[0],
          fake_memory_queries, want, fake_bad_closes);
   if (!pass)
      fails++;
}

static void
check_budget_samples(void)
{
   struct pan_wddm_kmod_dev wdev;
   char expected[512];

   /* 开发板实测：本地预算 5,565,833,319 B，初始用量为 0。 */
   budget_setup(&wdev, 0);
   cap_begin();
   pan_wddm_kmod_resid_budget_sample_with_xport(&wdev.base, &fake_xport, 1000);
   cap_end();
   check_u64("KMT hAdapter is this round's open",
             fake_memory_q.hAdapter, FAKE_OPEN_BASE);
   check_u64("KMT hProcess is NULL",
             (uint64_t)(uintptr_t)fake_memory_q.hProcess, 0);
   check_u64("KMT physical adapter index is zero",
             fake_memory_q.PhysicalAdapterIndex, 0);
   check_u64("KMT memory segment group is local",
             fake_memory_q.MemorySegmentGroup,
             D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL);
   check_u64("sample keeps the 64-bit local budget", wdev.resid_budget,
             5565833319ull);
   check_u64("sample keeps zero local usage", wdev.resid_usage, 0);
   check_u64("manager keeps the 64-bit local budget", wdev.resid.budget,
             5565833319ull);
   snprintf(expected, sizeof(expected),
            "residency budget sample: pid=%lu luid=00000000:007892C6 "
            "segment_group=0 status=ok budget=5565833319 current_usage=0 "
            "pressure=0.000 grace_ms=infinite", (unsigned long)_getpid());
   check_log("sample line has query inputs and outputs", expected);
   check_budget_calls("successful sample opens, queries and closes once", 1);

   /* 同一秒内的第二次采样必须完全绕开 KMT，也不能另写一行。 */
   cap_begin();
   pan_wddm_kmod_resid_budget_sample_with_xport(&wdev.base, &fake_xport, 1500);
   cap_end();
   check_budget_calls("rate-limited sample does not enter KMT", 1);
   check_bool("rate-limited sample writes no log", cap_buf[0] == 0, true);

   /* 下一秒查询失败：假 KMT 写入无效输出，设备与管理器仍须清零，不留上次样本。 */
   fake_memory_nt = NT_FAIL;
   cap_begin();
   pan_wddm_kmod_resid_budget_sample_with_xport(&wdev.base, &fake_xport, 2000);
   cap_end();
   check_u64("failed sample clears the device budget", wdev.resid_budget, 0);
   check_u64("failed sample clears the device usage", wdev.resid_usage, 0);
   check_u64("failed sample clears the manager budget", wdev.resid.budget, 0);
   check_u64("failed sample clears the manager usage", wdev.resid.usage, 0);
   snprintf(expected, sizeof(expected),
            "residency budget sample: pid=%lu luid=00000000:007892C6 "
            "segment_group=0 status=query_failed budget=0 current_usage=0 "
            "pressure=0.000 grace_ms=infinite", (unsigned long)_getpid());
   check_log("failed sample line has zero outputs", expected);
   check_budget_calls("failed sample still closes its adapter", 2);
   pan_wddm_resid_fini(&wdev.resid);

   /* 非零用量按预算的 0.8 构造：按原压力表取 40,333 ms。 */
   budget_setup(&wdev, 4452666655ull);
   cap_begin();
   pan_wddm_kmod_resid_budget_sample_with_xport(&wdev.base, &fake_xport, 1000);
   cap_end();
   check_u64("sample keeps the 64-bit local usage", wdev.resid_usage,
             4452666655ull);
   check_u64("manager keeps the 64-bit local usage", wdev.resid.usage,
             4452666655ull);
   check_u64("0.8-pressure sample uses the existing grace table",
             pan_wddm_resid_grace_ms(wdev.resid_usage, wdev.resid_budget),
             40333);
   snprintf(expected, sizeof(expected),
            "residency budget sample: pid=%lu luid=00000000:007892C6 "
            "segment_group=0 status=ok budget=5565833319 "
            "current_usage=4452666655 pressure=0.800 grace_ms=40333",
            (unsigned long)_getpid());
   check_log("high-usage sample line has pressure and grace", expected);
   check_budget_calls("high-usage sample opens, queries and closes once", 1);
   pan_wddm_resid_fini(&wdev.resid);
}

int
main(void)
{
   /* 1. 开发板虚拟显示器适配器：类型说它是间接显示设备，私有查询仍回 'QKGR' */
   check("board IDD adapter", PAN_WDDM_ADAPTER_INDIRECT, NT_OK, NT_OK,
         BOARD_IDD_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);
   /* 同一条拒绝不依赖私有应答头：私有查询失败也照样排除 */
   check("board IDD, private query failed", PAN_WDDM_ADAPTER_INDIRECT, NT_OK,
         NT_OK, BOARD_IDD_TYPE, NT_FAIL, NO_MAGIC);
   /* 只置 IndirectDisplayDevice 一位（0x40）也必须排除 */
   check("only the indirect bit set", PAN_WDDM_ADAPTER_INDIRECT, NT_OK, NT_OK,
         0x40u, NT_OK, RKG_QAI_PRIV_MAGIC);

   /* 2. 开发板真正的那块 GPU */
   check("board GPU adapter", PAN_WDDM_ADAPTER_OURS, NT_OK, NT_OK,
         BOARD_GPU_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);

   /* 3. 类型查询失败：退回按 magic 判。类型值即使看着像间接显示也不采用 */
   check("type query failed, magic ok", PAN_WDDM_ADAPTER_OURS, NT_OK, NT_FAIL,
         BOARD_IDD_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);
   check("type query failed, no magic", PAN_WDDM_ADAPTER_NOT_OURS, NT_OK,
         NT_FAIL, BOARD_IDD_TYPE, NT_OK, NO_MAGIC);
   /* 类型查询失败时显示一侧的过滤也不生效：位域不可读 */
   check("type query failed, display-looking type", PAN_WDDM_ADAPTER_OURS,
         NT_OK, NT_FAIL, GUEST_DISPLAY_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);

   /* 4. 类型正常但不是本驱动 */
   check("private query failed", PAN_WDDM_ADAPTER_NOT_OURS, NT_OK, NT_OK,
         BOARD_GPU_TYPE, NT_FAIL, NO_MAGIC);
   check("zeroed reply magic", PAN_WDDM_ADAPTER_NOT_OURS, NT_OK, NT_OK,
         BOARD_GPU_TYPE, NT_OK, NO_MAGIC);

   /* 5. 类型查询成功但值清零：不排除，按 magic 判（原有语义不变） */
   check("zero type value, magic ok", PAN_WDDM_ADAPTER_OURS, NT_OK, NT_OK, 0u,
         NT_OK, RKG_QAI_PRIV_MAGIC);
   check("zero type value, no magic", PAN_WDDM_ADAPTER_NOT_OURS, NT_OK, NT_OK,
         0u, NT_OK, NO_MAGIC);

   /* 6. 来宾：同一块 GPU 的两条本驱动适配器，两条都回 'QKGR'。display=1
    * render=0 的一侧不交给 PanVK，render=1 的一侧照旧 */
   check("guest display-only side", PAN_WDDM_ADAPTER_OURS_DISPLAY, NT_OK, NT_OK,
         GUEST_DISPLAY_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);
   check("guest render side", PAN_WDDM_ADAPTER_OURS, NT_OK, NT_OK,
         GUEST_RENDER_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);
   /* 显示一侧也要先回 'QKGR' 才算本驱动 */
   check("display bits, not our magic", PAN_WDDM_ADAPTER_NOT_OURS, NT_OK, NT_OK,
         GUEST_DISPLAY_TYPE, NT_OK, NO_MAGIC);
   check_bool("display-only is not handed to Vulkan",
              pan_wddm_kmod_adapter_for_vulkan(PAN_WDDM_ADAPTER_OURS_DISPLAY),
              false);
   check_bool("render side is handed to Vulkan",
              pan_wddm_kmod_adapter_for_vulkan(PAN_WDDM_ADAPTER_OURS), true);
   check_bool("indirect is not handed to Vulkan",
              pan_wddm_kmod_adapter_for_vulkan(PAN_WDDM_ADAPTER_INDIRECT),
              false);
   check_bool("not-ours is not handed to Vulkan",
              pan_wddm_kmod_adapter_for_vulkan(PAN_WDDM_ADAPTER_NOT_OURS),
              false);

   /* 7. 宿主：Mali 一条给 Vulkan；Basic Render（soft=1）不是本驱动（私有查询
    * 成功但应答头清零） */
   check("host Mali adapter", PAN_WDDM_ADAPTER_OURS, NT_OK, NT_OK,
         BOARD_GPU_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);
   check("host Basic Render", PAN_WDDM_ADAPTER_NOT_OURS, NT_OK, NT_OK,
         HOST_SOFT_TYPE, NT_OK, NO_MAGIC);

   /* 8. 枚举两次调用的个数：sizing 多算一个，尾部清零项不进循环。来宾 4→3、
    * 宿主 3→2。sizing 的 4 与 3 是推断值 [推断: 开发板只记录
    * 第二次调用后 2/3 条与旧 kmod 多查一次 0 句柄项，sizing 的返回值没有开发板
    * 记录] */
   check_enum_size("guest sizing 4, filled 3", 4, GUEST_ENUM_FILLED, 3);
   check_enum_size("host sizing 3, filled 2", 3, HOST_ENUM_FILLED, 2);
   check_enum_size("equal counts", 2, 2, 2);
   check_enum_size("nothing filled", 2, 0, 0);
   check_enum_size("filled more than sizing", 2, 3, 2);
   /* 清零项（hAdapter=0、LUID=0）不打开、不查询 */
   check_bool("zeroed slot", pan_wddm_kmod_adapter_slot_usable(0, 0), false);
   check_bool("opened slot",
              pan_wddm_kmod_adapter_slot_usable(0x40000180u, 0x1E81Eu), true);

   /* 9. 按 LUID 打不开：不再用 0 句柄查询，按不是本驱动跳过 */
   check("open failed", PAN_WDDM_ADAPTER_NOT_OURS, NT_FAIL, NT_OK,
         BOARD_GPU_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);
   check("open failed, indirect-looking type", PAN_WDDM_ADAPTER_NOT_OURS,
         NT_FAIL, NT_OK, BOARD_IDD_TYPE, NT_OK, RKG_QAI_PRIV_MAGIC);

   /* 10. 多平面叠加要问的显示适配器（pan_wddm_kmod_find_display_adapter 的取
    * 法）：本驱动（渲染侧或显示适配器一侧）且 NumOfSources 不为 0。开发板 GPU
    * 适配器带 \\.\DISPLAY1 与 \\.\DISPLAY2 两个显示源（开发板实测：两个输出）；
    * 虚拟显示器的宿主适配器带显示源但是间接显示设备，取了就会问错适配器；来宾
    * 的显示源在显示适配器一侧、渲染侧没有显示源 [推断: 来宾的渲染侧
    * display=0]；别家的适配器带源也不取。NumOfSources 0 是没有显示源的取值。 */
   check_bool("board GPU, 2 sources is the display adapter",
              pan_wddm_kmod_adapter_for_display(PAN_WDDM_ADAPTER_OURS, 2), true);
   check_bool("board GPU, 0 sources is not",
              pan_wddm_kmod_adapter_for_display(PAN_WDDM_ADAPTER_OURS, 0), false);
   check_bool("indirect display host with a source is not",
              pan_wddm_kmod_adapter_for_display(PAN_WDDM_ADAPTER_INDIRECT, 1),
              false);
   check_bool("guest display-only side, 1 source is",
              pan_wddm_kmod_adapter_for_display(PAN_WDDM_ADAPTER_OURS_DISPLAY,
                                                1),
              true);
   check_bool("guest render side, 0 sources is not",
              pan_wddm_kmod_adapter_for_display(PAN_WDDM_ADAPTER_OURS, 0), false);
   check_bool("basic display adapter with a source is not",
              pan_wddm_kmod_adapter_for_display(PAN_WDDM_ADAPTER_NOT_OURS, 1),
              false);

   /* 11. 整段扫描。输入：宿主 GPU luid=0x42A1F1、type=0x10B、两个显示源（开发板
    * 实测），宿主第二台 Basic Render（开发板实测：type=0x105、私有应答 magic
    * 0x2；0 个显示源是设想值）；虚拟显示器的宿主适配器 type=0x342、回 'QKGR'
    * （开发板实测），它的 LUID 与 1 个显示源是设想值；来宾三台都是 0 个显示源
    * （开发板实测：显示侧 0x1F471 type=0x10A、渲染侧 0x1F619 type=0x181、别家
    * 0x1F52A type=0x105 magic 0x2）。枚举句柄、打开句柄与其余 LUID 是设想值。 */
   {
      const struct fake_adapter host_gpu = {
         0x40000180u, 0x42A1F1u, 2, NT_OK, NT_OK, BOARD_GPU_TYPE, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter host_basic = {
         0x400001C0u, 0x42A2B5u, 0, NT_OK, NT_OK, HOST_SOFT_TYPE, NT_OK, 0x2u };
      const struct fake_adapter idd = {
         0x40000200u, 0x42A300u, 1, NT_OK, NT_OK, BOARD_IDD_TYPE, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter gpu2 = {
         0x40000240u, 0x42A400u, 1, NT_OK, NT_OK, BOARD_GPU_TYPE, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter zeroed = { 0, 0, 0, NT_OK, NT_OK, 0, NT_OK, 0 };
      const struct fake_adapter gpu_no_src = {
         0x40000280u, 0x42A500u, 0, NT_OK, NT_OK, BOARD_GPU_TYPE, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter gpu_open_fail = {
         0x400002C0u, 0x42A600u, 2, NT_FAIL, NT_OK, BOARD_GPU_TYPE, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter guest_display = {
         0x40000300u, 0x1F471u, 0, NT_OK, NT_OK, 0x10Au, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter guest_render = {
         0x40000340u, 0x1F619u, 0, NT_OK, NT_OK, 0x181u, NT_OK,
         RKG_QAI_PRIV_MAGIC };
      const struct fake_adapter guest_other = {
         0x40000380u, 0x1F52Au, 0, NT_OK, NT_OK, HOST_SOFT_TYPE, NT_OK, 0x2u };

      const struct fake_adapter host[] = { host_gpu, host_basic };
      const struct fake_adapter idd_first[] = { idd, host_gpu, host_basic };
      const struct fake_adapter two_ours[] = { host_gpu, gpu2 };
      const struct fake_adapter none[] = { idd, host_basic, gpu_no_src };
      const struct fake_adapter with_zero[] = { zeroed, host_gpu };
      const struct fake_adapter open_fail[] = { gpu_open_fail, gpu2 };
      const struct fake_adapter guest[] = { guest_display, guest_render,
                                            guest_other };

      /* 宿主：第一台就是，停下；第二台不打开，但枚举句柄照样关 */
      check_display("scan: host GPU first", host, 2, false, 0, 0x42A1F1u, 2, 1);
      /* 虚拟显示器在前也不取，取后面的 GPU */
      check_display("scan: IDD first is skipped", idd_first, 3, false, 0,
                    0x42A1F1u, 2, 2);
      /* 两台本驱动都带源：取枚举次序里的第一台 */
      check_display("scan: two of ours, first wins", two_ours, 2, false, 0,
                    0x42A1F1u, 2, 1);
      /* 都不合格：间接显示、别家、本驱动但 0 个源 */
      check_display("scan: none qualifies", none, 3, false, -ENOENT, 0, 0, 3);
      /* 来宾三台都没有显示源 */
      check_display("scan: guest has no source", guest, 3, false, -ENOENT, 0, 0,
                    3);
      /* 枚举失败：不打开、不关 */
      check_display("scan: enumeration failed", host, 2, true, -1, 0, 0, 0);
      /* 清零项不打开也不关，后面的正常 */
      check_display("scan: zeroed slot skipped", with_zero, 2, false, 0,
                    0x42A1F1u, 2, 1);
      /* 按 LUID 打不开的不取，枚举句柄照样关 */
      check_display("scan: open failure skipped", open_fail, 2, false, 0,
                    0x42A400u, 1, 1);
      /* 0 台 */
      check_display("scan: no adapter", host, 0, false, -ENOENT, 0, 0, 0);

      /* Vulkan 的枚举：宿主交出 GPU 一台、来宾交出渲染侧一台；回调要求停下时，
       * 后面没有访问的枚举句柄也关 */
      check_enumerate("enumerate: host", host, 2, 99, 1, 0x42A1F1u, 2);
      check_enumerate("enumerate: guest gives render side", guest, 3, 99, 1,
                      0x1F619u, 3);
      check_enumerate("enumerate: stop after first", two_ours, 2, 1, 1,
                      0x42A1F1u, 1);
   }

   check_budget_samples();
   check_coherency();
   check_cache_ops_and_mmap_sync();
   check_coherency_diag_parse();
   check_zeroed_count();

   printf("pan_wddm_kmod_adapter_test: %u check(s) failed\n", fails);
   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
