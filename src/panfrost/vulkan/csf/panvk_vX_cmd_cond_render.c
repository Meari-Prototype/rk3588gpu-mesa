/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * VK_EXT_conditional_rendering 的两个入口。开始与结束都不录指令，只改命令缓冲
 * 的状态：条件跳过在每次发作业之前由 csf/panvk_cond_render.h 的包装录下。
 */
// 文档：VK-CMD-COND

#include "panvk_buffer.h"
#include "panvk_cmd_buffer.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginConditionalRenderingEXT)(
   VkCommandBuffer commandBuffer,
   const VkConditionalRenderingBeginInfoEXT *pConditionalRenderingBegin)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, pConditionalRenderingBegin->buffer);

   /* 开始已经开着的区间与结束没开着的区间都是应用的错误用法，Vulkan 的合法使用
    * 规则要求应用不这样调，这里用断言固定下来。 */
   assert(!cmdbuf->state.cond_render.enabled);

   cmdbuf->state.cond_render.enabled = true;
   cmdbuf->state.cond_render.addr = panvk_buffer_gpu_ptr(
      buffer, pConditionalRenderingBegin->offset);

   /* 执行的条件：不反转时谓词非零才执行，反转时为零才执行。 */
   const bool inverted = pConditionalRenderingBegin->flags &
                         VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT;

   cmdbuf->state.cond_render.exec_cond =
      inverted ? MALI_CS_CONDITION_EQUAL : MALI_CS_CONDITION_NEQUAL;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndConditionalRenderingEXT)(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   assert(cmdbuf->state.cond_render.enabled);
   cmdbuf->state.cond_render.enabled = false;
}
