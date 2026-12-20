/*
 * Copyright 2023 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "poly/geometry.h"
#include "nir.h"
#include "shader_enums.h"

struct nir_def *poly_load_per_vertex_input(struct nir_builder *b,
                                           nir_intrinsic_instr *intr,
                                           struct nir_def *vertex);

nir_def *poly_nir_load_vertex_id(struct nir_builder *b, nir_def *id);

bool poly_nir_lower_sw_vs(struct nir_shader *s);

bool poly_nir_lower_vs_before_gs(struct nir_shader *vs);

struct poly_gs_info {
   /* Output primitive mode for geometry shaders */
   enum mesa_prim mode;

   /* Number of words per primitive in the count buffer */
   unsigned count_words;

   /* Per-input primitive stride of the output index buffer */
   unsigned max_indices;

   /* Whether the GS includes transform feedback at a compile-time level */
   bool xfb;

   /* Whether a prefix sum is required on the count outputs. Implies xfb */
   bool prefix_sum;

   /* Whether the GS writes to a stream other than stream #0 */
   bool multistream;

   /* Shape of the rasterization draw, named by the instance ID */
   enum poly_gs_shape shape;

   /* Static topology used if shape = POLY_GS_SHAPE_STATIC_INDEXED */
   uint8_t topology[64];

   /* rk3588gpu-win：每次调用在转交区（poly_geometry_params::atomic_results_heap）里占的
    * 32 位字数。转交区存两类结果：结果被用到的原子的返回值，以及结果取决于通道
    * 组成的子组运算（ballot、reduce、通道号等）的结果。两类按指令次序共用一个
    * 序号，字数相加，合计不超过 poly_nir_lower_gs.c 的
    * POLY_GS_ATOMIC_RESULT_MAX_WORDS。0 表示不转交：两类结果都没有，或者调用方
    * 没有打开 poly_gs_debug::forward_atomic_results。 */
   uint32_t atomic_result_words;

   /* rk3588gpu-win：动态索引形状（POLY_GS_SHAPE_DYNAMIC_INDEXED）下，主 GS 写进输出索引
    * 缓冲的索引值里每个展开后的输入图元占的跨度：输出顶点数取整到 2 的幂，再乘
    * 流号的乘数（output_vertex_id_pot_stride 与 stream_multiplier）。展开后的
    * 图元号是 (实例号 << primitives_log2) + 图元号，所以一次绘制的最大索引值是
    * ((实例数 - 1) × 2^primitives_log2 + 每实例图元数) × 本字段 - 1，驱动按它判
    * 32 位索引放不放得下。其余形状为 0（索引值不随图元数增长）。 */
   uint32_t index_value_stride;

   /* rk3588gpu-win：输入是未细分的补丁（MESA_PRIM_PATCHES）时编译时的每补丁控制点数
    * （info.gs.vertices_in）。rast 与主 GS 按它从输入缓冲取每个补丁的控制点；
    * 绘制的补丁控制点数与它不同时会读错或越界，驱动据此丢弃这次绘制。其余输入
    * 图元为 0。 */
   uint32_t patch_vertices;

   /* rk3588gpu-win：rast 按图元展开时每个图元的 rast 顶点数，0 表示不展开。展开时 rast
    * 的绘制是：无索引、拓扑取 u_decomposed_prim(mode) 的列表、每个实例最多
    * rast_expand_prims 个图元、实例数 = 总调用数（几何参数缓冲的 grid[0] ×
    * grid[1]，即静态形状原有的实例数）。把图元号 p 与角号 k 换成 rast 顶点号
    * p × 本字段 + k。超出本实例实际图元数的那些由 rast 把位置写成 NaN 丢弃，所以
    * 画多了不影响结果，只多派发顶点。 */
   uint32_t rast_expand_vertices;

   /* rk3588gpu-win：展开时每个实例最多画的图元数。静态数量的形状是实际图元数，动态形状
    * 是最坏情形的上界。 */
   uint32_t rast_expand_prims;
};

/* rk3588gpu-win：rast 按图元展开时，图元的第 corner 个角在条带里的位置偏移。次序按
 * Vulkan 的次序表（primsrast.adoc 的 primsrast-barycentric-order-table）：三角形带的
 * 偶数图元是 0、1、2，奇数图元是 0、2、1；列表没有这个换序，每个图元都是
 * (0, 1, ..., n - 1)。线与点缺的角取有效顶点里下标最大的一个（多余角与上一个角是
 * 同一个顶点）。 */
static inline unsigned
poly_rast_corner_offset(unsigned vertices_per_prim, bool list, unsigned prim,
                        unsigned corner)
{
   if (corner >= vertices_per_prim)
      return vertices_per_prim - 1;

   if (!list && vertices_per_prim == 3 && (prim & 1))
      return corner == 1 ? 2 : corner == 2 ? 1 : 0;

   return corner;
}

/* rk3588gpu-win：这个角是不是它那个输出顶点在条带/列表里的第一次出现。流输出写按它去重：
 * 条带里首图元的角都是新顶点、之后每个图元只新引入位置偏移 vertices_per_prim - 1 的
 * 那一个顶点；列表里每个角都是不同的顶点，全部要写。缺的角与上一个角是同一个顶点，
 * 不写。 */
static inline bool
poly_rast_corner_is_first(unsigned vertices_per_prim, bool list, unsigned prim,
                          unsigned corner)
{
   if (corner >= vertices_per_prim)
      return false;

   if (list)
      return true;

   if (prim == 0)
      return true;

   return poly_rast_corner_offset(vertices_per_prim, list, prim, corner) ==
          vertices_per_prim - 1;
}

/* rk3588gpu-win：几何着色器各顶点流的计数布局（poly_nir_lower_gs 数出的结果）。
 * static_count[i] 是第 i 条流每次调用发出的流输出图元数，编译时数不出时为 -1；
 * count_index[i] 是这条流在计数缓冲里的序号，静态时为 -1；count_words 与
 * prefix_sum 同 poly_gs_info 的同名字段。 */
struct poly_gs_count_layout {
   int static_count[POLY_MAX_VERTEX_STREAMS];
   int count_index[POLY_MAX_VERTEX_STREAMS];
   uint32_t count_words;
   bool prefix_sum;
};

/* rk3588gpu-win：重心坐标与按顶点读的 varying 槽表。由 PanVK 的 panvk_bary_assign_slots
 * 分配，几何着色器的 rast 段与片元段的降低共用同一份。槽号是 gl_varying_slot 的
 * 值，-1 表示没分配。
 *
 * - bary_persp：重心坐标的透视插值槽；bary_linear：线性插值槽。两个槽都写三个角
 *   各自的单位向量。Valhall 取 varying 只能按 flat 或透视插值（
 *   pan_nir_lower_noperspective.c 文件头），线性插值由后端按槽记的 noperspective
 *   位乘 W 实现，两种方式不能对同一个槽的每次读分别生效，所以分两个槽。
 * - copy1[i]、copy2[i]：按顶点读的槽 i 的第 2、3 个角的值所写的槽；-1 表示槽 i
 *   不在 per_vertex_slots 里。
 */
struct poly_bary_slots {
   int bary_persp;
   int bary_linear;
   int copy1[NUM_TOTAL_VARYING_SLOTS];
   int copy2[NUM_TOTAL_VARYING_SLOTS];
};

/* rk3588gpu-win：调用方交给 poly_nir_lower_gs 的选项。各项缺省为假；全为假时生成的 NIR
 * 与不带这些选项时相同。
 */
struct poly_gs_debug {
   /* 每次流输出顶点写在 xfb_trace 里留一条记录。panfrost 驱动按环境变量
    * RK_GS_XFB_TRACE 设置。 */
   bool xfb_trace;

   /* 主 GS 把两类结果写进转交区，rast 段在同一位置读回同一个值：结果被用到的原子
    * 的返回值（原子只在主 GS 里执行，不转交时 rast 取 0），以及结果取决于通道组成
    * 的子组运算的结果（同一次调用在 rast 里落在不同的子组与通道上，不转交时 rast
    * 重算出的值与主 GS 不同）。两类都由这一项控制。打开时调用方每次绘制都要填
    * poly_geometry_params::atomic_results_heap，大小见
    * poly_gs_info::atomic_result_words。 */
   bool forward_atomic_results;

   /* rk3588gpu-win：调用方保证几何着色器每条输出条带（两次 EndPrimitive 之间）至少有
    * 这么多个顶点。动态数量时 max_indices 按"每条带都只有这么多个顶点、各带一个
    * 重启"留位。0 表示不保证，按输出图元的最少顶点数（mesa_vertices_per_prim）
    * 留位。只对线带与三角形带有意义；点没有重启，忽略这一项。 */
   unsigned min_strip_vertices;

   /* rk3588gpu-win：几何着色器是多边形模式换法并进带流输出的应用几何着色器之后的结果
    * （输出线带或点）。为真时流输出仍按换法之前的三角形记账与写：输出线带时每条
    * 条带的前 3 个顶点是一个三角形，输出点时每 3 个连续的点是一个三角形，次序都已
    * 是流输出的顶点次序；每个三角形记一个流输出图元，每图元 3 个顶点。换法保证每个
    * 三角形恰好一条 4 个顶点的条带或 3 个点。 */
   bool xfb_polygon_mode_triangles;

   /* rk3588gpu-win：只给流输出读的输出槽（换法另写的原值，见
    * panvk_polygon_mode_gs.h 的 PANVK_POLYGON_MODE_XFB_SHADOW_BITS）。rast 不把它们
    * 交给光栅化，outputs_written 里也去掉。 */
   uint64_t xfb_only_outputs;

   /* rk3588gpu-win：不为 NULL 时，rast 的流输出写按这份计数布局取每次调用之前的图元数，
    * 不按本着色器自己数出的布局。多边形模式变体的 count 与 pre-GS 两段取应用几何
    * 着色器的，计数缓冲由那两段写，变体的 rast 必须按同一份布局读。 */
   const struct poly_gs_count_layout *count_layout;

   /* rk3588gpu-win：不为 NULL 时，poly 把本着色器数出的计数布局写在这里。 */
   struct poly_gs_count_layout *count_layout_out;

   /* rk3588gpu-win：为真时 rast 段按输出图元展开，除每个角的输出顶点外另写重心坐标：
    * 角 0、1、2 各把单位向量 (1,0,0)、(0,1,0)、(0,0,1) 写进 poly_bary_slots 的两个
    * 重心坐标槽，片元段按插值方式读它即得 BaryCoordKHR / BaryCoordNoPerspKHR
    * （见 panvk_nir_lower_fs_bary.h）。为真时 rast 的绘制形状变为
    * poly_gs_info::rast_expand_vertices 与 rast_expand_prims 两项，见那两项的说明。
    */
   bool barycentric;

   /* rk3588gpu-win：片元段按顶点读的 varying 槽（位号即 varying 槽号）。rast 段为每个槽
    * 另写两份副本（槽号见 poly_bary_slots 的 copy1、copy2），三个角写同一组值、片
    * 元段按平直插值读，无论 provoking 顶点是哪一个读到的都是同一组原值。 */
   uint64_t per_vertex_slots;

   /* rk3588gpu-win：重心坐标与按顶点读的槽表。barycentric 或 per_vertex_slots 不为缺省时
    * 必须给出，rast 段按它写槽；同一份表由调用方交给片元段的降低
    * （panvk_nir_lower_fs_bary），两段的槽号因此一致。 */
   const struct poly_bary_slots *bary_slots;
};

/* 流输出写记录的缓冲布局，rast 段（poly_nir_lower_gs.c 的 write_xfb_trace）与读回
 * 记录的驱动共用。缓冲开头是 POLY_XFB_TRACE_HEADER_WORDS 个字的头（魔数、驱动写的
 * 绘制序号、记录条数、0），其后每条记录 POLY_XFB_TRACE_WORDS 个字，各字的含义见
 * write_xfb_trace 前的说明。记录下标是
 * ((rast 顶点号 * POLY_XFB_TRACE_SLOTS + 槽) * POLY_XFB_TRACE_COPIES + 份数)，
 * rast 顶点号不小于 POLY_XFB_TRACE_IDS 的写不记。 */
#define POLY_XFB_TRACE_MAGIC        0x58464254u
#define POLY_XFB_TRACE_HEADER_WORDS 4
#define POLY_XFB_TRACE_WORDS        20
#define POLY_XFB_TRACE_IDS          1024
#define POLY_XFB_TRACE_SLOTS        3
#define POLY_XFB_TRACE_COPIES       4

bool poly_nir_lower_gs(struct nir_shader *gs, struct nir_shader **gs_count,
                       struct nir_shader **gs_copy, struct nir_shader **pre_gs,
                       struct poly_gs_info *info,
                       const struct poly_gs_debug *debug);

bool poly_nir_lower_tcs(struct nir_shader *tcs);

/* 挡掉外壳着色器派发网格折实例数上限时多出来的工作组，见 poly_nir_lower_tess.c。
 * 要在 poly_nir_lower_tcs 之后、降掉 *_poly 内部指令之前调用。 */
void poly_nir_guard_tcs_patches(nir_shader *tcs);

bool poly_nir_lower_tes(struct nir_shader *tes, bool to_hw_vs);

uint64_t poly_tcs_per_vertex_outputs(const struct nir_shader *nir);

unsigned poly_tcs_output_stride(const struct nir_shader *nir);

bool poly_nir_lower_sysvals(struct nir_shader *nir);
