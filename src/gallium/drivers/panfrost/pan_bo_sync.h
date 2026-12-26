/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * BO 的 GPU 访问记录：每个提交上下文一项 {栅栏持有者, 读点, 写点}。
 *
 * 为什么按上下文记：
 *   - 每个上下文有自己的一条提交栅栏（pan_context.h 的 panfrost_context::fence），
 *     点按本上下文的提交顺序递增，信号包排在本上下文唯一一条队列上，跟着本上下文
 *     的作业依次执行。所以"这条栅栏到点 N"等价于"本上下文点 N 及之前的提交全部
 *     完成"，与 DRM 时间线 syncobj 的语义相同 [参考: ref/linux/drm/dma-fence-chain.c:
 *     164-176，dma_fence_chain_signaled 要求链上每个节点都已完成]。
 *   - 同一 VM 上所有上下文共用的一条监视栅栏没有这个性质：哪个组先执行完，读数就
 *     先越过别的组的较小的点，"到点"不再代表"之前的提交都完成"。
 *   - 一块 BO 可能被几个上下文先后读写，每个上下文记最近一次读与最近一次写的点，
 *     与 Linux dma-resv 每个栅栏上下文保留一项的记法相同 [推断：本机没有 dma-resv.c，
 *     记法取自其文档描述，这里只用到"每上下文一项、新点覆盖旧点"这一条]。
 *
 * 等待的规则：
 *   - 只读访问之前等各上下文的写点；写访问（以及释放、复用）之前等读点与写点。
 *     读点在记录时取读写两者的最大值，所以"等读点"就包含写点。
 *   - CPU 一侧逐项等全部记录；GPU 一侧（提交前的等待集合）跳过本上下文自己的那一
 *     项：同一条队列上的作业按提交顺序执行。
 *   - 栅栏读数饱和（TDR 值）表示设备丢失：这一项永远不算完成，等待按失败返回。
 *
 * 记录的容量固定为 PAN_BO_SYNC_SLOTS 项。放新的一项之前先去掉已经完成的项；仍然
 * 放不下时调用方先在 CPU 上等任一项完成再放（pan_bo_wddm.c 的 panfrost_bo_note_access），
 * 不丢记录。
 *
 * 纯函数，只依赖标准头。栅栏持有者只当不透明指针比较，引用计数由调用方管：
 * pan_bo_wddm.c 与主机单测 pan_bo_sync_test.c 调用同一份。
 */
// 文档：D3D-GAL-FLUSH、UMC-KMOD-SYNC

#ifndef PAN_BO_SYNC_H
#define PAN_BO_SYNC_H

#include <stdbool.h>
#include <stdint.h>

/* 一块 BO 同时记几个上下文。D3D10/11 每设备一个上下文；OpenCL 每条命令队列一个，
 * 同时在途写同一块 BO 的队列超过这个数时，记录方先等一项完成。 */
#define PAN_BO_SYNC_SLOTS 8

/* 与 pan_fence_wait.h 的 PAN_FENCE_WAIT_TDR_VALUE 同值：dxgkrnl 在 TDR 时把监视
 * 栅栏置成 UINT64_MAX */
#define PAN_BO_SYNC_TDR_VALUE UINT64_MAX

struct pan_bo_sync_entry {
   /* 栅栏持有者（pan_fence.h 的 panfrost_fence_holder），记录持有它的一个引用 */
   const void *owner;
   /* 本上下文最近一次读或写这块 BO 的提交的完成点 */
   uint64_t read_point;
   /* 本上下文最近一次写这块 BO 的提交的完成点，0 = 没写过 */
   uint64_t write_point;
};

struct pan_bo_sync {
   struct pan_bo_sync_entry entries[PAN_BO_SYNC_SLOTS];
   uint32_t count;
};

/* 访问之前要等这一项的哪个点：写访问（wait_readers）等读点（含写点），只读访问
 * 只等写点。0 = 不用等。 */
static inline uint64_t
pan_bo_sync_entry_point(const struct pan_bo_sync_entry *e, bool wait_readers)
{
   return wait_readers ? e->read_point : e->write_point;
}

/* 栅栏读数 current 是否已越过 point。point 0 恒满足；饱和值不算到点（设备丢失，
 * 等待方按失败处理）。 */
static inline bool
pan_bo_sync_point_reached(uint64_t point, uint64_t current)
{
   if (point == 0)
      return true;
   if (current == PAN_BO_SYNC_TDR_VALUE)
      return false;
   return current >= point;
}

/* 一项的工作是否已全部完成，可以从记录里去掉 */
static inline bool
pan_bo_sync_entry_done(const struct pan_bo_sync_entry *e, uint64_t current)
{
   return pan_bo_sync_point_reached(e->read_point, current);
}

enum pan_bo_sync_record_result {
   /* 本上下文已有一项，点已更新 */
   PAN_BO_SYNC_RECORD_UPDATED = 0,
   /* 新放了一项，调用方给 owner 加一个引用 */
   PAN_BO_SYNC_RECORD_ADDED,
   /* 没有空位：调用方先等某一项完成、去掉它，再记一次 */
   PAN_BO_SYNC_RECORD_FULL,
};

/* 记一次提交：owner 的提交在 point 完成，write 表示这次提交写了这块 BO。
 * 点只增不减（同一上下文的点单调递增，旧点不会覆盖新点）。 */
static inline enum pan_bo_sync_record_result
pan_bo_sync_record(struct pan_bo_sync *s, const void *owner, uint64_t point,
                   bool write)
{
   for (uint32_t i = 0; i < s->count; i++) {
      struct pan_bo_sync_entry *e = &s->entries[i];

      if (e->owner != owner)
         continue;

      if (point > e->read_point)
         e->read_point = point;
      if (write && point > e->write_point)
         e->write_point = point;
      return PAN_BO_SYNC_RECORD_UPDATED;
   }

   if (s->count == PAN_BO_SYNC_SLOTS)
      return PAN_BO_SYNC_RECORD_FULL;

   s->entries[s->count++] = (struct pan_bo_sync_entry){
      .owner = owner,
      .read_point = point,
      .write_point = write ? point : 0,
   };
   return PAN_BO_SYNC_RECORD_ADDED;
}

/* 去掉已完成的项。current[i] 是调用方读出的第 i 项栅栏的当前值（下标按调用前的
 * 顺序）。去掉的项的 owner 依次写进 removed[]（至少 PAN_BO_SYNC_SLOTS 项），由
 * 调用方在放锁之后放掉引用；返回去掉的项数。剩下的项保持调用前的先后顺序。 */
static inline uint32_t
pan_bo_sync_prune(struct pan_bo_sync *s, const uint64_t *current,
                  const void **removed)
{
   uint32_t kept = 0, nremoved = 0;

   for (uint32_t i = 0; i < s->count; i++) {
      if (pan_bo_sync_entry_done(&s->entries[i], current[i])) {
         removed[nremoved++] = s->entries[i].owner;
         continue;
      }
      s->entries[kept++] = s->entries[i];
   }

   s->count = kept;
   return nremoved;
}

/* GPU 一侧提交前要等第 i 项的哪个点：self 是提交方自己的栅栏持有者，自己那一项
 * 不等（同一队列按提交顺序执行），已经到点的不等。返回 0 = 不进等待集合。
 * write 表示提交方的批写这块 BO（要等别人的读与写），否则只等别人的写。 */
static inline uint64_t
pan_bo_sync_gpu_wait_point(const struct pan_bo_sync_entry *e, const void *self,
                           bool write, uint64_t current)
{
   if (e->owner == self)
      return 0;

   const uint64_t point = pan_bo_sync_entry_point(e, write);

   if (pan_bo_sync_point_reached(point, current))
      return 0;
   return point;
}

/* 一次 CPU 等待之后怎么办。ret 是 pan_wddm_fence_wait_from_cpu 的返回值，
 * points[i] 与 current[i] 是这次等的每一项与等待结束后的读数。 */
enum pan_bo_sync_wait_action {
   /* 每一项都到点 */
   PAN_BO_SYNC_WAIT_DONE = 0,
   /* 等待返回 0 但还有项的读数没到点：信号已排进去，读数落地要一点时间，再等一轮
    * （与 pan_fence_wait.h 的 PAN_CONTEXT_FENCE_WAIT_RETRY 同一条理由） */
   PAN_BO_SYNC_WAIT_RETRY,
   /* 超时、设备丢失（返回码非 0 或读数饱和）：按没等到返回 */
   PAN_BO_SYNC_WAIT_FAIL,
};

static inline enum pan_bo_sync_wait_action
pan_bo_sync_wait_action(uint32_t count, const uint64_t *points,
                        const uint64_t *current, int ret)
{
   bool all = true;

   for (uint32_t i = 0; i < count; i++) {
      if (current[i] == PAN_BO_SYNC_TDR_VALUE)
         return PAN_BO_SYNC_WAIT_FAIL;
      if (!pan_bo_sync_point_reached(points[i], current[i]))
         all = false;
   }

   if (all)
      return PAN_BO_SYNC_WAIT_DONE;

   return ret == 0 ? PAN_BO_SYNC_WAIT_RETRY : PAN_BO_SYNC_WAIT_FAIL;
}

/* 提交前的等待集合里的一项。同一个栅栏持有者只留一项，点取最大值：一批引用的
 * 几块 BO 常被同一个上下文写过，合并之后等待对象数等于涉及的上下文数。 */
struct pan_bo_sync_wait_item {
   const void *owner;
   uint64_t point;
};

/* 把 {owner, point} 并进集合。已有同一 owner 时取较大的点并返回 false；没有时
 * 返回 true，由调用方追加一项并给 owner 加一个引用（集合的存储由调用方管）。 */
static inline bool
pan_bo_sync_wait_set_merge(struct pan_bo_sync_wait_item *items, uint32_t count,
                           const void *owner, uint64_t point)
{
   for (uint32_t i = 0; i < count; i++) {
      if (items[i].owner == owner) {
         if (point > items[i].point)
            items[i].point = point;
         return false;
      }
   }

   return true;
}

/* ------------------------------------------------------------------------
 * 驱动循环一层：去掉已完成项、CPU 等待、记一次访问、收 GPU 等待集合与 GPU 等待
 * 分批。pan_bo.c（panfrost_bo_wait）、pan_bo_wddm.c（panfrost_bo_note_access、
 * panfrost_bo_collect_gpu_waits）与 pan_csf_wddm.c（csf_submit_gpu_wait）调这一层，
 * 主机单测 pan_bo_sync_test.c 用假栅栏与假持有者驱动同一份。锁、栅栏读数、引用
 * 计数与等待原语经 struct pan_bo_sync_ops 传入。
 *
 * 锁的约定：ops->lock 取这块 BO 的 sync_lock（最内层的锁），锁内只调 read、ref；
 * unref（最后一个引用销毁同步对象，是一次内核调用）与 wait 都在锁外调。
 * ------------------------------------------------------------------------ */

struct pan_bo_sync_ops {
   /* 取、放这块 BO 的 sync_lock。bo 是调用方传进来的不透明指针 */
   void (*lock)(void *bo);
   void (*unlock)(void *bo);
   /* 读 owner 的提交栅栏的当前值（不进内核） */
   uint64_t (*read)(const void *owner);
   /* 给 owner 加、放一个引用 */
   void (*ref)(const void *owner);
   void (*unref)(const void *owner);
   /* CPU 等 n 个 {owners[i] 的栅栏, points[i]}；wait_any 为真时任一到点即返回。
    * 返回值同 pan_wddm_fence_wait_from_cpu：0 = 等到（读数可能稍后才落地），
    * 非 0 = 超时或设备丢失。deadline 是绝对纳秒，UINT64_MAX = 不限（与
    * util/os_time.h 的 OS_TIMEOUT_INFINITE 同值）。 */
   int (*wait)(void *bo, uint32_t n, const void *const *owners,
               const uint64_t *points, bool wait_any, uint64_t deadline);
   /* deadline 是否已过（不限时的 deadline 恒返回 false） */
   bool (*deadline_passed)(uint64_t deadline);
   /* 让出 CPU 约 us 微秒 */
   void (*sleep_us)(unsigned us);
   /* 记录已满、要先等一项（in_flight 是在途的上下文数）；可为 NULL。用于写日志。 */
   void (*note_full)(void *bo, uint32_t in_flight, uint64_t point);
   /* 等空位失败、这一次访问不记（ret 是 wait 的返回值）；可为 NULL */
   void (*note_dropped)(void *bo, uint64_t point, bool write, int ret);
};

/* 去掉已完成的项：锁内读各项栅栏值并去掉，锁外放掉去掉的项的引用 */
static inline void
pan_bo_sync_prune_done(struct pan_bo_sync *s, const struct pan_bo_sync_ops *ops,
                       void *bo)
{
   uint64_t current[PAN_BO_SYNC_SLOTS];
   const void *removed[PAN_BO_SYNC_SLOTS];
   uint32_t nremoved;

   ops->lock(bo);
   for (uint32_t i = 0; i < s->count; i++)
      current[i] = ops->read(s->entries[i].owner);
   nremoved = pan_bo_sync_prune(s, current, removed);
   ops->unlock(bo);

   for (uint32_t i = 0; i < nremoved; i++)
      ops->unref(removed[i]);
}

/* 等访问记录里尚未到点的各项（CPU 一侧）。nonblocking 为真时只读值：有一项没到点
 * 即返回 false，不加引用、不调 wait。阻塞时锁内给要等的持有者加引用（等待期间别的
 * 线程可能去掉这一项、放掉记录的引用），锁外等；wait 返回 0 而读数还没到点时让出
 * CPU 再等一轮（pan_bo_sync_wait_action）。全部到点后去掉已完成项。
 * 返回 true = 空闲。 */
static inline bool
pan_bo_sync_wait_records(struct pan_bo_sync *s,
                         const struct pan_bo_sync_ops *ops, void *bo,
                         bool nonblocking, uint64_t deadline, bool wait_readers)
{
   const void *owners[PAN_BO_SYNC_SLOTS];
   uint64_t points[PAN_BO_SYNC_SLOTS];
   uint64_t current[PAN_BO_SYNC_SLOTS];
   uint32_t n = 0;
   bool busy = false;

   ops->lock(bo);
   for (uint32_t i = 0; i < s->count; i++) {
      const struct pan_bo_sync_entry *e = &s->entries[i];
      const uint64_t point = pan_bo_sync_entry_point(e, wait_readers);

      if (pan_bo_sync_point_reached(point, ops->read(e->owner)))
         continue;

      if (nonblocking) {
         busy = true;
         break;
      }

      ops->ref(e->owner);
      owners[n] = e->owner;
      points[n] = point;
      n++;
   }
   ops->unlock(bo);

   if (busy)
      return false;
   if (n == 0)
      return true;

   bool ready = false;

   for (;;) {
      const int ret = ops->wait(bo, n, owners, points, false, deadline);

      for (uint32_t i = 0; i < n; i++)
         current[i] = ops->read(owners[i]);

      const enum pan_bo_sync_wait_action action =
         pan_bo_sync_wait_action(n, points, current, ret);

      if (action == PAN_BO_SYNC_WAIT_DONE) {
         ready = true;
         break;
      }
      if (action == PAN_BO_SYNC_WAIT_FAIL)
         break;

      /* 读数落后于点：信号已经排进去，让出 CPU 再等一轮 */
      if (ops->deadline_passed(deadline))
         break;
      ops->sleep_us(1000);
   }

   for (uint32_t i = 0; i < n; i++)
      ops->unref(owners[i]);

   if (ready)
      pan_bo_sync_prune_done(s, ops, bo);

   return ready;
}

/* 记一次访问的结果 */
enum pan_bo_sync_note_result {
   /* 记下了（更新了已有的一项或新放了一项） */
   PAN_BO_SYNC_NOTE_RECORDED = 0,
   /* 点 0 或没有持有者：没有可记的工作 */
   PAN_BO_SYNC_NOTE_NOTHING,
   /* 记录已满、等空位失败（设备丢失）：这一次不记 */
   PAN_BO_SYNC_NOTE_DROPPED,
};

/* 记一次提交（owner 的上下文在 point 完成的这一批读或写了这块 BO）。先去掉已完成
 * 项再记；新放一项时给 owner 加一个引用。记录已满时取全部项、锁外等任一项完成
 * 再记，不丢记录（等的是别的上下文已经提交的作业，不依赖本线程之后的任何操作）。
 * full_waits 不为 NULL 时写入这一次等空位的次数。 */
static inline enum pan_bo_sync_note_result
pan_bo_sync_note(struct pan_bo_sync *s, const struct pan_bo_sync_ops *ops,
                 void *bo, const void *owner, uint64_t point, bool write,
                 uint32_t *full_waits)
{
   uint32_t waits = 0;

   if (full_waits)
      *full_waits = 0;

   if (!owner || point == 0)
      return PAN_BO_SYNC_NOTE_NOTHING;

   for (;;) {
      const void *owners[PAN_BO_SYNC_SLOTS];
      uint64_t points[PAN_BO_SYNC_SLOTS];
      uint32_t n = 0;

      pan_bo_sync_prune_done(s, ops, bo);

      ops->lock(bo);
      const enum pan_bo_sync_record_result res =
         pan_bo_sync_record(s, owner, point, write);

      if (res == PAN_BO_SYNC_RECORD_ADDED)
         ops->ref(owner);

      if (res != PAN_BO_SYNC_RECORD_FULL) {
         ops->unlock(bo);
         return PAN_BO_SYNC_NOTE_RECORDED;
      }

      for (uint32_t i = 0; i < s->count; i++) {
         owners[n] = s->entries[i].owner;
         ops->ref(owners[n]);
         points[n] = s->entries[i].read_point;
         n++;
      }
      ops->unlock(bo);

      waits++;
      if (full_waits)
         *full_waits = waits;
      if (ops->note_full)
         ops->note_full(bo, n, point);

      const int ret = ops->wait(bo, n, owners, points, true, UINT64_MAX);

      for (uint32_t i = 0; i < n; i++)
         ops->unref(owners[i]);

      if (ret != 0) {
         if (ops->note_dropped)
            ops->note_dropped(bo, point, write, ret);
         return PAN_BO_SYNC_NOTE_DROPPED;
      }

      /* 等待返回 0 时读数可能还差一点才落地，下一轮的去掉才见效 */
      ops->sleep_us(100);
   }
}

/* 等待集合的存储由调用方管（驱动用 util_dynarray）：items 回当前各项与项数，grow
 * 追加一项并回它的地址，内存不足返回 NULL。 */
struct pan_bo_sync_wait_set_ops {
   struct pan_bo_sync_wait_item *(*items)(void *set, uint32_t *count);
   struct pan_bo_sync_wait_item *(*grow)(void *set);
};

/* 提交之前收这块 BO 上别的上下文尚未到点的读写点（GPU 一侧），按上下文并进
 * 集合：同一 owner 只留一项、取最大点，新加的项给 owner 加一个引用（锁内加；
 * 调用方用完放）。self 自己的项不等。返回 false = 集合内存不足、不完整。 */
static inline bool
pan_bo_sync_collect_gpu_waits(const struct pan_bo_sync *s,
                              const struct pan_bo_sync_ops *ops, void *bo,
                              const void *self, bool write,
                              const struct pan_bo_sync_wait_set_ops *set_ops,
                              void *set)
{
   bool ok = true;

   ops->lock(bo);
   for (uint32_t i = 0; i < s->count; i++) {
      const struct pan_bo_sync_entry *e = &s->entries[i];
      const uint64_t point =
         pan_bo_sync_gpu_wait_point(e, self, write, ops->read(e->owner));
      uint32_t count;

      if (point == 0)
         continue;

      struct pan_bo_sync_wait_item *items = set_ops->items(set, &count);

      if (!pan_bo_sync_wait_set_merge(items, count, e->owner, point))
         continue;

      struct pan_bo_sync_wait_item *item = set_ops->grow(set);

      if (!item) {
         ok = false;
         break;
      }

      ops->ref(e->owner);
      item->owner = e->owner;
      item->point = point;
   }
   ops->unlock(bo);

   return ok;
}

/* 一次 GPU 等待最多带几个对象 [SDK: shared/d3dukmdt.h 的
 * D3DDDI_MAX_OBJECT_WAITED_ON] */
#define PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS 32

/* GPU 等待按每次至多 max 个对象分批：对象按 0..total-1 编号（调用方定次序，驱动
 * 把分页点排在 0 号、等待集合的各项依次排在后面），每一批调一次
 * flush(cb, first, n)。同一组的后续提交要等全部批满足，效果与一次等待相同。
 * 返回第一个非 0 的 flush 结果；total 为 0 时不调 flush，返回 0。 */
static inline int
pan_bo_sync_gpu_wait_batches(uint32_t total, uint32_t max,
                             int (*flush)(void *cb, uint32_t first, uint32_t n),
                             void *cb)
{
   for (uint32_t first = 0; first < total;) {
      const uint32_t n = total - first < max ? total - first : max;
      const int ret = flush(cb, first, n);

      if (ret)
         return ret;
      first += n;
   }
   return 0;
}

#endif /* PAN_BO_SYNC_H */
