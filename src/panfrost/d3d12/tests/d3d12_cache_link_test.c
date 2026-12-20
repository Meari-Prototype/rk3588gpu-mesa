/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 链接块的纯函数单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_cache_link.h（header-only，不链接实现文件）。用例：
 *   1. 结构常量与布局：第 4 版固定部分 68 字节、第 5 版 112 字节（68 + 44 的视图
 *      实例化段）、表项 12 字节、表项上限 512、阶段表 5 项；拓扑、细分与"未指定
 *      光栅化流"的取值与 DDI、d3d12_tess_rules.h、d3d12_so_rules.h 的同名枚举逐项
 *      相同；视图数、变体数、段组成掩码与 d3d12_vinst_rules.h、
 *      d3d12_pipeline_library.h 相同。
 *   2. 第 4 版的写出：七个用例的字节与期望值逐字节相同，字节数等于 68 + 12n；cap
 *      比所需少 1 时返回 0，一个字节也不写。
 *   3. 第 4 版的往返：写出再读回，结构逐字段相同，used 等于块长。
 *   4. 第 4 版的读校验：31 个变形逐个给出期望的字段名。其中“未定”“未指定”的取值
 *      各一遍：拓扑 UNDEFINED 报“topology type”，域与输出拓扑 UNSPECIFIED 报
 *      “tess domain”与“tess output topology”，划分 UNSPECIFIED 接受，
 *      RasterizedStream 取 D3D12_SO_NO_RASTERIZED_STREAM 时有流输出接受、没有流
 *      输出报“stream output fields without stream output”。裁剪与剔除个数按两项
 *      各自的上限先判：各 4（和等于上限 8）接受，单项 9 拒绝；两个个数取接近
 *      UINT32_MAX 的值、32 位之和回绕到 1 与 0 的各一例拒绝。
 *   5. 第 4 版的比对：六个变形给出期望的字段名；只改派生字段的一例返回 NULL。
 *   6. 第 4 版的顶点系阶段表：段组成 0x00～0x07 的两种 has_pixel；输出拓扑与域的
 *      相容判定与 d3d12_tess_rules.h 同一答案。
 *   7. 第 5 版的写出：十三个链接块的字节逐字节相同，字节数等于
 *      112 + 12n；cap 少 1 时返回 0；写出再读回逐字段相同，按视图段算的份数等于
 *      条目头的变体数。
 *   8. 第 5 版的读校验：25 个视图段与拓扑变形逐个给出期望的字段名。
 *      其中“未定”“未指定”的取值各一遍：拓扑 UNDEFINED 在顶点管线接受、细分
 *      拒绝、网格必须 0；标志 NONE（0）与 ENABLE_VIEW_INSTANCE_MASKING（1）各
 *      一遍；不带 0x8 时视图段必须全 0。
 *   9. 第 5 版的比对：八例，字段名逐字相同（读校验写“view instancing
 *      flag”，比对写“view instance masking”）。
 *  10. 段组成检查、网格系阶段表、变体数与校验和：全部合法组合与八个
 *      不合法样例；本头算的份数与 d3d12_vinst_compiled_variants 对同一输入相等；
 *      两个向量与三个样例。
 *
 * 第 4 版的一组入口保留给尚未迁移到第 5 版的管线库调用方，上面的用例 2～6 覆盖
 * 它们；第 5 版用 -v5 的一组。第 5 版的一组使用第 5 版的函数、常量与字段。期望值按同一组公式算出
 * （改用例输入时重算，不手算）。
 * 输入的出处：
 *   - gs_tri、tess_patch_consts、so_vs_position 取 d3d12_pipeline_library_test.c
 *     的存库用例（GFX_GS_PASSTHROUGH、GFX_HS_PATCH_CONSTS、GFX_VS_POSITION 带
 *     步长 16 的流输出）；
 *   - gs_patch3 取 gfx_gs_patch3（InputPatch<VSOut,3>，拓扑补丁）；
 *   - tess_fxc 是开发板实测：运行时经 dxilconv 转出的 gfx_hs_fxc_passthrough，
 *     1216 字节，与开发板驱动收到的程序同长、前 64 字节相同（四边形、整数、
 *     顺时针、4 进 4 出，见 tests/d3d12_dxil_corpus.h 的说明）；
 *   - tess_quad_fodd_ccw 取 GFX_HS_QUAD_FODD_CCW 配 GFX_DS_QUAD_FODD_CCW（四边形、
 *     分数奇、逆时针、4 进 4 出）；
 *   - gts_so_vs 取 case_gts_so_vs_compile 的声明 {0,0,0,0x3} {0,0,gap,0x1}
 *     {0,0,1,0xe}，步长 24。
 *   - 第 5 版的八个视图实例化形状与网格形状取同一组公式：位置表是开发板
 *     实测（rk3588gpu-win/docs/d3d12/cmd-12x/view-instancing/testing.md：vinst_two、vinst_mask、
 *     vinst_gs、vinst_tess 为 (视口 0, 层 0)、(视口 0, 层 1)，vinst_vp 为
 *     (视口 0, 层 0)、(视口 1, 层 1)，vinst_samelayer 为 (视口 0, 层 0)、
 *     (视口 1, 层 0)），坐标系取 d3d12probe_mesh.h 的 vi_mesh（两个视图、层 0 与
 *     1）；dbt_occlusion 取开发板实测的管线状态（rk3588gpu-win/docs/d3d12/advanced/depth-bounds/
 *     testing.md，samples=512）。
 */
// 文档：D12-CACH-CPSO

#include "d3d12_adapter.h"

#include "d3d12_cache_link.h"
#include "d3d12_cache_rules.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_so_rules.h"
#include "d3d12_tess_rules.h"
#include "d3d12_vinst_rules.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 结构常量：与头文件注释里的布局表逐项相同。 */
_Static_assert(D3D12_CACHE_LINK_FIXED_BYTES == 68u, "the fixed part is 68 bytes");
_Static_assert(D3D12_CACHE_LINK_ITEM_BYTES == 12u, "one item is 12 bytes");
_Static_assert(D3D12_CACHE_LINK_MAX_ITEMS == 512u, "at most 512 items");
_Static_assert(D3D12_CACHE_LINK_SO_STRIDES == 4u, "four stream output strides");
_Static_assert(D3D12_CACHE_LINK_MAX_STAGES == 5u, "at most five stages");
_Static_assert(D3D12_CACHE_LINK_MAX_ITEMS == D3D12_SO_MAX_ENTRIES,
               "the link block and the stream output plan share the item limit");
_Static_assert(D3D12_CACHE_LINK_SO_STRIDES == D3D12_SO_MAX_BUFFERS,
               "four buffer strides");
_Static_assert(D3D12_CACHE_LINK_MAX_STRIDE == D3D12_SO_MAX_STRIDE_BYTES,
               "the stride limit is 2048");
_Static_assert(D3D12_CACHE_LINK_NO_RASTERIZED_STREAM == D3D12_SO_NO_RASTERIZED,
               "the no-rasterized-stream value is 0xFFFFFFFF");

/* 第 5 版的固定部分、视图实例化段、视图数、变体数与段组成掩码。 */
_Static_assert(D3D12_CACHE_LINK_V5_FIXED_BYTES == 112u,
               "the version 5 fixed part is 112 bytes");
_Static_assert(D3D12_CACHE_LINK_VIEW_BYTES == 44u,
               "the view instancing segment is 44 bytes");
_Static_assert(D3D12_CACHE_LINK_V5_FIXED_BYTES ==
                  D3D12_CACHE_LINK_FIXED_BYTES + D3D12_CACHE_LINK_VIEW_BYTES,
               "version 5 adds the view segment to the version 4 fixed part");
_Static_assert(D3D12_CACHE_LINK_MAX_VIEWS == D3D12_VINST_MAX_VIEWS,
               "the link block and the view instancing rules share the view limit");
_Static_assert(D3D12_CACHE_LINK_MAX_VARIANTS == D3D12_VINST_MAX_VARIANTS,
               "the link block and the view instancing rules share the variant "
               "limit");
_Static_assert(D3D12_CACHE_LINK_COMPOSITION_MASK ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_MASK,
               "the link block and the pipeline library share the composition "
               "mask");
_Static_assert(D3D12_CACHE_LINK_COMPOSITION_GEOMETRY ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_GEOMETRY &&
               D3D12_CACHE_LINK_COMPOSITION_TESSELLATION ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_TESSELLATION &&
               D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_STREAM_OUTPUT &&
               D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_VIEW_INSTANCING &&
               D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL &&
               D3D12_CACHE_LINK_COMPOSITION_MESH ==
                  D3D12_PIPELINE_LIBRARY_COMPOSITION_MESH,
               "the composition bits match d3d12_pipeline_library.h");
_Static_assert(D3D12_CACHE_LINK_OFF_VIEW_COUNT == 68u &&
               D3D12_CACHE_LINK_OFF_VIEW_LAYERS == 96u,
               "the view segment starts after the version 4 fixed part");
_Static_assert(D3D12_CACHE_LINK_STAGE_TABLE_MAX == 5u,
               "the vertex stage table has at most five stages");

/* 本头按数值写拓扑与细分的取值（不引 DDI 头），这里与同名枚举逐项钉住。 */
_Static_assert(D3D12_CACHE_LINK_TOPOLOGY_UNDEFINED ==
                  (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED,
               "topology type 0 is undefined");
_Static_assert(D3D12_CACHE_LINK_TOPOLOGY_POINT ==
                  (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT,
               "topology type 1 is point");
_Static_assert(D3D12_CACHE_LINK_TOPOLOGY_LINE ==
                  (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_LINE,
               "topology type 2 is line");
_Static_assert(D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE ==
                  (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
               "topology type 3 is triangle");
_Static_assert(D3D12_CACHE_LINK_TOPOLOGY_PATCH ==
                  (uint32_t)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH,
               "topology type 4 is patch");
_Static_assert(D3D12_CACHE_LINK_TESS_DOMAIN_TRI == D3D12_TESS_DOMAIN_TRI &&
                  D3D12_CACHE_LINK_TESS_DOMAIN_QUAD == D3D12_TESS_DOMAIN_QUAD &&
                  D3D12_CACHE_LINK_TESS_DOMAIN_ISOLINE ==
                     D3D12_TESS_DOMAIN_ISOLINE,
               "the tess domain values match d3d12_tess_rules.h");
_Static_assert(D3D12_CACHE_LINK_TESS_PARTITIONING_INTEGER ==
                     D3D12_TESS_PARTITIONING_INTEGER &&
                  D3D12_CACHE_LINK_TESS_PARTITIONING_FRACTIONAL_ODD ==
                     D3D12_TESS_PARTITIONING_FRACTIONAL_ODD &&
                  D3D12_CACHE_LINK_TESS_PARTITIONING_FRACTIONAL_EVEN ==
                     D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN,
               "the tess partitioning values match d3d12_tess_rules.h");
_Static_assert(D3D12_CACHE_LINK_TESS_OUTPUT_POINTS == D3D12_TESS_OUTPUT_POINTS &&
                  D3D12_CACHE_LINK_TESS_OUTPUT_LINE == D3D12_TESS_OUTPUT_LINE &&
                  D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW ==
                     D3D12_TESS_OUTPUT_TRIANGLE_CW &&
                  D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CCW ==
                     D3D12_TESS_OUTPUT_TRIANGLE_CCW,
               "the tess output topology values match d3d12_tess_rules.h");

static int fails;

#define CHECK(cond)                                                           \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                   \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* ---- 期望的字节 -------------------------------- */

static const uint8_t bytes_gs_tri[] = {
   /* 0x00 */ 0x44, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_gs_patch3[] = {
   /* 0x00 */ 0x44, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_tess_patch_consts[] = {
   /* 0x00 */ 0x44, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_tess_fxc[] = {
   /* 0x00 */ 0x44, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_tess_quad_fodd_ccw[] = {
   /* 0x00 */ 0x44, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x04, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_so_vs_position[] = {
   /* 0x00 */ 0x50, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x01, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00,
};

static const uint8_t bytes_gts_so_vs[] = {
   /* 0x00 */ 0x5c, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x02, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00,
   /* 0x50 */ 0x0c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x01, 0x03, 0x00,
};

/* ---- 第 5 版链接块的期望字节 ------------------ */

/* 13 个形状：第 4 版的两个样例换成第 5 版，后 11 个是视图实例化、网格、补空片元段
 * 与规则头 c 例。视图段的字段在前 112 字节全写；有流输出的表项从 112 起。 */
static const uint8_t bytes_v5_gs_patch3[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_so_vs_position[] = {
   /* 0x00 */ 0x7c, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x01, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x70 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x78 */ 0x01, 0x00, 0x04, 0x00,
};

static const uint8_t bytes_v5_vinst_two[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_vinst_mask[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_vinst_vp[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_vinst_gs[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_vinst_tess[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_vinst_samelayer[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_rules_c_masked[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x55, 0x00, 0x00, 0x00, 0x10, 0x32, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x01, 0x02, 0x03, 0x01, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x04, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_vi_mesh[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_ms_tri[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_as_ms[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t bytes_v5_dbt_occlusion[] = {
   /* 0x00 */ 0x70, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   /* 0x08 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x10 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x18 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x20 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x28 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x30 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x38 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x40 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x48 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x50 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x58 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x60 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   /* 0x68 */ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* ---- 用例的链接块 -------------------------------------------------------- */

static void
link_init(struct d3d12_cache_link *link)
{
   memset(link, 0, sizeof(*link));
}

static void
set_item(struct d3d12_cache_link_so_item *item, uint32_t offset, uint16_t index,
         uint8_t buffer, uint8_t stream, uint8_t target, uint8_t first,
         uint8_t count)
{
   item->offset = offset;
   item->index = index;
   item->buffer = buffer;
   item->stream = stream;
   item->target = target;
   item->first_component = first;
   item->count = count;
}

/* 只有几何段，普通三角形：拓扑为三角形，没有补丁控制点数。 */
static void
build_gs_tri(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
}

/* 只有几何段，输入补丁 3 个控制点。 */
static void
build_gs_patch3(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
   link->geometry_patch_vertices = 3;
}

/* 细分：三角域、整数划分、顺时针、3 进 3 出。 */
static void
build_tess_patch_consts(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
   link->hull_input_control_points = 3;
   link->tess_output_control_points = 3;
   link->tess_domain = D3D12_CACHE_LINK_TESS_DOMAIN_TRI;
   link->tess_partitioning = D3D12_CACHE_LINK_TESS_PARTITIONING_INTEGER;
   link->tess_output_topology = D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW;
}

/* 开发板实测的 fxc 外壳：四边形域、整数划分、顺时针、4 进 4 出。 */
static void
build_tess_fxc(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
   link->hull_input_control_points = 4;
   link->tess_output_control_points = 4;
   link->tess_domain = D3D12_CACHE_LINK_TESS_DOMAIN_QUAD;
   link->tess_partitioning = D3D12_CACHE_LINK_TESS_PARTITIONING_INTEGER;
   link->tess_output_topology = D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW;
}

/* 细分：四边形域、分数奇、逆时针、4 进 4 出。 */
static void
build_tess_quad_fodd_ccw(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
   link->hull_input_control_points = 4;
   link->tess_output_control_points = 4;
   link->tess_domain = D3D12_CACHE_LINK_TESS_DOMAIN_QUAD;
   link->tess_partitioning = D3D12_CACHE_LINK_TESS_PARTITIONING_FRACTIONAL_ODD;
   link->tess_output_topology = D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CCW;
}

/* 流输出加在顶点段：位置 0 的 xyzw 进缓冲 0，步长 16，RasterizedStream 0。 */
static void
build_so_vs_position(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   link->stream_output_stage = D3D12_CACHE_LINK_SO_STAGE_VERTEX;
   link->rasterized_stream = 0;
   link->so_item_count = 1;
   link->so_strides[0] = 16;
   set_item(&link->so_items[0], 0, 0, 0, 0, D3D12_SO_TARGET_POSITION, 0, 4);
}

/* 流输出表两项：位置 xy 与普通输出 yzw，步长 24。 */
static void
build_gts_so_vs(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   link->stream_output_stage = D3D12_CACHE_LINK_SO_STAGE_VERTEX;
   link->rasterized_stream = 0;
   link->so_item_count = 2;
   link->so_strides[0] = 24;
   set_item(&link->so_items[0], 0, 0, 0, 0, D3D12_SO_TARGET_POSITION, 0, 2);
   set_item(&link->so_items[1], 12, 1, 0, 0, D3D12_SO_TARGET_GENERIC, 1, 3);
}

struct link_case {
   const char *name;
   void (*build)(struct d3d12_cache_link *link);
   bool has_geometry;
   bool has_tessellation;
   bool has_stream_output;
   const uint8_t *bytes;
   size_t bytes_len;
};

static const struct link_case link_cases[] = {
   { "gs_tri", build_gs_tri, true, false, false, bytes_gs_tri,
     sizeof(bytes_gs_tri) },
   { "gs_patch3", build_gs_patch3, true, false, false, bytes_gs_patch3,
     sizeof(bytes_gs_patch3) },
   { "tess_patch_consts", build_tess_patch_consts, false, true, false,
     bytes_tess_patch_consts, sizeof(bytes_tess_patch_consts) },
   { "tess_fxc", build_tess_fxc, false, true, false, bytes_tess_fxc,
     sizeof(bytes_tess_fxc) },
   { "tess_quad_fodd_ccw", build_tess_quad_fodd_ccw, false, true, false,
     bytes_tess_quad_fodd_ccw, sizeof(bytes_tess_quad_fodd_ccw) },
   { "so_vs_position", build_so_vs_position, false, false, true,
     bytes_so_vs_position, sizeof(bytes_so_vs_position) },
   { "gts_so_vs", build_gts_so_vs, false, false, true, bytes_gts_so_vs,
     sizeof(bytes_gts_so_vs) },
};

/* ---- 第 5 版的用例 -------------------------------------------------------- */

/* 视图实例化段：逐个字段写，其余保持 link_init 的清零。 */
static void
set_view_segment(struct d3d12_cache_link *link, uint32_t view_count,
                 uint32_t mask_enabled, uint32_t per_view, uint32_t layer_mask,
                 uint32_t view_ids, uint32_t viewports, uint32_t viewport_output,
                 uint32_t layer0, uint32_t layer1, uint32_t layer2,
                 uint32_t layer3)
{
   link->view_count = view_count;
   link->mask_enabled = mask_enabled;
   link->per_view = per_view;
   link->layer_mask = layer_mask;
   link->view_index_to_view_id = view_ids;
   link->view_id_to_viewport = viewports;
   link->viewport_output = viewport_output;
   link->view_layers[0] = layer0;
   link->view_layers[1] = layer1;
   link->view_layers[2] = layer2;
   link->view_layers[3] = layer3;
}

/* 下面八个形状的位置表是开发板实测（rk3588gpu-win/docs/d3d12/cmd-12x/view-instancing/
 * testing.md，探针 -x12 交给驱动的值）；vi_mesh 取 d3d12probe_mesh.h 的坐标系
 * （两个视图、层 0 与 1）。 */

static void
build_v5_gs_patch3(struct d3d12_cache_link *link)
{
   build_gs_patch3(link);
}

static void
build_v5_so_vs_position(struct d3d12_cache_link *link)
{
   build_so_vs_position(link);
}

/* 两个视图、层 0 与 1、不带掩码标志：编出一份。 */
static void
build_v5_vinst_two(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   set_view_segment(link, 2, 0, 0, 0x3, 0x4, 0, 0, 0, 1, 0, 0);
}

/* 同上，带 ENABLE_VIEW_INSTANCE_MASKING：层掩码两个位的三个非空子集，编出三份。 */
static void
build_v5_vinst_mask(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   set_view_segment(link, 2, 1, 0, 0x3, 0x4, 0, 0, 0, 1, 0, 0);
}

/* 两个视图的视口号 0、1：视口表 0x100，写视口号。 */
static void
build_v5_vinst_vp(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   set_view_segment(link, 2, 0, 0, 0x3, 0x4, 0x100, 1, 0, 1, 0, 0);
}

/* 有几何段：物理设备不报 multiviewGeometryShader，走逐视图展开，编出三份。 */
static void
build_v5_vinst_gs(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   set_view_segment(link, 2, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0);
}

/* 有细分：物理设备不报 multiviewTessellationShader，走逐视图展开，编出三份。
 * 细分三项取翻译结果的示意值（三角域、整数划分、顺时针三角、3 进 3 出）。 */
static void
build_v5_vinst_tess(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
   link->hull_input_control_points = 3;
   link->tess_output_control_points = 3;
   link->tess_domain = D3D12_CACHE_LINK_TESS_DOMAIN_TRI;
   link->tess_partitioning = D3D12_CACHE_LINK_TESS_PARTITIONING_INTEGER;
   link->tess_output_topology = D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW;
   set_view_segment(link, 2, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0);
}

/* 两个视图同层 0：Vulkan 多视图表达不了，走逐视图展开，层号 0 不另编，共两份。 */
static void
build_v5_vinst_samelayer(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   set_view_segment(link, 2, 0, 1, 0, 0, 0x100, 1, 0, 0, 0, 0);
}

/* 规则头单测的 c 例：四个视图、层 0/2/4/6、视口 0～3、带掩码标志。 */
static void
build_v5_rules_c_masked(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   set_view_segment(link, 4, 1, 0, 0x55, 0x3210, 0x03020100, 1, 0, 2, 4, 6);
}

/* 网格段加两个视图（层 0 与 1）：网格管线不读拓扑类型，链接块写 0。 */
static void
build_v5_vi_mesh(struct d3d12_cache_link *link)
{
   link_init(link);
   set_view_segment(link, 2, 0, 0, 0x3, 0x4, 0, 0, 0, 1, 0, 0);
}

static void
build_v5_ms_tri(struct d3d12_cache_link *link)
{
   link_init(link);
}

static void
build_v5_as_ms(struct d3d12_cache_link *link)
{
   link_init(link);
}

/* 开发板实测的 dbt_occlusion：深度范围测试补出空片元段，没有视图实例化。 */
static void
build_v5_dbt_occlusion(struct d3d12_cache_link *link)
{
   link_init(link);
   link->topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
}

struct link_case_v5 {
   const char *name;
   void (*build)(struct d3d12_cache_link *link);
   unsigned composition;
   unsigned variants;
   const uint8_t *bytes;
   size_t bytes_len;
};

static const struct link_case_v5 link_cases_v5[] = {
   { "gs_patch3", build_v5_gs_patch3,
     D3D12_CACHE_LINK_COMPOSITION_GEOMETRY, 1, bytes_v5_gs_patch3,
     sizeof(bytes_v5_gs_patch3) },
   { "so_vs_position", build_v5_so_vs_position,
     D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT, 1, bytes_v5_so_vs_position,
     sizeof(bytes_v5_so_vs_position) },
   { "vinst_two", build_v5_vinst_two,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 1, bytes_v5_vinst_two,
     sizeof(bytes_v5_vinst_two) },
   { "vinst_mask", build_v5_vinst_mask,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3, bytes_v5_vinst_mask,
     sizeof(bytes_v5_vinst_mask) },
   { "vinst_vp", build_v5_vinst_vp,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 1, bytes_v5_vinst_vp,
     sizeof(bytes_v5_vinst_vp) },
   { "vinst_gs", build_v5_vinst_gs,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
        D3D12_CACHE_LINK_COMPOSITION_GEOMETRY, 3, bytes_v5_vinst_gs,
     sizeof(bytes_v5_vinst_gs) },
   { "vinst_tess", build_v5_vinst_tess,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
        D3D12_CACHE_LINK_COMPOSITION_TESSELLATION, 3, bytes_v5_vinst_tess,
     sizeof(bytes_v5_vinst_tess) },
   { "vinst_samelayer", build_v5_vinst_samelayer,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 2, bytes_v5_vinst_samelayer,
     sizeof(bytes_v5_vinst_samelayer) },
   { "rules_c_masked", build_v5_rules_c_masked,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 15, bytes_v5_rules_c_masked,
     sizeof(bytes_v5_rules_c_masked) },
   { "vi_mesh", build_v5_vi_mesh,
     D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
        D3D12_CACHE_LINK_COMPOSITION_MESH, 1, bytes_v5_vi_mesh,
     sizeof(bytes_v5_vi_mesh) },
   { "ms_tri", build_v5_ms_tri, D3D12_CACHE_LINK_COMPOSITION_MESH, 1,
     bytes_v5_ms_tri, sizeof(bytes_v5_ms_tri) },
   { "as_ms", build_v5_as_ms, D3D12_CACHE_LINK_COMPOSITION_MESH, 1,
     bytes_v5_as_ms, sizeof(bytes_v5_as_ms) },
   { "dbt_occlusion", build_v5_dbt_occlusion,
     D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL, 1,
     bytes_v5_dbt_occlusion, sizeof(bytes_v5_dbt_occlusion) },
};

/* ---- 写出与往返 ---------------------------------------------------------- */

static void
case_write_and_roundtrip(void)
{
   uint8_t buf[128];
   struct d3d12_cache_link link, back;
   const char *field;
   size_t used;
   unsigned c_idx, i, len;
   bool untouched;

   for (c_idx = 0; c_idx < sizeof(link_cases) / sizeof(link_cases[0]); c_idx++) {
      const struct link_case *c = &link_cases[c_idx];

      c->build(&link);

      /* 长度：68 + 12n。 */
      if (d3d12_cache_link_bytes(&link) != c->bytes_len) {
         fprintf(stderr, "FAIL: %s: link bytes %u, expected %u\n", c->name,
                 d3d12_cache_link_bytes(&link), (unsigned)c->bytes_len);
         fails++;
      }

      /* 写出与期望值逐字节相同。 */
      memset(buf, 0xAA, sizeof(buf));
      len = d3d12_cache_link_write(&link, buf, sizeof(buf));
      if (len != c->bytes_len || memcmp(buf, c->bytes, c->bytes_len) != 0) {
         fprintf(stderr, "FAIL: %s: written bytes differ (len %u, expected %u)\n",
                 c->name, len, (unsigned)c->bytes_len);
         fails++;
      }

      /* cap 比所需少 1：返回 0，一个字节也不写。 */
      memset(buf, 0xAA, sizeof(buf));
      if (d3d12_cache_link_write(&link, buf, c->bytes_len - 1) != 0) {
         fprintf(stderr, "FAIL: %s: write with a short cap succeeded\n", c->name);
         fails++;
      }
      untouched = true;
      for (i = 0; i < c->bytes_len; i++)
         untouched = untouched && buf[i] == 0xAA;
      if (!untouched) {
         fprintf(stderr, "FAIL: %s: write with a short cap touched the buffer\n",
                 c->name);
         fails++;
      }

      /* 往返：结构逐字段相同，used 等于块长。 */
      memset(&back, 0, sizeof(back));
      used = 0;
      field = NULL;
      if (!d3d12_cache_link_read(c->bytes, c->bytes_len, c->has_geometry,
                                 c->has_tessellation, c->has_stream_output,
                                 &back, &used, &field)) {
         fprintf(stderr, "FAIL: %s: read rejected (%s)\n", c->name,
                 field ? field : "NULL");
         fails++;
      } else if (field != NULL || used != c->bytes_len ||
                 memcmp(&link, &back, sizeof(link)) != 0) {
         fprintf(stderr, "FAIL: %s: round trip differs (field %s, used %u)\n",
                 c->name, field ? field : "NULL", (unsigned)used);
         fails++;
      }
   }
}

/* ---- 第 5 版的写出与往返 -------------------------------------------------- */

static void
case_v5_write_and_roundtrip(void)
{
   uint8_t buf[256];
   struct d3d12_cache_link link, back;
   const char *field;
   size_t used;
   unsigned c_idx, i, len;
   bool untouched;

   for (c_idx = 0;
        c_idx < sizeof(link_cases_v5) / sizeof(link_cases_v5[0]); c_idx++) {
      const struct link_case_v5 *c = &link_cases_v5[c_idx];

      c->build(&link);

      /* 长度：112 + 12n。 */
      if (d3d12_cache_link_bytes_v5(&link) != c->bytes_len) {
         fprintf(stderr, "FAIL: %s: v5 link bytes %u, expected %u\n", c->name,
                 d3d12_cache_link_bytes_v5(&link), (unsigned)c->bytes_len);
         fails++;
      }

      /* 写出与期望值逐字节相同。 */
      memset(buf, 0xAA, sizeof(buf));
      len = d3d12_cache_link_write_v5(&link, buf, sizeof(buf));
      if (len != c->bytes_len || memcmp(buf, c->bytes, c->bytes_len) != 0) {
         fprintf(stderr, "FAIL: %s: v5 written bytes differ (len %u, expected "
                 "%u)\n", c->name, len, (unsigned)c->bytes_len);
         fails++;
      }

      /* cap 比所需少 1：返回 0，一个字节也不写。 */
      memset(buf, 0xAA, sizeof(buf));
      if (d3d12_cache_link_write_v5(&link, buf, c->bytes_len - 1) != 0) {
         fprintf(stderr, "FAIL: %s: v5 write with a short cap succeeded\n",
                 c->name);
         fails++;
      }
      untouched = true;
      for (i = 0; i < c->bytes_len; i++)
         untouched = untouched && buf[i] == 0xAA;
      if (!untouched) {
         fprintf(stderr, "FAIL: %s: v5 write with a short cap touched the "
                 "buffer\n", c->name);
         fails++;
      }

      /* 往返：结构逐字段相同，used 等于块长，按视图段算的份数等于期望值。 */
      memset(&back, 0, sizeof(back));
      used = 0;
      field = NULL;
      if (!d3d12_cache_link_read_v5(c->bytes, c->bytes_len, c->composition,
                                    c->variants, &back, &used, &field)) {
         fprintf(stderr, "FAIL: %s: v5 read rejected (%s)\n", c->name,
                 field ? field : "NULL");
         fails++;
      } else if (field != NULL || used != c->bytes_len ||
                 memcmp(&link, &back, sizeof(link)) != 0) {
         fprintf(stderr, "FAIL: %s: v5 round trip differs (field %s, used "
                 "%u)\n", c->name, field ? field : "NULL", (unsigned)used);
         fails++;
      }
      if (d3d12_cache_link_view_variants(&link) != c->variants) {
         fprintf(stderr, "FAIL: %s: %u variants from the view segment, "
                 "expected %u\n", c->name,
                 d3d12_cache_link_view_variants(&link), c->variants);
         fails++;
      }
   }
}

/* ---- 读校验 -------------------------------------------------------------- */

/* 读校验可用的最长块：68 + 12 * 513，够放"表项数 513"的变形。 */
static uint8_t scratch[D3D12_CACHE_LINK_FIXED_BYTES +
                       D3D12_CACHE_LINK_ITEM_BYTES *
                          (D3D12_CACHE_LINK_MAX_ITEMS + 1)];

static void
expect_read(const char *what, const uint8_t *src, size_t avail, bool has_geometry,
            bool has_tessellation, bool has_stream_output, const char *want)
{
   struct d3d12_cache_link out;
   const char *field = NULL;
   size_t used = 0;
   bool ok;

   memset(&out, 0, sizeof(out));
   ok = d3d12_cache_link_read(src, avail, has_geometry, has_tessellation,
                              has_stream_output, &out, &used, &field);

   if (strcmp(want, "ok") == 0) {
      if (!ok || field != NULL || used != avail) {
         fprintf(stderr, "FAIL: %s: expected ok, got %s (used %u of %u)\n", what,
                 ok ? (field ? field : "ok") : (field ? field : "NULL"),
                 (unsigned)used, (unsigned)avail);
         fails++;
      }
   } else if (ok || field == NULL || strcmp(field, want) != 0) {
      fprintf(stderr, "FAIL: %s: expected \"%s\", got %s\n", what, want,
              ok ? "ok" : (field ? field : "NULL"));
      fails++;
   }
}

static void
expect_link_field(const char *what, const struct d3d12_cache_link *link,
                  bool has_geometry, bool has_tessellation,
                  bool has_stream_output, const char *want)
{
   const unsigned len = d3d12_cache_link_write(link, scratch, sizeof(scratch));

   expect_read(what, scratch, len, has_geometry, has_tessellation,
               has_stream_output, want);
}

static void
case_read_checks(void)
{
   struct d3d12_cache_link base, m;
   unsigned len;

   /* 1. 拓扑 UNDEFINED（"未定"）：第 4 版的入口仍要求 1～4（拓扑 0 的管线状态
    * 存得进、读不回；第 5 版的入口按新规则接受，见第 5 版的读校验）。 */
   build_gs_patch3(&base);
   m = base;
   m.topology_type = D3D12_CACHE_LINK_TOPOLOGY_UNDEFINED;
   expect_link_field("topology undefined", &m, true, false, false,
                     D3D12_CACHE_LINK_FIELD_TOPOLOGY);

   /* 2. 带细分而拓扑不是补丁。 */
   build_tess_patch_consts(&base);
   m = base;
   m.topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   expect_link_field("tess topology not patch", &m, false, true, false,
                     D3D12_CACHE_LINK_FIELD_TOPOLOGY);

   /* 3. 域 UNSPECIFIED（"未定"）。 */
   m = base;
   m.tess_domain = 0;
   expect_link_field("tess domain unspecified", &m, false, true, false,
                     D3D12_CACHE_LINK_FIELD_TESS_DOMAIN);

   /* 4. 划分 UNSPECIFIED：未命中路径不拒绝，读校验接受。 */
   m = base;
   m.tess_partitioning = 0;
   expect_link_field("tess partitioning unspecified", &m, false, true, false,
                     "ok");

   /* 5. 划分越界。 */
   m = base;
   m.tess_partitioning = 4;
   expect_link_field("tess partitioning 4", &m, false, true, false,
                     D3D12_CACHE_LINK_FIELD_TESS_PARTITIONING);

   /* 6. 输出拓扑 UNSPECIFIED（"未定"）。 */
   m = base;
   m.tess_output_topology = 0;
   expect_link_field("tess output topology unspecified", &m, false, true, false,
                     D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_TOPOLOGY);

   /* 7. 输出线配三角域。 */
   m = base;
   m.tess_output_topology = D3D12_CACHE_LINK_TESS_OUTPUT_LINE;
   expect_link_field("tess output line with a triangle domain", &m, false, true,
                     false, D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_TOPOLOGY);

   /* 8. 外壳输入控制点数为 0。 */
   m = base;
   m.hull_input_control_points = 0;
   expect_link_field("hull input control points 0", &m, false, true, false,
                     D3D12_CACHE_LINK_FIELD_HULL_INPUT_CONTROL_POINTS);

   /* 9. 输出控制点数越界。 */
   m = base;
   m.tess_output_control_points = 33;
   expect_link_field("tess output control points 33", &m, false, true, false,
                     D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_CONTROL_POINTS);

   /* 10. 只有几何段：补丁控制点数非 0 而拓扑不是补丁。 */
   build_gs_tri(&base);
   m = base;
   m.geometry_patch_vertices = 3;
   expect_link_field("geometry patch with a triangle topology", &m, true, false,
                     false, D3D12_CACHE_LINK_FIELD_GEOMETRY_PATCH);

   /* 11. 只有几何段：拓扑是补丁而补丁控制点数为 0。 */
   link_init(&m);
   m.topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
   expect_link_field("patch topology without patch vertices", &m, true, false,
                     false, D3D12_CACHE_LINK_FIELD_GEOMETRY_PATCH);

   /* 12. 只有几何段：补丁控制点数越界。 */
   build_gs_patch3(&base);
   m = base;
   m.geometry_patch_vertices = 33;
   expect_link_field("geometry patch control points 33", &m, true, false, false,
                     D3D12_CACHE_LINK_FIELD_GEOMETRY_PATCH);

   /* 13. 没有细分而域非 0。 */
   link_init(&m);
   m.topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;
   m.tess_domain = D3D12_CACHE_LINK_TESS_DOMAIN_TRI;
   expect_link_field("tess field without tessellation", &m, true, false, false,
                     D3D12_CACHE_LINK_FIELD_TESS_WITHOUT_TESSELLATION);

   /* 14. RasterizedStream 取 D3D12_SO_NO_RASTERIZED_STREAM（"未指定光栅化流"）：
    * 有流输出接受。 */
   build_so_vs_position(&base);
   m = base;
   m.rasterized_stream = D3D12_CACHE_LINK_NO_RASTERIZED_STREAM;
   expect_link_field("no rasterized stream accepted", &m, false, false, true,
                     "ok");

   /* 15. RasterizedStream 为 4。 */
   m = base;
   m.rasterized_stream = 4;
   expect_link_field("rasterized stream 4", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_RASTERIZED_STREAM);

   /* 16. 没有几何段而源阶段是几何。 */
   m = base;
   m.stream_output_stage = D3D12_CACHE_LINK_SO_STAGE_GEOMETRY;
   expect_link_field("stream output source stage", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_SO_SOURCE_STAGE);

   /* 17. 有流输出而表项数为 0。 */
   m = base;
   m.so_item_count = 0;
   expect_link_field("stream output without items", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT);

   /* 18. 表项数 513：上限在按表项数算长度之前判。长度字段同步写成 68 + 12n，
    * 后面补 0。 */
   len = d3d12_cache_link_write(&base, scratch, sizeof(scratch));
   {
      const unsigned big = D3D12_CACHE_LINK_FIXED_BYTES +
                           D3D12_CACHE_LINK_ITEM_BYTES * 513u;

      memset(scratch + len, 0, big - len);
      d3d12_cache_write_u32(scratch + 0, big);
      d3d12_cache_write_u32(scratch + 40, 513u);
      expect_read("stream output item count 513", scratch, big, false, false,
                  true, D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT);
   }

   /* 19. 步长 2049。 */
   m = base;
   m.so_strides[0] = 2049;
   expect_link_field("stream output stride 2049", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_SO_STRIDE);

   /* 20. 裁剪与剔除个数之和超过 8。 */
   m = base;
   m.clip_distance_count = 5;
   m.cull_distance_count = 4;
   expect_link_field("clip and cull count 9", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_CLIP_CULL_COUNT);

   /* 21. 两个个数各 4，和等于上限 8：接受。开发板实测的两个个数都是 0（
    * build_so_vs_position 的链接块，第 60、64 字节为 0），上限本身另取一例。 */
   m = base;
   m.clip_distance_count = 4;
   m.cull_distance_count = 4;
   expect_link_field("clip and cull count 8 accepted", &m, false, false, true,
                     "ok");

   /* 22. 单项超过上限：裁剪 9、剔除 0，和仍在 32 位之内。 */
   m = base;
   m.clip_distance_count = 9;
   m.cull_distance_count = 0;
   expect_link_field("clip distance count 9", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_CLIP_CULL_COUNT);

   /* 23. 两个个数都取接近 UINT32_MAX 的值，和按 32 位相加回绕到 1：只判和时接受，
    * 分项判后拒绝。 */
   m = base;
   m.clip_distance_count = UINT32_MAX;
   m.cull_distance_count = 2;
   expect_link_field("clip and cull counts that wrap to 1", &m, false, false,
                     true, D3D12_CACHE_LINK_FIELD_CLIP_CULL_COUNT);

   /* 24. 回绕落在剔除一侧：2 + (UINT32_MAX - 1) 按 32 位为 0。 */
   m = base;
   m.clip_distance_count = 2;
   m.cull_distance_count = UINT32_MAX - 1u;
   expect_link_field("cull and clip counts that wrap to 0", &m, false, false,
                     true, D3D12_CACHE_LINK_FIELD_CLIP_CULL_COUNT);

   /* 25. 表项目标越界。 */
   m = base;
   m.so_items[0].target = 7;
   expect_link_field("stream output item target 7", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_SO_ITEM);

   /* 26. 表项分量段越界：first 3 + count 2 > 4。 */
   m = base;
   m.so_items[0].first_component = 3;
   m.so_items[0].count = 2;
   expect_link_field("stream output item components", &m, false, false, true,
                     D3D12_CACHE_LINK_FIELD_SO_ITEM);

   /* 27. 表项保留字节非 0：改的是写出的字节，结构里没有这一项。 */
   len = d3d12_cache_link_write(&base, scratch, sizeof(scratch));
   scratch[D3D12_CACHE_LINK_FIXED_BYTES + 11] = 1;
   expect_read("stream output item reserved byte", scratch, len, false, false,
               true, D3D12_CACHE_LINK_FIELD_SO_ITEM);

   /* 28. 没有流输出而 RasterizedStream 非 0。 */
   build_gs_tri(&base);
   m = base;
   m.rasterized_stream = D3D12_CACHE_LINK_NO_RASTERIZED_STREAM;
   expect_link_field("stream output field without stream output", &m, true,
                     false, false, D3D12_CACHE_LINK_FIELD_SO_WITHOUT_SO);

   /* 29. 长度字段比实际多 1。 */
   build_so_vs_position(&base);
   len = d3d12_cache_link_write(&base, scratch, sizeof(scratch));
   d3d12_cache_write_u32(scratch + 0, len + 1);
   expect_read("link block length plus one", scratch, len, false, false, true,
               D3D12_CACHE_LINK_FIELD_LENGTH);

   /* 30. 截成 67 字节：不足固定部分。 */
   len = d3d12_cache_link_write(&base, scratch, sizeof(scratch));
   expect_read("link block truncated to 67", scratch, 67, false, false, true,
               D3D12_CACHE_LINK_FIELD_LENGTH);

   /* 31. 截掉最后 1 字节：长度字段超出剩余字节。 */
   expect_read("link block truncated to 79", scratch, len - 1, false, false,
               true, D3D12_CACHE_LINK_FIELD_LENGTH);
}

/* ---- 第 5 版的读校验 ------------------------------------------------------ */

/* 按用例名写出一份第 5 版链接块，返回字节数；名字不在表里时记一次失败并返回 0。 */
static unsigned
write_v5_case(const char *name, uint8_t *dst, size_t cap)
{
   unsigned i;

   for (i = 0; i < sizeof(link_cases_v5) / sizeof(link_cases_v5[0]); i++) {
      if (strcmp(link_cases_v5[i].name, name) == 0) {
         struct d3d12_cache_link link;

         link_cases_v5[i].build(&link);
         return d3d12_cache_link_write_v5(&link, dst, cap);
      }
   }
   fprintf(stderr, "FAIL: write_v5_case: no case named \"%s\"\n", name);
   fails++;
   return 0;
}

static void
expect_v5_read(const char *what, const uint8_t *src, size_t avail,
               unsigned composition, unsigned variants, const char *want)
{
   struct d3d12_cache_link out;
   const char *field = NULL;
   size_t used = 0;
   bool ok;

   memset(&out, 0, sizeof(out));
   ok = d3d12_cache_link_read_v5(src, avail, composition, variants, &out, &used,
                                 &field);

   if (strcmp(want, "ok") == 0) {
      if (!ok || field != NULL || used != avail) {
         fprintf(stderr, "FAIL: %s: expected ok, got %s (used %u of %u)\n", what,
                 ok ? (field ? field : "ok") : (field ? field : "NULL"),
                 (unsigned)used, (unsigned)avail);
         fails++;
      }
   } else if (ok || field == NULL || strcmp(field, want) != 0) {
      fprintf(stderr, "FAIL: %s: expected \"%s\", got %s\n", what, want,
              ok ? "ok" : (field ? field : "NULL"));
      fails++;
   }
}

/* 25 个变形。变体数是条目头交给驱动的那一份：条目头
 * 的变体数不在链接块里，由调用方按条目头给出。 */
static void
case_v5_read_checks(void)
{
   uint8_t *b = scratch;
   unsigned len;

   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   expect_v5_read("vinst_mask unchanged", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3, "ok");

   len = write_v5_case("vinst_gs", b, sizeof(scratch));
   expect_v5_read("vinst_gs unchanged", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
                     D3D12_CACHE_LINK_COMPOSITION_GEOMETRY, 3, "ok");

   len = write_v5_case("vi_mesh", b, sizeof(scratch));
   expect_v5_read("vi_mesh unchanged", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
                     D3D12_CACHE_LINK_COMPOSITION_MESH, 1, "ok");

   /* 视图数 0 与 5。 */
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_COUNT, 0);
   expect_v5_read("view count 0", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_COUNT);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_COUNT, 5);
   expect_v5_read("view count 5", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_COUNT);

   /* 标志三项各一个越界值。 */
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_MASK_ENABLED, 2);
   expect_v5_read("mask enabled 2", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_INSTANCING_FLAG);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_PER_VIEW, 2);
   expect_v5_read("per view 2", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_INSTANCING_FLAG);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEWPORT_OUTPUT, 2);
   expect_v5_read("viewport output 2", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_INSTANCING_FLAG);

   /* 层掩码与四种层号变形。 */
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_LAYER_MASK, 0x7);
   expect_v5_read("layer mask 0x7", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_LAYER_MASK);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_LAYERS + 4, 8);
   expect_v5_read("view layer 8", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_LAYER);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_LAYERS + 4, 0);
   expect_v5_read("the same layer for two views", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_LAYER);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_LAYERS + 8, 5);
   expect_v5_read("a layer after the view count", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_LAYER);

   /* 视图号表、视口表与写视口号。 */
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_INDEX, 0x1);
   expect_v5_read("view index table 0x1", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEWPORT_TABLE, 0x10000);
   expect_v5_read("viewport table 0x10000", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEWPORT_TABLE);
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEWPORT_OUTPUT, 1);
   expect_v5_read("viewport output 1 without a viewport table", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_VIEWPORT_OUTPUT);

   /* 逐视图展开时的层掩码非 0。 */
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_PER_VIEW, 1);
   expect_v5_read("per view with a layer mask", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 3,
                  D3D12_CACHE_LINK_FIELD_LAYER_MASK);

   /* 逐视图展开的 vinst_gs：视图号表非 0。 */
   len = write_v5_case("vinst_gs", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_INDEX, 0x4);
   expect_v5_read("vinst_gs view index table 0x4", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
                     D3D12_CACHE_LINK_COMPOSITION_GEOMETRY, 3,
                  D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE);

   /* 网格管线不许逐视图展开。 */
   len = write_v5_case("vi_mesh", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_PER_VIEW, 1);
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_LAYER_MASK, 0);
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_INDEX, 0);
   expect_v5_read("vi_mesh per view 1", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
                     D3D12_CACHE_LINK_COMPOSITION_MESH, 2,
                  D3D12_CACHE_LINK_FIELD_PER_VIEW);

   /* 条目头的变体数与视图段算出的份数不符。 */
   len = write_v5_case("vinst_mask", b, sizeof(scratch));
   expect_v5_read("vinst_mask with 2 variants", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING, 2,
                  D3D12_CACHE_LINK_FIELD_VARIANT_COUNT);
   len = write_v5_case("vinst_gs", b, sizeof(scratch));
   expect_v5_read("vinst_gs with 2 variants", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
                     D3D12_CACHE_LINK_COMPOSITION_GEOMETRY, 2,
                  D3D12_CACHE_LINK_FIELD_VARIANT_COUNT);

   /* 不带 0x8：视图段须全 0，条目头变体数须为 1。 */
   len = write_v5_case("dbt_occlusion", b, sizeof(scratch));
   d3d12_cache_write_u32(b + D3D12_CACHE_LINK_OFF_VIEW_COUNT, 2);
   expect_v5_read("view fields without view instancing", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL, 1,
                  D3D12_CACHE_LINK_FIELD_VIEW_WITHOUT_VIEW_INSTANCING);
   len = write_v5_case("dbt_occlusion", b, sizeof(scratch));
   expect_v5_read("no view instancing with 2 variants", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL, 2,
                  D3D12_CACHE_LINK_FIELD_VARIANT_COUNT);

   /* 拓扑规则：网格必须 0；顶点管线接受 UNDEFINED（0）；细分必须 4。 */
   len = write_v5_case("vi_mesh", b, sizeof(scratch));
   d3d12_cache_write_u32(b + 4, D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE);
   expect_v5_read("mesh with topology 3", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING |
                     D3D12_CACHE_LINK_COMPOSITION_MESH, 1,
                  D3D12_CACHE_LINK_FIELD_TOPOLOGY);
   len = write_v5_case("dbt_occlusion", b, sizeof(scratch));
   d3d12_cache_write_u32(b + 4, D3D12_CACHE_LINK_TOPOLOGY_UNDEFINED);
   expect_v5_read("depth bounds with topology undefined", b, len,
                  D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL, 1,
                  "ok");
   {
      struct d3d12_cache_link link;

      link_init(&link);
      link.topology_type = D3D12_CACHE_LINK_TOPOLOGY_PATCH;
      link.hull_input_control_points = 3;
      link.tess_output_control_points = 3;
      link.tess_domain = D3D12_CACHE_LINK_TESS_DOMAIN_TRI;
      link.tess_partitioning = D3D12_CACHE_LINK_TESS_PARTITIONING_INTEGER;
      link.tess_output_topology = D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW;
      len = d3d12_cache_link_write_v5(&link, b, sizeof(scratch));
      d3d12_cache_write_u32(b + 4, D3D12_CACHE_LINK_TOPOLOGY_UNDEFINED);
      expect_v5_read("tessellation with topology undefined", b, len,
                     D3D12_CACHE_LINK_COMPOSITION_TESSELLATION, 1,
                     D3D12_CACHE_LINK_FIELD_TOPOLOGY);
   }
}

/* ---- 比对 ---------------------------------------------------------------- */

static void
expect_compare(const char *what, const struct d3d12_cache_link *request,
               const struct d3d12_cache_link *entry, const char *want)
{
   const char *got = d3d12_cache_link_compare(request, entry);

   if (want == NULL) {
      if (got != NULL) {
         fprintf(stderr, "FAIL: %s: expected equal, got \"%s\"\n", what, got);
         fails++;
      }
   } else if (got == NULL || strcmp(got, want) != 0) {
      fprintf(stderr, "FAIL: %s: expected \"%s\", got %s\n", what, want,
              got ? got : "equal");
      fails++;
   }
}

static void
case_compare(void)
{
   struct d3d12_cache_link entry, request;

   /* 步长 16 改 20。 */
   build_so_vs_position(&entry);
   request = entry;
   request.so_strides[0] = 20;
   expect_compare("stride differs", &request, &entry,
                  D3D12_CACHE_LINK_FIELD_SO_STRIDE);

   /* RasterizedStream 0 改未指定光栅化流。 */
   request = entry;
   request.rasterized_stream = D3D12_CACHE_LINK_NO_RASTERIZED_STREAM;
   expect_compare("rasterized stream differs", &request, &entry,
                  D3D12_CACHE_LINK_FIELD_RASTERIZED_STREAM);

   /* 拓扑三角形改点。 */
   build_gs_tri(&entry);
   request = entry;
   request.topology_type = D3D12_CACHE_LINK_TOPOLOGY_POINT;
   expect_compare("topology differs", &request, &entry,
                  D3D12_CACHE_LINK_FIELD_TOPOLOGY);

   /* 第 2 项的 first 1 改 0。 */
   build_gts_so_vs(&entry);
   request = entry;
   request.so_items[1].first_component = 0;
   expect_compare("item first component differs", &request, &entry,
                  D3D12_CACHE_LINK_FIELD_SO_ITEM);

   /* 少一项。 */
   request = entry;
   request.so_item_count = 1;
   expect_compare("item count differs", &request, &entry,
                  D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT);

   /* 只改派生字段：不比。 */
   build_tess_patch_consts(&entry);
   request = entry;
   request.hull_input_control_points = 4;
   expect_compare("a derived field does not differ", &request, &entry, NULL);

   /* 同一份链接块与反向比对都相等。 */
   expect_compare("identical", &entry, &entry, NULL);
   build_gts_so_vs(&entry);
   request = entry;
   expect_compare("identical with items", &request, &entry, NULL);
   expect_compare("identical reversed", &entry, &request, NULL);
}

/* ---- 第 5 版的比对 -------------------------------------------------------- */

/* 开发板（RK3588）的 PanVK 能力：与 d3d12_vinst_rules_test.c 的缺省能力相同。 */
static struct d3d12_vinst_caps
board_caps(void)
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

static D3D12DDI_VIEW_INSTANCE_LOCATION
vinst_loc(uint32_t viewport, uint32_t layer)
{
   D3D12DDI_VIEW_INSTANCE_LOCATION location;

   location.ViewportArrayIndex = viewport;
   location.RenderTargetArrayIndex = layer;
   return location;
}

/* 按开发板能力算一份计划摘要。 */
static struct d3d12_vinst_state
make_vinst_state(unsigned count,
                 const D3D12DDI_VIEW_INSTANCE_LOCATION *locations,
                 uint32_t flags, bool has_geometry, bool has_tessellation)
{
   struct d3d12_vinst_request request;
   struct d3d12_vinst_plan plan;

   memset(&request, 0, sizeof(request));
   request.view_instance_count = count;
   request.locations = locations;
   request.flags = flags;
   request.has_geometry = has_geometry;
   request.has_tessellation = has_tessellation;
   request.caps = board_caps();
   memset(&plan, 0, sizeof(plan));
   d3d12_vinst_plan_make(&request, &plan);
   if (plan.hr != S_OK) {
      fprintf(stderr, "FAIL: make_vinst_state: plan rejected (%s)\n",
              plan.reject.why ? plan.reject.why : "NULL");
      fails++;
   }
   return plan.state;
}

/* 把计划摘要的视图段填进链接块，其余字段由调用方保持。 */
static void
link_set_view_state(struct d3d12_cache_link *link,
                    const struct d3d12_vinst_state *state)
{
   link->view_count = state->view_count;
   link->mask_enabled = state->mask_enabled ? 1u : 0u;
   link->per_view = state->per_view ? 1u : 0u;
   link->layer_mask = state->layer_mask;
   link->view_index_to_view_id = state->view_index_to_view_id;
   link->view_id_to_viewport = state->view_id_to_viewport;
   link->viewport_output = state->viewport_output ? 1u : 0u;
   memcpy(link->view_layers, state->view_layers,
          sizeof(link->view_layers));
}

static void
expect_v5_compare(const char *what, const struct d3d12_cache_link *request,
                  const struct d3d12_cache_link *entry, const char *want)
{
   const char *got = d3d12_cache_link_compare_v5(request, entry);

   if (want == NULL) {
      if (got != NULL) {
         fprintf(stderr, "FAIL: %s: expected equal, got \"%s\"\n", what, got);
         fails++;
      }
   } else if (got == NULL || strcmp(got, want) != 0) {
      fprintf(stderr, "FAIL: %s: expected \"%s\", got %s\n", what, want,
              got ? got : "equal");
      fails++;
   }
}

/* 八例：条目侧是同一份描述的计划，请求侧换描述。 */
static void
case_v5_compare(void)
{
   struct d3d12_cache_link entry, request;
   struct d3d12_vinst_state state;
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[4];
   struct d3d12_cache_link plain;

   link_init(&plain);
   plain.topology_type = D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE;

   /* 条目 vinst_mask，请求同一描述。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(0, 1);
   state = make_vinst_state(2, locations, 0x1u, false, false);
   entry = plain;
   link_set_view_state(&entry, &state);
   request = entry;
   expect_v5_compare("vinst_mask unchanged", &request, &entry, NULL);

   /* 请求标志 0x21：未知位不进摘要、不进比对。 */
   state = make_vinst_state(2, locations, 0x21u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("unknown flag 0x20 does not differ", &request, &entry,
                     NULL);

   /* 请求不带掩码标志。 */
   state = make_vinst_state(2, locations, 0x0u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("mask flag differs", &request, &entry,
                     D3D12_CACHE_LINK_FIELD_VIEW_INSTANCE_MASKING);

   /* 条目 vinst_two：两个视图、层 0 与 1、不带掩码。 */
   state = make_vinst_state(2, locations, 0x0u, false, false);
   entry = plain;
   link_set_view_state(&entry, &state);

   /* 请求四个视图。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(0, 1);
   locations[2] = vinst_loc(0, 2);
   locations[3] = vinst_loc(0, 3);
   state = make_vinst_state(4, locations, 0x0u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("view count differs", &request, &entry,
                     D3D12_CACHE_LINK_FIELD_VIEW_COUNT);

   /* 请求 vinst_vp：视口号 0、1。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(1, 1);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("viewport table differs", &request, &entry,
                     D3D12_CACHE_LINK_FIELD_VIEWPORT_TABLE);

   /* 请求同层两视图：走逐视图展开。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(1, 0);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("per view differs", &request, &entry,
                     D3D12_CACHE_LINK_FIELD_PER_VIEW);

   /* 请求层 1、0：视图号表不同。 */
   locations[0] = vinst_loc(0, 1);
   locations[1] = vinst_loc(0, 0);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("view index table differs", &request, &entry,
                     D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE);

   /* 请求层 0、2：层掩码不同。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(0, 2);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   request = plain;
   link_set_view_state(&request, &state);
   expect_v5_compare("layer mask differs", &request, &entry,
                     D3D12_CACHE_LINK_FIELD_LAYER_MASK);
}

/* 本头按视图段算的份数与 d3d12_vinst_compiled_variants 对同一输入相等。 */
static void
case_v5_view_variants(void)
{
   D3D12DDI_VIEW_INSTANCE_LOCATION locations[4];
   struct d3d12_vinst_state state;
   struct d3d12_cache_link link;

   /* vinst_two 与 vinst_mask。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(0, 1);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 1u);

   state = make_vinst_state(2, locations, 0x1u, false, false);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 3u);

   /* vinst_vp。 */
   locations[1] = vinst_loc(1, 1);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 1u);

   /* vinst_gs：逐视图展开三份。 */
   locations[1] = vinst_loc(0, 1);
   state = make_vinst_state(2, locations, 0x0u, true, false);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 3u);

   /* vinst_tess：逐视图展开三份。 */
   state = make_vinst_state(2, locations, 0x0u, false, true);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 3u);

   /* vinst_samelayer：同层两份，层号为 0 不另编。 */
   locations[1] = vinst_loc(1, 0);
   state = make_vinst_state(2, locations, 0x0u, false, false);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 2u);

   /* rules_c_masked：四个视图、层 0/2/4/6、带掩码：15 份。 */
   locations[0] = vinst_loc(0, 0);
   locations[1] = vinst_loc(1, 2);
   locations[2] = vinst_loc(2, 4);
   locations[3] = vinst_loc(3, 6);
   state = make_vinst_state(4, locations, 0x1u, false, false);
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 15u);

   /* 不启用视图实例化：1 份。 */
   memset(&state, 0, sizeof(state));
   link_init(&link);
   link_set_view_state(&link, &state);
   CHECK(d3d12_cache_link_view_variants(&link) ==
         d3d12_vinst_compiled_variants(&state));
   CHECK(d3d12_cache_link_view_variants(&link) == 1u);
}

/* ---- 阶段表与存段判定 ---------------------------------------------------- */

/* 第 5 版阶段表的一行：段组成、有无放大段、有无像素段、阶段数与阶段号序列。
 * 48 行全部按同一组公式算出。 */
struct v5_stage_case {
   unsigned composition;
   bool has_task;
   bool has_pixel;
   unsigned count;
   unsigned stages[D3D12_CACHE_LINK_MAX_STAGES];
};

static const struct v5_stage_case v5_stage_cases[] = {
   { 0x00, false, false, 1, { 1 } },
   { 0x00, false, true, 2, { 1, 0 } },
   { 0x01, false, false, 2, { 1, 2 } },
   { 0x01, false, true, 3, { 1, 2, 0 } },
   { 0x02, false, false, 3, { 1, 3, 4 } },
   { 0x02, false, true, 4, { 1, 3, 4, 0 } },
   { 0x03, false, false, 4, { 1, 3, 4, 2 } },
   { 0x03, false, true, 5, { 1, 3, 4, 2, 0 } },
   { 0x04, false, false, 1, { 1 } },
   { 0x04, false, true, 2, { 1, 0 } },
   { 0x05, false, false, 2, { 1, 2 } },
   { 0x05, false, true, 3, { 1, 2, 0 } },
   { 0x06, false, false, 3, { 1, 3, 4 } },
   { 0x06, false, true, 4, { 1, 3, 4, 0 } },
   { 0x07, false, false, 4, { 1, 3, 4, 2 } },
   { 0x07, false, true, 5, { 1, 3, 4, 2, 0 } },
   { 0x08, false, false, 1, { 1 } },
   { 0x08, false, true, 2, { 1, 0 } },
   { 0x09, false, false, 2, { 1, 2 } },
   { 0x09, false, true, 3, { 1, 2, 0 } },
   { 0x0a, false, false, 3, { 1, 3, 4 } },
   { 0x0a, false, true, 4, { 1, 3, 4, 0 } },
   { 0x0b, false, false, 4, { 1, 3, 4, 2 } },
   { 0x0b, false, true, 5, { 1, 3, 4, 2, 0 } },
   { 0x10, false, true, 2, { 1, 0 } },
   { 0x11, false, true, 3, { 1, 2, 0 } },
   { 0x12, false, true, 4, { 1, 3, 4, 0 } },
   { 0x13, false, true, 5, { 1, 3, 4, 2, 0 } },
   { 0x14, false, true, 2, { 1, 0 } },
   { 0x15, false, true, 3, { 1, 2, 0 } },
   { 0x16, false, true, 4, { 1, 3, 4, 0 } },
   { 0x17, false, true, 5, { 1, 3, 4, 2, 0 } },
   { 0x18, false, true, 2, { 1, 0 } },
   { 0x19, false, true, 3, { 1, 2, 0 } },
   { 0x1a, false, true, 4, { 1, 3, 4, 0 } },
   { 0x1b, false, true, 5, { 1, 3, 4, 2, 0 } },
   { 0x20, false, false, 1, { 13 } },
   { 0x20, false, true, 2, { 13, 0 } },
   { 0x20, true, false, 2, { 14, 13 } },
   { 0x20, true, true, 3, { 14, 13, 0 } },
   { 0x28, false, false, 1, { 13 } },
   { 0x28, false, true, 2, { 13, 0 } },
   { 0x28, true, false, 2, { 14, 13 } },
   { 0x28, true, true, 3, { 14, 13, 0 } },
   { 0x30, false, true, 2, { 13, 0 } },
   { 0x30, true, true, 3, { 14, 13, 0 } },
   { 0x38, false, true, 2, { 13, 0 } },
   { 0x38, true, true, 3, { 14, 13, 0 } },
};

/* 段组成 0x00～0x07 的阶段表（顶点系各行；has_pixel
 * 0 / 1）。 */
static const unsigned stage_tables[8][2][D3D12_CACHE_LINK_MAX_STAGES] = {
   { { 1 }, { 1, 0 } },
   { { 1, 2 }, { 1, 2, 0 } },
   { { 1, 3, 4 }, { 1, 3, 4, 0 } },
   { { 1, 3, 4, 2 }, { 1, 3, 4, 2, 0 } },
   { { 1 }, { 1, 0 } },
   { { 1, 2 }, { 1, 2, 0 } },
   { { 1, 3, 4 }, { 1, 3, 4, 0 } },
   { { 1, 3, 4, 2 }, { 1, 3, 4, 2, 0 } },
};

static const unsigned stage_counts[8][2] = {
   { 1, 2 }, { 2, 3 }, { 3, 4 }, { 4, 5 },
   { 1, 2 }, { 2, 3 }, { 3, 4 }, { 4, 5 },
};

static void
case_stage_table(void)
{
   unsigned comp, pixel, i, c;

   /* 段组成检查（第 5 版）：未定义位报“unknown bits”；网格与几何、细分或流输
    * 出同在，以及视图实例化与流输出同在，报“combination”；其余六位取值全合法
    * （视图实例化、补空片元段、网格都按段存）。 */
   CHECK(strcmp(d3d12_cache_library_composition_check(0x40u),
                D3D12_CACHE_LINK_FIELD_COMPOSITION_UNKNOWN_BITS) == 0);
   CHECK(strcmp(d3d12_cache_library_composition_check(0x21u),
                D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION) == 0);
   CHECK(strcmp(d3d12_cache_library_composition_check(0x22u),
                D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION) == 0);
   CHECK(strcmp(d3d12_cache_library_composition_check(0x24u),
                D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION) == 0);
   CHECK(strcmp(d3d12_cache_library_composition_check(0x0cu),
                D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION) == 0);
   CHECK(strcmp(d3d12_cache_library_composition_check(0x2cu),
                D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION) == 0);
   CHECK(d3d12_cache_library_composition_check(0x00u) == NULL);
   for (comp = 0; comp <= D3D12_CACHE_LINK_COMPOSITION_MASK; comp++) {
      const bool combination =
         ((comp & D3D12_CACHE_LINK_COMPOSITION_MESH) != 0 &&
          (comp & (D3D12_CACHE_LINK_COMPOSITION_GEOMETRY |
                   D3D12_CACHE_LINK_COMPOSITION_TESSELLATION |
                   D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT)) != 0) ||
         ((comp & D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING) != 0 &&
          (comp & D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT) != 0);

      if (combination) {
         if (strcmp(d3d12_cache_library_composition_check(comp),
                    D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION) != 0) {
            fprintf(stderr, "FAIL: composition 0x%02x is not rejected as a "
                    "combination\n", comp);
            fails++;
         }
      } else if (d3d12_cache_library_composition_check(comp) != NULL) {
         fprintf(stderr, "FAIL: composition 0x%02x is rejected\n", comp);
         fails++;
      }
   }

   /* 第 5 版阶段表：48 个合法组合逐项与期望值相同。 */
   for (c = 0; c < sizeof(v5_stage_cases) / sizeof(v5_stage_cases[0]); c++) {
      const struct v5_stage_case *want = &v5_stage_cases[c];
      unsigned out[D3D12_CACHE_LINK_MAX_STAGES] = { 0 };
      const unsigned count = d3d12_cache_library_stage_table_v5(
         want->composition, want->has_task, want->has_pixel, out);

      if (count != want->count ||
          memcmp(out, want->stages, count * sizeof(out[0])) != 0) {
         fprintf(stderr, "FAIL: v5 composition 0x%02x task %u pixel %u stage "
                 "table\n", want->composition, want->has_task ? 1 : 0,
                 want->has_pixel ? 1 : 0);
         fails++;
      }
   }

   /* 两个不合法样例由阶段表拒绝：0x10 而末段不是像素；0x00 而首段是放大。 */
   {
      unsigned out[D3D12_CACHE_LINK_MAX_STAGES] = { 0 };

      CHECK(d3d12_cache_library_stage_table_v5(
               D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL, false,
               false, out) == 0u);
      CHECK(d3d12_cache_library_stage_table_v5(0x00u, true, false, out) == 0u);
      CHECK(d3d12_cache_library_stage_table_v5(0x00u, true, true, out) == 0u);
   }

   /* 阶段号次序与期望值逐项相同。 */
   for (comp = 0; comp < 8u; comp++) {
      const bool has_geometry = (comp & 0x1u) != 0;
      const bool has_tessellation = (comp & 0x2u) != 0;

      for (pixel = 0; pixel < 2u; pixel++) {
         unsigned out[D3D12_CACHE_LINK_MAX_STAGES] = { 0 };
         const unsigned count = d3d12_cache_library_stage_table(
            has_geometry, has_tessellation, pixel != 0, out);

         if (count != stage_counts[comp][pixel] ||
             memcmp(out, stage_tables[comp][pixel],
                    count * sizeof(out[0])) != 0) {
            fprintf(stderr, "FAIL: composition 0x%02x pixel %u stage table\n",
                    comp, pixel);
            fails++;
         }
      }

      /* 流输出不单独占一段：只有流输出位（0x04）的阶段表与段组成 0 相同。 */
      if (comp == 0x04u) {
         unsigned out[D3D12_CACHE_LINK_MAX_STAGES] = { 0 };

         CHECK(d3d12_cache_library_stage_table(false, false, true, out) == 2u);
         CHECK(out[0] == D3D12_GFX_SHADER_VERTEX &&
               out[1] == D3D12_GFX_SHADER_PIXEL);
      }
   }

   /* 输出拓扑与域的相容判定与 d3d12_tess_rules.h 同一答案。 */
   for (i = 0; i <= D3D12_TESS_OUTPUT_TRIANGLE_CCW; i++) {
      unsigned domain;

      for (domain = D3D12_TESS_DOMAIN_UNSPECIFIED;
           domain <= D3D12_TESS_DOMAIN_ISOLINE; domain++) {
         const bool ours = d3d12_cache_link_output_matches_domain(i, domain);
         const bool rules = d3d12_tess_output_matches_domain(
            (enum d3d12_tess_output_topology)i, (enum d3d12_tess_domain)domain);

         if (ours != rules) {
            fprintf(stderr, "FAIL: output %u domain %u differs\n", i, domain);
            fails++;
         }
      }
   }

   /* 源阶段：有几何段取几何，否则有细分取域，否则取顶点。 */
   CHECK(d3d12_cache_link_so_source_stage(false, false) ==
         D3D12_CACHE_LINK_SO_STAGE_VERTEX);
   CHECK(d3d12_cache_link_so_source_stage(false, true) ==
         D3D12_CACHE_LINK_SO_STAGE_DOMAIN);
   CHECK(d3d12_cache_link_so_source_stage(true, false) ==
         D3D12_CACHE_LINK_SO_STAGE_GEOMETRY);
   CHECK(d3d12_cache_link_so_source_stage(true, true) ==
         D3D12_CACHE_LINK_SO_STAGE_GEOMETRY);
}

/* ---- 第 5 版的条目校验和 ------------------------------------------------ */

/* 期望值脚本的合成键：逐字节 (fill + 7i) & 0xff，写码流字节数与阶段；码流字节数
 * 为 0 时 ShaderCodeHash 全 0。 */
static void
make_test_key(uint8_t key[D3D12_CACHE_KEY_BYTES], unsigned stage,
              uint64_t code_size, unsigned fill)
{
   unsigned i;

   for (i = 0; i < D3D12_CACHE_KEY_BYTES; i++)
      key[i] = (uint8_t)((fill + i * 7u) & 0xffu);
   d3d12_cache_write_u64(key + D3D12_CACHE_KEY_OFF_CODE_SIZE, code_size);
   if (code_size == 0)
      memset(key + D3D12_CACHE_KEY_OFF_HASH, 0, D3D12_CACHE_HASH_BYTES);
   key[D3D12_CACHE_KEY_OFF_STAGE] = (uint8_t)stage;
}

/* 条目内容的前 24 字节：PipelineIndex、阶段数、段组成、变体数，校验和处先留 0。 */
static size_t
entry_head(uint8_t *buf, uint32_t index, uint32_t stage_count,
           uint32_t composition, uint32_t variants)
{
   d3d12_cache_write_u32(buf + 0, index);
   d3d12_cache_write_u32(buf + 4, stage_count);
   d3d12_cache_write_u32(buf + 8, composition);
   d3d12_cache_write_u32(buf + 12, variants);
   memset(buf + 16, 0, 8);
   return 24;
}

/* 第 0 份的一段：阶段号、保留（0）、字节数、键与载荷。 */
static size_t
entry_first_stage(uint8_t *buf, size_t off, uint32_t stage, const uint8_t *key,
                  const uint8_t *payload, uint64_t size)
{
   d3d12_cache_write_u32(buf + off, stage);
   d3d12_cache_write_u32(buf + off + 4, 0);
   d3d12_cache_write_u64(buf + off + 8, size);
   memcpy(buf + off + 16, key, D3D12_CACHE_KEY_BYTES);
   memcpy(buf + off + 16 + D3D12_CACHE_KEY_BYTES, payload, (size_t)size);
   return off + 16 + D3D12_CACHE_KEY_BYTES + (size_t)size;
}

/* 第 1 份起的一段：阶段号、变体号、字节数与载荷；不重复键。 */
static size_t
entry_next_variant(uint8_t *buf, size_t off, uint32_t stage, uint32_t variant,
                   const uint8_t *payload, uint64_t size)
{
   d3d12_cache_write_u32(buf + off, stage);
   d3d12_cache_write_u32(buf + off + 4, variant);
   d3d12_cache_write_u64(buf + off + 8, size);
   memcpy(buf + off + 16, payload, (size_t)size);
   return off + 16 + (size_t)size;
}

/* 算校验和并回填偏移 16。 */
static uint64_t
entry_seal(uint8_t *buf, size_t len)
{
   const uint64_t checksum = d3d12_cache_link_entry_checksum(buf, len);

   d3d12_cache_write_u64(buf + 16, checksum);
   return checksum;
}

/* 两个向量与三个样例。 */
static void
case_checksum(void)
{
   static uint8_t buf[8192];
   static uint8_t link[D3D12_CACHE_LINK_V5_FIXED_BYTES];
   uint8_t key[D3D12_CACHE_KEY_BYTES];
   unsigned len, i;
   uint64_t checksum;

   /* 两个 FNV-1a 向量。 */
   CHECK(d3d12_cache_link_fnv1a64(NULL, 0) == 0xcbf29ce484222325ull);
   {
      const uint8_t a = 'a';

      CHECK(d3d12_cache_link_fnv1a64(&a, 1) == 0xaf63dc4c8601ec8cull);
   }

   /* 样例 1：PipelineIndex 7、1 段、载荷 01 02 03 04、键按 (0x11 + 7i) & 0xff。 */
   {
      static const uint8_t want_first40[] = {
         0x07, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
         0xb6, 0x49, 0xa9, 0xe3, 0x43, 0xc3, 0x05, 0x98,
         0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      };
      uint8_t bytes4[4] = { 0x01, 0x02, 0x03, 0x04 };

      len = (unsigned)entry_head(buf, 7, 1, 0, 1);
      make_test_key(key, D3D12_CACHE_STAGE_NONE, 848, 0x11);
      len = (unsigned)entry_first_stage(buf, len, D3D12_CACHE_STAGE_NONE, key,
                                        bytes4, 4);
      checksum = entry_seal(buf, len);
      CHECK(len == 1928);
      CHECK(checksum == 0x9805c343e3a949b6ull);
      CHECK(memcmp(buf, want_first40, sizeof(want_first40)) == 0);
   }

   /* 样例 2：段组成 0x10，顶点（码流 1216）加补出的像素（码流 0）。 */
   {
      static const uint8_t want_first24[] = {
         0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
         0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
         0x8f, 0x5b, 0x77, 0x06, 0xe6, 0x08, 0xb5, 0x1e,
      };
      uint8_t pixel_key[D3D12_CACHE_KEY_BYTES];
      uint8_t vertex_payload[8], pixel_payload[4];
      unsigned link_len;

      for (i = 0; i < sizeof(vertex_payload); i++)
         vertex_payload[i] = 0xaa;
      for (i = 0; i < sizeof(pixel_payload); i++)
         pixel_payload[i] = 0xbb;
      link_len = write_v5_case("dbt_occlusion", link, sizeof(link));
      CHECK(link_len == D3D12_CACHE_LINK_V5_FIXED_BYTES);

      len = (unsigned)entry_head(
         buf, 3, 2, D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL, 1);
      memcpy(buf + len, link, link_len);
      len += link_len;

      make_test_key(key, D3D12_GFX_SHADER_VERTEX, 1216, 0x22);
      len = (unsigned)entry_first_stage(buf, len, D3D12_GFX_SHADER_VERTEX, key,
                                        vertex_payload, 8);
      make_test_key(pixel_key, D3D12_GFX_SHADER_PIXEL, 0, 0x33);
      len = (unsigned)entry_first_stage(buf, len, D3D12_GFX_SHADER_PIXEL,
                                        pixel_key, pixel_payload, 4);
      checksum = entry_seal(buf, len);
      CHECK(len == 3948);
      CHECK(checksum == 0x1eb508e606775b8full);
      CHECK(memcmp(buf, want_first24, sizeof(want_first24)) == 0);
   }

   /* 样例 3：段组成 0x8，vinst_mask 的链接块，3 份 × 2 段。 */
   {
      uint8_t vertex_key[D3D12_CACHE_KEY_BYTES];
      uint8_t pixel_key[D3D12_CACHE_KEY_BYTES];
      static const uint8_t vertex_payloads[3][3] = {
         { 0x10 }, { 0x11, 0x11 }, { 0x12, 0x12, 0x12 },
      };
      static const uint8_t pixel_payloads[3][3] = {
         { 0x20 }, { 0x21, 0x21 }, { 0x22, 0x22, 0x22 },
      };
      unsigned link_len, v;

      link_len = write_v5_case("vinst_mask", link, sizeof(link));
      CHECK(link_len == D3D12_CACHE_LINK_V5_FIXED_BYTES);

      len = (unsigned)entry_head(buf, 1, 2,
                                 D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING,
                                 3);
      memcpy(buf + len, link, link_len);
      len += link_len;

      make_test_key(vertex_key, D3D12_GFX_SHADER_VERTEX, 3268, 0x44);
      make_test_key(pixel_key, D3D12_GFX_SHADER_PIXEL, 2700, 0x55);
      len = (unsigned)entry_first_stage(buf, len, D3D12_GFX_SHADER_VERTEX,
                                        vertex_key, vertex_payloads[0], 1);
      len = (unsigned)entry_first_stage(buf, len, D3D12_GFX_SHADER_PIXEL,
                                        pixel_key, pixel_payloads[0], 1);
      for (v = 1; v < 3; v++) {
         len = (unsigned)entry_next_variant(buf, len, D3D12_GFX_SHADER_VERTEX,
                                            v, vertex_payloads[v], v + 1u);
         len = (unsigned)entry_next_variant(buf, len, D3D12_GFX_SHADER_PIXEL, v,
                                            pixel_payloads[v], v + 1u);
      }
      checksum = entry_seal(buf, len);
      CHECK(len == 4012);
      CHECK(checksum == 0x3635a0874494d4d6ull);

      /* 第 1 份顶点段的记录从偏移 3938 起。 */
      CHECK(buf[3938] == 0x01 && buf[3939] == 0x00 &&
            buf[3940] == 0x00 && buf[3941] == 0x00);
      CHECK(buf[3942] == 0x01 && buf[3943] == 0x00 &&
            buf[3944] == 0x00 && buf[3945] == 0x00);
      CHECK(buf[3946] == 0x02 && buf[3947] == 0x00 &&
            buf[3948] == 0x00 && buf[3949] == 0x00 &&
            buf[3950] == 0x00 && buf[3951] == 0x00 &&
            buf[3952] == 0x00 && buf[3953] == 0x00);
      CHECK(buf[3954] == 0x11);

      /* 末字节取反后重算：与存的校验和不同。 */
      buf[len - 1] ^= 0xff;
      CHECK(d3d12_cache_link_entry_checksum(buf, len) ==
            0x3634fb874493bc77ull);
      CHECK(d3d12_cache_link_entry_checksum(buf, len) != checksum);
   }
}

int
main(void)
{
   case_write_and_roundtrip();
   case_read_checks();
   case_compare();
   case_stage_table();
   case_v5_write_and_roundtrip();
   case_v5_read_checks();
   case_v5_compare();
   case_v5_view_variants();
   case_checksum();

   printf("d3d12_cache_link_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
