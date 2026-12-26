/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 绘制与输入装配的纯函数（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/）。
 *
 * 绘制一侧的取值换算与判定收在本头文件（header-only，static inline）：拓扑的
 * 换算与分类、条带切断的判定、索引格式、视口的翻转与钳位、视口与裁剪框的有效
 * 上限（图形能力的 multiViewport 与 maxViewports）、裁剪框的换算、清除
 * 颜色按格式的数值类别换算、清除矩形与该 mip 尺寸的求交、深度模板清除的面。
 * 全部不做系统调用、不读模块状态、不写日志；调用方拿返回的分类、大小与拒绝
 * 标记去写原因（tasks/process.md 第 4 节的写法）。
 *
 * 换算规则：DDI 拓扑 1～6 换 Vulkan 拓扑 0～5，带邻接的四种（10～13）换
 * Vulkan 的四种 *_WITH_ADJACENCY（6～9），补片（33～64）换 Vulkan 的补丁列表
 * （绘制时设补丁控制点数；细分管线，或未细分的补丁送几何段与流输出）；拓扑配管线状态的拓扑类型时，带邻接的线配
 * LINE、带邻接的三角形配 TRIANGLE；条带切断在值非 0、拓扑是线带或三角形带
 * （含两种带邻接的带）、且与索引格式相符时打开图元重启；视口按负高度
 * 翻转（y 取 TopLeftY 加 Height、高度取负），深度范围钳到 [0, 1]；裁剪框的
 * RECT 折成非负的偏移与宽高（负的左上角钳到 0 并缩短宽高，倒置的折 0），刷新
 * 时再钳到视口与渲染区域之内；清除颜色按格式的数值类别交浮点或按每通道位宽
 * 钳位的整数。
 *
 * 依据：拓扑的换算按 vkd3d-proton 的 vk_topology_from_d3d12_topology
 * （libs/vkd3d/state.c），可打开图元重启的拓扑按它的
 * vk_primitive_topology_supports_restart（libs/vkd3d/vkd3d_private.h）；
 * 视口与零宽度按 vkd3d-proton（libs/vkd3d/command.c 的 RSSetViewports），
 * 裁剪框按 vkd3d-proton 的 RSSetScissorRects 与刷新时的钳位
 * （d3d12_command_list_update_dynamic_state），
 * 整数清除值的钳位按 vkd3d-proton（clamp_float_to_uint32 与
 * clamp_float_to_sint32，NaN 与越界都收进范围）。
 *
 * 依赖：D3D12 的 DDI 头经 d3d12_adapter.h 一并引入；前端结构（视口与裁剪框的
 * 交出结构）与索引大小常量在 d3d12_draw_types.h，图形能力在 d3d12_gfx_caps.h，
 * 两者都是纯头，本头不含 d3d12_device.h；格式换算在 d3d12_format.h 加
 * mesa 的 u_format.h。不含 PanVK 与 kmod 的头文件，x64 档在电脑上单测。
 *
 * 文档：D12-DRAW-DRAW
 */

#ifndef D3D12_DRAW_RULES_H
#define D3D12_DRAW_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_draw_types.h"
#include "d3d12_format.h"
#include "d3d12_gfx_caps.h"

#include "util/format/u_format.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 拓扑的换算与分类 ---------------------------------------------------- */

/* DDI 拓扑值的分类。原值照存（d3d12_cmd_draw.h），换算与拒绝在刷新一侧按分类
 * 判：六个基本类与四个带邻接的类各换一个 Vulkan 拓扑；补片（细分管线的绘制）
 * 换补丁列表；未定义是"拓扑未设"；表外的取值按下标读不出有意义的状态。
 *
 * 带邻接的拓扑仍然交给后端：绑了几何段时邻接顶点作几何段的输入（D3D11.3 功能
 * 规范 8.15）；没有几何段时 PanVK 为带邻接的拓扑绑内部直通几何着色器，只画属于
 * 图元的顶点，邻接顶点不出现在画面上。 */
enum d3d12_draw_topology_class {
   D3D12_DRAW_TOPOLOGY_UNDEFINED = 0,           /* 0：未设 */
   D3D12_DRAW_TOPOLOGY_POINT_LIST = 1,          /* 1 */
   D3D12_DRAW_TOPOLOGY_LINE_LIST = 2,           /* 2 */
   D3D12_DRAW_TOPOLOGY_LINE_STRIP = 3,          /* 3 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST = 4,       /* 4 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP = 5,      /* 5 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_FAN = 6,        /* 6 */
   D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ = 7,       /* 10 */
   D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ = 8,      /* 11 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ = 9,   /* 12 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ = 10, /* 13 */
   D3D12_DRAW_TOPOLOGY_PATCH = 11,              /* 33～64：补片 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN = 12, /* 7～9、14～32、65 与以上：表外 */
};

/* 拓扑的分类。topology 是 D3D12DDI_PRIMITIVE_TOPOLOGY 的原值（枚举之外的
 * 7～9、14～32、65 与以上按数比较）。 */
static inline enum d3d12_draw_topology_class
d3d12_draw_topology_class_of(unsigned topology)
{
   switch (topology) {
   case D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED:
      return D3D12_DRAW_TOPOLOGY_UNDEFINED;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_POINTLIST:
      return D3D12_DRAW_TOPOLOGY_POINT_LIST;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST:
      return D3D12_DRAW_TOPOLOGY_LINE_LIST;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP:
      return D3D12_DRAW_TOPOLOGY_LINE_STRIP;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
      return D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
      return D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLEFAN:
      return D3D12_DRAW_TOPOLOGY_TRIANGLE_FAN;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
      return D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
      return D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
      return D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
      return D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ;
   default:
      if (topology >= D3D12DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST &&
          topology <= D3D12DDI_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST)
         return D3D12_DRAW_TOPOLOGY_PATCH;
      return D3D12_DRAW_TOPOLOGY_UNKNOWN;
   }
}

/* 拓扑类是否带邻接（四个 *_ADJ 类）。 */
static inline bool
d3d12_draw_topology_has_adjacency(enum d3d12_draw_topology_class cls)
{
   return cls == D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ ||
          cls == D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ ||
          cls == D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ ||
          cls == D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ;
}

/* Vulkan 拓扑枚举的原值（VkPrimitiveTopology：点 0、线列表 1、线带 2、三角
 * 列表 3、三角带 4、三角扇 5、四种带邻接 6～9、补丁列表 10）。取值与 Vulkan
 * 的相等由 d3d12_draw_panvk.c 的换算核对（拓扑原样交给后端表的
 * cmd_set_topology）。 */
#define D3D12_DRAW_TOPOLOGY_VK_POINT_LIST 0u
#define D3D12_DRAW_TOPOLOGY_VK_LINE_LIST 1u
#define D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP 2u
#define D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST 3u
#define D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP 4u
#define D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_FAN 5u
#define D3D12_DRAW_TOPOLOGY_VK_LINE_LIST_WITH_ADJACENCY 6u
#define D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP_WITH_ADJACENCY 7u
#define D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST_WITH_ADJACENCY 8u
#define D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP_WITH_ADJACENCY 9u
#define D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST 10u

/* 换不出 Vulkan 拓扑时的结果：调用方拒绝，不交给后端。 */
#define D3D12_DRAW_TOPOLOGY_VK_INVALID 0xFFFFFFFFu

/* 拓扑类换 Vulkan 拓扑枚举的原值。六个基本类与四个带邻接的类各回自己的枚举，
 * 补片回补丁列表（每补丁控制点个数由绘制一侧另设）；未定义与表外回
 * D3D12_DRAW_TOPOLOGY_VK_INVALID。绘制一侧以返回 INVALID 作为"本驱动不画这个
 * 拓扑"的唯一判据。 */
static inline unsigned
d3d12_draw_topology_to_vk(enum d3d12_draw_topology_class cls)
{
   switch (cls) {
   case D3D12_DRAW_TOPOLOGY_POINT_LIST:
      return D3D12_DRAW_TOPOLOGY_VK_POINT_LIST;
   case D3D12_DRAW_TOPOLOGY_LINE_LIST:
      return D3D12_DRAW_TOPOLOGY_VK_LINE_LIST;
   case D3D12_DRAW_TOPOLOGY_LINE_STRIP:
      return D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP;
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST:
      return D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST;
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP:
      return D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP;
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_FAN:
      return D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_FAN;
   case D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ:
      return D3D12_DRAW_TOPOLOGY_VK_LINE_LIST_WITH_ADJACENCY;
   case D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ:
      return D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP_WITH_ADJACENCY;
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ:
      return D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST_WITH_ADJACENCY;
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ:
      return D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP_WITH_ADJACENCY;
   case D3D12_DRAW_TOPOLOGY_PATCH:
      return D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST;
   default:
      return D3D12_DRAW_TOPOLOGY_VK_INVALID;
   }
}

/* 拓扑类配管线状态的拓扑类型（D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE）：绘制时核应用
 * 设的拓扑与管线状态声明的类型是否一致。D3D12 的拓扑类型没有单独的邻接类：带
 * 邻接的线列表与线带配 LINE，带邻接的三角形列表与三角形带配 TRIANGLE（与
 * vkd3d-proton 的 vk_topology_from_d3d12_topology_type 同一口径）；补片配
 * PATCH（细分管线）；未定义与表外返回 UNDEFINED，调用方在此之前已经拒绝。 */
static inline unsigned
d3d12_draw_topology_type_of(enum d3d12_draw_topology_class cls)
{
   switch (cls) {
   case D3D12_DRAW_TOPOLOGY_POINT_LIST:
      return D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT;
   case D3D12_DRAW_TOPOLOGY_LINE_LIST:
   case D3D12_DRAW_TOPOLOGY_LINE_STRIP:
   case D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ:
   case D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ:
      return D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE;
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST:
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP:
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_FAN:
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ:
   case D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ:
      return D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   case D3D12_DRAW_TOPOLOGY_PATCH:
      return D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   default:
      return D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   }
}

/* 补丁拓扑（33～64）的每补丁控制点数 1～32，其余拓扑返回 0。 */
static inline unsigned
d3d12_draw_patch_control_points(unsigned topology)
{
   return d3d12_draw_topology_class_of(topology) == D3D12_DRAW_TOPOLOGY_PATCH
             ? topology - 32u
             : 0u;
}

/* 未细分的补丁作几何段输入时，绘制的拓扑与几何段的输入补丁大小相符：
 * geometry_patch_vertices 是管线状态里几何段声明的控制点数（不是补丁输入为 0，
 * 这时恒相符）；非 0 时拓扑须是控制点数相同的补丁拓扑。D3D11.3 功能规范
 * 11.8.1.1：几何着色器每个补丁调用一次，按数组看到补丁的全部控制点，数组大小由
 * 几何着色器声明。拓扑类与管线状态拓扑类型的配对另由 d3d12_draw_topology_type_of
 * 判。 */
static inline bool
d3d12_draw_patch_fits_geometry(unsigned topology,
                               unsigned geometry_patch_vertices)
{
   return geometry_patch_vertices == 0 ||
          d3d12_draw_patch_control_points(topology) == geometry_patch_vertices;
}

/* 拓扑类型在原因行里的名字：point、line、triangle、patch，其余回
 * "undefined"。 */
static inline const char *
d3d12_draw_topology_type_name(unsigned topology_type)
{
   switch (topology_type) {
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT:
      return "point";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE:
      return "line";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
      return "triangle";
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH:
      return "patch";
   default:
      return "undefined";
   }
}

/* ---- 索引格式 ------------------------------------------------------------ */

/* 索引格式的索引大小（位）。只收 R16_UINT 与 R32_UINT 两种（D3D12 的索引缓冲
 * 只有这两种），其余取值（含 UNKNOWN 与表外）返回 0，调用方写原因拒绝。换算成
 * 后端表的 D3D12_DRAW_INDEX_TYPE_UINT16/UINT32 由调用方做（16 对 0、32 对 1）。 */
static inline unsigned
d3d12_draw_index_bits(DXGI_FORMAT format)
{
   if (format == DXGI_FORMAT_R16_UINT)
      return 16;
   if (format == DXGI_FORMAT_R32_UINT)
      return 32;
   return 0;
}

/* ---- 条带切断的判定 ------------------------------------------------------ */

/* 图元重启与"不符"的判定。strip_cut 是管线状态里的
 * D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE 原值（0 禁用、1 是 0xFFFF、2 是
 * 0xFFFFFFFF）；cls 是拓扑的分类；index_bits 是当前索引缓冲的索引大小（16 或
 * 32，0 表示没有索引缓冲）。*restart 回要不要打开图元重启：值非 0、拓扑是线
 * 带或三角形带（含带邻接的线带与三角形带）、且值与索引格式相符（1 配 16 位、
 * 2 配 32 位）时为真，其余为假。四种带照 vkd3d-proton 的
 * vk_primitive_topology_supports_restart；Vulkan 只对列表拓扑另要
 * primitiveTopologyListRestart，两种带邻接的带不要。*mismatch 回"值非 0 但与拓扑或索引格式不符"（含表外的取值），调用方据
 * 它写一次原因；重启照关。参数指针由调用方保证非空。 */
static inline void
d3d12_draw_strip_cut_restart(unsigned strip_cut,
                             enum d3d12_draw_topology_class cls,
                             unsigned index_bits, bool *restart,
                             bool *mismatch)
{
   bool strip = cls == D3D12_DRAW_TOPOLOGY_LINE_STRIP ||
                cls == D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP ||
                cls == D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ ||
                cls == D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ;
   bool known = strip_cut == D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED ||
                strip_cut ==
                   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF ||
                strip_cut ==
                   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF;
   bool matches =
      (strip_cut == D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF &&
       index_bits == 16) ||
      (strip_cut == D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF &&
       index_bits == 32);

   *restart = strip_cut != 0 && strip && matches;
   *mismatch = strip_cut != 0 && (!strip || !matches || !known);
}

/* ---- 视口的翻转与钳位 ---------------------------------------------------- */

/* 一个浮点数钳到 [0, 1]。NaN 按 !(v >= 0) 归 0：Vulkan 的深度范围不接受
 * NaN，与 VKD 的整数钳位同一写法。 */
static inline float
d3d12_draw_clamp_depth(float value)
{
   if (!(value >= 0.0f))
      return 0.0f;
   if (value > 1.0f)
      return 1.0f;
   return value;
}

/* 一个视口的换算。D3D12 与 Vulkan 的归一化坐标 Y 方向相反：y 取 TopLeftY 加
 * Height、高度取负（照 VKD）；宽度小于等于 0 时宽度写 1、高度
 * 写 0（VKD 的写法——Vulkan 拒绝宽 0 的视口，1×0 的视口什么都不画）；深度
 * 范围钳到 [0, 1]。参数指针由调用方保证非空。 */
static inline void
d3d12_draw_viewport_convert(const D3D12DDI_VIEWPORT *in,
                            struct d3d12_draw_viewport *out)
{
   out->x = in->TopLeftX;
   out->y = in->TopLeftY + in->Height;
   if (in->Width <= 0.0f) {
      out->width = 1.0f;
      out->height = 0.0f;
   } else {
      out->width = in->Width;
      out->height = -in->Height;
   }
   out->min_depth = d3d12_draw_clamp_depth(in->MinDepth);
   out->max_depth = d3d12_draw_clamp_depth(in->MaxDepth);
}

/* 视口与裁剪框的有效上限：multiViewport 未启用（或取不到图形能力，caps 为空）
 * 时为 1；启用时取 maxViewports 与 cap（D3D12 的 16 个）中较小的一个。0 不是
 * Vulkan 接受的上限，按 1 处理。 */
static inline uint32_t
d3d12_draw_viewport_limit(const struct d3d12_gfx_caps *caps, uint32_t cap)
{
   uint32_t max;

   if (caps == NULL || !caps->multi_viewport)
      return 1u;
   max = caps->max_viewports;
   if (max == 0u)
      max = 1u;
   return max < cap ? max : cap;
}

/* ---- 裁剪框的换算 -------------------------------------------------------- */

/* 一个裁剪框的换算，照 vkd3d-proton 的 RSSetScissorRects
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:12916-12923]：偏移取
 * max(left, 0) 与 max(top, 0)，宽高取 max(偏移, right) - 偏移与
 * max(偏移, bottom) - 偏移。结果的偏移与宽高都非负：负的左上角钳到 0 并相应
 * 缩短宽高，倒置（右小于左或下小于上）与整个落在负区的矩形宽高为 0。Vulkan
 * 要求裁剪框的偏移不小于 0（VUID-vkCmdSetScissorWithCount-x-03399）。LONG 是
 * 32 位有符号数，非负的右减非负的偏移放得进 uint32_t。参数指针由调用方保证
 * 非空。 */
static inline void
d3d12_draw_scissor_convert(const D3D12DDI_RECT *in,
                           struct d3d12_draw_scissor *out)
{
   long long x = in->left > 0 ? (long long)in->left : 0;
   long long y = in->top > 0 ? (long long)in->top : 0;
   long long right = (long long)in->right > x ? (long long)in->right : x;
   long long bottom = (long long)in->bottom > y ? (long long)in->bottom : y;

   out->x = (uint32_t)x;
   out->y = (uint32_t)y;
   out->width = (uint32_t)(right - x);
   out->height = (uint32_t)(bottom - y);
}

/* 视口的一个浮点边界换成 [0, limit] 内的整数：照 vkd3d-proton 先取
 * max(0, v) 再截成整数；NaN 按 0，超过 limit 的按 limit。 */
static inline uint32_t
d3d12_draw_viewport_edge(float value, uint32_t limit)
{
   if (!(value > 0.0f))
      return 0;
   if (value >= (float)limit)
      return limit;
   return (uint32_t)value;
}

/* 刷新时交给后端的裁剪框：存下的裁剪框再钳到视口与渲染区域之内，照
 * vkd3d-proton 刷新动态状态时的写法
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:8416-8452]：视口按 Y 翻转
 * 后的负高度取上下两边，左上角取裁剪框与视口左上角（不小于 0）的大者，右下
 * 角取视口右下角与渲染区域（area_width × area_height）的小者。与 vkd3d-proton
 * 的一处不同：宽高取裁剪框右下角与上面右下角的小者减去左上角（两个矩形的交），
 * vkd3d-proton 取 min(裁剪框宽高, 右下角 - 左上角)，左上角被视口推后时会把
 * 裁剪框右边界推出原值。结果的偏移加宽高不超过渲染区域，满足
 * VUID-vkCmdSetScissorWithCount-offset-03400；交为空时宽高为 0。参数指针由调
 * 用方保证非空。 */
static inline void
d3d12_draw_scissor_clamp(const struct d3d12_draw_viewport *viewport,
                         const struct d3d12_draw_scissor *scissor,
                         uint32_t area_width, uint32_t area_height,
                         struct d3d12_draw_scissor *out)
{
   float top = viewport->height < 0.0f ? viewport->y + viewport->height
                                       : viewport->y;
   float bottom = viewport->height < 0.0f ? viewport->y
                                          : viewport->y + viewport->height;
   uint64_t left = d3d12_draw_viewport_edge(viewport->x, area_width);
   uint64_t upper = d3d12_draw_viewport_edge(top, area_height);
   uint64_t right =
      d3d12_draw_viewport_edge(viewport->x + viewport->width, area_width);
   uint64_t lower = d3d12_draw_viewport_edge(bottom, area_height);
   uint64_t sc_right = (uint64_t)scissor->x + scissor->width;
   uint64_t sc_lower = (uint64_t)scissor->y + scissor->height;

   if ((uint64_t)scissor->x > left)
      left = scissor->x;
   if ((uint64_t)scissor->y > upper)
      upper = scissor->y;
   if (sc_right < right)
      right = sc_right;
   if (sc_lower < lower)
      lower = sc_lower;
   if (right < left)
      right = left;
   if (lower < upper)
      lower = upper;
   if (left > area_width)
      left = right = area_width;
   if (upper > area_height)
      upper = lower = area_height;

   out->x = (uint32_t)left;
   out->y = (uint32_t)upper;
   out->width = (uint32_t)(right - left);
   out->height = (uint32_t)(lower - upper);
}

/* ---- 清除颜色按格式类别的换算 -------------------------------------------- */

/* 清除颜色的数值类别。浮点、UNORM、SNORM 与 sRGB 交四个浮点原值；纯整数按
 * 每通道位宽钳位成交出的整数。 */
enum d3d12_draw_clear_class {
   D3D12_DRAW_CLEAR_FLOAT = 0,
   D3D12_DRAW_CLEAR_UINT = 1,
   D3D12_DRAW_CLEAR_SINT = 2,
};

/* 换算出的清除值。Vulkan 的 VkClearColorValue 同形（float32/uint32/int32 各
 * 4 个），交进后端表清除入口的结构按类别取字段。 */
struct d3d12_draw_clear_value {
   enum d3d12_draw_clear_class cls;
   union {
      float f32[4];
      uint32_t u32[4];
      int32_t i32[4];
   } v;
};

/* 清除颜色的换算：格式是未压缩的颜色格式时按数值类别换算四个浮点值并回真。
 * 格式换不出 pipe 格式（无类型与表外取值）、是深度模板格式（深度与模板的清
 * 除值走 DSV 入口，不经本函数）或压缩格式回假，调用方写原因拒绝。整数类别按
 * 每通道位宽钳位（格式没有的第 4 之外的分量按 32 位钳位，保留应用交来的
 * 值）；NaN 与越界都收进范围（照 VKD 的 clamp_float_to_uint32 与
 * clamp_float_to_sint32：无符号的 NaN 与负数归 0，有符号的 NaN 归 0）。
 * 参数指针由调用方保证非空。 */
static inline bool
d3d12_draw_clear_color(DXGI_FORMAT format, const float in[4],
                       struct d3d12_draw_clear_value *out)
{
   enum pipe_format pipe = d3d12_format_to_pipe(format);
   const struct util_format_description *desc;
   unsigned i;

   if (pipe == PIPE_FORMAT_NONE)
      return false;
   desc = util_format_description(pipe);
   if (desc == NULL || desc->colorspace == UTIL_FORMAT_COLORSPACE_ZS ||
       desc->block.width != 1 || desc->block.height != 1 ||
       desc->nr_channels == 0)
      return false;

   if (util_format_is_pure_uint(pipe)) {
      out->cls = D3D12_DRAW_CLEAR_UINT;
      for (i = 0; i < 4; i++) {
         /* 每通道的位宽：格式里没有的分量按 32 位钳位（应用交的值保留）。 */
         unsigned bits =
            i < desc->nr_channels ? desc->channel[i].size : 32;
         uint32_t max = bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
         float f = in[i];

         if (!(f >= 0.0f))
            f = 0.0f;
         if (f >= (float)max)
            out->v.u32[i] = max;
         else
            out->v.u32[i] = (uint32_t)f;
      }
      return true;
   }

   if (util_format_is_pure_sint(pipe)) {
      out->cls = D3D12_DRAW_CLEAR_SINT;
      for (i = 0; i < 4; i++) {
         unsigned bits =
            i < desc->nr_channels ? desc->channel[i].size : 32;
         int32_t min = bits >= 32 ? INT32_MIN : -(1 << (bits - 1));
         int32_t max = bits >= 32 ? INT32_MAX : (1 << (bits - 1)) - 1;
         float f = in[i];

         if (f != f) /* NaN 归 0（VKD 的写法），再按范围钳位 */
            f = 0.0f;
         if (f >= (float)max)
            out->v.i32[i] = max;
         else if (f <= (float)min)
            out->v.i32[i] = min;
         else
            out->v.i32[i] = (int32_t)f;
      }
      return true;
   }

   out->cls = D3D12_DRAW_CLEAR_FLOAT;
   for (i = 0; i < 4; i++)
      out->v.f32[i] = in[i];
   return true;
}

/* ---- 清除矩形与深度模板清除的面 ------------------------------------------ */

/* 一个清除矩形按该 mip 尺寸求交。矩形是 D3D12 的 RECT（左、上、右、下，含负
 * 坐标）；与 [0, width] × [0, height] 求交，结果为空（右不大于左或下不大于上）
 * 时回假，调用方跳过这一条。宽高按 64 位算差，两个 LONG 的差不会溢出。层范围
 * 取整个视图（起始层 0、层数 layer_count）：D3D12 的清除矩形没有层，清的是视图
 * 的全部层。参数指针由调用方保证非空。 */
static inline bool
d3d12_draw_clear_rect_clip(const D3D12DDI_RECT *in, uint32_t width,
                           uint32_t height, uint32_t layer_count,
                           struct d3d12_draw_clear_rect *out)
{
   int64_t left = in->left;
   int64_t top = in->top;
   int64_t right = in->right;
   int64_t bottom = in->bottom;

   if (left < 0)
      left = 0;
   if (top < 0)
      top = 0;
   if (right > (int64_t)width)
      right = (int64_t)width;
   if (bottom > (int64_t)height)
      bottom = (int64_t)height;
   if (right <= left || bottom <= top)
      return false;

   out->x = (uint32_t)left;
   out->y = (uint32_t)top;
   out->width = (uint32_t)(right - left);
   out->height = (uint32_t)(bottom - top);
   out->base_layer = 0;
   out->layer_count = layer_count;
   return true;
}

/* ClearDepthStencilView 的 ClearFlags 位。DDI 头只给 UINT，不带这两个常量；
 * 取值与 SDK 头 d3d12.h 的 D3D12_CLEAR_FLAG_DEPTH 与 D3D12_CLEAR_FLAG_STENCIL
 * 相同。 */
#define D3D12_DRAW_CLEAR_FLAG_DEPTH 0x1u
#define D3D12_DRAW_CLEAR_FLAG_STENCIL 0x2u

/* 深度模板清除要清的面与拒绝标记。depth 与 stencil 是真正要清的面（请求了、
 * 格式有、没有被只读标志盖住）；其余标记由调用方写原因。 */
struct d3d12_draw_clear_ds_plan {
   bool depth;           /* 清深度 */
   bool stencil;         /* 清模板 */
   bool no_face;         /* 标志为 0：没有要清的面 */
   bool invalid_flags;   /* 标志里有两位之外的位 */
   bool stencil_absent;  /* 请求了模板而格式没有模板平面 */
   bool depth_read_only; /* 请求了深度而 DSV 只读标志盖住深度 */
   bool stencil_read_only;
};

/* 深度模板清除的拆分。flags 是 DDI 的 ClearFlags（1 深度、2 模板）；planes 是
 * DSV 格式的平面数（2 表示格式带模板）；read_only_flags 是 DSV 记录的只读标志
 * （1 只读深度、2 只读模板）。只读的面不清：清只读附件在 Vulkan 里是无效的，
 * D3D12 也把只读 DSV 的写入算作应用的编程错误。 */
static inline struct d3d12_draw_clear_ds_plan
d3d12_draw_clear_ds_plan(unsigned flags, unsigned planes,
                         unsigned read_only_flags)
{
   struct d3d12_draw_clear_ds_plan plan = { false, false, false, false,
                                            false, false, false };
   bool want_depth = (flags & D3D12_DRAW_CLEAR_FLAG_DEPTH) != 0;
   bool want_stencil = (flags & D3D12_DRAW_CLEAR_FLAG_STENCIL) != 0;

   plan.invalid_flags =
      (flags & ~(D3D12_DRAW_CLEAR_FLAG_DEPTH | D3D12_DRAW_CLEAR_FLAG_STENCIL)) !=
      0;
   plan.no_face = flags == 0;
   plan.stencil_absent = want_stencil && planes < 2;
   plan.depth_read_only =
      want_depth &&
      (read_only_flags &
       (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH) != 0;
   plan.stencil_read_only =
      want_stencil &&
      (read_only_flags &
       (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0;
   plan.depth = want_depth && !plan.depth_read_only;
   plan.stencil = want_stencil && !plan.stencil_absent &&
                  !plan.stencil_read_only;
   return plan;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DRAW_RULES_H */
