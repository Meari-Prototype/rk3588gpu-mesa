/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-BBAR
 */

/*
 * 缓冲与全局屏障的实现（模块文档
 * rk3588gpu-win/docs/d3d12/commands/buffer-barriers/）。
 *
 * pfnResourceBarrier（命令列表表下标 17，_0022 版原型）把一次调用的全部屏障
 * 项合成一条全局屏障交后端表的 cmd_barrier：一个项给出的一对阶段与访问掩码
 * 按位或进同一个合成，最后只录一次（后端一条 VkMemoryBarrier2 覆盖全部项；
 * 逐项的图像布局与子资源粒度归增强屏障，本入口不区分）。判定与换算在
 * d3d12_barrier_rules.h，照 vkd3d-proton：转换按前后状态与列表所属队列换算
 * （COMMON 视为全部阶段与内存读写，与着色器有关的状态取队列的着色器阶段），
 * UAV 两侧都按 UNORDERED_ACCESS 换算，别名与区间固定按全部阶段的内存写到
 * 读写；BEGIN_ONLY 什么也不做，END_ONLY 按完整屏障做，ATOMIC_COPY 与
 * ALIASING 两位按完整屏障做。队列由列表建立时的 QueueFlags 定
 * （d3d12_cmd_list_queue_flags）。转换的资源可为缓冲或
 * 纹理：纹理的子资源下标收 0xFFFFFFFF（全部）与小于子资源个数的值，其余写
 * 一行原因、跳过该项；缓冲只有一个子资源，不看这个字段。采样器反馈图的解析
 * 状态另补计算着色器的阶段与访问（RESOLVE_DEST 读改写、RESOLVE_SOURCE 只读，
 * 见 feedback_resolve_masks）：转码是内部计算着色器的存储图像访问，普通纹理的
 * 解析仍按颜色附件与解析阶段换算。
 *
 * 公共次序与拷贝、立即写入相同（d3d12_cmd_copy.c）：经
 * d3d12_cmd_list_dispatch_target 按转换表核对录制态并取列表、设备与当前命令
 * 缓冲（要列表的 QueueFlags）→ 逐项判定 → 合成条数非 0 时经后端表录制。参数不合法写一行原因、跳过该
 * 项（或整次调用），不进入出错态；后端缺失与后端失败按录制中的失败处理
 * （进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 */

#include "d3d12_cmd_barrier.h"

#include "d3d12_barrier_rules.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"

/* 转换屏障的资源核对：句柄为空或对象没有建出时写一行原因（之后只在详细开关
 * 下写，计数进汇总），不计入合成。 */
static void
transition_resource_rejected(D3D12DDI_HCOMMANDLIST hCommandList,
                             const void *resource)
{
   d3d12_log_first("pfnResourceBarrier", "transition not a created resource",
                   "pfnResourceBarrier: command list %p: transition resource "
                   "%p is not a created resource, the transition is not "
                   "synthesized",
                   hCommandList.pDrvPrivate, resource);
}

/* 反馈图在解析的两个状态里的阶段与访问。vkd3d-proton 对反馈图在
 * RESOLVE_DEST 取通用布局（读写皆可）、在 RESOLVE_SOURCE 取着色器只读
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:13237-13250]；本驱动的图像
 * 总在 GENERAL 布局（d3d12_barrier_rules.h 文件头），布局一项不产生动作，阶段
 * 与访问按转码的计算着色器补上：RESOLVE_DEST 读改写（反馈纹素是 64 位原子或），
 * RESOLVE_SOURCE 只读。普通纹理的解析仍按颜色附件与解析阶段换算，这一条只对
 * 反馈图生效。 */
static void
feedback_resolve_masks(uint32_t states, uint64_t *stages, uint64_t *access)
{
   if ((states & (uint32_t)D3D12DDI_RESOURCE_STATE_RESOLVE_DEST) != 0) {
      *stages |= D3D12_CMD_STAGE_COMPUTE_SHADER;
      *access |= D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE;
   }
   if ((states & (uint32_t)D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE) != 0) {
      *stages |= D3D12_CMD_STAGE_COMPUTE_SHADER;
      *access |= D3D12_CMD_ACCESS_SHADER_READ;
   }
}

void APIENTRY
d3d12_cmd_list_resource_barrier(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers)
{
   struct d3d12_device *dev;
   void *cmdbuf;
   const struct d3d12_cmd_list *list;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
   struct d3d12_barrier_combine combine;
   UINT i;

   /* 与 d3d12_cmd_list_recording_target 同一份解析（结束开着的渲染通道），
    * 另交出列表对象：换算要列表的 QueueFlags。 */
   list = d3d12_cmd_list_dispatch_target(hCommandList, "pfnResourceBarrier",
                                         &dev, &cmdbuf);
   if (list == NULL)
      return;
   queue_flags = d3d12_cmd_list_queue_flags(list);

   if (Count == 0) {
      d3d12_log_verbose("pfnResourceBarrier: command list %p: count 0, "
                        "nothing recorded",
                        hCommandList.pDrvPrivate);
      return;
   }
   if (pBarriers == NULL) {
      D3D12_LOG_ONCE("resource barrier null array",
                     "pfnResourceBarrier: command list %p: invalid argument: "
                     "pBarriers is NULL but Count=%u, the call is skipped",
                     hCommandList.pDrvPrivate, (unsigned)Count);
      return;
   }

   d3d12_barrier_combine_init(&combine);

   for (i = 0; i < Count; i++) {
      const D3D12DDIARG_RESOURCE_BARRIER_0022 *barrier = &pBarriers[i];
      /* err 只在判定返回 REJECT 之后读，判定先填后读，不用清零。 */
      struct d3d12_cmd_rules_error err;
      uint64_t src_stages = D3D12_CMD_STAGE_NONE;
      uint64_t src_access = D3D12_CMD_ACCESS_NONE;
      uint64_t dst_stages = D3D12_CMD_STAGE_NONE;
      uint64_t dst_access = D3D12_CMD_ACCESS_NONE;
      enum d3d12_barrier_item_action action;

      /* 标志先行，四类一致：拆分与未知位的判定不看类型。 */
      action = d3d12_barrier_flags_plan(barrier->Flags, &err);
      if (action == D3D12_BARRIER_ITEM_REJECT) {
         D3D12_LOG_ONCE(err.reason,
                        "pfnResourceBarrier: command list %p: pBarriers[%u] "
                        "%s=0x%x %s, the barrier is skipped",
                        hCommandList.pDrvPrivate, (unsigned)i, err.field,
                        (unsigned)err.value, err.reason);
         continue;
      }
      if (action == D3D12_BARRIER_ITEM_SKIP) {
         /* BEGIN_ONLY：拆分的前半什么也不做，后端屏障只等 END_ONLY 的
          * 那一半（合成的掩码来自 END_ONLY 或完整屏障的项）。 */
         d3d12_log_verbose("pfnResourceBarrier: command list %p: "
                           "pBarriers[%u] is BEGIN_ONLY, nothing recorded",
                           hCommandList.pDrvPrivate, (unsigned)i);
         continue;
      }

      switch ((unsigned)barrier->Type) {
      case D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION: {
         const struct d3d12_resource *resource =
            (const struct d3d12_resource *)
               barrier->Transition.hResource.pDrvPrivate;
         const D3D12DDIARG_CREATERESOURCE_0109 *desc;
         bool is_texture;

         if (resource == NULL || !d3d12_resource_is_created(resource)) {
            transition_resource_rejected(hCommandList, resource);
            continue;
         }
         desc = d3d12_resource_desc(resource);
         is_texture = desc != NULL && desc->ResourceType != D3D12DDI_RT_BUFFER;
         if (is_texture) {
            /* 纹理的子资源个数按建立时收下的描述算（mip × 层 × 平面），与
             * 纹理模块建对象时用的是同一个纯函数。 */
            uint64_t subresource_count =
               d3d12_texture_rules_subresource_count(desc);

            if (!d3d12_barrier_subresource_plan(barrier->Transition.Subresource,
                                                subresource_count, &err)) {
               D3D12_LOG_ONCE("transition Subresource rejected",
                              "pfnResourceBarrier: command list %p: "
                              "pBarriers[%u] %s=0x%x %s (%llu subresource(s)), "
                              "the transition is skipped",
                              hCommandList.pDrvPrivate, (unsigned)i, err.field,
                              (unsigned)err.value, err.reason,
                              (unsigned long long)subresource_count);
               continue;
            }
         }
         /* 前后两个状态的拒绝各用一个键（键里带字段名）：同一原因出现在两个
          * 字段上时各写第一次。 */
         if (!d3d12_barrier_states_convert(barrier->Transition.StateBefore,
                                           queue_flags, "StateBefore", &err,
                                           &src_stages, &src_access)) {
            D3D12_LOG_ONCE("transition StateBefore rejected",
                           "pfnResourceBarrier: command list %p: "
                           "pBarriers[%u] %s=0x%x %s, the transition is "
                           "skipped",
                           hCommandList.pDrvPrivate, (unsigned)i, err.field,
                           (unsigned)err.value, err.reason);
            continue;
         }
         if (!d3d12_barrier_states_convert(barrier->Transition.StateAfter,
                                           queue_flags, "StateAfter", &err,
                                           &dst_stages, &dst_access)) {
            D3D12_LOG_ONCE("transition StateAfter rejected",
                           "pfnResourceBarrier: command list %p: "
                           "pBarriers[%u] %s=0x%x %s, the transition is "
                           "skipped",
                           hCommandList.pDrvPrivate, (unsigned)i, err.field,
                           (unsigned)err.value, err.reason);
            continue;
         }
         /* 反馈图的解析是内部计算着色器的转码，两个状态的阶段与访问另补
          * （见 feedback_resolve_masks）。 */
         if (d3d12_texture_is_feedback(resource)) {
            feedback_resolve_masks((uint32_t)barrier->Transition.StateBefore,
                                   &src_stages, &src_access);
            feedback_resolve_masks((uint32_t)barrier->Transition.StateAfter,
                                   &dst_stages, &dst_access);
         }
         d3d12_log_verbose("pfnResourceBarrier: command list %p: pBarriers[%u]"
                           " transition flags 0x%x states 0x%x->0x%x converts "
                           "to stages 0x%llx->0x%llx, access 0x%llx->0x%llx "
                           "(resource %p, subresource 0x%x)",
                           hCommandList.pDrvPrivate, (unsigned)i,
                           (unsigned)barrier->Flags,
                           (unsigned)barrier->Transition.StateBefore,
                           (unsigned)barrier->Transition.StateAfter,
                           (unsigned long long)d3d12_barrier_stages_for_access(
                              src_stages, src_access),
                           (unsigned long long)d3d12_barrier_stages_for_access(
                              dst_stages, dst_access),
                           (unsigned long long)src_access,
                           (unsigned long long)dst_access, (const void *)resource,
                           (unsigned)barrier->Transition.Subresource);
         break;
      }
      case D3D12DDI_RESOURCE_BARRIER_TYPE_UAV:
         /* 资源可为空，也不按它细分：两侧都按 UNORDERED_ACCESS 换算，一条
          * 全局屏障覆盖队列的全部着色器阶段的 UAV 写。 */
         d3d12_barrier_uav_masks(queue_flags, &src_stages, &src_access,
                                 &dst_stages, &dst_access);
         d3d12_log_verbose("pfnResourceBarrier: command list %p: pBarriers[%u]"
                           " UAV barrier flags 0x%x (resource %p), queue "
                           "flags 0x%x: stages 0x%llx->0x%llx",
                           hCommandList.pDrvPrivate, (unsigned)i,
                           (unsigned)barrier->Flags,
                           barrier->UAV.hResource.pDrvPrivate,
                           (unsigned)queue_flags,
                           (unsigned long long)d3d12_barrier_stages_for_access(
                              src_stages, src_access),
                           (unsigned long long)d3d12_barrier_stages_for_access(
                              dst_stages, dst_access));
         break;
      case D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING:
         /* _0022 参数的联合里没有别名成员（别名被 0022 区间屏障取代，
          * DDI:1480、:1493）：详细行只记联合首指针（别名布局里是
          * hResourceBefore）。 */
         src_stages = D3D12_BARRIER_ALL_SRC_STAGES;
         src_access = D3D12_BARRIER_ALL_SRC_ACCESS;
         dst_stages = D3D12_BARRIER_ALL_DST_STAGES;
         dst_access = D3D12_BARRIER_ALL_DST_ACCESS;
         d3d12_log_verbose("pfnResourceBarrier: command list %p: pBarriers[%u]"
                           " aliasing barrier flags 0x%x (resource %p)",
                           hCommandList.pDrvPrivate, (unsigned)i,
                           (unsigned)barrier->Flags,
                           barrier->Ranged.hResource.pDrvPrivate);
         break;
      case D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED:
         /* 区间屏障按整机内存处理：子资源与 Range（字节区间）不参与判定。 */
         src_stages = D3D12_BARRIER_ALL_SRC_STAGES;
         src_access = D3D12_BARRIER_ALL_SRC_ACCESS;
         dst_stages = D3D12_BARRIER_ALL_DST_STAGES;
         dst_access = D3D12_BARRIER_ALL_DST_ACCESS;
         d3d12_log_verbose("pfnResourceBarrier: command list %p: pBarriers[%u]"
                           " ranged barrier flags 0x%x (resource %p)",
                           hCommandList.pDrvPrivate, (unsigned)i,
                           (unsigned)barrier->Flags,
                           barrier->Ranged.hResource.pDrvPrivate);
         break;
      default:
         D3D12_LOG_ONCE("resource barrier type",
                        "pfnResourceBarrier: command list %p: pBarriers[%u] "
                        "Type=%u is not one of D3D12DDI_RESOURCE_BARRIER_TYPE "
                        "(0..3), the barrier is skipped",
                        hCommandList.pDrvPrivate, (unsigned)i,
                        (unsigned)barrier->Type);
         continue;
      }

      d3d12_barrier_combine_add(&combine, src_stages, src_access, dst_stages,
                                dst_access);
   }

   if (combine.full_count == 0) {
      d3d12_log_verbose("pfnResourceBarrier: command list %p: no full barrier "
                        "in %u item(s), nothing recorded",
                        hCommandList.pDrvPrivate, (unsigned)Count);
      return;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("no command barrier backend",
                     "pfnResourceBarrier: command list %p: this build has no "
                     "command barrier backend, the global barrier is not "
                     "recorded",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   {
      HRESULT hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, combine.src_stages,
                                             combine.src_access,
                                             combine.dst_stages,
                                             combine.dst_access);

      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend barrier failed",
                        "pfnResourceBarrier: command list %p: backend "
                        "cmd_barrier returned HRESULT 0x%08lx (%u item(s) "
                        "combined, stages 0x%llx->0x%llx, access "
                        "0x%llx->0x%llx), the global barrier is not recorded",
                        hCommandList.pDrvPrivate, (unsigned long)hr,
                        (unsigned)Count,
                        (unsigned long long)combine.src_stages,
                        (unsigned long long)combine.dst_stages,
                        (unsigned long long)combine.src_access,
                        (unsigned long long)combine.dst_access);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }
   d3d12_log_verbose("pfnResourceBarrier: command list %p: %u item(s), %u "
                     "combined into one global barrier: stages 0x%llx->0x%llx,"
                     " access 0x%llx->0x%llx",
                     hCommandList.pDrvPrivate, (unsigned)Count,
                     combine.full_count,
                     (unsigned long long)combine.src_stages,
                     (unsigned long long)combine.dst_stages,
                     (unsigned long long)combine.src_access,
                     (unsigned long long)combine.dst_access);
}
