/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 细分链顶点与外壳两段的参数填法（纯逻辑，驱动与主机单测共用一份）。
 *
 * 一次补丁绘制的两段派发（软件顶点着色器、外壳计算程序）之前，驱动把每笔绘制
 * 才定的值落成 poly 的两份参数结构：
 *  - poly_vertex_params：软件顶点着色器读（输出掩码、网格、顶点输出缓冲的地址），
 *    外壳的控制点输入也从这份参数找同一个输出缓冲；
 *  - poly_tess_params：外壳与后面的细分器、前缀和内核读。静态字段（划分、点
 *    模式、等值线、绕向、输出控制点数、补丁常量数）由 pan_tess_params.h 的
 *    换算按两阶段的声明填，这里填每笔绘制才定的：补丁数、字步长与各缓冲地址。
 *
 * rast 段（域着色器绘制）的绘制图元也从这里出（pan_tess_rast_prim）：细分输出
 * 的点 / 线 / 三角形决定 IDVS 画哪种图元、FS 变体选哪一份；同一处的
 * pan_tess_rast_state 另出面朝向位与点大小（输出拓扑与绕向的换算）。
 *
 * 细分器内核按固定偏移读整份 poly_tess_params，填漏的字段会按上一笔的残留地址
 * 取数，所以填法入口先清零。写成头文件里的静态函数与 pan_tess_plan.h 同一理由：
 * 电脑上没有能执行细分的设备，单测是本机唯一能核这两份参数的途径。
 *
 * 缓冲的分配、参数的上传与 sysval 的接线在 pan_tess.c 的 panfrost_tess_chain_
 * vs_hull；两段的派发与段间等待在 pan_csf.c（按架构编译）。本文件不做其中任何
 * 一件。
 *
 * 带索引的补丁绘制由 GPU 取索引：软件顶点参数指应用的索引缓冲（起始索引处），
 * 软件顶点着色器按派发线程号取索引、再加基准顶点（load_first_vertex），派发时属性
 * 偏移给 0，与几何着色器路径同一做法（pan_gs.c 的 panfrost_gs_vs_sw_nir）。
 *
 * 后面接几何着色器时，几何链的输入是细分输出：索引缓冲由细分器写进 heap（只有 GPU
 * 地址），索引数由前缀和写进输出绘制参数，几何链的 setup 内核在 GPU 上读它（数量
 * 不回到 CPU）；几何着色器的输入图元声明还要与细分输出的图元相符
 *（pan_tess_gs_input_matches），不符时整次不画。
 */
// 文档：D11-TESS-CHAIN、D11-TESS-DS、D11-TESS-TGSO

#ifndef PAN_TESS_CHAIN_H
#define PAN_TESS_CHAIN_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pan_tess_params.h"
#include "pan_tess_plan.h"
#include "poly/geometry.h"

/* 一次细分绘制由顶点与外壳两段交到后面各段（细分器、前缀和、域着色器绘制）的
 * 取值。地址都是 GPU 侧：五块缓冲在批内存池（pan_tess.c 分配），heap 基址来自
 * 细分 heap（panfrost_tess_batch_heap）。kernel 由参数换算选出，细分器的派发按
 * 它选预编译程序。params 为 0 表示这一笔没有可派发的东西（空绘制或分配失败），
 * 调用方据此跳过后面各段。 */
struct pan_tess_chain {
   /* poly_tess_params 的 GPU 地址（sysval PAN_SYSVAL_POLY_TESS_PARAMS 从上下文
    * 取同一个值）。 */
   uint64_t params;

   /* 软件顶点输出缓冲：软件顶点着色器写控制点，外壳按 poly_vertex_params 的
    * 输出掩码读。诊断日志用；派发本身不读它。 */
   uint64_t vertex_output;

   /* 四块参数缓冲排成的一段（次序即填的次序）：外壳输出、坐标分配表、计数、
    * 输出绘制参数（前缀和写前三个字）。 */
   uint64_t tcs_buffer;
   uint64_t coord_allocs;
   uint64_t counts;
   uint64_t out_draws;

   /* 细分 heap：描述符（poly_heap，本批的细分绘制共用，填进
    * poly_tess_params::heap，内核从它往后分域点与索引缓冲）与缓冲基址（域点按
    * 基址 + coord_allocs[补丁号] 取，域着色器绘制读的 u32 索引缓冲也从这一块的
    * 基址起）。 */
   uint64_t heap_desc;
   uint64_t heap_base;

   /* 管线统计的三个 GPU 地址与累加开关。查询进行中才有，没有查询时三个地址都是
    * 0，细分器与前缀和都不进累加分支（不凭空加数）：
    *  - statistic：细分器累加域点数的那一格（poly_tess_params::statistic），一次
    *    域着色器调用对应一个域点；
    *  - c_primitives、c_invocations：前缀和累加细分输出图元的两格，后面没有几何
    *    着色器时进 C 的两个字段；
    *  - increment_stats：0 表示前缀和不累加。后面接几何着色器时为 0——那些图元
    *    由几何链的 pre-GS 在 GPU 上数，两处都加就把同一个图元数算两遍。 */
   uint64_t statistic;
   uint64_t c_primitives;
   uint64_t c_invocations;
   unsigned increment_stats;

   /* 参数换算选出的细分内核（等值线、三角、四边形）。 */
   enum pan_tess_kernel kernel;

   /* 间接补丁绘制（indirect_draw 非 0，参数缓冲里这一笔命令的 GPU 地址）：补丁数与
    * 外壳输出缓冲、坐标分配表、计数、软件顶点输出缓冲由 setup 内核在 GPU 上算并从
    * 细分 heap 分，上面那几个地址为 0。setup 内核读下面几项：
    *  - wg_counts：三段的工作组数（软件顶点、外壳、细分器各一份
    *    VkDispatchIndirectCommand，间隔 PAN_TESS_WG_COUNT_STRIDE 字节）；
    *  - vertex_params：软件顶点着色器的 poly_vertex_params；
    *  - index_buffer、index_size、index_range_el：带索引时应用的索引缓冲起点与
    *    项数（首个索引在命令里）；
    *  - vs_outputs：软件顶点变体的输出掩码。
    * vertex_base_word 与 instance_word 是命令里起始顶点（带索引时是基准顶点）与起始
    * 实例两个字的序号（pan_sidefx.h 的 pan_indirect_draw_words）。 */
   uint64_t indirect_draw;
   uint64_t wg_counts;
   uint64_t vertex_params;
   uint64_t index_buffer;
   unsigned index_size;
   unsigned index_range_el;
   uint64_t vs_outputs;
   int vertex_base_word;
   int instance_word;
};

/* 间接补丁绘制的三份工作组数之间的间隔（字节）：每份是 VkDispatchIndirectCommand
 * 的三个 32 位字，按 16 字节对齐排。 */
#define PAN_TESS_WG_COUNT_STRIDE 16

/* 填 *tp 的每笔绘制才定的字段，并把选出的内核写进 *kernel。返回
 * PAN_TESS_PARAMS_OK 时全部填好；失败时 *tp 已清零、*kernel 不改动，调用方
 * 不上传、不派发，把原因与取值写进日志。
 *
 * 入口先清零整份结构：细分器按固定偏移读整份，上一笔的残留地址会被内核当成
 * 本笔的缓冲。清零同时落定三类"本驱动不填"的字段：
 *  - index_buffer：u32 索引缓冲由前缀和内核从 heap 分出来后自己写；
 *  - tess_level_outer_default / inner_default：D3D 的细分因子全部由外壳写进
 *    输出缓冲，没有缺省因子一说；
 *  - flip_v：保留字，细分器内核与降低后的域着色器都不读它，恒写 0。域原点只
 *    改绕向的解释（落进 ccw），不改域坐标；这个字留着是为了不改结构体的字节
 *    布局，见 poly/tessellator.h。
 * 统计地址不在这里清零就完了：查询进行中时 statistic 取 chain->statistic（细分器
 * 累加域点数），没有查询时保持 0（内核据此不累加）。
 *
 * 声明按两阶段的分工拼（划分、输出拓扑、点模式与绕向取外壳的 NIR，域取域自己
 * 声明的域，见 dispatch-chain/design.md 的交接口径）。静态字段交给
 * pan_tess_fill_static_params；外壳的逐顶点输出掩码（poly 的布局与外壳写的
 * 位置都以它排）与每补丁的字节步长取编译外壳的计算变体时记下的那组值。
 *
 * input_cp_count 是上下文记下的每补丁控制点数（pipe 的 set_patch_vertices），
 * 计划没有把它带出来，这里单独传。 */
static inline enum pan_tess_params_status
pan_tess_chain_fill_params(struct poly_tess_params *tp,
                           enum pan_tess_kernel *kernel,
                           const struct pan_tess_declaration *decl,
                           const struct pan_tess_draw_plan *plan,
                           const struct pan_tess_chain *chain,
                           unsigned input_cp_count, unsigned output_stride,
                           uint64_t tcs_per_vertex_outputs)
{
   memset(tp, 0, sizeof(*tp));

   const enum pan_tess_params_status status =
      pan_tess_fill_static_params(decl, tp, kernel);
   if (status != PAN_TESS_PARAMS_OK)
      return status;

   tp->heap = chain->heap_desc;
   tp->patch_coord_buffer = chain->heap_base;
   tp->coord_allocs = chain->coord_allocs;
   tp->out_draws = chain->out_draws;
   tp->tcs_buffer = chain->tcs_buffer;
   tp->counts = chain->counts;
   tp->statistic = chain->statistic;

   /* 补丁数与字步长按与 PanVK 共用的纯函数填（pan_tess_draw.h）。字步长：poly 的布局
    * 按 4 字节字排（poly_tcs_out_stride_el），驱动侧的字节步长是它的 4 倍。计划已核对
    * 步长是 4 的倍数，这里除得尽。 */
   const struct pan_tess_sizes sizes = {
      .status = PAN_TESS_SIZE_OK,
      .patches_per_instance = plan->patches_per_instance,
      .nr_patches = plan->patch_count,
   };

   pan_tess_fill_draw_fields(tp, &sizes, input_cp_count, output_stride / 4,
                             tcs_per_vertex_outputs);

   return PAN_TESS_PARAMS_OK;
}

/* rast 段（域着色器绘制）的绘制图元：点模式输出点、等值线域输出线、其余
 * （三角与四边形域）输出三角形。取值与 poly_tess_params 的 points_mode /
 * isolines 同源（pan_tess_fill_static_params 的同两个字段），点精灵等 FS 变体
 * 与 tiler 状态都按它取。绕向（顺 / 逆时针）不改图元，落在 tiler 的面朝向
 * 状态里（pan_tess_rast_state）；未指定的域到不了这里（参数换算先拒绝）。 */
static inline enum mesa_prim
pan_tess_rast_prim(bool point_mode, unsigned domain)
{
   if (point_mode)
      return MESA_PRIM_POINTS;
   if (domain == TESS_PRIMITIVE_ISOLINES)
      return MESA_PRIM_LINES;
   return MESA_PRIM_TRIANGLES;
}

/* 点输出拓扑的点大小。D3D 的细分输出点是 1 像素见方：外壳与域都没有点大小的
 * 声明，光栅化状态里也没有这一项（本前端建光栅化状态时固定填 1.0）。
 * 这个值在 v10 的细分点模式里读不到：点模式下 poly 一定补一条 gl_PointSize 的
 * 写（nir_lower_default_point_size，值是 1.0），tiler 按编译产物的
 * writes_point_size 走大小数组（cfg.size_array），不看光栅化状态这一项。两条
 * 路的值同为 1.0，这里只是程序不写点大小时的最后处理。 */
#define PAN_TESS_POINT_SIZE 1.0f

/* rast 段送给硬件的绘制状态：绘制图元、面朝向位与点大小。 */
struct pan_tess_rast_state {
   /* 细分输出的图元，见 pan_tess_rast_prim */
   enum mesa_prim prim;

   /* 送 tiler 的面朝向位（`DCD_FLAGS_0` 的 `front_face_ccw`）：为真表示硬件的
    * 正面是逆时针。点与线的输出没有面朝向，这一位不读。 */
   bool front_ccw;

   /* 点输出拓扑的点大小；其余输出拓扑不读这个值（线的宽度取光栅化状态） */
   float point_size;
};

/* 由声明的输出拓扑（`point_mode`、`ccw` 与域三个字段，取值见
 * pan_tess_fill_static_params）与光栅化状态的 `FrontCounterClockwise` 算 rast
 * 段的绘制状态。
 *
 * 面朝向的换算：细分器总按它自己的顺时针次序写三角形的索引，参考实现只在输出
 * 拓扑是逆时针时换后两个顶点（gallium 的 `DefineClockwiseTriangle`，poly 把这一步
 * 留给软件变体的 `poly_load_tes_index`）。硬件变体的 rast 段直接按索引绘制，看到
 * 的一面因此与声明的逆时针相反：把面朝向位取反一次，等于把后两个索引换回来，
 * 剔除与两面模板的前后都跟着这一位走。声明的顺时针与细分器的次序一致，取光栅化
 * 状态的原值。
 *
 * 剔除方式不进换算：点与线不是多边形，硬件那两位按图元类型挡掉（`csf_emit_draw_state`
 * 只在三角形上置剔除位），D3D 也按这个口径。 */
static inline struct pan_tess_rast_state
pan_tess_rast_state(bool point_mode, bool ccw, unsigned domain,
                    bool front_counter_clockwise)
{
   const enum mesa_prim prim = pan_tess_rast_prim(point_mode, domain);

   /* 与 poly_tess_params::ccw 同一个判定（pan_tess_draw.h 的 pan_tess_winding_swap）：
    * 只在三角形上换算，点与等值线没有面朝向；D3D 的域原点恒为左上 */
   const bool flip_winding = pan_tess_winding_swap(
      (enum tess_primitive_mode)domain, point_mode, ccw, false);

   return (struct pan_tess_rast_state){
      .prim = prim,
      .front_ccw = front_counter_clockwise != flip_winding,
      .point_size = PAN_TESS_POINT_SIZE,
   };
}

/* 几何着色器的输入图元声明（`gso->nir->info.gs.input_primitive`）与细分输出的图元
 * 是否相符。细分输出只有点、线、三角形三个取值（pan_tess_rast_prim），所以这一条
 * 就是相等判定：D3D 的几何着色器还能声明邻接族（lineadj、triangleadj），邻接要多给
 * 两个相邻顶点，细分器不产出它们，邻接因此一律算不符。
 *
 * 不符时整次不画：几何链的输入装配按几何着色器的声明取顶点，细分输出的每图元顶点数
 *（1、2、3）与邻接的 4、6 不同，装配会读到顶点输出缓冲的行之外。没有细分时的同一
 * 条判定在 panfrost_gs_draw_supported（`u_decomposed_prim(info->mode)` 与声明比）。 */
static inline bool
pan_tess_gs_input_matches(enum mesa_prim declared, enum mesa_prim tess_output)
{
   return declared == tess_output;
}

/* 填软件顶点着色器的参数。outputs 是软件变体记下的输出掩码
 *（panfrost_uncompiled_shader::vs_sw_outputs），顶点输出缓冲的布局与外壳读控制
 * 点的位置都以它排，计划里软件顶点输出缓冲的字节数用的也是同一个掩码，三处
 * 必须同值。网格照计划的三段网格：工作组 1×1×1、工作组数（顶点数，实例数，1），
 * poly 按全局调用号算输出行号，越界线程由程序自己丢。
 *
 * 带索引时另填 index_buffer 三件套：应用索引缓冲在起始索引处的 GPU 地址、索引宽度
 *（1、2 或 4 字节）与从那里起的可用项数。软件变体按 index_size_B 取索引（越界的索引读
 * 第 0 项以免越界访问，结果为 0），再加基准顶点（load_first_vertex），与几何着色器路径同一口径。不带索引时
 * 三件套为 0，软件变体按线程号加起始顶点取顶点。 */
static inline void
pan_tess_chain_fill_vertex_params(struct poly_vertex_params *vp,
                                  const struct pan_tess_draw_plan *plan,
                                  uint64_t outputs, uint64_t output_buffer,
                                  uint64_t index_buffer,
                                  unsigned index_size_B,
                                  unsigned index_range_el)
{
   const uint32_t wg[3] = {1, 1, 1};

   poly_vertex_params_init(vp, outputs, wg);
   poly_vertex_params_set_draw(vp, plan->vs_grid[0], plan->vs_grid[1]);
   vp->output_buffer = output_buffer;

   vp->index_buffer = index_buffer;
   vp->index_size_B = index_buffer ? index_size_B : 0;
   vp->index_buffer_range_el = index_buffer ? index_range_el : 0;
}

#endif /* PAN_TESS_CHAIN_H */
