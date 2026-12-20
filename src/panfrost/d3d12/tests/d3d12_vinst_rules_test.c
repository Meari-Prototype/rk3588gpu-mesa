/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视图实例化规则头的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_vinst_rules.h 逐值输入（纯函数，没有对象、表与设备）。用例
 * 与模块文档 docs/d3d12/cmd-12x/view-instancing/testing.md 的"电脑上的检查"逐条
 * 对应，期望值与该模块 design.md 里的样例相同：
 *   1. 五个成功的例子（a、b、c、g 与个数 0）：层掩码、视图号表、视口表、要不要
 *      写视口号逐项相同；个数 0 按不启用。
 *   2. 拒绝与逐视图展开：同一层号用两次（d）、层号 8（e）、带几何段而
 *      multiviewGeometryShader 为假、带外壳与域段而 multiviewTessellationShader
 *      为假四类收下、标逐视图展开（原因短语各一条）；个数 5（f）回
 *      E_INVALIDARG；multiview 未启用、视口表非 0 而 ViewportIndex 写不出、
 *      数组为空、逐视图展开而层号要由顶点段写且 shaderOutputLayer 为假各一例，
 *      字段名与取值正确。
 *   3. 变体：a、c、g 的份数 3、15、1；每个变体的视图掩码按位序展开，与
 *      变体下标互为反函数；不带掩码标志时实际编 1 份。
 *   4. 有效层掩码与变体下标六行逐行（c 的 0x5、0x0、0xFFFFFFFF、0x8 与 b 的
 *      0x2、0x3），实例掩码的高位不计入。
 *   5. 标志：0x1 以外的位只记进 unknown_flags 而不算错（0x20、0x10 与
 *      0xFFFFFFFF），0 与 0x1 都可建。
 *   6. 开发板实测的两组位置表：探针 -x12 的 vinst_two（vinst_mask 与 vinst_query 是
 *      同一组）与 vinst_vp 交给驱动的位置，按原样输入；期望取自同一次运行的驱动日志
 *      里管线状态的建成行。
 *   7. 逐视图展开：实例掩码 0b101、视图数 3 录两次，SV_ViewID（号 1 的取值）依次
 *      0、2，层号与视口表逐视图取自管线状态；不带掩码标志时全部视图；多视图路径
 *      的参数与换算保持不变。探针 -x12 新三项交给驱动的位置各一例。
 *
 * 输入值的取法：这两个 DDI
 * 结构的取值由运行时按应用的调用填好交下来。DDI 的 D3D12DDI_VIEW_INSTANCING_FLAGS
 * （um/d3d12umddi.h）只有 NONE（0）与 ENABLE_VIEW_INSTANCE_MASKING（1）两项，两个
 * 都输入一遍，再输入表外的位；ViewInstanceCount 输入 0～4 与 5；
 * RenderTargetArrayIndex 输入 0～7 与 8（上限）、0xFFFFFFFF；ViewportArrayIndex
 * 输入 0～3 与 0xFFFFFFFF。开发板上实际收到的取值在第 6 项；逐视图展开的三类
 * 限制：这三类管线状态尚无开发板记录，按探针 -x12 新三项
 * 交给驱动的位置原样输入（第 7 项）。
 * 文档：D12-X12-VINST
 */

#include "d3d12_vinst_rules.h"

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

/* 标志的两项与表外位。 */
#define VFLAG_NONE 0x0u
#define VFLAG_MASK_ENABLE 0x1u

/* 内部设备的缺省能力：与内部设备在 v10 上的回答一致（multiview 启用、上限 8、
 * 两项带视图实例化的几何与细分特性不报、能写 ViewportIndex、多视口已启用）。 */
static struct d3d12_vinst_caps
default_caps(void)
{
   return (struct d3d12_vinst_caps){
      .multiview = true,
      .max_multiview_view_count = 8u,
      .multiview_geometry_shader = false,
      .multiview_tessellation_shader = false,
      .shader_output_viewport_index = true,
      .multi_viewport = true,
      .shader_output_layer = true,
   };
}

/* 一次计划：个数、位置数组（可空）、标志、两段存在标志与能力。 */
static struct d3d12_vinst_plan
run(unsigned count, const D3D12DDI_VIEW_INSTANCE_LOCATION *locations,
    uint32_t flags, bool has_geometry, bool has_tessellation,
    struct d3d12_vinst_caps caps)
{
   struct d3d12_vinst_request request;
   struct d3d12_vinst_plan plan;

   memset(&request, 0, sizeof(request));
   request.view_instance_count = count;
   request.locations = locations;
   request.flags = flags;
   request.has_geometry = has_geometry;
   request.has_tessellation = has_tessellation;
   request.caps = caps;
   memset(&plan, 0, sizeof(plan));
   d3d12_vinst_plan_make(&request, &plan);
   return plan;
}

/* 一组位置：视口号与层号的次序同 D3D12DDI_VIEW_INSTANCE_LOCATION 的字段次序
 * （ViewportArrayIndex、RenderTargetArrayIndex）。 */
static D3D12DDI_VIEW_INSTANCE_LOCATION
loc(uint32_t viewport, uint32_t layer)
{
   D3D12DDI_VIEW_INSTANCE_LOCATION location;

   location.ViewportArrayIndex = viewport;
   location.RenderTargetArrayIndex = layer;
   return location;
}

/* 一个计划摘要的四个表值：层掩码、视图号表、视口表、要不要写视口号。 */
static void
check_state(const struct d3d12_vinst_plan *plan, uint32_t layer_mask,
            uint32_t view_ids, uint32_t viewports, bool viewport_output)
{
   CHECK(plan->hr == S_OK);
   CHECK(plan->state.layer_mask == layer_mask);
   CHECK(plan->state.view_index_to_view_id == view_ids);
   CHECK(plan->state.view_id_to_viewport == viewports);
   CHECK(plan->state.viewport_output == viewport_output);
   CHECK(plan->reject.why == NULL);
}

/* calc-out 第一节的五个成功例子：a、b、c、g 与个数 0（不启用）。 */
static void
case_plans(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[4];
   struct d3d12_vinst_plan plan;

   /* a two views rt0 rt1 vp0：两个视图分别到层 0、1，视口号都是 0。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   check_state(&plan, 0x3u, 0x4u, 0x0u, false);
   CHECK(plan.state.view_count == 2);
   CHECK(!plan.state.mask_enabled);
   CHECK(plan.state.variant_count == 3u);
   CHECK(plan.unknown_flags == 0);

   /* b two views rt1 rt0 vp0 vp1：视图 0 到层 1、视图 1 到层 0，视口号 0、1
    * 按视图次序写进视口表（每视图八位）。 */
   locations[0] = loc(0, 1);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   check_state(&plan, 0x3u, 0x1u, 0x00000100u, true);
   CHECK(plan.state.variant_count == 3u);

   /* c four views rt0,2,4,6 vp0..3：层号不连续，视图号表按层号存视图编号。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(1, 2);
   locations[2] = loc(2, 4);
   locations[3] = loc(3, 6);
   plan = run(4, locations, VFLAG_NONE, false, false, caps);
   check_state(&plan, 0x55u, 0x3210u, 0x03020100u, true);
   CHECK(plan.state.variant_count == 15u);

   /* g one view rt3：一个视图到层 3，视图号 0 写在层 3 的两位，视口表为 0。 */
   locations[0] = loc(0, 3);
   plan = run(1, locations, VFLAG_NONE, false, false, caps);
   check_state(&plan, 0x8u, 0x0u, 0x0u, false);
   CHECK(plan.state.variant_count == 1u);

   /* h count 0：不启用，摘要全 0，位置数组可以为空。 */
   plan = run(0, NULL, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == S_OK);
   CHECK(plan.state.view_count == 0);
   CHECK(plan.state.layer_mask == 0);
   CHECK(plan.state.view_index_to_view_id == 0);
   CHECK(plan.state.view_id_to_viewport == 0);
   CHECK(!plan.state.viewport_output);
   CHECK(plan.state.variant_count == 0);
   CHECK(plan.unknown_flags == 0);
   CHECK(plan.reject.why == NULL);
}

/* 逐视图展开的计划：成功、原因短语、层掩码与视图号表为 0、variant_count 是视图
 * 个数，编出的份数是视图个数加层号非 0 的视图个数（各多一份层号 0 的）。 */
static void
check_per_view(const struct d3d12_vinst_plan *plan, const char *why)
{
   unsigned nonzero = 0;
   unsigned v;

   for (v = 0; v < plan->state.view_count; v++)
      nonzero += plan->state.view_layers[v] != 0 ? 1u : 0u;
   CHECK(plan->hr == S_OK);
   CHECK(plan->state.per_view);
   CHECK(plan->per_view_why != NULL && strcmp(plan->per_view_why, why) == 0);
   CHECK(plan->state.layer_mask == 0);
   CHECK(plan->state.view_index_to_view_id == 0);
   CHECK(plan->state.variant_count == plan->state.view_count);
   CHECK(d3d12_vinst_compiled_variants(&plan->state) ==
         plan->state.view_count + nonzero);
   CHECK(d3d12_vinst_zero_layer_views(&plan->state) == nonzero);
   CHECK(plan->reject.why == NULL);
}

/* calc-out 第一节的拒绝例子、逐视图展开的四类与能力、参数方面的拒绝。 */
static void
case_rejects(void)
{
   struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[5];
   struct d3d12_vinst_plan plan;

   /* 个数越界的例子只读前一项，其余项照样置 0：规则头在个数检查处就返回。 */
   memset(locations, 0, sizeof(locations));

   /* d repeated rt：同一层号用两次，Vulkan 的多视图表达不了：收下、逐视图展开，
    * 视口表照算。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   check_per_view(&plan, "the same render target array index is used for "
                         "two views");
   CHECK(plan.state.view_id_to_viewport == 0x00000100u);
   CHECK(plan.state.viewport_output);
   CHECK(plan.state.view_layers[0] == 0 && plan.state.view_layers[1] == 0);

   /* e rt 8：层号等于上限 8，不小于 min(maxMultiviewViewCount, 8)：逐视图展开。 */
   locations[0] = loc(0, 8);
   plan = run(1, locations, VFLAG_NONE, false, false, caps);
   check_per_view(&plan, "a render target array index is not below "
                         "min(maxMultiviewViewCount, 8)");
   CHECK(plan.state.view_layers[0] == 8u);

   /* 层号 7 是多视图路径的最高一层；0xFFFFFFFF 同样逐视图展开，层号照存原值
    * （规范没有上限，越界在绘制时按附件的层数判）。 */
   locations[0] = loc(0, 7);
   plan = run(1, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == S_OK && !plan.state.per_view);
   CHECK(plan.state.layer_mask == 0x80u);
   locations[0] = loc(0, 0xffffffffu);
   plan = run(1, locations, VFLAG_NONE, false, false, caps);
   check_per_view(&plan, "a render target array index is not below "
                         "min(maxMultiviewViewCount, 8)");
   CHECK(plan.state.view_layers[0] == 0xffffffffu);

   /* 逐视图展开、层号非 0 而层号要由顶点段写，shaderOutputLayer 为假：E_NOTIMPL，
    * 写出视图下标与层号；带几何段（几何段写层号）或层号都是 0 时不要求。 */
   caps.shader_output_layer = false;
   locations[0] = loc(0, 0);
   locations[1] = loc(0, 9);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_NOTIMPL);
   CHECK(strcmp(plan.reject.field, "RenderTargetArrayIndex") == 0);
   CHECK(plan.reject.index == 1 && plan.reject.value == 9);
   plan = run(2, locations, VFLAG_NONE, true, false, caps);
   CHECK(plan.hr == S_OK && plan.state.per_view);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == S_OK && plan.state.per_view);
   caps = default_caps();

   /* f count 5：超过 D3D12_MAX_VIEW_INSTANCE_COUNT，回 E_INVALIDARG。 */
   locations[0] = loc(0, 0);
   plan = run(5, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_INVALIDARG);
   CHECK(strcmp(plan.reject.field, "ViewInstanceCount") == 0);
   CHECK(plan.reject.value == 5);

   /* 个数非 0 而数组为空：E_INVALIDARG。 */
   plan = run(1, NULL, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_INVALIDARG);
   CHECK(strcmp(plan.reject.field, "pViewInstanceLocations") == 0);

   /* multiview 未启用：E_NOTIMPL，能力名是字段名。 */
   caps = default_caps();
   caps.multiview = false;
   caps.max_multiview_view_count = 0;
   locations[0] = loc(0, 0);
   plan = run(1, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_NOTIMPL);
   CHECK(strcmp(plan.reject.field, "multiview") == 0);

   /* 带几何段而 multiviewGeometryShader 为假（PanVK 在 v10 上就是这个回答）：逐
    * 视图展开。带外壳与域段而 multiviewTessellationShader 为假同样逐视图展开。两项
    * 报真时仍走多视图路径。 */
   caps = default_caps();
   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, true, false, caps);
   check_per_view(&plan, "a geometry stage is present and the physical "
                         "device does not report multiviewGeometryShader");
   CHECK(plan.state.view_layers[1] == 1u);
   plan = run(2, locations, VFLAG_NONE, false, true, caps);
   check_per_view(&plan, "hull and domain stages are present and the "
                         "physical device does not report "
                         "multiviewTessellationShader");
   caps.multiview_geometry_shader = true;
   caps.multiview_tessellation_shader = true;
   plan = run(2, locations, VFLAG_NONE, true, true, caps);
   check_state(&plan, 0x3u, 0x4u, 0x0u, false);
   CHECK(!plan.state.per_view);
   caps = default_caps();

   /* 视口表非 0 而视口号写不出（shaderOutputViewportIndex 或 multiViewport 为
    * 假）：E_NOTIMPL；视口表为 0 时这两项都没有要求（a 例即如此）。 */
   caps = default_caps();
   caps.shader_output_viewport_index = false;
   locations[0] = loc(0, 1);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_NOTIMPL);
   CHECK(strcmp(plan.reject.field, "ViewportArrayIndex") == 0);
   CHECK(plan.reject.value == 0x00000100u);
   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == S_OK);
   caps = default_caps();
   caps.multi_viewport = false;
   locations[0] = loc(0, 1);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_NOTIMPL);

   /* 逐视图展开同样要视口号写得出：视口表非 0 而 multiViewport 为假时 E_NOTIMPL。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == E_NOTIMPL);
   CHECK(strcmp(plan.reject.field, "ViewportArrayIndex") == 0);

   /* 能力的上限小于 8 时按它判：报 4 的设备上第 4 层以上逐视图展开。 */
   caps = default_caps();
   caps.max_multiview_view_count = 4;
   locations[0] = loc(0, 4);
   plan = run(1, locations, VFLAG_NONE, false, false, caps);
   check_per_view(&plan, "a render target array index is not below "
                         "min(maxMultiviewViewCount, 8)");
   CHECK(plan.state.view_layers[0] == 4u);
}

/* 逐视图展开：实例掩码 0b101、视图数 3 录两次，号 1 的取值（SV_ViewID）依次 0、2，
 * 层号与视口表逐视图取自管线状态；不带掩码标志时全部视图；多视图路径的参数与换算保持不变。 */
static void
case_per_view(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[4];
   struct d3d12_vinst_variant params;
   struct d3d12_vinst_plan plan;
   uint32_t views;
   unsigned draws = 0;
   unsigned v;

   /* 三个视图带几何段（逐视图展开）：视图 0 到层 2、视图 1 到层 0、视图 2 到层 5，
    * 视口号 0、1、2，带掩码标志。 */
   locations[0] = loc(0, 2);
   locations[1] = loc(1, 0);
   locations[2] = loc(2, 5);
   plan = run(3, locations, VFLAG_MASK_ENABLE, true, false, caps);
   CHECK(plan.hr == S_OK && plan.state.per_view && plan.state.mask_enabled);
   CHECK(plan.state.view_id_to_viewport == 0x00020100u);
   /* 三个视图各一份，层号非 0 的视图 0、2 各多一份层号 0 的：下标 3 是视图 0、
    * 下标 4 是视图 2。 */
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 5u);
   CHECK(d3d12_vinst_view_variant(&plan.state, 0, false) == 0u);
   CHECK(d3d12_vinst_view_variant(&plan.state, 0, true) == 3u);
   CHECK(d3d12_vinst_view_variant(&plan.state, 1, true) == 1u);
   CHECK(d3d12_vinst_view_variant(&plan.state, 2, false) == 2u);
   CHECK(d3d12_vinst_view_variant(&plan.state, 2, true) == 4u);
   d3d12_vinst_variant_params(&plan.state, 3, &params);
   CHECK(params.view_mask == 0 && params.view_index_to_view_id == 0u);
   CHECK(params.layer == 0 && params.view_id_to_viewport == 0x00020100u);
   d3d12_vinst_variant_params(&plan.state, 4, &params);
   CHECK(params.view_index_to_view_id == 2u && params.layer == 0);
   CHECK(params.viewport_output);
   /* 表外的下标不出参数（全 0）。 */
   d3d12_vinst_variant_params(&plan.state, 5, &params);
   CHECK(params.view_index_to_view_id == 0u && params.layer == 0);

   views = d3d12_vinst_loop_views(&plan.state, 0x5u);
   CHECK(views == 0x5u);
   for (v = 0; v < 3; v++) {
      if ((views & (1u << v)) == 0)
         continue;
      d3d12_vinst_variant_params(&plan.state, v, &params);
      CHECK(params.view_mask == 0);
      CHECK(params.view_index_to_view_id == (draws == 0 ? 0u : 2u));
      CHECK(params.layer == (draws == 0 ? 2u : 5u));
      CHECK(params.view_id_to_viewport == 0x00020100u);
      CHECK(params.viewport_output);
      /* 单视图渲染里 ViewIndex 恒为 0，翻译库取第 0 层的两位：就是视图号；
       * 视口号按视图号取视口表的八位。 */
      CHECK((params.view_index_to_view_id & 0x3u) == v);
      CHECK(((params.view_id_to_viewport >> (v * 8u)) & 0xffu) == v);
      draws++;
   }
   CHECK(draws == 2);

   /* ViewInstanceCount 以外的位不计入；掩码 0 一个视图都不选。 */
   CHECK(d3d12_vinst_loop_views(&plan.state, 0xfffffff8u) == 0u);
   CHECK(d3d12_vinst_loop_views(&plan.state, 0x0u) == 0u);
   CHECK(d3d12_vinst_loop_views(&plan.state, 0xffffffffu) == 0x7u);

   /* 不带掩码标志：全部视图，不读实例掩码。 */
   plan = run(3, locations, VFLAG_NONE, true, false, caps);
   CHECK(d3d12_vinst_loop_views(&plan.state, 0x0u) == 0x7u);

   /* 多视图路径（c 例带掩码标志）：第 4 份的视图掩码是压紧值 5 展开的 0x11，两张
    * 表取整份，不写层号；不带掩码标志时视图掩码就是层掩码。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(1, 2);
   locations[2] = loc(2, 4);
   locations[3] = loc(3, 6);
   plan = run(4, locations, VFLAG_MASK_ENABLE, false, false, caps);
   d3d12_vinst_variant_params(&plan.state, 4, &params);
   CHECK(params.view_mask == 0x11u);
   CHECK(params.view_index_to_view_id == 0x3210u);
   CHECK(params.view_id_to_viewport == 0x03020100u);
   CHECK(params.layer == 0);
   plan = run(4, locations, VFLAG_NONE, false, false, caps);
   d3d12_vinst_variant_params(&plan.state, 0, &params);
   CHECK(params.view_mask == 0x55u);
}

/* 探针 -x12 新三项交给驱动的位置（建管线状态的输入原样）：vinst_gs（带几何段）与
 * vinst_tess（带外壳与域段）是 (视口 0, 层 0)、(视口 0, 层 1)，vinst_samelayer 是
 * (视口 0, 层 0)、(视口 1, 层 0)。 */
static void
case_probe_inputs(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[2];
   struct d3d12_vinst_plan plan;

   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, true, false, caps);
   CHECK(plan.hr == S_OK && plan.state.per_view);
   CHECK(plan.state.view_layers[0] == 0 && plan.state.view_layers[1] == 1);
   CHECK(plan.state.view_id_to_viewport == 0 && !plan.state.viewport_output);
   plan = run(2, locations, VFLAG_NONE, false, true, caps);
   CHECK(plan.hr == S_OK && plan.state.per_view);
   /* 两个视图各一份，层号 1 的视图 1 多一份层号 0 的（下标 2）。 */
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 3u);
   CHECK(d3d12_vinst_view_variant(&plan.state, 1, true) == 2u);

   locations[0] = loc(0, 0);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == S_OK && plan.state.per_view);
   CHECK(plan.state.view_id_to_viewport == 0x00000100u);
   CHECK(plan.state.viewport_output);
}

/* 变体：份数、每个变体的视图掩码与下标互为反函数。 */
static void
case_variants(void)
{
   unsigned variant;

   CHECK(d3d12_vinst_variant_count(0x3u) == 3u);
   CHECK(d3d12_vinst_variant_count(0x55u) == 15u);
   CHECK(d3d12_vinst_variant_count(0x8u) == 1u);
   CHECK(d3d12_vinst_variant_count(0x0u) == 0u);

   /* 层掩码 0x3：三个变体的掩码依次是 0x1、0x2、0x3。 */
   CHECK(d3d12_vinst_variant_mask(0x3u, 0) == 0x1u);
   CHECK(d3d12_vinst_variant_mask(0x3u, 1) == 0x2u);
   CHECK(d3d12_vinst_variant_mask(0x3u, 2) == 0x3u);

   /* 层掩码 0x55：压紧值 1、2、3 展开到层 0、2、4、6 的位上。 */
   CHECK(d3d12_vinst_variant_mask(0x55u, 0) == 0x01u);
   CHECK(d3d12_vinst_variant_mask(0x55u, 1) == 0x04u);
   CHECK(d3d12_vinst_variant_mask(0x55u, 2) == 0x05u);
   CHECK(d3d12_vinst_variant_mask(0x55u, 13) == 0x54u);
   CHECK(d3d12_vinst_variant_mask(0x55u, 14) == 0x55u);

   /* 层掩码 0x8：只有一个变体，掩码就是层掩码。 */
   CHECK(d3d12_vinst_variant_mask(0x8u, 0) == 0x8u);

   /* 互为反函数：下标 → 掩码 → 下标，两个层掩码各走一遍。 */
   for (variant = 0; variant < d3d12_vinst_variant_count(0x55u); variant++) {
      const uint32_t mask = d3d12_vinst_variant_mask(0x55u, variant);

      CHECK(mask != 0 && (mask & ~0x55u) == 0);
      CHECK(d3d12_vinst_variant_index(0x55u, mask) == variant);
   }
   for (variant = 0; variant < d3d12_vinst_variant_count(0x3u); variant++) {
      const uint32_t mask = d3d12_vinst_variant_mask(0x3u, variant);

      CHECK(d3d12_vinst_variant_index(0x3u, mask) == variant);
   }

   /* calc-out 第二节的四个下标。 */
   CHECK(d3d12_vinst_variant_index(0x55u, 0x11u) == 4u);
   CHECK(d3d12_vinst_variant_index(0x55u, 0x55u) == 14u);
   CHECK(d3d12_vinst_variant_index(0x55u, 0x40u) == 7u);
   CHECK(d3d12_vinst_variant_index(0x55u, 0x0u) == 0u);
}

/* calc-out 第二节的六行：实例掩码到有效层掩码与变体下标。 */
static void
case_effective_mask(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[4];
   struct d3d12_vinst_state c_state;
   struct d3d12_vinst_state b_state;
   struct d3d12_vinst_plan plan;

   /* c 例的四个视图到层 0、2、4、6，带掩码标志。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(1, 2);
   locations[2] = loc(2, 4);
   locations[3] = loc(3, 6);
   plan = run(4, locations, VFLAG_MASK_ENABLE, false, false, caps);
   CHECK(plan.hr == S_OK && plan.state.mask_enabled);
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 15u);
   c_state = plan.state;

   /* b 例的两个视图到层 1、0，带掩码标志。 */
   locations[0] = loc(0, 1);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_MASK_ENABLE, false, false, caps);
   CHECK(plan.hr == S_OK && plan.state.mask_enabled);
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 3u);
   b_state = plan.state;

   /* c 的六行：0x5 与 0x8 只看低四位里的视图，0xFFFFFFFF 与低四位同。 */
   CHECK(d3d12_vinst_effective_mask(&c_state, 0x5u) == 0x11u);
   CHECK(d3d12_vinst_variant_index(c_state.layer_mask,
                                   d3d12_vinst_effective_mask(&c_state,
                                                              0x5u)) == 4u);
   CHECK(d3d12_vinst_effective_mask(&c_state, 0x0u) == 0x0u);
   CHECK(d3d12_vinst_effective_mask(&c_state, 0xffffffffu) == 0x55u);
   CHECK(d3d12_vinst_variant_index(c_state.layer_mask,
                                   d3d12_vinst_effective_mask(&c_state,
                                                              0xffffffffu)) == 14u);
   CHECK(d3d12_vinst_effective_mask(&c_state, 0x8u) == 0x40u);
   CHECK(d3d12_vinst_variant_index(c_state.layer_mask,
                                   d3d12_vinst_effective_mask(&c_state,
                                                              0x8u)) == 7u);

   /* b 的两行：视图 1 到层 0，视图 0 到层 1。 */
   CHECK(d3d12_vinst_effective_mask(&b_state, 0x2u) == 0x1u);
   CHECK(d3d12_vinst_variant_index(b_state.layer_mask,
                                   d3d12_vinst_effective_mask(&b_state,
                                                              0x2u)) == 0u);
   CHECK(d3d12_vinst_effective_mask(&b_state, 0x3u) == 0x3u);
   CHECK(d3d12_vinst_variant_index(b_state.layer_mask,
                                   d3d12_vinst_effective_mask(&b_state,
                                                              0x3u)) == 2u);

   /* 不带掩码标志：有效掩码不读实例掩码，恒为层掩码；实际只编 1 份。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(plan.hr == S_OK);
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 1u);
   CHECK(d3d12_vinst_effective_mask(&plan.state, 0x0u) == 0x3u);
   CHECK(d3d12_vinst_effective_mask(&plan.state, 0xffffffffu) == 0x3u);
}

/* 标志：0x1 以外的位只记进 unknown_flags，不算错。 */
static void
case_flags(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[2];
   struct d3d12_vinst_plan plan;

   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);

   plan = run(2, locations, VFLAG_MASK_ENABLE, false, false, caps);
   CHECK(plan.hr == S_OK && plan.state.mask_enabled);
   CHECK(plan.unknown_flags == 0);

   plan = run(2, locations, 0x20u, false, false, caps);
   CHECK(plan.hr == S_OK && !plan.state.mask_enabled);
   CHECK(plan.unknown_flags == 0x20u);

   plan = run(2, locations, 0x10u, false, false, caps);
   CHECK(plan.hr == S_OK);
   CHECK(plan.unknown_flags == 0x10u);

   plan = run(2, locations, 0xffffffffu, false, false, caps);
   CHECK(plan.hr == S_OK && plan.state.mask_enabled);
   CHECK(plan.unknown_flags == 0xfffffffeu);
   CHECK(plan.state.flags == 0xffffffffu);
}

/* 视图号表按层号取的视图编号：a 与 b 各一遍（层 0、1 上的两项）。 */
static void
case_view_at_layer(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[2];
   struct d3d12_vinst_plan plan;

   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(d3d12_vinst_view_at_layer(&plan.state, 0) == 0u);
   CHECK(d3d12_vinst_view_at_layer(&plan.state, 1) == 1u);

   /* b：视图 0 到层 1、视图 1 到层 0。 */
   locations[0] = loc(0, 1);
   locations[1] = loc(1, 0);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   CHECK(d3d12_vinst_view_at_layer(&plan.state, 0) == 1u);
   CHECK(d3d12_vinst_view_at_layer(&plan.state, 1) == 0u);
}

/* 开发板实测（RK3588，探针 -x12 第一个适配器；第二个适配器的取值相同）：两项的位置表
 * 与标志按探针交给驱动的原样输入。期望是开发板同一次运行的驱动日志里两条管线状态的
 * 建成行：
 *   vinst views=2 mask=0x3 id=0x4 vp=0x00000000 vp-out=0 variants=1
 *   vinst views=2 mask=0x3 id=0x4 vp=0x00000100 vp-out=1 variants=1
 */
static void
case_board_inputs(void)
{
   const struct d3d12_vinst_caps caps = default_caps();
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[2];
   struct d3d12_vinst_plan plan;

   /* vinst_two、vinst_mask、vinst_query：位置 (视口 0, 层 0) 与 (视口 0, 层 1)，两个
    * 视图都在 0 号视口，视口表为 0。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(0, 1);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   check_state(&plan, 0x3u, 0x4u, 0x0u, false);
   CHECK(plan.state.view_count == 2u);
   CHECK(!plan.state.mask_enabled);
   CHECK(plan.state.variant_count == 3u);
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 1u);

   /* vinst_mask：同一组位置，带 ENABLE_VIEW_INSTANCE_MASKING，按层掩码的全部非空子集
    * 编变体，0x3 是 3 份。 */
   plan = run(2, locations, VFLAG_MASK_ENABLE, false, false, caps);
   check_state(&plan, 0x3u, 0x4u, 0x0u, false);
   CHECK(plan.state.mask_enabled);
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 3u);

   /* vinst_vp：位置 (视口 0, 层 0) 与 (视口 1, 层 1)。视图 0 在层 0，视图 1 在层 1，
    * 视口号 0、1 按视图次序写进视口表：第 1 个视图的视口号是 1。 */
   locations[0] = loc(0, 0);
   locations[1] = loc(1, 1);
   plan = run(2, locations, VFLAG_NONE, false, false, caps);
   check_state(&plan, 0x3u, 0x4u, 0x00000100u, true);
   CHECK(plan.state.view_count == 2u);
   CHECK(!plan.state.mask_enabled);
   CHECK(plan.state.variant_count == 3u);
   CHECK(d3d12_vinst_compiled_variants(&plan.state) == 1u);
   CHECK(((plan.state.view_id_to_viewport >> (1u * 8u)) & 0xffu) == 1u);
}

int
main(void)
{
   case_plans();
   case_rejects();
   case_variants();
   case_effective_mask();
   case_flags();
   case_view_at_layer();
   case_board_inputs();
   case_per_view();
   case_probe_inputs();

   printf("d3d12_vinst_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
