/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 顶点阶段写外部内存（或邻接拓扑）时的绘制选路与几何链的输入装配（pan_sidefx.h），
 * 主机单测。
 *
 * 选路是纯函数，输入四个布尔值。这里把 16 种组合逐个走一遍，核对只有"应用没有几何
 * 着色器、几何着色器模拟开着"且"顶点着色器写外部内存或拓扑带邻接"时改路。
 *
 * 另核一条容易写错的输入：不写内存、只带流输出的顶点着色器不走直通几何着色器。
 * 这类着色器在 panfrost 上的 writes_external_memory 为假：pan_shader.c 的
 * panfrost_nir_writes_external_memory 按 nir_intrinsic_writes_external_memory 逐条
 * 指令扫描，流输出的写是驱动自己加的（nir_shader_info::writes_memory 在带流输出时
 * 也为真，所以没有用它）。所以单测按 writes_external_memory = false 输入。
 * 文档：D3D-GSSO
 */

#include <stdbool.h>
#include <stdio.h>

#include "util/macros.h"

#include "pan_sidefx.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static const char *
route_name(enum pan_sidefx_route route)
{
   switch (route) {
   case PAN_SIDEFX_ROUTE_AS_BEFORE:
      return "as before";
   case PAN_SIDEFX_ROUTE_PASSTHROUGH_GS:
      return "passthrough geometry shader";
   default:
      return "unknown";
   }
}

/* 16 种组合：四个布尔值的所有取值。改路的判据是"没有应用的几何着色器、模拟开着，
 * 且写内存或带邻接"。 */
static void
test_all_combinations(void)
{
   unsigned routed = 0;

   for (unsigned c = 0; c < 16; c++) {
      const bool app_gs = c & 1, writes = c & 2, adjacency = c & 4,
                 gs_on = c & 8;
      const enum pan_sidefx_route expected =
         (gs_on && !app_gs && (writes || adjacency))
            ? PAN_SIDEFX_ROUTE_PASSTHROUGH_GS
            : PAN_SIDEFX_ROUTE_AS_BEFORE;
      const enum pan_sidefx_route route =
         pan_sidefx_route(app_gs, writes, adjacency, gs_on);

      CHECK(route == expected,
            "case %u (geometry shader %d, writes %d, adjacency %d, emulation "
            "%d): got %s, want %s",
            c, app_gs, writes, adjacency, gs_on, route_name(route),
            route_name(expected));

      if (route == PAN_SIDEFX_ROUTE_PASSTHROUGH_GS)
         routed++;
   }

   /* 改路的组合：不写内存带邻接、写内存不带邻接、写内存带邻接，各一种 */
   CHECK(routed == 3, "%u of the 16 combinations change the route, want 3",
         routed);
}

/* 不写内存、只带流输出的顶点着色器：写法见文件头。三种输入组合都不能改路。 */
static void
test_stream_output_vertex_shader(void)
{
   static const bool app_gs_values[] = {false, true};
   static const bool gs_on_values[] = {false, true};

   for (unsigned a = 0; a < ARRAY_SIZE(app_gs_values); a++) {
      for (unsigned g = 0; g < ARRAY_SIZE(gs_on_values); g++) {
         enum pan_sidefx_route route =
            pan_sidefx_route(app_gs_values[a], false, false, gs_on_values[g]);

         CHECK(route == PAN_SIDEFX_ROUTE_AS_BEFORE,
               "stream output only (geometry shader %d, emulation %d): got %s",
               app_gs_values[a], gs_on_values[g], route_name(route));
      }
   }
}

/* 域阶段同一条选路：8 种组合逐个走一遍。改路的判据同样是"否、是、是"；
 * 应用绑了几何着色器时几何链第一步本来就是域的软件变体，不改路。 */
static void
test_domain_combinations(void)
{
   unsigned routed = 0;

   for (unsigned a = 0; a < 2; a++) {
      for (unsigned w = 0; w < 2; w++) {
         for (unsigned g = 0; g < 2; g++) {
            const bool app_gs = a != 0, writes = w != 0, gs_on = g != 0;
            /* 与顶点阶段同一张表 */
            const enum pan_sidefx_route expected =
               (gs_on && !app_gs && writes) ? PAN_SIDEFX_ROUTE_PASSTHROUGH_GS
                                            : PAN_SIDEFX_ROUTE_AS_BEFORE;
            const enum pan_sidefx_route route =
               pan_sidefx_route_tes(app_gs, writes, gs_on);

            CHECK(route == expected,
                  "domain case (geometry shader %d, writes %d, emulation %d): "
                  "got %s, want %s",
                  app_gs, writes, gs_on, route_name(route),
                  route_name(expected));

            if (route == PAN_SIDEFX_ROUTE_PASSTHROUGH_GS)
               routed++;
         }
      }
   }

   CHECK(routed == 1, "%u of the 8 domain combinations change the route, want 1",
         routed);
}

/* 几何槽已占用（应用几何着色器
 * 或前端按域字节码建的只做流输出对象）时，域写内存也不套一层域直通；改路结束恢复
 * 几何槽与脏位，没改路时保持当前值。 */
static void
test_tes_bound_and_restore(void)
{
   /* 槽里是应用几何着色器 / 只做流输出对象（bound），域又写外部内存：不改路 */
   CHECK(pan_sidefx_route_tes_bound(true, true, true) ==
            PAN_SIDEFX_ROUTE_AS_BEFORE,
         "domain route with a bound geometry slot came out %s, want as before",
         route_name(pan_sidefx_route_tes_bound(true, true, true)));
   CHECK(pan_sidefx_route_tes_bound(false, true, true) ==
            PAN_SIDEFX_ROUTE_PASSTHROUGH_GS,
         "domain route with an empty geometry slot did not route");
   CHECK(pan_sidefx_route_tes_bound(true, false, true) ==
            PAN_SIDEFX_ROUTE_AS_BEFORE,
         "domain route with no writes changed the route");
   CHECK(pan_sidefx_route_tes_bound(false, true, false) ==
            PAN_SIDEFX_ROUTE_AS_BEFORE,
         "domain route without geometry emulation changed the route");

   /* 退出：改路时恢复保存的几何槽与脏位；没改路时保持当前值 */
   const struct pan_sidefx_saved_slot saved = {(void *)(uintptr_t)0x1000, 0x11};
   const struct pan_sidefx_saved_slot current = {(void *)(uintptr_t)0x2000, 0x22};
   struct pan_sidefx_saved_slot out =
      pan_sidefx_restore_after_tes_routing(true, saved, current);

   CHECK(out.slot == saved.slot && out.dirty == saved.dirty,
         "routed draw did not restore the saved geometry slot / dirty bits");
   out = pan_sidefx_restore_after_tes_routing(false, saved, current);
   CHECK(out.slot == current.slot && out.dirty == current.dirty,
         "an unrouted draw changed the geometry slot / dirty bits");
}

/* 几何链的输入装配（pan_gs_input_assembly）。真实输入：D3D 的带索引绘制恒置
 * primitive_restart（d3d10umd 的 Draw.cpp），索引宽度只有 16 位与 32 位；补丁拓扑不走
 * 这里。 */
static const char *
prim_name(enum mesa_prim mode)
{
   switch (mode) {
   case MESA_PRIM_POINTS:
      return "points";
   case MESA_PRIM_LINES:
      return "lines";
   case MESA_PRIM_LINE_STRIP:
      return "line strip";
   case MESA_PRIM_TRIANGLES:
      return "triangles";
   case MESA_PRIM_TRIANGLE_STRIP:
      return "triangle strip";
   case MESA_PRIM_TRIANGLE_FAN:
      return "triangle fan";
   case MESA_PRIM_LINES_ADJACENCY:
      return "lines with adjacency";
   case MESA_PRIM_LINE_STRIP_ADJACENCY:
      return "line strip with adjacency";
   case MESA_PRIM_TRIANGLES_ADJACENCY:
      return "triangles with adjacency";
   case MESA_PRIM_TRIANGLE_STRIP_ADJACENCY:
      return "triangle strip with adjacency";
   default:
      return "other";
   }
}

static void
test_input_assembly(void)
{
   static const struct {
      enum mesa_prim mode;
      unsigned count;
      enum mesa_prim list;
      unsigned prims;   /* 不带切断时的图元数（展开的上界） */
   } cases[] = {
      {MESA_PRIM_POINTS, 7, MESA_PRIM_POINTS, 7},
      {MESA_PRIM_LINES, 7, MESA_PRIM_LINES, 3},
      {MESA_PRIM_LINE_STRIP, 5, MESA_PRIM_LINES, 4},
      {MESA_PRIM_TRIANGLES, 8, MESA_PRIM_TRIANGLES, 2},
      {MESA_PRIM_TRIANGLE_STRIP, 6, MESA_PRIM_TRIANGLES, 4},
      {MESA_PRIM_TRIANGLE_FAN, 6, MESA_PRIM_TRIANGLES, 4},
      {MESA_PRIM_LINES_ADJACENCY, 8, MESA_PRIM_LINES_ADJACENCY, 2},
      {MESA_PRIM_LINE_STRIP_ADJACENCY, 5, MESA_PRIM_LINES_ADJACENCY, 2},
      {MESA_PRIM_TRIANGLES_ADJACENCY, 12, MESA_PRIM_TRIANGLES_ADJACENCY, 2},
      {MESA_PRIM_TRIANGLE_STRIP_ADJACENCY, 8, MESA_PRIM_TRIANGLES_ADJACENCY, 2},
   };
   static const unsigned widths[] = {2, 4};

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const enum mesa_prim mode = cases[c].mode;
      const unsigned count = cases[c].count;
      const unsigned vpp = mesa_vertices_per_prim(cases[c].list);

      /* 不带索引：原拓扑，每个顶点位置执行一次 */
      struct pan_gs_input_assembly ia =
         pan_gs_input_assembly(mode, count, 0, false);
      CHECK(ia.in_mode == mode && ia.vs_count == count &&
               ia.prims == cases[c].prims && !ia.unroll_restart &&
               ia.unroll_bytes == 0,
            "%s, %u vertices, not indexed: mode %s, %llu runs, %u primitives, "
            "unroll %d",
            prim_name(mode), count, prim_name(ia.in_mode),
            (unsigned long long)ia.vs_count, ia.prims, ia.unroll_restart);

      /* 带索引、不认重启：原拓扑，每个索引执行一次（条带不拆列表） */
      ia = pan_gs_input_assembly(mode, count, 2, false);
      CHECK(ia.in_mode == mode && ia.vs_count == count && !ia.unroll_restart,
            "%s, %u indices without restart: mode %s, %llu runs",
            prim_name(mode), count, prim_name(ia.in_mode),
            (unsigned long long)ia.vs_count);

      /* D3D 的写法：带索引、认重启。展开成分解后的列表，上界是不带切断时的图元数
       * × 每图元顶点数，展开缓冲按索引宽度算 */
      for (unsigned w = 0; w < ARRAY_SIZE(widths); w++) {
         ia = pan_gs_input_assembly(mode, count, widths[w], true);
         CHECK(ia.unroll_restart && ia.in_mode == cases[c].list &&
                  ia.prims == cases[c].prims &&
                  ia.vs_count == (uint64_t)cases[c].prims * vpp &&
                  ia.unroll_bytes ==
                     (uint64_t)cases[c].prims * vpp * widths[w],
               "%s, %u %u-bit indices with restart: mode %s, %llu runs, %u "
               "primitives, %llu bytes",
               prim_name(mode), count, widths[w] * 8, prim_name(ia.in_mode),
               (unsigned long long)ia.vs_count, ia.prims,
               (unsigned long long)ia.unroll_bytes);
      }
   }

   /* 凑不出一个图元：三角形列表 2 个索引，图元数 0，几何链整笔不派发 */
   struct pan_gs_input_assembly empty =
      pan_gs_input_assembly(MESA_PRIM_TRIANGLES, 2, 2, true);
   CHECK(empty.prims == 0 && empty.vs_count == 0,
         "triangles with 2 indices: %u primitives, %llu runs, want 0 and 0",
         empty.prims, (unsigned long long)empty.vs_count);

   /* 上界按 64 位算：2^31 个索引的三角形带展开成近 3 × 2^31 个位置，超过 32 位，
    * 调用方按"太大"写原因 */
   struct pan_gs_input_assembly big =
      pan_gs_input_assembly(MESA_PRIM_TRIANGLE_STRIP, 0x80000000u, 4, true);
   CHECK(big.vs_count > UINT32_MAX,
         "triangle strip with 2^31 indices: %llu runs, want more than 2^32 - 1",
         (unsigned long long)big.vs_count);
}

/* 非补丁绘制的内部直通几何着色器选路（pan_draw_gs_route）：五个布尔输入的 32 种组合
 * 逐个按选路规则核对。规则：模拟关着或应用绑了几何着色器时不绑；流输出、邻接或写
 * 外部内存绑直通。线框另由 pan_wireframe_passes 定（test_wireframe_passes）。真实
 * 输入：D3D11 的 VS 来源只做流输出对象（tess_domain_so 之外的 so_vs 一类，
 * SOSetTargets 绑 0 号槽）。 */
static void
test_draw_gs_route(void)
{
   unsigned counts[2] = {0};

   for (unsigned m = 0; m < 32; m++) {
      const bool app_gs = m & 1, writes = m & 2, adj = m & 4, so = m & 8,
                 gs_on = m & 16;
      enum pan_draw_gs_route expected = PAN_DRAW_GS_NONE;

      if (gs_on && !app_gs && (so || adj || writes))
         expected = PAN_DRAW_GS_PASSTHROUGH;

      const enum pan_draw_gs_route route =
         pan_draw_gs_route(app_gs, writes, adj, so, gs_on);

      CHECK(route == expected,
            "draw route (app gs %d, writes %d, adjacency %d, stream output %d,"
            " emulation %d): got %d, want %d",
            app_gs, writes, adj, so, gs_on, route, expected);
      counts[route]++;
   }

   /* 直通要模拟开、无应用几何着色器，另三项不全为假：2^3 − 1 = 7 种组合 */
   CHECK(counts[PAN_DRAW_GS_PASSTHROUGH] == 7,
         "%u combinations pick the passthrough GS, want 7",
         counts[PAN_DRAW_GS_PASSTHROUGH]);

   /* 只做流输出的顶点着色器对象：模拟开着、没有应用几何着色器 → 直通 */
   CHECK(pan_draw_gs_route(false, false, false, true, true) ==
            PAN_DRAW_GS_PASSTHROUGH,
         "stream output from the vertex shader is not routed through the GS");
}

/* 线框分几遍画（pan_wireframe_passes）：六个布尔输入的 64 种组合逐个按规则核对。
 * 规则：不是线框三角形时正常画；模拟关着时按实心画；有流输出、或应用几何着色器
 * 写外部内存或统计查询进行中时画两遍；其余一遍。真实输入：WIREFRAME 填充的立方体
 *（无几何着色器、无流输出，一遍）、VS 来源的只做流输出对象在线框下（两遍）、
 * 输出三角形带的应用几何着色器在 PipelineStatistics 查询里（两遍）。 */
static void
test_wireframe_passes(void)
{
   unsigned counts[4] = {0};

   for (unsigned m = 0; m < 64; m++) {
      const bool wire = m & 1, gs_on = m & 2, so = m & 4, app_gs = m & 8,
                 side = m & 16, stats = m & 32;
      enum pan_wireframe_passes expected = PAN_WIREFRAME_NONE;

      if (wire && !gs_on)
         expected = PAN_WIREFRAME_FILLED;
      else if (wire && (so || (app_gs && (side || stats))))
         expected = PAN_WIREFRAME_TWO_PASSES;
      else if (wire)
         expected = PAN_WIREFRAME_ONE_PASS;

      const enum pan_wireframe_passes p =
         pan_wireframe_passes(wire, gs_on, so, app_gs, side, stats);

      CHECK(p == expected,
            "wireframe passes (wireframe %d, emulation %d, stream output %d,"
            " app gs %d, side effects %d, stats %d): got %d, want %d",
            wire, gs_on, so, app_gs, side, stats, p, expected);
      counts[p]++;
   }

   /* 不是线框的 32 种正常画；模拟关着的 16 种按实心画；剩下 16 种里流输出的 8 种
    * 加上无流输出、应用几何着色器、副作用或统计至少一项的 3 种是两遍，其余 5 种一遍 */
   CHECK(counts[PAN_WIREFRAME_NONE] == 32 && counts[PAN_WIREFRAME_FILLED] == 16 &&
            counts[PAN_WIREFRAME_TWO_PASSES] == 11 &&
            counts[PAN_WIREFRAME_ONE_PASS] == 5,
         "wireframe pass counts %u %u %u %u, want 32 16 5 11",
         counts[PAN_WIREFRAME_NONE], counts[PAN_WIREFRAME_FILLED],
         counts[PAN_WIREFRAME_ONE_PASS], counts[PAN_WIREFRAME_TWO_PASSES]);

   /* 线框立方体：一遍 */
   CHECK(pan_wireframe_passes(true, true, false, false, false, false) ==
            PAN_WIREFRAME_ONE_PASS,
         "wireframe cube is not drawn in one pass");
   /* 线框 + 顶点着色器的流输出：先捕获、再画线，流输出不丢 */
   CHECK(pan_wireframe_passes(true, true, true, false, false, false) ==
            PAN_WIREFRAME_TWO_PASSES,
         "wireframe with stream output does not keep the stream output");
   /* 没有应用几何着色器时统计查询不加遍数 */
   CHECK(pan_wireframe_passes(true, true, false, false, false, true) ==
            PAN_WIREFRAME_ONE_PASS,
         "statistics query without an application GS adds a pass");
}

/* 送光栅化的三角形按哪种填充模式画（pan_polygon_fill_mode）：四种 gallium 取值两两
 * 组合。真实输入：D3D9 前端按 D3DRS_FILLMODE 的 D3DFILL_POINT（1）、
 * D3DFILL_WIREFRAME（2）、D3DFILL_SOLID（3）[SDK: d3d9types.h 的 D3DFILLMODE] 把同一个
 * 值写进两面（D3D9StateConvert.h 的 FillModeToPipe）；D3D10/11 前端按
 * D3D10_DDI_FILL_WIREFRAME（2）、D3D10_DDI_FILL_SOLID（3）写两面（Rasterizer.cpp）。 */
static void
test_polygon_fill_mode(void)
{
   static const unsigned modes[] = {
      PIPE_POLYGON_MODE_FILL, PIPE_POLYGON_MODE_LINE, PIPE_POLYGON_MODE_POINT,
      PIPE_POLYGON_MODE_FILL_RECTANGLE,
   };

   for (unsigned f = 0; f < ARRAY_SIZE(modes); f++) {
      for (unsigned b = 0; b < ARRAY_SIZE(modes); b++) {
         const unsigned front = modes[f], back = modes[b];
         unsigned expected = PIPE_POLYGON_MODE_FILL;

         if (front == PIPE_POLYGON_MODE_LINE || back == PIPE_POLYGON_MODE_LINE)
            expected = PIPE_POLYGON_MODE_LINE;
         else if (front == PIPE_POLYGON_MODE_POINT ||
                  back == PIPE_POLYGON_MODE_POINT)
            expected = PIPE_POLYGON_MODE_POINT;

         CHECK(pan_polygon_fill_mode(front, back) == expected,
               "fill mode front %u back %u: got %u, want %u", front, back,
               pan_polygon_fill_mode(front, back), expected);
      }
   }

   /* 两个前端的写法：两面同值 */
   CHECK(pan_polygon_fill_mode(PIPE_POLYGON_MODE_POINT,
                               PIPE_POLYGON_MODE_POINT) ==
            PIPE_POLYGON_MODE_POINT,
         "D3DFILL_POINT is not drawn as points");
   CHECK(pan_polygon_fill_mode(PIPE_POLYGON_MODE_LINE, PIPE_POLYGON_MODE_LINE) ==
            PIPE_POLYGON_MODE_LINE,
         "WIREFRAME is not drawn as lines");
   CHECK(pan_polygon_fill_mode(PIPE_POLYGON_MODE_FILL, PIPE_POLYGON_MODE_FILL) ==
            PIPE_POLYGON_MODE_FILL,
         "SOLID is not drawn filled");
}

/* 间接绘制命令里起始顶点与起始实例的字序号，按 d3d11.h 的
 * D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS（IndexCountPerInstance、InstanceCount、
 * StartIndexLocation、BaseVertexLocation、StartInstanceLocation）与
 * D3D11_DRAW_INSTANCED_INDIRECT_ARGS（VertexCountPerInstance、InstanceCount、
 * StartVertexLocation、StartInstanceLocation）的字段次序。三种索引宽度都按带索引算。 */
static void
test_indirect_draw_words(void)
{
   const unsigned sizes[] = {1, 2, 4};

   for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
      const struct pan_indirect_draw_words w = pan_indirect_draw_words(sizes[i]);

      CHECK(w.vertex_base == 3 && w.instance == 4,
            "indexed (%u-byte) words: %d %d, want 3 4", sizes[i], w.vertex_base,
            w.instance);
   }

   const struct pan_indirect_draw_words w = pan_indirect_draw_words(0);

   CHECK(w.vertex_base == 2 && w.instance == 3,
         "non-indexed words: %d %d, want 2 3", w.vertex_base, w.instance);
}

int
main(void)
{
   test_all_combinations();
   test_draw_gs_route();
   test_wireframe_passes();
   test_polygon_fill_mode();
   test_indirect_draw_words();
   test_stream_output_vertex_shader();
   test_domain_combinations();
   test_tes_bound_and_restore();
   test_input_assembly();

   if (failures) {
      printf("pan_sidefx: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_sidefx: all passed\n");
   return 0;
}
