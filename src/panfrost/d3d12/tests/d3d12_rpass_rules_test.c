/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 显式渲染通道规则头的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_rpass_rules.h 逐值输入（纯函数，没有对象、表与设备）。用例
 * 与模块文档 docs/d3d12/cmd-12x/render-pass-ddi/testing.md 的"电脑上的检查"
 * 逐条对应，期望值按下面各节的输入与 D3D12 渲染通道规则推出：
 *   1. 规范的例子（DirectX-Specs 的 D3D12 RenderPasses.md 第 634～641 行）：
 *      五项 PRESERVE_LOCAL_SRV、NO_ACCESS、PRESERVE_LOCAL_RENDER、
 *      PRESERVE_LOCAL_UAV、PRESERVE → 上光栅两项，槽位 0、1 对应描述下标 2、4。
 *   2. 深度模板五例：深度 CLEAR、模板 NO_ACCESS（D24S8）→ DSV 绑、只挂深度、
 *      深度加载 CLEAR；两面 NO_ACCESS → 不绑；深度 LOCAL_SRV 带只读深度标志
 *      → 绑、只挂深度、加载 LOAD；不带标志 → 不绑；D32 深度 PRESERVE、模板
 *      DISCARD → 只挂深度、加载 LOAD（模板一面被忽略）。
 *   3. 加载方式：DISCARD、PRESERVE、CLEAR 各一项得 DONT_CARE、LOAD、CLEAR；
 *      同一组带恢复位（0x4）全部得 LOAD；清除值逐字节等于输入；不上光栅的
 *      三项（NO_ACCESS、PRESERVE_LOCAL_SRV 不带标志、PRESERVE_LOCAL_UAV）
 *      不占槽位；颜色面的 PRESERVE_LOCAL_SRV 带只读标志也仍不上光栅。
 *   4. 解析清单：两项 RESOLVE 的渲染目标与一项深度 RESOLVE → 清单三项，
 *      次序为颜色（描述下标的次序）、深度，参数指针指向输入；带挂起位（0x2）
 *      → 清单为空；D32 的模板 RESOLVE 不收（格式没有模板面）。
 *   5. 拒绝：开始类型 7、结束类型 7、NumRenderTargets=9、个数非 0 而数组为空、
 *      RESOLVE 而 SubresourceCount 为 0、RESOLVE 而子数组为空各一例，核对错误
 *      枚举、字段名、下标与取值；类型错误排在解析错误之前（次序）；标志 0x20
 *      与 0xFFFFFFFF 只记"未知位"而不算错。
 *   6. 空的通道：个数 0、两个数组为空、标志 0 → 成功、没有任何附件与解析。
 *
 * 输入值的取法：这两组结构由运行时按应用的调用填好交下来。电脑上单测采用 DDI
 * 头的两个访问类型枚举的全部取值（0～6 全部列出，没有"未定""未指定"一类的
 * 成员），再输入表外的 7、0xFFFFFFFF 与标志的全部五位、它们的组合与表外位。
 * 文档：D12-X12-RPASS
 */

#include "d3d12_rpass_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开始与结束访问类型的原值（DDI 的 0053 版，0101 加的三项接在后面）。 */
#define BEGIN_DISCARD 0u
#define BEGIN_PRESERVE 1u
#define BEGIN_CLEAR 2u
#define BEGIN_NO_ACCESS 3u
#define BEGIN_LOCAL_RENDER 4u
#define BEGIN_LOCAL_SRV 5u
#define BEGIN_LOCAL_UAV 6u

#define END_DISCARD 0u
#define END_PRESERVE 1u
#define END_RESOLVE 2u
#define END_NO_ACCESS 3u
#define END_LOCAL_RENDER 4u
#define END_LOCAL_SRV 5u
#define END_LOCAL_UAV 6u

/* 标志的五位。 */
#define FLAG_UAV 0x1u
#define FLAG_SUSPENDING 0x2u
#define FLAG_RESUMING 0x4u
#define FLAG_RO_DEPTH 0x8u
#define FLAG_RO_STENCIL 0x10u

/* 一个渲染目标描述：存根句柄全 0，只填两个访问类型。 */
static D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053
make_rt(uint32_t begin, uint32_t end)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 desc;

   memset(&desc, 0, sizeof(desc));
   desc.BeginningAccess.Type =
      (D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053)begin;
   desc.EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)end;
   return desc;
}

/* 一个深度模板描述：句柄全 0，四个访问类型分开给。 */
static D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053
make_ds(uint32_t depth_begin, uint32_t stencil_begin, uint32_t depth_end,
        uint32_t stencil_end)
{
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 desc;

   memset(&desc, 0, sizeof(desc));
   desc.DepthBeginningAccess.Type =
      (D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053)depth_begin;
   desc.StencilBeginningAccess.Type =
      (D3D12DDI_RENDER_PASS_BEGINNING_ACCESS_TYPE_0053)stencil_begin;
   desc.DepthEndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)depth_end;
   desc.StencilEndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)stencil_end;
   return desc;
}

/* 一次调用：把请求填好运行一遍，回计划。 */
static struct d3d12_rpass_plan
run(uint32_t count, const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *rts,
    const D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 *ds, uint32_t flags,
    bool stencil_plane)
{
   struct d3d12_rpass_request req;
   struct d3d12_rpass_plan plan;

   req.target_count = count;
   req.targets = rts;
   req.ds = ds;
   req.flags = flags;
   req.stencil_plane = stencil_plane;
   d3d12_rpass_plan_make(&req, &plan);
   return plan;
}

/* ---- 1. 规范的例子 ------------------------------------------------------- */

static void
case_spec_example(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rts[5];
   struct d3d12_rpass_plan plan;

   /* 第 2、4 项上光栅，其余三项不上（规范第 634～641 行的例子）。 */
   rts[0] = make_rt(BEGIN_LOCAL_SRV, END_PRESERVE);
   rts[1] = make_rt(BEGIN_NO_ACCESS, END_PRESERVE);
   rts[2] = make_rt(BEGIN_LOCAL_RENDER, END_PRESERVE);
   rts[3] = make_rt(BEGIN_LOCAL_UAV, END_PRESERVE);
   rts[4] = make_rt(BEGIN_PRESERVE, END_PRESERVE);

   plan = run(5, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 2);
   CHECK(plan.color[0].desc_index == 2);
   CHECK(plan.color[1].desc_index == 4);
   /* 两项都从内存取回内容，清除值为 0。 */
   CHECK(plan.color[0].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[1].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[0].clear_value[0] == 0.0f);
   CHECK(!plan.dsv_bound);
   CHECK(!plan.depth_attach && !plan.stencil_attach);
   CHECK(plan.resolve_count == 0);
}

/* ---- 2. 深度模板五例 ----------------------------------------------------- */

static void
case_depth_stencil(void)
{
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 ds;
   struct d3d12_rpass_plan plan;

   /* a. D24S8 深度 CLEAR 0.25、模板 NO_ACCESS：绑 DSV、只挂深度、清除值照收。 */
   ds = make_ds(BEGIN_CLEAR, BEGIN_NO_ACCESS, END_PRESERVE, END_NO_ACCESS);
   ds.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth = 0.25f;
   ds.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Stencil = 0x12;
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.dsv_bound);
   CHECK(plan.depth_attach && !plan.stencil_attach);
   CHECK(plan.depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(plan.depth_clear == 0.25f);
   CHECK(plan.stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.stencil_clear == 0);
   CHECK(!plan.depth_read_only && !plan.stencil_read_only);

   /* b. 两面 NO_ACCESS：DSV 不绑，两面都不挂。 */
   ds = make_ds(BEGIN_NO_ACCESS, BEGIN_NO_ACCESS, END_NO_ACCESS, END_NO_ACCESS);
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(!plan.dsv_bound);
   CHECK(!plan.depth_attach && !plan.stencil_attach);
   CHECK(plan.depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);

   /* c. 深度 PRESERVE_LOCAL_SRV 带只读深度标志：绑、只挂深度、加载 LOAD。 */
   ds = make_ds(BEGIN_LOCAL_SRV, BEGIN_NO_ACCESS, END_PRESERVE, END_NO_ACCESS);
   plan = run(0, NULL, &ds, FLAG_RO_DEPTH, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.dsv_bound);
   CHECK(plan.depth_attach && !plan.stencil_attach);
   CHECK(plan.depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.depth_read_only && !plan.stencil_read_only);

   /* d. 同一路不带标志：不上光栅。 */
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(!plan.dsv_bound);
   CHECK(!plan.depth_attach && !plan.stencil_attach);

   /* 模板一面同理：只读模板标志只让模板面上光栅。 */
   ds = make_ds(BEGIN_NO_ACCESS, BEGIN_LOCAL_SRV, END_NO_ACCESS, END_PRESERVE);
   plan = run(0, NULL, &ds, FLAG_RO_STENCIL, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.dsv_bound);
   CHECK(!plan.depth_attach && plan.stencil_attach);
   CHECK(plan.stencil_load_op == D3D12_DRAW_LOAD_OP_LOAD);

   /* e. D32（格式只有深度平面）深度 PRESERVE、模板 DISCARD：只挂深度。 */
   ds = make_ds(BEGIN_PRESERVE, BEGIN_DISCARD, END_PRESERVE, END_DISCARD);
   plan = run(0, NULL, &ds, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.dsv_bound);
   CHECK(plan.depth_attach && !plan.stencil_attach);
   CHECK(plan.depth_load_op == D3D12_DRAW_LOAD_OP_LOAD);

   /* 两平面都 CLEAR：两面各取自己的清除值。 */
   ds = make_ds(BEGIN_CLEAR, BEGIN_CLEAR, END_PRESERVE, END_PRESERVE);
   ds.DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth = 0.75f;
   ds.StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil = 0x34;
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.depth_attach && plan.stencil_attach);
   CHECK(plan.depth_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(plan.depth_clear == 0.75f);
   CHECK(plan.stencil_load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(plan.stencil_clear == 0x34);

   /* 只读两位照记，不管这一面挂不挂（模板面没有格式时的标志也记）。 */
   plan = run(0, NULL, &ds, FLAG_RO_DEPTH | FLAG_RO_STENCIL, true);
   CHECK(plan.depth_read_only && plan.stencil_read_only);
}

/* ---- 3. 加载方式与清除值 ------------------------------------------------- */

static void
case_load_ops(void)
{
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rts[7];
   struct d3d12_rpass_plan plan;
   float clear[4] = { 0.25f, 0.5f, 0.75f, 1.0f };

   /* 七个开始类型各一项：四项上光栅，三项不上（次序按描述下标 0、1、2、4）。 */
   rts[0] = make_rt(BEGIN_DISCARD, END_PRESERVE);
   rts[1] = make_rt(BEGIN_PRESERVE, END_PRESERVE);
   rts[2] = make_rt(BEGIN_CLEAR, END_PRESERVE);
   memcpy(rts[2].BeginningAccess.Clear.ClearValue.Color, clear, sizeof(clear));
   rts[3] = make_rt(BEGIN_NO_ACCESS, END_PRESERVE);
   rts[4] = make_rt(BEGIN_LOCAL_RENDER, END_PRESERVE);
   rts[5] = make_rt(BEGIN_LOCAL_SRV, END_PRESERVE);
   rts[6] = make_rt(BEGIN_LOCAL_UAV, END_PRESERVE);

   plan = run(7, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 4);
   CHECK(plan.color[0].desc_index == 0);
   CHECK(plan.color[1].desc_index == 1);
   CHECK(plan.color[2].desc_index == 2);
   CHECK(plan.color[3].desc_index == 4);
   /* 2/0/1：DISCARD 得 DONT_CARE、PRESERVE 得 LOAD、CLEAR 得 CLEAR、局部渲染得 LOAD。 */
   CHECK(plan.color[0].load_op == D3D12_DRAW_LOAD_OP_DONT_CARE);
   CHECK(plan.color[1].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[2].load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(plan.color[3].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   /* 清除值逐字节等于输入；其余槽的清除值为 0。 */
   CHECK(memcmp(plan.color[2].clear_value, clear, sizeof(clear)) == 0);
   CHECK(plan.color[0].clear_value[0] == 0.0f);
   CHECK(plan.color[1].clear_value[3] == 0.0f);

   /* 颜色面的 PRESERVE_LOCAL_SRV 带两个只读标志也仍不上光栅。 */
   plan = run(7, rts, NULL, FLAG_RO_DEPTH | FLAG_RO_STENCIL, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 4);

   /* 结束访问（DISCARD、NO_ACCESS、三个局部项）不影响上光栅与加载方式。 */
   rts[0].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_NO_ACCESS;
   rts[1].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_LOCAL_RENDER;
   rts[2].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_LOCAL_SRV;
   rts[3].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_LOCAL_UAV;
   rts[4].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_DISCARD;
   plan = run(7, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 4);
   CHECK(plan.color[0].load_op == D3D12_DRAW_LOAD_OP_DONT_CARE);
   CHECK(plan.color[2].load_op == D3D12_DRAW_LOAD_OP_CLEAR);
   CHECK(plan.resolve_count == 0);
   /* 把前三项的结束访问改回 PRESERVE，后面的两路核对不受影响。 */
   rts[0].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_PRESERVE;
   rts[1].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_PRESERVE;
   rts[2].EndingAccess.Type =
      (D3D12DDI_RENDER_PASS_ENDING_ACCESS_TYPE_0053)END_PRESERVE;

   /* 带恢复位：全部取 LOAD，清除值不再带；不上光栅的仍不占槽位。 */
   plan = run(7, rts, NULL, FLAG_RESUMING, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 4);
   CHECK(plan.color[0].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[1].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[2].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[3].load_op == D3D12_DRAW_LOAD_OP_LOAD);
   CHECK(plan.color[2].clear_value[0] == 0.0f);
}

/* ---- 4. 解析清单 --------------------------------------------------------- */

static void
case_resolve(void)
{
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053
      subs0[2], subs2, subd;
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rts[3];
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 ds;
   struct d3d12_rpass_plan plan;

   memset(subs0, 0, sizeof(subs0));
   memset(&subs2, 0, sizeof(subs2));
   memset(&subd, 0, sizeof(subd));
   subs0[0].SrcSubresource = 0;
   subs0[0].DstSubresource = 1;
   subs0[0].DstX = 4;
   subs0[0].DstY = 8;
   subs0[0].SrcRect.right = 16;
   subs0[0].SrcRect.bottom = 16;
   subs0[1].SrcSubresource = 1;
   subs0[1].DstSubresource = 2;
   subs2.SrcSubresource = 2;
   subs2.DstSubresource = 3;
   subd.SrcSubresource = 0;
   subd.DstSubresource = 0;
   subd.SrcRect.right = 8;
   subd.SrcRect.bottom = 8;

   rts[0] = make_rt(BEGIN_DISCARD, END_RESOLVE);
   rts[0].EndingAccess.Resolve.SubresourceCount = 2;
   rts[0].EndingAccess.Resolve.pSubresourceParameters = subs0;
   rts[0].EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   rts[0].EndingAccess.Resolve.ResolveMode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   rts[1] = make_rt(BEGIN_PRESERVE, END_PRESERVE);
   rts[2] = make_rt(BEGIN_DISCARD, END_RESOLVE);
   rts[2].EndingAccess.Resolve.SubresourceCount = 1;
   rts[2].EndingAccess.Resolve.pSubresourceParameters = &subs2;
   rts[2].EndingAccess.Resolve.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

   /* 深度一面 RESOLVE、模板一面 PRESERVE（D24S8）。 */
   ds = make_ds(BEGIN_DISCARD, BEGIN_DISCARD, END_RESOLVE, END_PRESERVE);
   ds.DepthEndingAccess.Resolve.SubresourceCount = 1;
   ds.DepthEndingAccess.Resolve.pSubresourceParameters = &subd;
   ds.DepthEndingAccess.Resolve.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;

   plan = run(3, rts, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   /* 三项：颜色按描述下标的次序（0、2），再深度。 */
   CHECK(plan.resolve_count == 3);
   CHECK(plan.resolve[0].aspect == D3D12_RPASS_ASPECT_COLOR);
   CHECK(plan.resolve[0].desc_index == 0);
   CHECK(plan.resolve[0].params == &rts[0].EndingAccess.Resolve);
   CHECK(plan.resolve[1].aspect == D3D12_RPASS_ASPECT_COLOR);
   CHECK(plan.resolve[1].desc_index == 2);
   CHECK(plan.resolve[1].params == &rts[2].EndingAccess.Resolve);
   CHECK(plan.resolve[2].aspect == D3D12_RPASS_ASPECT_DEPTH);
   CHECK(plan.resolve[2].desc_index == D3D12_RPASS_NO_INDEX);
   CHECK(plan.resolve[2].params == &ds.DepthEndingAccess.Resolve);
   /* 参数原样引用：内容与输入逐字段相同。 */
   CHECK(plan.resolve[0].params->SubresourceCount == 2);
   CHECK(plan.resolve[0].params->pSubresourceParameters[0].DstX == 4);
   CHECK(plan.resolve[0].params->Format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(plan.resolve[0].params->ResolveMode == D3D12DDI_RESOLVE_MODE_AVERAGE);

   /* 带挂起位：清单为空（挂起的结束不解析）。 */
   plan = run(3, rts, &ds, FLAG_SUSPENDING, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.suspending);
   CHECK(plan.resolve_count == 0);

   /* 模板一面 RESOLVE 而格式没有模板面：不收这一项，深度一项照收。 */
   ds = make_ds(BEGIN_DISCARD, BEGIN_DISCARD, END_RESOLVE, END_RESOLVE);
   ds.DepthEndingAccess.Resolve.SubresourceCount = 1;
   ds.DepthEndingAccess.Resolve.pSubresourceParameters = &subd;
   ds.StencilEndingAccess.Resolve.SubresourceCount = 1;
   ds.StencilEndingAccess.Resolve.pSubresourceParameters = &subd;
   plan = run(0, NULL, &ds, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.resolve_count == 1);
   CHECK(plan.resolve[0].aspect == D3D12_RPASS_ASPECT_DEPTH);

   /* 两平面：深度一项、模板一项，深度在前。 */
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.resolve_count == 2);
   CHECK(plan.resolve[0].aspect == D3D12_RPASS_ASPECT_DEPTH);
   CHECK(plan.resolve[1].aspect == D3D12_RPASS_ASPECT_STENCIL);
   CHECK(plan.resolve[1].params == &ds.StencilEndingAccess.Resolve);
}

/* ---- 5. 拒绝与未知标志 --------------------------------------------------- */

static void
case_reject(void)
{
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053
      sub;
   D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 rts[9];
   D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 ds;
   struct d3d12_rpass_plan plan;
   uint32_t i;

   memset(&sub, 0, sizeof(sub));
   for (i = 0; i < 9; i++)
      rts[i] = make_rt(BEGIN_PRESERVE, END_PRESERVE);

   /* 个数 9：拒绝，字段与取值写出。 */
   plan = run(9, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_TARGET_COUNT);
   CHECK(strcmp(plan.error_field, "NumRenderTargets") == 0);
   CHECK(plan.error_index == D3D12_RPASS_NO_INDEX);
   CHECK(plan.error_value == 9);
   /* 个数 8 是上限，收下。 */
   plan = run(8, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 8);

   /* 个数非 0 而数组为空。 */
   plan = run(2, NULL, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_TARGETS_NULL);
   CHECK(strcmp(plan.error_field, "pRenderTargets") == 0);
   CHECK(plan.error_value == 2);

   /* 开始类型 7。 */
   rts[1] = make_rt(7, END_PRESERVE);
   plan = run(3, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_BEGIN_TYPE);
   CHECK(strcmp(plan.error_field, "BeginningAccess.Type") == 0);
   CHECK(plan.error_index == 1);
   CHECK(plan.error_value == 7);

   /* 结束类型 0xFFFFFFFF（表外的最大值）。 */
   rts[1] = make_rt(BEGIN_PRESERVE, 0xFFFFFFFFu);
   plan = run(3, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_END_TYPE);
   CHECK(strcmp(plan.error_field, "EndingAccess.Type") == 0);
   CHECK(plan.error_index == 1);
   CHECK(plan.error_value == 0xFFFFFFFFu);

   /* 深度模板四个字段各自的越界：字段名分开写。 */
   rts[1] = make_rt(BEGIN_PRESERVE, END_PRESERVE);
   ds = make_ds(7, BEGIN_PRESERVE, END_PRESERVE, END_PRESERVE);
   plan = run(3, rts, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_ERR_BEGIN_TYPE);
   CHECK(strcmp(plan.error_field, "DepthBeginningAccess.Type") == 0);
   CHECK(plan.error_index == D3D12_RPASS_NO_INDEX);
   CHECK(plan.error_value == 7);
   ds = make_ds(BEGIN_PRESERVE, 7, END_PRESERVE, END_PRESERVE);
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_ERR_BEGIN_TYPE);
   CHECK(strcmp(plan.error_field, "StencilBeginningAccess.Type") == 0);
   ds = make_ds(BEGIN_PRESERVE, BEGIN_PRESERVE, 7, END_PRESERVE);
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_ERR_END_TYPE);
   CHECK(strcmp(plan.error_field, "DepthEndingAccess.Type") == 0);
   ds = make_ds(BEGIN_PRESERVE, BEGIN_PRESERVE, END_PRESERVE, 7);
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_ERR_END_TYPE);
   CHECK(strcmp(plan.error_field, "StencilEndingAccess.Type") == 0);

   /* RESOLVE 而子资源个数为 0。 */
   rts[0] = make_rt(BEGIN_DISCARD, END_RESOLVE);
   rts[0].EndingAccess.Resolve.SubresourceCount = 0;
   rts[0].EndingAccess.Resolve.pSubresourceParameters = &sub;
   plan = run(3, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES);
   CHECK(strcmp(plan.error_field,
                "EndingAccess.Resolve.SubresourceCount") == 0);
   CHECK(plan.error_index == 0);
   CHECK(plan.error_value == 0);

   /* RESOLVE 而子数组为空。 */
   rts[0].EndingAccess.Resolve.SubresourceCount = 1;
   rts[0].EndingAccess.Resolve.pSubresourceParameters = NULL;
   plan = run(3, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES);
   CHECK(strcmp(plan.error_field,
                "EndingAccess.Resolve.pSubresourceParameters") == 0);

   /* 深度一面的 RESOLVE 子资源不合法：字段名带深度。 */
   rts[0] = make_rt(BEGIN_DISCARD, END_PRESERVE);
   ds = make_ds(BEGIN_DISCARD, BEGIN_DISCARD, END_RESOLVE, END_PRESERVE);
   plan = run(0, NULL, &ds, 0, true);
   CHECK(plan.error == D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES);
   CHECK(strcmp(plan.error_field,
                "DepthEndingAccess.Resolve.SubresourceCount") == 0);

   /* 次序：第 0 项的解析不合法、第 1 项的类型越界，报类型（类型先全部查完）。 */
   rts[0] = make_rt(BEGIN_DISCARD, END_RESOLVE);
   rts[0].EndingAccess.Resolve.SubresourceCount = 0;
   rts[0].EndingAccess.Resolve.pSubresourceParameters = &sub;
   rts[1] = make_rt(7, END_PRESERVE);
   plan = run(3, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_BEGIN_TYPE);
   CHECK(plan.error_index == 1);
   /* 类型都合法时同一组报第 0 项的解析。 */
   rts[1] = make_rt(BEGIN_PRESERVE, END_PRESERVE);
   plan = run(3, rts, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_ERR_RESOLVE_SUBRESOURCES);
   CHECK(plan.error_index == 0);
   rts[0] = make_rt(BEGIN_DISCARD, END_PRESERVE);

   /* 未知位只记 bit，不算错；已知五位全开也收。 */
   plan = run(3, rts, NULL, 0x20, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.unknown_flags == 0x20);
   CHECK(!plan.allow_uav_writes && !plan.suspending && !plan.resuming);

   plan = run(3, rts, NULL, 0xFFFFFFFFu, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.unknown_flags == 0xFFFFFFE0u);
   CHECK(plan.allow_uav_writes && plan.suspending && plan.resuming);
   CHECK(plan.depth_read_only && plan.stencil_read_only);

   plan = run(3, rts, NULL, FLAG_UAV, false);
   CHECK(plan.error == D3D12_RPASS_OK && plan.unknown_flags == 0);
   CHECK(plan.allow_uav_writes && !plan.suspending && !plan.resuming);
}

/* ---- 6. 空的通道 --------------------------------------------------------- */

static void
case_empty(void)
{
   struct d3d12_rpass_plan plan;

   /* 个数 0、两个数组为空：成功，没有任何附件与解析。 */
   plan = run(0, NULL, NULL, 0, false);
   CHECK(plan.error == D3D12_RPASS_OK);
   CHECK(plan.color_count == 0);
   CHECK(!plan.dsv_bound);
   CHECK(!plan.depth_attach && !plan.stencil_attach);
   CHECK(plan.resolve_count == 0);
   CHECK(plan.error_field == NULL);
   CHECK(plan.error_index == D3D12_RPASS_NO_INDEX);
}

int
main(void)
{
   case_spec_example();
   case_depth_stencil();
   case_load_ops();
   case_resolve();
   case_reject();
   case_empty();

   printf("d3d12_rpass_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
