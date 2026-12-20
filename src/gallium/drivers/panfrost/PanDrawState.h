/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanDrawState.h -- 可复用空批次的绘制状态复位。
 *
 * 只放不依赖 gallium 对象布局的纯逻辑，让 PC 单测能用同字段的模拟批次
 * 输入触发开发板 prepare_draw assert 的计数与三态值；调用点在
 * pan_cmdstream.c。包含本头前须已有 U_TRISTATE_UNSET 的定义。
 */
// 文档：D3D-PIPE-STATE
#ifndef PAN_DRAW_STATE_H
#define PAN_DRAW_STATE_H

/* 被跳过的绘制只探过 tristate、没有产生绘制或派发任务时，换批可能仍返回
 * 同一个空批次。此时旧 tristate 没有被任何任务消费，可以复位；批次已有
 * 绘制或计算任务时不能动，它们可能已经把状态编进任务。 */
#define panfrost_reset_empty_batch_draw_state(batch)                     \
   do {                                                                  \
      if (((batch)->draw_count | (batch)->compute_count) == 0) {         \
         (batch)->line_smoothing = U_TRISTATE_UNSET;                     \
         (batch)->sprite_coord_origin = U_TRISTATE_UNSET;                \
         (batch)->first_provoking_vertex = U_TRISTATE_UNSET;             \
      }                                                                  \
   } while (0)

#endif
