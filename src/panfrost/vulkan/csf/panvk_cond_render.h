/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 条件渲染（VK_EXT_conditional_rendering）的跳过包装。
 *
 * 本头文件只依赖命令流构造器，不依赖命令缓冲的结构：单测可以自己建一个构造器，
 * 直接调用下面的开始与结束函数（见 tests/panvk_cond_render_test.c）。
 *
 * 谓词在每段被包住的作业之前取一次。开（命令缓冲自己设的谓词）时从谓词缓冲读
 * 32 位值；继承（次级命令缓冲）时读子队列上下文的标志。BRANCH 的条件是执行条件
 * 的反，成立时跳过整段。谓词不开时一条指令也不录。
 *
 * 谓词值与地址各用一个暂存寄存器，这两个值只用在 BRANCH 之前，但寄存器必须
 * 在该处不承载别的内容：被包住的作业会写一批暂存寄存器。每一处按作业占用的
 * 寄存器选（缺省用 16 号存值、14 号存地址，见 panvk_cmd_buffer.h 的
 * panvk_cond_render 宏）。
 *
 * 间接执行的守卫（state 的 guard）在谓词之后依次嵌套：计数的第 i 条命令执行条件、
 * 索引格式的两遍。两者都用调用处给的那一对暂存寄存器：地址进地址寄存器、载入的
 * 值进值寄存器，立即数 i+1 在载入之后写进地址寄存器的低半。三者都不开时一条
 * 指令也不录。
 *
 * 状态里的 suppressed 为真时整段不套：谓词、继承与守卫都不看，作业照常发出。
 * 光追命令借道计算派发落地，而三条 vkCmdTraceRays* 不受条件渲染控制，派发期间
 * 由调用处置这一位。
 */
// 文档：VK-CMD-COND

#ifndef PANVK_COND_RENDER_H
#define PANVK_COND_RENDER_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "genxml/cs_builder.h"

/* 一条命令流上的条件渲染状态。地址是谓词缓冲的 GPU 地址；执行条件是
 * 命令执行的条件（谓词非零时执行，或反转时为零时执行）。 */
struct panvk_cond_render_state {
   bool enabled;
   bool inherited;
   uint64_t addr;
   enum mali_cs_condition exec_cond;

   /* 本次发作业不套条件跳过，谓词与守卫都不看。光追命令借道计算派发落地
    * （vkCmdTraceRaysKHR 与两种间接），而三条 vkCmdTraceRays* 不在
    * VK_EXT_conditional_rendering 的受控命令清单里，派发期间由调用处置真，
    * 退出时恢复。这一位只在录制期有效，不进命令流；meta 的保存与恢复把它随
    * 本结构整份带走。 */
   bool suppressed;

   /* 间接执行的守卫。count 为真时第 index 条命令执行当且仅当 count_addr 处的
    * 32 位计数大于 index；fmt 为真时按 fmt_addr 处的索引格式（VkFormat 的原值）
    * 选一遍：want32 为真的一遍在格式为 42（DXGI_FORMAT_R32_UINT）时执行，为假的
    * 那一遍相反。三者都不开时包装不录守卫指令。 */
   struct {
      bool count;
      uint64_t count_addr;
      uint32_t index;
      bool fmt;
      uint64_t fmt_addr;
      bool want32;
   } guard;
};

/* 一次包装。active 为假时整段仍然录，不多录指令。pred_if、count_if 与 fmt_if 只在
 * 对应的条件开着时使用，end 按相反的次序关。 */
struct panvk_cond_render_ctx {
   bool active;
   bool pred_if;
   bool guard_count;
   bool guard_fmt;
   struct cs_if_else if_else;
   struct cs_if_else count_if;
   struct cs_if_else fmt_if;
};

/* 记录条件跳过之前的载入与 BRANCH。继承时从 inherit_flag 寄存器加
 * inherit_offset 读标志，非零即执行。guard 的两项在谓词之后接着嵌套。 */
static inline struct panvk_cond_render_ctx *
panvk_cond_render_begin(struct cs_builder *b,
                        const struct panvk_cond_render_state *state,
                        struct panvk_cond_render_ctx *ctx,
                        struct cs_index pred_val,
                        struct cs_index pred_addr,
                        struct cs_index inherit_flag,
                        unsigned inherit_offset)
{
   ctx->active = !state->suppressed &&
                 (state->enabled || state->inherited || state->guard.count ||
                  state->guard.fmt);
   ctx->pred_if = false;
   ctx->guard_count = false;
   ctx->guard_fmt = false;

   if (!ctx->active)
      return ctx;

   if (state->enabled) {
      /* 本命令缓冲自己设的谓词：从缓冲读 32 位值。 */
      cs_move64_to(b, pred_addr, state->addr);
      cs_load32_to(b, pred_val, pred_addr, 0);
      cs_if_start(b, &ctx->if_else, state->exec_cond, pred_val);
      ctx->pred_if = true;
   } else if (state->inherited) {
      /* 继承的谓词：子队列上下文的标志非零时执行。 */
      cs_load32_to(b, pred_val, inherit_flag, inherit_offset);
      cs_if_start(b, &ctx->if_else, MALI_CS_CONDITION_NEQUAL, pred_val);
      ctx->pred_if = true;
   }

   /* 计数：t = UMIN32(count, i+1) - (i+1)，t 为 0 时执行（对全部 32 位取值成立）。
    * 减法是模 2^32 的加法，立即数取 -(i+1) 的位型。 */
   ctx->guard_count = state->guard.count;
   if (ctx->guard_count) {
      const uint32_t next = state->guard.index + 1u;

      cs_move64_to(b, pred_addr, state->guard.count_addr);
      cs_load32_to(b, pred_val, pred_addr, 0);
      cs_move32_to(b, cs_extract32(b, pred_addr, 0), next);
      cs_umin32(b, pred_val, pred_val, cs_extract32(b, pred_addr, 0));
      cs_add32(b, pred_val, pred_val, (int32_t)(0u - next));
      cs_if_start(b, &ctx->count_if, MALI_CS_CONDITION_EQUAL, pred_val);
   }

   /* 索引格式：t = Format - 42，t 为 0 时是 32 位索引那一遍，否则是 16 位那一遍
    * （R16_UINT 与表外取值都归 16 位，与前端直接绘制的规则相同）。 */
   ctx->guard_fmt = state->guard.fmt;
   if (ctx->guard_fmt) {
      cs_move64_to(b, pred_addr, state->guard.fmt_addr);
      cs_load32_to(b, pred_val, pred_addr, 0);
      cs_add32(b, pred_val, pred_val, -42);
      cs_if_start(b, &ctx->fmt_if,
                  state->guard.want32 ? MALI_CS_CONDITION_EQUAL
                                      : MALI_CS_CONDITION_NEQUAL,
                  pred_val);
   }

   return ctx;
}

static inline void
panvk_cond_render_end(struct cs_builder *b, struct panvk_cond_render_ctx *ctx)
{
   if (!ctx->active)
      return;

   if (ctx->guard_fmt) {
      cs_if_end(b, &ctx->fmt_if);
      /* 关掉内层之后栈上是待补的那个 if 块（cs_if_end 的语义），下一次
       * cs_if_end 要求栈上是外层的块：先把内层的结束位置补齐。 */
      cs_flush_pending_if(b);
   }

   if (ctx->guard_count) {
      cs_if_end(b, &ctx->count_if);
      cs_flush_pending_if(b);
   }

   if (ctx->pred_if)
      cs_if_end(b, &ctx->if_else);
}

/* 包住一段作业。两个暂存寄存器由 pred_val 与 pred_addr 给出。 */
#define panvk_cond_render_wrap(__b, __state, __pred_val, __pred_addr,           \
                               __inherit_flag, __inherit_offset)               \
   for (struct panvk_cond_render_ctx __cond_ctx,                               \
        *__cond_p = panvk_cond_render_begin(__b, __state, &__cond_ctx,         \
                                            __pred_val, __pred_addr,           \
                                            __inherit_flag, __inherit_offset); \
        __cond_p != NULL;                                                      \
        panvk_cond_render_end(__b, __cond_p), __cond_p = NULL)

#endif /* PANVK_COND_RENDER_H */
