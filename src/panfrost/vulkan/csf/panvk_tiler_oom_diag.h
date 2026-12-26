/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_TILER_OOM_DIAG_H
#define PANVK_TILER_OOM_DIAG_H

/* 增量渲染的诊断记录（PANVK_DEBUG=tiler_oom_diag）。
 *
 * 用途：平铺器堆用满之后固件反复调用 tiler OOM 异常处理程序时，记下每一次处理
 * 看到的各平铺器描述符的状态，判断处理程序交还的块是否就是平铺器用过的块、分块
 * 有没有向后面的描述符推进；另记四个 GPU 时间戳（ISS-VK-CMD-GFX-T560 的探针），
 * 与内核 vm fault 行、pushtrace 行的 GPU 时间戳同一个计数器，判页错误落在增量渲染
 * 的哪一段。
 *
 * 开关打开时，片元子队列多一块诊断缓冲（GPU 一侧不经缓存，CPU 读到的就是 GPU
 * 写的内容），处理程序多出几段指令：
 *   1. 入口：片元作业之前，把轮次、描述符个数、第一个描述符的地址、轮序号与每个
 *      描述符的完成块首尾指针、多边形列表写进本轮的记录，记 t_entry；
 *   2. 每层的 RUN_FRAGMENT 发出之后（不等）记 t_ir_issue，等完本层的片元作业之后记
 *      t_ir_done（多层通道留最后一层的值）；
 *   3. 交还之前：每个描述符 FINISH_FRAGMENT 用的完成块首尾指针（片元作业之后
 *      重新读到的值）写进本轮记录的第二段，交还完记 t_release。
 * 缓冲放 PANVK_TILER_OOM_DIAG_ROUNDS 轮，写满之后回绕覆盖最旧的一轮；轮序号从 1
 * 起单调递增（本条片元子队列的增量渲染总次数），拆队列时按轮序号从旧到新写进
 * 日志（panvk_vX_gpu_queue.c）。环下标不用与运算（v10 的命令流没有位运算）：上下文
 * 里记"到回绕还剩几格"，倒数到 0 时写指针回到基址。
 * 通道末尾（panvk_vX_cmd_draw.c 的 issue_fragment_jobs 里发生过增量渲染的一支）：
 * 最后一遍 RUN_FRAGMENT 之前记 t_last_issue、本层片元作业做完时记 t_last_done，
 * 带最近一轮的轮序号，写进缓冲末尾同样回绕的小环（头里放剩余格数与写指针）。
 * 开关关闭时处理程序与发片元作业的命令流没有这些指令，缓冲不分配。
 *
 * 本头只有布局与汇总，不依赖设备，驱动与单测共用。 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 一条通道的平铺器描述符个数上限：帧缓冲层数上限 256（maxFramebufferLayers），
 * 每个描述符 8 层（MAX_LAYERS_PER_TILER_DESC）。 */
#define PANVK_TILER_OOM_DIAG_MAX_TDS 32u
#define PANVK_TILER_OOM_DIAG_ROUNDS  64u
/* 通道末尾记录的小环的格数。 */
#define PANVK_TILER_OOM_DIAG_LAST_SLOTS 64u

/* 入口处一个描述符的状态。字段次序与处理程序一次写出的六个寄存器相同。 */
struct panvk_tiler_oom_diag_entry {
   uint64_t completed_top;
   uint64_t completed_bottom;
   uint64_t polygon_list;
};

/* 交还之前一个描述符的完成块首尾指针。 */
struct panvk_tiler_oom_diag_release {
   uint64_t completed_top;
   uint64_t completed_bottom;
};

/* 一轮处理的记录。td_count 为 0 表示这一格没有写过（缓冲建立时清零）。回绕之后
 * 一格里 td_count 之后的描述符可能是更早一轮留下的，读法只按 td_count。 */
struct panvk_tiler_oom_diag_round {
   /* 进入处理程序时的增量渲染次数：0 是这条通道的第一次。 */
   uint32_t counter;
   uint32_t td_count;
   uint64_t td_base;
   /* 轮序号：本条片元子队列的第几次增量渲染，从 1 起。 */
   uint32_t seq;
   uint32_t pad;
   /* GPU TIMESTAMP 原值：入口、最后一层 RUN_FRAGMENT 发出之后、最后一层片元作业
    * 等完之后、交还完之后。 */
   uint64_t t_entry;
   uint64_t t_ir_issue;
   uint64_t t_ir_done;
   uint64_t t_release;
   uint64_t reserved;
   struct panvk_tiler_oom_diag_entry entry[PANVK_TILER_OOM_DIAG_MAX_TDS];
   struct panvk_tiler_oom_diag_release release[PANVK_TILER_OOM_DIAG_MAX_TDS];
};

/* 时间戳相对本轮第二段（release）的偏移：处理程序在层循环与交还之后只拿着第二段
 * 的地址（上下文里的 diag_release），按负偏移写。STORE_STATE 的偏移是 16 位有符号数。 */
#define PANVK_TILER_OOM_DIAG_REL(field)                                        \
   ((int)offsetof(struct panvk_tiler_oom_diag_round, field) -                  \
   (int)offsetof(struct panvk_tiler_oom_diag_round, release))

/* 通道末尾的一条记录。seq 为 0 表示这一格没有写过。 */
struct panvk_tiler_oom_diag_last {
   uint32_t seq;
   uint32_t pad;
   uint64_t t_last_issue;
   uint64_t t_last_done;
   uint64_t reserved;
};

/* 通道末尾小环的头：到回绕还剩几格（0 时下一条写到第 0 格）与下一条的地址。
 * 建缓冲时清零：第一次写时按回绕处理，从第 0 格开始。 */
struct panvk_tiler_oom_diag_last_hdr {
   uint32_t slots_left;
   uint32_t pad;
   uint64_t next;
   uint64_t reserved[2];
};

/* 缓冲的布局：各轮的记录，之后是通道末尾小环的头与各格。 */
#define PANVK_TILER_OOM_DIAG_LAST_HDR_OFFSET                                   \
   (PANVK_TILER_OOM_DIAG_ROUNDS * sizeof(struct panvk_tiler_oom_diag_round))
#define PANVK_TILER_OOM_DIAG_LAST_OFFSET                                       \
   (PANVK_TILER_OOM_DIAG_LAST_HDR_OFFSET +                                     \
   sizeof(struct panvk_tiler_oom_diag_last_hdr))
#define PANVK_TILER_OOM_DIAG_SIZE                                              \
   (PANVK_TILER_OOM_DIAG_LAST_OFFSET +                                         \
   PANVK_TILER_OOM_DIAG_LAST_SLOTS * sizeof(struct panvk_tiler_oom_diag_last))

/* 环里写过的轮按轮序号从旧到新的下标（纯函数）：rounds 是缓冲起点的各轮，回 order
 * 里的个数。轮序号为 0 或 td_count 为 0 的格没有写过，不计。 */
static inline uint32_t
panvk_tiler_oom_diag_order(const struct panvk_tiler_oom_diag_round *rounds,
                           uint32_t order[PANVK_TILER_OOM_DIAG_ROUNDS])
{
   uint32_t n = 0;

   for (uint32_t i = 0; i < PANVK_TILER_OOM_DIAG_ROUNDS; i++) {
      if (rounds[i].td_count == 0 || rounds[i].seq == 0)
         continue;
      /* 插入排序：最多 64 格 */
      uint32_t k = n++;
      while (k > 0 && rounds[order[k - 1]].seq > rounds[i].seq) {
         order[k] = order[k - 1];
         k--;
      }
      order[k] = i;
   }
   return n;
}

/* 第 k 新的一轮（k 从 0 起，0 是最新的）的下标；没有这么多轮时回 -1。 */
static inline int32_t
panvk_tiler_oom_diag_kth_newest(const struct panvk_tiler_oom_diag_round *rounds,
                                uint32_t k)
{
   uint32_t order[PANVK_TILER_OOM_DIAG_ROUNDS];
   const uint32_t n = panvk_tiler_oom_diag_order(rounds, order);

   return k < n ? (int32_t)order[n - 1 - k] : -1;
}

/* 通道末尾小环里写过的格按轮序号从旧到新的下标，回个数。 */
static inline uint32_t
panvk_tiler_oom_diag_last_order(const struct panvk_tiler_oom_diag_last *last,
                                uint32_t order[PANVK_TILER_OOM_DIAG_LAST_SLOTS])
{
   uint32_t n = 0;

   for (uint32_t i = 0; i < PANVK_TILER_OOM_DIAG_LAST_SLOTS; i++) {
      if (last[i].seq == 0)
         continue;
      uint32_t k = n++;
      while (k > 0 && last[order[k - 1]].seq > last[i].seq) {
         order[k] = order[k - 1];
         k--;
      }
      order[k] = i;
   }
   return n;
}

/* 各轮 t_ir_done − t_ir_issue 的最小值换成微秒（freq_hz 是时间戳频率）。两项都写过
 * （不为 0）且不倒退的轮才计；*rounds_out 回计入的轮数。没有这样的轮或频率为 0 时
 * 回 -1。 */
static inline double
panvk_tiler_oom_diag_min_ir_wait_us(const struct panvk_tiler_oom_diag_round *rounds,
                                    uint64_t freq_hz, uint32_t *rounds_out)
{
   uint64_t min_ticks = UINT64_MAX;
   uint32_t n = 0;

   for (uint32_t i = 0; i < PANVK_TILER_OOM_DIAG_ROUNDS; i++) {
      const struct panvk_tiler_oom_diag_round *r = &rounds[i];

      if (r->td_count == 0 || r->seq == 0 || r->t_ir_issue == 0 ||
          r->t_ir_done == 0 || r->t_ir_done < r->t_ir_issue)
         continue;
      n++;
      if (r->t_ir_done - r->t_ir_issue < min_ticks)
         min_ticks = r->t_ir_done - r->t_ir_issue;
   }
   if (rounds_out != NULL)
      *rounds_out = n;
   if (n == 0 || freq_hz == 0)
      return -1.0;
   return (double)min_ticks * 1000000.0 / (double)freq_hz;
}

/* 一轮记录的汇总。下标为 -1 表示没有这样的描述符。 */
struct panvk_tiler_oom_diag_summary {
   /* 入口处多边形列表不为 0 的描述符：个数与首尾下标。 */
   uint32_t tiled;
   int32_t first_tiled;
   int32_t last_tiled;
   /* 入口处完成块首指针不为 0 的描述符个数。 */
   uint32_t entry_completed;
   /* 入口处多边形列表不为 0、完成块首指针却为 0 的描述符个数：分过块，却没有
    * 可交还的块。 */
   uint32_t tiled_without_completed;
   /* 交还之前完成块首指针不为 0 的描述符个数：FINISH_FRAGMENT 实际交还了块的
    * 描述符。 */
   uint32_t release_completed;
};

static inline void
panvk_tiler_oom_diag_summarize(const struct panvk_tiler_oom_diag_round *round,
                               struct panvk_tiler_oom_diag_summary *out)
{
   const uint32_t td_count = round->td_count < PANVK_TILER_OOM_DIAG_MAX_TDS
                                ? round->td_count
                                : PANVK_TILER_OOM_DIAG_MAX_TDS;

   *out = (struct panvk_tiler_oom_diag_summary){
      .first_tiled = -1,
      .last_tiled = -1,
   };

   for (uint32_t i = 0; i < td_count; i++) {
      const struct panvk_tiler_oom_diag_entry *e = &round->entry[i];

      if (e->polygon_list) {
         out->tiled++;
         if (out->first_tiled < 0)
            out->first_tiled = (int32_t)i;
         out->last_tiled = (int32_t)i;
         if (!e->completed_top)
            out->tiled_without_completed++;
      }
      if (e->completed_top)
         out->entry_completed++;
      if (round->release[i].completed_top)
         out->release_completed++;
   }
}

/* 这一轮里第 i 个描述符有没有值得写进日志的内容。 */
static inline bool
panvk_tiler_oom_diag_td_used(const struct panvk_tiler_oom_diag_round *round,
                             uint32_t i)
{
   const struct panvk_tiler_oom_diag_entry *e = &round->entry[i];
   const struct panvk_tiler_oom_diag_release *r = &round->release[i];

   return e->polygon_list || e->completed_top || e->completed_bottom ||
          r->completed_top || r->completed_bottom;
}

#endif /* PANVK_TILER_OOM_DIAG_H */
