/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-SUB、VID-D11V-LEGCY、VID-D12V-ENC

/*
 * kmod 的视频入口。见 pan_wddm_kmod_video.h 的文件头。所有内核调用一律经
 * struct pan_wddm_xport（PAN_WDDM_CALL），不直接写 D3DKMT*；监视栅栏用
 * pan_wddm_fence_*。
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "pan_wddm_kmod_priv.h"   /* wdev、PAN_WDDM_CALL、esc_send、契约头、pan_kmod.h、util/log */
#include "pan_wddm_xport.h"        /* struct pan_wddm_xport 的完整定义（PAN_WDDM_CALL 要按表调） */
#include "pan_wddm_fence.h"        /* pan_wddm_fence_create / _destroy */

#include "pan_wddm_kmod_video.h"

/* map_gpu_virtual_address 回 STATUS_PENDING 表示映射已排进分页队列、地址已给出，
 * GPU 经这个地址访问之前它的 PagingFenceValue 必须到点：本文件把点交给此后的视频
 * 提交去等（规则见 pan_wddm_kmod_video_paging.h）。这两个 NT 码只在
 * pan_wddm_kmod.c 内部定义，本文件自带一份局部副本。 */
#define VIDEO_NT_PENDING ((NTSTATUS)0x00000103L)         /* STATUS_PENDING */
#define VIDEO_NT_INVALID_PARAM ((NTSTATUS)0xC000000DL)   /* STATUS_INVALID_PARAMETER */

/* 同一原因的日志在第 1、10 次与 100 的倍数次写，*out_n 带出累计次数。 */
static bool
video_log_now(unsigned *counter, unsigned *out_n)
{
   unsigned n = (unsigned)p_atomic_inc_return(counter);

   *out_n = n;
   return n == 1 || n == 10 || (n % 100) == 0;
}

/* ---- 提交之前要等的分页点（规则见 pan_wddm_kmod_video_paging.h） ----
 *
 * 三张进程级的表共用一把锁：
 *   · 分页队列表：本模块建的命令缓冲分页队列（设备、同步对象、已完成值映射），每
 *     一项带一个溢出槽与"设备丢失"记号。映射经它排进分页队列时，按这一项把分页点
 *     记进待等表；设备在表里有分页队列，也表示它有视频上下文，待等表才收持有 VM
 *     一方交来的点。
 *   · 待等表：尚未确认完成的分页点。
 *   · 上下文计数表：每个视频上下文提交前的分页等待计数，拆上下文时写一行汇总。
 * 锁只包住表的读写与已完成值的读取，GPU 与 CPU 等待都在锁外；记点的一方不等待。 */
static simple_mtx_t video_paging_lock = SIMPLE_MTX_INITIALIZER;

#define VIDEO_PAGING_QUEUES_MAX 64u
#define VIDEO_PAGING_CTX_MAX 64u

/* 一次提交之前至多要等的点：待等表的全部记录加每个分页队列项的溢出点。 */
#define VIDEO_PAGING_WAIT_MAX (PAN_WDDM_VIDEO_PAGING_MAX + VIDEO_PAGING_QUEUES_MAX)

struct video_paging_queue {
   const void        *dev;
   uint32_t           sync_object;
   volatile uint64_t *cpu_va;
   /* 溢出点（pan_wddm_kmod_video_paging.h 文件头）待等表记不下的一个点，point
    * 为 0 表示空槽。dev 字段不用。 */
   struct pan_wddm_kmod_video_paging_rec overflow;
   /* 本设备有无从确认完成的点，按设备丢失处理。本设备的每一项都带同一个记号。 */
   bool               lost;
};

struct video_paging_ctx_stats {
   const void *dev;
   uint64_t    hcontext;   /* 0 = 空格 */
   uint32_t    gpu_waits;      /* 排上了 GPU 等待的提交 */
   uint32_t    cpu_waits;      /* GPU 等待排不上、退回 CPU 等的提交 */
   uint32_t    cpu_timeouts;   /* CPU 等到上限仍未完成的次数 */
   uint32_t    failed;         /* 取点失败（记录的栅栏不可用）的记录数 */
   uint32_t    refused;        /* 分页点没有确认完成、本次不提交的次数 */
};

static struct video_paging_queue video_paging_queues[VIDEO_PAGING_QUEUES_MAX];
static struct pan_wddm_kmod_video_paging_set video_paging_set;
static struct video_paging_ctx_stats video_paging_ctx[VIDEO_PAGING_CTX_MAX];

/* 以下 *_locked 函数要求调用方持 video_paging_lock。 */

static struct video_paging_queue *
video_paging_queue_find_locked(const void *dev, uint32_t sync_object)
{
   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      struct video_paging_queue *q = &video_paging_queues[i];

      if (q->dev == dev && q->sync_object == sync_object && q->cpu_va != NULL)
         return q;
   }
   return NULL;
}

static bool
video_paging_dev_has_queue_locked(const void *dev)
{
   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      if (video_paging_queues[i].dev == dev &&
          video_paging_queues[i].cpu_va != NULL)
         return true;
   }
   return false;
}

/* 本设备是否记着设备丢失。 */
static bool
video_paging_dev_lost_locked(const void *dev)
{
   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      if (video_paging_queues[i].dev == dev &&
          video_paging_queues[i].cpu_va != NULL && video_paging_queues[i].lost)
         return true;
   }
   return false;
}

/* 给本设备登记的每个分页队列项记上设备丢失。本设备没有分页队列项时回 false：没有
 * 视频命令缓冲，也就没有视频提交，调用方写一行原因。 */
static bool
video_paging_dev_set_lost_locked(const void *dev)
{
   bool marked = false;

   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      struct video_paging_queue *q = &video_paging_queues[i];

      if (q->dev == dev && q->cpu_va != NULL) {
         q->lost = true;
         marked = true;
      }
   }
   return marked;
}

/* 把一个点放进本设备某个分页队列项的溢出槽：先找同一栅栏的槽并入，再找空槽或点
 * 已完成的槽占用（pan_wddm_kmod_video_paging_slot_fit）。放不下回 false。 */
static bool
video_paging_overflow_put_locked(const void *dev, uint32_t handle,
                                 volatile uint64_t *cpu_va, uint64_t point)
{
   struct video_paging_queue *take = NULL;

   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      struct video_paging_queue *q = &video_paging_queues[i];
      struct pan_wddm_kmod_video_paging_rec *slot = &q->overflow;
      const struct pan_wddm_fence f = { .handle = slot->handle, .cpu_va = slot->cpu_va };

      if (q->dev != dev || q->cpu_va == NULL)
         continue;
      switch (pan_wddm_kmod_video_paging_slot_fit(
                 slot, slot->point != 0u ? pan_wddm_fence_read(&f) : 0u,
                 handle)) {
      case PAN_WDDM_VIDEO_PAGING_SLOT_MERGE:
         if (point > slot->point)
            slot->point = point;
         return true;
      case PAN_WDDM_VIDEO_PAGING_SLOT_TAKE:
         if (take == NULL)
            take = q;
         break;
      case PAN_WDDM_VIDEO_PAGING_SLOT_BUSY:
         break;
      }
   }
   if (take == NULL)
      return false;
   take->overflow = (struct pan_wddm_kmod_video_paging_rec){
      .handle = handle, .cpu_va = cpu_va, .point = point,
   };
   return true;
}

/* 删掉待等表里已完成的记录（任何设备）。表满时在记点之前调用。表里每条记录的
 * 已完成值映射都还有效：分页队列拆除之前删掉它的记录（video_paging_queue_remove），
 * 进程 VM 拆除之前删掉它的分页栅栏的记录（pan_wddm_kmod_video_forget_paging_fence）。 */
static void
video_paging_prune_locked(void)
{
   uint32_t i = 0;

   while (i < video_paging_set.count) {
      const struct pan_wddm_kmod_video_paging_rec *rec = &video_paging_set.recs[i];
      const struct pan_wddm_fence f = { .handle = rec->handle, .cpu_va = rec->cpu_va };

      if (pan_wddm_fence_read(&f) >= rec->point)
         pan_wddm_kmod_video_paging_drop(&video_paging_set, i);
      else
         i++;
   }
}

/* 记一个点；表满时删掉已完成的记录再记一次。 */
static enum pan_wddm_kmod_video_paging_note_result
video_paging_note_locked(const void *dev, uint32_t handle,
                         volatile uint64_t *cpu_va, uint64_t point)
{
   enum pan_wddm_kmod_video_paging_note_result r =
      pan_wddm_kmod_video_paging_note(&video_paging_set, dev, handle, cpu_va,
                                      point);

   if (r == PAN_WDDM_VIDEO_PAGING_FULL) {
      video_paging_prune_locked();
      r = pan_wddm_kmod_video_paging_note(&video_paging_set, dev, handle,
                                          cpu_va, point);
   }
   return r;
}

/* 一个点怎么记下的，供锁外写原因行。 */
enum video_paging_kept {
   VIDEO_PAGING_KEPT_TABLE = 0,    /* 记进待等表（或点为 0 不用记） */
   VIDEO_PAGING_KEPT_OVERFLOW,     /* 表满，记为溢出点 */
   VIDEO_PAGING_KEPT_LOST,         /* 无从确认，本设备记上设备丢失 */
   VIDEO_PAGING_KEPT_NOWHERE,      /* 无从确认，本设备也没有分页队列项可记 */
};

/* 记一个点，按 pan_wddm_kmod_video_paging.h 文件头的次序：待等表 → 溢出槽 → 设备
 * 丢失。不等待。 */
static enum video_paging_kept
video_paging_keep_locked(const void *dev, uint32_t handle,
                         volatile uint64_t *cpu_va, uint64_t point)
{
   switch (video_paging_note_locked(dev, handle, cpu_va, point)) {
   case PAN_WDDM_VIDEO_PAGING_NOTED:
      return VIDEO_PAGING_KEPT_TABLE;
   case PAN_WDDM_VIDEO_PAGING_FULL:
      if (video_paging_overflow_put_locked(dev, handle, cpu_va, point))
         return VIDEO_PAGING_KEPT_OVERFLOW;
      break;
   case PAN_WDDM_VIDEO_PAGING_INVALID:
      break;
   }
   return video_paging_dev_set_lost_locked(dev) ? VIDEO_PAGING_KEPT_LOST
                                                : VIDEO_PAGING_KEPT_NOWHERE;
}

/* 锁外写 video_paging_keep_locked 的原因行；记进待等表时不写。where 写是哪一处。
 * logs 是调用点自己的三个限频计数（溢出、设备丢失、无处可记）。 */
static void
video_paging_keep_log(enum video_paging_kept kept, uint32_t handle,
                      const volatile uint64_t *cpu_va, uint64_t point,
                      const char *where, unsigned logs[3])
{
   unsigned n;

   switch (kept) {
   case VIDEO_PAGING_KEPT_TABLE:
      break;
   case VIDEO_PAGING_KEPT_OVERFLOW:
      if (video_log_now(&logs[0], &n))
         mesa_logw("video: paging point table full, the point is kept on a "
                   "video paging queue of this device and waited for before "
                   "the next video submit (object=paging fence field=handle "
                   "value=0x%X point=%" PRIu64 " capacity=%u where=%s) "
                   "(%u times)", (unsigned)handle, point,
                   (unsigned)PAN_WDDM_VIDEO_PAGING_MAX, where, n);
      break;
   case VIDEO_PAGING_KEPT_LOST:
      if (video_log_now(&logs[1], &n))
         mesa_loge("video: paging point cannot be confirmed complete (the "
                   "fence has no handle or no CPU mapping, or the point table "
                   "and every overflow slot of this device are taken), video "
                   "submits of this device report a lost device "
                   "(object=paging fence field=handle value=0x%X cpu_va=%p "
                   "point=%" PRIu64 " where=%s) (%u times)", (unsigned)handle,
                   (const void *)cpu_va, point, where, n);
      break;
   case VIDEO_PAGING_KEPT_NOWHERE:
      if (video_log_now(&logs[2], &n))
         mesa_loge("video: paging point cannot be confirmed complete and this "
                   "device has no video paging queue to keep it, the point is "
                   "dropped; this device has no video command buffer, so no "
                   "video submit depends on it (object=paging fence "
                   "field=handle value=0x%X point=%" PRIu64 " where=%s) "
                   "(%u times)", (unsigned)handle, point, where, n);
      break;
   }
}

static struct video_paging_ctx_stats *
video_paging_ctx_find_locked(const void *dev, uint64_t hcontext)
{
   for (uint32_t i = 0; i < VIDEO_PAGING_CTX_MAX; i++) {
      if (video_paging_ctx[i].hcontext == hcontext &&
          video_paging_ctx[i].dev == dev)
         return &video_paging_ctx[i];
   }
   return NULL;
}

/* 登记命令缓冲的分页队列，回是否登记上。point 不为 0 时是命令缓冲自身映射的分页
 * 点（这个分页队列的栅栏），登记上之后在同一段锁里按 video_paging_keep_locked 记下，
 * 由此后本设备的视频提交等，*kept 是它的去处：新登记的这一项溢出槽是空的，所以
 * 待等表满时这个点总能记为溢出点；只有 sync_object 为 0 时无从记下（*kept 为
 * VIDEO_PAGING_KEPT_LOST，调用方不让 sync_object 为 0 的点走到这里）。表满时不
 * 登记、不记点，写一行原因：经它的映射读不到分页队列的已完成值，在映射里 CPU 等
 * 分页点，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS（video_map_sync_paging）命令
 * 缓冲自身的点由调用方同样有上限地 CPU 等。 */
static bool
video_paging_queue_add(const void *dev, uint32_t sync_object,
                       volatile uint64_t *cpu_va, uint64_t point,
                       enum video_paging_kept *kept)
{
   static unsigned full_logs;
   bool added = false;
   unsigned n;

   *kept = VIDEO_PAGING_KEPT_TABLE;

   simple_mtx_lock(&video_paging_lock);
   /* 新的一项带上本设备已有的设备丢失记号。 */
   const bool lost = video_paging_dev_lost_locked(dev);

   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      struct video_paging_queue *q = &video_paging_queues[i];

      if (q->cpu_va == NULL) {
         *q = (struct video_paging_queue){
            .dev = dev, .sync_object = sync_object, .cpu_va = cpu_va,
            .lost = lost,
         };
         added = true;
         break;
      }
   }
   if (added && point != 0u)
      *kept = video_paging_keep_locked(dev, sync_object, cpu_va, point);
   simple_mtx_unlock(&video_paging_lock);

   if (!added && video_log_now(&full_logs, &n))
      mesa_loge("video: paging queue table full, this command buffer and maps "
                "through it wait for their paging fence on the CPU for up to "
                "%u ms (object=video cmdbuf field=hSyncObject value=0x%X "
                "capacity=%u) (%u times)",
                (unsigned)PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS,
                (unsigned)sync_object, (unsigned)VIDEO_PAGING_QUEUES_MAX, n);
   return added;
}

/* 摘掉命令缓冲的分页队列与它的待等记录；这是本设备最后一个分页队列时，本设备的
 * 待等记录全部删掉。在拆分页队列之前调用。这一项的溢出点若属于别的栅栏且没有
 * 完成，改记到本设备其余的分页队列项上（待等表 → 溢出槽 → 设备丢失）设备丢失
 * 记号在其余的项上都有，摘掉一项不丢；摘掉最后一项时随之清除。 */
static void
video_paging_queue_remove(const void *dev, uint32_t sync_object)
{
   static unsigned keep_logs[3];
   struct pan_wddm_kmod_video_paging_rec moved = { 0 };
   enum video_paging_kept kept = VIDEO_PAGING_KEPT_TABLE;

   simple_mtx_lock(&video_paging_lock);
   struct video_paging_queue *q = video_paging_queue_find_locked(dev, sync_object);

   if (q != NULL) {
      const struct pan_wddm_fence f = {
         .handle = q->overflow.handle, .cpu_va = q->overflow.cpu_va,
      };

      if (q->overflow.point != 0u && q->overflow.handle != sync_object &&
          pan_wddm_fence_read(&f) < q->overflow.point)
         moved = q->overflow;
      *q = (struct video_paging_queue){ 0 };
   }
   pan_wddm_kmod_video_paging_forget(&video_paging_set, dev, sync_object);
   if (!video_paging_dev_has_queue_locked(dev))
      pan_wddm_kmod_video_paging_forget(&video_paging_set, dev, 0u);
   else if (moved.point != 0u)
      kept = video_paging_keep_locked(dev, moved.handle, moved.cpu_va,
                                      moved.point);
   simple_mtx_unlock(&video_paging_lock);

   video_paging_keep_log(kept, moved.handle, moved.cpu_va, moved.point,
                         "cmdbuf-destroy", keep_logs);
}

/* 视频上下文建成：占一格计数。表满时不计数，拆上下文时也就没有汇总行。 */
static void
video_paging_ctx_add(const void *dev, uint64_t hcontext)
{
   static unsigned full_logs;
   bool added = false;
   unsigned n;

   simple_mtx_lock(&video_paging_lock);
   struct video_paging_ctx_stats *s = video_paging_ctx_find_locked(NULL, 0u);

   if (s != NULL) {
      *s = (struct video_paging_ctx_stats){ .dev = dev, .hcontext = hcontext };
      added = true;
   }
   simple_mtx_unlock(&video_paging_lock);

   if (!added && video_log_now(&full_logs, &n))
      mesa_loge("video: paging wait counter table full, no summary line for "
                "this video context (object=video context field=hcontext "
                "value=0x%" PRIX64 " capacity=%u) (%u times)", hcontext,
                (unsigned)VIDEO_PAGING_CTX_MAX, n);
}

/* 视频上下文拆之前：写一行汇总并放掉那一格。 */
static void
video_paging_ctx_remove(const void *dev, uint64_t hcontext)
{
   struct video_paging_ctx_stats copy = { 0 };
   bool found = false;

   simple_mtx_lock(&video_paging_lock);
   struct video_paging_ctx_stats *s = video_paging_ctx_find_locked(dev, hcontext);

   if (s != NULL) {
      copy = *s;
      *s = (struct video_paging_ctx_stats){ 0 };
      found = true;
   }
   simple_mtx_unlock(&video_paging_lock);

   if (found)
      mesa_logi("video: paging waits before video submits on this context: "
                "gpu=%u cpu-fallback=%u cpu-timeout=%u unusable-record=%u "
                "not-submitted=%u (object=video context field=hcontext "
                "value=0x%" PRIX64 ")",
                copy.gpu_waits, copy.cpu_waits, copy.cpu_timeouts, copy.failed,
                copy.refused, hcontext);
}

/* 按上下文句柄找建它的 kmod 设备。前端只持有上下文句柄（不认 kmod 设备），结果
 * 读回经这一项回到设备上；登记表就是上面那张上下文计数表，上下文建成时占一格、
 * 拆时放掉，设备销毁时摘掉该设备的各格。没有这一项（句柄为 0、上下文已拆或表满
 * 时没登记）回 NULL。
 * 上下文句柄只在一台设备内唯一：两种回调传输的句柄是每台设备各自从 1编的
 * 槽位号，同一进程两台设备的上下文可以同号。同号的格属于不同设备时无法判定
 * 是哪一台，回 NULL 并置 *ambiguous，不按先找到的那台发。 */
static struct pan_kmod_dev *
video_paging_ctx_dev(uint64_t hcontext, bool *ambiguous)
{
   struct pan_kmod_dev *dev = NULL;
   uint32_t i;

   *ambiguous = false;
   if (hcontext == 0u)
      return NULL;
   simple_mtx_lock(&video_paging_lock);
   for (i = 0; i < VIDEO_PAGING_CTX_MAX; i++) {
      if (video_paging_ctx[i].hcontext != hcontext ||
          video_paging_ctx[i].dev == NULL)
         continue;
      if (dev == NULL) {
         dev = (struct pan_kmod_dev *)(uintptr_t)video_paging_ctx[i].dev;
      } else if ((const void *)dev != video_paging_ctx[i].dev) {
         dev = NULL;
         *ambiguous = true;
         break;
      }
   }
   simple_mtx_unlock(&video_paging_lock);
   return dev;
}

/* 视频映射的两个分页点记在哪里（video_paging_note_map 的结果）。 */
enum video_map_paging {
   VIDEO_MAP_PAGING_KEPT = 0,       /* 都记下了（待等表或溢出槽），映射可以返回 */
   VIDEO_MAP_PAGING_LOST,           /* 有一个点无从确认，本设备已记上设备丢失 */
   VIDEO_MAP_PAGING_UNREGISTERED,   /* sync_object 不是本设备登记的分页队列 */
};

/* 视频映射的分页点：再驻留的点（进程 VM 的分页栅栏，pin_point 为 0 表示没有）与
 * 映射的点（sync_object 那个分页队列的栅栏，map_point 为 0 表示没有）。
 * sync_object 是本设备登记的命令缓冲分页队列时，两个点按
 * video_paging_keep_locked 的次序记下（待等表 → 溢出槽 → 设备丢失），不等待；
 * kept[0]、kept[1] 分别是两个点的去处，*out_cpu_va 是分页队列的已完成值映射，供
 * 锁外写原因行。查分页队列项与记点在同一段锁里做：中间放开锁的话，分页队列可能
 * 在两步之间拆掉，留下一条已完成值映射失效的记录。 */
static enum video_map_paging
video_paging_note_map(const void *dev, uint32_t sync_object, uint64_t map_point,
                      const struct pan_wddm_fence *pin_fence, uint64_t pin_point,
                      enum video_paging_kept kept[2],
                      volatile uint64_t **out_cpu_va)
{
   enum video_map_paging r = VIDEO_MAP_PAGING_UNREGISTERED;

   kept[0] = VIDEO_PAGING_KEPT_TABLE;
   kept[1] = VIDEO_PAGING_KEPT_TABLE;
   *out_cpu_va = NULL;

   simple_mtx_lock(&video_paging_lock);
   const struct video_paging_queue *q =
      sync_object != 0u ? video_paging_queue_find_locked(dev, sync_object)
                        : NULL;
   if (q != NULL) {
      *out_cpu_va = q->cpu_va;
      if (pin_point != 0u)
         kept[0] = video_paging_keep_locked(dev, pin_fence->handle,
                                            pin_fence->cpu_va, pin_point);
      if (map_point != 0u)
         kept[1] = video_paging_keep_locked(dev, sync_object, q->cpu_va,
                                            map_point);
      r = kept[0] == VIDEO_PAGING_KEPT_LOST || kept[1] == VIDEO_PAGING_KEPT_LOST
             ? VIDEO_MAP_PAGING_LOST
             : VIDEO_MAP_PAGING_KEPT;
   }
   simple_mtx_unlock(&video_paging_lock);
   return r;
}

/* CPU 等一组分页点，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS（整组共用一个截止时刻，
 * 按 PAN_WDDM_VIDEO_PAGING_MAX 个一批等）。回 pan_wddm_fence_wait_from_cpu 的返回
 * 值；超时、设备丢失与其它失败各写一行原因（effect 写等不到时的后果）。logs 是
 * 三个限频计数（超时、设备丢失、其它失败）。 */
static int
video_paging_cpu_wait(struct pan_kmod_dev *dev, uint32_t count,
                      const struct pan_wddm_fence *fences,
                      const uint64_t *points, uint64_t hcontext,
                      const char *effect, unsigned logs[3])
{
   const uint64_t abs_timeout = os_time_get_absolute_timeout(
      (uint64_t)PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS * 1000000ull);
   unsigned n;
   int r = 0;

   for (uint32_t off = 0; off < count && r == 0; off += PAN_WDDM_VIDEO_PAGING_MAX) {
      const uint32_t batch = MIN2(count - off, PAN_WDDM_VIDEO_PAGING_MAX);

      r = pan_wddm_fence_wait_from_cpu(dev, batch, fences + off, points + off,
                                       false, abs_timeout);
   }

   if (r == -ETIMEDOUT) {
      if (video_log_now(&logs[0], &n))
         mesa_loge("video: paging fence not reached within %u ms, %s "
                   "(object=paging fence field=point value=%" PRIu64
                   " current=%" PRIu64 " objects=%u hcontext=0x%" PRIX64
                   ") (%u times)",
                   (unsigned)PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS, effect,
                   points[0], pan_wddm_fence_read(&fences[0]), (unsigned)count,
                   hcontext, n);
   } else if (r == -ENODEV) {
      if (video_log_now(&logs[1], &n))
         mesa_loge("video: CPU wait for paging fences found the device "
                   "removed, %s (object=paging fence field=point value=%"
                   PRIu64 " current=%" PRIu64 " objects=%u hcontext=0x%" PRIX64
                   ") (%u times)", effect, points[0],
                   pan_wddm_fence_read(&fences[0]), (unsigned)count, hcontext,
                   n);
   } else if (r != 0) {
      if (video_log_now(&logs[2], &n))
         mesa_loge("video: CPU wait for paging fences failed, %s "
                   "(object=paging fence field=point value=%" PRIu64
                   " current=%" PRIu64 " objects=%u ret=%d hcontext=0x%" PRIX64
                   ") (%u times)", effect, points[0],
                   pan_wddm_fence_read(&fences[0]), (unsigned)count, r,
                   hcontext, n);
   }
   return r;
}

/* GPU 等一组分页点，按 PAN_WDDM_VIDEO_PAGING_MAX 个一批排；回第一个失败的返回值。 */
static int
video_paging_gpu_wait(struct pan_kmod_dev *dev, uint64_t hcontext,
                      uint32_t count, const struct pan_wddm_fence *fences,
                      const uint64_t *points)
{
   int r = 0;

   for (uint32_t off = 0; off < count && r == 0; off += PAN_WDDM_VIDEO_PAGING_MAX) {
      const uint32_t batch = MIN2(count - off, PAN_WDDM_VIDEO_PAGING_MAX);

      r = pan_wddm_fence_wait_from_gpu(dev, hcontext, batch, fences + off,
                                       points + off);
   }
   return r;
}

/* 提交之前：取本设备尚未完成的分页点（待等表的记录与分页队列项的溢出点），在
 * hcontext 上 GPU 等齐；排不上时 CPU 等。已完成的记录删掉、溢出点清掉。计数记到
 * hcontext 那一格。回 0 时可以提交；回负值时不提交（判定见
 * pan_wddm_kmod_video_paging_status）-ENODEV 为设备丢失，其余为提交失败。不提交
 * 时没有确认完成的记录与溢出点留着，下一次提交再等。取点失败的记录删掉，本设备
 * 记上设备丢失（此后每次提交都回 -ENODEV）。 */
static int
video_paging_sync_before_submit(struct pan_kmod_dev *dev, uint64_t hcontext)
{
   static const char not_submitted[] = "the video job is not submitted";
   static unsigned gpu_fail_logs;
   static unsigned gpu_lost_logs;
   static unsigned unusable_logs;
   static unsigned lost_logs;
   static unsigned cpu_logs[3];
   struct pan_wddm_fence fences[VIDEO_PAGING_WAIT_MAX];
   uint64_t points[VIDEO_PAGING_WAIT_MAX];
   uint32_t count = 0;
   uint32_t failed = 0;
   bool lost_kept = true;
   unsigned n;

   simple_mtx_lock(&video_paging_lock);
   uint32_t i = 0;
   while (i < video_paging_set.count) {
      const struct pan_wddm_kmod_video_paging_rec *rec = &video_paging_set.recs[i];

      if (rec->dev != dev) {
         i++;
         continue;
      }

      const struct pan_wddm_fence f = { .handle = rec->handle, .cpu_va = rec->cpu_va };
      const bool ok = rec->handle != 0u && rec->cpu_va != NULL;
      const uint64_t completed = ok ? pan_wddm_fence_read(&f) : 0u;

      switch (pan_wddm_kmod_video_paging_action(ok, rec->point, completed)) {
      case PAN_WDDM_VIDEO_PAGING_GPU_WAIT:
         fences[count] = f;
         points[count] = rec->point;
         count++;
         i++;
         break;
      case PAN_WDDM_VIDEO_PAGING_SKIP_FAILED:
         failed++;
         pan_wddm_kmod_video_paging_drop(&video_paging_set, i);
         break;
      case PAN_WDDM_VIDEO_PAGING_SKIP:
         pan_wddm_kmod_video_paging_drop(&video_paging_set, i);
         break;
      }
   }
   /* 溢出点：读到已完成就清掉，其余与表里的记录一起等。溢出槽只收句柄与映射都
    * 有效的点，不会取点失败。 */
   for (uint32_t k = 0; k < VIDEO_PAGING_QUEUES_MAX; k++) {
      struct video_paging_queue *q = &video_paging_queues[k];
      const struct pan_wddm_fence f = {
         .handle = q->overflow.handle, .cpu_va = q->overflow.cpu_va,
      };

      if (q->dev != dev || q->cpu_va == NULL || q->overflow.point == 0u)
         continue;
      if (pan_wddm_fence_read(&f) >= q->overflow.point) {
         q->overflow = (struct pan_wddm_kmod_video_paging_rec){ 0 };
         continue;
      }
      fences[count] = f;
      points[count] = q->overflow.point;
      count++;
   }
   if (failed != 0u)
      lost_kept = video_paging_dev_set_lost_locked(dev);
   const bool lost = video_paging_dev_lost_locked(dev) || failed != 0u;
   simple_mtx_unlock(&video_paging_lock);

   if (failed != 0u && video_log_now(&unusable_logs, &n))
      mesa_loge("video: paging record without a readable fence dropped, its "
                "paging operation cannot be confirmed complete, %s and video "
                "submits of this device report a lost device%s "
                "(object=paging fence field=records value=%u hcontext=0x%"
                PRIX64 ") (%u times)", not_submitted,
                lost_kept ? "" : " (no video paging queue of this device to "
                                 "keep the mark, only this submit)",
                (unsigned)failed, hcontext, n);
   if (lost && video_log_now(&lost_logs, &n))
      mesa_loge("video: a paging point of this device cannot be confirmed "
                "complete, %s, reported as a lost device (object=video paging "
                "queue field=lost value=1 hcontext=0x%" PRIX64 ") (%u times)",
                not_submitted, hcontext, n);

   bool gpu = false, cpu = false;
   int gpu_ret = 0, cpu_ret = 0;

   /* 按设备丢失处理时反正不提交，不在这里等。 */
   if (count != 0u && !lost) {
      gpu_ret = video_paging_gpu_wait(dev, hcontext, count, fences, points);

      switch (pan_wddm_kmod_video_paging_after_gpu_wait(gpu_ret)) {
      case PAN_WDDM_VIDEO_PAGING_GPU_QUEUED:
         gpu = true;
         break;
      case PAN_WDDM_VIDEO_PAGING_DEVICE_LOST:
         if (video_log_now(&gpu_lost_logs, &n))
            mesa_loge("video: GPU wait for paging fences found the device "
                      "removed, %s (object=paging fence field=point value=%"
                      PRIu64 " current=%" PRIu64 " objects=%u ret=%d "
                      "hcontext=0x%" PRIX64 ") (%u times)", not_submitted,
                      points[0], pan_wddm_fence_read(&fences[0]),
                      (unsigned)count, gpu_ret, hcontext, n);
         break;
      case PAN_WDDM_VIDEO_PAGING_CPU_WAIT:
         cpu = true;
         if (video_log_now(&gpu_fail_logs, &n))
            mesa_loge("video: GPU wait for paging fences failed, waiting on "
                      "the CPU for up to %u ms (object=paging fence field=point "
                      "value=%" PRIu64 " objects=%u ret=%d hcontext=0x%" PRIX64
                      ") (%u times)", (unsigned)PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS,
                      points[0], (unsigned)count, gpu_ret, hcontext, n);
         cpu_ret = video_paging_cpu_wait(dev, count, fences, points, hcontext,
                                         not_submitted, cpu_logs);
         break;
      }
   }

   const int status = pan_wddm_kmod_video_paging_status(lost, failed, gpu_ret,
                                                        cpu_ret);

   if (!gpu && !cpu && failed == 0u && status == 0)
      return 0;

   simple_mtx_lock(&video_paging_lock);
   struct video_paging_ctx_stats *s = video_paging_ctx_find_locked(dev, hcontext);
   if (s != NULL) {
      s->gpu_waits += gpu ? 1u : 0u;
      s->cpu_waits += cpu ? 1u : 0u;
      s->cpu_timeouts += cpu_ret == -ETIMEDOUT ? 1u : 0u;
      s->failed += failed;
      s->refused += status != 0 ? 1u : 0u;
   }
   simple_mtx_unlock(&video_paging_lock);
   return status;
}

void
pan_wddm_kmod_video_note_paging(struct pan_kmod_dev *dev,
                                const struct pan_wddm_fence *fence,
                                uint64_t point)
{
   static unsigned keep_logs[3];
   enum video_paging_kept kept;

   if (dev == NULL || fence == NULL || point == 0u)
      return;

   /* 判断本设备有无分页队列项与记点在同一段锁里做：中间放开锁的话，最后一个分页
    * 队列可能在两步之间拆掉又重建，记号会落到无关的新项上。锁里不等待。 */
   simple_mtx_lock(&video_paging_lock);
   if (!video_paging_dev_has_queue_locked(dev)) {
      simple_mtx_unlock(&video_paging_lock);
      return;
   }
   kept = video_paging_keep_locked(dev, fence->handle, fence->cpu_va, point);
   simple_mtx_unlock(&video_paging_lock);

   video_paging_keep_log(kept, fence->handle, fence->cpu_va, point, "note",
                         keep_logs);
}

void
pan_wddm_kmod_video_forget_paging_fence(struct pan_kmod_dev *dev,
                                        uint32_t handle)
{
   if (dev == NULL || handle == 0u)
      return;

   simple_mtx_lock(&video_paging_lock);
   pan_wddm_kmod_video_paging_forget(&video_paging_set, dev, handle);
   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      struct video_paging_queue *q = &video_paging_queues[i];

      if (q->dev == dev && q->overflow.point != 0u &&
          q->overflow.handle == handle)
         q->overflow = (struct pan_wddm_kmod_video_paging_rec){ 0 };
   }
   simple_mtx_unlock(&video_paging_lock);
}

/* ---- 建拆视频上下文 ---- */

int
pan_wddm_kmod_video_create_context_node(struct pan_kmod_dev *dev,
                                        uint32_t node_ordinal, uint32_t unit,
                                        uint64_t *out_hcontext)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   RKG_VID_CTX_PRIV priv;
   D3DKMT_CREATECONTEXTVIRTUAL cc;
   UINT affinity = 1;   /* 系统上下文实测值（建组同一段的重试形态） */
   NTSTATUS nt;

   if (out_hcontext)
      *out_hcontext = 0;

   if (!pan_wddm_kmod_video_ctx_args_ok(node_ordinal, unit,
                                         (uint32_t)sizeof(RKG_VID_CTX_PRIV))) {
      mesa_loge("video: video context arguments mismatch (object=video context "
                "field=NodeOrdinal value=%u field=Unit value=%u "
                "field=PrivateDriverDataSize value=%u)",
                (unsigned)node_ordinal, (unsigned)unit,
                (unsigned)sizeof(RKG_VID_CTX_PRIV));
      return -EINVAL;
   }

   /* 内核回填的 DmaBufferPrivateDataSize 本入口不取；提交私有数据的大小由
    * pan_wddm_kmod_video_submit 按 RKG_VID_SUB_PRIV_SIZE 核。 */
   for (;;) {
      memset(&cc, 0, sizeof(cc));
      cc.hDevice = wdev->hDevice;
      cc.NodeOrdinal = node_ordinal;
      cc.EngineAffinity = affinity;
      cc.Flags.Value = 0;
      pan_wddm_kmod_video_fill_ctx_priv_unit(&priv, unit);
      cc.pPrivateDriverData = &priv;
      cc.PrivateDriverDataSize = (UINT)sizeof(priv);
      cc.ClientHint = D3DKMT_CLIENTHINT_UNKNOWN;
      nt = PAN_WDDM_CALL(wdev, create_context_virtual, &cc, out_hcontext);
      if (nt == VIDEO_NT_INVALID_PARAM && affinity == 1) {
         affinity = 0;
         continue;
      }
      break;
   }

   if (nt != 0) {
      mesa_loge("video: create video context failed (object=video context "
                "field=NodeOrdinal value=%u unit=%u nt=0x%08lX)",
                (unsigned)node_ordinal, (unsigned)unit,
                (unsigned long)(uint32_t)nt);
      if (out_hcontext)
         *out_hcontext = 0;
      return -1;
   }
   if (out_hcontext)
      video_paging_ctx_add(dev, *out_hcontext);
   return 0;
}

void
pan_wddm_kmod_video_destroy_context(struct pan_kmod_dev *dev, uint64_t hcontext)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   NTSTATUS nt;

   if (hcontext == 0)
      return;

   video_paging_ctx_remove(dev, hcontext);
   nt = PAN_WDDM_CALL(wdev, destroy_context, hcontext);
   if (nt != 0)
      mesa_loge("video: destroy video context failed (object=video context "
                "field=hcontext value=0x%" PRIX64 " nt=0x%08lX)", hcontext,
                (unsigned long)(uint32_t)nt);
}

/* ---- 命令缓冲：一块 64 KiB，映射与释放 ---- */

int
pan_wddm_kmod_video_cmdbuf_create(struct pan_kmod_dev *dev,
                                  struct pan_wddm_kmod_video_cmdbuf *out)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   RKG_ALLOC_PRIV2 priv;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DKMT_CREATEPAGINGQUEUE pq;
   D3DKMT_CREATEALLOCATION ca;
   D3DDDI_MAPGPUVIRTUALADDRESS m;
   D3DKMT_LOCK2 l;
   NTSTATUS nt;

   memset(out, 0, sizeof(*out));

   /* 1. 分页队列（映射与等待的同步对象载体） */
   memset(&pq, 0, sizeof(pq));
   pq.hDevice = wdev->hDevice;
   pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
   pq.PhysicalAdapterIndex = 0;
   nt = PAN_WDDM_CALL(wdev, create_paging_queue, &pq);
   if (nt != 0 || pq.hPagingQueue == 0 || pq.FenceValueCPUVirtualAddress == NULL) {
      mesa_loge("video: create command buffer paging queue failed (object=video "
                "cmdbuf field=hPagingQueue value=0x%X nt=0x%08lX)",
                (unsigned)pq.hPagingQueue, (unsigned long)(uint32_t)nt);
      return -1;
   }
   out->paging_queue = (uint32_t)pq.hPagingQueue;
   out->sync_object = (uint32_t)pq.hSyncObject;

   /* 2. 一块 64 KiB 的分配（RKG_ALLOC_PRIV2 带请求尺寸） */
   memset(&priv, 0, sizeof(priv));
   priv.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv.Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   priv.Base.Label = 0;   /* 只作诊断，命令缓冲没有用途标签 */
   priv.Size = PAN_WDDM_VIDEO_CMD_BYTES;
   priv.Alignment = 0;    /* 0 = 4 KiB */
   memset(&ai, 0, sizeof(ai));
   ai.pPrivateDriverData = &priv;
   ai.PrivateDriverDataSize = (UINT)sizeof(priv);
   memset(&ca, 0, sizeof(ca));
   ca.hDevice = wdev->hDevice;
   ca.NumAllocations = 1;
   ca.pAllocationInfo2 = &ai;
   nt = PAN_WDDM_CALL(wdev, create_allocation2, &ca);
   if (nt != 0 || ai.hAllocation == 0) {
      mesa_loge("video: create command buffer allocation (%u bytes) failed "
                "(object=video cmdbuf field=hAllocation value=0x%X size=%u "
                "nt=0x%08lX)", (unsigned)PAN_WDDM_VIDEO_CMD_BYTES,
                (unsigned)ai.hAllocation, (unsigned)PAN_WDDM_VIDEO_CMD_BYTES,
                (unsigned long)(uint32_t)nt);
      goto fail_queue;
   }
   out->allocation = (uint32_t)ai.hAllocation;

   /* 3. 映射 GPU 虚拟地址（BaseAddress 填 0，让 VidMm 选址） */
   memset(&m, 0, sizeof(m));
   m.hPagingQueue = (D3DKMT_HANDLE)out->paging_queue;
   m.hAllocation = (D3DKMT_HANDLE)out->allocation;
   m.SizeInPages = PAN_WDDM_VIDEO_CMD_BYTES / 4096u;
   m.Protection.Write = 1;
   m.DriverProtection = RKG_PROT_NOEXEC;
   nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, &m);
   if ((nt != 0 && nt != VIDEO_NT_PENDING) || m.VirtualAddress == 0) {
      mesa_loge("video: map command buffer GPU VA failed (object=video cmdbuf "
                "field=VirtualAddress value=0x%" PRIX64 " size_in_pages=%u "
                "nt=0x%08lX)", (uint64_t)m.VirtualAddress,
                (unsigned)m.SizeInPages, (unsigned long)(uint32_t)nt);
      goto fail_alloc;
   }
   out->gpu_va = (uint64_t)m.VirtualAddress;

   /* 映射可能只排进了分页队列（STATUS_PENDING）PagingFenceValue 到点之前页表项
    * 还没有写好。用到这个地址的只有此后的视频提交（SubmitCommand 的 Commands），
    * 下面的 Lock2 是 CPU 访问，不经 GPU 页表，所以这里不等，第 5 步把点交给提交
    * 之前的分页等待。点没有可等的同步对象时建命令缓冲失败。 */
   if (m.PagingFenceValue != 0u && out->sync_object == 0u) {
      mesa_loge("video: create command buffer refused, the map paging fence "
                "value has no synchronization object to wait on (object=video "
                "cmdbuf field=hSyncObject value=0x0 PagingFenceValue=%" PRIu64
                ")", (uint64_t)m.PagingFenceValue);
      goto fail_alloc;
   }

   /* 4. Lock2 拿到 CPU 指针并清零：单元不读它，清零只为让内容确定 */
   memset(&l, 0, sizeof(l));
   l.hDevice = wdev->hDevice;
   l.hAllocation = (D3DKMT_HANDLE)out->allocation;
   nt = PAN_WDDM_CALL(wdev, lock2, &l);
   if (nt != 0 || l.pData == NULL) {
      mesa_loge("video: lock command buffer failed (object=video cmdbuf field="
                "hAllocation value=0x%X nt=0x%08lX)", (unsigned)out->allocation,
                (unsigned long)(uint32_t)nt);
      goto fail_alloc;
   }
   out->cpu = l.pData;
   memset(out->cpu, 0, PAN_WDDM_VIDEO_CMD_BYTES);
   out->size = PAN_WDDM_VIDEO_CMD_BYTES;

   /* 5. 登记分页队列：经它的视频映射把分页点记进待等表，由视频提交 GPU 等。命令
    *    缓冲自身映射的分页点在登记的同一段锁里记下，同样由此后本设备的视频提交
    *    等，这里不等待。 */
   {
      static unsigned keep_logs[3];
      static unsigned lost_logs;
      static unsigned cpu_logs[3];
      const uint64_t point = (uint64_t)m.PagingFenceValue;
      volatile uint64_t *pq_cpu_va =
         (volatile uint64_t *)pq.FenceValueCPUVirtualAddress;
      enum video_paging_kept kept;
      unsigned n;

      if (video_paging_queue_add(dev, out->sync_object, pq_cpu_va, point,
                                 &kept)) {
         video_paging_keep_log(kept, out->sync_object, pq_cpu_va, point,
                               "cmdbuf-create", keep_logs);
         if (kept != VIDEO_PAGING_KEPT_LOST && kept != VIDEO_PAGING_KEPT_NOWHERE)
            return 0;
         /* 摘掉刚登记的一项；本设备的设备丢失记号随最后一项清除，否则留在其余
          * 项上：那个点无从确认，与映射一侧的处理相同。 */
         video_paging_queue_remove(dev, out->sync_object);
         if (video_log_now(&lost_logs, &n))
            mesa_loge("video: create command buffer refused, the map paging "
                      "point cannot be kept for the next video submit "
                      "(object=video cmdbuf field=PagingFenceValue value=%"
                      PRIu64 " hSyncObject=0x%X) (%u times)", point,
                      (unsigned)out->sync_object, n);
         goto fail_lock;
      }

      /* 分页队列表满、没有登记：提交之前的等待读不到这个分页队列的已完成值，
       * 在这里 CPU 等，上限 PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS；超时或失败时建
       * 命令缓冲失败（原因行由 video_paging_cpu_wait 写）。 */
      if (point != 0u) {
         const struct pan_wddm_fence f = {
            .handle = out->sync_object, .cpu_va = pq_cpu_va,
         };

         if (video_paging_cpu_wait(dev, 1, &f, &point, 0u,
                                   "the video command buffer is not created",
                                   cpu_logs) != 0)
            goto fail_lock;
      }
      return 0;
   }

fail_lock:
   {
      D3DKMT_UNLOCK2 u = { 0 };
      u.hDevice = wdev->hDevice;
      u.hAllocation = (D3DKMT_HANDLE)out->allocation;
      (void)PAN_WDDM_CALL(wdev, unlock2, &u);
   }
fail_alloc:
   {
      D3DKMT_DESTROYALLOCATION2 da = { 0 };
      uint32_t h = out->allocation;
      da.hDevice = wdev->hDevice;
      da.phAllocationList = (const D3DKMT_HANDLE *)&h;
      da.AllocationCount = 1;
      (void)PAN_WDDM_CALL(wdev, destroy_allocation2, &da, 0);
   }
   out->allocation = 0;
   out->gpu_va = 0;
   out->cpu = NULL;
   out->size = 0;
fail_queue:
   {
      D3DDDI_DESTROYPAGINGQUEUE dq = { 0 };
      dq.hPagingQueue = (D3DKMT_HANDLE)out->paging_queue;
      (void)PAN_WDDM_CALL(wdev, destroy_paging_queue, &dq);
   }
   out->paging_queue = 0;
   out->sync_object = 0;
   return -1;
}

void
pan_wddm_kmod_video_cmdbuf_destroy(struct pan_kmod_dev *dev,
                                   struct pan_wddm_kmod_video_cmdbuf *cmdbuf)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   NTSTATUS nt;

   if (!cmdbuf)
      return;

   if (cmdbuf->cpu != NULL && cmdbuf->allocation != 0) {
      D3DKMT_UNLOCK2 u = { 0 };
      u.hDevice = wdev->hDevice;
      u.hAllocation = (D3DKMT_HANDLE)cmdbuf->allocation;
      (void)PAN_WDDM_CALL(wdev, unlock2, &u);
      cmdbuf->cpu = NULL;
   }

   if (cmdbuf->allocation != 0) {
      D3DKMT_DESTROYALLOCATION2 da = { 0 };
      uint32_t h = cmdbuf->allocation;
      da.hDevice = wdev->hDevice;
      da.phAllocationList = (const D3DKMT_HANDLE *)&h;
      da.AllocationCount = 1;
      nt = PAN_WDDM_CALL(wdev, destroy_allocation2, &da, 0);
      if (nt != 0)
         mesa_loge("video: destroy command buffer allocation failed "
                   "(object=video cmdbuf field=hAllocation value=0x%X "
                   "nt=0x%08lX)", (unsigned)cmdbuf->allocation,
                   (unsigned long)(uint32_t)nt);
      cmdbuf->allocation = 0;
      cmdbuf->gpu_va = 0;
      cmdbuf->size = 0;
   }

   if (cmdbuf->paging_queue != 0) {
      D3DDDI_DESTROYPAGINGQUEUE dq = { 0 };

      /* 拆之前摘掉登记与待等记录：拆之后已完成值的映射不再可读。 */
      video_paging_queue_remove(dev, cmdbuf->sync_object);
      dq.hPagingQueue = (D3DKMT_HANDLE)cmdbuf->paging_queue;
      nt = PAN_WDDM_CALL(wdev, destroy_paging_queue, &dq);
      if (nt != 0)
         mesa_loge("video: destroy command buffer paging queue failed "
                   "(object=video cmdbuf field=hPagingQueue value=0x%X "
                   "nt=0x%08lX)", (unsigned)cmdbuf->paging_queue,
                   (unsigned long)(uint32_t)nt);
      cmdbuf->paging_queue = 0;
      cmdbuf->sync_object = 0;
   }
}

/* ---- 视频监视栅栏：建与拆（全部用 pan_wddm_fence_*） ---- */

int
pan_wddm_kmod_video_fence_create(struct pan_kmod_dev *dev,
                                 struct pan_wddm_fence *out)
{
   return pan_wddm_fence_create(dev, 0, out);
}

void
pan_wddm_kmod_video_fence_destroy(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence)
{
   int32_t nt;

   if (!fence || fence->handle == 0)
      return;

   nt = pan_wddm_fence_destroy(dev, fence);
   if (nt != 0)
      mesa_loge("video: destroy video fence failed (object=video fence "
                "field=handle value=0x%X nt=0x%08lX)", (unsigned)fence->handle,
                (unsigned long)(uint32_t)nt);
}

/* ---- 32 位映射与提交 ---- */

/* 活着的视频映射登记表（规则见 pan_wddm_kmod_video.h 的
 * pan_wddm_kmod_video_va_table）。表是进程级的，用一把锁串行化：视频映射的键
 * 带设备，各设备的条目互不相干。每条同时记着映射的分配句柄：钉住与解除钉住
 * 都按分配句柄，解映射只有 GPU 地址，摘掉这一条时带出句柄去解除钉住。表按需
 * 增长，同时活着的映射数没有固定上限。映射没解除就销毁设备时，设备销毁的路径
 * 摘掉本设备的条目（pan_wddm_kmod_video_dev_destroyed，只删簿记）进程结束时
 * 表随进程一起释放。 */
static simple_mtx_t video_va_lock = SIMPLE_MTX_INITIALIZER;
static struct pan_wddm_kmod_video_va_table video_va_table;

/* 登记一条映射。失败（内存不足）时 *out_count 带出登记前表里的条数，写日志用。 */
static bool
video_va_add(const void *dev, uint64_t va, uint64_t size, uint32_t alloc,
             uint32_t *out_count)
{
   bool ok;

   simple_mtx_lock(&video_va_lock);
   ok = pan_wddm_kmod_video_va_add(&video_va_table, dev, va, size, alloc);
   *out_count = video_va_table.count;
   simple_mtx_unlock(&video_va_lock);
   return ok;
}

static enum pan_wddm_kmod_video_va_take
video_va_take(const void *dev, uint64_t va, uint64_t size, uint64_t *out_recorded,
              uint32_t *out_alloc)
{
   enum pan_wddm_kmod_video_va_take ret;

   simple_mtx_lock(&video_va_lock);
   ret = pan_wddm_kmod_video_va_take(&video_va_table, dev, va, size,
                                     out_recorded, out_alloc);
   simple_mtx_unlock(&video_va_lock);
   return ret;
}

pan_wddm_kmod_video_va_grow_fn
pan_wddm_kmod_video_set_va_grow(pan_wddm_kmod_video_va_grow_fn grow)
{
   pan_wddm_kmod_video_va_grow_fn old;

   simple_mtx_lock(&video_va_lock);
   old = video_va_table.grow;
   video_va_table.grow = grow;
   simple_mtx_unlock(&video_va_lock);
   return old;
}

/* 有等不到的在途作业的设备（规则见 pan_wddm_kmod_video.h 的
 * pan_wddm_kmod_video_stranded_set）。与登记表共用一把锁。 */
static struct pan_wddm_kmod_video_stranded_set video_stranded;

static bool
video_stranded_add(const void *dev)
{
   bool added;

   simple_mtx_lock(&video_va_lock);
   added = pan_wddm_kmod_video_stranded_add(&video_stranded, dev);
   simple_mtx_unlock(&video_va_lock);
   return added;
}

static bool
video_stranded_has(const void *dev)
{
   bool has;

   simple_mtx_lock(&video_va_lock);
   has = pan_wddm_kmod_video_stranded_has(&video_stranded, dev);
   simple_mtx_unlock(&video_va_lock);
   return has;
}

uint32_t
pan_wddm_kmod_video_dev_destroyed(struct pan_kmod_dev *dev)
{
   uint64_t first_va = 0;
   uint32_t first_alloc = 0;
   uint32_t dropped;
   bool stranded;

   if (dev == NULL)
      return 0;

   simple_mtx_lock(&video_va_lock);
   for (uint32_t i = 0; i < video_va_table.count; i++) {
      if (video_va_table.recs[i].dev == dev) {
         first_va = video_va_table.recs[i].va;
         first_alloc = video_va_table.recs[i].alloc;
         break;
      }
   }
   dropped = pan_wddm_kmod_video_va_drop_dev(&video_va_table, dev);
   stranded = pan_wddm_kmod_video_stranded_drop(&video_stranded, dev);
   simple_mtx_unlock(&video_va_lock);

   /* 一个设备只销毁一次，这一行每个设备至多一行，不限频。 */
   if (dropped != 0 || stranded)
      mesa_logw("video: device destroyed with %u live 32-bit video mapping(s) "
                "still recorded (object=kmod device %p field=records value=%u "
                "first BaseAddress=0x%" PRIX64 " first allocation=0x%X "
                "unwaitable-job=%d); the records are dropped without unpinning "
                "or freeing, the allocations and their addresses go with the "
                "device", (unsigned)dropped, (const void *)dev,
                (unsigned)dropped, first_va, (unsigned)first_alloc,
                stranded ? 1 : 0);
   return dropped;
}

/* 分页登记的三张表按设备摘掉（声明处有说明）。只删簿记，不读已完成值、不调
 * 内核。 */
void
pan_wddm_kmod_video_dev_paging_destroyed(struct pan_kmod_dev *dev)
{
   uint32_t queues = 0, contexts = 0;

   if (dev == NULL)
      return;

   simple_mtx_lock(&video_paging_lock);
   for (uint32_t i = 0; i < VIDEO_PAGING_QUEUES_MAX; i++) {
      if (video_paging_queues[i].dev == dev &&
          video_paging_queues[i].cpu_va != NULL) {
         video_paging_queues[i] = (struct video_paging_queue){ 0 };
         queues++;
      }
   }
   pan_wddm_kmod_video_paging_forget(&video_paging_set, dev, 0u);
   for (uint32_t i = 0; i < VIDEO_PAGING_CTX_MAX; i++) {
      if (video_paging_ctx[i].dev == dev && video_paging_ctx[i].hcontext != 0u) {
         video_paging_ctx[i] = (struct video_paging_ctx_stats){ 0 };
         contexts++;
      }
   }
   simple_mtx_unlock(&video_paging_lock);

   /* 一个设备只销毁一次，这一行每个设备至多一行，不限频。 */
   if (queues != 0 || contexts != 0)
      mesa_logw("video: device destroyed with %u video command buffer paging "
                "queue(s) and %u video context(s) still registered (object="
                "kmod device %p field=paging registrations value=%u/%u); the "
                "registrations are dropped without waiting", (unsigned)queues,
                (unsigned)contexts, (const void *)dev, (unsigned)queues,
                (unsigned)contexts);
}

/* 按起点整块释放一段 GPU 地址。结构只有 hAdapter、BaseAddress、Size 三项
 * [SDK: shared/d3dkmthk.h]。hAdapter 取设备的适配器句柄：直接调用
 * 内核的传输按它定位适配器；回调传输的设备上它是 0，那一路只把 BaseAddress
 * 与 Size 抄进运行时回调的结构 [SDK: um/d3dumddi.h]、按运行时设备
 * 句柄调用，不读 hAdapter（pan_wddm_xport_d3dddi.c 的
 * rt_free_gpu_virtual_address）。 */
static NTSTATUS
video_free_va(struct pan_wddm_kmod_dev *wdev, uint64_t va, uint64_t size)
{
   D3DKMT_FREEGPUVIRTUALADDRESS f;

   memset(&f, 0, sizeof(f));
   f.hAdapter = wdev->hAdapter;
   f.BaseAddress = (D3DGPU_VIRTUAL_ADDRESS)va;
   f.Size = (D3DGPU_SIZE_T)size;
   return PAN_WDDM_CALL(wdev, free_gpu_virtual_address, &f);
}

/* 映射已经成功、之后的步骤失败时收回地址：调用方拿不到地址，不收回就一直占着
 * 32 位窗口。step 是失败的那一步，写进日志。 */
static void
video_map_rollback(struct pan_wddm_kmod_dev *wdev,
                   struct pan_wddm_kmod_video_map_result *out, uint64_t bytes,
                   const char *step)
{
   NTSTATUS nt = video_free_va(wdev, out->gpu_va, bytes);

   if (nt != 0)
      mesa_loge("video: release GPU VA of a failed 32-bit map failed "
                "(object=video map field=BaseAddress value=0x%" PRIX64
                " size=%" PRIu64 " step=%s nt=0x%08lX)", out->gpu_va, bytes,
                step, (unsigned long)(uint32_t)nt);
   out->gpu_va = 0;
}

/* 映射返回之前处理它的两个分页点（再驻留的点与映射的点，见
 * video_paging_note_map）。回 0 时映射可以返回；回 -1 时映射失败，原因行已写，
 * 调用方解除钉住并收回地址。
 *   · sync_object 是本设备登记的命令缓冲分页队列：两个点记进待等表或溢出槽，由
 *     此后本设备的视频提交等，这里不等待。有一个点无从确认（溢出槽也都被别的
 *     未完成栅栏占着）时本设备已记上设备丢失，映射失败。
 *   · 映射有分页点而 sync_object 为 0：没有可等的对象，映射失败。
 *   · sync_object 不是登记的分页队列（分页队列表满时建的命令缓冲没有登记）读
 *     不到它的已完成值，不能交给提交之前的等待，在这里 CPU 等两个点，上限
 *     PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS；超时或失败时映射失败。 */
static int
video_map_sync_paging(struct pan_kmod_dev *dev, uint32_t allocation_handle,
                      uint32_t sync_object, uint64_t map_point,
                      const struct pan_wddm_fence *pin_fence, uint64_t pin_point)
{
   static unsigned pin_logs[3];
   static unsigned map_logs[3];
   static unsigned cpu_logs[3];
   static unsigned no_sync_logs;
   static unsigned unregistered_logs;
   enum video_paging_kept kept[2];
   volatile uint64_t *pq_cpu_va;
   unsigned n;

   if (map_point == 0u && pin_point == 0u)
      return 0;

   if (map_point != 0u && sync_object == 0u) {
      if (video_log_now(&no_sync_logs, &n))
         mesa_loge("video: map 32-bit refused, the map paging fence value has "
                   "no synchronization object to wait on (object=video map "
                   "field=sync_object value=0x0 allocation=0x%X "
                   "PagingFenceValue=%" PRIu64 ") (%u times)",
                   (unsigned)allocation_handle, map_point, n);
      return -1;
   }

   switch (video_paging_note_map(dev, sync_object, map_point, pin_fence,
                                 pin_point, kept, &pq_cpu_va)) {
   case VIDEO_MAP_PAGING_KEPT:
   case VIDEO_MAP_PAGING_LOST:
      video_paging_keep_log(kept[0], pin_fence->handle, pin_fence->cpu_va,
                            pin_point, "map-resident", pin_logs);
      video_paging_keep_log(kept[1], sync_object, pq_cpu_va, map_point, "map",
                            map_logs);
      if (kept[0] != VIDEO_PAGING_KEPT_LOST && kept[1] != VIDEO_PAGING_KEPT_LOST)
         return 0;
      mesa_loge("video: map 32-bit refused, a paging point of the map cannot "
                "be confirmed complete and this device reports a lost device "
                "(object=video map field=allocation value=0x%X "
                "sync_object=0x%X PagingFenceValue=%" PRIu64
                " resident_point=%" PRIu64 ")", (unsigned)allocation_handle,
                (unsigned)sync_object, map_point, pin_point);
      return -1;
   case VIDEO_MAP_PAGING_UNREGISTERED:
      break;
   }

   struct pan_wddm_fence fences[2];
   uint64_t points[2];
   uint32_t count = 0;

   if (pin_point != 0u) {
      fences[count] = *pin_fence;
      points[count] = pin_point;
      count++;
   }
   if (map_point != 0u) {
      /* 未登记的分页队列没有已完成值映射：cpu_va 为空，只经内核等。 */
      fences[count] = (struct pan_wddm_fence){ .handle = sync_object };
      points[count] = map_point;
      count++;
   }
   if (video_log_now(&unregistered_logs, &n))
      mesa_logw("video: map 32-bit through a synchronization object that is "
                "not a registered video paging queue of this device, waiting "
                "on the CPU for up to %u ms (object=video map "
                "field=sync_object value=0x%X allocation=0x%X "
                "PagingFenceValue=%" PRIu64 " resident_point=%" PRIu64
                ") (%u times)", (unsigned)PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS,
                (unsigned)sync_object, (unsigned)allocation_handle, map_point,
                pin_point, n);
   return video_paging_cpu_wait(dev, count, fences, points, 0u,
                                "the 32-bit video map is refused",
                                cpu_logs) == 0
             ? 0
             : -1;
}

int
pan_wddm_kmod_video_map(struct pan_kmod_dev *dev, uint32_t allocation_handle,
                        uint64_t size_in_bytes, uint32_t paging_queue,
                        uint32_t sync_object,
                        struct pan_wddm_kmod_video_map_result *out)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DDDI_MAPGPUVIRTUALADDRESS m;
   NTSTATUS nt;
   uint64_t pages;
   uint64_t bytes;

   memset(out, 0, sizeof(*out));

   if (allocation_handle == 0 || size_in_bytes == 0 || paging_queue == 0) {
      mesa_loge("video: map 32-bit refused (object=video map field=allocation "
                "value=0x%X size=%" PRIu64 " pq=0x%X)",
                (unsigned)allocation_handle, size_in_bytes,
                (unsigned)paging_queue);
      return -1;
   }

   pages = pan_wddm_kmod_video_size_to_pages(size_in_bytes);
   if (!pan_wddm_kmod_video_map_params_ok(pages)) {
      mesa_loge("video: map 32-bit size exceeds address range (object=video map "
                "field=SizeInPages value=%" PRIu64 " min=0x%" PRIX64
                " max=0x%" PRIX64 ")", pages,
                (uint64_t)PAN_WDDM_VIDEO_ADDR_MIN,
                (uint64_t)PAN_WDDM_VIDEO_ADDR_MAX);
      return -1;
   }

   memset(&m, 0, sizeof(m));
   m.hPagingQueue = (D3DKMT_HANDLE)paging_queue;
   m.hAllocation = (D3DKMT_HANDLE)allocation_handle;
   m.BaseAddress = 0;
   m.MinimumAddress = (D3DGPU_VIRTUAL_ADDRESS)PAN_WDDM_VIDEO_ADDR_MIN;
   m.MaximumAddress = (D3DGPU_VIRTUAL_ADDRESS)PAN_WDDM_VIDEO_ADDR_MAX;
   m.SizeInPages = (D3DGPU_SIZE_T)pages;
   m.Protection.Write = 1;
   m.DriverProtection = RKG_PROT_NOEXEC;

   nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, &m);
   if ((nt != 0 && nt != VIDEO_NT_PENDING) || m.VirtualAddress == 0) {
      mesa_loge("video: map GPU VA 32-bit failed (object=video map "
                "field=VirtualAddress value=0x%" PRIX64 " size_in_pages=%" PRIu64
                " nt=0x%08lX)", (uint64_t)m.VirtualAddress, pages,
                (unsigned long)(uint32_t)nt);
      return -1;
   }

   out->gpu_va = (uint64_t)m.VirtualAddress;
   bytes = pages * PAN_WDDM_VIDEO_PAGE_SIZE;

   /* 受管的导入共享分配钉住（计数加一），视频单元在用的分配不被驻留管理逐出。
    * 不在驻留名单上的对象先重新驻留，回进程 VM 的分页栅栏与点。 */
   struct pan_wddm_fence pin_fence;
   uint64_t pin_point = 0;

   if (!pan_wddm_kmod_resid_pin(dev, allocation_handle, &pin_fence,
                                &pin_point)) {
      /* 原因已由 kmod 写出（分配句柄、大小、返回码），这里只补上下文 */
      mesa_loge("video: map 32-bit refused after a failed re-resident "
                "(object=video map field=allocation value=0x%X size=%" PRIu64
                ")", (unsigned)allocation_handle, size_in_bytes);
      video_map_rollback(wdev, out, bytes, "resid-pin");
      return -1;
   }

   /* 再驻留与映射的分页点交给此后本设备的视频提交去等（3D 批等进程 VM 分页点的
    * 那条路径视频提交不经过），规则见 video_map_sync_paging。 */
   if (video_map_sync_paging(dev, allocation_handle, sync_object,
                             (uint64_t)m.PagingFenceValue, &pin_fence,
                             pin_point) != 0) {
      pan_wddm_kmod_resid_unpin(dev, allocation_handle);
      video_map_rollback(wdev, out, bytes, "paging-point");
      return -1;
   }

   /* 登记映射，连同分配句柄：解映射只有 GPU 地址，按登记找回分配句柄才能
    * 解除钉住。 */
   uint32_t records = 0;

   if (!video_va_add(dev, out->gpu_va, bytes, allocation_handle, &records)) {
      static unsigned record_logs;
      unsigned n;

      if (video_log_now(&record_logs, &n))
         mesa_loge("video: map 32-bit cannot record the mapping, out of memory "
                   "(object=video map field=VirtualAddress value=0x%" PRIX64
                   " allocation=0x%X size=%" PRIu64 " records=%u) (%u times)",
                   out->gpu_va, (unsigned)allocation_handle, bytes,
                   (unsigned)records, n);
      pan_wddm_kmod_resid_unpin(dev, allocation_handle);
      video_map_rollback(wdev, out, bytes, "record");
      return -1;
   }

   return 0;
}

void
pan_wddm_kmod_video_unmap(struct pan_kmod_dev *dev, uint64_t gpu_va,
                          uint64_t size_in_bytes, uint32_t paging_queue)
{
   static unsigned refuse_logs[PAN_WDDM_VIDEO_UNMAP_OUT_OF_RANGE + 1];
   static unsigned absent_logs;
   static unsigned mismatch_logs;
   static unsigned free_fail_logs;
   static unsigned stranded_logs;
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   enum pan_wddm_kmod_video_unmap_check check;
   uint64_t bytes;
   uint64_t recorded;
   uint32_t pinned_alloc = 0;
   unsigned n;
   NTSTATUS nt;

   (void)paging_queue;

   /* 地址 0 是调用方"没有映射"的记法，不算错误。 */
   if (gpu_va == 0)
      return;

   /* 与映射同一种取整，得到映射时登记的字节数。 */
   bytes = pan_wddm_kmod_video_size_to_pages(size_in_bytes) *
           PAN_WDDM_VIDEO_PAGE_SIZE;

   check = pan_wddm_kmod_video_unmap_params_check(gpu_va, bytes);
   if (check != PAN_WDDM_VIDEO_UNMAP_OK) {
      if (video_log_now(&refuse_logs[check], &n))
         mesa_loge("video: unmap 32-bit refused, GPU VA not released "
                   "(object=video map field=%s BaseAddress=0x%" PRIX64
                   " size=%" PRIu64 " min=0x%" PRIX64 " max=0x%" PRIX64
                   ") (%u times)",
                   pan_wddm_kmod_video_unmap_check_name(check), gpu_va,
                   size_in_bytes, (uint64_t)PAN_WDDM_VIDEO_ADDR_MIN,
                   (uint64_t)PAN_WDDM_VIDEO_ADDR_MAX, n);
      return;
   }

   switch (video_va_take(dev, gpu_va, bytes, &recorded, &pinned_alloc)) {
   case PAN_WDDM_VIDEO_VA_TAKEN:
      break;
   case PAN_WDDM_VIDEO_VA_ABSENT:
      if (video_log_now(&absent_logs, &n))
         mesa_loge("video: unmap 32-bit refused, GPU VA not released "
                   "(object=video map field=BaseAddress value=0x%" PRIX64
                   " size=%" PRIu64 " reason=not a live video mapping of this "
                   "device, never mapped or already unmapped) (%u times)",
                   gpu_va, bytes, n);
      return;
   case PAN_WDDM_VIDEO_VA_SIZE_MISMATCH:
      if (video_log_now(&mismatch_logs, &n))
         mesa_loge("video: unmap 32-bit refused, GPU VA not released "
                   "(object=video map field=Size value=%" PRIu64
                   " expected=%" PRIu64 " BaseAddress=0x%" PRIX64
                   " reason=size differs from the mapped size) (%u times)",
                   bytes, recorded, gpu_va, n);
      return;
   }

   /* 解映射时按登记里的分配句柄解除钉住。登记已经摘掉，之后的失败路径（在途
    * 作业、Free 失败）不再有解映射的机会，所以在这里就解除 */
   pan_wddm_kmod_resid_unpin(dev, pinned_alloc);

   /* 设备上有等不到的在途作业：它可能还在访问这段地址，不释放。登记已经
    * 摘掉，这段地址不会再经本函数释放，留到分配销毁时由系统收回。 */
   if (video_stranded_has(dev)) {
      if (video_log_now(&stranded_logs, &n))
         mesa_loge("video: unmap 32-bit skipped, GPU VA kept until the "
                   "allocation is destroyed (object=video map field=BaseAddress "
                   "value=0x%" PRIX64 " size=%" PRIu64 " reason=a submitted "
                   "video job on this device has no fence value to wait for, "
                   "its GPU signal failed) (%u times)", gpu_va, bytes, n);
      return;
   }

   nt = video_free_va(wdev, gpu_va, bytes);
   if (nt != 0 && video_log_now(&free_fail_logs, &n))
      mesa_loge("video: unmap 32-bit failed, FreeGpuVirtualAddress returned an "
                "error (object=video map field=BaseAddress value=0x%" PRIX64
                " size=%" PRIu64 " nt=0x%08lX) (%u times)", gpu_va, bytes,
                (unsigned long)(uint32_t)nt, n);
}

int
pan_wddm_kmod_video_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                           uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                           const void *sub_priv, uint32_t sub_priv_size,
                           const struct pan_wddm_fence *fence,
                           uint64_t current_fence_value,
                           uint64_t *out_fence_value, int32_t *out_nt)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_SUBMITCOMMAND sc;
   uint64_t next_val;
   int ret;
   NTSTATUS nt;

   if (out_fence_value)
      *out_fence_value = current_fence_value;
   if (out_nt)
      *out_nt = 0;

   if (hcontext == 0 || cmd_buf_va == 0 || cmd_buf_len == 0 ||
       sub_priv == NULL || sub_priv_size == 0) {
      mesa_loge("video: submit refused (object=video submit field=hcontext "
                "value=0x%" PRIX64 " cmd_va=0x%" PRIX64 " cmd_len=%u priv=%p "
                "priv_size=%u)", hcontext, cmd_buf_va,
                (unsigned)cmd_buf_len, (const void *)sub_priv,
                (unsigned)sub_priv_size);
      return -1;
   }

   {
      const char *field = NULL;
      uint64_t value = 0;

      if (!pan_wddm_kmod_video_sub_priv_check(sub_priv, sub_priv_size, &field,
                                              &value)) {
         /* 不足 16 字节的表头不读，三项写 0 */
         const bool head = sub_priv_size >=
                           (uint32_t)offsetof(RKG_VID_SUB_PRIV, Entry);
         const RKG_VID_SUB_PRIV *t = (const RKG_VID_SUB_PRIV *)sub_priv;

         mesa_loge("video: submit private data rejected (object=video submit "
                   "field=%s value=%" PRIu64 " priv_size=%u unit=%u magic=0x%08x "
                   "version=%u)", field != NULL ? field : "table", value,
                   (unsigned)sub_priv_size, head ? (unsigned)t->Unit : 0u,
                   head ? (unsigned)t->Magic : 0u,
                   head ? (unsigned)t->Version : 0u);
         return -1;
      }
   }

   /* 分页 → 视频：本次作业用到的映射与驻留可能还排在分页队列里，提交之前在本
    * 视频上下文上等到它们完成。没有确认完成时不提交：页表项没有写好时作业访问
    * 这些地址会出页错误。返回值交给调用方已有的处理，-ENODEV 按设备丢失，其余
    * 按提交失败；*out_nt 保持 0，*out_fence_value 不变。 */
   ret = video_paging_sync_before_submit(dev, hcontext);
   if (ret != 0)
      return ret;

   memset(&sc, 0, sizeof(sc));
   sc.Commands = (D3DGPU_VIRTUAL_ADDRESS)cmd_buf_va;
   sc.CommandLength = cmd_buf_len;
   sc.pPrivateDriverData = (void *)(uintptr_t)sub_priv;
   sc.PrivateDriverDataSize = sub_priv_size;

   nt = PAN_WDDM_CALL(wdev, submit_command, &sc, hcontext);
   if (nt != 0) {
      if (out_nt)
         *out_nt = (int32_t)(uint32_t)nt;
      mesa_loge("video: submit command failed (object=video submit "
                "field=Commands value=0x%" PRIX64 " length=%u nt=0x%08lX)",
                cmd_buf_va, (unsigned)cmd_buf_len, (unsigned long)(uint32_t)nt);
      return -1;
   }

   next_val = pan_wddm_kmod_video_signal_value_next(current_fence_value);
   ret = pan_wddm_fence_signal_from_gpu(dev, hcontext, fence, next_val);
   if (ret != 0) {
      static unsigned signal_fail_logs;
      const bool strands = pan_wddm_kmod_video_signal_fail_strands_job(ret);
      const bool first = strands && video_stranded_add(dev);
      unsigned n;

      /* 设备第一次进集合时必写一行，其余按次数限频。 */
      if (video_log_now(&signal_fail_logs, &n) || first)
         mesa_loge("video: GPU signal video fence failed (object=video fence "
                   "field=value value=%" PRIu64 " ret=%d hcontext=0x%" PRIX64
                   " unwaitable-job=%d: %s) (%u times)", next_val, ret, hcontext,
                   (int)strands,
                   strands ? "the job was submitted without a fence value, "
                             "32-bit video addresses of this device are no "
                             "longer released on unmap"
                           : "device removed, the video unit no longer runs",
                   n);
      return ret;
   }

   if (out_fence_value)
      *out_fence_value = next_val;
   return 0;
}

int
pan_wddm_kmod_video_wait_fence(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence,
                               uint64_t point, uint64_t abs_timeout_ns)
{
   return pan_wddm_fence_wait_from_cpu(dev, 1, fence, &point, false,
                                        abs_timeout_ns);
}

int
pan_wddm_kmod_video_enc_result(struct pan_kmod_dev *dev, uint64_t hcontext,
                               uint64_t seq, rkgpu_video_enc_result *out,
                               int32_t *out_nt)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET +
                      sizeof(rkgpu_video_enc_result) + 7u) /
                     8u];
      rkgpu_esc_hdr hdr;
   } buf;
   rkgpu_esc_hdr *h = &buf.hdr;
   rkgpu_esc_video_enc_result_in *in =
      (rkgpu_esc_video_enc_result_in *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   rkgpu_video_enc_result *result =
      (rkgpu_video_enc_result *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   const char *field = NULL;
   uint64_t value = 0;
   int32_t status = 0;
   NTSTATUS nt;

   if (out_nt != NULL)
      *out_nt = 0;
   if (out == NULL || hcontext == 0 || seq == 0) {
      mesa_loge("video: encoding result refused (object=video result field=%s "
                "value=0x%" PRIX64 " hcontext=0x%" PRIX64 " seq=%" PRIu64 ")",
                out == NULL ? "out" : (hcontext == 0 ? "hContext" : "seq"),
                (uint64_t)(out == NULL ? 0u : (hcontext == 0 ? hcontext : seq)),
                hcontext, seq);
      return -1;
   }

   memset(&buf, 0, sizeof(buf));
   memset(in, 0, sizeof(*in));
   in->seq = seq;
   in->reserved = 0;
   /* 出参按版本 3 的 96 字节要；内核按容量写版本 3，旧内核写版本 2 的 64 字节
    * （args_size 带出实际写出的字节数）。 */
   nt = pan_wddm_kmod_esc_send(wdev, hcontext, RKGPU_ESC_VIDEO_ENC_RESULT,
                               (uint32_t)sizeof(*in), &buf,
                               (uint32_t)sizeof(buf), &status);
   if (nt != 0) {
      if (out_nt != NULL)
         *out_nt = (int32_t)(uint32_t)nt;
      mesa_loge("video: encoding result escape failed (object=video result "
                "field=Escape value=0x%08lx hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned long)(uint32_t)nt, hcontext, seq);
      return -1;
   }
   if (status != 0) {
      if (out_nt != NULL)
         *out_nt = status;
      mesa_loge("video: encoding result refused (object=video result field="
                "envelope status value=0x%08lx hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned long)(uint32_t)status, hcontext,
                seq);
      return -1;
   }
   if (h->args_size < (uint32_t)RKGPU_VIDEO_ENC_RESULT_V2_SIZE) {
      mesa_loge("video: encoding result too short (object=video result field="
                "args_size value=%u expected=%u hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned)h->args_size,
                (unsigned)RKGPU_VIDEO_ENC_RESULT_V2_SIZE, hcontext, seq);
      return -1;
   }
   if (!pan_wddm_kmod_video_enc_result_check(result, seq, &field, &value)) {
      mesa_loge("video: encoding result mismatch (object=video result field=%s "
                "value=%" PRIu64 " hcontext=0x%" PRIX64 " seq=%" PRIu64 ")",
                field != NULL ? field : "result", value, hcontext, seq);
      return -1;
   }
   *out = *result;
   return 0;
}

int
pan_wddm_kmod_video_iep_result(struct pan_kmod_dev *dev, uint64_t hcontext,
                               uint64_t seq, rkgpu_video_iep_result *out,
                               int32_t *out_nt)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET +
                      sizeof(rkgpu_video_iep_result) + 7u) /
                     8u];
      rkgpu_esc_hdr hdr;
   } buf;
   rkgpu_esc_hdr *h = &buf.hdr;
   rkgpu_esc_video_enc_result_in *in =
      (rkgpu_esc_video_enc_result_in *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   rkgpu_video_iep_result *result =
      (rkgpu_video_iep_result *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   const char *field = NULL;
   uint64_t value = 0;
   int32_t status = 0;
   NTSTATUS nt;

   if (out_nt != NULL)
      *out_nt = 0;
   if (out == NULL || hcontext == 0 || seq == 0) {
      mesa_loge("video: IEP2 result refused (object=video result field=%s "
                "value=0x%" PRIX64 " hcontext=0x%" PRIX64 " seq=%" PRIu64 ")",
                out == NULL ? "out" : (hcontext == 0 ? "hContext" : "seq"),
                (uint64_t)(out == NULL ? 0u : (hcontext == 0 ? hcontext : seq)),
                hcontext, seq);
      return -1;
   }

   memset(&buf, 0, sizeof(buf));
   memset(in, 0, sizeof(*in));
   in->seq = seq;
   in->reserved = 0;
   nt = pan_wddm_kmod_esc_send(wdev, hcontext, RKGPU_ESC_VIDEO_IEP_RESULT,
                               (uint32_t)sizeof(*in), &buf,
                               (uint32_t)sizeof(buf), &status);
   if (nt != 0) {
      if (out_nt != NULL)
         *out_nt = (int32_t)(uint32_t)nt;
      mesa_loge("video: IEP2 result escape failed (object=video result "
                "field=Escape value=0x%08lx hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned long)(uint32_t)nt, hcontext, seq);
      return -1;
   }
   if (status != 0) {
      if (out_nt != NULL)
         *out_nt = status;
      mesa_loge("video: IEP2 result refused (object=video result field="
                "envelope status value=0x%08lx hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned long)(uint32_t)status, hcontext,
                seq);
      return -1;
   }
   if (h->args_size < (uint32_t)sizeof(*result)) {
      mesa_loge("video: IEP2 result too short (object=video result field="
                "args_size value=%u expected=%u hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned)h->args_size,
                (unsigned)sizeof(*result), hcontext, seq);
      return -1;
   }
   if (!pan_wddm_kmod_video_iep_result_check(result, seq, &field, &value)) {
      mesa_loge("video: IEP2 result mismatch (object=video result field=%s "
                "value=%" PRIu64 " hcontext=0x%" PRIX64 " seq=%" PRIu64 ")",
                field != NULL ? field : "result", value, hcontext, seq);
      return -1;
   }
   *out = *result;
   return 0;
}

int
pan_wddm_kmod_video_v121_counts_read(
   struct pan_kmod_dev *dev, struct pan_wddm_kmod_video_v121_counts *out)
{
   struct pan_wddm_kmod_dev *wdev;
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET + sizeof(rkgpu_video_state) + 7u) /
                     8u];
      rkgpu_esc_hdr hdr;
   } buf;
   const rkgpu_video_state *vs =
      (const rkgpu_video_state *)((const uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   int32_t status = 0;
   NTSTATUS nt;

   if (out != NULL)
      memset(out, 0, sizeof(*out));
   if (dev == NULL || out == NULL)
      return -EINVAL;

   wdev = to_wddm_dev(dev);
   memset(&buf, 0, sizeof(buf));
   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_VIDEO_STATE, 0u, &buf,
                               (uint32_t)sizeof(buf), &status);
   if (nt != 0 || status != 0)
      return -1;
   if (!pan_wddm_kmod_video_v121_counts_from_state(vs, buf.hdr.args_size, out))
      return -1;
   return 0;
}

/* ---- 解码作业的结果读回（0xE0B） ---- */

/* 两个入口共用的读回：设备已定、入参已核过。出参与返回值的约定见头文件
 * pan_wddm_kmod_video_dec_result_dev。 */
static int
video_dec_result_read(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext,
                      uint64_t seq, rkgpu_video_dec_result *out,
                      int32_t *out_nt)
{
   union {
      uint64_t words[(RKGPU_ESC_ARGS_OFFSET +
                      sizeof(rkgpu_video_dec_result) + 7u) /
                     8u];
      rkgpu_esc_hdr hdr;
   } buf;
   rkgpu_esc_hdr *h = &buf.hdr;
   rkgpu_esc_video_dec_result_in *in =
      (rkgpu_esc_video_dec_result_in *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   rkgpu_video_dec_result *result =
      (rkgpu_video_dec_result *)((uint8_t *)&buf + RKGPU_ESC_ARGS_OFFSET);
   const char *field = NULL;
   uint64_t value = 0;
   int32_t status = 0;
   NTSTATUS nt;

   memset(&buf, 0, sizeof(buf));
   memset(in, 0, sizeof(*in));
   in->seq = seq;
   in->reserved = 0;
   nt = pan_wddm_kmod_esc_send(wdev, hcontext, RKGPU_ESC_VIDEO_DEC_RESULT,
                               (uint32_t)sizeof(*in), &buf,
                               (uint32_t)sizeof(buf), &status);
   if (nt != 0) {
      if (out_nt != NULL)
         *out_nt = (int32_t)(uint32_t)nt;
      mesa_loge("video: decoding result escape failed (object=video result "
                "field=Escape value=0x%08lx hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned long)(uint32_t)nt, hcontext, seq);
      return -1;
   }
   if (status != 0) {
      if (out_nt != NULL)
         *out_nt = status;
      mesa_loge("video: decoding result refused (object=video result field="
                "envelope status value=0x%08lx hcontext=0x%" PRIX64
                " seq=%" PRIu64 ")", (unsigned long)(uint32_t)status, hcontext,
                seq);
      return -1;
   }
   /* 布局不符时把内核写回的字节原样交给调用者（buf 已清零，内核少写的部分为 0），
    * 调用者在自己的日志里写出不符的字段与取值。 */
   if (h->args_size < (uint32_t)sizeof(*result)) {
      mesa_loge("video: decoding result too short (object=video result field="
                "args_size value=%u expected=%u Size=%u Version=%u "
                "hcontext=0x%" PRIX64 " seq=%" PRIu64 ")", (unsigned)h->args_size,
                (unsigned)sizeof(*result), (unsigned)result->Size,
                (unsigned)result->Version, hcontext, seq);
      *out = *result;
      return PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT;
   }
   if (!pan_wddm_kmod_video_dec_result_check(result, seq, &field, &value)) {
      mesa_loge("video: decoding result mismatch (object=video result field=%s "
                "value=%" PRIu64 " expected Size=%u Version=%u UserSeq=%" PRIu64
                " hcontext=0x%" PRIX64 " seq=%" PRIu64 ")",
                field != NULL ? field : "result", value,
                (unsigned)sizeof(*result),
                (unsigned)RKGPU_VIDEO_DEC_RESULT_VERSION, seq, hcontext, seq);
      *out = *result;
      return PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT;
   }
   *out = *result;
   return 0;
}

int
pan_wddm_kmod_video_dec_result_dev(struct pan_kmod_dev *dev, uint64_t hcontext,
                                   uint64_t seq, rkgpu_video_dec_result *out,
                                   int32_t *out_nt)
{
   if (out_nt != NULL)
      *out_nt = 0;
   if (dev == NULL || out == NULL || hcontext == 0u || seq == 0u) {
      const char *field = dev == NULL   ? "dev"
                          : out == NULL ? "out"
                          : hcontext == 0u ? "hContext"
                                           : "seq";

      mesa_loge("video: decoding result refused (object=video result field=%s "
                "value=0x0 hcontext=0x%" PRIX64 " seq=%" PRIu64 ")", field,
                hcontext, seq);
      return -1;
   }
   return video_dec_result_read(to_wddm_dev(dev), hcontext, seq, out, out_nt);
}

int
pan_wddm_kmod_video_dec_result(uint64_t hcontext, uint64_t seq,
                               rkgpu_video_dec_result *out, int32_t *out_nt)
{
   bool ambiguous = false;
   struct pan_kmod_dev *dev = video_paging_ctx_dev(hcontext, &ambiguous);

   if (out == NULL || hcontext == 0u || seq == 0u) {
      mesa_loge("video: decoding result refused (object=video result field=%s "
                "value=0x%" PRIX64 " hcontext=0x%" PRIX64 " seq=%" PRIu64 ")",
                out == NULL ? "out" : (hcontext == 0u ? "hContext" : "seq"),
                (uint64_t)(out == NULL ? 0u : (hcontext == 0u ? hcontext : seq)),
                hcontext, seq);
      return -1;
   }
   if (dev == NULL) {
      mesa_loge("video: decoding result refused (object=video result field=%s "
                "value=0x%" PRIX64 " hcontext=0x%" PRIX64 " seq=%" PRIu64 "); "
                "%s", "hContext", hcontext, hcontext, seq,
                ambiguous ? "video contexts of two devices in this process have "
                            "this handle, the device cannot be told apart"
                          : "the context is not a created video context of "
                            "this process");
      return -1;
   }

   if (out_nt != NULL)
      *out_nt = 0;
   return video_dec_result_read(to_wddm_dev(dev), hcontext, seq, out, out_nt);
}

#endif /* PAN_WDDM */
