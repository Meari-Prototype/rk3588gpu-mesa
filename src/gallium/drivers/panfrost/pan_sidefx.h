/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 顶点阶段与域阶段写外部内存（或绘制拓扑带邻接）时的绘制选路，与几何链的输入装配。
 *
 * v10 的硬件顶点着色会为无效索引投机执行。顶点着色器写存储缓冲、做原子或写存储
 * 图像时，多执行的调用会把写多算（写多、计数偏大、图像落在错误的像素）。几何着色器
 * 模拟开着时，驱动可以把顶点阶段改由几何链第一步的软件顶点着色器执行：它按派发网格
 * 取顶点号，每个顶点每个实例（带索引时每个索引）执行一次，写因此正确。
 *
 * 域的硬件变体是读参数缓冲的 IDVS 顶点程序（`poly_nir_lower_tes(nir, true)`），
 * 同一个输出顶点会被着色多遍，写内存同样会重复写。写内存的域走细分链之后的几何链：
 * 细分链照发（软件顶点、外壳、细分器），几何链第一步换成域的软件变体
 *（`panfrost_tes_compile_sw`），一个索引一次调用，写每个域点一次。应用没有绑几何
 * 着色器时，这条链要在进各遍之前绑一份内部直通几何着色器，由它在 rast 段画出域的
 * 输出图元。
 *
 * 两处选路只看三个布尔值。驱动（`pan_cmdstream.c` 的 `panfrost_draw_vbo` 与
 * `pan_cmdstream_tess.c` 的 `panfrost_tess_draw_vbo`）与主机单测
 *（`pan_sidefx_test.c`）用同一份判断，单测不需要屏幕、上下文或着色器。
 */
// 文档：D3D-GSSO

#ifndef PAN_SIDEFX_H
#define PAN_SIDEFX_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/shader_enums.h"
#include "pipe/p_defines.h"
#include "util/macros.h"

enum pan_sidefx_route {
   /* 照旧：顶点阶段在硬件上执行。应用绑了几何着色器时走应用那条几何链 */
   PAN_SIDEFX_ROUTE_AS_BEFORE = 0,

   /* 绑定内部直通几何着色器，顶点着色器由几何链第一步的软件顶点着色器执行 */
   PAN_SIDEFX_ROUTE_PASSTHROUGH_GS,
};

/* 三个输入：
 *  - app_geometry_shader：这次绘制有没有应用绑的几何着色器。有则不改路：几何链第
 *    一步本来就是软件顶点着色器，副作用已经在计算路径上；
 *  - stage_writes_external_memory：这个阶段的着色器有没有写外部内存的指令
 *   （`panfrost_uncompiled_shader::writes_external_memory`，按指令扫描；流输出的写
 *    由驱动自己加，不算）；
 *  - gs_emulation_enabled：几何着色器模拟开着没有（`panfrost_screen::gs_enabled`，
 *    `RK_GS=0` 关闭）。关着时没有几何链，绘制入口也不绑几何着色器。
 *
 * 只有"否、是、是"改路；其余组合返回照旧，命令流与没有这套机制时逐条相同。 */
static inline enum pan_sidefx_route
pan_sidefx_route_stage(bool app_geometry_shader,
                       bool stage_writes_external_memory,
                       bool gs_emulation_enabled)
{
   if (gs_emulation_enabled && !app_geometry_shader &&
       stage_writes_external_memory)
      return PAN_SIDEFX_ROUTE_PASSTHROUGH_GS;

   return PAN_SIDEFX_ROUTE_AS_BEFORE;
}

/* 顶点阶段多一个输入 adjacency：绘制拓扑带邻接、又没有应用的几何着色器时，硬件没有
 * 邻接图元，同样改走内部直通几何着色器（照 Asahi hk 与 PanVK：邻接拓扑由直通几何
 * 着色器取出图元本身的顶点）。模拟关着时照旧，调用方按不支持的拓扑处理。 */
static inline enum pan_sidefx_route
pan_sidefx_route(bool app_geometry_shader, bool vs_writes_external_memory,
                 bool adjacency, bool gs_emulation_enabled)
{
   return pan_sidefx_route_stage(app_geometry_shader,
                                 vs_writes_external_memory || adjacency,
                                 gs_emulation_enabled);
}

/* 域阶段写外部内存时的同一条选路。输入的含义与顶点阶段相同，写的是域着色器的
 * `writes_external_memory`。改路时绑内部直通几何着色器，域软件变体作几何链第一步；
 * 应用绑了几何着色器时照旧（它的第一步本来就是域软件变体）。 */
static inline enum pan_sidefx_route
pan_sidefx_route_tes(bool app_geometry_shader,
                     bool tes_writes_external_memory,
                     bool gs_emulation_enabled)
{
   return pan_sidefx_route_stage(app_geometry_shader,
                                 tes_writes_external_memory,
                                 gs_emulation_enabled);
}

/* 域选路带上"几何槽是否已占用"：几何槽里是应用绑的几何着色器、或前端按域字节码
 * 建的只做流输出对象时，几何链第一步已经是域软件变体 / 那一份内部直通程序，不能再
 * 套一层域直通（再套一层会让域写两遍、流输出对象也多一层程序）。只有槽空时才按
 * 写外部内存选路。这一条判定由驱动与单测共用。 */
static inline enum pan_sidefx_route
pan_sidefx_route_tes_bound(bool geometry_slot_bound,
                           bool tes_writes_external_memory,
                           bool gs_emulation_enabled)
{
   if (geometry_slot_bound)
      return PAN_SIDEFX_ROUTE_AS_BEFORE;

   return pan_sidefx_route_tes(false, tes_writes_external_memory,
                               gs_emulation_enabled);
}

/* 没有应用几何着色器的非补丁绘制要不要绑内部直通几何着色器。在 pan_sidefx_route
 * 的三个输入之外再看 vs_stream_output：顶点着色器带流输出声明且绑着流输出目标。
 * 流输出一律经几何链（照 asahi 的 agx_needs_passthrough_gs：没有几何着色器时绑只做
 * 流输出的直通几何着色器），内部直通几何着色器带顶点着色器的声明，pre-GS 在 GPU 上
 * 截断并推进偏移。模拟关着时照旧，调用方按不支持的形态处理。线框不在这里选：
 * 见 pan_wireframe_passes。 */
enum pan_draw_gs_route {
   PAN_DRAW_GS_NONE = 0,
   PAN_DRAW_GS_PASSTHROUGH,
};

static inline enum pan_draw_gs_route
pan_draw_gs_route(bool app_geometry_shader, bool vs_writes_external_memory,
                  bool adjacency, bool vs_stream_output,
                  bool gs_emulation_enabled)
{
   if (!gs_emulation_enabled || app_geometry_shader)
      return PAN_DRAW_GS_NONE;

   if (vs_stream_output || adjacency || vs_writes_external_memory)
      return PAN_DRAW_GS_PASSTHROUGH;

   return PAN_DRAW_GS_NONE;
}

/* 送光栅化的三角形按哪种填充模式画（PIPE_POLYGON_MODE_*）。gallium 的光栅化状态按
 * 正面、背面各给一个填充模式；展开用的几何着色器只有一种输出图元，两面不同时按其中
 * 非实心的一种画两面：LINE 优先，其次 POINT（无参考：PanVK 只有一个 polygonMode；
 * 两个 D3D 前端两面总是同值，D3D9 的 D3DRS_FILLMODE 与 D3D10/11 的 FillMode 都不分
 * 正反面）。FILL_RECTANGLE 按实心处理。 */
static inline unsigned
pan_polygon_fill_mode(unsigned fill_front, unsigned fill_back)
{
   if (fill_front == PIPE_POLYGON_MODE_LINE ||
       fill_back == PIPE_POLYGON_MODE_LINE)
      return PIPE_POLYGON_MODE_LINE;

   if (fill_front == PIPE_POLYGON_MODE_POINT ||
       fill_back == PIPE_POLYGON_MODE_POINT)
      return PIPE_POLYGON_MODE_POINT;

   return PIPE_POLYGON_MODE_FILL;
}

/* 非实心填充（线框 D3D10_DDI_FILL_WIREFRAME 与 D3DFILL_WIREFRAME，gallium 的
 * PIPE_POLYGON_MODE_LINE；点填充 D3DFILL_POINT，PIPE_POLYGON_MODE_POINT）的三角形
 * 绘制分几遍画，下文统称线框。v10 的图元描述符没有填充模式字段，送光栅化的三角形由
 * 一份展开成边（或顶点）的几何着色器画成线（或点）（pan_polygon_mode_gs.c）：没有
 * 应用几何着色器时是多边形模式几何着色器（输入是顶点或域着色器的输出），应用几何
 * 着色器输出三角形时是由它改写出来的线框几何着色器。展开只给光栅化用：填充模式只作用于到达光栅化器的三角形，流输出
 * 与光栅化是两条互不影响的路，记的是展开之前的图元（D3D11.3 功能规范 15.13 节
 * "Only triangles reaching the rasterizer are affected by fill mode"；14.7 节
 * "Stream Output Is Orthogonal to Rasterization"）。
 *
 * 展开那一遍不写流输出、不计管线统计。下面三种情形要先按正常路径画一遍、只丢弃光栅化
 *（捕获遍），再画展开的一遍（光栅遍）：
 *  - stream_output：这一笔有流输出（顶点着色器的流输出经直通几何着色器、应用几何
 *    着色器带声明、几何槽里是只做流输出的对象）；
 *  - 应用几何着色器写外部内存（app_gs_side_effects）：改写出来的线框几何着色器去掉了
 *    这些写，由捕获遍执行一次；
 *  - 应用几何着色器而管线统计查询进行中（stats_query）：GSInvocations、GSPrimitives
 *    与 C 按应用几何着色器的输出记，由捕获遍记。
 * 推断依据（无参考：PanVK 与 asahi 对这三种情形都没有线框展开，PanVK 按实心画）：
 * 两遍各自的结果与一遍画出的结果在流输出、内存写、统计与像素上逐项相同，只有顶点、
 * 外壳与域阶段（以及应用几何着色器结果被读的原子）执行两次，调用方遇到这些阶段写
 * 外部内存时写一行原因。
 *
 * 模拟关着（RK_GS=0）时没有几何链，按实心画（PAN_WIREFRAME_FILLED），调用方写原因。 */
enum pan_wireframe_passes {
   PAN_WIREFRAME_NONE = 0,  /* 不是线框三角形，仍然画 */
   PAN_WIREFRAME_FILLED,    /* 模拟关着，按实心画 */
   PAN_WIREFRAME_ONE_PASS,  /* 只画展开的一遍 */
   PAN_WIREFRAME_TWO_PASSES, /* 捕获遍 + 光栅遍 */
};

static inline enum pan_wireframe_passes
pan_wireframe_passes(bool wireframe_triangles, bool gs_emulation_enabled,
                     bool stream_output, bool app_geometry_shader,
                     bool app_gs_side_effects, bool stats_query)
{
   if (!wireframe_triangles)
      return PAN_WIREFRAME_NONE;

   if (!gs_emulation_enabled)
      return PAN_WIREFRAME_FILLED;

   if (stream_output ||
       (app_geometry_shader && (app_gs_side_effects || stats_query)))
      return PAN_WIREFRAME_TWO_PASSES;

   return PAN_WIREFRAME_ONE_PASS;
}

/* 间接绘制命令里起始顶点与起始实例两个字的序号。命令的排布照
 * D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS（五个字：索引数、实例数、首个索引、
 * 基准顶点、起始实例）与 D3D11_DRAW_INSTANCED_INDIRECT_ARGS（四个字：顶点数、实例数、
 * 起始顶点、起始实例）[SDK: d3d11.h]，与 VkDraw[Indexed]IndirectCommand 相同。软件
 * 顶点着色器的顶点号 = 索引（或线程号）+ 带索引时的基准顶点 / 不带索引时的起始顶点，
 * 所以 vertex_base 一字带索引时取 3、不带时取 2。 */
struct pan_indirect_draw_words {
   int vertex_base;
   int instance;
};

static inline struct pan_indirect_draw_words
pan_indirect_draw_words(unsigned index_size)
{
   return index_size ? (struct pan_indirect_draw_words){3, 4}
                     : (struct pan_indirect_draw_words){2, 3};
}

/* 改路的补丁绘制结束后几何槽与脏位取哪一组：改路时恢复保存值，没有改路时保持当前
 * 值。驱动与单测共用；改路时几何槽里是临时绑的内部直通程序，不能留给下一次绘制
 *（内部拷贝保存的是应用/前端绑的状态，见 pan_blit_save.h）。 */
struct pan_sidefx_saved_slot {
   void *slot;
   unsigned dirty;
};

static inline struct pan_sidefx_saved_slot
pan_sidefx_restore_after_tes_routing(bool routed,
                                     struct pan_sidefx_saved_slot saved,
                                     struct pan_sidefx_saved_slot current)
{
   return routed ? saved : current;
}

/* 几何链的输入装配（软件顶点变体的派发数与几何链看到的拓扑）。参考 PanVK 的
 * csf/panvk_vX_cmd_gs.c 与 Asahi 的 agx_draw_without_restart：
 *  - 不带索引，或带索引且不认图元重启：几何链按原拓扑取行，软件顶点变体每个索引
 *   （或顶点位置）执行一次，派发数 = 绘制给的数；
 *  - 带索引且认图元重启：GPU 上的展开内核（libpan 的 panlib_gs_unroll_restart）把索引按
 *    切断值切段、每段按原拓扑取窗，展开成分解后的列表拓扑（u_decomposed_prim）。CPU
 *    只知道上界：不带切断时的图元数 × 每图元顶点数，切断只会让实际数量变小。
 *    派发数、各缓冲的大小都按这个上界取，实际数量由 setup 内核在 GPU 上写进参数缓冲，
 *    多出来的线程由越界判断丢掉。展开后软件顶点变体按展开出的每个位置执行一次：
 *    D3D11 功能规范 9.2 节只要求 IA 产生的每个顶点在缓存未命中时调用一次，展开后的
 *    调用数符合规范。
 * D3D 的带索引绘制恒置 primitive_restart（d3d10umd 的 Draw.cpp），所以 D3D 的带索引
 * 绘制都走第二条。 */
struct pan_gs_input_assembly {
   enum mesa_prim in_mode;   /* 几何链按它取行（poly_geometry_params 的 input_topology） */
   uint64_t vs_count;        /* 软件顶点变体的派发数（每实例）；展开时是上界 */
   unsigned prims;           /* 每实例的输入图元数；展开时是上界 */
   bool unroll_restart;      /* 在 GPU 上展开图元重启 */
   uint64_t unroll_bytes;    /* 展开后索引的字节数上界（不展开时为 0） */
};

static inline struct pan_gs_input_assembly
pan_gs_input_assembly(enum mesa_prim mode, unsigned count, unsigned index_size,
                      bool primitive_restart)
{
   struct pan_gs_input_assembly ia = {
      .in_mode = mode,
      .vs_count = count,
      .prims = u_decomposed_prims_for_vertices(mode, (int)MIN2(count, INT32_MAX)),
      .unroll_restart = false,
      .unroll_bytes = 0,
   };

   if (!index_size || !primitive_restart)
      return ia;

   const enum mesa_prim list = u_decomposed_prim(mode);

   ia.in_mode = list;
   ia.unroll_restart = true;
   ia.vs_count = (uint64_t)ia.prims * mesa_vertices_per_prim(list);
   ia.unroll_bytes = ia.vs_count * index_size;
   return ia;
}

#endif /* PAN_SIDEFX_H */
