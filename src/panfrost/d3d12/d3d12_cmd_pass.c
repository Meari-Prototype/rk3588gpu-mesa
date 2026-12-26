/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-RT-PASS
 */

/*
 * 渲染通道推断的前端实现（模块文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/）。
 *
 * 通道状态（struct d3d12_cmd_pass，d3d12_cmd_pass.h）内嵌在命令列表对象里
 * （d3d12_cmd_list_state.h）：open 表示当前命令缓冲里开着一个渲染通道，binding 是
 * 开通道时的附件快照。四个时机推进状态：绘制一侧的开通道请求
 * （d3d12_cmd_pass_open_for_binding：绑定相同不动，不同先结束再开，没开直接
 * 开）；两个公共解析回真之前与关闭录全屏障之前（d3d12_cmd_pass_end：没开不
 * 动）；复位视为已关（d3d12_cmd_pass_reset），销毁释放快照
 * （d3d12_cmd_pass_cleanup）；两种清除开的小通道（d3d12_cmd_rt.c 的
 * rt_clear_begin_pass：开成之后把状态记成开着、快照记成只含该视图的一份）。
 *
 * 待清（整视图清除的推迟，调用方在公共解析与两种清除处接入）：整视图的清除
 * 可以不开小通道，先记进命令列表的待清表（struct d3d12_cmd_pass_pending，
 * d3d12_cmd_pass.h，按需堆分配），等下一个绑定了该视图的通道按 LOAD_OP_CLEAR
 * 开（并入加载），或在兑现点一次清掉。Mali 是分块渲染：通道开始按附件的加载
 * 方式决定预载还是填清除值，清除并入通道开头就省掉一次整幅写回与一次整幅预
 * 载。D3D12 整子资源的清除完全替换旧内容，推迟到通道开头一次完成不改变结果
 * （DirectX-Specs 的 D3D12EnhancedBarriers.md"Full-Subresource Clear, Copy or
 * Discard"一节）。做法与 vkd3d-proton 的推迟清除相同（libs/vkd3d/command.c 的
 * d3d12_command_list_defer_attachment_clear、d3d12_command_list_flush_clears、
 * d3d12_command_list_execute_deferred_clear）。各入口的规则：
 *
 * - record_same、record_overlap 与 pending_overlaps 是纯判定（签名见
 *   d3d12_cmd_pass.h）；pending_overlaps 在子资源重叠之外还要求要清的面有交集。
 *   不按视图句柄作身份：同一个子资源的只读与可写 DSV 是同一个视图（只读标志
 *   不进视图参数），单测的假后端又给所有视图交回同一个句柄，句柄分不出不同
 *   的子资源，所以按记录的七项字段比较。
 * - defer_clear 把一项整视图清除记为待清，次序：开着的通道的附件与它重叠时
 *   先结束通道（清除要排在之后的绘制之前，开着的通道里后面的绘制会写同一子
 *   资源）；表里有重叠而不是同一视图的项时先兑现旧的（先清的先兑现，保住次
 *   序）；有同一视图的项时合并（颜色整份换新值，深度模板按面并，记录换成新
 *   的，取新的只读标志）；表满时全部兑现再记新的；否则追加到表尾。待清表分
 *   配失败回假，调用方照旧立即清除；其余结果都回真（途中后端失败时列表已进
 *   出错态）。
 * - flush_pending 兑现全部待清：先结束开着的通道，再按记下的次序逐项兑现；
 *   与 defer_clear 的重叠兑现共用一处（cmd_pass_flush_matching，static）。成
 *   功或没有待清回真、表清空；任一步后端失败回假、表清空（列表已进出错态）。
 * - flush_overlapping 在立即执行的清除（d3d12_cmd_rt.c 的 rt_clear_record：带
 *   矩形，或整视图而推迟不成）开小通道之前，兑现与本次清除子资源重叠且面有交
 *   集的项（包括同一视图），其余留在表里。D3D12 命令列表里的操作按录制次序生
 *   效，先录的整视图清除必须落在后录的矩形清除之前，否则整视图清除会盖掉矩形
 *   区域。做法同 vkd3d-proton 的 d3d12_command_list_clear_attachment：带矩形的
 *   清除先调 d3d12_command_list_flush_clears(list, resource, range)。不同之处：
 *   vkd3d-proton 按视图的全部面判重叠，本驱动按本次要清的面判，只清模板时挂着
 *   的深度清除继续等待并入。
 * - drop_pending 丢掉全部待清、不调后端（出错态的关闭用）；复位同样只清个数
 *   不释放（旧录制已在关闭时兑现或随出错态作废），销毁释放表。
 * - 兑现一项（cmd_pass_pending_execute，static）就是开一个只含该视图、
 *   LOAD_OP_CLEAR 的小通道随即结束：渲染参数与两种清除开小通道的逐字段相同
 *   （d3d12_cmd_rt.c 两种清除填 params 的两段），绑定快照只含该视图。
 * - 开通道前并入待清（cmd_pass_merge_pending，d3d12_cmd_pass_open_for_binding
 *   调用）：待清项与本次绑定的附件是同一视图、且覆盖整个渲染区域与全部层时，
 *   该附件的加载方式改为 LOAD_OP_CLEAR 并带清除值、从表里删去；与新附件子资
 *   源重叠而不能并入的项在开通道之前兑现；其余留在表里。多视图通道（视图掩码
 *   非 0）里一项也不并入，按兑现处理：Vulkan 的加载清除只清 viewMask 选中的视
 *   图，D3D12 的清除覆盖全部数组层。公共解析与关闭也在写入命令缓冲的命令之前
 *   兑现全部待清（关闭在录全屏障之前），出错态的关闭丢掉。
 *
 * 开通道的渲染参数从绑定快照算出：
 *
 * - 颜色附件按 OMSetRenderTargets 的槽位排列，个数是绑定快照的槽位数；空槽
 *   的视图为空、照占一个附件位。加载一律 LOAD，存储一律 STORE（存储不经参数
 *   交，换算在 d3d12_draw_panvk.c 写定）；LOAD 不用清除值，清除值字段写 0
 *   （并入待清的附件改为 LOAD_OP_CLEAR 并带清除值）。
 * - 深度与模板按 DSV 格式的平面挂：两平面的格式（R24G8 与 R32G8X24 两族）两
 *   面都挂，单平面的格式只挂深度一面——与纹理一节 DSV 视图的 aspect 同一规
 *   则（d3d12_texture_view.c 的视图 aspect 按视图格式的平面数），挂载的面不
 *   超出视图的 aspect，PanVK 一侧建渲染状态按视图的 aspect 核对。只读标志是
 *   DSV 记录里的原值（0x1 只读深度、0x2 只读模板）；深度模板视图为空（没有
 *   绑定）时两面都不挂。
 * - 渲染区域取非空附件（颜色槽与深度模板槽）该 mip 尺寸的最小值，没有非空
 *   附件时取设备的帧缓冲上限（D3D12_CMD_PASS_FB_MAX_EXTENT），起点为 0；层数
 *   取非空附件层数的最小值。没有附件时，推断与显式两种通道按绑定的管线取层数：
 *   管线写层号（最后一个光栅前阶段输出 SV_RenderTargetArrayIndex）或带视图实例
 *   化时取设备上限（D3D12_CMD_PASS_FB_MAX_LAYERS），否则取 1；开着的无附件通道
 *   层数与这次要的不同按"绑定不同"处理，先结束再开，加载一律 LOAD。规则只在三
 *   处：层数的判定 d3d12_cmd_pass_draw_layer_count，层数是否相同
 *   cmd_pass_layers_same，管线是否写层号 d3d12_cmd_draw.c 的 layered。显式通道
 *   开在 BeginRenderPass 处，还不知道之后绑的管线，按不写层号开（没有附件时 1
 *   层），之后的绘制按管线结束再开；没有附件时结束再开不涉及任何附件的加载与
 *   存储，显式状态与强制采样数照旧。不带管线的开通道请求
 *   （d3d12_cmd_pass_open_for_binding）没有附件时取上限，它开着的通道由下一次
 *   绘制按管线纠正。与 vkd3d-proton 不同：它没有附件时层数一律取设备上限
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:15176-15200]。理由：平铺架
 *   构上平铺器为每层建分块列表，堆的占用随层数线性增长，256 层的无附件通道会
 *   把平铺器堆用满；不写层号的管线只画进 0 号层，取 1 不改变结果。写层号的管
 *   线保持上限：Vulkan 对不小于通道层数的层号只写 "fragment shaders may: be
 *   executed" [参考: ext-src/vulkan-docs/chapters/interfaces.adoc:3687-3690]，
 *   取 1 不保证这些片元的 UAV 写入发生。
 * - 视图掩码取开通道请求交的值（绘制一侧按有效层掩码交，见
 *   d3d12_vinst_rules.h）；0 是单视图。开着的通道的掩码与请求的不同按"绑定不
 *   同"处理：先结束再开，重开的加载一律 LOAD。两种清除开的小通道与兑现的待清
 *   交 0（D3D12 的清除覆盖视图的全部数组层，多视图通道里只清 viewMask 选中的
 *   视图，d3d12_cmd_rt.c 的 rt_clear_record 因此先结束多视图通道）。
 *
 * 开或结束失败按后端失败处理（d3d12_cmd_list_backend_failed：进入出错态并报
 * 一次）。开失败通道保持已关（通道没有开成）；结束失败通道保持开着（命令缓
 * 冲里的通道还没有结束，关闭时的收尾再结束一次）。快照的分配失败写一行原因、
 * 回假，不进出错态：快照在开通道之前备好，分配失败时通道还没有开，这一次请
 * 求没有发生。通道的开与关只在详细开关下写。
 *
 * 每个渲染通道结束之后（d3d12_cmd_pass_end，所有入口开的通道都经它结束）按它
 * 的附件录一条附件写入屏障，后一个通道预载的附件才能看到前一个通道写回的内
 * 容：D3D12 对同一视图上先后的清除与绘制不要求屏障，Vulkan 的两个渲染通道之间
 * 却没有隐含次序（规则与依据见 d3d12_cmd_pass.h 的
 * d3d12_cmd_pass_end_sync_masks）。
 *
 * 显式渲染通道（pfnBeginRenderPass，d3d12_cmd_rpass.c）与推断共用同一份通道
 * 状态与同一份附件快照：入口先经 d3d12_cmd_list_recording_target 结束开着的推
 * 断通道并兑现待清，把上光栅的描述符按槽位建进绑定快照（d3d12_cmd_rt.c 的
 * d3d12_cmd_rt_targets_fill），再调 d3d12_cmd_pass_open_explicit 立即开
 * Vulkan 渲染（与 vkd3d-proton 等到第一次绘制或结束才开不同：本驱动的推断以
 * "开着的通道 + 绑定快照"为状态，开在入口处不必另记"欠着的清除"，代价是空通
 * 道多一次加载与存储）。入口另记三个显式标志（struct d3d12_cmd_pass 的注释）：
 * 显式通道开着期间被屏障、查询等断开之后，绘制一侧照推断的重开把加载方式一律
 * 改成 LOAD、深度模板按记下的面挂——存储一律 STORE，断开后再开只能 LOAD，按
 * DONT_CARE 存会丢掉通道里已经写进的内容
 * [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:558-582]。显式通道的结束时
 * 刻与解析在 d3d12_cmd_rpass.c。
 *
 * 强制采样数（d3d12_fsc_rules.h 的计划）：绘制前的开通道请求带着这一次绘制的
 * plan.forced，通道状态记着本命令缓冲上已用的取值（pass->forced，0 表示不强制，
 * 也是命令缓冲新建时的取值）。取值相同（含都是 0）时不重复下发；通道里还没有
 * 绘制时改取值即可；不同时先结束开着的通道（存储一律 STORE），再按同一组附件以
 * 加载方式（LOAD）重开并交新的取值——后端在通道开成之后拒绝改取值，帧缓冲描述
 * 符、采样位置表与绘制描述符都按通道开始时的取值写。通道结束时把取值归 0，之后
 * 由别的入口开的通道（清除、兑现待清、显式通道）不继承上一个通道的取值。显式
 * 通道里不切分、不交取值，沿用通道开始时的取值并写一行原因（对象、旧值、新值）。
 * 无附件的通道照原样开（渲染区域为设备上限、没有附件），不因采样数切分：无附件
 * 管线的计划里 plan.forced 恒为 0。
 */

#include "d3d12_cmd_pass.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_query.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_cmd_so.h"
#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_rpass_rules.h"

/* 没有绑定（还没有设过渲染目标或快照指针为空）时用于比较与开通道的空实例，
 * 调用方传空的绑定快照按它处理。 */
static const struct d3d12_cmd_rt_targets cmd_pass_empty_targets;

/* 两次绑定是否同一绑定：槽位数、深度模板的有无与全部槽位（含空槽）的记录
 * 一致。记录由 OMSetRenderTargets 每次清零后整份重写，同一次绑定的记录逐字
 * 节相同；记录里的视图句柄相同即同一附件（视图缓存按视图参数建出，同一组参
 * 数只有一个视图），因此整份比较就是附件比较。 */
static bool
cmd_pass_binding_same(const struct d3d12_cmd_rt_targets *a,
                      const struct d3d12_cmd_rt_targets *b)
{
   if (a->rt_count != b->rt_count || a->has_dsv != b->has_dsv)
      return false;
   if (memcmp(a->rt, b->rt, sizeof(a->rt)) != 0)
      return false;
   if (a->has_dsv && memcmp(&a->dsv, &b->dsv, sizeof(a->dsv)) != 0)
      return false;
   return true;
}

bool
d3d12_cmd_pass_record_same(const struct d3d12_texture_target_record *a,
                           const struct d3d12_texture_target_record *b)
{
   if (a == NULL || b == NULL || a->view == 0 || b->view == 0)
      return false;
   return a->view == b->view && a->resource == b->resource &&
          a->format == b->format && a->mip == b->mip &&
          a->base_layer == b->base_layer &&
          a->layer_count == b->layer_count && a->plane == b->plane;
}

bool
d3d12_cmd_pass_record_overlap(const struct d3d12_texture_target_record *a,
                              const struct d3d12_texture_target_record *b)
{
   if (a == NULL || b == NULL || a->view == 0 || b->view == 0)
      return false;
   if (a->resource == 0 || a->resource != b->resource || a->mip != b->mip)
      return false;
   /* 层区间 [base_layer, base_layer + layer_count) 相交，和按 64 位算（层个
    * 数是 32 位无符号，相加在 32 位平台上会回绕）。平面不参与：DSV 记录的
    * plane 恒为 0，深度与模板两面在同一个视图里。 */
   return (uint64_t)a->base_layer < (uint64_t)b->base_layer + b->layer_count &&
          (uint64_t)b->base_layer < (uint64_t)a->base_layer + a->layer_count;
}

bool
d3d12_cmd_pass_pending_overlaps(
   const struct d3d12_texture_target_record *pending_rec,
   uint32_t pending_aspects, const struct d3d12_texture_target_record *rec,
   uint32_t aspects)
{
   /* 面的交集为空时互不影响：同一 DSV 上深度与模板是两份独立的数据，只清模
    * 板不读不写深度，挂着的深度清除可以继续等待并入。 */
   if ((pending_aspects & aspects) == 0)
      return false;
   return d3d12_cmd_pass_record_overlap(pending_rec, rec);
}

void
d3d12_cmd_pass_render_area(const struct d3d12_cmd_rt_targets *targets,
                           uint32_t *width, uint32_t *height)
{
   uint32_t area_width = D3D12_CMD_PASS_FB_MAX_EXTENT;
   uint32_t area_height = D3D12_CMD_PASS_FB_MAX_EXTENT;
   uint32_t i;

   for (i = 0; targets != NULL && i < targets->rt_count &&
               i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      if (targets->rt[i].view == 0)
         continue;
      if (targets->rt[i].width < area_width)
         area_width = targets->rt[i].width;
      if (targets->rt[i].height < area_height)
         area_height = targets->rt[i].height;
   }
   if (targets != NULL && targets->has_dsv && targets->dsv.view != 0) {
      if (targets->dsv.width < area_width)
         area_width = targets->dsv.width;
      if (targets->dsv.height < area_height)
         area_height = targets->dsv.height;
   }
   *width = area_width;
   *height = area_height;
}

uint32_t
d3d12_cmd_pass_layer_count(const struct d3d12_cmd_rt_targets *targets)
{
   uint32_t layers = D3D12_CMD_PASS_FB_MAX_LAYERS;
   uint32_t i;

   if (targets == NULL)
      return layers;
   for (i = 0; i < targets->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      if (targets->rt[i].view != 0 && targets->rt[i].layer_count < layers)
         layers = targets->rt[i].layer_count;
   }
   if (targets->has_dsv && targets->dsv.view != 0 &&
       targets->dsv.layer_count < layers)
      layers = targets->dsv.layer_count;
   return layers;
}

/* 绑定快照里有没有非空附件（颜色槽或深度模板槽）。 */
static bool
cmd_pass_has_attachment(const struct d3d12_cmd_rt_targets *targets)
{
   uint32_t i;

   if (targets == NULL)
      return false;
   for (i = 0; i < targets->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      if (targets->rt[i].view != 0)
         return true;
   }
   return targets->has_dsv && targets->dsv.view != 0;
}

uint32_t
d3d12_cmd_pass_draw_layer_count(const struct d3d12_cmd_rt_targets *targets,
                                bool layered)
{
   if (cmd_pass_has_attachment(targets))
      return d3d12_cmd_pass_layer_count(targets);
   return layered ? D3D12_CMD_PASS_FB_MAX_LAYERS : 1u;
}

/* 开着的通道的层数与这次要的是否相同（struct d3d12_cmd_pass 的 layer_count）：
 * 有附件时层数随绑定定下，恒为相同；没有附件时比较记下的层数。 */
static bool
cmd_pass_layers_same(const struct d3d12_cmd_pass *pass,
                     const struct d3d12_cmd_rt_targets *current,
                     uint32_t layer_count)
{
   return cmd_pass_has_attachment(current) || pass->layer_count == layer_count;
}

/* 从绑定快照算出开通道的渲染参数（文件头注释的规则）：颜色附件按槽位排列、
 * 深度模板按 DSV 格式的平面挂，加载一律 LOAD；渲染区域取
 * d3d12_cmd_pass_render_area，层数取调用方给的 layer_count（绘制一侧按
 * d3d12_cmd_pass_draw_layer_count，其余入口按 d3d12_cmd_pass_layer_count）。 */
static void
cmd_pass_render_params(const struct d3d12_cmd_rt_targets *targets,
                       uint32_t layer_count,
                       struct d3d12_draw_render_params *params)
{
   uint32_t area_width;
   uint32_t area_height;
   uint32_t i;

   memset(params, 0, sizeof(*params));
   params->color_count = targets->rt_count;
   for (i = 0; i < targets->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      params->color[i].view = (void *)(uintptr_t)targets->rt[i].view;
      params->color[i].load_op = D3D12_DRAW_LOAD_OP_LOAD;
   }

   if (targets->has_dsv && targets->dsv.view != 0) {
      unsigned planes =
         d3d12_format_plane_count((DXGI_FORMAT)targets->dsv.format);

      params->depth_stencil_view = (void *)(uintptr_t)targets->dsv.view;
      params->depth.attach = true;
      params->stencil.attach = planes >= 2;
      params->depth.read_only =
         (targets->dsv.flags & (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) != 0;
      params->stencil.read_only =
         (targets->dsv.flags &
          (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0;
      params->depth.load_op = D3D12_DRAW_LOAD_OP_LOAD;
      params->stencil.load_op = D3D12_DRAW_LOAD_OP_LOAD;
   }

   d3d12_cmd_pass_render_area(targets, &area_width, &area_height);
   params->area_x = 0;
   params->area_y = 0;
   params->area_width = area_width;
   params->area_height = area_height;
   params->layer_count = layer_count;
}

/* 开通道之前备好附件快照：没有时分配（多数只做计算的列表不付这一份），有则清
 * 内容后重写（与渲染目标绑定快照的"每次清零后重写"同一写法）。分配失败写一行
 * 原因、回假，不进出错态：快照在开通道之前备好，分配失败时通道还没有开，这一
 * 次请求不成立。where 是日志里的函数名。 */
static bool
cmd_pass_binding_prepare(struct d3d12_cmd_pass *pass,
                         D3D12DDI_HCOMMANDLIST hCommandList, const char *where)
{
   if (pass->binding != NULL) {
      memset(pass->binding, 0, sizeof(*pass->binding));
      return true;
   }

   pass->binding = (struct d3d12_cmd_rt_targets *)
      calloc(1, sizeof(*pass->binding));
   if (pass->binding == NULL) {
      D3D12_LOG_ONCE("pass snapshot alloc failed",
                     "%s: command list %p: cannot allocate the %u-byte "
                     "attachment snapshot, the rendering pass is not opened",
                     where, hCommandList.pDrvPrivate,
                     (unsigned)sizeof(*pass->binding));
      return false;
   }
   return true;
}

/* 开通道之前核对后端表有 cmd_begin_rendering：缺失时写一行原因、按后端失败处
 * 理（列表进入出错态并报一次）并回假。where 是日志里的函数名。 */
static bool
cmd_pass_begin_backend_ok(D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, const char *where)
{
   if (dev != NULL && dev->backend != NULL &&
       dev->backend->cmd->cmd_begin_rendering != NULL)
      return true;

   D3D12_LOG_ONCE("no begin rendering backend",
                  "%s: this build has no command backend, the rendering pass "
                  "on command list %p is not opened, report E_FAIL "
                  "(0x80004005)",
                  where, hCommandList.pDrvPrivate);
   d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
   return false;
}

/* 显式通道开着时的推断重开：把渲染参数改成"加载一律 LOAD、深度模板按显式通道
 * 记下的面挂"（文件头注释）。存储方式不经参数交（换算处一律 STORE）；两面都
 * 不挂时深度模板视图一并去掉。 */
static void
cmd_pass_apply_explicit_faces(const struct d3d12_cmd_pass *pass,
                              struct d3d12_draw_render_params *params)
{
   uint32_t i;

   for (i = 0; i < params->color_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      params->color[i].load_op = D3D12_DRAW_LOAD_OP_LOAD;
      memset(params->color[i].clear_value, 0,
             sizeof(params->color[i].clear_value));
   }
   params->depth.load_op = D3D12_DRAW_LOAD_OP_LOAD;
   params->stencil.load_op = D3D12_DRAW_LOAD_OP_LOAD;
   params->depth.attach = pass->explicit_depth;
   params->stencil.attach = pass->explicit_stencil;
   if (!params->depth.attach && !params->stencil.attach)
      params->depth_stencil_view = NULL;
}

/* 把强制采样数交给后端（后端表的 cmd_set_forced_sample_count）：与命令缓冲上
 * 已记的取值（pass->forced）不同才调，相同时不重复下发。后端缺失或调用失败按
 * 后端失败处理（列表进入出错态并报一次）并回假；成功时记下新的取值。取值只从
 * 管线状态的计划来（0、1、4、8、16），不在后端拒绝之前另判一遍。where 是日志里
 * 的函数名。 */
static bool
cmd_pass_hand_off_forced(struct d3d12_cmd_pass *pass,
                         D3D12DDI_HCOMMANDLIST hCommandList,
                         struct d3d12_device *dev, void *cmdbuf,
                         unsigned forced, const char *where)
{
   HRESULT hr;

   if (pass->forced == forced)
      return true;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_set_forced_sample_count == NULL) {
      D3D12_LOG_ONCE("no forced sample count backend",
                     "%s: this build has no command backend to set the forced "
                     "sample count, command list %p: ForcedSampleCount=%u is not "
                     "handed down, the rendering pass is not opened, report "
                     "E_FAIL (0x80004005)",
                     where, hCommandList.pDrvPrivate, forced);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   hr = dev->backend->cmd->cmd_set_forced_sample_count(dev, cmdbuf, forced);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("set forced sample count backend failed",
                     "%s: command list %p: backend cmd_set_forced_sample_count "
                     "returned HRESULT 0x%08lx for ForcedSampleCount=%u",
                     where, hCommandList.pDrvPrivate, (unsigned long)hr, forced);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   pass->forced = forced;
   return true;
}

void
d3d12_cmd_pass_reset(struct d3d12_cmd_pass *pass)
{
   if (pass == NULL)
      return;
   pass->open = false;
   /* 新命令缓冲里没有显式通道：三个显式标志与视图掩码一并清掉（第二次录制里
    * 不会再按上一次的通道重开，也不需要按记下的面挂）。强制采样数在新命令缓冲
    * 里是 0（不强制），通道里也还没有绘制。 */
   pass->explicit_open = false;
   pass->explicit_depth = false;
   pass->explicit_stencil = false;
   pass->drawn = false;
   pass->view_mask = 0;
   pass->forced = 0;
   pass->layer_count = 0;
   if (pass->binding != NULL)
      memset(pass->binding, 0, sizeof(*pass->binding));
   /* 待清只清个数不释放：旧录制里的清除已在关闭时兑现，或随出错态作废
    * （d3d12_cmd_pass_drop_pending），下一次录制复用这份内存。 */
   if (pass->pending != NULL)
      pass->pending->count = 0;
}

void
d3d12_cmd_pass_cleanup(struct d3d12_cmd_pass *pass)
{
   if (pass == NULL)
      return;
   free(pass->binding);
   pass->binding = NULL;
   free(pass->pending);
   pass->pending = NULL;
   pass->open = false;
   pass->explicit_open = false;
   pass->explicit_depth = false;
   pass->explicit_stencil = false;
   pass->drawn = false;
   pass->view_mask = 0;
   pass->forced = 0;
   pass->layer_count = 0;
}

bool
d3d12_cmd_pass_end_sync_masks(const struct d3d12_cmd_rt_targets *binding,
                              struct d3d12_cmd_pass_end_sync *out)
{
   bool color = false;
   bool depth_stencil = false;
   unsigned i;

   memset(out, 0, sizeof(*out));
   if (binding == NULL)
      return false;
   for (i = 0; i < binding->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
        i++) {
      if (binding->rt[i].view != 0)
         color = true;
   }
   depth_stencil = binding->has_dsv && binding->dsv.view != 0;

   if (color) {
      out->src_stages |= D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT;
      out->src_access |= D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE;
      out->dst_stages |= D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT;
      out->dst_access |= D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ |
                         D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE;
   }
   if (depth_stencil) {
      out->src_stages |= D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
                         D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS;
      out->src_access |= D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE;
      out->dst_stages |= D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS |
                         D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS;
      out->dst_access |= D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ |
                         D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE;
   }
   return color || depth_stencil;
}

/* 通道结束之后按它的附件录附件写入屏障（规则见 d3d12_cmd_pass.h 的
 * d3d12_cmd_pass_end_sync_masks）。无附件不录、回真；后端缺失或失败按后端失败
 * 处理（列表进入出错态并报一次）并回假。 */
static bool
cmd_pass_end_sync(const struct d3d12_cmd_pass *pass,
                  D3D12DDI_HCOMMANDLIST hCommandList,
                  struct d3d12_device *dev, void *cmdbuf)
{
   struct d3d12_cmd_pass_end_sync sync;
   HRESULT hr;

   if (!d3d12_cmd_pass_end_sync_masks(pass->binding, &sync))
      return true;

   if (dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("no pass end barrier backend",
                     "d3d12_cmd_pass_end: this build has no command backend "
                     "barrier, command list %p: the attachment writes of the "
                     "ended rendering pass cannot be ordered before the next "
                     "pass, report E_FAIL (0x80004005)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, sync.src_stages,
                                  sync.src_access, sync.dst_stages,
                                  sync.dst_access);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("pass end barrier backend failed",
                     "d3d12_cmd_pass_end: command list %p: backend cmd_barrier "
                     "returned HRESULT 0x%08lx for the attachment writes of the "
                     "ended rendering pass (stages 0x%llx->0x%llx, access "
                     "0x%llx->0x%llx)",
                     hCommandList.pDrvPrivate, (unsigned long)hr,
                     (unsigned long long)sync.src_stages,
                     (unsigned long long)sync.dst_stages,
                     (unsigned long long)sync.src_access,
                     (unsigned long long)sync.dst_access);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   d3d12_log_verbose("d3d12_cmd_pass_end: command list %p: attachment writes "
                     "ordered before the next pass: stages 0x%llx->0x%llx, "
                     "access 0x%llx->0x%llx",
                     hCommandList.pDrvPrivate,
                     (unsigned long long)sync.src_stages,
                     (unsigned long long)sync.dst_stages,
                     (unsigned long long)sync.src_access,
                     (unsigned long long)sync.dst_access);
   return true;
}

bool
d3d12_cmd_pass_end(struct d3d12_cmd_pass *pass,
                   D3D12DDI_HCOMMANDLIST hCommandList,
                   struct d3d12_device *dev, void *cmdbuf)
{
   HRESULT hr;
   bool synced;

   if (pass == NULL || !pass->open)
      return true;

   /* "通道将关"钩子（排在遮挡查询的钩子之前）：变换反馈在这里结束，把各槽的
    * 计数缓冲写回。它同样先于后端的结束，失败按后端失败处理、通道保持开着。 */
   if (!d3d12_cmd_so_pass_close(hCommandList, dev, cmdbuf))
      return false;

   /* "通道将关"钩子：遮挡查询的"已开始"段在这里结束（通道内开始的查询必须在
    * 同一通道内结束）。它先于后端的结束，失败按后端失败处理、通道保持开着。 */
   if (!d3d12_cmd_query_pass_close(hCommandList, dev, cmdbuf))
      return false;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_end_rendering == NULL) {
      D3D12_LOG_ONCE("no end rendering backend",
                     "d3d12_cmd_pass_end: this build has no command backend, "
                     "the rendering pass open on command list %p cannot be "
                     "ended, report E_FAIL (0x80004005)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   hr = dev->backend->cmd->cmd_end_rendering(dev, cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("pass end backend failed",
                     "d3d12_cmd_pass_end: command list %p: backend "
                     "cmd_end_rendering returned HRESULT 0x%08lx",
                     hCommandList.pDrvPrivate, (unsigned long)hr);
      /* 结束失败通道保持开着（文件头注释）：关闭时的收尾再结束一次。 */
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   pass->open = false;
   pass->drawn = false;
   pass->view_mask = 0;
   pass->layer_count = 0;
   d3d12_log_verbose("d3d12_cmd_pass_end: command list %p: rendering pass "
                     "ended",
                     hCommandList.pDrvPrivate);
   /* 附件写入屏障紧跟在结束之后、在下一个通道开始之前（d3d12_cmd_pass.h 的
    * d3d12_cmd_pass_end_sync_masks）。失败时通道已经结束，照结束处理；强制采样
    * 数仍归 0，再回假。 */
   synced = cmd_pass_end_sync(pass, hCommandList, dev, cmdbuf);
   /* 强制采样数在通道结束后归 0：通道里只有一个取值，之后由别的入口开的通道
    * （清除、兑现待清的清除、显式通道）从 0 起，不继承上一个通道的取值。取值
    * 已经是 0 时不调后端。失败按后端失败处理（列表进入出错态并报一次）；通道
    * 已经结束，调用方照结束处理。 */
   if (pass->forced != 0 &&
       !cmd_pass_hand_off_forced(pass, hCommandList, dev, cmdbuf, 0,
                                 "d3d12_cmd_pass_end"))
      return false;
   return synced;
}

/* 前置声明：开通道请求在算好渲染参数之后并入待清，实现在待清一节（它调用的
 * 兑现 cmd_pass_pending_execute 也在那一节）。 */
static bool cmd_pass_merge_pending(struct d3d12_cmd_pass *pass,
                                   D3D12DDI_HCOMMANDLIST hCommandList,
                                   struct d3d12_device *dev, void *cmdbuf,
                                   const struct d3d12_cmd_rt_targets *current,
                                   struct d3d12_draw_render_params *params);

/* 开通道的公共实现（三个入口共用）：调用方已经结束开着的通道、算好绑定快照与
 * 视图掩码。hand_off_forced 为真时在 begin 之前把这一条管线的强制采样数交给后端
 * （绘制一侧）：后端按通道开始时的取值写帧缓冲描述符、采样位置表与绘制描述符，
 * 通道开成之后改取值会被它拒绝。开通道前并入待清（规则见 cmd_pass_merge_pending）
 * 排在交取值之前：并入时兑现的小通道与待清对应的取值不受这一次绘制的取值影响。
 * layer_count 是交给后端的层数，开成之后记进 pass->layer_count。where 是日志里的
 * 函数名。 */
static bool
cmd_pass_begin(struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hCommandList,
               struct d3d12_device *dev, void *cmdbuf,
               const struct d3d12_cmd_rt_targets *current, uint32_t view_mask,
               uint32_t layer_count, bool hand_off_forced, unsigned forced,
               const char *where)
{
   struct d3d12_draw_render_params params;
   HRESULT hr;

   if (!cmd_pass_begin_backend_ok(hCommandList, dev, where))
      return false;

   /* 快照在开通道之前备好（文件头注释：分配失败时通道还没有开）。已有快照
    * 时清内容重写，与渲染目标绑定快照的"每次清零后重写"同一写法。 */
   if (!cmd_pass_binding_prepare(pass, hCommandList, where))
      return false;

   cmd_pass_render_params(current, layer_count, &params);
   params.view_mask = view_mask;
   /* 显式通道开着（含中途被屏障等断开之后的重开）：加载一律 LOAD，深度模板按
    * 显式通道记下的面挂（文件头注释）。待清的并入排在后面：并入把加载方式改成
    * CLEAR 的项落在记下的面之内，通道里先录的整视图清除因此排在这次绘制之前。 */
   if (pass->explicit_open)
      cmd_pass_apply_explicit_faces(pass, &params);
   /* 开通道前并入待清：能并入的项改 params 的加载方式并从表里删去，重叠的先
    * 兑现，其余留下（规则见 cmd_pass_merge_pending）。失败（后端失败，列表已
    * 进出错态）回假，这一次请求不成立。 */
   if (!cmd_pass_merge_pending(pass, hCommandList, dev, cmdbuf, current,
                               &params))
      return false;
   /* 强制采样数在 begin 之前交（文件头注释）：开失败时缓冲里留着新的取值，
    * 快照已清内容，下一次开通道请求重写。 */
   if (hand_off_forced &&
       !cmd_pass_hand_off_forced(pass, hCommandList, dev, cmdbuf, forced, where))
      return false;
   hr = dev->backend->cmd->cmd_begin_rendering(dev, cmdbuf, &params);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("pass begin backend failed",
                     "%s: command list %p: backend cmd_begin_rendering "
                     "returned HRESULT 0x%08lx",
                     where, hCommandList.pDrvPrivate, (unsigned long)hr);
      /* 开失败通道保持已关：通道没有开成，快照已清内容，下一次开通道请求
       * 重写（文件头注释）。 */
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   *pass->binding = *current;
   pass->open = true;
   /* 新开的通道里还没有绘制：取值由这一次绘制定下（见 open_for_draw）。 */
   pass->drawn = false;
   pass->view_mask = view_mask;
   pass->layer_count = params.layer_count;
   d3d12_log_verbose(
      "%s: command list %p: rendering pass opened: color slots %u, depth "
      "stencil %d, area %ux%u, layers %u, view mask 0x%08x",
      where, hCommandList.pDrvPrivate, params.color_count,
      current->has_dsv ? 1 : 0, params.area_width, params.area_height,
      params.layer_count, (unsigned)view_mask);
   /* "通道已开"钩子：通道开成之后开始各活动查询的段（"已结束"的另取一个
    * 槽）。失败按后端失败处理并回假，调用方跳过这次绘制。 */
   return d3d12_cmd_query_pass_open(hCommandList, dev, cmdbuf);
}

/* 绘制一侧的开通道请求（规则见 d3d12_cmd_pass.h 的注释）。通道记下开通道时的
 * 视图掩码，与这次给的不同的按绑定不同处理（多视图通道的视图掩码见
 * d3d12_vinst_rules.h）。这里不碰强制采样数：清除与兑现待清开的通道照旧。 */
bool
d3d12_cmd_pass_open_for_binding_mask(
   struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hCommandList,
   struct d3d12_device *dev, void *cmdbuf,
   const struct d3d12_cmd_rt_targets *targets, uint32_t view_mask)
{
   const struct d3d12_cmd_rt_targets *current =
      targets != NULL ? targets : &cmd_pass_empty_targets;

   if (pass == NULL)
      return false;

   if (pass->open) {
      if (pass->binding != NULL &&
          cmd_pass_binding_same(pass->binding, current) &&
          pass->view_mask == view_mask)
         /* "通道已开"钩子：绑相同的通道里已经开始的查询继续累积。 */
         return d3d12_cmd_query_pass_open(hCommandList, dev, cmdbuf);
      /* 绑定或视图掩码不同：先结束再按当前绑定与掩码开。结束失败（后端失
       * 败，列表已进出错态）回假，绘制一侧看回假跳过这次绘制。 */
      if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
         return false;
   }

   return cmd_pass_begin(pass, hCommandList, dev, cmdbuf, current, view_mask,
                         d3d12_cmd_pass_layer_count(current), false, 0,
                         "d3d12_cmd_pass_open_for_binding");
}

bool
d3d12_cmd_pass_open_for_draw(struct d3d12_cmd_pass *pass,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_cmd_rt_targets *targets,
                             uint32_t view_mask, unsigned forced, bool layered)
{
   const struct d3d12_cmd_rt_targets *current =
      targets != NULL ? targets : &cmd_pass_empty_targets;
   const uint32_t layer_count =
      d3d12_cmd_pass_draw_layer_count(current, layered);
   bool begun;

   if (pass == NULL)
      return false;

   /* 显式通道：不切分、不交取值，通道里沿用开始时的取值（文件头注释）。取值
    * 不同时写一行原因（对象、旧值、新值；同一对取值只写第一次）。 */
   if (pass->explicit_open && pass->forced != (uint32_t)forced) {
      char key[96];

      snprintf(key, sizeof(key),
               "forced sample count %u to %u in an explicit pass",
               pass->forced, forced);
      D3D12_LOG_ONCE(
         key,
         "d3d12_cmd_pass_open_for_draw: command list %p: the explicit render "
         "pass keeps ForcedSampleCount=%u, the draw asked for %u; the value "
         "cannot change inside an explicit render pass",
         hCommandList.pDrvPrivate, pass->forced, forced);
   }

   /* 无附件通道的层数按管线定（d3d12_cmd_pass_draw_layer_count）：与开着的通道
    * 不同按绑定不同处理，先结束再开（加载一律 LOAD）。推断与显式两种通道同一
    * 规则；有附件时 cmd_pass_layers_same 恒为真，两种通道都不因层数重开。 */
   if (pass->open && pass->binding != NULL &&
       cmd_pass_binding_same(pass->binding, current) &&
       pass->view_mask == view_mask &&
       cmd_pass_layers_same(pass, current, layer_count)) {
      if (pass->explicit_open)
         return d3d12_cmd_query_pass_open(hCommandList, dev, cmdbuf);
      /* 通道里还没有绘制（刚开，或由清除与兑现待清开过）：把取值改成这一次
       * 的，不切分。 */
      if (!pass->drawn) {
         if (!cmd_pass_hand_off_forced(pass, hCommandList, dev, cmdbuf, forced,
                                       "d3d12_cmd_pass_open_for_draw"))
            return false;
         pass->drawn = true;
         return d3d12_cmd_query_pass_open(hCommandList, dev, cmdbuf);
      }
      /* 取值相同：不重复下发。 */
      if (pass->forced == (uint32_t)forced)
         return d3d12_cmd_query_pass_open(hCommandList, dev, cmdbuf);
      /* 取值不同：结束当前通道（存储一律 STORE），随后以加载方式（LOAD）重开
       * 同一组附件。切分写一行（命令列表、旧值、新值）：第一次是关键行，之后
       * 同一对取值只在详细开关下写。 */
      {
         char key[96];

         snprintf(key, sizeof(key), "forced sample count %u to %u in a split",
                  pass->forced, forced);
         d3d12_log_first("d3d12_cmd_pass_open_for_draw", key,
                         "d3d12_cmd_pass_open_for_draw: command list %p: "
                         "rendering pass split on ForcedSampleCount %u -> %u",
                         hCommandList.pDrvPrivate, pass->forced, forced);
      }
      if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
         return false;
   } else if (pass->open) {
      /* 显式通道只因层数不同而重开（绑定与视图掩码都相同）：写一行（命令列表、
       * 旧层数、新层数），第一次是关键行，之后同一对取值只在详细开关下写。结束
       * 不清显式标志（d3d12_cmd_pass_end 只动 open、drawn、view_mask、
       * layer_count 与 forced），下面的 cmd_pass_begin 照显式通道记下的面挂、
       * 加载一律 LOAD、不交取值，与视图掩码不同时的重开同一做法。 */
      if (pass->explicit_open && pass->binding != NULL &&
          cmd_pass_binding_same(pass->binding, current) &&
          pass->view_mask == view_mask) {
         char key[96];

         snprintf(key, sizeof(key), "explicit pass layers %u to %u",
                  pass->layer_count, layer_count);
         d3d12_log_first("d3d12_cmd_pass_open_for_draw", key,
                         "d3d12_cmd_pass_open_for_draw: command list %p: "
                         "explicit render pass without attachments reopened "
                         "on layers %u -> %u",
                         hCommandList.pDrvPrivate, pass->layer_count,
                         layer_count);
      }
      if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
         return false;
   }

   begun = cmd_pass_begin(pass, hCommandList, dev, cmdbuf, current, view_mask,
                          layer_count, !pass->explicit_open, forced,
                          "d3d12_cmd_pass_open_for_draw");
   if (!begun)
      return false;
   /* 显式通道里不交取值：通道的取值仍是开始时的那个（drawn 只在推断的通道上
    * 有意义，显式通道里不切分）。 */
   if (!pass->explicit_open)
      pass->drawn = true;
   return true;
}

bool
d3d12_cmd_pass_open_for_binding(struct d3d12_cmd_pass *pass,
                                D3D12DDI_HCOMMANDLIST hCommandList,
                                struct d3d12_device *dev, void *cmdbuf,
                                const struct d3d12_cmd_rt_targets *targets)
{
   return d3d12_cmd_pass_open_for_binding_mask(pass, hCommandList, dev, cmdbuf,
                                               targets, 0);
}

bool
d3d12_cmd_pass_open_explicit(struct d3d12_cmd_pass *pass,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_cmd_rt_targets *targets,
                             const struct d3d12_rpass_plan *plan)
{
   const struct d3d12_cmd_rt_targets *current =
      targets != NULL ? targets : &cmd_pass_empty_targets;
   struct d3d12_draw_render_params params;
   HRESULT hr;
   uint32_t i;

   if (pass == NULL || plan == NULL)
      return false;

   /* 调用方（BeginRenderPass）已经经公共解析结束开着的通道；这里再守一次：
    * 开通道不能嵌套，旧通道的结束失败按后端失败处理并回假。 */
   if (pass->open && !d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
      return false;

   if (!cmd_pass_begin_backend_ok(hCommandList, dev,
                                  "d3d12_cmd_pass_open_explicit") ||
       !cmd_pass_binding_prepare(pass, hCommandList,
                                 "d3d12_cmd_pass_open_explicit"))
      return false;

   /* 渲染参数先从快照算出（加载一律 LOAD、深度模板按 DSV 格式的平面挂），再按
    * 计划改。颜色槽与计划的颜色项一一对应：快照就是按计划的描述下标建的。 */
   /* 层数与绘制一侧同一判定（d3d12_cmd_pass_draw_layer_count）。显式通道开在
    * BeginRenderPass 处，还不知道之后绑的管线，按不写层号取：有附件时是附件
    * 层数，没有附件时是 1。初值不看当前绑定的管线：通道一层看不到管线状态，
    * 之后每次绘制按绑定的管线算出要的层数，不同时由
    * d3d12_cmd_pass_open_for_draw 结束再开，判定只在一处。 */
   cmd_pass_render_params(current,
                          d3d12_cmd_pass_draw_layer_count(current, false),
                          &params);
   for (i = 0; i < params.color_count && i < plan->color_count; i++) {
      params.color[i].load_op = plan->color[i].load_op;
      memcpy(params.color[i].clear_value, plan->color[i].clear_value,
             sizeof(params.color[i].clear_value));
   }
   if (params.depth_stencil_view != NULL) {
      params.depth.attach = plan->depth_attach;
      params.stencil.attach = plan->stencil_attach;
      params.depth.load_op = plan->depth_load_op;
      params.stencil.load_op = plan->stencil_load_op;
      params.depth.clear_depth = plan->depth_clear;
      params.stencil.clear_stencil = plan->stencil_clear;
      if (!params.depth.attach && !params.stencil.attach)
         params.depth_stencil_view = NULL;
   }

   hr = dev->backend->cmd->cmd_begin_rendering(dev, cmdbuf, &params);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("pass begin explicit backend failed",
                     "d3d12_cmd_pass_open_explicit: command list %p: "
                     "backend cmd_begin_rendering returned HRESULT 0x%08lx, "
                     "the render pass is ignored",
                     hCommandList.pDrvPrivate, (unsigned long)hr);
      /* 开失败通道保持已关、显式状态不改：调用方按"这次请求没有发生"处理。 */
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   *pass->binding = *current;
   pass->open = true;
   pass->explicit_open = true;
   pass->explicit_depth = plan->depth_attach;
   pass->explicit_stencil = plan->stencil_attach;
   /* 显式通道里不切分：取值由通道开始时的命令缓冲状态定下。 */
   pass->drawn = false;
   /* BeginRenderPass 不带视图掩码：显式通道开成单视图，之后绘制按有效掩码
    * 重开（d3d12_cmd_pass_open_for_binding_mask）。 */
   pass->view_mask = 0;
   pass->layer_count = params.layer_count;
   d3d12_log_verbose(
      "d3d12_cmd_pass_open_explicit: command list %p: render pass opened: "
      "color slots %u, depth %d, stencil %d, area %ux%u, layers %u",
      hCommandList.pDrvPrivate, params.color_count,
      (int)params.depth.attach, (int)params.stencil.attach,
      params.area_width, params.area_height, params.layer_count);
   /* "通道已开"钩子：通道开成之后开始各活动查询的段。失败按后端失败处理（列表
    * 进入出错态并报一次），通道已经开成，这里不回假。 */
   if (!d3d12_cmd_query_pass_open(hCommandList, dev, cmdbuf))
      d3d12_log_verbose("d3d12_cmd_pass_open_explicit: command list %p: the "
                        "render pass is open, a query segment could not start",
                        hCommandList.pDrvPrivate);
   return true;
}

void
d3d12_cmd_pass_explicit_end(struct d3d12_cmd_pass *pass)
{
   if (pass == NULL)
      return;
   pass->explicit_open = false;
   pass->explicit_depth = false;
   pass->explicit_stencil = false;
   /* RTV、DSV 不传播出通道：开通道时的快照清内容（内存不释放）。 */
   if (pass->binding != NULL)
      memset(pass->binding, 0, sizeof(*pass->binding));
}

/* ---- 整视图清除的推迟（待清表） -------------------------------------------- */

/* 兑现一项待清：开一个只含该视图、LOAD_OP_CLEAR 的小通道随即结束。渲染参数与
 * 绑定快照照两种清除填 params 的两段逐字段抄（d3d12_cmd_rt.c 的
 * d3d12_cmd_list_clear_render_target_view 与 d3d12_cmd_list_clear_depth_
 * stencil_view），兑现的颜色清除值是按位存的四个 32 位字，按位复制进后端表的
 * 字段。前提：通道已关（调用方保证）。后端缺失、快照分配失败与开通道失败按
 * 后端失败处理（d3d12_cmd_list_backend_failed：列表进入出错态并报一次）并回
 * 假。 */
static bool
cmd_pass_pending_execute(struct d3d12_cmd_pass *pass,
                         D3D12DDI_HCOMMANDLIST hCommandList,
                         struct d3d12_device *dev, void *cmdbuf,
                         const struct d3d12_cmd_pass_clear *clear)
{
   struct d3d12_cmd_rt_targets binding;
   struct d3d12_draw_render_params params;
   HRESULT hr;

   memset(&params, 0, sizeof(params));
   memset(&binding, 0, sizeof(binding));
   if (!clear->is_dsv) {
      params.color_count = 1;
      params.color[0].view = (void *)(uintptr_t)clear->rec.view;
      params.color[0].load_op = D3D12_DRAW_LOAD_OP_CLEAR;
      memcpy(params.color[0].clear_value, clear->color,
             sizeof(params.color[0].clear_value));
      params.area_width = clear->rec.width;
      params.area_height = clear->rec.height;
      params.layer_count = clear->rec.layer_count;
      binding.rt_count = 1;
      binding.rt[0] = clear->rec;
   } else {
      params.depth_stencil_view = (void *)(uintptr_t)clear->rec.view;
      params.depth.attach =
         (clear->aspects & D3D12_IMAGE_ASPECT_DEPTH) != 0;
      params.depth.read_only =
         (clear->rec.flags &
          (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) != 0;
      params.depth.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
      params.depth.clear_depth = clear->depth;
      params.stencil.attach =
         (clear->aspects & D3D12_IMAGE_ASPECT_STENCIL) != 0;
      params.stencil.read_only =
         (clear->rec.flags &
          (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0;
      params.stencil.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
      params.stencil.clear_stencil = clear->stencil;
      params.area_width = clear->rec.width;
      params.area_height = clear->rec.height;
      params.layer_count = clear->rec.layer_count;
      binding.has_dsv = true;
      binding.dsv = clear->rec;
   }

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_begin_rendering == NULL) {
      D3D12_LOG_ONCE("no begin rendering backend for a deferred clear",
                     "cmd_pass_pending_execute: this build has no command "
                     "backend, the deferred clear on command list %p is not "
                     "executed, report E_FAIL (0x80004005)",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   /* 快照在开通道之前备好（开失败时快照已清内容，与开通道请求同一写法）。 */
   if (pass->binding == NULL) {
      pass->binding = (struct d3d12_cmd_rt_targets *)
         calloc(1, sizeof(*pass->binding));
      if (pass->binding == NULL) {
         D3D12_LOG_ONCE("deferred clear snapshot alloc failed",
                        "cmd_pass_pending_execute: command list %p: cannot "
                        "allocate the %u-byte attachment snapshot, report "
                        "E_OUTOFMEMORY (0x8007000e)",
                        hCommandList.pDrvPrivate,
                        (unsigned)sizeof(*pass->binding));
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return false;
      }
   } else {
      memset(pass->binding, 0, sizeof(*pass->binding));
   }

   hr = dev->backend->cmd->cmd_begin_rendering(dev, cmdbuf, &params);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("deferred clear begin rendering failed",
                     "cmd_pass_pending_execute: command list %p: backend "
                     "cmd_begin_rendering returned HRESULT 0x%08lx, the "
                     "deferred clear is not executed",
                     hCommandList.pDrvPrivate, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   *pass->binding = binding;
   pass->open = true;
   pass->view_mask = 0;
   pass->drawn = false;
   if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
      return false;

   d3d12_log_verbose("cmd_pass_pending_execute: command list %p: deferred "
                     "clear of view %p executed with a single-attachment "
                     "pass: aspects 0x%x, area %ux%u, layers %u",
                     hCommandList.pDrvPrivate,
                     (void *)(uintptr_t)clear->rec.view, clear->aspects,
                     params.area_width, params.area_height,
                     params.layer_count);
   return true;
}

/* 待清项并入判定里的三个类：KEEP 留在表里；EXECUTE 先兑现（与新附件子资源
 * 重叠而不能并入）；MERGE 并入本次开通道（改 params 的加载方式并从表里删
 * 去）。 */
enum cmd_pass_merge_class {
   CMD_PASS_MERGE_KEEP = 0,
   CMD_PASS_MERGE_EXECUTE = 1,
   CMD_PASS_MERGE_MERGE = 2,
};

/* 开通道之前并入待清（d3d12_cmd_pass_open_for_binding 在算好 params 之后调
 * 用）：待清项与本次绑定的附件是同一视图、且它的宽高与层数覆盖整个渲染区域
 * 与全部层时并入——该附件的加载方式改为 LOAD_OP_CLEAR 并带清除值、从表里删
 * 去（LOAD_OP_CLEAR 只清渲染区域之内，本驱动的渲染区域取全部非空附件该 mip
 * 尺寸的最小值，只有覆盖整个区域与全部层的待清才清得全，条件照 vkd3d-proton
 * 开通道处理待清的两句）；与新附件子资源重叠而不能并入的项先兑现（开只含该
 * 视图的小通道）；其余留在表里。多视图通道（视图掩码非 0）里一项也不并入：
 * Vulkan 的加载清除只作用于 viewMask 选中的视图，D3D12 的清除要覆盖视图的全部
 * 数组层，并入会让没被选中的层漏清，这样的项按类 B 用掩码 0 的小通道兑现（与
 * d3d12_cmd_rt.c 的 rt_clear_record 对多视图通道的处理一致）。只读面不并入：
 * DSV 只读标志的面不能以清除开，这样的项按重叠兑现（待清项自己的记录可写——
 * 只读的清除在清除入口已被拒绝，不会出现在表里）。同一视图的项在推迟时已合并，
 * 表里不会有两项对上同一个附件。前提：通道已关（调用方先结束绑定不同的旧通
 * 道）。兑现会改写 pass->binding 的内容并开、关小通道，调用方的最后一步照旧把
 * 快照重写为当前绑定，不需要额外处理。回真：表里留下的是 KEEP 的项。回假：兑现
 * 失败（后端失败，列表已进出错态），表清空。 */
static bool
cmd_pass_merge_pending(struct d3d12_cmd_pass *pass,
                       D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_device *dev, void *cmdbuf,
                       const struct d3d12_cmd_rt_targets *current,
                       struct d3d12_draw_render_params *params)
{
   struct d3d12_cmd_pass_pending *pending = pass->pending;
   enum cmd_pass_merge_class klass[D3D12_CMD_PASS_MAX_PENDING_CLEARS];
   uint32_t slot[D3D12_CMD_PASS_MAX_PENDING_CLEARS];
   uint32_t kept = 0;
   uint32_t i, s;

   if (pending == NULL || pending->count == 0)
      return true;

   /* 第一遍：逐项判类（不改表）。类 A 的尺寸条件是待清项的宽、高、层数等于
    * 渲染区域的宽、高与层数；多视图通道（视图掩码非 0）里一个也不并入。 */
   for (i = 0; i < pending->count; i++) {
      const struct d3d12_cmd_pass_clear *clear = &pending->clears[i];
      bool merge_allowed = params->view_mask == 0;
      bool same_view = false;
      bool overlaps;
      bool full_area = clear->rec.width == params->area_width &&
                       clear->rec.height == params->area_height &&
                       clear->rec.layer_count == params->layer_count;

      if (!clear->is_dsv) {
         for (s = 0; s < current->rt_count &&
                     s < D3D12_CMD_RT_MAX_RENDER_TARGETS; s++) {
            if (d3d12_cmd_pass_record_same(&current->rt[s], &clear->rec)) {
               same_view = true;
               break;
            }
         }
         if (same_view && full_area && merge_allowed) {
            klass[i] = CMD_PASS_MERGE_MERGE;
            slot[i] = s;
            continue;
         }
      } else if (current->has_dsv &&
                 d3d12_cmd_pass_record_same(&current->dsv, &clear->rec) &&
                 full_area && merge_allowed &&
                 (!(clear->aspects & D3D12_IMAGE_ASPECT_DEPTH) ||
                  (params->depth.attach && !params->depth.read_only)) &&
                 (!(clear->aspects & D3D12_IMAGE_ASPECT_STENCIL) ||
                  (params->stencil.attach && !params->stencil.read_only))) {
         klass[i] = CMD_PASS_MERGE_MERGE;
         continue;
      }

      /* 不是类 A：与本次绑定的任一非空附件子资源重叠 → 类 B 先兑现；否则
       * 类 C 留在表里（别的命令要读它必须先经公共解析，公共解析兑现全部）。
       * 多视图通道里同一视图的整视图清除也落在这里：它必然与本次绑定重叠，
       * 按类 B 用掩码 0 的小通道兑现（Vulkan 的加载清除只作用于 viewMask 选中
       * 的视图，D3D12 的清除覆盖视图的全部数组层，并入会漏清没被选中的层）。 */
      overlaps = false;
      for (s = 0; s < current->rt_count &&
                  s < D3D12_CMD_RT_MAX_RENDER_TARGETS; s++) {
         if (current->rt[s].view != 0 &&
             d3d12_cmd_pass_record_overlap(&current->rt[s], &clear->rec)) {
            overlaps = true;
            break;
         }
      }
      if (!overlaps && current->has_dsv && current->dsv.view != 0 &&
          d3d12_cmd_pass_record_overlap(&current->dsv, &clear->rec))
         overlaps = true;
      klass[i] = overlaps ? CMD_PASS_MERGE_EXECUTE : CMD_PASS_MERGE_KEEP;
   }

   /* 第二遍：按表的次序兑现全部类 B（通道此时已关，兑现逐项开只含该视图的
    * 小通道随即结束）。任一失败：表清空（列表已进出错态，剩下的清除没有去
    * 处）并回假，这一次开通道请求不成立。 */
   for (i = 0; i < pending->count; i++) {
      if (klass[i] != CMD_PASS_MERGE_EXECUTE)
         continue;
      if (!cmd_pass_pending_execute(pass, hCommandList, dev, cmdbuf,
                                    &pending->clears[i])) {
         pending->count = 0;
         return false;
      }
   }

   /* 第三遍：并入全部类 A——颜色槽与深度模板面的加载方式改为 LOAD_OP_CLEAR
    * 并带上清除值。 */
   for (i = 0; i < pending->count; i++) {
      const struct d3d12_cmd_pass_clear *clear = &pending->clears[i];

      if (klass[i] != CMD_PASS_MERGE_MERGE)
         continue;
      if (!clear->is_dsv) {
         params->color[slot[i]].load_op = D3D12_DRAW_LOAD_OP_CLEAR;
         memcpy(params->color[slot[i]].clear_value, clear->color,
                sizeof(clear->color));
      } else {
         if ((clear->aspects & D3D12_IMAGE_ASPECT_DEPTH) != 0) {
            params->depth.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
            params->depth.clear_depth = clear->depth;
         }
         if ((clear->aspects & D3D12_IMAGE_ASPECT_STENCIL) != 0) {
            params->stencil.load_op = D3D12_DRAW_LOAD_OP_CLEAR;
            params->stencil.clear_stencil = clear->stencil;
         }
      }
      d3d12_log_verbose("d3d12_cmd_pass_open_for_binding: command list %p: "
                        "deferred clear of view %p merged into the pass as "
                        "LOAD_OP_CLEAR (%s %u)",
                        hCommandList.pDrvPrivate,
                        (void *)(uintptr_t)clear->rec.view,
                        clear->is_dsv ? "depth stencil" : "color slot",
                        clear->is_dsv ? 0u : slot[i]);
   }

   /* 第四遍：类 C 按原次序前移，表里只留下它们。 */
   for (i = 0; i < pending->count; i++) {
      if (klass[i] != CMD_PASS_MERGE_KEEP)
         continue;
      if (kept < i)
         pending->clears[kept] = pending->clears[i];
      kept++;
   }
   pending->count = kept;
   return true;
}

/* 兑现与 rec 子资源重叠、但不是同一视图的待清项（rec 为空时兑现全部）：先结
 * 束开着的通道（兑现要开新的通道，开通道不能嵌套），再按记下的次序遍历，选中
 * 的逐项兑现，没选中的按原次序前移保留。任一步失败把表清空（列表已进出错态，
 * 表里剩下的清除没有去处）并回假。 */
static bool
cmd_pass_flush_matching(struct d3d12_cmd_pass *pass,
                        D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_device *dev, void *cmdbuf,
                        const struct d3d12_texture_target_record *rec)
{
   struct d3d12_cmd_pass_pending *pending = pass->pending;
   uint32_t kept = 0;
   uint32_t i;

   if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf)) {
      pending->count = 0;
      return false;
   }

   for (i = 0; i < pending->count; i++) {
      struct d3d12_cmd_pass_clear *clear = &pending->clears[i];
      bool selected = rec == NULL ||
                      (!d3d12_cmd_pass_record_same(&clear->rec, rec) &&
                       d3d12_cmd_pass_record_overlap(&clear->rec, rec));

      if (selected) {
         if (!cmd_pass_pending_execute(pass, hCommandList, dev, cmdbuf,
                                       clear)) {
            pending->count = 0;
            return false;
         }
      } else {
         if (kept < i)
            pending->clears[kept] = pending->clears[i];
         kept++;
      }
   }

   pending->count = kept;
   return true;
}

bool
d3d12_cmd_pass_defer_clear(struct d3d12_cmd_pass *pass,
                           D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_device *dev, void *cmdbuf,
                           const struct d3d12_cmd_pass_clear *clear)
{
   struct d3d12_cmd_pass_pending *pending;
   struct d3d12_cmd_pass_clear *item;
   bool attachment_overlaps;
   uint32_t i;

   if (pass == NULL || clear == NULL)
      return false;

   if (pass->pending == NULL) {
      pass->pending = (struct d3d12_cmd_pass_pending *)
         calloc(1, sizeof(*pass->pending));
      if (pass->pending == NULL) {
         D3D12_LOG_ONCE("pending clear table alloc failed",
                        "d3d12_cmd_pass_defer_clear: command list %p: cannot "
                        "allocate the %u-byte pending clear table, the clear "
                        "is recorded immediately",
                        hCommandList.pDrvPrivate,
                        (unsigned)sizeof(*pass->pending));
         return false;
      }
   }
   pending = pass->pending;

   /* 开着的通道的附件与这次清除的子资源重叠：先结束通道，清除要排在之后的
    * 绘制之前（开着的通道里后面的绘制会写同一子资源）。结束失败（后端失败，
    * 列表已进出错态）按已处理回真。 */
   attachment_overlaps = false;
   if (pass->open && pass->binding != NULL) {
      for (i = 0;
           i < pass->binding->rt_count && i < D3D12_CMD_RT_MAX_RENDER_TARGETS;
           i++) {
         if (pass->binding->rt[i].view != 0 &&
             d3d12_cmd_pass_record_overlap(&pass->binding->rt[i],
                                           &clear->rec)) {
            attachment_overlaps = true;
            break;
         }
      }
      if (!attachment_overlaps && pass->binding->has_dsv &&
          pass->binding->dsv.view != 0 &&
          d3d12_cmd_pass_record_overlap(&pass->binding->dsv, &clear->rec))
         attachment_overlaps = true;
   }
   if (attachment_overlaps &&
       !d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf))
      return true;

   /* 表里有与这次清除重叠而不是同一视图的项：先兑现旧的，保住先清的次序。
    * 兑现失败（后端失败，列表已进出错态）按已处理回真。 */
   for (i = 0; i < pending->count; i++) {
      if (!d3d12_cmd_pass_record_same(&pending->clears[i].rec, &clear->rec) &&
          d3d12_cmd_pass_record_overlap(&pending->clears[i].rec,
                                        &clear->rec)) {
         if (!cmd_pass_flush_matching(pass, hCommandList, dev, cmdbuf,
                                      &clear->rec))
            return true;
         break;
      }
   }

   /* 表里有同一视图的项：合并成一项。颜色整份换成新的清除值；深度模板按面
    * 并（新面带哪一面才换哪一面的清除值）；记录换成新的（取新的只读标志）。 */
   for (i = 0; i < pending->count; i++) {
      if (d3d12_cmd_pass_record_same(&pending->clears[i].rec, &clear->rec)) {
         item = &pending->clears[i];
         if (clear->is_dsv) {
            item->aspects |= clear->aspects;
            if ((clear->aspects & D3D12_IMAGE_ASPECT_DEPTH) != 0)
               item->depth = clear->depth;
            if ((clear->aspects & D3D12_IMAGE_ASPECT_STENCIL) != 0)
               item->stencil = clear->stencil;
         } else {
            memcpy(item->color, clear->color, sizeof(item->color));
         }
         item->rec = clear->rec;
         d3d12_log_verbose("d3d12_cmd_pass_defer_clear: command list %p: "
                           "clear of view %p merged into a pending clear, "
                           "aspects 0x%x",
                           hCommandList.pDrvPrivate,
                           (void *)(uintptr_t)item->rec.view, item->aspects);
         return true;
      }
   }

   /* 表满：全部兑现再记新的，不丢清除。兑现失败按已处理回真。 */
   if (pending->count == D3D12_CMD_PASS_MAX_PENDING_CLEARS) {
      if (!cmd_pass_flush_matching(pass, hCommandList, dev, cmdbuf, NULL))
         return true;
   }

   pending->clears[pending->count++] = *clear;
   d3d12_log_verbose("d3d12_cmd_pass_defer_clear: command list %p: clear of "
                     "view %p (resource %p, mip %u, layers %u+%u, aspects "
                     "0x%x) deferred to the next rendering pass, %u pending",
                     hCommandList.pDrvPrivate,
                     (void *)(uintptr_t)clear->rec.view,
                     (void *)(uintptr_t)clear->rec.resource, clear->rec.mip,
                     clear->rec.base_layer, clear->rec.layer_count,
                     clear->aspects, pending->count);
   return true;
}

bool
d3d12_cmd_pass_flush_pending(struct d3d12_cmd_pass *pass,
                             D3D12DDI_HCOMMANDLIST hCommandList,
                             struct d3d12_device *dev, void *cmdbuf)
{
   if (pass == NULL || pass->pending == NULL || pass->pending->count == 0)
      return true;
   return cmd_pass_flush_matching(pass, hCommandList, dev, cmdbuf, NULL);
}

bool
d3d12_cmd_pass_flush_overlapping(struct d3d12_cmd_pass *pass,
                                 D3D12DDI_HCOMMANDLIST hCommandList,
                                 struct d3d12_device *dev, void *cmdbuf,
                                 const char *entry,
                                 const struct d3d12_texture_target_record *rec,
                                 uint32_t aspects)
{
   struct d3d12_cmd_pass_pending *pending;
   bool any = false;
   uint32_t kept = 0;
   uint32_t i;

   if (pass == NULL || pass->pending == NULL || pass->pending->count == 0 ||
       rec == NULL)
      return true;
   pending = pass->pending;
   if (entry == NULL)
      entry = "immediate clear";

   for (i = 0; i < pending->count && !any; i++)
      any = d3d12_cmd_pass_pending_overlaps(&pending->clears[i].rec,
                                            pending->clears[i].aspects, rec,
                                            aspects);
   if (!any)
      return true;

   /* 兑现要开新的通道，开通道不能嵌套：先结束开着的通道。 */
   if (!d3d12_cmd_pass_end(pass, hCommandList, dev, cmdbuf)) {
      pending->count = 0;
      return false;
   }

   /* 表里的项互不重叠（推迟时重叠的旧项已兑现、同一视图已合并），选中的项
    * 之间、选中与留下的项之间都没有次序依赖，按表的次序逐项兑现即可。 */
   for (i = 0; i < pending->count; i++) {
      const struct d3d12_cmd_pass_clear *clear = &pending->clears[i];

      if (d3d12_cmd_pass_pending_overlaps(&clear->rec, clear->aspects, rec,
                                          aspects)) {
         if (!cmd_pass_pending_execute(pass, hCommandList, dev, cmdbuf,
                                       clear)) {
            pending->count = 0;
            return false;
         }
         d3d12_log_verbose("%s: command list %p: deferred clear of view %p "
                           "executed before an immediate clear of the same "
                           "subresources (view %p, aspects 0x%x)",
                           entry, hCommandList.pDrvPrivate,
                           (void *)(uintptr_t)clear->rec.view,
                           (void *)(uintptr_t)rec->view, aspects);
      } else {
         if (kept < i)
            pending->clears[kept] = pending->clears[i];
         kept++;
      }
   }

   pending->count = kept;
   return true;
}

void
d3d12_cmd_pass_drop_pending(struct d3d12_cmd_pass *pass)
{
   if (pass != NULL && pass->pending != NULL)
      pass->pending->count = 0;
}
