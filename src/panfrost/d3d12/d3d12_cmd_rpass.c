/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-X12-RPASS
 */

/*
 * 显式渲染通道的两个入口（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/render-pass-ddi/）。
 *
 * 规则头（d3d12_rpass_rules.h）把 pfnBeginRenderPass 的输入换成一份通道计划：
 * 上光栅的附件与槽位、各附件的加载方式与清除值、深度模板的面、结束时的解析清
 * 单、挂起与恢复。本文件按计划操作命令列表：建绑定快照（与 pfnOMSetRenderPass
 * 同一处建法，d3d12_cmd_rt.c 的 d3d12_cmd_rt_targets_fill）、立即开 Vulkan 渲
 * 染（d3d12_cmd_pass.c 的 d3d12_cmd_pass_open_explicit）、记下显式状态；结束时
 * 按清单逐项解析（d3d12_cmd_resolve.c 导出的 d3d12_cmd_resolve_record，不开谓
 * 词区间）并清状态。
 *
 * 与推断的关系：显式通道开着期间被屏障、查询、立即写入等断开之后，绘制一侧的
 * 开通道请求照推断按绑定重开，加载方式一律 LOAD、深度模板按本通道记下的面挂
 * （d3d12_cmd_pass.c 的 cmd_pass_apply_explicit_faces）。存储一律 STORE：存储
 * 方式在开通道时就要定，断开后再开只能 LOAD，按 DONT_CARE 存会丢掉通道里已经
 * 写进的内容。解析放在最后一次结束 Vulkan 渲染之后，与 vkd3d-proton 不开
 * tiler_suspend_resume_relax_load_store_op 时相同。
 *
 * 渲染通道不在 D3D12 的条件渲染名单里：结束时的解析不开谓词区间，开通道的
 * CLEAR 在谓词区间之外（本来就是）。
 *
 * 分配失败分两处：绑定快照的分配失败在开通道之前发生，这一次请求不成立（原因
 * 由 d3d12_cmd_rt_targets_fill 写）；解析清单的分配失败在通道开成之后发生，通
 * 道照开、这一次不记解析（结束时也就不解析）。两处都不进出错态。后端失败按
 * d3d12_cmd_list_backend_failed 处理。
 */

#include "d3d12_cmd_rpass.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_resolve.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_queue_rules.h"

/* 释放解析清单：每项的子资源数组与清单数组各是一块分配。清单指针与个数清零
 * （下一次 BeginRenderPass 重新分配）。state 为空时什么也不做。 */
static void
rpass_resolves_free(struct d3d12_cmd_rpass_state *state)
{
   uint32_t i;

   if (state == NULL)
      return;
   if (state->resolves != NULL) {
      for (i = 0; i < state->resolve_count; i++)
         free(state->resolves[i].subresources);
      free(state->resolves);
   }
   state->resolves = NULL;
   state->resolve_count = 0;
}

void
d3d12_cmd_rpass_reset(struct d3d12_cmd_rpass_state *state)
{
   if (state == NULL)
      return;
   rpass_resolves_free(state);
   state->active = false;
   state->suspending = false;
   state->depth_attach = false;
   state->stencil_attach = false;
   state->flags = 0;
}

void
d3d12_cmd_rpass_cleanup(struct d3d12_cmd_rpass_state *state)
{
   d3d12_cmd_rpass_reset(state);
}

/* 把计划里的解析清单深拷进状态：清单数组与每项的子资源数组各分配一块，拷完之
 * 后 params.pSubresourceParameters 指向自己的拷贝（应用的数组在 EndRenderPass
 * 之前可以改写）。分配失败写一行原因、丢掉已经拷的部分、这一次不记解析（通道
 * 照开，结束时不解析），不进出错态。规则头已保证每项的子资源个数非 0、子数组
 * 非空。 */
static void
rpass_resolves_record(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                      struct d3d12_cmd_rpass_state *state,
                      const struct d3d12_rpass_plan *plan)
{
   uint32_t i;

   if (plan->resolve_count == 0)
      return;

   state->resolves = (struct d3d12_cmd_rpass_resolve *)
      calloc(plan->resolve_count, sizeof(*state->resolves));
   if (state->resolves == NULL) {
      D3D12_LOG_ONCE("render pass resolve list alloc failed",
                     "%s: command list %p: cannot allocate %u resolve item(s) "
                     "of %llu bytes, the render pass is opened without "
                     "resolves",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned)plan->resolve_count,
                     (unsigned long long)sizeof(*state->resolves));
      return;
   }
   state->resolve_count = plan->resolve_count;

   for (i = 0; i < plan->resolve_count; i++) {
      struct d3d12_cmd_rpass_resolve *item = &state->resolves[i];
      const D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_PARAMETERS_0053 *params =
         plan->resolve[i].params;
      size_t bytes =
         (size_t)params->SubresourceCount * sizeof(*item->subresources);

      item->aspect = plan->resolve[i].aspect;
      item->desc_index = plan->resolve[i].desc_index;
      item->params = *params;
      item->subresources =
         (D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 *)
            malloc(bytes);
      if (item->subresources == NULL) {
         D3D12_LOG_ONCE("render pass resolve subresources alloc failed",
                        "%s: command list %p: cannot allocate %u subresource "
                        "parameter(s) of %llu bytes for resolve item %u "
                        "(aspect %u, index %u), the render pass is opened "
                        "without resolves",
                        entry, hCommandList.pDrvPrivate,
                        (unsigned)params->SubresourceCount,
                        (unsigned long long)bytes, (unsigned)i,
                        (unsigned)item->aspect, (unsigned)item->desc_index);
         rpass_resolves_free(state);
         return;
      }
      memcpy(item->subresources, params->pSubresourceParameters, bytes);
      item->params.pSubresourceParameters = item->subresources;
   }
}

/* 收掉一个还没有结束的显式通道：结束 Vulkan 渲染（已关时什么也不做），不带挂
 * 起位时按清单逐项解析，最后清绑定快照（RTV、DSV 不传播出通道）、显式状态与清
 * 单。解析的每个子资源经 d3d12_cmd_resolve_record 录一次，谓词区间不开；SrcRect
 * 全 0 交空指针表示整个子资源，Format 与 ResolveMode 取参数里的。
 *
 * 结束失败（后端失败，列表已进出错态）时状态留着：命令缓冲里的通道还没有结
 * 束，关闭时的收尾再结束一次，清单随复位或销毁释放。 */
static void
rpass_finish(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
             struct d3d12_cmd_list *list, struct d3d12_cmd_pass *pass,
             struct d3d12_cmd_rpass_state *state, struct d3d12_device *dev,
             void *cmdbuf)
{
   uint32_t i;

   if (!state->active)
      return;

   if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
      return;

   if (state->suspending) {
      d3d12_log_verbose(
         "%s: command list %p: suspended render pass ended without resolves, "
         "%u item(s) left to the resuming pass, flags 0x%x",
         entry, hCommandList.pDrvPrivate, (unsigned)state->resolve_count,
         state->flags);
   } else {
      for (i = 0; i < state->resolve_count; i++) {
         const struct d3d12_cmd_rpass_resolve *item = &state->resolves[i];
         const D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_PARAMETERS_0053 *params =
            &item->params;
         uint32_t s;

         for (s = 0; s < params->SubresourceCount; s++) {
            const D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 *sub =
               &item->subresources[s];
            const D3D12DDI_RECT *rect = NULL;

            if (sub->SrcRect.left != 0 || sub->SrcRect.top != 0 ||
                sub->SrcRect.right != 0 || sub->SrcRect.bottom != 0)
               rect = &sub->SrcRect;
            d3d12_cmd_resolve_record(
               entry, hCommandList, params->hDstResource, sub->DstSubresource,
               sub->DstX, sub->DstY, params->hSrcResource,
               sub->SrcSubresource, rect, params->Format,
               (uint32_t)params->ResolveMode, false, false);
         }
      }
      d3d12_log_verbose("%s: command list %p: render pass ended: %u resolve "
                        "item(s), flags 0x%x",
                        entry, hCommandList.pDrvPrivate,
                        (unsigned)state->resolve_count, state->flags);
   }

   d3d12_cmd_rt_targets_clear(list);
   d3d12_cmd_pass_explicit_end(pass);
   d3d12_cmd_rpass_reset(state);
}

/* 关键行里的各项开始与结束类型（"b/e b/e"）。类型数组只在指针非空、下标在个
 * 数之内时读；没有渲染目标时写 "none"。输出缓冲至少 8 字节。 */
static void
rpass_format_target_types(const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *targets,
                          uint32_t count, char *out, size_t out_size)
{
   size_t used = 0;
   uint32_t i;

   out[0] = '\0';
   for (i = 0; i < count && targets != NULL && used + 8u < out_size; i++) {
      int n = snprintf(out + used, out_size - used, "%s%u/%u",
                       i == 0 ? "" : " ",
                       (unsigned)targets[i].BeginningAccess.Type,
                       (unsigned)targets[i].EndingAccess.Type);

      if (n <= 0 || (size_t)n >= out_size - used)
         break;
      used += (size_t)n;
   }
   if (used == 0)
      snprintf(out, out_size, "none");
}

void APIENTRY
d3d12_cmd_list_begin_render_pass(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT NumRenderTargets,
   const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *pRenderTargets,
   const D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 *pDepthStencil,
   D3D12DDIARG_RENDER_PASS_FLAGS_0053 Flags)
{
   const char *entry = "pfnBeginRenderPass";
   struct d3d12_cmd_list *list;
   struct d3d12_cmd_pass *pass;
   struct d3d12_cmd_rpass_state *state;
   struct d3d12_device *dev;
   void *cmdbuf;
   struct d3d12_rpass_request req;
   struct d3d12_rpass_plan plan;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE colors[D3D12_RPASS_MAX_RENDER_TARGETS];
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *dsv_handle = NULL;
   struct d3d12_texture_target_record dsv_rec;
   char target_types[96];
   char ds_types[48];
   uint32_t flags = (uint32_t)Flags;
   uint32_t plan_flags;
   bool stencil_plane = false;
   uint32_t i;

   rpass_format_target_types(pRenderTargets, (uint32_t)NumRenderTargets,
                             target_types, sizeof(target_types));
   if (pDepthStencil != NULL) {
      snprintf(ds_types, sizeof(ds_types), "%u/%u %u/%u",
               (unsigned)pDepthStencil->DepthBeginningAccess.Type,
               (unsigned)pDepthStencil->DepthEndingAccess.Type,
               (unsigned)pDepthStencil->StencilBeginningAccess.Type,
               (unsigned)pDepthStencil->StencilEndingAccess.Type);
   } else {
      snprintf(ds_types, sizeof(ds_types), "none");
   }
   d3d12_log_first(entry, "call",
                   "%s: command list %p: %u render target(s), flags 0x%x, "
                   "begin/end types %s, depth/stencil begin/end types %s",
                   entry, hCommandList.pDrvPrivate, (unsigned)NumRenderTargets,
                   flags, target_types, ds_types);

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;
   pass = d3d12_cmd_list_pass_rw(list);
   state = d3d12_cmd_list_rpass_rw(list);
   if (pass == NULL || state == NULL) {
      D3D12_LOG_ONCE("no render pass state",
                     "%s: command list %p: the list object has no render pass "
                     "state, the call is ignored",
                     entry, hCommandList.pDrvPrivate);
      return;
   }

   /* 只有图形队列的直接列表能开渲染通道：Bundle 由公共解析拒绝（运行时不把这
    * 一项交给 Bundle），计算与拷贝列表写一行原因、忽略。 */
   if ((unsigned)d3d12_queue_flags_type(d3d12_cmd_list_queue_flags(list)) !=
       (unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_3D) {
      d3d12_log_once(entry, "not a graphics command list",
                     "%s: command list %p: QueueFlags=0x%x is not a graphics "
                     "command list, the render pass is ignored",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned)d3d12_cmd_list_queue_flags(list));
      return;
   }

   /* 已有显式通道：写一行原因，先按 EndRenderPass 收掉旧的（挂起的结束不解
    * 析）。带恢复位而仍有打开的通道是应用的错误，同样收掉旧的。 */
   if (state->active) {
      d3d12_log_once(entry, "previous render pass still open",
                     "%s: command list %p: a render pass (flags 0x%x) is still "
                     "open when flags=0x%x begins another one, the open pass "
                     "is ended first",
                     entry, hCommandList.pDrvPrivate, state->flags, flags);
      rpass_finish(entry, hCommandList, list, pass, state, dev, cmdbuf);
      if (pass->open)
         return;
   }

   /* 深度模板：句柄为 0 表示没有绑定。先按 DSV 读一次记录取格式的平面数与只读
    * 标志——规则头按"有没有模板面"决定模板一面的挂载与解析；建快照时按计划的
    * 下标再读一次（同一处建法）。
    *
    * 句柄自认非 0 而记录读不回来（不在 DSV 堆里）或记录为空（建视图时资源为
    * 空）时，这一面按没有深度模板处理、通道仍然开：与 pfnOMSetRenderTargets、
    * pfnClearDepthStencilView 对同类句柄的忽略口径一致（d3d12_cmd_rt.c 的同形
    * 判定），不因一个坏句柄拒掉整次调用。这时这一面的 CLEAR 与 RESOLVE 随
    * req.ds 丢掉，必须写一行原因，否则开发板上只看得到"没有清、没有解析"而查
    * 不出是哪一个句柄。 */
   memset(&dsv_rec, 0, sizeof(dsv_rec));
   if (pDepthStencil != NULL && pDepthStencil->cpuDescriptor.ptr != 0) {
      if (!d3d12_texture_target_record_read(pDepthStencil->cpuDescriptor,
                                            D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV,
                                            &dsv_rec)) {
         d3d12_log_once(entry, "depth stencil handle not in a DSV heap",
                        "%s: command list %p: pDepthStencil: handle %p is not "
                        "in a DSV heap, view, format and flags are unavailable "
                        "(the record is not read), the depth stencil face is "
                        "treated as not bound and its CLEAR and RESOLVE "
                        "accesses are dropped",
                        entry, hCommandList.pDrvPrivate,
                        (void *)(uintptr_t)pDepthStencil->cpuDescriptor.ptr);
         memset(&dsv_rec, 0, sizeof(dsv_rec));
      } else if (dsv_rec.view == 0) {
         d3d12_log_once(entry, "depth stencil view record empty",
                        "%s: command list %p: pDepthStencil: handle %p: the "
                        "view record is empty (view %llu, format %u, flags "
                        "0x%x), the depth stencil face is treated as not bound "
                        "and its CLEAR and RESOLVE accesses are dropped",
                        entry, hCommandList.pDrvPrivate,
                        (void *)(uintptr_t)pDepthStencil->cpuDescriptor.ptr,
                        (unsigned long long)dsv_rec.view,
                        (unsigned)dsv_rec.format, (unsigned)dsv_rec.flags);
         memset(&dsv_rec, 0, sizeof(dsv_rec));
      } else {
         dsv_handle = &pDepthStencil->cpuDescriptor;
         stencil_plane =
            d3d12_format_plane_count((DXGI_FORMAT)dsv_rec.format) >= 2;
      }
   }

   /* 只读标志的另一半条件由调用方核（规则头只判标志，见
    * d3d12_rpass_rules.h 文件头）：带 BIND_READ_ONLY_DEPTH（0x8）或
    * BIND_READ_ONLY_STENCIL（0x10）时描述符必须是该面只读的 DSV。DSV 缺对应的
    * 只读标志时写一行原因（视图、格式、DSV 的标志与要求的面），并把该位从交给
    * 规则头的标志里去掉：那一面不上光栅、内容保留，与未绑定相同。 */
   plan_flags = flags;
   if (dsv_handle != NULL) {
      if ((flags & (uint32_t)D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH) !=
              0 &&
          (dsv_rec.flags &
           (uint32_t)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) == 0) {
         d3d12_log_once(entry, "depth face not read-only",
                        "%s: command list %p: flags=0x%x asks for a read-only "
                        "depth binding but depth stencil view %p (format %u, "
                        "flags 0x%x) has no read-only depth flag, the depth "
                        "face is not bound for raster",
                        entry, hCommandList.pDrvPrivate, flags,
                        (void *)(uintptr_t)dsv_rec.view, (unsigned)dsv_rec.format,
                        (unsigned)dsv_rec.flags);
         plan_flags &=
            ~(uint32_t)D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH;
      }
      if ((flags &
           (uint32_t)D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_STENCIL) != 0 &&
          (dsv_rec.flags &
           (uint32_t)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) == 0) {
         d3d12_log_once(entry, "stencil face not read-only",
                        "%s: command list %p: flags=0x%x asks for a read-only "
                        "stencil binding but depth stencil view %p (format %u, "
                        "flags 0x%x) has no read-only stencil flag, the "
                        "stencil face is not bound for raster",
                        entry, hCommandList.pDrvPrivate, flags,
                        (void *)(uintptr_t)dsv_rec.view, (unsigned)dsv_rec.format,
                        (unsigned)dsv_rec.flags);
         plan_flags &=
            ~(uint32_t)D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_STENCIL;
      }
   }

   memset(&req, 0, sizeof(req));
   req.target_count = (uint32_t)NumRenderTargets;
   req.targets = pRenderTargets;
   req.ds = dsv_handle != NULL ? pDepthStencil : NULL;
   req.flags = plan_flags;
   req.stencil_plane = stencil_plane;

   d3d12_rpass_plan_make(&req, &plan);
   if (plan.error != D3D12_RPASS_OK) {
      d3d12_log_once(entry, d3d12_rpass_error_name(plan.error),
                     "%s: command list %p: %s: %s (index %u, value %u), "
                     "NumRenderTargets=%u flags=0x%x, the render pass is "
                     "ignored",
                     entry, hCommandList.pDrvPrivate,
                     d3d12_rpass_error_name(plan.error),
                     plan.error_field != NULL ? plan.error_field : "unknown",
                     (unsigned)plan.error_index, (unsigned)plan.error_value,
                     (unsigned)NumRenderTargets, flags);
      return;
   }
   if (plan.unknown_flags != 0) {
      d3d12_log_once(entry, "unknown render pass flags",
                     "%s: command list %p: flags=0x%x has bits 0x%x outside "
                     "the five known ones, the render pass is opened and those "
                     "bits are ignored",
                     entry, hCommandList.pDrvPrivate, flags,
                     (unsigned)plan.unknown_flags);
   }

   /* 建绑定快照并装成列表的当前绑定：上光栅的颜色附件按计划的槽位压紧，深度
    * 模板只在计划有面上光栅时进快照（两面都不上时不绑 DSV）。快照的分配失败
    * 写原因、这一次请求不成立。 */
   for (i = 0; i < plan.color_count; i++)
      colors[i] = pRenderTargets[plan.color[i].desc_index].cpuDescriptor;
   if (!d3d12_cmd_rt_targets_fill(list, entry, plan.color_count, colors, FALSE,
                                  plan.dsv_bound ? dsv_handle : NULL))
      return;

   /* 立即开 Vulkan 渲染：参数由快照算出，再按计划改各附件的加载方式、清除值
    * 与深度模板的面。开失败按后端失败处理，这一次请求不成立。 */
   if (!d3d12_cmd_pass_open_explicit(pass, hCommandList, dev, cmdbuf,
                                     d3d12_cmd_list_rt_targets(list), &plan))
      return;

   /* 记下显式状态与解析清单的深拷贝。清单分配失败只丢解析（原因已写）。 */
   state->active = true;
   state->suspending = plan.suspending;
   state->depth_attach = plan.depth_attach;
   state->stencil_attach = plan.stencil_attach;
   state->flags = flags;
   rpass_resolves_record(entry, hCommandList, state, &plan);

   d3d12_log_verbose(
      "%s: command list %p: render pass recorded: %u color slot(s), depth %d, "
      "stencil %d, %u resolve item(s), flags 0x%x",
      entry, hCommandList.pDrvPrivate, (unsigned)plan.color_count,
      (int)plan.depth_attach, (int)plan.stencil_attach,
      (unsigned)state->resolve_count, flags);
}

void APIENTRY
d3d12_cmd_list_end_render_pass(D3D12DDI_HCOMMANDLIST hCommandList)
{
   const char *entry = "pfnEndRenderPass";
   struct d3d12_cmd_list *list;
   struct d3d12_cmd_pass *pass;
   struct d3d12_cmd_rpass_state *state;
   struct d3d12_device *dev;
   void *cmdbuf;

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;
   pass = d3d12_cmd_list_pass_rw(list);
   state = d3d12_cmd_list_rpass_rw(list);
   if (pass == NULL || state == NULL)
      return;

   if (!state->active) {
      d3d12_log_once(entry, "no render pass open",
                     "%s: command list %p: there is no render pass to end, the "
                     "call is ignored",
                     entry, hCommandList.pDrvPrivate);
      return;
   }

   /* 公共解析已经结束开着的 Vulkan 渲染（通道状态记为已关），这里按清单解析并
    * 清状态。 */
   d3d12_log_first(entry, "call",
                   "%s: command list %p: %u resolve item(s), flags 0x%x",
                   entry, hCommandList.pDrvPrivate,
                   (unsigned)state->resolve_count, state->flags);
   rpass_finish(entry, hCommandList, list, pass, state, dev, cmdbuf);
}
