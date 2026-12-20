/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_QUERY_H
#define PANVK_CMD_QUERY_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "genxml/gen_macros.h"

struct panvk_occlusion_query_state {
#if PAN_ARCH >= 10
   uint64_t syncobj;
#endif
   uint64_t ptr;
   enum mali_occlusion_mode mode;
};

#if PAN_ARCH >= 10
/* 图元生成查询的报告地址，下标是流号（vkCmdBeginQueryIndexedEXT 的 index）。
 * Begin 填这个流的报告地址，End 清 0。流数与 maxTransformFeedbackStreams 相同。 */
#define PANVK_PRIMS_GENERATED_STREAMS 4

struct panvk_prims_generated_query_state {
   uint64_t report[PANVK_PRIMS_GENERATED_STREAMS];
};

/* 活动流位掩码：第 i 位表示流 i 的报告地址已填（Begin 填、End 清 0）。
 * 返回置位的流掩码。 */
static inline uint32_t
panvk_prims_generated_active_streams(
   const struct panvk_prims_generated_query_state *state)
{
   uint32_t mask = 0;

   for (unsigned i = 0; i < PANVK_PRIMS_GENERATED_STREAMS; i++)
      mask |= state->report[i] ? 1u << i : 0;

   return mask;
}
#endif

#endif
