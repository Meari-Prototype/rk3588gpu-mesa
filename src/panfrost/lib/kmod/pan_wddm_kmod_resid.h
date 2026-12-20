/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV

/*
 * 导入的共享分配的驻留管理：判定纯函数、LRU 与状态机，实现在
 * pan_wddm_kmod_resid.c。本头只依赖 stdint/stdbool 与 util 的互斥量与原子操作，
 * 不包含 Windows 头与 gallium 头，单测直接传入值与假回调。
 *
 * 受管范围只有"另一进程建、本进程打开的分配"。注册点有两处（都在
 * pan_wddm_kmod.c）非自有导入（pan_wddm_kmod_bo_import 的 owned=false），以及
 * 自有导入后来改为借来（pan_wddm_kmod_bo_disown）。本进程自建的 BO 由 BO 缓存与
 * 让出收回管理，不进本表。
 *
 * 时间线：每块受管对象记最近一次被本进程提交引用时的 VM 时间线点与时刻；"GPU
 * 已完成使用"= 该点不大于该 VM 时间线的已完成值（pan_wddm_fence_read 的读数）。
 * 判定与记账分三层：
 *   - 纯判定（本文件的静态内联）宽限期、老化逐出、周期修剪、按预算修剪；
 *   - 管理器（结构 pan_wddm_resid 与下面一组函数）LRU、状态、统计，逐出与重新
 *     驻留经调用方给的回调（单测换成假实现）
 *   - kmod 接线（pan_wddm_kmod.c）注册与注销、提交路径的记录引用、三处入口。
 *
 * 锁：管理器有两把锁。
 *   - lock 只保护状态（LRU、每个对象的引用记录与驻留状态、序号、统计、预算样本）。
 *     持 lock 期间只做选择与状态迁移，不调内核入口、不调 Evict / MakeResident；
 *     读已完成值的回调也在 lock 内，它是 CPU 直读栅栏页，不进内核。
 *   - ops_lock 串行化"选中的对象"的内核动作（Evict 与 MakeResident）。选中的
 *     对象先标 evicting 或 resident_pending，出 lock、拿 ops_lock 做内核调用，
 *     回来再持 lock 落实结果。两个内核动作因此不会并发，选中做逐出的对象不会被
 *     并发的重新驻留或另一次逐出干扰。
 *   - 锁次序固定为 ops_lock → lock；任何路径都不在持 lock 时等 ops_lock（先放
 *     lock 再拿），所以不会死锁。
 *   - 提交路径另有一把 VM 同步锁（`pan_csf.c` 的 `vm_sync_*`）。锁序为
 *     VM 同步锁（只记本批引用与信号点，不调内核）→ ops_lock（内核动作串行）→
 *     lock；任何锁内都不等别的锁、不调内核。记录引用时只标 resident_pending，
 *     重新驻留在 VM 锁释放之后由 `pan_wddm_resid_resolve` 执行；老化逐出也在
 *     VM 锁释放之后。钉住计数与"重新驻留的结果"在同一个临界区里落实，并在
 *     evicting 期间置 pin_pending，避免"已钉住却可被选中逐出"的状态。
 *   - 对象的生命周期：选中的对象在出 lock 之前经 ops->retain 加一次引用（原子
 *     增减，不加锁、不进内核；对象正在销毁时回 false，管理器跳过它），内核动作
 *     结束、结果落实之后才 ops->release。于是锁外回调期间对象不会被释放，分配
 *     句柄也不会被别的新分配复用。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "c11/threads.h"
#include "util/simple_mtx.h"

/* "不逐出"的宽限期：压力不超过阈值、预算未知或为 0 时用它 */
#define PAN_WDDM_RESID_GRACE_INFINITE UINT64_MAX

/* 只能放在扫描段的受管对象的固定宽限期（毫秒），不看显存压力。这类对象只放得进
 * 本地段组里的一个段，整组的压力低时那一段照样放不下，压力规则对它不起作用；
 * 取参考实现宽限期的下限。全体受管对象的宽限期都不小于它。 */
#define PAN_WDDM_RESID_GRACE_SCANOUT_MS 1000u

/* 一个受管对象。由调用方（kmod 侧是 struct pan_wddm_kmod_bo 的字段）持有并零
 * 初始化；linked 为真时它在管理器的 LRU 里。 */
struct pan_wddm_resid_entry {
   /* LRU：newer 指向后引用的对象，older 指向前引用的对象 */
   struct pan_wddm_resid_entry *newer;
   struct pan_wddm_resid_entry *older;

   void *obj;                 /* 调用方的对象（kmod 侧是 pan_kmod_bo） */
   uint64_t key;              /* 调用方的查找键（kmod 侧是 D3DKMT 分配句柄） */
   const void *vm;            /* 最近引用时所在的 VM；NULL = 还没有被提交引用过 */
   uint64_t size;             /* 字节数 */
   uint64_t ref_point;        /* 最近引用的 VM 时间线点（本批的实际信号点） */
   uint64_t ref_ms;           /* 最近引用的时刻（毫秒） */
   uint64_t ref_trim;         /* 最近引用时的周期修剪序号 */

   /* 只能放在扫描段的分配（分配私有数据带可显示与不可 CPU 访问两位）老化
    * 宽限期固定取 PAN_WDDM_RESID_GRACE_SCANOUT_MS，不看显存压力。kmod 侧在导入
    * 时从打开一路带下来的分配属性认（pan_wddm_kmod.c 的注册点）。 */
   bool scanout_only;

   uint32_t pins;             /* 视频映射的钉住计数；非 0 时三种修剪都不逐出 */

   /* 驻留状态。resident 与 resident_pending / evicting / pin_pending 的组合：
    *   resident                已知在本设备的驻留名单上；
    *   resident_pending        已记录引用或钉住，重新驻留的内核调用在锁外进行；
    *   evicting                已被选中做 Evict，内核调用在锁外进行；
    *   pin_pending             有一个钉住等待这次驻留动作落实；
    * resident 为假 = 已逐出（或还没有驻留过），下一次记录引用或钉住时先重新驻留。 */
   bool resident;
   bool resident_pending;
   bool evicting;
   bool pin_pending;
   bool linked;               /* 在管理器的 LRU 里 */
};

/* 一次修剪 / 老化逐出的结果 */
struct pan_wddm_resid_out {
   uint32_t evicted;          /* 逐出成功的对象数 */
   uint32_t failed;           /* 逐出失败的对象数（状态不变） */
   uint64_t bytes;            /* 逐出成功的字节数 */
};

/* 管理器的回调。ctx 由调用方给。
 *
 * evict / make_resident 在锁外、且持有 ops_lock 时被调用；completed_point 在
 * lock 内被调用（只读栅栏页，不进内核）。retain / release 必须是不加锁、不进内核
 * 原子引用操作：retain 在 lock 内被调用，对象正在销毁时回 false；release 在
 * 两把锁都释放之后被调用，可以释放对象。 */
struct pan_wddm_resid_ops {
   void *ctx;
   /* 从本设备的驻留名单逐出一个对象。成功回 true；失败时调用方已经写过原因
    * 行，管理器把对象留在原状态。 */
   bool (*evict)(void *ctx, void *obj);
   /* 重新驻留一个对象（已逐出，或正在逐出之后要拉回来）。成功回 true；分页栅栏
    * 值由实现自己并入它要等的点。失败时实现已写过原因行。 */
   bool (*make_resident)(void *ctx, void *obj);
   /* 该 VM 的时间线已完成值。vm 为 NULL（对象还没有被提交引用过）时回
    * UINT64_MAX：没有任何提交引用它，按已完成处理。 */
   uint64_t (*completed_point)(void *ctx, const void *vm);
   /* 加 / 放一次引用，保证锁外回调期间对象存活。retain 失败（对象正在销毁）时
    * 管理器跳过这个对象。 */
   bool (*retain)(void *ctx, void *obj);
   void (*release)(void *ctx, void *obj);
};

/* 统计。设备销毁时写一行汇总；单测按它核对次数与字节数。 */
struct pan_wddm_resid_stats {
   uint32_t managed;            /* 快照时的受管对象数（销毁时为 0，汇总用 managed_peak） */
   uint32_t managed_peak;       /* 注册过的受管对象数峰值，销毁汇总用它 */
   uint64_t registered;
   uint64_t unregistered;
   uint64_t touches;
   uint64_t re_resident;        /* 重新驻留的对象数与字节数（提交与钉住两条路） */
   uint64_t re_resident_bytes;
   uint64_t pins;
   uint64_t unpins;
   uint64_t evicted;
   uint64_t evicted_bytes;
   uint64_t evict_failed;
   /* 老化逐出：aged_* 是全部，aged_fixed_* 只算按固定宽限期逐出的（只能放在
    * 扫描段的对象） */
   uint64_t aged_evicted;
   uint64_t aged_bytes;
   uint64_t aged_fixed_evicted;
   uint64_t aged_fixed_bytes;
   /* 周期修剪与按预算修剪的次数与逐出数；逐出数按逐次修剪的结果累加，与
    * TrimResidencySet 逐次行的 evicted 之和相等 */
   uint64_t periodic_trims;
   uint64_t periodic_evicted;
   uint64_t budget_trims;
   uint64_t budget_evicted;
};

struct pan_wddm_resid {
   simple_mtx_t lock;                     /* 状态（见文件头注） */
   simple_mtx_t ops_lock;                 /* 串行化 Evict / MakeResident */
   struct pan_wddm_resid_entry *newest;   /* LRU 最新一端（最后引用的） */
   struct pan_wddm_resid_entry *oldest;   /* LRU 最旧一端（最先引用的） */
   uint32_t count;
   uint64_t trim_gen;                     /* 周期修剪序号（当前值） */
   uint64_t last_trim_completed;          /* 最近一次周期修剪时记下的已完成点 */
   /* 缓存的显存预算样本（本地段组的 Budget 与 CurrentUsage）与取值时刻 */
   uint64_t budget;
   uint64_t usage;
   uint64_t budget_ms;

   struct pan_wddm_resid_stats stats;
};

/* ---- 纯判定 ---- */

/* 压力 = min(usage / budget, 1.0)。budget 为 0（未知）时回 0（不逐出）。
 * 压力不超过 0.7 时不逐出。 */
static inline double
pan_wddm_resid_pressure(uint64_t usage, uint64_t budget)
{
   return budget == 0 ? 0.0 : ((double)usage / (double)budget);
}

/* 老化逐出的宽限期（毫秒）。budget 为 0 或压力不超过 0.7 时回
 * PAN_WDDM_RESID_GRACE_INFINITE；否则在 1 s（压力 1.0）到 60 s（压力刚过 0.7）
 * 之间线性取值。双精度计算后截断。 */
static inline uint64_t
pan_wddm_resid_grace_ms(uint64_t usage, uint64_t budget)
{
   const double threshold = 0.7, min_ms = 1000.0, max_ms = 60000.0;

   if (budget == 0)
      return PAN_WDDM_RESID_GRACE_INFINITE;

   double p = pan_wddm_resid_pressure(usage, budget);

   if (p > 1.0)
      p = 1.0;
   if (p <= threshold)
      return PAN_WDDM_RESID_GRACE_INFINITE;

   double pn = (p - threshold) / (1.0 - threshold);

   return (uint64_t)((max_ms - min_ms) * (1.0 - pn)) + (uint64_t)min_ms;
}

/* 一个受管对象的老化宽限期（毫秒）只能放在扫描段的对象固定取
 * PAN_WDDM_RESID_GRACE_SCANOUT_MS，不看本地段组的压力；其余对象按压力规则
 * （pan_wddm_resid_grace_ms）。全体都不小于固定值。 */
static inline uint64_t
pan_wddm_resid_entry_grace_ms(const struct pan_wddm_resid_entry *e,
                              uint64_t usage, uint64_t budget)
{
   if (e->scanout_only)
      return PAN_WDDM_RESID_GRACE_SCANOUT_MS;
   return pan_wddm_resid_grace_ms(usage, budget);
}

/* 设备销毁时是否写驻留汇总行：受管对象数峰值大于 0 的设备一律写，不再要求
 * 有逐出或修剪。 */
static inline bool
pan_wddm_resid_stats_should_log_summary(const struct pan_wddm_resid_stats *st)
{
   return st->managed_peak > 0;
}

/* 对象此刻可不可以被选中逐出：被钉住、已在做某个驻留动作、已逐出时都不行 */
static inline bool
pan_wddm_resid_evictable(const struct pan_wddm_resid_entry *e)
{
   return e->resident && !e->resident_pending && !e->evicting && e->pins == 0;
}

/* 距最近引用的毫秒数。最近引用由别的线程在状态锁内记，调用方的 now_ms 在进锁
 * 之前取，最近引用可能晚于 now_ms；这时按 0 算，不按无符号减法回绕成极大值
 * （回绕时刚引用过的对象会被当成早已过了宽限期）。 */
static inline uint64_t
pan_wddm_resid_age_ms(uint64_t now_ms, uint64_t ref_ms)
{
   return now_ms > ref_ms ? now_ms - ref_ms : 0;
}

/* 老化逐出：最近引用点晚于已完成点、距今不超过宽限期时不逐出。调用前先用
 * pan_wddm_resid_evictable 排除被钉住与已在动作中的对象。 */
static inline bool
pan_wddm_resid_should_evict_aged(const struct pan_wddm_resid_entry *e,
                                 uint64_t completed_point, uint64_t now_ms,
                                 uint64_t grace_ms)
{
   if (e->ref_point > completed_point)
      return false;
   if (pan_wddm_resid_age_ms(now_ms, e->ref_ms) <= grace_ms)
      return false;
   return true;
}

/* 周期修剪：最近引用点晚于已完成点时不移除；最近引用早于上一个周期
 * （ref_trim < trim_gen - 1）时移除。 */
static inline bool
pan_wddm_resid_should_evict_periodic(const struct pan_wddm_resid_entry *e,
                                     uint64_t completed_point,
                                     uint64_t trim_gen)
{
   if (e->ref_point > completed_point)
      return false;
   if (trim_gen == 0)
      return false;
   return e->ref_trim < trim_gen - 1;
}

/* 按预算修剪：最近引用点晚于已完成点时跳过（不移除）。 */
static inline bool
pan_wddm_resid_should_evict_budget(const struct pan_wddm_resid_entry *e,
                                   uint64_t completed_point)
{
   return e->ref_point <= completed_point;
}

/* ---- 管理器（实现见 pan_wddm_kmod_resid.c） ---- */

/* 清零并初始化两把锁与 LRU。零初始化的管理器的锁不可用，必须先调本函数。 */
void
pan_wddm_resid_init(struct pan_wddm_resid *r);

/* 销毁两把锁。调用前 LRU 里应当没有对象（设备销毁时剩余的对象已随 BO 注销）。 */
void
pan_wddm_resid_fini(struct pan_wddm_resid *r);

/* 把一个对象加入受管集合与 LRU 最新一端。key 是调用方的查找键（kmod 侧是分配
 * 句柄），供按键钉住 / 解除钉住用。resident 为真表示它此刻在本设备的驻留名单上
 * （否则标为已逐出，第一次记录引用时先重新驻留）。scanout_only 为真表示只能放在
 * 扫描段的分配（分配私有数据带可显示与不可 CPU 访问两位），老化宽限期固定取
 * PAN_WDDM_RESID_GRACE_SCANOUT_MS。返回 false 表示参数不合法或该对象已在集合里。 */
bool
pan_wddm_resid_register(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
                        void *obj, uint64_t key, uint64_t size, uint64_t now_ms,
                        bool resident, bool scanout_only);

/* 注销一个对象：从 LRU 摘掉并清状态。不在集合里时什么都不做。已经有内核动作在
 * 锁外进行时，那个动作结束时发现对象已注销，不再改状态。 */
void
pan_wddm_resid_unregister(struct pan_wddm_resid *r,
                          struct pan_wddm_resid_entry *e);

/* 对象的 MakeResident 成功之后调（vm_bind 的首次映射）把它标回"在驻留名单
 * 上"。不在集合里时什么都不做。 */
void
pan_wddm_resid_note_resident(struct pan_wddm_resid *r,
                             struct pan_wddm_resid_entry *e);

/* 对象离开驻留名单（让出给 VidMm、收回但还没重新映射）标成"不在名单上"，
 * 下一次记录引用时先重新驻留。不在集合里时什么都不做。 */
void
pan_wddm_resid_mark_not_resident(struct pan_wddm_resid *r,
                                 struct pan_wddm_resid_entry *e);

/* 记一次提交引用（point 是本批的实际信号点）更新引用点、时刻、周期修剪序号与
 * VM，并移到 LRU 最新一端；对象此刻不在驻留名单上或正在被逐出时只标
 * resident_pending，**不调内核、不加对象引用**（重新驻留随后由
 * `pan_wddm_resid_resolve` 落实，提交路径在 VM 同步锁内调它）。记录之后该引用点大于
 * GPU 已完成值，任何修剪都不会选中它。对象不在集合里（正在注销）时什么都不做、
 * 回 true；参数不合法回 false。 */
bool
pan_wddm_resid_touch(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
                     const void *vm, uint64_t point, uint64_t now_ms);

/* 落实重新驻留：对象有 resident_pending（记录引用或钉住时置的）或不在驻留名单上
 * 时，经 ops->make_resident 重新驻留（失败回 false，调用方按批次失败处理）已经
 * 驻留且没有动作未完成时什么都不做。内核调用在两把锁之外。对象不在集合里时回 true。
 * 提交路径在 VM 同步锁内、提交之前调本函数：回调不取 VM 同步锁，锁序是 VM 同步锁
 * → ops_lock → 状态锁。 */
bool
pan_wddm_resid_resolve(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
                       const struct pan_wddm_resid_ops *ops,
                       struct pan_wddm_resid_out *out);

/* 钉住 / 解除钉住（视频映射）。按 key 查找：钉住一个不在驻留名单上的对象或正在
 * 逐出的对象时先重新驻留（失败回 false，钉住计数不加）钉住计数与"重新驻留的
 * 结果"在同一个临界区里落实。找不到（不受管）时钉住回 true（没有要钉的东西），
 * 解除回 false。 */
bool
pan_wddm_resid_pin_key(struct pan_wddm_resid *r, uint64_t key,
                       const struct pan_wddm_resid_ops *ops,
                       struct pan_wddm_resid_out *out);

bool
pan_wddm_resid_unpin_key(struct pan_wddm_resid *r, uint64_t key);

/* 记一次预算样本（本地段组的字节数）。调用方每秒最多取一次。 */
void
pan_wddm_resid_note_budget(struct pan_wddm_resid *r, uint64_t budget,
                           uint64_t usage, uint64_t now_ms);

/* 老化逐出：从 LRU 最旧一端走，距最近引用超过"它自己的宽限期"且 GPU 已完成
 * 最近引用的对象逐个选中；被钉住与已在动作中的对象跳过。宽限期按对象算（只能
 * 放在扫描段的对象固定，其余按缓存的预算样本），全体不小于固定值——最旧一端
 * 距最近引用不超过固定宽限期时后面的都在各自宽限期内，即停；遇到 GPU 未完成
 * 对象也停（LRU 有序，后面的引用点可能更小）。普通对象还在自己的宽限期内时
 * 不停：后面的扫描段对象宽限期更短，可能已超过。 */
void
pan_wddm_resid_age(struct pan_wddm_resid *r, uint64_t now_ms,
                   const struct pan_wddm_resid_ops *ops,
                   struct pan_wddm_resid_out *out);

/* pfnTrimResidencySet 的三种请求。flags 取位：0 = PeriodicTrim、
 * 1 = RestartPeriodicTrim、2 = TrimToBudget（与
 * D3DDDI_TRIMRESIDENCYSET_FLAGS 相同）。PeriodicTrim 与 TrimToBudget 同时置时先
 * 周期修剪，再按预算修剪剩下的字节数；RestartPeriodicTrim 不逐出，只把序号加一
 * 并刷新最近一次周期修剪时的已完成点。 */
void
pan_wddm_resid_trim(struct pan_wddm_resid *r, uint32_t flags,
                    uint64_t num_bytes_to_trim, uint64_t now_ms,
                    const struct pan_wddm_resid_ops *ops,
                    struct pan_wddm_resid_out *out);

/* 调试与统计：读一份统计快照（持锁拷贝）。 */
void
pan_wddm_resid_stats_get(struct pan_wddm_resid *r,
                         struct pan_wddm_resid_stats *out);
