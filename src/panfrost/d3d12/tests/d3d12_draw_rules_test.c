/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 绘制规则头的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_draw_rules.h 逐值输入（纯函数，没有对象与表）。用例与模块
 * 文档的"电脑上的检查"逐条对应：
 *   1. 拓扑：0～64 与 0xFFFFFFFF 逐个核分类与换算——0 未定义、1～6 六个基本
 *      类换 Vulkan 拓扑 0～5、10～13 四个带邻接的类换 Vulkan 的
 *      *_WITH_ADJACENCY（6～9）、33～64 补片换补丁列表（10）、7～9 与 14～32
 *      与 65 与以上表外，未定义与表外换不出（返回 INVALID）；每个类配的拓扑类型
 *      （带邻接的线配 LINE、带邻接的三角形配 TRIANGLE，补片配 PATCH，未定义与
 *      表外配 UNDEFINED）与类型的名字。
 *   2. 条带切断：0、1、2 与表外值 3 × 两种索引大小（16、32）× 全部拓扑类
 *      （13 个）的重启与"不符"——重启只在值非 0、拓扑是线带或三角带（含两种
 *      带邻接的带）且 1 配 16 位、2 配 32 位时开；值非 0 的其余组合按"不符"
 *      记，重启照关；0 不记不符。
 *   3. 索引格式：R16_UINT 与 R32_UINT 是 16 与 32 位；R8_UINT、
 *      DXGI_FORMAT_UNKNOWN、R16_FLOAT（同族但不是索引格式）与表外值 200 是 0
 *      （调用方拒绝）。
 *   4. 视口：正高度翻转、负高度（D3D12 的翻转画法）、高 0（y 不动、高度取负
 *      得 0）、零宽度与负宽度写 1×0、深度范围钳到 [0, 1]（含 NaN 归 0）。
 *   5. 视口与裁剪框的有效上限：取不到图形能力（caps 为空）与 multiViewport 未
 *      启用时为 1；启用时取 maxViewports 与 D3D12 的 16 个中较小者，maxViewports
 *      为 0 时按 1。
 *   6. 裁剪框：正常矩形、倒置（宽高折 0）、负坐标（按补码存进无符号字段）、
 *      LONG_MIN 到 LONG_MAX 的最大宽（恰是 2^32-1）。
 *   7. 清除颜色：R8G8B8A8_UNORM 与 R32_FLOAT 交浮点原值；R8G8B8A8_UINT、
 *      R16G16B16A16_UINT、R32_UINT 与 R10G10B10A2_UINT（逐通道位宽 10、10、
 *      10、2）按每通道钳位，NaN 与负数归 0、越界收进范围；R8G8B8A8_SINT 与
 *      R16G16B16A16_SINT 按每通道钳位；UNKNOWN、TYPELESS、深度格式与 BC 压缩
 *      格式回假。
 *   8. 清除矩形：范围内原样换算、部分越界钳到 mip 尺寸、空矩形与完全在范围外
 *      回假、LONG 边界按 64 位算差不溢出；深度模板清除的面：标志 1、2、3 与 0、
 *      4（含两位之外的位）、单平面格式的模板面、只读标志盖住的面。
 */
// 文档：D12-DRAW-DRAW

#include "d3d12_draw_rules.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <limits.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 1. 拓扑的分类与换算 ---------------------------------------------------- */

/* 期望表：下标按 DDI 的原值。10～13 是四个带邻接的类，33～64 补片，7～9 与
 * 14～32 表外。 */
static const enum d3d12_draw_topology_class topology_expect[65] = {
   D3D12_DRAW_TOPOLOGY_UNDEFINED,         /* 0 */
   D3D12_DRAW_TOPOLOGY_POINT_LIST,        /* 1 */
   D3D12_DRAW_TOPOLOGY_LINE_LIST,         /* 2 */
   D3D12_DRAW_TOPOLOGY_LINE_STRIP,        /* 3 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST,     /* 4 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP,    /* 5 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_FAN,      /* 6 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN,           /* 7 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN,           /* 8 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN,           /* 9 */
   D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ,     /* 10 */
   D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ,    /* 11 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ, /* 12 */
   D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ, /* 13 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 14、15 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 16、17 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 18、19 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 20、21 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 22、23 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 24、25 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 26、27 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 28、29 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN, D3D12_DRAW_TOPOLOGY_UNKNOWN, /* 30、31 */
   D3D12_DRAW_TOPOLOGY_UNKNOWN,                              /* 32 */
   D3D12_DRAW_TOPOLOGY_PATCH,                                /* 33 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 34、35 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 36、37 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 38、39 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 40、41 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 42、43 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 44、45 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 46、47 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 48、49 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 50、51 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 52、53 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 54、55 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 56、57 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 58、59 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 60、61 */
   D3D12_DRAW_TOPOLOGY_PATCH, D3D12_DRAW_TOPOLOGY_PATCH,     /* 62、63 */
   D3D12_DRAW_TOPOLOGY_PATCH,             /* 64 */
};

/* 每个拓扑类的期望：换出的 Vulkan 拓扑原值（数值照 VkPrimitiveTopology：
 * 点 0 至三角扇 5、四种带邻接 6～9、补丁列表 10）、配的拓扑类型
 * （D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE：未定义 0、点 1、线 2、三角形 3、补丁 4）
 * 与是否带邻接。下标按 enum d3d12_draw_topology_class。 */
static const struct {
   unsigned vk;
   unsigned type;
   bool adjacency;
} class_expect[D3D12_DRAW_TOPOLOGY_UNKNOWN + 1] = {
   { D3D12_DRAW_TOPOLOGY_VK_INVALID, 0, false },        /* UNDEFINED */
   { 0u, 1, false },                                   /* POINT_LIST */
   { 1u, 2, false },                                   /* LINE_LIST */
   { 2u, 2, false },                                   /* LINE_STRIP */
   { 3u, 3, false },                                   /* TRIANGLE_LIST */
   { 4u, 3, false },                                   /* TRIANGLE_STRIP */
   { 5u, 3, false },                                   /* TRIANGLE_FAN */
   { 6u, 2, true },                                    /* LINE_LIST_ADJ */
   { 7u, 2, true },                                    /* LINE_STRIP_ADJ */
   { 8u, 3, true },                                    /* TRIANGLE_LIST_ADJ */
   { 9u, 3, true },                                    /* TRIANGLE_STRIP_ADJ */
   { 10u, 4, false },                                  /* PATCH */
   { D3D12_DRAW_TOPOLOGY_VK_INVALID, 0, false },        /* UNKNOWN */
};

static void
case_topology(void)
{
   unsigned value;

   /* 0～64 逐个对照期望表，再按类对照换算、拓扑类型与邻接标记。 */
   for (value = 0; value <= 64; value++) {
      enum d3d12_draw_topology_class cls = d3d12_draw_topology_class_of(value);

      CHECK(cls == topology_expect[value]);
      CHECK(d3d12_draw_topology_to_vk(cls) == class_expect[cls].vk);
      CHECK(d3d12_draw_topology_type_of(cls) == class_expect[cls].type);
      CHECK(d3d12_draw_topology_has_adjacency(cls) ==
            class_expect[cls].adjacency);
   }

   /* 拓扑类型的取值与 DDI 枚举相同（上表按数值写）。 */
   CHECK(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED == 0);
   CHECK(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT == 1);
   CHECK(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE == 2);
   CHECK(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE == 3);
   CHECK(D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH == 4);

   /* 四种带邻接的拓扑逐个写一遍：10 线列表、11 线带配 LINE，12 三角形列表、
    * 13 三角形带配 TRIANGLE，换出 Vulkan 的四个 *_WITH_ADJACENCY。 */
   CHECK(d3d12_draw_topology_to_vk(d3d12_draw_topology_class_of(10u)) ==
         D3D12_DRAW_TOPOLOGY_VK_LINE_LIST_WITH_ADJACENCY);
   CHECK(d3d12_draw_topology_to_vk(d3d12_draw_topology_class_of(11u)) ==
         D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP_WITH_ADJACENCY);
   CHECK(d3d12_draw_topology_to_vk(d3d12_draw_topology_class_of(12u)) ==
         D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST_WITH_ADJACENCY);
   CHECK(d3d12_draw_topology_to_vk(d3d12_draw_topology_class_of(13u)) ==
         D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP_WITH_ADJACENCY);
   CHECK(d3d12_draw_topology_type_of(d3d12_draw_topology_class_of(10u)) ==
         D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE);
   CHECK(d3d12_draw_topology_type_of(d3d12_draw_topology_class_of(11u)) ==
         D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE);
   CHECK(d3d12_draw_topology_type_of(d3d12_draw_topology_class_of(12u)) ==
         D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
   CHECK(d3d12_draw_topology_type_of(d3d12_draw_topology_class_of(13u)) ==
         D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
   /* 带邻接的拓扑不配 PATCH：配细分管线状态时绘制一侧按类型不符跳过（规范
    * 8.15：启用细分时不能用带邻接的拓扑）。 */
   for (value = 10u; value <= 13u; value++)
      CHECK(d3d12_draw_topology_type_of(d3d12_draw_topology_class_of(value)) !=
            D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH);
   /* 紧挨带邻接的表外两侧 9 与 14 仍是表外，换不出。 */
   CHECK(d3d12_draw_topology_class_of(9u) == D3D12_DRAW_TOPOLOGY_UNKNOWN);
   CHECK(d3d12_draw_topology_class_of(14u) == D3D12_DRAW_TOPOLOGY_UNKNOWN);

   /* 拓扑类型的名字。 */
   CHECK(strcmp(d3d12_draw_topology_type_name(
                   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT), "point") == 0);
   CHECK(strcmp(d3d12_draw_topology_type_name(
                   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE), "line") == 0);
   CHECK(strcmp(d3d12_draw_topology_type_name(
                   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE), "triangle") == 0);
   CHECK(strcmp(d3d12_draw_topology_type_name(
                   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH), "patch") == 0);
   CHECK(strcmp(d3d12_draw_topology_type_name(
                   D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED), "undefined") == 0);
   CHECK(strcmp(d3d12_draw_topology_type_name(99u), "undefined") == 0);

   /* 补片的代表值 33（1 个控制点）、35（3 个）与 64（32 个）都换补丁列表；
    * 表外界的两侧 32 与 65 仍是表外，换不出。 */
   CHECK(d3d12_draw_topology_class_of(33u) == D3D12_DRAW_TOPOLOGY_PATCH);
   CHECK(d3d12_draw_topology_class_of(35u) == D3D12_DRAW_TOPOLOGY_PATCH);
   CHECK(d3d12_draw_topology_class_of(64u) == D3D12_DRAW_TOPOLOGY_PATCH);
   CHECK(d3d12_draw_topology_class_of(32u) == D3D12_DRAW_TOPOLOGY_UNKNOWN);
   CHECK(d3d12_draw_topology_class_of(65u) == D3D12_DRAW_TOPOLOGY_UNKNOWN);
   CHECK(d3d12_draw_topology_to_vk(D3D12_DRAW_TOPOLOGY_PATCH) ==
         D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST);

   /* 每补丁控制点数：33～64 换 1～32，其余 0。未细分的补丁作几何段输入：
    * 3_CONTROL_POINT_PATCHLIST（35）配 3 控制点的几何段相符、配 4 个不符；
    * 几何段不是补丁输入（0）时恒相符；非补丁拓扑配补丁输入不符。 */
   CHECK(d3d12_draw_patch_control_points(33u) == 1u);
   CHECK(d3d12_draw_patch_control_points(35u) == 3u);
   CHECK(d3d12_draw_patch_control_points(64u) == 32u);
   CHECK(d3d12_draw_patch_control_points(32u) == 0u);
   CHECK(d3d12_draw_patch_control_points(65u) == 0u);
   CHECK(d3d12_draw_patch_control_points(4u) == 0u);
   CHECK(d3d12_draw_patch_fits_geometry(35u, 3u));
   CHECK(!d3d12_draw_patch_fits_geometry(35u, 4u));
   CHECK(d3d12_draw_patch_fits_geometry(64u, 32u));
   CHECK(d3d12_draw_patch_fits_geometry(35u, 0u));
   CHECK(d3d12_draw_patch_fits_geometry(4u, 0u));
   CHECK(!d3d12_draw_patch_fits_geometry(4u, 3u));
   CHECK(!d3d12_draw_patch_fits_geometry(65u, 32u));

   /* 表外的 0xFFFFFFFF：UNKNOWN，换不出。 */
   CHECK(d3d12_draw_topology_class_of(0xFFFFFFFFu) ==
         D3D12_DRAW_TOPOLOGY_UNKNOWN);
   CHECK(d3d12_draw_topology_to_vk(D3D12_DRAW_TOPOLOGY_UNKNOWN) ==
         D3D12_DRAW_TOPOLOGY_VK_INVALID);
   CHECK(d3d12_draw_topology_type_of(D3D12_DRAW_TOPOLOGY_UNKNOWN) ==
         D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED);
}

/* ---- 2. 条带切断的重启与"不符" ---------------------------------------------- */

static void
case_strip_cut(void)
{
   static const unsigned values[4] = { 0, 1, 2, 3 };
   static const unsigned bits[2] = { 16, 32 };
   int v, b, c;

   for (v = 0; v < 4; v++) {
      for (b = 0; b < 2; b++) {
         for (c = 0; c <= D3D12_DRAW_TOPOLOGY_UNKNOWN; c++) {
            enum d3d12_draw_topology_class cls =
               (enum d3d12_draw_topology_class)c;
            bool restart;
            bool mismatch;

            d3d12_draw_strip_cut_restart(values[v], cls, bits[b], &restart,
                                         &mismatch);
            /* 重启：值非 0、线带或三角带（含两种带邻接的带）、1 配 16 位且
             * 2 配 32 位。 */
            CHECK(restart ==
                  (values[v] != 0 && values[v] <= 2 &&
                   (cls == D3D12_DRAW_TOPOLOGY_LINE_STRIP ||
                    cls == D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP ||
                    cls == D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ ||
                    cls == D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ) &&
                   ((values[v] == 1 && bits[b] == 16) ||
                    (values[v] == 2 && bits[b] == 32))));
            /* 不符：值非 0 且重启不开；0 不记不符。 */
            CHECK(mismatch == (values[v] != 0 && !restart));
         }
      }
   }

   /* 代表值单独写一遍（用例描述里的三类）：三角列表配 1、16 位关闭且记不符；
    * 线带配 1、16 位打开不记；线带配 2、16 位关闭且记不符（0xFFFF 不能切
    * 32 位索引）。 */
   {
      bool restart;
      bool mismatch;

      d3d12_draw_strip_cut_restart(1, D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST, 16,
                                   &restart, &mismatch);
      CHECK(!restart && mismatch);
      d3d12_draw_strip_cut_restart(1, D3D12_DRAW_TOPOLOGY_LINE_STRIP, 16,
                                   &restart, &mismatch);
      CHECK(restart && !mismatch);
      d3d12_draw_strip_cut_restart(2, D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP, 32,
                                   &restart, &mismatch);
      CHECK(restart && !mismatch);
      d3d12_draw_strip_cut_restart(2, D3D12_DRAW_TOPOLOGY_LINE_STRIP, 16,
                                   &restart, &mismatch);
      CHECK(!restart && mismatch);
      d3d12_draw_strip_cut_restart(0, D3D12_DRAW_TOPOLOGY_LINE_STRIP, 16,
                                   &restart, &mismatch);
      CHECK(!restart && !mismatch);
      d3d12_draw_strip_cut_restart(3, D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP, 32,
                                   &restart, &mismatch);
      CHECK(!restart && mismatch);
      /* 带邻接的两种带仍然重启，两种带邻接的列表不重启并记不符（照
       * vkd3d-proton 的 vk_primitive_topology_supports_restart）。 */
      d3d12_draw_strip_cut_restart(1, D3D12_DRAW_TOPOLOGY_LINE_STRIP_ADJ, 16,
                                   &restart, &mismatch);
      CHECK(restart && !mismatch);
      d3d12_draw_strip_cut_restart(2, D3D12_DRAW_TOPOLOGY_TRIANGLE_STRIP_ADJ,
                                   32, &restart, &mismatch);
      CHECK(restart && !mismatch);
      d3d12_draw_strip_cut_restart(1, D3D12_DRAW_TOPOLOGY_LINE_LIST_ADJ, 16,
                                   &restart, &mismatch);
      CHECK(!restart && mismatch);
      d3d12_draw_strip_cut_restart(2, D3D12_DRAW_TOPOLOGY_TRIANGLE_LIST_ADJ,
                                   32, &restart, &mismatch);
      CHECK(!restart && mismatch);
   }
}

/* ---- 3. 索引格式 ------------------------------------------------------------ */

static void
case_index_format(void)
{
   CHECK(d3d12_draw_index_bits(DXGI_FORMAT_R16_UINT) == 16);
   CHECK(d3d12_draw_index_bits(DXGI_FORMAT_R32_UINT) == 32);
   CHECK(d3d12_draw_index_bits(DXGI_FORMAT_R8_UINT) == 0);
   CHECK(d3d12_draw_index_bits(DXGI_FORMAT_UNKNOWN) == 0);
   CHECK(d3d12_draw_index_bits(DXGI_FORMAT_R16_FLOAT) == 0);
   CHECK(d3d12_draw_index_bits((DXGI_FORMAT)200) == 0);
}

/* ---- 4. 视口的翻转与钳位 ---------------------------------------------------- */

static void
case_viewport(void)
{
   D3D12DDI_VIEWPORT in;
   struct d3d12_draw_viewport out;
   const float nan = (float)NAN;

   /* 正高度：y 取 TopLeftY 加 Height、高度取负。 */
   memset(&in, 0, sizeof(in));
   in.TopLeftX = 10.0f;
   in.TopLeftY = 20.0f;
   in.Width = 30.0f;
   in.Height = 40.0f;
   in.MinDepth = 0.25f;
   in.MaxDepth = 0.75f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.x == 10.0f && out.y == 60.0f);
   CHECK(out.width == 30.0f && out.height == -40.0f);
   CHECK(out.min_depth == 0.25f && out.max_depth == 0.75f);

   /* 负高度（D3D12 的翻转画法）：y 上移、高度转正。 */
   in.TopLeftY = 100.0f;
   in.Height = -40.0f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.y == 60.0f && out.height == 40.0f);

   /* 零宽度与负宽度：宽度写 1、高度写 0（照 VKD）。 */
   in.Width = 0.0f;
   in.Height = 40.0f;
   in.TopLeftY = 20.0f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.width == 1.0f && out.height == 0.0f && out.y == 60.0f);
   in.Width = -5.0f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.width == 1.0f && out.height == 0.0f);

   /* 高 0（宽正）：y 不动、高度取负得 0。 */
   in.Width = 30.0f;
   in.Height = 0.0f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.y == 20.0f && out.width == 30.0f && out.height == 0.0f);

   /* 深度范围钳到 [0, 1]；NaN 归 0。 */
   in.Width = 30.0f;
   in.MinDepth = -0.5f;
   in.MaxDepth = 1.5f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.min_depth == 0.0f && out.max_depth == 1.0f);
   in.MinDepth = nan;
   in.MaxDepth = -nan;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.min_depth == 0.0f && out.max_depth == 0.0f);
   in.MinDepth = 2.0f;
   in.MaxDepth = -1.0f;
   d3d12_draw_viewport_convert(&in, &out);
   CHECK(out.min_depth == 1.0f && out.max_depth == 0.0f);
}

/* ---- 5. 视口与裁剪框的有效上限 ---------------------------------------------- */

static void
case_viewport_limit(void)
{
   struct d3d12_gfx_caps caps;

   /* 取不到图形能力（caps 为空）与 multiViewport 未启用：上限 1。 */
   CHECK(d3d12_draw_viewport_limit(NULL, 16u) == 1u);
   memset(&caps, 0, sizeof(caps));
   caps.max_viewports = 16u;
   CHECK(d3d12_draw_viewport_limit(&caps, 16u) == 1u);

   /* 启用时取 maxViewports 与 D3D12 的 16 个中较小的一个；0 按 1。 */
   caps.multi_viewport = true;
   CHECK(d3d12_draw_viewport_limit(&caps, 16u) == 16u);
   caps.max_viewports = 8u;
   CHECK(d3d12_draw_viewport_limit(&caps, 16u) == 8u);
   caps.max_viewports = 32u;
   CHECK(d3d12_draw_viewport_limit(&caps, 4u) == 4u);
   caps.max_viewports = 0u;
   CHECK(d3d12_draw_viewport_limit(&caps, 16u) == 1u);
}

/* ---- 6. 裁剪框的换算 -------------------------------------------------------- */

static void
case_scissor(void)
{
   D3D12DDI_RECT in;
   struct d3d12_draw_scissor out;

   /* 正常矩形。 */
   in.left = 5;
   in.top = 10;
   in.right = 25;
   in.bottom = 40;
   d3d12_draw_scissor_convert(&in, &out);
   CHECK(out.x == 5u && out.y == 10u);
   CHECK(out.width == 20u && out.height == 30u);

   /* 倒置：右小于左、下小于上各折 0。 */
   in.right = 3;
   in.bottom = 40;
   d3d12_draw_scissor_convert(&in, &out);
   CHECK(out.width == 0u && out.height == 30u);
   in.right = 25;
   in.bottom = 4;
   d3d12_draw_scissor_convert(&in, &out);
   CHECK(out.width == 20u && out.height == 0u);

   /* 负坐标：照 vkd3d-proton 把左上角钳到 0，宽高缩短到 max(0, 右) 与
    * max(0, 下)。 */
   in.left = -8;
   in.top = -4;
   in.right = 2;
   in.bottom = 6;
   d3d12_draw_scissor_convert(&in, &out);
   CHECK(out.x == 0u && out.y == 0u);
   CHECK(out.width == 2u && out.height == 6u);

   /* 整个落在负区：宽高为 0。 */
   in.left = -20;
   in.top = -20;
   in.right = -10;
   in.bottom = -5;
   d3d12_draw_scissor_convert(&in, &out);
   CHECK(out.x == 0u && out.y == 0u);
   CHECK(out.width == 0u && out.height == 0u);

   /* 最大范围：LONG_MIN 到 LONG_MAX，左上角钳到 0，宽是 LONG_MAX。 */
   in.left = LONG_MIN;
   in.top = 0;
   in.right = LONG_MAX;
   in.bottom = 1;
   d3d12_draw_scissor_convert(&in, &out);
   CHECK(out.x == 0u);
   CHECK(out.width == 0x7FFFFFFFu && out.height == 1u);
}

/* 刷新时的钳位：裁剪框钳到视口（Y 翻转后的负高度取上下两边）与渲染区域之
 * 内，结果是两个矩形与渲染区域的交。 */
static void
case_scissor_clamp(void)
{
   D3D12DDI_VIEWPORT in_vp;
   D3D12DDI_RECT in_sc;
   struct d3d12_draw_viewport vp;
   struct d3d12_draw_scissor sc;
   struct d3d12_draw_scissor out;

   /* 视口 (10, 20) 30×40，裁剪框 (5, 10) 到 (25, 40)：交是 (10, 20) 15×20。 */
   memset(&in_vp, 0, sizeof(in_vp));
   in_vp.TopLeftX = 10.0f;
   in_vp.TopLeftY = 20.0f;
   in_vp.Width = 30.0f;
   in_vp.Height = 40.0f;
   in_vp.MaxDepth = 1.0f;
   d3d12_draw_viewport_convert(&in_vp, &vp);
   in_sc.left = 5;
   in_sc.top = 10;
   in_sc.right = 25;
   in_sc.bottom = 40;
   d3d12_draw_scissor_convert(&in_sc, &sc);
   d3d12_draw_scissor_clamp(&vp, &sc, 16384, 16384, &out);
   CHECK(out.x == 10u && out.y == 20u);
   CHECK(out.width == 15u && out.height == 20u);

   /* 视口在裁剪框之内、裁剪框左上角被视口推后：右边界仍是裁剪框的 100，不是
    * 视口左上角加裁剪框宽。 */
   in_vp.TopLeftX = 50.0f;
   in_vp.TopLeftY = 0.0f;
   in_vp.Width = 1000.0f;
   in_vp.Height = 1000.0f;
   d3d12_draw_viewport_convert(&in_vp, &vp);
   in_sc.left = 0;
   in_sc.top = 0;
   in_sc.right = 100;
   in_sc.bottom = 100;
   d3d12_draw_scissor_convert(&in_sc, &sc);
   d3d12_draw_scissor_clamp(&vp, &sc, 16384, 16384, &out);
   CHECK(out.x == 50u && out.y == 0u);
   CHECK(out.width == 50u && out.height == 100u);

   /* TopLeftY 为负的视口（屏幕外的保护带）：上边钳到 0，下边是
    * TopLeftY + Height。 */
   in_vp.TopLeftX = 0.0f;
   in_vp.TopLeftY = -32.0f;
   in_vp.Width = 64.0f;
   in_vp.Height = 96.0f;
   d3d12_draw_viewport_convert(&in_vp, &vp);
   in_sc.left = 0;
   in_sc.top = 0;
   in_sc.right = 64;
   in_sc.bottom = 64;
   d3d12_draw_scissor_convert(&in_sc, &sc);
   d3d12_draw_scissor_clamp(&vp, &sc, 64, 64, &out);
   CHECK(out.x == 0u && out.y == 0u);
   CHECK(out.width == 64u && out.height == 64u);

   /* 渲染区域比视口与裁剪框都小：钳到渲染区域，offset + extent 不超过它。 */
   in_vp.TopLeftY = 0.0f;
   in_vp.Width = 256.0f;
   in_vp.Height = 256.0f;
   d3d12_draw_viewport_convert(&in_vp, &vp);
   in_sc.right = 300;
   in_sc.bottom = 300;
   d3d12_draw_scissor_convert(&in_sc, &sc);
   d3d12_draw_scissor_clamp(&vp, &sc, 32, 16, &out);
   CHECK(out.x == 0u && out.y == 0u);
   CHECK(out.width == 32u && out.height == 16u);

   /* 裁剪框整个在渲染区域之外：偏移钳到渲染区域边上，宽高 0。 */
   in_sc.left = 100;
   in_sc.top = 100;
   in_sc.right = 200;
   in_sc.bottom = 200;
   d3d12_draw_scissor_convert(&in_sc, &sc);
   d3d12_draw_scissor_clamp(&vp, &sc, 32, 16, &out);
   CHECK(out.x == 32u && out.y == 16u);
   CHECK(out.width == 0u && out.height == 0u);

   /* 零宽视口（换算成 1×0）：没有可画的区域，宽高为 0。 */
   in_vp.Width = 0.0f;
   in_vp.Height = 50.0f;
   d3d12_draw_viewport_convert(&in_vp, &vp);
   in_sc.left = 0;
   in_sc.top = 0;
   in_sc.right = 64;
   in_sc.bottom = 64;
   d3d12_draw_scissor_convert(&in_sc, &sc);
   d3d12_draw_scissor_clamp(&vp, &sc, 64, 64, &out);
   CHECK(out.height == 0u);

   /* 视口坐标为 NaN：边界按 0。 */
   in_vp.TopLeftX = NAN;
   in_vp.Width = 10.0f;
   d3d12_draw_viewport_convert(&in_vp, &vp);
   d3d12_draw_scissor_clamp(&vp, &sc, 64, 64, &out);
   CHECK(out.x == 0u && out.width == 0u);
}

/* ---- 7. 清除颜色按格式类别的换算 --------------------------------------------- */

static void
case_clear_color(void)
{
   struct d3d12_draw_clear_value out;
   const float nan = (float)NAN;
   const float in[4] = { 3.7f, -1.0f, nan, 256.0f };

   /* 浮点与 UNORM、SNORM 交浮点原值。 */
   CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R32_FLOAT, in, &out));
   CHECK(out.cls == D3D12_DRAW_CLEAR_FLOAT);
   CHECK(out.v.f32[0] == 3.7f && out.v.f32[1] == -1.0f);
   CHECK(out.v.f32[3] == 256.0f);
   CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R8G8B8A8_UNORM, in, &out));
   CHECK(out.cls == D3D12_DRAW_CLEAR_FLOAT && out.v.f32[2] != out.v.f32[2]);

   /* 8 位与 16 位无符号整数：逐通道钳位，NaN 与负数归 0，越界收进范围。 */
   CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R8G8B8A8_UINT, in, &out));
   CHECK(out.cls == D3D12_DRAW_CLEAR_UINT);
   CHECK(out.v.u32[0] == 3u && out.v.u32[1] == 0u);
   CHECK(out.v.u32[2] == 0u && out.v.u32[3] == 255u);
   {
      const float big[4] = { 65535.4f, -0.5f, 1e9f, 0.0f };

      CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R16G16B16A16_UINT, big, &out));
      CHECK(out.v.u32[0] == 65535u && out.v.u32[1] == 0u);
      CHECK(out.v.u32[2] == 65535u && out.v.u32[3] == 0u);
   }

   /* 32 位无符号整数：最大值与普通值。 */
   {
      const float v32[4] = { 5.0f, 1e10f, 4294967295.0f, -3.0f };

      CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R32_UINT, v32, &out));
      CHECK(out.v.u32[0] == 5u && out.v.u32[1] == 0xFFFFFFFFu);
      CHECK(out.v.u32[2] == 0xFFFFFFFFu && out.v.u32[3] == 0u);
   }

   /* 逐通道位宽（10、10、10、2）：A 通道按 2 位钳位。 */
   {
      const float v1010[4] = { 1023.9f, 4.0f, 1024.0f, 3.5f };

      CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R10G10B10A2_UINT, v1010, &out));
      CHECK(out.v.u32[0] == 1023u && out.v.u32[1] == 4u);
      CHECK(out.v.u32[2] == 1023u && out.v.u32[3] == 3u);
   }

   /* 有符号整数：负值与正值各按范围钳位，NaN 归 0（照 VKD）。 */
   CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R8G8B8A8_SINT, in, &out));
   CHECK(out.cls == D3D12_DRAW_CLEAR_SINT);
   CHECK(out.v.i32[0] == 3 && out.v.i32[1] == -1);
   CHECK(out.v.i32[2] == 0 && out.v.i32[3] == 127);
   {
      const float vs[4] = { -300.0f, 300.0f, -129.0f, 128.0f };

      CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R8G8B8A8_SINT, vs, &out));
      CHECK(out.v.i32[0] == -128 && out.v.i32[1] == 127);
      CHECK(out.v.i32[2] == -128 && out.v.i32[3] == 127);
   }
   {
      const float v16[4] = { -40000.0f, 40000.0f, 0.0f, -0.5f };

      CHECK(d3d12_draw_clear_color(DXGI_FORMAT_R16G16B16A16_SINT, v16, &out));
      CHECK(out.v.i32[0] == -32768 && out.v.i32[1] == 32767);
      CHECK(out.v.i32[2] == 0 && out.v.i32[3] == 0);
   }

   /* 换不出（UNKNOWN 与 TYPELESS）、深度模板格式与 BC 压缩格式回假。 */
   CHECK(!d3d12_draw_clear_color(DXGI_FORMAT_UNKNOWN, in, &out));
   CHECK(!d3d12_draw_clear_color(DXGI_FORMAT_R32G32B32A32_TYPELESS, in, &out));
   CHECK(!d3d12_draw_clear_color(DXGI_FORMAT_D32_FLOAT, in, &out));
   CHECK(!d3d12_draw_clear_color(DXGI_FORMAT_D24_UNORM_S8_UINT, in, &out));
   CHECK(!d3d12_draw_clear_color(DXGI_FORMAT_BC1_UNORM, in, &out));
   CHECK(!d3d12_draw_clear_color((DXGI_FORMAT)200, in, &out));
}

/* ---- 8. 清除矩形与深度模板清除的面 ------------------------------------------- */

static void
case_clear_rect(void)
{
   struct d3d12_draw_clear_rect out;
   D3D12DDI_RECT in;

   /* 完全在范围内：原样换算，层范围是整个视图。 */
   in.left = 4;
   in.top = 8;
   in.right = 20;
   in.bottom = 24;
   CHECK(d3d12_draw_clear_rect_clip(&in, 64, 64, 3, &out));
   CHECK(out.x == 4 && out.y == 8 && out.width == 16 && out.height == 16);
   CHECK(out.base_layer == 0 && out.layer_count == 3);

   /* 部分越界：钳到 mip 尺寸（负坐标钳到 0，超出宽高的钳到宽高）。 */
   in.left = -5;
   in.top = 10;
   in.right = 100;
   in.bottom = 100;
   CHECK(d3d12_draw_clear_rect_clip(&in, 64, 32, 1, &out));
   CHECK(out.x == 0 && out.y == 10 && out.width == 64 && out.height == 22);

   /* 空矩形：右不大于左、下不大于上、完全在范围外。 */
   in.left = 10;
   in.top = 10;
   in.right = 10;
   in.bottom = 20;
   CHECK(!d3d12_draw_clear_rect_clip(&in, 64, 64, 1, &out));
   in.right = 20;
   in.bottom = 10;
   CHECK(!d3d12_draw_clear_rect_clip(&in, 64, 64, 1, &out));
   in.left = 64;
   in.top = 0;
   in.right = 90;
   in.bottom = 10;
   CHECK(!d3d12_draw_clear_rect_clip(&in, 64, 64, 1, &out));
   in.left = -20;
   in.top = 0;
   in.right = 0;
   in.bottom = 10;
   CHECK(!d3d12_draw_clear_rect_clip(&in, 64, 64, 1, &out));

   /* 极值：LONG 的边界按 64 位算差，不溢出。 */
   in.left = LONG_MIN;
   in.top = LONG_MIN;
   in.right = LONG_MAX;
   in.bottom = LONG_MAX;
   CHECK(d3d12_draw_clear_rect_clip(&in, 64, 64, 1, &out));
   CHECK(out.x == 0 && out.y == 0 && out.width == 64 && out.height == 64);
}

static void
case_clear_ds_plan(void)
{
   struct d3d12_draw_clear_ds_plan plan;

   /* 标志 1、2、3：深度、模板与两面。 */
   plan = d3d12_draw_clear_ds_plan(1, 2, 0);
   CHECK(plan.depth && !plan.stencil);
   CHECK(!plan.no_face && !plan.invalid_flags && !plan.stencil_absent);
   CHECK(!plan.depth_read_only && !plan.stencil_read_only);
   plan = d3d12_draw_clear_ds_plan(2, 2, 0);
   CHECK(!plan.depth && plan.stencil);
   plan = d3d12_draw_clear_ds_plan(3, 2, 0);
   CHECK(plan.depth && plan.stencil);

   /* 标志 0（没有要清的面）与 4（两位之外的位）。 */
   plan = d3d12_draw_clear_ds_plan(0, 2, 0);
   CHECK(plan.no_face && !plan.depth && !plan.stencil);
   CHECK(!plan.invalid_flags);
   plan = d3d12_draw_clear_ds_plan(4, 2, 0);
   CHECK(plan.invalid_flags && !plan.no_face);
   CHECK(!plan.depth && !plan.stencil);
   /* 两位之外的位与合法位同时出现：整次按无效处理。 */
   plan = d3d12_draw_clear_ds_plan(0xFFFFFFFFu, 2, 0);
   CHECK(plan.invalid_flags && plan.depth && plan.stencil);

   /* 单平面格式（D32_FLOAT）请求模板：模板面跳过，深度照清。 */
   plan = d3d12_draw_clear_ds_plan(3, 1, 0);
   CHECK(plan.depth && !plan.stencil && plan.stencil_absent);

   /* 只读标志：1 只读深度、2 只读模板、3 两面都只读。 */
   plan = d3d12_draw_clear_ds_plan(3, 2, 1);
   CHECK(!plan.depth && plan.stencil);
   CHECK(plan.depth_read_only && !plan.stencil_read_only);
   plan = d3d12_draw_clear_ds_plan(3, 2, 2);
   CHECK(plan.depth && !plan.stencil);
   CHECK(!plan.depth_read_only && plan.stencil_read_only);
   plan = d3d12_draw_clear_ds_plan(3, 2, 3);
   CHECK(!plan.depth && !plan.stencil);
   CHECK(plan.depth_read_only && plan.stencil_read_only);
   /* 只读标志只在请求了那一面时才算。 */
   plan = d3d12_draw_clear_ds_plan(1, 2, 2);
   CHECK(plan.depth && !plan.stencil && !plan.stencil_read_only);
}

int
main(void)
{
   case_topology();
   case_strip_cut();
   case_index_format();
   case_viewport();
   case_viewport_limit();
   case_scissor();
   case_scissor_clamp();
   case_clear_color();
   case_clear_rect();
   case_clear_ds_plan();

   if (fails != 0) {
      fprintf(stderr, "d3d12_draw_rules_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_draw_rules_test: ok\n");
   return 0;
}
