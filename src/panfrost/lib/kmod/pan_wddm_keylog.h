/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD、D12-LOAD-LOG

/*
 * 关键级独立日志通道（UMC-KMOD.T564）：建堆/销毁堆与内部私有 BO 的申请/释放
 * 记录写成不受主日志（d3d12umd-<pid>.log，详细开关 64 MiB）大小上限影响的
 * 独立文件 d3d12umd-<pid>-key.log。
 *
 * 为什么另开通道：主日志只有一本字节账（d3d12_log.c 的 d3d12_log_bytes），
 * 关键行（K）与详细行（V）共用；详细开关的 64 MiB 在文明 6 一局写满之后普通
 * K 行一条都写不出，崩溃窗口里的建堆/拆堆与 BO 账全丢（ISS-UMC-KMOD-T564）。
 * 本通道有自己的文件句柄、自己的字节账（4 MiB 上限 + 256 KiB 余量）和自己的
 * 锁，主日志写满对它没有影响。
 *
 * 行格式与主日志相同：`HH:MM:SS.mmm t<线程号> K <正文>\n`，解析脚本不用改。
 * 每类事件（heap-create、heap-destroy、bo-alloc、bo-free）：
 *   - 首条详写（first 行，走余量，上限写满后仍能留下）；
 *   - 其后在明细预算内每条写一行紧凑明细（heap 类 4096 条、BO 类 1024 条）；
 *   - 每秒最多一行 per-sec 汇总（总秒数有界，防止每秒 85 次 BO 把文件撑爆）；
 *   - 最后 64 条明细留在内存里的环形缓冲，收尾或设备移除时倾出；
 *   - 收尾写 keylog summary <tag>（总数、字节、最小/最大、分类计数）。
 *
 * 实现（pan_wddm_keylog.c）只在 Windows WDDM 档编译（lib/kmod/meson.build 的
 * with_panthor_win 分支）；其它平台本头的 API 是空内联，调用方不必加平台条件。
 * 开关 RK_D3D12_KEYLOG=0 关闭本通道；缺省始终开。详细开关 RK_D3D12_VERBOSE
 * 只管主日志的上限，不影响本通道。
 *
 * 与 d3d12_log 同样的两条约定：日志写入失败不改变调用方返回值；不在 DllMain
 * 里调用（唯一例外 pan_wddm_keylog_detach：只关句柄、不取锁、不开文件）。
 */

#ifndef PAN_WDDM_KEYLOG_H
#define PAN_WDDM_KEYLOG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 关键通道的大小上限与余量（模块文档 reference.md 的"关键通道"一节）：上限
 * 4 MiB，给首行、收尾 totals 与环形缓冲的余量 256 KiB。 */
#define PAN_WDDM_KEYLOG_CAP_BYTES ((size_t)4 * 1024 * 1024)
#define PAN_WDDM_KEYLOG_RESERVE_BYTES ((size_t)256 * 1024)

/* 单行（含前缀与行尾换行）与正文的最大字节数，口径同 d3d12_log_rules.h。 */
#define PAN_WDDM_KEYLOG_LINE_MAX 1024u
#define PAN_WDDM_KEYLOG_BODY_MAX (PAN_WDDM_KEYLOG_LINE_MAX - 32u)

/* 明细预算（含首行）：堆类 4096 条、BO 类 1024 条。用完只写 per-sec 汇总，
 * 环形缓冲仍持续更新最后 64 条。 */
#define PAN_WDDM_KEYLOG_DETAIL_HEAP 4096u
#define PAN_WDDM_KEYLOG_DETAIL_BO 1024u

/* 每类事件保留的最后明细条数（环形缓冲）。 */
#define PAN_WDDM_KEYLOG_RING_MAX 64u

/* 说明行正文（reference.md 的关键通道一节）。 */
#define PAN_WDDM_KEYLOG_CAP_NOTE                                              \
   "key log cap reached (%llu bytes), further key lines dropped"
#define PAN_WDDM_KEYLOG_RESERVE_NOTE                                          \
   "key log reserve reached (%llu bytes), further key lines dropped"

/* 一行到了上限附近时的三种去处（口径同 d3d12_log_rules.h 的
 * d3d12_log_cap_decide，标记记的是写说明行时的上限值）。 */
enum pan_wddm_keylog_cap_action {
   PAN_WDDM_KEYLOG_CAP_WRITE, /* 照写，记字节 */
   PAN_WDDM_KEYLOG_CAP_MARK,  /* 本行放不下：不写本行，改写一行说明（不计字节） */
   PAN_WDDM_KEYLOG_CAP_DROP,  /* 这个上限下已写过说明：丢弃 */
};

static inline int
pan_wddm_keylog_line_fits(size_t cur, size_t len, size_t cap)
{
   return cur <= cap && len <= cap - cur;
}

/* 一行可用的上限：走余量的行是 cap + reserve（饱和加法），其余行是 cap。 */
static inline size_t
pan_wddm_keylog_line_limit(int reserve_line, size_t cap, size_t reserve)
{
   if (!reserve_line)
      return cap;
   return reserve > SIZE_MAX - cap ? SIZE_MAX : cap + reserve;
}

static inline enum pan_wddm_keylog_cap_action
pan_wddm_keylog_cap_decide(size_t cur, size_t len, size_t limit, size_t marked)
{
   if (marked == limit)
      return PAN_WDDM_KEYLOG_CAP_DROP;
   return pan_wddm_keylog_line_fits(cur, len, limit)
             ? PAN_WDDM_KEYLOG_CAP_WRITE
             : PAN_WDDM_KEYLOG_CAP_MARK;
}

/* 事件类。 */
enum pan_wddm_keylog_tag {
   PAN_WDDM_KEYLOG_HEAP_CREATE = 0,
   PAN_WDDM_KEYLOG_HEAP_DESTROY,
   PAN_WDDM_KEYLOG_BO_ALLOC,
   PAN_WDDM_KEYLOG_BO_FREE,
   PAN_WDDM_KEYLOG_TAG_COUNT,
};

/* 每类的分类槽数（per-sec 与 summary 的 by_* 计数）：最多 5 个。 */
#define PAN_WDDM_KEYLOG_CAT_MAX 5

/* 销毁堆的原因（heap-destroy first/compact 的 reason= 与 per-sec 的 by_reason）。 */
enum pan_wddm_keylog_heap_destroy_reason {
   PAN_WDDM_KEYLOG_HEAP_DESTROY_APP = 0,      /* 应用拆堆（pfnDestroyHeapAndResource 正常路） */
   PAN_WDDM_KEYLOG_HEAP_DESTROY_DEVICE,       /* 设备已移除或正在拆除时的批量拆 */
   PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK,     /* 建堆失败回滚 */
   PAN_WDDM_KEYLOG_HEAP_DESTROY_MISMATCH,     /* 按给定地址导入时后端交回别的地址 */
};

static inline const char *
pan_wddm_keylog_heap_destroy_reason_name(unsigned reason)
{
   switch (reason) {
   case PAN_WDDM_KEYLOG_HEAP_DESTROY_APP: return "app";
   case PAN_WDDM_KEYLOG_HEAP_DESTROY_DEVICE: return "device-teardown";
   case PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK: return "create-rollback";
   case PAN_WDDM_KEYLOG_HEAP_DESTROY_MISMATCH: return "address-mismatch";
   default: return "other";
   }
}

/* 私有 BO 释放的原因（bo-free first/compact 的 reason= 与 per-sec 的 by_reason）：
 *   immediate        引用计数归零时无未完成栅栏点（未取快照）或点已到，当场销毁；
 *   retired          进过延迟释放表，等到各队列栅栏点后回收；
 *   aged             在表里超过 PANVK_RETIRE_MAX_AGE_MS 强制回收；
 *   device-teardown  设备销毁或队列拆除时从表里强制回收。 */
enum pan_wddm_keylog_bo_free_reason {
   PAN_WDDM_KEYLOG_BO_FREE_IMMEDIATE = 0,
   PAN_WDDM_KEYLOG_BO_FREE_RETIRED,
   PAN_WDDM_KEYLOG_BO_FREE_AGED,
   PAN_WDDM_KEYLOG_BO_FREE_DEVICE,
};

static inline const char *
pan_wddm_keylog_bo_free_reason_name(unsigned reason)
{
   switch (reason) {
   case PAN_WDDM_KEYLOG_BO_FREE_IMMEDIATE: return "immediate";
   case PAN_WDDM_KEYLOG_BO_FREE_RETIRED: return "retired";
   case PAN_WDDM_KEYLOG_BO_FREE_AGED: return "aged";
   case PAN_WDDM_KEYLOG_BO_FREE_DEVICE: return "device-teardown";
   default: return "other";
   }
}

/* BO 尺寸分桶（bo-alloc per-sec/summary 的 by_size）：0x4000、0x5000、0x17000、
 * 0x1d000（0x1d000 是文明 6 事故分配 64156 的尺寸）、其它。 */
static inline unsigned
pan_wddm_keylog_size_bucket(uint64_t size)
{
   if (size == 0x4000u)
      return 0;
   if (size == 0x5000u)
      return 1;
   if (size == 0x17000u)
      return 2;
   if (size == 0x1d000u)
      return 3;
   return 4;
}

/* 各类事件一次调用的入参。字段口径见模块文档 reference.md 的"关键通道"一节。 */
struct pan_wddm_keylog_heap_create_info {
   const void *dev;
   const void *heap;
   const void *h_rt_resource;
   uint64_t size;
   uint64_t address;
   uint32_t pool;
   uint32_t cpu_page;
   uint32_t flags;
   uint32_t h_allocation;
   uint32_t create_at;
   const char *heap_name;
   int owned;
   int runtime_residency;
};

struct pan_wddm_keylog_heap_destroy_info {
   const void *heap;
   uint64_t size;
   uint64_t address;
   uint32_t h_allocation;
   uint32_t live_alloc;
   unsigned reason; /* enum pan_wddm_keylog_heap_destroy_reason */
   int opened;
   int runtime_residency;
   int has_wait_fence; /* 0 时写 wait_fence=none（今天驱动拆堆不等栅栏） */
   uint64_t wait_fence;
   int has_wait_queue;
   uint64_t wait_queue;
};

struct pan_wddm_keylog_bo_alloc_info {
   const void *dev;
   uint64_t size;
   uint64_t va;
   uint32_t handle;
   uint32_t flags;
   const char *label;
};

struct pan_wddm_keylog_bo_free_info {
   const void *dev;
   uint64_t size;
   uint64_t va;
   uint32_t handle;
   uint32_t flags;
   const char *label;
   unsigned reason; /* enum pan_wddm_keylog_bo_free_reason */
   unsigned n_points;       /* 0 表示未取快照或没有未完成点 */
   const uint64_t *points;  /* n_points 个栅栏点值（释放前等待的点） */
   uint64_t waited_ms;      /* 从进表到回收的毫秒数（immediate 为 0） */
};

struct pan_wddm_keylog_retire_info {
   const void *dev;
   uint64_t added;
   uint64_t reclaimed_immediate;
   uint64_t reclaimed_later;
   uint64_t aged;
   uint64_t reclaimed_device; /* 设备销毁/队列拆除时的强制回收（drain/fini） */
   uint64_t freed_on_fini;
   unsigned left;
};

#ifdef _WIN32

void pan_wddm_keylog_heap_create(
   const struct pan_wddm_keylog_heap_create_info *e);
void pan_wddm_keylog_heap_destroy(
   const struct pan_wddm_keylog_heap_destroy_info *e);
void pan_wddm_keylog_bo_alloc(const struct pan_wddm_keylog_bo_alloc_info *e);
void pan_wddm_keylog_bo_free(const struct pan_wddm_keylog_bo_free_info *e);

/* 私有 BO 延迟释放表的整局汇总（设备销毁时调）：一行
 * `retire-summary: dev=... added=... immediate=... later=... aged=... device=... freed_on_fini=... left=...`
 * 走余量，写完即写盘。 */
void pan_wddm_keylog_retire_summary(
   const struct pan_wddm_keylog_retire_info *e);

/* 收尾：先把各类当前秒桶倾出，再写一行全局 summary 与每个有事件的类的
 * `keylog summary <tag>: ...`（走余量，写完即写盘）。dump_ring 非 0 时再把
 * 各类环形缓冲里的最后至多 64 条明细逐条写出（`keylog ring <tag>: <明细>`，
 * 走余量；device-removed 时用，正常 CloseAdapter 不重复倾出）。没有事件时不
 * 开文件、不写。 */
void pan_wddm_keylog_summary(const char *where, int dump_ring);

/* DLL 卸载（DLL_PROCESS_DETACH，reserved 为 NULL）时关掉关键通道的文件句柄。
 * 不取锁、不开文件、不写行；只在加载器锁下、本 DLL 不再有线程运行时调用。 */
void pan_wddm_keylog_detach(void);

/* ---- 只供单测 ---- */

typedef void (*pan_wddm_keylog_sink_fn)(const char *line, void *user);

/* 输出钩子：设了之后每行（含前缀与换行、以 '\0' 结尾）都交给它，不写文件、
 * 不调 OutputDebugStringA；传 NULL 恢复默认输出。与 d3d12_log_set_sink 同款。 */
void pan_wddm_keylog_set_sink(pan_wddm_keylog_sink_fn sink, void *user);

/* 单测用的日志目录：设了之后关键文件 d3d12umd-<pid>-key.log 在这个目录打开
 * （不设输出钩子时才真写文件）；传 NULL 恢复缺省目录。只存指针，
 * pan_wddm_keylog_reset_for_test 不清它。 */
void pan_wddm_keylog_set_test_dir(const char *dir);

/* 单测用的上限与余量（字节）：0 恢复缺省（4 MiB / 256 KiB）。 */
void pan_wddm_keylog_set_test_cap(size_t bytes);
void pan_wddm_keylog_set_test_reserve(size_t bytes);

/* 单测用的明细预算覆盖（含首行）：tag 为 PAN_WDDM_KEYLOG_*，budget 非 0 时
 * 代替该类的缺省预算（4096 / 1024）；reset_for_test 清掉。 */
void pan_wddm_keylog_set_test_detail_budget(enum pan_wddm_keylog_tag tag,
                                            unsigned budget);

/* 单测用的假时钟：tick_ms 是秒桶用的单调毫秒计数（同 GetTickCount64），
 * sec_of_day 是本地时分秒的秒数（h*3600+m*60+s），行的 .mmm 取 tick_ms % 1000。
 * 每次事件前调用可推进时间；clear 恢复真实时钟；reset_for_test 清掉。 */
void pan_wddm_keylog_set_test_now(unsigned long long tick_ms,
                                  unsigned sec_of_day);
void pan_wddm_keylog_clear_test_now(void);

/* 清空模块状态（文件句柄、字节账、上限标记、四类的计数/秒桶/环形缓冲、单测
 * 上限/余量/预算/假时钟）。保留输出钩子与单测目录。 */
void pan_wddm_keylog_reset_for_test(void);

#else /* !_WIN32 */

/* 非 Windows 档（Linux 来宾）：关键通道不编，API 是空内联，调用方不用加条件。 */
#define PAN_WDDM_KEYLOG_WIN_STUB(name, type)                                   \
   static inline void name(const type *e) { (void)e; }

PAN_WDDM_KEYLOG_WIN_STUB(pan_wddm_keylog_heap_create,
                         struct pan_wddm_keylog_heap_create_info)
PAN_WDDM_KEYLOG_WIN_STUB(pan_wddm_keylog_heap_destroy,
                         struct pan_wddm_keylog_heap_destroy_info)
PAN_WDDM_KEYLOG_WIN_STUB(pan_wddm_keylog_bo_alloc,
                         struct pan_wddm_keylog_bo_alloc_info)
PAN_WDDM_KEYLOG_WIN_STUB(pan_wddm_keylog_bo_free,
                         struct pan_wddm_keylog_bo_free_info)
PAN_WDDM_KEYLOG_WIN_STUB(pan_wddm_keylog_retire_summary,
                         struct pan_wddm_keylog_retire_info)
#undef PAN_WDDM_KEYLOG_WIN_STUB

static inline void
pan_wddm_keylog_summary(const char *where, int dump_ring)
{
   (void)where;
   (void)dump_ring;
}
static inline void
pan_wddm_keylog_detach(void)
{
}

#endif /* _WIN32 */

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM_KEYLOG_H */
