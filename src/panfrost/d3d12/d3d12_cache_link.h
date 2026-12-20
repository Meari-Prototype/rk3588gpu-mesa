/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线库条目里的链接块：带几何段、外壳与域段或流输出的图形管线状态，除各段的
 * 键与序列化字节之外另存的管线级状态（模块文档
 * rk3588gpu-win/docs/d3d12/cache/pipeline-library/ 与 rk3588gpu-win/docs/d3d12/cache/cached-pso/）。
 *
 * 一条这样的管线状态的各段键只记该段自己的编译参数，拓扑类型与流输出表属于整条
 * 管线，不在任何一段的键里；另有几项只有翻译才得到。链接块因此分两类字段：
 *   - 比对字段：拓扑类型、流输出源阶段、RasterizedStream 原值与流输出表。载入时
 *     与本次请求算出的值比对，第一处不同即按未命中编译，不还原。
 *   - 派生字段：几何段输入补丁的控制点数、外壳的输入与输出控制点数、细分的域、
 *     划分与输出拓扑。命中时翻译被跳过，它们没有别的来源；各段的键带
 *     ShaderCodeHash，键全部相同即码流相同，派生值必然相同，因此只存不比，命中
 *     时写进管线状态的摘要。
 *
 * 布局（小端，固定部分 68 字节，其后每个流输出表项 12 字节，总长 68 + 12n）：
 *     0   4  链接块字节数（68 + 12n）
 *     4   4  拓扑类型（D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE 的取值 1～4）
 *     8   4  几何段输入补丁的控制点数（只有几何段、没有细分时取翻译结果，其余 0）
 *    12   4  外壳的输入控制点数（有细分时 1～32，其余 0）
 *    16   4  外壳的输出控制点数（同上）
 *    20   4  细分域（enum d3d12_tess_domain 的取值 1～3，没有细分时 0）
 *    24   4  划分（enum d3d12_tess_partitioning 的取值 0～3，没有细分时 0）
 *    28   4  输出拓扑（enum d3d12_tess_output_topology 的取值 1～4，没有细分时 0）
 *    32   4  流输出源阶段（1 顶点、2 几何、4 域，没有流输出时 0）
 *    36   4  RasterizedStream 原值（0～3 或 0xFFFFFFFF，没有流输出时 0）
 *    40   4  表项数 n（有流输出时 1～512，没有时 0）
 *    44  16  四个步长（各不大于 2048）
 *    60   4  裁剪距离个数（不大于 8）
 *    64   4  剔除距离个数（不大于 8，两者之和不大于 8）
 *    68 12n  流输出表项：u32 offset、u16 index、u8 buffer、u8 stream、u8 target、
 *            u8 first_component、u8 count、u8 保留（写 0）
 *
 * 建库读条目时按下列次序校验，第一处不符即丢弃该条目并给出字段名（英文，供日志
 * 行使用），其余条目仍然：
 *   1. 剩余字节不足固定部分：“link block length”。
 *   2. 表项数大于 512：“stream output item count”。上限在按表项数算长度之前判，
 *      避免长度字段里的表项数把后续的乘法带出范围。
 *   3. 长度字段不等于 68 + 12n，或超出剩余字节：“link block length”。
 *   4. 拓扑类型不在 1～4，或带细分而不是补丁：“topology type”。
 *   5. 带细分时域不在 1～3 为“tess domain”；划分大于 3 为“tess partitioning”；
 *      输出拓扑与域不相容为“tess output topology”；输入控制点数不在 1～32 为
 *      “hull input control points”；输出控制点数不在 1～32 为
 *      “tess output control points”。划分允许 0：起点的未命中路径不拒绝划分为
 *      “未指定”的外壳，读校验与之一致。不带细分时这五项须全为 0，否则
 *      “tess fields without tessellation”。
 *   6. 只有几何段、没有细分时，“拓扑类型为补丁”与“补丁控制点数非 0”须同真同假，
 *      且补丁控制点数不大于 32；其余情形补丁控制点数须为 0。否则
 *      “geometry patch control points”。
 *   7. 带流输出时源阶段、RasterizedStream、表项数、四个步长、裁剪与剔除个数、每个
 *      表项各按合法范围校验，字段名依次为“stream output source stage”、
 *      “rasterized stream”、“stream output item count”、“stream output stride”、
 *      “clip and cull count”与“stream output item”。裁剪与剔除个数各不大于 8，且
 *      两者之和不大于 8：先按 8 分别判两个个数，再判和，两者相加因此不会回绕。不带
 *      流输出时源阶段、RasterizedStream、表项数、四个步长与裁剪剔除个数须全为 0，
 *      否则“stream output fields without stream output”。
 *
 * 建管线时的比对只比上面第一类字段，次序与读校验相同（先拓扑、源阶段、
 * RasterizedStream、表项数、步长、裁剪与剔除个数，最后逐项），不比派生字段。
 *
 * 第 5 版在 68 字节之后加 44 字节的视图实例化段（全是比对字段，没有派生字段），
 * 固定部分 112 字节，流输出表项从 112 起：
 *    68   4  视图数（不带 0x8 时 0，带时 1～4）
 *    72   4  掩码标志（ENABLE_VIEW_INSTANCE_MASKING，0 或 1）
 *    76   4  逐视图展开（0 或 1；网格管线必须 0）
 *    80   4  层掩码（多视图路径各层号的位之或；逐视图展开 0）
 *    84   4  视图号表（多视图路径 Σ 视图号 << (层号 × 2)；逐视图展开 0）
 *    88   4  视口表（第 i 个视图的视口号在 8i 起的八位）
 *    92   4  写视口号（视口表非 0 时 1）
 *    96  16  四个层号（各视图的 RenderTargetArrayIndex 原值）
 * 第 5 版的拓扑规则：顶点管线接受 UNDEFINED（0）到补丁，带细分时必须是补丁，
 * 网格管线必须 0。读校验在第 4 版各步之后读这一段：不带 0x8 而字段非 0 报
 * “view instancing fields without view instancing”；带 0x8 时依次核视图数、三个
 * 标志位、层号、层掩码、视图号表、视口表与写视口号，最后核条目头的变体数等于按
 * 这一段算出的实际份数。比对次序为视图数、掩码标志、逐视图展开、层掩码、视图号
 * 表、视口表、写视口号与四个层号，字段名见本头的常量。
 *
 * 第 5 版条目另有一个 64 位 FNV-1a 校验和，覆盖条目内容的 [0,16) 与 [24,末尾)。
 * 建管线时的查库与换用（d3d12_pipeline_gfx.c）只用第 4 版的阶段表
 * d3d12_cache_library_stage_table 与 d3d12_cache_link_compare，后续改动改为第 5
 * 版；第 4 版的写与读只剩单测调用。管线库的存、读、序列化已改用带 _v5 后缀的一
 * 组。段组成由 d3d12_cache_library_composition_check 判，第 5 版每条图形条目都
 * 存段。
 *
 * 本头文件只有结构、常量与纯函数（header-only，static inline）：不依赖 Vulkan，
 * 不引 DDI 结构，不 include 流输出规则头，不分配内存、不写日志。宽度固定，逐字节
 * 按小端读写，同一份取值在任何主机上写出同一段字节。
 *
 * 文档：D12-CACH-PLIB、D12-CACH-CPSO
 */

#ifndef D3D12_CACHE_LINK_H
#define D3D12_CACHE_LINK_H

#include "d3d12_cache_rules.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 常量 ---------------------------------------------------------------- */

/* 链接块的固定部分、一个流输出表项与表项数的上限。上限与
 * D3D12_SO_MAX_ENTRIES 相同，建管线一方另写静态断言钉住。 */
#define D3D12_CACHE_LINK_FIXED_BYTES 68u
#define D3D12_CACHE_LINK_ITEM_BYTES 12u
#define D3D12_CACHE_LINK_MAX_ITEMS 512u

/* 四个流输出缓冲步长。 */
#define D3D12_CACHE_LINK_SO_STRIDES 4u

/* 裁剪与剔除距离个数在固定部分里的偏移：读校验与本头的读写都用它，建库时写原因行
 * 的一方也按这两个偏移取出取值。 */
#define D3D12_CACHE_LINK_OFF_CLIP_COUNT 60u
#define D3D12_CACHE_LINK_OFF_CULL_COUNT 64u

/* 阶段表最多五项：顶点、外壳、域、几何、像素。 */
#define D3D12_CACHE_LINK_MAX_STAGES 5u

/* 拓扑类型取 D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE 的值 [SDK: um/d3d12umddi.h]。本头
 * 不引 DDI 头，按数值写一份；单测与 DDI 的同名枚举及 d3d12_tess_rules.h 的细分
 * 枚举逐项钉住。 */
#define D3D12_CACHE_LINK_TOPOLOGY_UNDEFINED 0u
#define D3D12_CACHE_LINK_TOPOLOGY_POINT 1u
#define D3D12_CACHE_LINK_TOPOLOGY_LINE 2u
#define D3D12_CACHE_LINK_TOPOLOGY_TRIANGLE 3u
#define D3D12_CACHE_LINK_TOPOLOGY_PATCH 4u

/* 细分的域、划分与输出拓扑取 d3d12_tess_rules.h 的三个枚举的值；本头不 include
 * 它（它会引入 DDI 头），按数值写一份。0 都是"未写"。 */
#define D3D12_CACHE_LINK_TESS_DOMAIN_TRI 1u
#define D3D12_CACHE_LINK_TESS_DOMAIN_QUAD 2u
#define D3D12_CACHE_LINK_TESS_DOMAIN_ISOLINE 3u

#define D3D12_CACHE_LINK_TESS_PARTITIONING_INTEGER 1u
#define D3D12_CACHE_LINK_TESS_PARTITIONING_FRACTIONAL_ODD 2u
#define D3D12_CACHE_LINK_TESS_PARTITIONING_FRACTIONAL_EVEN 3u

#define D3D12_CACHE_LINK_TESS_OUTPUT_POINTS 1u
#define D3D12_CACHE_LINK_TESS_OUTPUT_LINE 2u
#define D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW 3u
#define D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CCW 4u

/* 流输出：源阶段取程序头的着色器种类（1 顶点、2 几何、4 域），目标取
 * enum d3d12_so_target 的值 0～6；RasterizedStream 的"未指定光栅化流"是
 * D3D12_SO_NO_RASTERIZED_STREAM（0xFFFFFFFF）。 */
#define D3D12_CACHE_LINK_SO_STAGE_VERTEX 1u
#define D3D12_CACHE_LINK_SO_STAGE_GEOMETRY 2u
#define D3D12_CACHE_LINK_SO_STAGE_DOMAIN 4u
#define D3D12_CACHE_LINK_SO_TARGET_MAX 6u
#define D3D12_CACHE_LINK_NO_RASTERIZED_STREAM 0xFFFFFFFFu

/* 流输出的步长、裁剪与剔除距离、补丁控制点数的上限
 * [SDK: um/d3d12umddi.h]。裁剪与剔除距离的个数各不大于
 * D3D12_CLIP_OR_CULL_DISTANCE_COUNT（8），两者之和也按它判。 */
#define D3D12_CACHE_LINK_MAX_STRIDE 2048u
#define D3D12_CACHE_LINK_MAX_CLIP_CULL 8u
#define D3D12_CACHE_LINK_MAX_PATCH_CONTROL_POINTS 32u

/* 读校验与比对给出的字段名（英文，与日志行、期望值脚本相同）。同一字段在读校验
 * 与比对里可能不同：读校验按块内的合法性报“clip and cull count”一项，比对按请求
 * 与条目的差别分报“clip distance count”与“cull distance count”。 */
#define D3D12_CACHE_LINK_FIELD_LENGTH "link block length"
#define D3D12_CACHE_LINK_FIELD_TOPOLOGY "topology type"
#define D3D12_CACHE_LINK_FIELD_TESS_DOMAIN "tess domain"
#define D3D12_CACHE_LINK_FIELD_TESS_PARTITIONING "tess partitioning"
#define D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_TOPOLOGY "tess output topology"
#define D3D12_CACHE_LINK_FIELD_HULL_INPUT_CONTROL_POINTS                            \
   "hull input control points"
#define D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_CONTROL_POINTS                           \
   "tess output control points"
#define D3D12_CACHE_LINK_FIELD_TESS_WITHOUT_TESSELLATION                            \
   "tess fields without tessellation"
#define D3D12_CACHE_LINK_FIELD_GEOMETRY_PATCH "geometry patch control points"
#define D3D12_CACHE_LINK_FIELD_SO_SOURCE_STAGE "stream output source stage"
#define D3D12_CACHE_LINK_FIELD_RASTERIZED_STREAM "rasterized stream"
#define D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT "stream output item count"
#define D3D12_CACHE_LINK_FIELD_SO_STRIDE "stream output stride"
#define D3D12_CACHE_LINK_FIELD_CLIP_CULL_COUNT "clip and cull count"
#define D3D12_CACHE_LINK_FIELD_SO_ITEM "stream output item"
#define D3D12_CACHE_LINK_FIELD_SO_WITHOUT_SO                                       \
   "stream output fields without stream output"
#define D3D12_CACHE_LINK_FIELD_CLIP_COUNT "clip distance count"
#define D3D12_CACHE_LINK_FIELD_CULL_COUNT "cull distance count"

/* ---- 第 5 版的常量 -------------------------------------------------------- */

/* 第 5 版的固定部分：第 4 版的 68 字节之后接 44 字节的视图实例化段，流输出表项
 * 从 112 起。两版的表项都是 12 字节、上限 512。 */
#define D3D12_CACHE_LINK_V5_FIXED_BYTES 112u
#define D3D12_CACHE_LINK_VIEW_BYTES 44u

/* 视图的个数上限 4（D3D12_MAX_VIEW_INSTANCE_COUNT）与变体份数上限 15（层掩码四
 * 位的全部非空子集）。与 d3d12_vinst_rules.h 的两个常量相同，单测钉住。 */
#define D3D12_CACHE_LINK_MAX_VIEWS 4u
#define D3D12_CACHE_LINK_MAX_VARIANTS 15u

/* 视图的层号上限 8（min(maxMultiviewViewCount, 8)）：两位一格的视图号表能表 16
 * 层，但 PanVK 报的 maxMultiviewViewCount 是 8。 */
#define D3D12_CACHE_LINK_MAX_VIEW_LAYERS 8u

/* 视图实例化段在固定部分里的偏移。字段全是比对字段：载入时与本次请求比对，命中
 * 时照原值写回管线状态的摘要。 */
#define D3D12_CACHE_LINK_OFF_VIEW_COUNT 68u
#define D3D12_CACHE_LINK_OFF_MASK_ENABLED 72u
#define D3D12_CACHE_LINK_OFF_PER_VIEW 76u
#define D3D12_CACHE_LINK_OFF_LAYER_MASK 80u
#define D3D12_CACHE_LINK_OFF_VIEW_INDEX 84u
#define D3D12_CACHE_LINK_OFF_VIEWPORT_TABLE 88u
#define D3D12_CACHE_LINK_OFF_VIEWPORT_OUTPUT 92u
#define D3D12_CACHE_LINK_OFF_VIEW_LAYERS 96u

/* 段组成的六位，与 d3d12_pipeline_library.h 的 D3D12_PIPELINE_LIBRARY_COMPOSITION_*
 * 取值相同（单测钉住）。第 5 版每条图形条目都存段：位只说明这条管线有哪几类段。 */
#define D3D12_CACHE_LINK_COMPOSITION_GEOMETRY 0x1u
#define D3D12_CACHE_LINK_COMPOSITION_TESSELLATION 0x2u
#define D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT 0x4u
#define D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING 0x8u
#define D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL 0x10u
#define D3D12_CACHE_LINK_COMPOSITION_MESH 0x20u
#define D3D12_CACHE_LINK_COMPOSITION_MASK 0x3Fu

/* 阶段表最多五项。网格系最多三项（放大、网格、像素）。 */
#define D3D12_CACHE_LINK_STAGE_TABLE_MAX D3D12_CACHE_LINK_MAX_STAGES

/* 第 5 版读校验与比对给出的字段名（英文，与日志行、期望值脚本相同）。视图段的
 * 三个标志位在读校验里按位报“view instancing flag”，逐视图展开的网格段报
 * “per view”；比对里掩码标志报“view instance masking”。 */
#define D3D12_CACHE_LINK_FIELD_COMPOSITION_UNKNOWN_BITS                             \
   "stage composition unknown bits"
#define D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION                              \
   "stage composition combination"
#define D3D12_CACHE_LINK_FIELD_VIEW_COUNT "view count"
#define D3D12_CACHE_LINK_FIELD_VIEW_INSTANCING_FLAG "view instancing flag"
#define D3D12_CACHE_LINK_FIELD_VIEW_INSTANCE_MASKING "view instance masking"
#define D3D12_CACHE_LINK_FIELD_PER_VIEW "per view"
#define D3D12_CACHE_LINK_FIELD_LAYER_MASK "layer mask"
#define D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE "view index table"
#define D3D12_CACHE_LINK_FIELD_VIEWPORT_TABLE "viewport table"
#define D3D12_CACHE_LINK_FIELD_VIEWPORT_OUTPUT "viewport output"
#define D3D12_CACHE_LINK_FIELD_VIEW_LAYER "view layer"
#define D3D12_CACHE_LINK_FIELD_VIEW_WITHOUT_VIEW_INSTANCING                         \
   "view instancing fields without view instancing"
#define D3D12_CACHE_LINK_FIELD_VARIANT_COUNT "variant count"

/* ---- 结构 ---------------------------------------------------------------- */

/* 流输出表的一项，字段与 struct d3d12_so_plan_item（d3d12_so_rules.h）一一对应：
 * offset 是缓冲内字节偏移，index 是位置号或裁剪与剔除的合并下标，target 取
 * enum d3d12_so_target 的值。本头不引那个头，target 按 8 位存。 */
struct d3d12_cache_link_so_item {
   uint32_t offset;
   uint16_t index;
   uint8_t buffer;
   uint8_t stream;
   uint8_t target;
   uint8_t first_component;
   uint8_t count;
};

/* 链接块。字段次序与布局表的偏移一致；so_item_count 是表项数 n，其后
 * so_items[0..n-1] 有效，其余不读不写。 */
struct d3d12_cache_link {
   uint32_t topology_type;
   uint32_t geometry_patch_vertices;
   uint32_t hull_input_control_points;
   uint32_t tess_output_control_points;
   uint32_t tess_domain;
   uint32_t tess_partitioning;
   uint32_t tess_output_topology;
   uint32_t stream_output_stage;
   uint32_t rasterized_stream;
   uint32_t so_item_count;
   uint32_t so_strides[D3D12_CACHE_LINK_SO_STRIDES];
   uint32_t clip_distance_count;
   uint32_t cull_distance_count;
   /* 第 5 版的视图实例化段。不带视图实例化时全为 0；不带 0x8 的条目这一组不进
    * 写出的字节，读校验要求它全 0。 */
   uint32_t view_count;
   uint32_t mask_enabled; /* 只存 ENABLE_VIEW_INSTANCE_MASKING 一位 */
   uint32_t per_view;
   uint32_t layer_mask;
   uint32_t view_index_to_view_id;
   uint32_t view_id_to_viewport;
   uint32_t viewport_output;
   uint32_t view_layers[D3D12_CACHE_LINK_MAX_VIEWS];
   struct d3d12_cache_link_so_item so_items[D3D12_CACHE_LINK_MAX_ITEMS];
};

/* ---- 小端读写 ------------------------------------------------------------ */

/* 表项的 index 是 16 位，d3d12_cache_rules.h 只有 32 位与 64 位的读写，这里补上。
 * 逐字节写，不依赖主机的字节序与对齐要求。 */
static inline void
d3d12_cache_link_write_u16(uint8_t *dst, uint16_t value)
{
   dst[0] = (uint8_t)(value & 0xffu);
   dst[1] = (uint8_t)((value >> 8) & 0xffu);
}

static inline uint16_t
d3d12_cache_link_read_u16(const uint8_t *src)
{
   return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

/* ---- 写出与长度 ---------------------------------------------------------- */

/* 链接块的字节数：68 + 12n。n 越界时按上限算，写出函数据此拒绝。 */
static inline unsigned
d3d12_cache_link_bytes(const struct d3d12_cache_link *link)
{
   const unsigned n = link->so_item_count;

   return D3D12_CACHE_LINK_FIXED_BYTES +
          D3D12_CACHE_LINK_ITEM_BYTES *
             (n > D3D12_CACHE_LINK_MAX_ITEMS ? D3D12_CACHE_LINK_MAX_ITEMS : n);
}

/* 按布局写出，回写出的字节数；cap 不够或表项数越界时返回 0，一个字节也不写。 */
static inline unsigned
d3d12_cache_link_write(const struct d3d12_cache_link *link, uint8_t *dst,
                       size_t cap)
{
   const unsigned total = d3d12_cache_link_bytes(link);
   unsigned i;

   if (dst == NULL || link->so_item_count > D3D12_CACHE_LINK_MAX_ITEMS ||
       total > cap)
      return 0;

   d3d12_cache_write_u32(dst + 0, total);
   d3d12_cache_write_u32(dst + 4, link->topology_type);
   d3d12_cache_write_u32(dst + 8, link->geometry_patch_vertices);
   d3d12_cache_write_u32(dst + 12, link->hull_input_control_points);
   d3d12_cache_write_u32(dst + 16, link->tess_output_control_points);
   d3d12_cache_write_u32(dst + 20, link->tess_domain);
   d3d12_cache_write_u32(dst + 24, link->tess_partitioning);
   d3d12_cache_write_u32(dst + 28, link->tess_output_topology);
   d3d12_cache_write_u32(dst + 32, link->stream_output_stage);
   d3d12_cache_write_u32(dst + 36, link->rasterized_stream);
   d3d12_cache_write_u32(dst + 40, link->so_item_count);
   for (i = 0; i < D3D12_CACHE_LINK_SO_STRIDES; i++)
      d3d12_cache_write_u32(dst + 44 + i * 4, link->so_strides[i]);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_CLIP_COUNT,
                         link->clip_distance_count);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_CULL_COUNT,
                         link->cull_distance_count);

   for (i = 0; i < link->so_item_count; i++) {
      const struct d3d12_cache_link_so_item *item = &link->so_items[i];
      uint8_t *out = dst + D3D12_CACHE_LINK_FIXED_BYTES +
                     i * D3D12_CACHE_LINK_ITEM_BYTES;

      d3d12_cache_write_u32(out + 0, item->offset);
      d3d12_cache_link_write_u16(out + 4, item->index);
      out[6] = item->buffer;
      out[7] = item->stream;
      out[8] = item->target;
      out[9] = item->first_component;
      out[10] = item->count;
      out[11] = 0;
   }

   return total;
}

/* ---- 读校验 -------------------------------------------------------------- */

/* 输出拓扑与域是否相容：点配任何域；线只配等值线；顺时针与逆时针三角只配三角与
 * 四边形域；未写（0）不相容。与 d3d12_tess_rules.h 的
 * d3d12_tess_output_matches_domain 同一套判定，本头不 include 它，单测逐项核对
 * 两处给同一答案。 */
static inline bool
d3d12_cache_link_output_matches_domain(uint32_t output, uint32_t domain)
{
   switch (output) {
   case D3D12_CACHE_LINK_TESS_OUTPUT_POINTS:
      return domain == D3D12_CACHE_LINK_TESS_DOMAIN_TRI ||
             domain == D3D12_CACHE_LINK_TESS_DOMAIN_QUAD ||
             domain == D3D12_CACHE_LINK_TESS_DOMAIN_ISOLINE;
   case D3D12_CACHE_LINK_TESS_OUTPUT_LINE:
      return domain == D3D12_CACHE_LINK_TESS_DOMAIN_ISOLINE;
   case D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CW:
   case D3D12_CACHE_LINK_TESS_OUTPUT_TRIANGLE_CCW:
      return domain == D3D12_CACHE_LINK_TESS_DOMAIN_TRI ||
             domain == D3D12_CACHE_LINK_TESS_DOMAIN_QUAD;
   default:
      return false;
   }
}

/* 有流输出时的源阶段：有几何段取 2，否则有细分取 4，否则 1。 */
static inline uint32_t
d3d12_cache_link_so_source_stage(bool has_geometry, bool has_tessellation)
{
   if (has_geometry)
      return D3D12_CACHE_LINK_SO_STAGE_GEOMETRY;
   if (has_tessellation)
      return D3D12_CACHE_LINK_SO_STAGE_DOMAIN;
   return D3D12_CACHE_LINK_SO_STAGE_VERTEX;
}

/* 第 5 版链接块的字节数：112 + 12n。n 越界时按上限算，写出函数据此拒绝。 */
static inline unsigned
d3d12_cache_link_bytes_v5(const struct d3d12_cache_link *link)
{
   const unsigned n = link->so_item_count;

   return D3D12_CACHE_LINK_V5_FIXED_BYTES +
          D3D12_CACHE_LINK_ITEM_BYTES *
             (n > D3D12_CACHE_LINK_MAX_ITEMS ? D3D12_CACHE_LINK_MAX_ITEMS : n);
}

/* 第 5 版按布局写出：前 68 字节与第 4 版相同，68～111 是视图实例化段，表项从
 * 112 起。回写出的字节数；cap 不够或表项数越界时返回 0，一个字节也不写。 */
static inline unsigned
d3d12_cache_link_write_v5(const struct d3d12_cache_link *link, uint8_t *dst,
                          size_t cap)
{
   const unsigned total = d3d12_cache_link_bytes_v5(link);
   unsigned i;

   if (dst == NULL || link->so_item_count > D3D12_CACHE_LINK_MAX_ITEMS ||
       total > cap)
      return 0;

   d3d12_cache_write_u32(dst + 0, total);
   d3d12_cache_write_u32(dst + 4, link->topology_type);
   d3d12_cache_write_u32(dst + 8, link->geometry_patch_vertices);
   d3d12_cache_write_u32(dst + 12, link->hull_input_control_points);
   d3d12_cache_write_u32(dst + 16, link->tess_output_control_points);
   d3d12_cache_write_u32(dst + 20, link->tess_domain);
   d3d12_cache_write_u32(dst + 24, link->tess_partitioning);
   d3d12_cache_write_u32(dst + 28, link->tess_output_topology);
   d3d12_cache_write_u32(dst + 32, link->stream_output_stage);
   d3d12_cache_write_u32(dst + 36, link->rasterized_stream);
   d3d12_cache_write_u32(dst + 40, link->so_item_count);
   for (i = 0; i < D3D12_CACHE_LINK_SO_STRIDES; i++)
      d3d12_cache_write_u32(dst + 44 + i * 4, link->so_strides[i]);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_CLIP_COUNT,
                         link->clip_distance_count);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_CULL_COUNT,
                         link->cull_distance_count);

   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_VIEW_COUNT,
                         link->view_count);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_MASK_ENABLED,
                         link->mask_enabled);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_PER_VIEW, link->per_view);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_LAYER_MASK,
                         link->layer_mask);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_VIEW_INDEX,
                         link->view_index_to_view_id);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_VIEWPORT_TABLE,
                         link->view_id_to_viewport);
   d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_VIEWPORT_OUTPUT,
                         link->viewport_output);
   for (i = 0; i < D3D12_CACHE_LINK_MAX_VIEWS; i++)
      d3d12_cache_write_u32(dst + D3D12_CACHE_LINK_OFF_VIEW_LAYERS + i * 4,
                            link->view_layers[i]);

   for (i = 0; i < link->so_item_count; i++) {
      const struct d3d12_cache_link_so_item *item = &link->so_items[i];
      uint8_t *out = dst + D3D12_CACHE_LINK_V5_FIXED_BYTES +
                     i * D3D12_CACHE_LINK_ITEM_BYTES;

      d3d12_cache_write_u32(out + 0, item->offset);
      d3d12_cache_link_write_u16(out + 4, item->index);
      out[6] = item->buffer;
      out[7] = item->stream;
      out[8] = item->target;
      out[9] = item->first_component;
      out[10] = item->count;
      out[11] = 0;
   }

   return total;
}

/* 按视图段算份数，定义在本头的第 5 版一节；读校验第 5 版用它核条目头的变体数。 */
static inline unsigned
d3d12_cache_link_view_variants(const struct d3d12_cache_link *link);

/* 第 4 版与第 5 版共用的读校验。fixed 是固定部分的字节数（第 4 版 68、第 5 版
 * 112），composition 是段组成，variants 是条目头的变体数（第 4 版的调用方恒
 * 交 1）。第 5 版在共用各步之后读视图实例化段并核变体数。成功回真，写满 out 的
 * 固定字段与前 n 个表项，used 是块长，field 是 NULL；失败回假，field 指向第一处
 * 不符的字段名，out 与 used 的内容无意义。src 是块的起点，avail 是其后还能读到
 * 的字节数（块之后的内容不计）。 */
static inline bool
d3d12_cache_link_read_body(const uint8_t *src, size_t avail, unsigned fixed,
                           unsigned composition, unsigned variants,
                           struct d3d12_cache_link *out, size_t *used,
                           const char **field)
{
   const bool has_geometry =
      (composition & D3D12_CACHE_LINK_COMPOSITION_GEOMETRY) != 0;
   const bool has_tessellation =
      (composition & D3D12_CACHE_LINK_COMPOSITION_TESSELLATION) != 0;
   const bool has_stream_output =
      (composition & D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT) != 0;
   const bool has_view_instancing =
      (composition & D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING) != 0;
   const bool has_mesh =
      (composition & D3D12_CACHE_LINK_COMPOSITION_MESH) != 0;
   const bool v5 = fixed == D3D12_CACHE_LINK_V5_FIXED_BYTES;
   uint32_t length;
   uint32_t n;
   unsigned i;

   *field = NULL;

   if (src == NULL || avail < fixed) {
      *field = D3D12_CACHE_LINK_FIELD_LENGTH;
      return false;
   }

   /* 先取表项数判上限，再按它算长度：长度字段本身可能被改坏。 */
   n = d3d12_cache_read_u32(src + 40);
   if (n > D3D12_CACHE_LINK_MAX_ITEMS) {
      *field = D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT;
      return false;
   }

   length = d3d12_cache_read_u32(src + 0);
   if (length != fixed + D3D12_CACHE_LINK_ITEM_BYTES * n ||
       length > avail) {
      *field = D3D12_CACHE_LINK_FIELD_LENGTH;
      return false;
   }

   out->topology_type = d3d12_cache_read_u32(src + 4);
   out->geometry_patch_vertices = d3d12_cache_read_u32(src + 8);
   out->hull_input_control_points = d3d12_cache_read_u32(src + 12);
   out->tess_output_control_points = d3d12_cache_read_u32(src + 16);
   out->tess_domain = d3d12_cache_read_u32(src + 20);
   out->tess_partitioning = d3d12_cache_read_u32(src + 24);
   out->tess_output_topology = d3d12_cache_read_u32(src + 28);
   out->stream_output_stage = d3d12_cache_read_u32(src + 32);
   out->rasterized_stream = d3d12_cache_read_u32(src + 36);
   out->so_item_count = n;
   for (i = 0; i < D3D12_CACHE_LINK_SO_STRIDES; i++)
      out->so_strides[i] = d3d12_cache_read_u32(src + 44 + i * 4);
   out->clip_distance_count =
      d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_CLIP_COUNT);
   out->cull_distance_count =
      d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_CULL_COUNT);

   /* 拓扑：第 5 版网格管线不读这一项、写 0；顶点管线接受 UNDEFINED（0）到补丁；
    * 带细分时必须是补丁。第 4 版的格式要求 1～4，保留给尚未迁移的调用方。 */
   if (v5) {
      if ((has_mesh &&
           out->topology_type != D3D12_CACHE_LINK_TOPOLOGY_UNDEFINED) ||
          (!has_mesh &&
           (out->topology_type > D3D12_CACHE_LINK_TOPOLOGY_PATCH ||
            (has_tessellation &&
             out->topology_type != D3D12_CACHE_LINK_TOPOLOGY_PATCH)))) {
         *field = D3D12_CACHE_LINK_FIELD_TOPOLOGY;
         return false;
      }
   } else if (out->topology_type < D3D12_CACHE_LINK_TOPOLOGY_POINT ||
              out->topology_type > D3D12_CACHE_LINK_TOPOLOGY_PATCH ||
              (has_tessellation &&
               out->topology_type != D3D12_CACHE_LINK_TOPOLOGY_PATCH)) {
      *field = D3D12_CACHE_LINK_FIELD_TOPOLOGY;
      return false;
   }

   if (has_tessellation) {
      if (out->tess_domain < D3D12_CACHE_LINK_TESS_DOMAIN_TRI ||
          out->tess_domain > D3D12_CACHE_LINK_TESS_DOMAIN_ISOLINE) {
         *field = D3D12_CACHE_LINK_FIELD_TESS_DOMAIN;
         return false;
      }
      if (out->tess_partitioning > D3D12_CACHE_LINK_TESS_PARTITIONING_FRACTIONAL_EVEN) {
         *field = D3D12_CACHE_LINK_FIELD_TESS_PARTITIONING;
         return false;
      }
      if (!d3d12_cache_link_output_matches_domain(out->tess_output_topology,
                                                  out->tess_domain)) {
         *field = D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_TOPOLOGY;
         return false;
      }
      if (out->hull_input_control_points < 1 ||
          out->hull_input_control_points >
             D3D12_CACHE_LINK_MAX_PATCH_CONTROL_POINTS) {
         *field = D3D12_CACHE_LINK_FIELD_HULL_INPUT_CONTROL_POINTS;
         return false;
      }
      if (out->tess_output_control_points < 1 ||
          out->tess_output_control_points >
             D3D12_CACHE_LINK_MAX_PATCH_CONTROL_POINTS) {
         *field = D3D12_CACHE_LINK_FIELD_TESS_OUTPUT_CONTROL_POINTS;
         return false;
      }
   } else if (out->hull_input_control_points != 0 ||
              out->tess_output_control_points != 0 || out->tess_domain != 0 ||
              out->tess_partitioning != 0 || out->tess_output_topology != 0) {
      *field = D3D12_CACHE_LINK_FIELD_TESS_WITHOUT_TESSELLATION;
      return false;
   }

   if (has_geometry && !has_tessellation) {
      const bool patch_type =
         out->topology_type == D3D12_CACHE_LINK_TOPOLOGY_PATCH;

      if (patch_type != (out->geometry_patch_vertices != 0) ||
          out->geometry_patch_vertices >
             D3D12_CACHE_LINK_MAX_PATCH_CONTROL_POINTS) {
         *field = D3D12_CACHE_LINK_FIELD_GEOMETRY_PATCH;
         return false;
      }
   } else if (out->geometry_patch_vertices != 0) {
      *field = D3D12_CACHE_LINK_FIELD_GEOMETRY_PATCH;
      return false;
   }

   if (has_stream_output) {
      if (out->stream_output_stage !=
          d3d12_cache_link_so_source_stage(has_geometry, has_tessellation)) {
         *field = D3D12_CACHE_LINK_FIELD_SO_SOURCE_STAGE;
         return false;
      }
      if (out->rasterized_stream > 3u &&
          out->rasterized_stream != D3D12_CACHE_LINK_NO_RASTERIZED_STREAM) {
         *field = D3D12_CACHE_LINK_FIELD_RASTERIZED_STREAM;
         return false;
      }
      if (n == 0) {
         *field = D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT;
         return false;
      }
      for (i = 0; i < D3D12_CACHE_LINK_SO_STRIDES; i++) {
         if (out->so_strides[i] > D3D12_CACHE_LINK_MAX_STRIDE) {
            *field = D3D12_CACHE_LINK_FIELD_SO_STRIDE;
            return false;
         }
      }
      /* 先按上限分别判两个个数，再判和：两个大数直接相加会按 32 位回绕到上限
       * 以内（例如 0xFFFFFFFF 加 2 得 1），这一字段就漏判了。两个个数各自通过之后
       * 都不大于 8，相加不会越过 16，回绕不再可能。 */
      if (out->clip_distance_count > D3D12_CACHE_LINK_MAX_CLIP_CULL ||
          out->cull_distance_count > D3D12_CACHE_LINK_MAX_CLIP_CULL ||
          out->clip_distance_count + out->cull_distance_count >
             D3D12_CACHE_LINK_MAX_CLIP_CULL) {
         *field = D3D12_CACHE_LINK_FIELD_CLIP_CULL_COUNT;
         return false;
      }

      for (i = 0; i < n; i++) {
         const uint8_t *item = src + fixed +
                               i * D3D12_CACHE_LINK_ITEM_BYTES;

         /* 长度字段已保证每个表项都在 avail 之内；逐项仍按合法范围判。 */
         if (item[6] > 3 || item[7] > 3 ||
             item[8] > D3D12_CACHE_LINK_SO_TARGET_MAX || item[9] > 3 ||
             item[10] < 1 || item[10] > 4 || item[9] + item[10] > 4 ||
             item[11] != 0) {
            *field = D3D12_CACHE_LINK_FIELD_SO_ITEM;
            return false;
         }

         out->so_items[i].offset = d3d12_cache_read_u32(item + 0);
         out->so_items[i].index = d3d12_cache_link_read_u16(item + 4);
         out->so_items[i].buffer = item[6];
         out->so_items[i].stream = item[7];
         out->so_items[i].target = item[8];
         out->so_items[i].first_component = item[9];
         out->so_items[i].count = item[10];
      }
   } else if (out->stream_output_stage != 0 || out->rasterized_stream != 0 ||
              n != 0 || out->clip_distance_count != 0 ||
              out->cull_distance_count != 0 || out->so_strides[0] != 0 ||
              out->so_strides[1] != 0 || out->so_strides[2] != 0 ||
              out->so_strides[3] != 0) {
      *field = D3D12_CACHE_LINK_FIELD_SO_WITHOUT_SO;
      return false;
   }

   /* 第 5 版的视图实例化段与条目头的变体数。 */
   if (v5) {
      out->view_count =
         d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_VIEW_COUNT);
      out->mask_enabled =
         d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_MASK_ENABLED);
      out->per_view = d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_PER_VIEW);
      out->layer_mask =
         d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_LAYER_MASK);
      out->view_index_to_view_id =
         d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_VIEW_INDEX);
      out->view_id_to_viewport =
         d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_VIEWPORT_TABLE);
      out->viewport_output =
         d3d12_cache_read_u32(src + D3D12_CACHE_LINK_OFF_VIEWPORT_OUTPUT);
      for (i = 0; i < D3D12_CACHE_LINK_MAX_VIEWS; i++)
         out->view_layers[i] = d3d12_cache_read_u32(
            src + D3D12_CACHE_LINK_OFF_VIEW_LAYERS + i * 4);

      if (!has_view_instancing) {
         if (out->view_count != 0 || out->mask_enabled != 0 ||
             out->per_view != 0 || out->layer_mask != 0 ||
             out->view_index_to_view_id != 0 ||
             out->view_id_to_viewport != 0 || out->viewport_output != 0)
            *field = D3D12_CACHE_LINK_FIELD_VIEW_WITHOUT_VIEW_INSTANCING;
         else {
            unsigned v;

            for (v = 0; v < D3D12_CACHE_LINK_MAX_VIEWS; v++) {
               if (out->view_layers[v] != 0) {
                  *field = D3D12_CACHE_LINK_FIELD_VIEW_WITHOUT_VIEW_INSTANCING;
                  break;
               }
            }
         }
         if (*field != NULL)
            return false;
      } else {
         if (out->view_count < 1 ||
             out->view_count > D3D12_CACHE_LINK_MAX_VIEWS) {
            *field = D3D12_CACHE_LINK_FIELD_VIEW_COUNT;
            return false;
         }
         if (out->mask_enabled > 1 || out->per_view > 1 ||
             out->viewport_output > 1) {
            *field = D3D12_CACHE_LINK_FIELD_VIEW_INSTANCING_FLAG;
            return false;
         }
         for (i = out->view_count; i < D3D12_CACHE_LINK_MAX_VIEWS; i++) {
            if (out->view_layers[i] != 0) {
               *field = D3D12_CACHE_LINK_FIELD_VIEW_LAYER;
               return false;
            }
         }
         if (out->per_view) {
            /* 网格管线不做逐视图展开。 */
            if (has_mesh) {
               *field = D3D12_CACHE_LINK_FIELD_PER_VIEW;
               return false;
            }
            if (out->layer_mask != 0) {
               *field = D3D12_CACHE_LINK_FIELD_LAYER_MASK;
               return false;
            }
            if (out->view_index_to_view_id != 0) {
               *field = D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE;
               return false;
            }
         } else {
            uint32_t want_mask = 0;
            uint32_t want_ids = 0;
            unsigned v;

            for (v = 0; v < out->view_count; v++) {
               const uint32_t layer = out->view_layers[v];

               if (layer >= D3D12_CACHE_LINK_MAX_VIEW_LAYERS ||
                   (want_mask & (1u << layer)) != 0) {
                  *field = D3D12_CACHE_LINK_FIELD_VIEW_LAYER;
                  return false;
               }
               want_mask |= 1u << layer;
               want_ids |= (uint32_t)v << (layer * 2u);
            }
            if (out->layer_mask != want_mask) {
               *field = D3D12_CACHE_LINK_FIELD_LAYER_MASK;
               return false;
            }
            if (out->view_index_to_view_id != want_ids) {
               *field = D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE;
               return false;
            }
         }
         if (out->view_count < D3D12_CACHE_LINK_MAX_VIEWS &&
             (out->view_id_to_viewport >> (8u * out->view_count)) != 0) {
            *field = D3D12_CACHE_LINK_FIELD_VIEWPORT_TABLE;
            return false;
         }
         if (out->viewport_output !=
             (out->view_id_to_viewport != 0 ? 1u : 0u)) {
            *field = D3D12_CACHE_LINK_FIELD_VIEWPORT_OUTPUT;
            return false;
         }
      }

      if (variants != d3d12_cache_link_view_variants(out)) {
         *field = D3D12_CACHE_LINK_FIELD_VARIANT_COUNT;
         return false;
      }
   }

   *used = length;
   return true;
}

/* 第 4 版的读校验入口：固定部分 68 字节，段组成只有几何、细分、流输出三位，
 * 变体数恒为 1。管线库尚未迁移到第 5 版时用这一组。 */
static inline bool
d3d12_cache_link_read(const uint8_t *src, size_t avail, bool has_geometry,
                      bool has_tessellation, bool has_stream_output,
                      struct d3d12_cache_link *out, size_t *used,
                      const char **field)
{
   unsigned composition = 0;

   if (has_geometry)
      composition |= D3D12_CACHE_LINK_COMPOSITION_GEOMETRY;
   if (has_tessellation)
      composition |= D3D12_CACHE_LINK_COMPOSITION_TESSELLATION;
   if (has_stream_output)
      composition |= D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT;
   return d3d12_cache_link_read_body(src, avail, D3D12_CACHE_LINK_FIXED_BYTES,
                                    composition, 1, out, used, field);
}

/* 第 5 版的读校验入口：固定部分 112 字节，composition 与条目头的变体数由调用方
 * 给出。读校验的次序与字段名见本文件顶部的说明。 */
static inline bool
d3d12_cache_link_read_v5(const uint8_t *src, size_t avail, unsigned composition,
                         unsigned variants, struct d3d12_cache_link *out,
                         size_t *used, const char **field)
{
   return d3d12_cache_link_read_body(src, avail,
                                     D3D12_CACHE_LINK_V5_FIXED_BYTES,
                                     composition, variants, out, used, field);
}

/* ---- 比对 ---------------------------------------------------------------- */

/* 建管线时的比对：只比链路块里的比对字段，次序为拓扑类型、源阶段、
 * RasterizedStream、表项数、四个步长、裁剪个数、剔除个数、各项。相同返回 NULL，
 * 否则回第一处不同的字段名。派生字段（补丁与细分控制点数、域、划分、输出拓扑）
 * 不比。 */
static inline const char *
d3d12_cache_link_compare(const struct d3d12_cache_link *request,
                         const struct d3d12_cache_link *entry)
{
   unsigned i;

   if (request->topology_type != entry->topology_type)
      return D3D12_CACHE_LINK_FIELD_TOPOLOGY;
   if (request->stream_output_stage != entry->stream_output_stage)
      return D3D12_CACHE_LINK_FIELD_SO_SOURCE_STAGE;
   if (request->rasterized_stream != entry->rasterized_stream)
      return D3D12_CACHE_LINK_FIELD_RASTERIZED_STREAM;
   if (request->so_item_count != entry->so_item_count)
      return D3D12_CACHE_LINK_FIELD_SO_ITEM_COUNT;
   for (i = 0; i < D3D12_CACHE_LINK_SO_STRIDES; i++) {
      if (request->so_strides[i] != entry->so_strides[i])
         return D3D12_CACHE_LINK_FIELD_SO_STRIDE;
   }
   if (request->clip_distance_count != entry->clip_distance_count)
      return D3D12_CACHE_LINK_FIELD_CLIP_COUNT;
   if (request->cull_distance_count != entry->cull_distance_count)
      return D3D12_CACHE_LINK_FIELD_CULL_COUNT;

   for (i = 0; i < request->so_item_count; i++) {
      const struct d3d12_cache_link_so_item *a = &request->so_items[i];
      const struct d3d12_cache_link_so_item *b = &entry->so_items[i];

      if (a->offset != b->offset || a->index != b->index ||
          a->buffer != b->buffer || a->stream != b->stream ||
          a->target != b->target || a->first_component != b->first_component ||
          a->count != b->count)
         return D3D12_CACHE_LINK_FIELD_SO_ITEM;
   }

   return NULL;
}

/* 第 5 版的比对：第 4 版的各项之后接视图实例化段，次序为视图数、掩码标志、
 * 逐视图展开、层掩码、视图号表、视口表、写视口号与四个层号。掩码标志的字段名
 * 用“view instance masking”（读校验按位报“view instancing flag”）。未知标志位
 * 不进链接块、不比。 */
static inline const char *
d3d12_cache_link_compare_v5(const struct d3d12_cache_link *request,
                            const struct d3d12_cache_link *entry)
{
   const char *field = d3d12_cache_link_compare(request, entry);
   unsigned i;

   if (field != NULL)
      return field;
   if (request->view_count != entry->view_count)
      return D3D12_CACHE_LINK_FIELD_VIEW_COUNT;
   if (request->mask_enabled != entry->mask_enabled)
      return D3D12_CACHE_LINK_FIELD_VIEW_INSTANCE_MASKING;
   if (request->per_view != entry->per_view)
      return D3D12_CACHE_LINK_FIELD_PER_VIEW;
   if (request->layer_mask != entry->layer_mask)
      return D3D12_CACHE_LINK_FIELD_LAYER_MASK;
   if (request->view_index_to_view_id != entry->view_index_to_view_id)
      return D3D12_CACHE_LINK_FIELD_VIEW_INDEX_TABLE;
   if (request->view_id_to_viewport != entry->view_id_to_viewport)
      return D3D12_CACHE_LINK_FIELD_VIEWPORT_TABLE;
   if (request->viewport_output != entry->viewport_output)
      return D3D12_CACHE_LINK_FIELD_VIEWPORT_OUTPUT;
   for (i = 0; i < D3D12_CACHE_LINK_MAX_VIEWS; i++) {
      if (request->view_layers[i] != entry->view_layers[i])
         return D3D12_CACHE_LINK_FIELD_VIEW_LAYER;
   }

   return NULL;
}

/* ---- 第 5 版的纯函数 ------------------------------------------------------ */

/* 段组成的合法性：未定义位回“stage composition unknown bits”；网格与几何、细分
 * 或流输出同在，以及视图实例化与流输出同在，回“stage composition combination”
 * （建管线时这两种组合已被拒绝）。合法返回 NULL。 */
static inline const char *
d3d12_cache_library_composition_check(unsigned composition)
{
   if ((composition & ~D3D12_CACHE_LINK_COMPOSITION_MASK) != 0)
      return D3D12_CACHE_LINK_FIELD_COMPOSITION_UNKNOWN_BITS;
   if ((composition & D3D12_CACHE_LINK_COMPOSITION_MESH) != 0 &&
       (composition & (D3D12_CACHE_LINK_COMPOSITION_GEOMETRY |
                       D3D12_CACHE_LINK_COMPOSITION_TESSELLATION |
                       D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT)) != 0)
      return D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION;
   if ((composition & D3D12_CACHE_LINK_COMPOSITION_VIEW_INSTANCING) != 0 &&
       (composition & D3D12_CACHE_LINK_COMPOSITION_STREAM_OUTPUT) != 0)
      return D3D12_CACHE_LINK_FIELD_COMPOSITION_COMBINATION;
   return NULL;
}

/* 第 5 版的阶段表。顶点系是顶点、[外壳、域]、[几何]、[像素]；网格系是
 * [放大 14]、网格 13、[像素 0]。后缀“放大”只属于网格系：顶点系给 has_task 为真
 * 返回 0。带补空片元段的组成要求末段是像素，否则返回 0。回阶段数，out 由调用方提供
 * 至少 D3D12_CACHE_LINK_STAGE_TABLE_MAX 项。 */
static inline unsigned
d3d12_cache_library_stage_table_v5(
   unsigned composition, bool has_task, bool has_pixel,
   unsigned out[D3D12_CACHE_LINK_STAGE_TABLE_MAX])
{
   unsigned count = 0;

   if (d3d12_cache_library_composition_check(composition) != NULL)
      return 0;
   if ((composition & D3D12_CACHE_LINK_COMPOSITION_DEPTH_BOUNDS_EMPTY_PIXEL) !=
          0 &&
       !has_pixel)
      return 0;

   if ((composition & D3D12_CACHE_LINK_COMPOSITION_MESH) != 0) {
      if (has_task)
         out[count++] = D3D12_GFX_SHADER_TASK;
      out[count++] = D3D12_GFX_SHADER_MESH;
   } else {
      if (has_task)
         return 0;
      out[count++] = D3D12_GFX_SHADER_VERTEX;
      if ((composition & D3D12_CACHE_LINK_COMPOSITION_TESSELLATION) != 0) {
         out[count++] = D3D12_GFX_SHADER_HULL;
         out[count++] = D3D12_GFX_SHADER_DOMAIN;
      }
      if ((composition & D3D12_CACHE_LINK_COMPOSITION_GEOMETRY) != 0)
         out[count++] = D3D12_GFX_SHADER_GEOMETRY;
   }
   if (has_pixel)
      out[count++] = D3D12_GFX_SHADER_PIXEL;

   return count;
}

/* 按视图段算出的实际份数，与 d3d12_vinst_compiled_variants 对同一份摘要相同
 * （单测同时包含两个头核对）：不启用视图实例化返回 1；逐视图展开是视图个数加层号
 * 非 0 的视图各一份层号 0 的；多视图路径带掩码标志时是层掩码的非空子集个数，
 * 不带时 1。 */
static inline unsigned
d3d12_cache_link_view_variants(const struct d3d12_cache_link *link)
{
   unsigned count;
   unsigned v;

   if (link == NULL || link->view_count == 0)
      return 1u;
   count = link->view_count > D3D12_CACHE_LINK_MAX_VIEWS
              ? D3D12_CACHE_LINK_MAX_VIEWS
              : link->view_count;
   if (link->per_view) {
      unsigned extra = 0;

      for (v = 0; v < count; v++)
         extra += link->view_layers[v] != 0 ? 1u : 0u;
      return count + extra;
   }
   if (!link->mask_enabled)
      return 1u;
   {
      unsigned bits = 0;
      uint32_t rest = link->layer_mask;

      while (rest != 0) {
         bits += rest & 1u;
         rest >>= 1u;
      }
      return (1u << bits) - 1u;
   }
}

/* FNV-1a 64：第 5 版条目校验和的原语。offset basis 与素数按规范。 */
static inline uint64_t
d3d12_cache_link_fnv1a64(const uint8_t *data, size_t size)
{
   uint64_t hash = 0xcbf29ce484222325ull;
   size_t i;

   for (i = 0; i < size; i++) {
      hash ^= data[i];
      hash *= 0x100000001b3ull;
   }
   return hash;
}

/* 条目内容的校验和：覆盖 [0,16) 与 [24,末尾)，即除偏移 16 的校验和本身之外的
 * 全部字节。内容短于 16 字节时按实际长度算。 */
static inline uint64_t
d3d12_cache_link_entry_checksum(const uint8_t *content, size_t size)
{
   uint64_t hash = 0xcbf29ce484222325ull;
   size_t i;

   if (content == NULL)
      return 0;
   for (i = 0; i < 16u && i < size; i++) {
      hash ^= content[i];
      hash *= 0x100000001b3ull;
   }
   for (i = 24u; i < size; i++) {
      hash ^= content[i];
      hash *= 0x100000001b3ull;
   }
   return hash;
}

/* ---- 存段与阶段表 -------------------------------------------------------- */

/* 第 5 版每条图形条目都存段：视图实例化按份存，补空片元段用码流字节数为 0 的
 * 合成键，网格与放大段按网格系阶段表存；段组成的合法性由
 * d3d12_cache_library_composition_check 判。 */

/* 存段条目的阶段表：顶点、[外壳、域]、[几何]、[像素]，与流水线次序相同。回阶段数
 * 并依次写阶段号（enum d3d12_gfx_shader_stage 的取值）；最多
 * D3D12_CACHE_LINK_MAX_STAGES 项，out 由调用方提供。流输出不单独占一段：顶点或域
 * 程序被放到几何句柄里时按调用方实际有的段填 has_geometry 与 has_tessellation。 */
static inline unsigned
d3d12_cache_library_stage_table(bool has_geometry, bool has_tessellation,
                                bool has_pixel,
                                unsigned out[D3D12_CACHE_LINK_MAX_STAGES])
{
   unsigned count = 0;

   out[count++] = D3D12_GFX_SHADER_VERTEX;
   if (has_tessellation) {
      out[count++] = D3D12_GFX_SHADER_HULL;
      out[count++] = D3D12_GFX_SHADER_DOMAIN;
   }
   if (has_geometry)
      out[count++] = D3D12_GFX_SHADER_GEOMETRY;
   if (has_pixel)
      out[count++] = D3D12_GFX_SHADER_PIXEL;

   return count;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CACHE_LINK_H */
