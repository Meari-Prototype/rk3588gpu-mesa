/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_oq_owner.h -- 遮挡计数通道的归属：遮挡（含谓词）查询与管线统计共用
 * 一条硬件通道。
 *
 * Mali 上能拿到"通过深度与模板测试的采样数"的只有一条通道（IDVS 的 OQ
 * 地址，一个绘制一个），管线统计的 PS 计数借它（见 pan_context.c 的
 * get_query_result）。两个查询同时活动时按段计数：后开始的接管通道，先开始
 * 的在这一段不记；对方结束时通道还给仍然活动的另一方，所以先开始的那一个
 * 接着记后面的段。每个查询的结果是它拥有的各段之和，两个查询都没有丢自己
 * 那段之外的数。
 *
 * 纯逻辑：不含 WDK / gallium 头、不访问上下文，驱动（pan_context.c 与
 * pan_csf.c / pan_jm.c 的取址）与单测（pan_so_stats_test.c）共用。
 * 文档：D3D-PIPE-QRY
 */

#ifndef PAN_OQ_OWNER_H
#define PAN_OQ_OWNER_H

#include <stdbool.h>

/* 两个查询各自活动与否，以及通道当前记给谁。三者都由 begin / end 维护，
 * 别的代码只读。owner_stats 只在至少一个查询活动时有意义。 */
struct pan_oq_owner {
   bool occlusion;   /* 遮挡 / 遮挡谓词查询活动 */
   bool stats;       /* 管线统计查询活动 */
   bool owner_stats; /* 通道当前记给统计；假时记给遮挡 */
};

/* 有一个查询活动（通道有去处）。 */
static inline bool
pan_oq_owner_active(const struct pan_oq_owner *o)
{
   return o->occlusion || o->stats;
}

/* 通道当前记给管线统计。调用前 pan_oq_owner_active 应为真。 */
static inline bool
pan_oq_owner_is_stats(const struct pan_oq_owner *o)
{
   return o->owner_stats;
}

/* 一个查询开始：它接管通道（先开始的在它活动期间不记）。 */
static inline void
pan_oq_begin(struct pan_oq_owner *o, bool stats)
{
   if (stats)
      o->stats = true;
   else
      o->occlusion = true;
   o->owner_stats = stats;
}

/* 一个查询结束：清它自己的活动位；它正占着通道而另一方还活动时，通道还给
 * 另一方。结束的不是通道的占有者时归属不变。 */
static inline void
pan_oq_end(struct pan_oq_owner *o, bool stats)
{
   if (stats)
      o->stats = false;
   else
      o->occlusion = false;

   if (o->owner_stats != stats)
      return;

   if (stats)
      o->owner_stats = false;
   else if (o->stats)
      o->owner_stats = true;
}

#endif /* PAN_OQ_OWNER_H */
