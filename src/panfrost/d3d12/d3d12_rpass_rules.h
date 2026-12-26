/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 显式渲染通道的规则头（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/render-pass-ddi/）。
 *
 * pfnBeginRenderPass（表类型 20，DDI 的 0053 版
 * [SDK: um/d3d12umddi.h]）的第一个规则头：把入口的输入换成一份
 * 通道计划，供开通道一侧按计划改各附件的加载方式、清除值与挂载的面，并记下
 * 结束时要做的解析。全部是纯函数（header-only，static inline）：不分配内存、
 * 不写日志、不加锁、不读模块状态、不依赖设备。第一个错误写进计划的 error 与
 * error_field、error_index、error_value，日志由调用方写（tasks/process.md 第 4
 * 节"拒绝要写原因"）。
 *
 * 上光栅与槽位，按 [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:607-641]：
 * 开始访问是 DISCARD、PRESERVE、CLEAR 或 PRESERVE_LOCAL_RENDER 的面一律上
 * 光栅；PRESERVE_LOCAL_SRV 只在深度或模板面带相应的只读标志（0x8 只读深度、
 * 0x10 只读模板）时上光栅，颜色面从不；PRESERVE_LOCAL_UAV 与 NO_ACCESS 不上。
 * 上光栅的颜色附件按描述数组里出现的次序、不留空位排成槽位 0、1……，槽位 i 是
 * 计划的 color[i]，color[i].desc_index 是它在描述数组里的下标：管线状态的渲染
 * 目标槽位与之一一对应（规范例子的：五项里第 2、4 项上光栅，对应管线
 * 状态的槽位 0、1）。深度与模板两面各自判：一面 NO_ACCESS、另一面上光栅时 DSV
 * 照绑、只挂一面 [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:370-373]。
 *
 * 加载方式：上光栅的附件按开始访问取，DISCARD 取 DONT_CARE、CLEAR 取 CLEAR 并
 * 带上清除值、其余取 LOAD；带恢复位（0x4）时全部取 LOAD，不看开始访问（恢复的
 * 通道从内存取回内容 [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:558-582]）。
 * 存储方式与结束访问（DISCARD、NO_ACCESS、PRESERVE_LOCAL_*）不进计划：本驱动
 * 显式通道的存储一律 STORE，理由见 d3d12_cmd_pass.c 文件头（存储方式在开通道
 * 时就要定，中途断开后重开的加载只能 LOAD）。PRESERVE_LOCAL_* 的
 * AdditionalWidth 与 AdditionalHeight 不进计划：层级 1 不按局部访问优化
 * [推断]，层级说明不要求层级 1 用它们
 * [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:711-738]。
 *
 * 解析清单：结束访问是 RESOLVE 的项按颜色（描述下标的次序）、再深度、再模板的
 * 次序排进 resolve；每项记面、描述下标与解析参数的指针，参数不复制（调用方按
 * "显式通道的解析清单"深拷贝）。带挂起位（0x2）时不进清单：挂起的结束不做解析，
 * 逻辑上的结束访问取最后一个不带挂起的通道，那一次的清单里有这几项。DSV 的格式
 * 没有模板面时模板一面不挂、不解析。
 *
 * 拒绝（只记第一个错误，后面不再看）：NumRenderTargets 大于 8、数组为空而个数
 * 非 0、各开始与结束访问的类型越出 0～6、RESOLVE 而 SubresourceCount 为 0 或
 * 子数组为空。标志里已知五位之外的位记进 unknown_flags 而不算错：调用方写一行
 * 后仍然开通道（更高版本可能加位）。
 *
 * 依赖：D3D12 的 DDI 头经 d3d12_adapter.h 一并引入；附件加载方式的常量在
 * d3d12_draw_types.h（取值与 VkAttachmentLoadOp 相等，纯头，本头不含
 * d3d12_device.h）。不含 PanVK 与 kmod 的头
 * 文件，x64 档在电脑上单测。
 *
 * 文档：D12-X12-RPASS
 */

#ifndef D3D12_RPASS_RULES_H
#define D3D12_RPASS_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_draw_types.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 颜色槽的个数：D3D12 的同时渲染目标个数，与绑定快照的槽位数
 * （D3D12_CMD_RT_MAX_RENDER_TARGETS）相同。入口报的个数超过它拒绝。 */
#define D3D12_RPASS_MAX_RENDER_TARGETS 8u

/* 解析清单的项数上限：8 个颜色描述加深度与模板两面。 */
#define D3D12_RPASS_MAX_RESOLVES 10u

/* 深度模板的项没有描述下标（描述只有一个）。 */
#define D3D12_RPASS_NO_INDEX 0xFFFFFFFFu

/* 标志里认识的五位：写 UAV、挂起、恢复、只读深度、只读模板
 * [SDK: um/d3d12umddi.h]。 */
#define D3D12_RPASS_FLAGS_KNOWN                                              \
   ((uint32_t)(D3D12DDI_RENDER_PASS_FLAG_0053_ALLOW_UAV_WRITES |             \
               D3D12DDI_RENDER_PASS_FLAG_0053_SUSPENDING_PASS |              \
               D3D12DDI_RENDER_PASS_FLAG_0053_RESUMING_PASS |                \
               D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH |         \
               D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_STENCIL))

/* 开始与结束访问类型的上限：0053 版列了 0～3、0101 加的三项接在后面（序号
 * 4～6）。越过的取值表外，拒绝。 */
#define D3D12_RPASS_BEGIN_TYPE_MAX                                           \
   ((uint32_t)                                                               \
       D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0101_PRESERVE_LOCAL_UAV)
#define D3D12_RPASS_END_TYPE_MAX                                             \
   ((uint32_t)D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0101_PRESERVE_LOCAL_UAV)

/* 一个附件所在的方面：颜色、深度、模板。颜色面的描述是渲染目标描述，深度与
 * 模板面共用深度模板描述。上光栅的判定与解析清单按它区分。 */
enum d3d12_rpass_aspect {
   D3D12_RPASS_ASPECT_COLOR = 0,
   D3D12_RPASS_ASPECT_DEPTH = 1,
   D3D12_RPASS_ASPECT_STENCIL = 2,
};

/* 计划的拒绝类别。调用方按类别写原因（d3d12_rpass_error_name 的串），不把本
 * 枚举直接交给运行时。 */
enum d3d12_rpass_error {
   D3D12_RPASS_OK = 0,
   D3D12_RPASS_ERR_TARGET_COUNT,      /* NumRenderTargets 超过 8 */
   D3D12_RPASS_ERR_TARGETS_NULL,      /* 个数非 0 而数组为空 */
   D3D12_RPASS_ERR_BEGIN_TYPE,        /* 开始访问的类型越出 0～6 */
   D3D12_RPASS_ERR_END_TYPE,          /* 结束访问的类型越出 0～6 */
   D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES, /* RESOLVE 的子资源个数为 0 或数组为空 */
};

/* 拒绝原因的短句：调用方拿它当"只写第一次"的键与日志里的原因短语。表外的值
 * 回 "unknown"。 */
static inline const char *
d3d12_rpass_error_name(enum d3d12_rpass_error error)
{
   switch (error) {
   case D3D12_RPASS_OK:
      return "ok";
   case D3D12_RPASS_ERR_TARGET_COUNT:
      return "render target count exceeds 8";
   case D3D12_RPASS_ERR_TARGETS_NULL:
      return "render target array is NULL";
   case D3D12_RPASS_ERR_BEGIN_TYPE:
      return "beginning access type out of range";
   case D3D12_RPASS_ERR_END_TYPE:
      return "ending access type out of range";
   case D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES:
      return "resolve subresources missing";
   default:
      return "unknown";
   }
}

/* 一个上光栅的颜色槽。desc_index 是描述数组里的下标（管线状态的槽位 i 对应
 * 它）；加载方式与清除值按文件头的规则取，加载方式不是 CLEAR 时清除值为 0。 */
struct d3d12_rpass_color_slot {
   uint32_t desc_index;
   uint32_t load_op;     /* D3D12_DRAW_LOAD_OP_* */
   float clear_value[4];
};

/* 解析清单的一项。aspect 是面；desc_index 是颜色描述的下标，深度与模板一项为
 * D3D12_RPASS_NO_INDEX；params 指向入口参数里的解析参数，不复制。 */
struct d3d12_rpass_resolve {
   enum d3d12_rpass_aspect aspect;
   uint32_t desc_index;
   const D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_PARAMETERS_0053 *params;
};

/* 一次 BeginRenderPass 的计划。上光栅的颜色附件按槽位排列（color_count 是
 * 个数，0～8）；depth_attach 与 stencil_attach 是挂到管线上的两面（一面
 * NO_ACCESS 或另一面没有该平面时为假），dsv_bound 是两面之或（假时不绑 DSV）；
 * 两面的 load_op 只在挂载的面有意义，不挂时为 LOAD、清除值为 0；只读两位是
 * 标志里 0x8 与 0x10 的原值；error 非 OK 时其余字段不完整，调用方丢掉这一次
 * 计划。 */
struct d3d12_rpass_plan {
   uint32_t color_count;
   struct d3d12_rpass_color_slot color[D3D12_RPASS_MAX_RENDER_TARGETS];

   bool dsv_bound;
   bool depth_attach;
   bool stencil_attach;
   bool depth_read_only;
   bool stencil_read_only;
   uint32_t depth_load_op;     /* D3D12_DRAW_LOAD_OP_*，depth_attach 为真时有效 */
   float depth_clear;
   uint32_t stencil_load_op;   /* D3D12_DRAW_LOAD_OP_*，stencil_attach 为真时有效 */
   uint32_t stencil_clear;

   uint32_t resolve_count;
   struct d3d12_rpass_resolve resolve[D3D12_RPASS_MAX_RESOLVES];

   bool allow_uav_writes;
   bool suspending;
   bool resuming;
   uint32_t unknown_flags;     /* 已知五位之外的位，不算错 */

   enum d3d12_rpass_error error;
   const char *error_field;    /* 第一个出错的字段名（静态串，不含下标） */
   uint32_t error_index;       /* 出错的描述下标；深度模板的项为 D3D12_RPASS_NO_INDEX */
   uint32_t error_value;       /* 出错字段的取值 */
};

/* 一次 BeginRenderPass 的输入：入口的个数、渲染目标描述数组（可空，个数非 0
 * 时不可空）、深度模板描述（可空）、标志的原值，以及 DSV 格式有没有模板面
 * （调用方按格式给，本头不引格式表）。 */
struct d3d12_rpass_request {
   uint32_t target_count;
   const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *targets;
   const D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 *ds;
   uint32_t flags;        /* D3D12DDIARG_RENDER_PASS_FLAGS_0053 的原值 */
   bool stencil_plane;
};

/* 一个方面在给定的开始访问下是否上光栅（文件头"上光栅与槽位"）。类型越出
 * 0～6 时按不上处理，越界由 plan_make 先一步拒绝。 */
static inline bool
d3d12_rpass_begin_access_bound(uint32_t type, enum d3d12_rpass_aspect aspect,
                               uint32_t flags)
{
   switch (type) {
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_DISCARD:
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_PRESERVE:
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR:
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0101_PRESERVE_LOCAL_RENDER:
      return true;
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0101_PRESERVE_LOCAL_SRV:
      /* 只有深度与模板面能靠只读标志上光栅；颜色面没有这一路。 */
      if (aspect == D3D12_RPASS_ASPECT_DEPTH)
         return (flags & D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH) !=
                0;
      if (aspect == D3D12_RPASS_ASPECT_STENCIL)
         return (flags &
                 D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_STENCIL) != 0;
      return false;
   default:
      /* NO_ACCESS、PRESERVE_LOCAL_UAV 与表外的取值。 */
      return false;
   }
}

/* 一个上光栅的面在给定的开始访问下取哪个加载方式。带恢复位时一律 LOAD，
 * 不看开始访问（文件头"加载方式"）。 */
static inline uint32_t
d3d12_rpass_begin_access_load(uint32_t type, bool resuming)
{
   if (resuming)
      return D3D12_DRAW_LOAD_OP_LOAD;
   switch (type) {
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_DISCARD:
      return D3D12_DRAW_LOAD_OP_DONT_CARE;
   case D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053_CLEAR:
      return D3D12_DRAW_LOAD_OP_CLEAR;
   default:
      /* PRESERVE、PRESERVE_LOCAL_RENDER、PRESERVE_LOCAL_SRV（上光栅时）
       * 都从内存取回内容。 */
      return D3D12_DRAW_LOAD_OP_LOAD;
   }
}

/* 记一次拒绝。plan_make 只记第一个错误，调用方看到 error 非 OK 即整份计划不用。 */
static inline void
d3d12_rpass_plan_reject(struct d3d12_rpass_plan *out,
                        enum d3d12_rpass_error error, const char *field,
                        uint32_t index, uint32_t value)
{
   out->error = error;
   out->error_field = field;
   out->error_index = index;
   out->error_value = value;
}

/* 一份解析参数是否可用：子资源个数非 0、子数组非空。不可用时记拒绝并回假。 */
static inline bool
d3d12_rpass_resolve_ok(
   const D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_PARAMETERS_0053 *params,
   const char *count_field, const char *array_field, uint32_t index,
   struct d3d12_rpass_plan *out)
{
   if (params->SubresourceCount == 0) {
      d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES,
                              count_field, index, params->SubresourceCount);
      return false;
   }
   if (params->pSubresourceParameters == NULL) {
      d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES,
                              array_field, index, 0);
      return false;
   }
   return true;
}

/* 一份通道计划。判定次序（单测的期望依赖这个次序）：
 * 1. 标志拆成三位布尔与 unknown_flags，只读两位照记（不拒绝）。
 * 2. 个数大于 8、数组为空而个数非 0 拒绝。
 * 3. 逐项检查各开始与结束访问的类型在 0～6 之内：先渲染目标（按描述下标的
 *    次序），再深度模板的四个字段。一处的拒绝不再看后面。
 * 4. 上光栅的颜色附件按描述下标的次序排成槽位，取加载方式与清除值。
 * 5. 深度模板两面各自上光栅、取加载方式与清除值；格式没有模板面时模板一面
 *    不挂。
 * 6. 不带挂起位时收集解析清单：颜色按描述下标的次序，再深度，再模板；DSV 的
 *    格式没有模板面时模板一面不解析。RESOLVE 而子资源个数为 0 或子数组为空
 *    拒绝。
 * 参数指针由调用方保证非空；*out 先清零，出错时只保证已清零与 error 一项的
 * 三个附带字段有效。 */
static inline void
d3d12_rpass_plan_make(const struct d3d12_rpass_request *req,
                      struct d3d12_rpass_plan *out)
{
   const D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 *ds = req->ds;
   uint32_t i;

   memset(out, 0, sizeof(*out));
   out->error = D3D12_RPASS_OK;
   out->error_index = D3D12_RPASS_NO_INDEX;
   out->allow_uav_writes =
      (req->flags & D3D12DDI_RENDER_PASS_FLAG_0053_ALLOW_UAV_WRITES) != 0;
   out->suspending =
      (req->flags & D3D12DDI_RENDER_PASS_FLAG_0053_SUSPENDING_PASS) != 0;
   out->resuming =
      (req->flags & D3D12DDI_RENDER_PASS_FLAG_0053_RESUMING_PASS) != 0;
   out->depth_read_only =
      (req->flags & D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_DEPTH) != 0;
   out->stencil_read_only =
      (req->flags & D3D12DDI_RENDER_PASS_FLAG_0101_BIND_READ_ONLY_STENCIL) != 0;
   out->unknown_flags = req->flags & ~D3D12_RPASS_FLAGS_KNOWN;

   if (req->target_count > D3D12_RPASS_MAX_RENDER_TARGETS) {
      d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_TARGET_COUNT,
                              "NumRenderTargets", D3D12_RPASS_NO_INDEX,
                              req->target_count);
      return;
   }
   if (req->target_count != 0 && req->targets == NULL) {
      d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_TARGETS_NULL,
                              "pRenderTargets", D3D12_RPASS_NO_INDEX,
                              req->target_count);
      return;
   }

   /* 类型越界先全部查完：后面各项的判定依赖类型有效。 */
   for (i = 0; i < req->target_count; i++) {
      uint32_t begin = (uint32_t)req->targets[i].BeginningAccess.Type;
      uint32_t end = (uint32_t)req->targets[i].EndingAccess.Type;

      if (begin > D3D12_RPASS_BEGIN_TYPE_MAX) {
         d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_BEGIN_TYPE,
                                 "BeginningAccess.Type", i, begin);
         return;
      }
      if (end > D3D12_RPASS_END_TYPE_MAX) {
         d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_END_TYPE,
                                 "EndingAccess.Type", i, end);
         return;
      }
   }
   if (ds != NULL) {
      uint32_t depth_begin = (uint32_t)ds->DepthBeginningAccess.Type;
      uint32_t stencil_begin = (uint32_t)ds->StencilBeginningAccess.Type;
      uint32_t depth_end = (uint32_t)ds->DepthEndingAccess.Type;
      uint32_t stencil_end = (uint32_t)ds->StencilEndingAccess.Type;

      if (depth_begin > D3D12_RPASS_BEGIN_TYPE_MAX) {
         d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_BEGIN_TYPE,
                                 "DepthBeginningAccess.Type",
                                 D3D12_RPASS_NO_INDEX, depth_begin);
         return;
      }
      if (stencil_begin > D3D12_RPASS_BEGIN_TYPE_MAX) {
         d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_BEGIN_TYPE,
                                 "StencilBeginningAccess.Type",
                                 D3D12_RPASS_NO_INDEX, stencil_begin);
         return;
      }
      if (depth_end > D3D12_RPASS_END_TYPE_MAX) {
         d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_END_TYPE,
                                 "DepthEndingAccess.Type",
                                 D3D12_RPASS_NO_INDEX, depth_end);
         return;
      }
      if (stencil_end > D3D12_RPASS_END_TYPE_MAX) {
         d3d12_rpass_plan_reject(out, D3D12_RPASS_ERR_END_TYPE,
                                 "StencilEndingAccess.Type",
                                 D3D12_RPASS_NO_INDEX, stencil_end);
         return;
      }
   }

   /* 上光栅的颜色附件：按描述下标的次序排成槽位。 */
   for (i = 0; i < req->target_count; i++) {
      const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *rt =
         &req->targets[i];
      uint32_t begin = (uint32_t)rt->BeginningAccess.Type;
      struct d3d12_rpass_color_slot *slot;

      if (!d3d12_rpass_begin_access_bound(begin, D3D12_RPASS_ASPECT_COLOR,
                                          req->flags))
         continue;

      slot = &out->color[out->color_count];
      slot->desc_index = i;
      slot->load_op = d3d12_rpass_begin_access_load(begin, out->resuming);
      if (slot->load_op == D3D12_DRAW_LOAD_OP_CLEAR)
         memcpy(slot->clear_value,
                rt->BeginningAccess.Clear.ClearValue.Color,
                sizeof(slot->clear_value));
      out->color_count++;
   }

   /* 深度模板：两面各自上光栅；格式没有模板面时模板一面不挂。 */
   if (ds != NULL) {
      uint32_t depth_begin = (uint32_t)ds->DepthBeginningAccess.Type;
      uint32_t stencil_begin = (uint32_t)ds->StencilBeginningAccess.Type;

      out->depth_attach = d3d12_rpass_begin_access_bound(
         depth_begin, D3D12_RPASS_ASPECT_DEPTH, req->flags);
      out->stencil_attach =
         req->stencil_plane &&
         d3d12_rpass_begin_access_bound(stencil_begin,
                                        D3D12_RPASS_ASPECT_STENCIL, req->flags);
      out->dsv_bound = out->depth_attach || out->stencil_attach;
      out->depth_load_op =
         out->depth_attach
            ? d3d12_rpass_begin_access_load(depth_begin, out->resuming)
            : D3D12_DRAW_LOAD_OP_LOAD;
      out->stencil_load_op =
         out->stencil_attach
            ? d3d12_rpass_begin_access_load(stencil_begin, out->resuming)
            : D3D12_DRAW_LOAD_OP_LOAD;
      if (out->depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR)
         out->depth_clear =
            ds->DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth;
      if (out->stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR)
         out->stencil_clear =
            ds->StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil;
   }

   /* 解析清单：挂起的结束不解析（清单由最后一个不带挂起的通道给出）。 */
   if (out->suspending)
      return;

   for (i = 0; i < req->target_count; i++) {
      const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *rt =
         &req->targets[i];
      struct d3d12_rpass_resolve *item;

      if ((uint32_t)rt->EndingAccess.Type !=
          D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE)
         continue;
      if (!d3d12_rpass_resolve_ok(
             &rt->EndingAccess.Resolve, "EndingAccess.Resolve.SubresourceCount",
             "EndingAccess.Resolve.pSubresourceParameters", i, out))
         return;

      item = &out->resolve[out->resolve_count];
      item->aspect = D3D12_RPASS_ASPECT_COLOR;
      item->desc_index = i;
      item->params = &rt->EndingAccess.Resolve;
      out->resolve_count++;
   }

   if (ds == NULL)
      return;

   if ((uint32_t)ds->DepthEndingAccess.Type ==
       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE) {
      struct d3d12_rpass_resolve *item;

      if (!d3d12_rpass_resolve_ok(
             &ds->DepthEndingAccess.Resolve,
             "DepthEndingAccess.Resolve.SubresourceCount",
             "DepthEndingAccess.Resolve.pSubresourceParameters",
             D3D12_RPASS_NO_INDEX, out))
         return;

      item = &out->resolve[out->resolve_count];
      item->aspect = D3D12_RPASS_ASPECT_DEPTH;
      item->desc_index = D3D12_RPASS_NO_INDEX;
      item->params = &ds->DepthEndingAccess.Resolve;
      out->resolve_count++;
   }

   if (!req->stencil_plane)
      return;

   if ((uint32_t)ds->StencilEndingAccess.Type ==
       D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053_RESOLVE) {
      struct d3d12_rpass_resolve *item;

      if (!d3d12_rpass_resolve_ok(
             &ds->StencilEndingAccess.Resolve,
             "StencilEndingAccess.Resolve.SubresourceCount",
             "StencilEndingAccess.Resolve.pSubresourceParameters",
             D3D12_RPASS_NO_INDEX, out))
         return;

      item = &out->resolve[out->resolve_count];
      item->aspect = D3D12_RPASS_ASPECT_STENCIL;
      item->desc_index = D3D12_RPASS_NO_INDEX;
      item->params = &ds->StencilEndingAccess.Resolve;
      out->resolve_count++;
   }
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RPASS_RULES_H */
