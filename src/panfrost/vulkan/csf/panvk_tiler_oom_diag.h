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
 * 有没有向后面的描述符推进。
 *
 * 开关打开时，片元子队列多一块诊断缓冲（GPU 一侧不经缓存，CPU 读到的就是 GPU
 * 写的内容），处理程序多出两段指令：
 *   1. 入口：片元作业之前，把轮次、描述符个数、第一个描述符的地址与每个描述符的
 *      完成块首尾指针、多边形列表写进本轮的记录；
 *   2. 交还之前：每个描述符 FINISH_FRAGMENT 用的完成块首尾指针（片元作业之后
 *      重新读到的值）写进本轮记录的第二段。
 * 缓冲放 PANVK_TILER_OOM_DIAG_ROUNDS 轮，写满之后入口不再记录，第二段改写进缓冲
 * 末尾的丢弃区。拆队列时把记录写进日志（panvk_vX_gpu_queue.c）。
 * 开关关闭时处理程序没有这两段指令，缓冲不分配。
 *
 * 本头只有布局与汇总，不依赖设备，驱动与单测共用。 */

#include <stdbool.h>
#include <stdint.h>

/* 一条通道的平铺器描述符个数上限：帧缓冲层数上限 256（maxFramebufferLayers），
 * 每个描述符 8 层（MAX_LAYERS_PER_TILER_DESC）。 */
#define PANVK_TILER_OOM_DIAG_MAX_TDS 32u
#define PANVK_TILER_OOM_DIAG_ROUNDS  40u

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

/* 一轮处理的记录。td_count 为 0 表示这一格没有写过（缓冲建立时清零）。 */
struct panvk_tiler_oom_diag_round {
   /* 进入处理程序时的增量渲染次数：0 是这条通道的第一次。 */
   uint32_t counter;
   uint32_t td_count;
   uint64_t td_base;
   struct panvk_tiler_oom_diag_entry entry[PANVK_TILER_OOM_DIAG_MAX_TDS];
   struct panvk_tiler_oom_diag_release release[PANVK_TILER_OOM_DIAG_MAX_TDS];
};

/* 缓冲的字节数：各轮的记录，加一段丢弃区（一轮第二段的大小）。 */
#define PANVK_TILER_OOM_DIAG_TRASH_OFFSET                                      \
   (PANVK_TILER_OOM_DIAG_ROUNDS * sizeof(struct panvk_tiler_oom_diag_round))
#define PANVK_TILER_OOM_DIAG_SIZE                                              \
   (PANVK_TILER_OOM_DIAG_TRASH_OFFSET +                                        \
    PANVK_TILER_OOM_DIAG_MAX_TDS * sizeof(struct panvk_tiler_oom_diag_release))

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
