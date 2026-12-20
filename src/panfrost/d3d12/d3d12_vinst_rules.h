/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视图实例化的规则头（header-only 纯函数，模块文档
 * rk3588gpu-win/docs/d3d12/cmd-12x/view-instancing/）。
 *
 * 建图形管线状态时把 D3D12DDI_VIEW_INSTANCING_DESC
 * [SDK: um/d3d12umddi.h] 换成一份计划：层掩码、视图号表、视口表、
 * 要不要写视口号、带不带实例掩码、带掩码时的变体份数与第一条错误。绘制一侧
 * （SetViewInstanceMask）用同一份计划算有效层掩码与变体下标。全部是 static
 * inline：不分配内存、不写日志、不加锁、不读模块状态、不依赖设备；第一条错误
 * 记进计划的 reject，日志由调用方按它写（tasks/process.md 第 4 节"拒绝要写
 * 原因"）。
 *
 * 做法照 vkd3d-proton 用 Vulkan 的多视图通道
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/state.c:5350-5413]：视图就是数组层，
 * 编译、通道与图形状态三处的视图掩码必须相同（PanVK 在编译时按通道状态的视图
 * 掩码降低多视图）。层掩码与两张表的位布局如下：
 *   - 层掩码 M 是各视图的 RenderTargetArrayIndex 的 1 << RenderTargetArrayIndex 之或；
 *   - 视图号表把第 i 个视图的编号写在 RenderTargetArrayIndex × 2 起的两位：
 *     翻译库按 Vulkan 给的层号反查 D3D12 的 SV_ViewID
 *     [参考: <M>/subprojects/dxil-spirv/opcodes/dxil/dxil_geometry.cpp:430-470]；
 *   - 视口表把第 i 个视图的 ViewportArrayIndex 写在 8 × i 起的八位：翻译库按
 *     视图号取这一段，得 ViewportIndex 输出
 *     [参考: <M>/subprojects/dxil-spirv/opcodes/dxil/dxil_geometry.cpp:311-345]。
 * 两个表都走特化常量（号 1 与号 2，见 d3d12_device.h）；视口表为 0 时不设号 2，
 * 翻译库于是不写 ViewportIndex 输出。
 *
 * 判定次序（只看第一条错误）：
 *   1. 个数为 0：不启用视图实例化，计划成功、其余字段为 0（规范：个数 0 等同
 *      1，单视图路径 [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:
 *      110-121]）；
 *   2. 个数大于 4（D3D12_MAX_VIEW_INSTANCE_COUNT）：E_INVALIDARG
 *      [SDK: um/d3d12.h]；
 *   3. 位置数组为空：E_INVALIDARG；
 *   4. 内部设备没有启用 multiview：E_NOTIMPL（两条路径的着色器都读 ViewIndex，
 *      SPIR-V 的 MultiView 能力要这项特性）；
 *   5. 选路径：有几何段而物理设备不报 multiviewGeometryShader、有外壳与域段而不报
 *      multiviewTessellationShader、某个视图的 RenderTargetArrayIndex 不小于
 *      min(maxMultiviewViewCount, 8)、或与前面的视图重复，这条管线走逐视图展开
 *      （per_view，见下），不算错；否则走 Vulkan 多视图。PanVK 在 v10 上两项多视图
 *      特性都报假；同一层号用两次 Vulkan 的多视图表达不了；PanVK 报的
 *      maxMultiviewViewCount 是 8；
 *   6. 逐视图展开、没有几何段（层号由顶点段或域段写）、某个视图的层号非 0 而内部
 *      设备不报 shaderOutputLayer：E_NOTIMPL；
 *   7. 视口表非 0 而内部设备不报 shaderOutputViewportIndex 或没有启用
 *      multiViewport：E_NOTIMPL；
 *   8. Flags 里 0x1（ENABLE_VIEW_INSTANCE_MASKING）以外的位记进 unknown_flags，
 *      不算错：调用方写一行后仍然建（更高版本可能加位）。
 * 层号本身没有上限：规范的位置是 UINT，越界的数组下标落到 0 号
 * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:133-139]，越界与否要到绘制时
 * 按渲染通道的层数才能定（逐视图展开的落 0 号见下）。
 *
 * 多视图路径的变体：带实例掩码标志时按层掩码的全部非空子集各编一份着色器，子集 E
 * 的变体下标是把 E 按层掩码的位压紧所得的数减 1（下标 0 对应压紧值 1，因此总份数
 * 是 2^位数 - 1，最多 15）。不带掩码标志时只编一份、视图掩码就是层掩码。
 *
 * 多视图路径的有效层掩码：不带掩码标志时是层掩码本身；带时取命令列表实例掩码（只看
 * 低 ViewInstanceCount 位）选中的视图的层位之或，为 0 表示这次绘制一个视图都不选、
 * 跳过。
 *
 * 逐视图展开（规范层级 1 的"draw level looping"
 * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:487]）：每个视图编一份单视图
 * 的着色器（变体下标就是视图号，不开 Vulkan 多视图），绘制时对选中的每个视图依次
 * 绑这一份、录一次绘制。这一份的号 1 特化常量是视图号本身（单视图渲染里 ViewIndex
 * 恒为 0，翻译库取第 0 层的两位，得到的就是视图号），号 2 是整张视口表，最后一个
 * 光栅化前的阶段写这个视图的层号（layer 非 0 时）。层掩码与视图号表这时不用、为
 * 0。选中的视图：不带掩码标志时全部视图，带时取实例掩码的低 ViewInstanceCount 位。
 *
 * 逐视图展开的层号越界：层号编译进着色器，渲染通道的层数到绘制时才知道。层号非 0
 * 的视图因此另编一份层号 0 的着色器（视图号与视口表相同，不写 Layer），绘制时层号
 * 不小于通道层数的视图绑这一份，画进 0 号层。变体下标：0～ViewInstanceCount-1 是
 * 各视图按自己层号的一份（下标就是视图号），其后按视图号由小到大排层号非 0 的视图
 * 的层号 0 一份（d3d12_vinst_view_variant）。层号为 0 的视图不另编。
 *
 * 依赖：D3D12 的 DDI 头经 d3d12_adapter.h 一并引入。不含 PanVK 与 Vulkan 的头，
 * x64 档在电脑上单测。
 *
 * 文档：D12-X12-VINST
 */

#ifndef D3D12_VINST_RULES_H
#define D3D12_VINST_RULES_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 视图个数上限：D3D12_MAX_VIEW_INSTANCE_COUNT，与
 * D3D12DDI_VIEW_INSTANCING_DESC 的个数上限相同 [SDK: um/d3d12.h]。 */
#define D3D12_VINST_MAX_VIEWS 4u

/* 图层的上限：取 min(maxMultiviewViewCount, 8)。两位一格的视图号表能表 16 层，
 * 但 PanVK 报的 maxMultiviewViewCount 是 8，更深的层号 Vulkan 多视图用不上。 */
#define D3D12_VINST_MAX_LAYERS 8u

/* 带掩码标志时最多的变体份数：层掩码最多 4 位，非空子集最多 15 个。 */
#define D3D12_VINST_MAX_VARIANTS 15u

/* 认识的标志位：ENABLE_VIEW_INSTANCE_MASKING [SDK: um/d3d12umddi.h]。 */
#define D3D12_VINST_FLAG_MASK_ENABLE 0x1u
#define D3D12_VINST_FLAGS_KNOWN D3D12_VINST_FLAG_MASK_ENABLE

/* 两个表的位布局：视图号表每层两位（编号 0～3），视口表每视图八位。 */
#define D3D12_VINST_ID_BITS 2u
#define D3D12_VINST_ID_FIELD_MASK ((1u << D3D12_VINST_ID_BITS) - 1u)
#define D3D12_VINST_VIEWPORT_BITS 8u
#define D3D12_VINST_VIEWPORT_FIELD_MASK ((1u << D3D12_VINST_VIEWPORT_BITS) - 1u)

/* 视口表为 0 表示所有视图的 ViewportArrayIndex 都是 0：这时不设号 2 的特化
 * 常量，翻译库不写 ViewportIndex 输出（见文件头）。 */

/* 内部设备的多视图能力与应用侧的两段存在标志：规则头的输入里与设备有关的部分。
 * 取自后端表的 gfx_caps（struct d3d12_gfx_caps 的多视图四项与非多视图两项，
 * d3d12_gfx_caps.h）。 */
struct d3d12_vinst_caps {
   bool multiview;                    /* 内部设备启用了 multiview */
   uint32_t max_multiview_view_count; /* 物理设备的 maxMultiviewViewCount */
   bool multiview_geometry_shader;    /* 物理设备报 multiviewGeometryShader */
   bool multiview_tessellation_shader;/* 物理设备报 multiviewTessellationShader */
   bool shader_output_viewport_index; /* 内部设备能写 ViewportIndex */
   bool multi_viewport;               /* 内部设备启用了 multiViewport */
   bool shader_output_layer;          /* 顶点与域段能写 Layer */
};

/* 一次建管线状态的输入：DDI 描述的三项（个数、位置数组、标志）与两段存在标志、
 * 内部设备的能力。 */
struct d3d12_vinst_request {
   uint32_t view_instance_count;
   const D3D12DDI_VIEW_INSTANCE_LOCATION *locations;
   uint32_t flags; /* D3D12DDI_VIEW_INSTANCING_FLAGS 的原值 */
   bool has_geometry;
   bool has_tessellation;
   struct d3d12_vinst_caps caps;
};

/* 第一条错误：原因短语（英文，调用方直接写进日志行）、出错的字段名（DDI 的写法
 * 或能力名）与取值。位置数组的项出错时 index 是视图下标，其余错误 index 为 0。 */
struct d3d12_vinst_reject {
   const char *why;
   const char *field;
   uint32_t index;
   uint32_t value;
};

/* 视图实例化的摘要：建对象时存进对象（d3d12_pipeline_gfx_info 的
 * view_instancing），绘制一侧按它算有效层掩码与变体下标。view_count 为 0 表示
 * 这条管线不做视图实例化，此时其余字段全为 0。多视图路径的 variant_count 是层
 * 掩码的非空子集个数（2^位数 - 1），逐视图展开时是视图个数；实际编出的份数见
 * d3d12_vinst_compiled_variants。view_layers 是各视图的 RenderTargetArrayIndex
 * 原值（两条路径都填，逐视图展开按它写层号）。 */
struct d3d12_vinst_state {
   uint32_t view_count;
   uint32_t flags; /* D3D12DDI_VIEW_INSTANCING_FLAGS 的原值 */
   uint32_t layer_mask;
   uint32_t view_index_to_view_id;
   uint32_t view_id_to_viewport;
   bool mask_enabled;
   bool viewport_output;
   bool per_view;
   unsigned variant_count;
   uint32_t view_layers[D3D12_VINST_MAX_VIEWS];
};

/* 一次建管线状态的计划：摘要、未知标志位、走逐视图展开的原因（英文短语，调用方
 * 写进建成行；多视图路径为空）与第一条错误。hr 为 S_OK 时其余字段有效（不启用时
 * 摘要的 view_count 为 0）；失败时 reject 有效。 */
struct d3d12_vinst_plan {
   struct d3d12_vinst_state state;
   uint32_t unknown_flags;
   const char *per_view_why;
   struct d3d12_vinst_reject reject;
   HRESULT hr;
};

/* 编一份着色器用的参数（d3d12_vinst_variant_params 按变体下标出）：编译与渲染
 * 通道的视图掩码（逐视图展开时 0）、两个特化常量的取值、要不要写视口号，以及
 * 逐视图展开时最后一个光栅化前的阶段要写的层号（0 表示不写）。 */
struct d3d12_vinst_variant {
   uint32_t view_mask;
   uint32_t view_index_to_view_id;
   uint32_t view_id_to_viewport;
   bool viewport_output;
   uint32_t layer;
};

/* 层掩码的非空子集个数：2^位数 - 1，最多 D3D12_VINST_MAX_VARIANTS。 */
static inline unsigned
d3d12_vinst_variant_count(uint32_t layer_mask)
{
   unsigned bits = 0;
   uint32_t rest = layer_mask;

   while (rest != 0) {
      bits += rest & 1u;
      rest >>= 1;
   }
   return (1u << bits) - 1u;
}

/* 一个变体的视图掩码：把压紧值 variant + 1 展开到层掩码的位上（下标 0 对应
 * 压紧值 1，即层掩码的最低位）。层次序取位序由低到高，与
 * d3d12_vinst_variant_index 的压紧次序相同。 */
static inline uint32_t
d3d12_vinst_variant_mask(uint32_t layer_mask, unsigned variant)
{
   const uint32_t packed = (uint32_t)variant + 1u;
   uint32_t mask = 0;
   unsigned bit = 0;
   unsigned layer;

   for (layer = 0; layer < 32u; layer++) {
      if ((layer_mask & (1u << layer)) == 0)
         continue;
      if (((packed >> bit) & 1u) != 0)
         mask |= 1u << layer;
      bit++;
   }
   return mask;
}

/* 层掩码的一个子集在变体表里的下标：把子集 mask 按层掩码的位压紧所得的数减 1。
 * mask 为 0 时没有变体（这次绘制跳过），返回 0 并不可用：调用方先判 0。 */
static inline unsigned
d3d12_vinst_variant_index(uint32_t layer_mask, uint32_t mask)
{
   uint32_t packed = 0;
   unsigned bit = 0;
   unsigned layer;

   for (layer = 0; layer < 32u; layer++) {
      if ((layer_mask & (1u << layer)) == 0)
         continue;
      if ((mask & (1u << layer)) != 0)
         packed |= 1u << bit;
      bit++;
   }
   return packed != 0 ? packed - 1u : 0u;
}

/* 一个视图占的层号：视图号表按层号存视图编号，反过来按层号取回编号。
 * 调用方先确认 layer 是层掩码的一位。 */
static inline unsigned
d3d12_vinst_view_at_layer(const struct d3d12_vinst_state *state, unsigned layer)
{
   return (unsigned)((state->view_index_to_view_id >>
                      (layer * D3D12_VINST_ID_BITS)) &
                     D3D12_VINST_ID_FIELD_MASK);
}

/* 有效层掩码：不带掩码标志时是层掩码本身；带时取实例掩码（低 ViewInstanceCount
 * 位）选中的视图的层位之或。0 表示这次绘制一个视图都不选。 */
static inline uint32_t
d3d12_vinst_effective_mask(const struct d3d12_vinst_state *state,
                           uint32_t instance_mask)
{
   uint32_t mask = 0;
   unsigned layer;

   if (state == NULL)
      return 0;
   if (!state->mask_enabled)
      return state->layer_mask;
   for (layer = 0; layer < 32u; layer++) {
      unsigned view;

      if ((state->layer_mask & (1u << layer)) == 0)
         continue;
      view = d3d12_vinst_view_at_layer(state, layer);
      if (view < state->view_count && (instance_mask & (1u << view)) != 0)
         mask |= 1u << layer;
   }
   return mask;
}

/* 逐视图展开时这次绘制要画的视图：位 i 是视图 i。不带掩码标志时全部视图，带时取
 * 实例掩码的低 ViewInstanceCount 位。0 表示一个视图都不选、跳过。 */
static inline uint32_t
d3d12_vinst_loop_views(const struct d3d12_vinst_state *state,
                       uint32_t instance_mask)
{
   uint32_t all;

   if (state == NULL || state->view_count == 0 ||
       state->view_count > D3D12_VINST_MAX_VIEWS)
      return 0;
   all = (1u << state->view_count) - 1u;
   return state->mask_enabled ? (instance_mask & all) : all;
}

/* 逐视图展开里层号非 0 的视图个数：这些视图各多编一份层号 0 的着色器。 */
static inline unsigned
d3d12_vinst_zero_layer_views(const struct d3d12_vinst_state *state)
{
   unsigned n = 0;
   unsigned v;

   for (v = 0; v < state->view_count && v < D3D12_VINST_MAX_VIEWS; v++)
      n += state->view_layers[v] != 0 ? 1u : 0u;
   return n;
}

/* 实际编出的份数：逐视图展开时每个视图一份，层号非 0 的视图再加一份层号 0 的
 * （最多 2 × 4 = 8 份，不超过 D3D12_VINST_MAX_VARIANTS）；多视图路径带掩码标志时
 * 是层掩码的非空子集个数，否则 1（视图掩码就是层掩码）。不启用视图实例化的管线
 * 同样只有第 0 份。 */
static inline unsigned
d3d12_vinst_compiled_variants(const struct d3d12_vinst_state *state)
{
   if (state == NULL || state->view_count == 0)
      return 1u;
   if (state->per_view)
      return state->view_count + d3d12_vinst_zero_layer_views(state);
   if (!state->mask_enabled)
      return 1u;
   return state->variant_count;
}

/* 逐视图展开时视图 view 要绑的变体下标。layer_out_of_range 为真表示这个视图的
 * 层号不小于渲染通道的层数：层号非 0 时取它的层号 0 一份（下标排在全部视图之后，
 * 按视图号由小到大），层号为 0 时本来就画 0 号层、取自己那一份。调用方保证
 * view < view_count。 */
static inline unsigned
d3d12_vinst_view_variant(const struct d3d12_vinst_state *state, unsigned view,
                         bool layer_out_of_range)
{
   unsigned index = state->view_count;
   unsigned v;

   if (!layer_out_of_range || state->view_layers[view] == 0)
      return view;
   for (v = 0; v < view; v++)
      index += state->view_layers[v] != 0 ? 1u : 0u;
   return index;
}

/* 第 variant 份着色器的编译参数（两条路径的换算只在这里）。多视图路径：视图掩码
 * 不带掩码标志时是层掩码、带时是层掩码的第 variant 个非空子集，两张表取整份，不写
 * 层号。逐视图展开：视图掩码 0，号 1 是视图号 variant 本身（单视图渲染里 ViewIndex
 * 恒为 0，翻译库取第 0 层的两位），视口表取整份；下标小于视图个数时层号取这个
 * 视图的 RenderTargetArrayIndex，其后的各份是层号非 0 的视图的层号 0 一份（见
 * d3d12_vinst_view_variant 的排法）。 */
static inline void
d3d12_vinst_variant_params(const struct d3d12_vinst_state *state,
                           unsigned variant, struct d3d12_vinst_variant *out)
{
   memset(out, 0, sizeof(*out));
   if (state == NULL || state->view_count == 0)
      return;
   out->view_id_to_viewport = state->view_id_to_viewport;
   out->viewport_output = state->viewport_output;
   if (state->per_view) {
      unsigned rest;
      unsigned v;

      if (state->view_count > D3D12_VINST_MAX_VIEWS)
         return;
      if (variant < state->view_count) {
         out->view_index_to_view_id = (uint32_t)variant;
         out->layer = state->view_layers[variant];
         return;
      }
      /* 层号 0 的一份：第 rest 个层号非 0 的视图，layer 保持 0。 */
      rest = variant - state->view_count;
      for (v = 0; v < state->view_count; v++) {
         if (state->view_layers[v] != 0 && rest-- == 0) {
            out->view_index_to_view_id = (uint32_t)v;
            return;
         }
      }
      return;
   }
   out->view_mask = state->mask_enabled
                       ? d3d12_vinst_variant_mask(state->layer_mask, variant)
                       : state->layer_mask;
   out->view_index_to_view_id = state->view_index_to_view_id;
}

/* 出第一条错误：填 reject 与 hr，交回 hr 供调用方直接返回。 */
static inline HRESULT
d3d12_vinst_plan_reject(struct d3d12_vinst_plan *plan, HRESULT hr, const char *why,
                   const char *field, unsigned index, uint32_t value)
{
   plan->reject.why = why;
   plan->reject.field = field;
   plan->reject.index = index;
   plan->reject.value = value;
   plan->hr = hr;
   return hr;
}

/* 按文件头的判定次序出一份计划。plan 不可为空（本头不分配内存）。个数为 0 时
 * 视为不启用，返回 S_OK 且摘要的 view_count 为 0。 */
static inline HRESULT
d3d12_vinst_plan_make(const struct d3d12_vinst_request *request,
                      struct d3d12_vinst_plan *plan)
{
   struct d3d12_vinst_state *state;
   uint32_t layer_mask = 0;
   uint32_t view_ids = 0;
   uint32_t viewports = 0;
   uint32_t layer_limit;
   unsigned count;
   unsigned i;

   memset(plan, 0, sizeof(*plan));
   if (request == NULL) {
      plan->hr = E_INVALIDARG;
      return d3d12_vinst_plan_reject(plan, E_INVALIDARG,
                                     "the request is NULL", "pRequest", 0, 0);
   }
   state = &plan->state;
   count = request->view_instance_count;
   if (count == 0) {
      /* 不启用：摘要全 0（含 Flags），调用方存进对象的摘要因此也是全 0。 */
      plan->hr = S_OK;
      return S_OK;
   }
   state->flags = request->flags;
   if (count > D3D12_VINST_MAX_VIEWS)
      return d3d12_vinst_plan_reject(plan, E_INVALIDARG,
                                     "the view instance count exceeds "
                                     "D3D12_MAX_VIEW_INSTANCE_COUNT",
                                     "ViewInstanceCount", 0, count);
   if (request->locations == NULL)
      return d3d12_vinst_plan_reject(plan, E_INVALIDARG,
                                     "the location array is NULL while the "
                                     "count is not 0",
                                     "pViewInstanceLocations", 0, count);

   state->view_count = count;
   state->mask_enabled =
      (request->flags & D3D12_VINST_FLAG_MASK_ENABLE) != 0;

   if (!request->caps.multiview)
      return d3d12_vinst_plan_reject(plan, E_NOTIMPL,
                                     "the internal device does not enable "
                                     "multiview",
                                     "multiview", 0, 0);
   /* 选路径：几何、细分两项多视图特性与逐视图的层号；任一条不满足走逐视图展开，
    * 原因取第一条。 */
   if (request->has_geometry && !request->caps.multiview_geometry_shader)
      plan->per_view_why = "a geometry stage is present and the physical "
                           "device does not report multiviewGeometryShader";
   else if (request->has_tessellation &&
            !request->caps.multiview_tessellation_shader)
      plan->per_view_why = "hull and domain stages are present and the "
                           "physical device does not report "
                           "multiviewTessellationShader";

   layer_limit = request->caps.max_multiview_view_count;
   if (layer_limit > D3D12_VINST_MAX_LAYERS)
      layer_limit = D3D12_VINST_MAX_LAYERS;
   for (i = 0; i < count; i++) {
      const uint32_t layer = request->locations[i].RenderTargetArrayIndex;
      const uint32_t viewport = request->locations[i].ViewportArrayIndex;

      state->view_layers[i] = layer;
      if (plan->per_view_why == NULL && layer >= layer_limit)
         plan->per_view_why = "a render target array index is not below "
                              "min(maxMultiviewViewCount, 8)";
      else if (plan->per_view_why == NULL &&
               (layer_mask & (1u << layer)) != 0)
         plan->per_view_why = "the same render target array index is used "
                              "for two views";
      /* 层号小于上限（不大于 8）时才进层掩码与视图号表，移位不越界；走逐视图
       * 展开时这两项最后清零。 */
      if (layer < layer_limit) {
         layer_mask |= 1u << layer;
         view_ids |= (uint32_t)i << (layer * D3D12_VINST_ID_BITS);
      }
      viewports |= (viewport & D3D12_VINST_VIEWPORT_FIELD_MASK) <<
                   (i * D3D12_VINST_VIEWPORT_BITS);
   }
   state->per_view = plan->per_view_why != NULL;
   if (state->per_view) {
      layer_mask = 0;
      view_ids = 0;
      /* 没有几何段时层号由顶点段或域段写，要 shaderOutputLayer；层号 0 不写。 */
      if (!request->has_geometry && !request->caps.shader_output_layer) {
         for (i = 0; i < count; i++) {
            if (state->view_layers[i] != 0)
               return d3d12_vinst_plan_reject(
                  plan, E_NOTIMPL,
                  "the view is drawn per view and its layer is written by "
                  "the vertex or domain stage, but the internal device does "
                  "not report shaderOutputLayer",
                  "RenderTargetArrayIndex", i, state->view_layers[i]);
         }
      }
   }

   if (viewports != 0 && (!request->caps.shader_output_viewport_index ||
                          !request->caps.multi_viewport))
      return d3d12_vinst_plan_reject(plan, E_NOTIMPL,
                                     "the viewport table is not 0 but the "
                                     "internal device cannot write "
                                     "ViewportIndex (shaderOutputViewportIndex "
                                     "or multiViewport is off)",
                                     "ViewportArrayIndex", 0, viewports);

   state->layer_mask = layer_mask;
   state->view_index_to_view_id = view_ids;
   state->view_id_to_viewport = viewports;
   state->viewport_output = viewports != 0;
   state->variant_count = state->per_view
                             ? count
                             : d3d12_vinst_variant_count(layer_mask);
   plan->unknown_flags = request->flags & ~D3D12_VINST_FLAGS_KNOWN;
   plan->hr = S_OK;
   return S_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VINST_RULES_H */
