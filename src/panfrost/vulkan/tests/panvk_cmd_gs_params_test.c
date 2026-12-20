/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 直接绘制参数缓冲的主机单测。
 *
 * 这里传给 panvk_gs_fill_direct_params 的是 VkPrimitiveTopology 的真实枚举值
 * （SDK 的 11 个，含 PATCH_LIST）与四种 poly 形状，独立按 poly 的公式算一遍，
 * 核对两个参数缓冲的网格、input_primitives、count 缓冲与三种索引缓冲的大小。
 * 另测索引地址越界改指只读汇点，以及每类 32 位溢出都返回丢弃原因。
 *
 * 参数结构与 poly 的字段来自 src/poly/geometry.h。这里不建设备、不发命令。
 *
 * 另测子队列提交前申请哪些资源、运行哪一条 REQ_RESOURCE
 * 流（test_req_resource），资源位取 genxml/cs_builder.h 的枚举。
 *
 * 另测 rast 绘制的图元重启位（test_idvs_primitive_restart，
 * 含开发板页错误地址的推算）与 EndRendering 统计链的暂存寄存器
 * （test_frag_end_scratch_regs，含开发板断言的 18 号）。
 *
 * 另测这次绘制要不要写 v10 的线宽寄存器
 * （test_idvs_line_width，含开发板 gs-static 线段的取值），以及间接绘制补进软件
 * 顶点着色器推常量的起始顶点取命令的哪个字（test_sw_vs_vertex_base，含开发板
 * gs-indirect 两条绘制命令的原样字节）。
 *
 * 另测管线统计计数器的压缩寻址与派发的每组线程数
 * （test_pipeline_stat_addr，含开发板 stats-cs 与 stats-bits 的池子形状）；计算
 * 调用的计数因此改经 libpan 的计数内核。
 *
 * 另测一次派发发不发计算调用计数、发不发计算作业
 * （test_dispatch_plan，含开发板主体为空的 stats_cs 与两组池子形状）。
 *
 * 另测命令流函数表的地址在 4 GiB 以上时高 32 位保留
 * （test_cs_fn_addr，含开发板 Blender 函数表的地址与截断后页错误的那一页）。
 *
 * 另测顶点着色器编出空二进制时这次绘制跳不跳过（test_draw_skip_without_vs，
 * 含 CTS geometry.layered 空顶点着色器加应用几何着色器的形状）。
 *
 * 另测走几何链的绘制在最后一个光栅化前阶段不写位置时 rast 段发不发
 * （test_gs_rast_needed，含开发板顶点着色器带流输出、不写位置的形状）。
 *
 * 另测逐实例顶点属性的描述符编码与实例号到元素号的换算
 * （test_instance_attrib，含 CTS geometry.instanced 与 vkgeom gs-inst-attr 的形状）：
 * 硬件顶点阶段按实例号取，软件顶点着色器按顶点号取、操作数换成实例号。
 *
 * 另测顶点/分块子队列的阶段掩码（test_vertex_tiler_stages，含 CTS 图像读
 * 操作那条源阶段为几何着色器的屏障）：几何、细分与网格着色器在这条子队列上模拟，
 * 屏障要按这条子队列等。
 *
 * 另测直接绘制的 poly_tess_params——字段的字槽（test_tess_param_layout）、
 * 三个域与三种间隔（含"未指定"）、点模式、域原点、实例数与补丁控制点数各算一遍
 * 尺寸（test_tess_direct_params）、一笔手算的例子（test_tess_direct_example）与
 * 四类尺寸溢出加两种零值输入（test_tess_direct_overflow）。
 *
 * 另测开发板 vkgeom 绕向用例的参数缓冲（test_tess_winding_
 * board，输入取开发板实测的 50/51 号与 tess dump 的头一行）：
 * 两个域原点的 ccw，外壳输出 152 字节取自同一次 tess dump。
 *
 * 另测"绕向与域原点要不要交换"的纯函数
 * （test_tess_winding_swap，输入取开发板实测的 dEQP winding 48 条与 vkgeom 的
 * tess-winding-lower-left）。
 *
 * 另测细分链与几何链各计算段的派发网格折法
 * （test_wg_fold_instance，实例数取 1、65535、65536 与开发板
 * misc_draw.tess_factor_barrier_bug 的 524288）。
 *
 * 另测"驱动写的派发网格"与"着色器的还原式"配套
 * （test_wg_grid_restore，直接绘制与间接绘制两组，实例数 1、3、65535、65536 与
 * 开发板 vkgeom、vkgfx 实际收到的几笔）。
 *
 * 另测顶点着色器软件变体的直接绘制按实例分次派发（test_sw_vs_chunks 与
 * test_wg_grid_restore 里软件顶点着色器的各档）：每次派发的实例数不超过 65535，
 * 各次的"基数 + 线程 y"覆盖 0～实例数−1、不重复。输入含开发板
 * misc_draw.tess_factor_barrier_bug 的那一笔（每实例 4 个顶点、524288 个实例）。
 *
 * 另测图元生成查询的计数口径：这次绘制的计数取自哪一路
 * （test_prims_generated_source，阶段组合 × 查询的流号，换算按 CTS
 * primitives_generated_query 各拓扑的顶点数核对）、几何链的记账三段发不发
 * （test_gs_count_needed）、同一个流上与流输出查询同时活动时 poly 的计数器接到
 * 哪里以及两份报告的结果（test_prims_counter_plan，按命令流的步骤在主机内存里走
 * 一遍）。输入取 vulkan-cts-1.4.4.2 的 vktPrimitivesGeneratedQueryTests.cpp：每次
 * 绘制 32 个图元，流输出缓冲只放得下 29 个，流号 0 与 1；这组用例在开发板没有
 * 运行过（扩展此前不报，全部记 NotSupported）。
 */
// 文档：VK-GTS-GEOM、VK-GTS-TESS、VK-GTS-STATS

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "genxml/cs_builder.h"

#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_gs_indirect.h"
#include "panvk_cmd_tess_params.h"
#include "panvk_tess.h"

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

/* Vulkan 拓扑的真实取值。PATCH_LIST 在几何着色器路径里不是合法输入，但 poly
 * 的通用公式照样给一个值，这里也按同一公式核对。 */
static enum mesa_prim
mesa_prim_for_vk(VkPrimitiveTopology topology)
{
   switch (topology) {
   case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
      return MESA_PRIM_POINTS;
   case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
      return MESA_PRIM_LINES;
   case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
      return MESA_PRIM_LINE_STRIP;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
      return MESA_PRIM_TRIANGLES;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
      return MESA_PRIM_TRIANGLE_STRIP;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:
      return MESA_PRIM_TRIANGLE_FAN;
   case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
      return MESA_PRIM_LINES_ADJACENCY;
   case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
      return MESA_PRIM_LINE_STRIP_ADJACENCY;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:
      return MESA_PRIM_TRIANGLES_ADJACENCY;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY:
      return MESA_PRIM_TRIANGLE_STRIP_ADJACENCY;
   case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
      return MESA_PRIM_PATCHES;
   default:
      return MESA_PRIM_MAX;
   }
}

/* 单测自己算一遍每实例图元数，与 poly 的 u_decomposed_prims_for_vertices 独立。 */
static uint64_t
expected_prims(enum mesa_prim prim, uint32_t vertices)
{
   switch (prim) {
   case MESA_PRIM_POINTS:
      return vertices;
   case MESA_PRIM_LINES:
      return vertices / 2;
   case MESA_PRIM_LINE_STRIP:
      return vertices >= 2 ? vertices - 1 : 0;
   case MESA_PRIM_TRIANGLES:
      return vertices / 3;
   case MESA_PRIM_TRIANGLE_STRIP:
   case MESA_PRIM_TRIANGLE_FAN:
      return vertices >= 3 ? vertices - 2 : 0;
   case MESA_PRIM_LINES_ADJACENCY:
      return vertices / 4;
   case MESA_PRIM_LINE_STRIP_ADJACENCY:
      return vertices >= 4 ? vertices - 3 : 0;
   case MESA_PRIM_TRIANGLES_ADJACENCY:
      return vertices / 6;
   case MESA_PRIM_TRIANGLE_STRIP_ADJACENCY:
      return vertices >= 6 ? 1 + (vertices - 6) / 2 : 0;
   case MESA_PRIM_PATCHES:
      /* base_draw 的补丁每个 3 个控制点（D3D12 的 3_CONTROL_POINT_PATCHLIST）。 */
      return vertices / 3;
   default:
      CHECK(false, "unexpected mesa prim %d", prim);
      return 0;
   }
}

static uint64_t
expected_rast_vertices(enum poly_gs_shape shape, uint32_t max_indices,
                       uint32_t prims_per_instance, uint32_t instance_count)
{
   switch (shape) {
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      return (uint64_t)max_indices * prims_per_instance * instance_count;
   case POLY_GS_SHAPE_STATIC_INDEXED:
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      return max_indices;
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return (uint64_t)max_indices * prims_per_instance;
   }
   return 0;
}

static struct panvk_gs_direct_draw
base_draw(VkPrimitiveTopology topology, enum poly_gs_shape shape)
{
   return (struct panvk_gs_direct_draw){
      .input_prim = mesa_prim_for_vk(topology),
      .shape = shape,
      .patch_vertices = 3,
      /* 补丁拓扑时几何着色器按 3 个控制点编译；其余拓扑不读 */
      .gs_patch_vertices = 3,
      .max_indices = 4,
      .count_words = 0,
      .prefix_sum = false,
      .vertex_count = 12,
      .instance_count = 3,
      .index_size_B = 0,
      .index_range_el = 0,
      .index_buffer = 0,
      .flat_outputs = 0x5,
      .vertex_outputs = VARYING_BIT_POS,
   };
}

static const VkPrimitiveTopology topologies[] = {
   VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
   VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
   VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
   VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
   VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
   VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY,
   VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
};

static void
test_topology_and_shapes(void)
{
   static const enum poly_gs_shape shapes[] = {
      POLY_GS_SHAPE_DYNAMIC_INDEXED,
      POLY_GS_SHAPE_STATIC_INDEXED,
      POLY_GS_SHAPE_STATIC_PER_PRIM,
      POLY_GS_SHAPE_STATIC_PER_INSTANCE,
   };

   for (unsigned t = 0; t < ARRAY_SIZE(topologies); t++) {
      for (unsigned s = 0; s < ARRAY_SIZE(shapes); s++) {
         struct panvk_gs_direct_draw in = base_draw(topologies[t], shapes[s]);
         struct panvk_gs_direct_params p;

         /* 带前缀和：count 缓冲按该拓扑的输入图元数与每个图元的字数分。 */
         in.count_words = 2;
         in.prefix_sum = true;

         CHECK(panvk_gs_fill_direct_params(&p, &in),
               "topology %u shape %u: %s (value %" PRIu64 ")", t, s,
               panvk_gs_direct_status_str(p.status), p.fail_value);
         if (p.status != PANVK_GS_DIRECT_OK)
            continue;

         const uint64_t prims = expected_prims(in.input_prim, 12);
         const uint64_t input_primitives = prims * 3;
         const uint64_t rast_vertices = expected_rast_vertices(
            shapes[s], in.max_indices, prims, 3);

         CHECK(p.vp.grid[0] == 12 && p.vp.grid[1] == 3,
               "topology %u shape %u vertex grid %u x %u", t, s, p.vp.grid[0],
               p.vp.grid[1]);
         CHECK(p.vp.grid[3] == 1 && p.vp.grid[4] == 1 && p.vp.grid[5] == 1,
               "topology %u shape %u vertex workgroup %u x %u x %u", t, s,
               p.vp.grid[3], p.vp.grid[4], p.vp.grid[5]);
         CHECK(p.gp.grid[0] == prims && p.gp.grid[1] == 3,
               "topology %u shape %u geometry grid %u x %u", t, s,
               p.gp.grid[0], p.gp.grid[1]);
         CHECK(p.gp.input_primitives == input_primitives,
               "topology %u shape %u input primitives %u, want %" PRIu64, t, s,
               p.gp.input_primitives, input_primitives);
         CHECK(p.gp.input_topology == in.input_prim,
               "topology %u shape %u input topology %u", t, s,
               p.gp.input_topology);
         CHECK(p.gp.flat_outputs == 0x5, "topology %u shape %u flat %" PRIx64,
               t, s, p.gp.flat_outputs);
         CHECK(p.vp.verts_per_instance == 12,
               "topology %u shape %u verts per instance %u", t, s,
               p.vp.verts_per_instance);
         CHECK(p.vp.outputs == VARYING_BIT_POS,
               "topology %u shape %u outputs %" PRIx64, t, s, p.vp.outputs);
         CHECK(p.rast_vertices == rast_vertices,
               "topology %u shape %u rast vertices %u, want %" PRIu64, t, s,
               p.rast_vertices, rast_vertices);
         CHECK(p.gp.draw.index_count == rast_vertices,
               "topology %u shape %u rast index count %u", t, s,
               p.gp.draw.index_count);
         CHECK(p.gp.draw.instance_count == p.rast_instances,
               "topology %u shape %u rast instances %u x %u", t, s,
               p.gp.draw.instance_count, p.rast_instances);

         /* count 段：有前缀和时按输入图元数分，每个图元 2 个字。 */
         CHECK(p.count_buffer_size == input_primitives * 8,
               "topology %u shape %u count buffer %u, want %" PRIu64, t, s,
               p.count_buffer_size, input_primitives * 8);
         CHECK(p.gp.count_buffer_stride == 8,
               "topology %u shape %u count stride %u", t, s,
               p.gp.count_buffer_stride);

         /* 只有动态形状分输出索引缓冲，只有静态索引形状分静态索引缓冲。 */
         const uint64_t output_index_size =
            shapes[s] == POLY_GS_SHAPE_DYNAMIC_INDEXED ? rast_vertices * 4 : 0;
         const uint64_t static_index_size =
            shapes[s] == POLY_GS_SHAPE_STATIC_INDEXED ? 4 * 4 : 0;

         CHECK(p.output_index_buffer_size == output_index_size,
               "topology %u shape %u output index buffer %u, want %" PRIu64, t,
               s, p.output_index_buffer_size, output_index_size);
         CHECK(p.static_index_buffer_size == static_index_size,
               "topology %u shape %u static index buffer %u, want %" PRIu64, t,
               s, p.static_index_buffer_size, static_index_size);
      }
   }
}

/* 未细分的补丁作几何段输入：每 patch_vertices 个顶点一个图元，不足一个补丁的
 * 余数不画；控制点数为 0 时没有图元。输入拓扑仍记补丁，rast 的数量按补丁数算。 */
static void
test_patch_list(void)
{
   static const struct {
      uint32_t patch_vertices, vertex_count, instance_count;
      uint32_t prims; /* 每实例图元数 */
   } cases[] = {
      {3, 7, 2, 2},   /* 两个补丁加 1 个余下的控制点 */
      {32, 64, 1, 2}, /* 控制点数的上限 */
      {1, 5, 3, 5},   /* 1 个控制点的补丁与点列表同数 */
      {4, 3, 1, 0},   /* 不足一个补丁 */
      {0, 9, 1, 0},   /* 没有控制点数 */
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct panvk_gs_direct_draw in = base_draw(
         VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, POLY_GS_SHAPE_DYNAMIC_INDEXED);
      struct panvk_gs_direct_params p;

      in.patch_vertices = cases[i].patch_vertices;
      in.gs_patch_vertices = cases[i].patch_vertices;
      in.vertex_count = cases[i].vertex_count;
      in.instance_count = cases[i].instance_count;

      CHECK(panvk_gs_fill_direct_params(&p, &in), "patch case %u: %s", i,
            panvk_gs_direct_status_str(p.status));
      CHECK(p.gp.grid[0] == cases[i].prims &&
               p.gp.grid[1] == cases[i].instance_count,
            "patch case %u geometry grid %u x %u, want %u x %u", i,
            p.gp.grid[0], p.gp.grid[1], cases[i].prims,
            cases[i].instance_count);
      CHECK(p.gp.input_primitives == cases[i].prims * cases[i].instance_count,
            "patch case %u input primitives %u", i, p.gp.input_primitives);
      CHECK(p.gp.input_topology == MESA_PRIM_PATCHES,
            "patch case %u input topology %u", i, p.gp.input_topology);
      CHECK(p.vp.grid[0] == cases[i].vertex_count,
            "patch case %u vertex grid %u", i, p.vp.grid[0]);
      CHECK(p.gp.draw.index_count ==
               in.max_indices * cases[i].prims * cases[i].instance_count,
            "patch case %u rast index count %u", i, p.gp.draw.index_count);
   }
}

/* 绘制的补丁控制点数与几何着色器编译时的输入补丁大小不同：丢弃并报控制点数
 * （几何着色器按编译时的大小取控制点，照画会读错补丁或越界）。相同时照画。 */
static void
test_patch_vertices_mismatch(void)
{
   static const struct {
      uint32_t patch_vertices, gs_patch_vertices;
      bool ok;
   } cases[] = {
      {3, 4, false}, /* 动态 3、几何着色器 4 */
      {4, 3, false},
      {0, 3, false}, /* 没有设控制点数 */
      {3, 3, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct panvk_gs_direct_draw in = base_draw(
         VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, POLY_GS_SHAPE_DYNAMIC_INDEXED);
      struct panvk_gs_direct_params p;

      in.patch_vertices = cases[i].patch_vertices;
      in.gs_patch_vertices = cases[i].gs_patch_vertices;

      const bool ok = panvk_gs_fill_direct_params(&p, &in);

      CHECK(ok == cases[i].ok, "patch mismatch case %u: ok %d, want %d (%s)", i,
            ok, cases[i].ok, panvk_gs_direct_status_str(p.status));
      if (!cases[i].ok) {
         CHECK(p.status == PANVK_GS_DIRECT_PATCH_VERTICES &&
                  p.fail_value == cases[i].patch_vertices,
               "patch mismatch case %u: status %d value %" PRIu64
               ", want %d and %u", i, (int)p.status, p.fail_value,
               (int)PANVK_GS_DIRECT_PATCH_VERTICES, cases[i].patch_vertices);
      }
   }

   /* 不是补丁的拓扑不核：三角形列表配 gs_patch_vertices 0 照画 */
   struct panvk_gs_direct_draw tri = base_draw(
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, POLY_GS_SHAPE_DYNAMIC_INDEXED);
   struct panvk_gs_direct_params p;

   tri.gs_patch_vertices = 0;
   CHECK(panvk_gs_fill_direct_params(&p, &tri),
         "patch mismatch: triangle list dropped (%s)",
         panvk_gs_direct_status_str(p.status));
}

/* 非索引绘制不读地址 0，索引缓冲地址填只读汇点。 */
static void
test_non_indexed_sink(void)
{
   struct panvk_gs_direct_draw in =
      base_draw(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                POLY_GS_SHAPE_DYNAMIC_INDEXED);
   struct panvk_gs_direct_params p;

   CHECK(panvk_gs_fill_direct_params(&p, &in), "non-indexed fill");
   CHECK(p.vp.index_size_B == 0, "non-indexed index size %u",
         p.vp.index_size_B);
   CHECK(p.vp.index_buffer_range_el == 0, "non-indexed range %u",
         p.vp.index_buffer_range_el);
   CHECK(p.vp.index_buffer == PAN_SHADER_OOB_ADDRESS,
         "non-indexed index buffer %" PRIx64 ", want the read-only sink",
         p.vp.index_buffer);
}

/* 三种 VkIndexType 的字节数；索引地址加上首个索引，范围用完时改指只读汇点。 */
static void
test_indexed(void)
{
   static const uint32_t index_sizes[] = {1, 2, 4};

   for (unsigned i = 0; i < ARRAY_SIZE(index_sizes); i++) {
      struct panvk_gs_direct_draw in = base_draw(
         VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, POLY_GS_SHAPE_DYNAMIC_INDEXED);
      const uint32_t index_size = index_sizes[i];
      const uint32_t first_index = 5;
      const uint32_t bound_el = 20;
      const uint32_t range_el = bound_el - first_index;

      in.index_size_B = index_size;
      in.index_range_el = range_el;
      in.index_buffer = 0x100000 + (uint64_t)first_index * index_size;

      struct panvk_gs_direct_params p;
      CHECK(panvk_gs_fill_direct_params(&p, &in), "indexed size %u fill",
            index_size);
      CHECK(p.vp.index_size_B == index_size, "indexed size %u got %u",
            index_size, p.vp.index_size_B);
      CHECK(p.vp.index_buffer_range_el == range_el,
            "indexed size %u range %u, want %u", index_size,
            p.vp.index_buffer_range_el, range_el);
      CHECK(p.vp.index_buffer == in.index_buffer,
            "indexed size %u address %" PRIx64 ", want %" PRIx64, index_size,
            p.vp.index_buffer, in.index_buffer);

      /* 首个索引已经在绑定范围之外：不读地址 0。 */
      in.index_range_el = 0;
      CHECK(panvk_gs_fill_direct_params(&p, &in), "indexed size %u empty fill",
            index_size);
      CHECK(p.vp.index_buffer == PAN_SHADER_OOB_ADDRESS,
            "indexed size %u empty address %" PRIx64, index_size,
            p.vp.index_buffer);
   }
}

/* count 缓冲：有前缀和按输入图元数分，没有前缀和时只有 16 字节的原子计数。 */
static void
test_count_buffer(void)
{
   struct panvk_gs_direct_draw in =
      base_draw(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                POLY_GS_SHAPE_DYNAMIC_INDEXED);
   struct panvk_gs_direct_params p;

   in.count_words = 2;
   in.prefix_sum = true;
   CHECK(panvk_gs_fill_direct_params(&p, &in), "prefix sum fill");
   /* 12 个顶点的三角形带 → 10 个图元，3 个实例 → 30 个输入图元。 */
   CHECK(p.gp.count_buffer_stride == 8, "prefix stride %u",
         p.gp.count_buffer_stride);
   CHECK(p.count_buffer_size == 30 * 8, "prefix count buffer %u",
         p.count_buffer_size);

   in.prefix_sum = false;
   CHECK(panvk_gs_fill_direct_params(&p, &in), "atomic count fill");
   CHECK(p.gp.count_buffer_stride == 8, "atomic stride %u",
         p.gp.count_buffer_stride);
   CHECK(p.count_buffer_size == 16, "atomic count buffer %u",
         p.count_buffer_size);
}

static void
test_vertex_output_buffer(void)
{
   struct panvk_gs_direct_draw in =
      base_draw(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                POLY_GS_SHAPE_DYNAMIC_INDEXED);
   struct panvk_gs_direct_params p;

   in.vertex_outputs = VARYING_BIT_POS | VARYING_BIT_COL0;
   CHECK(panvk_gs_fill_direct_params(&p, &in), "vertex outputs fill");
   /* 12 个顶点 × 3 个实例 × 2 个输出 × 16 字节。 */
   CHECK(p.vertex_output_buffer_size == 12 * 3 * 2 * 16,
         "vertex output buffer %u", p.vertex_output_buffer_size);

   in.vertex_outputs = 0;
   CHECK(panvk_gs_fill_direct_params(&p, &in), "no vertex outputs fill");
   CHECK(p.vertex_output_buffer_size == 0, "no vertex outputs size %u",
         p.vertex_output_buffer_size);
}

static void
test_overflow(void)
{
   struct panvk_gs_direct_draw in;
   struct panvk_gs_direct_params p;

   /* 顶点数超过公式的 int 参数范围。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_DYNAMIC_INDEXED);
   in.vertex_count = UINT32_MAX;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "vertex count overflow");
   CHECK(p.status == PANVK_GS_DIRECT_VERTEX_COUNT, "vertex count status %d",
         p.status);

   /* 每实例图元 × 实例数超过 32 位。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_STATIC_PER_PRIM);
   in.vertex_count = 100000;
   in.instance_count = 100000;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "input primitive overflow");
   CHECK(p.status == PANVK_GS_DIRECT_INPUT_PRIMITIVES,
         "input primitive status %d", p.status);
   CHECK(p.fail_value == 100000ull * 100000ull, "input primitive value %" PRIu64,
         p.fail_value);

   /* count 缓冲的字节数超过 32 位。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_DYNAMIC_INDEXED);
   in.vertex_count = 2000000000u;
   in.instance_count = 1;
   in.count_words = 4;
   in.prefix_sum = true;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "count buffer overflow");
   CHECK(p.status == PANVK_GS_DIRECT_COUNT_BUFFER, "count buffer status %d",
         p.status);

   /* rast 的索引数超过 32 位。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_DYNAMIC_INDEXED);
   in.vertex_count = 100000;
   in.instance_count = 1;
   in.max_indices = 100000;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "rast vertices overflow");
   CHECK(p.status == PANVK_GS_DIRECT_RAST_VERTICES, "rast vertices status %d",
         p.status);

   /* 输出索引缓冲的字节数超过 32 位。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_DYNAMIC_INDEXED);
   in.vertex_count = 1;
   in.instance_count = 1;
   in.max_indices = 2000000000u;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "output index overflow");
   CHECK(p.status == PANVK_GS_DIRECT_OUTPUT_INDEX_BUFFER,
         "output index status %d", p.status);

   /* 静态索引缓冲的字节数超过 32 位。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_STATIC_INDEXED);
   in.vertex_count = 1;
   in.instance_count = 1;
   in.max_indices = 2000000000u;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "static index overflow");
   CHECK(p.status == PANVK_GS_DIRECT_STATIC_INDEX_BUFFER,
         "static index status %d", p.status);

   /* 顶点输出缓冲的字节数超过 32 位。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_STATIC_PER_PRIM);
   in.vertex_count = 2000000000u;
   in.instance_count = 1;
   in.max_indices = 1;
   in.vertex_outputs = 0xFF;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "vertex output overflow");
   CHECK(p.status == PANVK_GS_DIRECT_VERTEX_OUTPUT_BUFFER,
         "vertex output status %d", p.status);

   /* 原子返回值转交区的字节数超过 32 位：2^30 次调用 × 4 个字 × 4 字节。 */
   in = base_draw(VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                  POLY_GS_SHAPE_STATIC_PER_INSTANCE);
   in.vertex_count = 1u << 30;
   in.instance_count = 1;
   in.max_indices = 1;
   in.vertex_outputs = 0;
   in.atomic_result_words = 4;
   CHECK(!panvk_gs_fill_direct_params(&p, &in), "atomic result overflow");
   CHECK(p.status == PANVK_GS_DIRECT_ATOMIC_RESULTS,
         "atomic result status %d", p.status);
   CHECK(p.fail_value == (1ull << 32), "atomic result value %" PRIu64,
         p.fail_value);
}

/* 原子返回值转交区的大小 = 调用数 × 每次调用的字数 × 4 字节。
 *
 * 开发板实测的形状：dEQP-VK.glsl.opaque_type_indexing.atomic_counter.*_geometry
 * 的几何着色器输入点、输出 1 个点，对四个计数器各做一次结果被用到的原子加，poly
 * 给出 STATIC_PER_INSTANCE 形状、每次调用 4 个字；用例画 64 个点（qpa 日志里每个
 * 计数器 64 个返回值），1 个实例，转交区 64 × 4 × 4 = 1024 字节。没有要转交的原子
 * （字数为 0）时不分配。实例数大于 1 时按全部实例的调用数算。 */
static void
test_atomic_results_size(void)
{
   static const struct {
      VkPrimitiveTopology topology;
      enum poly_gs_shape shape;
      uint32_t vertex_count, instance_count, words;
      uint32_t want;
   } cases[] = {
      {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, POLY_GS_SHAPE_STATIC_PER_INSTANCE, 64,
       1, 4, 64 * 4 * 4},
      {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, POLY_GS_SHAPE_STATIC_PER_INSTANCE, 64,
       1, 0, 0},
      {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, POLY_GS_SHAPE_DYNAMIC_INDEXED, 12,
       3, 2, 10 * 3 * 2 * 4},
      {VK_PRIMITIVE_TOPOLOGY_LINE_LIST, POLY_GS_SHAPE_STATIC_PER_PRIM, 12, 3,
       1024, 6 * 3 * 1024 * 4},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct panvk_gs_direct_draw in =
         base_draw(cases[i].topology, cases[i].shape);
      struct panvk_gs_direct_params p;

      in.vertex_count = cases[i].vertex_count;
      in.instance_count = cases[i].instance_count;
      in.atomic_result_words = cases[i].words;

      CHECK(panvk_gs_fill_direct_params(&p, &in), "atomic results case %u fill",
            i);
      CHECK(p.atomic_results_size == cases[i].want,
            "atomic results case %u: %u bytes, want %u", i,
            p.atomic_results_size, cases[i].want);
   }
}

/* setup 内核的入参结构。按索引大小 0、1、2、4 字节各填一遍，
 * 核对每个字段落到内核读的位置；索引大小为 0（非索引绘制）时索引地址填只读汇点，
 * 不填 0。字段与偏移还要与预编译头里的 panlib_gs_setup_indirect_args 相同，
 * 那一半由 panvk_vX_cmd_gs.c 的 static_assert 在驱动构建里核对。 */
static void
test_setup_args(void)
{
   static const uint32_t index_sizes[] = {0, 1, 2, 4};

   for (unsigned i = 0; i < ARRAY_SIZE(index_sizes); i++) {
      const uint32_t index_size_B = index_sizes[i];
      struct panvk_gs_indirect_setup in = {
         .index_buffer = 0x200000 + 5 * index_size_B,
         .draw = 0x300000,
         .vp = 0x400000,
         .p = 0x400100,
         .heap = 0x500000,
         .vs_wg_count = 0x500040,
         .gs_wg_count = 0x500050,
         .vs_outputs = VARYING_BIT_POS | VARYING_BIT_COL0,
         .index_size_B = index_size_B,
         .index_buffer_range_el = index_size_B ? 15 : 0,
         .prim = MESA_PRIM_TRIANGLE_STRIP,
         .is_prefix_summing = index_size_B == 4,
         .max_indices = 3,
         .shape = POLY_GS_SHAPE_DYNAMIC_INDEXED,
         /* 不是补丁：填了也写 0，内核不读 */
         .verts_per_patch = 3,
      };
      struct panvk_gs_setup_args out;

      panvk_gs_fill_setup_args(&out, &in);

      CHECK(out.index_buffer ==
               (index_size_B ? in.index_buffer : PAN_SHADER_OOB_ADDRESS),
            "index size %u: index buffer %" PRIx64, index_size_B,
            out.index_buffer);
      CHECK(out.draw == in.draw, "index size %u: draw %" PRIx64, index_size_B,
            out.draw);
      CHECK(out.vp == in.vp && out.p == in.p && out.heap == in.heap &&
               out.vs_wg_count == in.vs_wg_count &&
               out.gs_wg_count == in.gs_wg_count,
            "index size %u: parameter addresses", index_size_B);
      CHECK(out.vs_outputs == in.vs_outputs, "index size %u: outputs %" PRIx64,
            index_size_B, out.vs_outputs);
      CHECK(out.index_size_B == index_size_B, "index size %u: got %u",
            index_size_B, out.index_size_B);
      CHECK(out.index_buffer_range_el == in.index_buffer_range_el,
            "index size %u: range %u, want %u", index_size_B,
            out.index_buffer_range_el, in.index_buffer_range_el);
      CHECK(out.prim == MESA_PRIM_TRIANGLE_STRIP, "index size %u: prim %u",
            index_size_B, out.prim);
      CHECK(out.is_prefix_summing == (index_size_B == 4),
            "index size %u: prefix sum %d", index_size_B,
            out.is_prefix_summing);
      CHECK(out.max_indices == 3, "index size %u: max indices %u",
            index_size_B, out.max_indices);
      CHECK(out.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED,
            "index size %u: shape %u", index_size_B, out.shape);
      CHECK(out.verts_per_patch == 0, "index size %u: verts per patch %u",
            index_size_B, out.verts_per_patch);
      CHECK(offsetof(struct panvk_gs_setup_args, verts_per_patch) +
                  sizeof(out.verts_per_patch) ==
               PANVK_GS_SETUP_ARGS_SIZE,
            "index size %u: size %zu, want %u", index_size_B,
            offsetof(struct panvk_gs_setup_args, verts_per_patch) +
               sizeof(out.verts_per_patch),
            PANVK_GS_SETUP_ARGS_SIZE);
   }

   /* 未细分的补丁：控制点数原样交给内核。 */
   const struct panvk_gs_indirect_setup patch_in = {
      .prim = MESA_PRIM_PATCHES,
      .shape = POLY_GS_SHAPE_DYNAMIC_INDEXED,
      .verts_per_patch = 3,
   };
   struct panvk_gs_setup_args patch_out;

   panvk_gs_fill_setup_args(&patch_out, &patch_in);
   CHECK(patch_out.prim == MESA_PRIM_PATCHES && patch_out.verts_per_patch == 3,
         "patch: prim %u, verts per patch %u", patch_out.prim,
         patch_out.verts_per_patch);

   /* rast 从 poly_geometry_params.draw 装 INDEX_COUNT 起的寄存器：偏移就是 draw
    * 在结构里的位置，前三个字与 VkDrawIndexedIndirectCommand 的同名字段同排布。 */
   CHECK(PANVK_GS_DRAW_PARAMS_OFFSET ==
            offsetof(struct poly_geometry_params, draw),
         "draw offset %u", PANVK_GS_DRAW_PARAMS_OFFSET);
   CHECK(sizeof(VkDrawIndexedIndirectCommand) ==
            sizeof(struct poly_indirect_draw),
         "draw command size %zu, want %zu", sizeof(VkDrawIndexedIndirectCommand),
         sizeof(struct poly_indirect_draw));

   const VkDrawIndexedIndirectCommand vk_cmd = {
      .indexCount = 12,
      .instanceCount = 3,
      .firstIndex = 7,
      .vertexOffset = 0,
      .firstInstance = 0,
   };
   struct poly_geometry_params gp;

   memset(&gp, 0, sizeof(gp));
   memcpy((uint8_t *)&gp + PANVK_GS_DRAW_PARAMS_OFFSET, &vk_cmd,
          sizeof(vk_cmd));
   CHECK(gp.draw.index_count == 12 && gp.draw.instance_count == 3 &&
            gp.draw.first_index == 7,
         "draw words %u %u %u", gp.draw.index_count, gp.draw.instance_count,
         gp.draw.first_index);
}

/* setup 内核（panlib_gs_setup_indirect）的图元数与网格在主机上的等价算法：
 * poly_decomposed_prims_for_vertices_with_tess 按每个补丁的控制点数算每实例的
 * 图元数，poly_geometry_params_set_grid 按它设网格、输入图元数与 rast 的数量。
 * 补丁每个控制点数个顶点一个图元，余下的顶点不画（D3D11.3 功能规范 11.8.1.1～
 * 11.8.1.2）；控制点数为 0 时 0 个图元。非补丁拓扑的结果与
 * poly_geometry_params_set_draw 逐字节相同。
 * 7 个顶点、1 个实例、3 个控制点是探针 d3d12probe -gts 的 gts_patch_indirect
 * 写进参数缓冲的取值（顶点数 7、实例数 1），画 2 个补丁。 */
struct setup_patch_case {
   enum mesa_prim prim;
   uint32_t vertices, instances, verts_per_patch;
   uint32_t want_prims;
};

static void
test_setup_patch_prims(void)
{
   static const struct setup_patch_case cases[] = {
      {MESA_PRIM_PATCHES, 12, 1, 3, 4},
      {MESA_PRIM_PATCHES, 14, 1, 4, 3},
      {MESA_PRIM_PATCHES, 7, 1, 3, 2},  /* gts_patch_indirect */
      {MESA_PRIM_PATCHES, 12, 5, 32, 0},
      {MESA_PRIM_PATCHES, 12, 2, 0, 0}, /* 控制点数未知 */
      {MESA_PRIM_PATCHES, 64, 3, 32, 2},
      {MESA_PRIM_TRIANGLES, 12, 1, 0, 4},
      {MESA_PRIM_TRIANGLES, 14, 2, 3, 4}, /* 非补丁不读控制点数 */
      {MESA_PRIM_TRIANGLE_STRIP, 7, 3, 0, 5},
      {MESA_PRIM_LINES, 9, 1, 0, 4},
      {MESA_PRIM_POINTS, 5, 4, 0, 5},
   };
   static const enum poly_gs_shape shapes[] = {
      POLY_GS_SHAPE_DYNAMIC_INDEXED,
      POLY_GS_SHAPE_STATIC_PER_INSTANCE,
      POLY_GS_SHAPE_STATIC_PER_PRIM,
      POLY_GS_SHAPE_STATIC_INDEXED,
   };
   const uint32_t wg[3] = {64, 1, 1};

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct setup_patch_case *c = &cases[i];
      const uint32_t prims = poly_decomposed_prims_for_vertices_with_tess(
         c->prim, (int)c->vertices, c->verts_per_patch);

      CHECK(prims == c->want_prims, "case %u: %u primitives, want %u", i, prims,
            c->want_prims);

      for (unsigned s = 0; s < ARRAY_SIZE(shapes); s++) {
         struct poly_geometry_params gp, ref;

         poly_geometry_params_init(&gp, c->prim, wg);
         poly_geometry_params_set_grid(&gp, shapes[s], 6, prims, c->instances);

         CHECK(gp.grid[0] == c->want_prims && gp.grid[1] == c->instances &&
                  gp.input_primitives == c->want_prims * c->instances,
               "case %u shape %u: grid %u x %u, %u input primitives", i,
               (unsigned)shapes[s], gp.grid[0], gp.grid[1],
               gp.input_primitives);

         if (c->prim == MESA_PRIM_PATCHES)
            continue;

         /* 非补丁：与 set_draw 的当前实现逐字节相同 */
         poly_geometry_params_init(&ref, c->prim, wg);
         poly_geometry_params_set_draw(&ref, c->prim, shapes[s], 6, c->vertices,
                                       c->instances);
         CHECK(memcmp(&gp, &ref, sizeof(gp)) == 0,
               "case %u shape %u: set_grid differs from set_draw", i,
               (unsigned)shapes[s]);
      }
   }

   /* 每个图元的顶点数是控制点数：3 个控制点、12 个顶点的 4 个补丁正好用完全部
    * 顶点，4 个控制点、14 个顶点的 3 个补丁用 12 个，余下 2 个不画。 */
   CHECK(poly_decomposed_prims_for_vertices_with_tess(MESA_PRIM_PATCHES, 12, 3) *
               3 ==
            12,
         "3-point patches do not use all 12 vertices");
   CHECK(poly_decomposed_prims_for_vertices_with_tess(MESA_PRIM_PATCHES, 14, 4) *
               4 ==
            12,
         "4-point patches use other than 12 of 14 vertices");
}

/* 子队列提交前申请哪些资源、运行哪一条 REQ_RESOURCE 流。
 *
 * 资源位取 cs_builder.h 的真实枚举；三条子队列平时申请的资源照
 * panvk_vX_gpu_queue.c 的 get_resource_mask，顶点/分块子队列在报 geometryShader
 * 的设备上可以追加计算资源（get_optional_resource_mask）。 */
#define VT_BASE      (CS_IDVS_RES | CS_TILER_RES)
#define VT_OPTIONAL  CS_COMPUTE_RES
#define ALL_RES      (CS_COMPUTE_RES | CS_FRAG_RES | CS_TILER_RES | CS_IDVS_RES)

struct req_res_case {
   const char *name;
   uint32_t used, held, base, optional;
   uint32_t want_mask;
   unsigned want_stream;
};

static void
test_req_resource(void)
{
   static const struct req_res_case cases[] = {
      /* 开发板 vkgeom -gs 第一次提交：三条子队列各运行一条 8 字节的 REQ_RESOURCE 流
       * （seqno 2），之后顶点/分块的用户流卡住。
       * 几何绘制在顶点/分块流上发 RUN_COMPUTE、RUN_IDVS、FINISH_TILING，片元流
       * 发 RUN_FRAGMENT，计算流发读回的拷贝。顶点/分块要运行 1 号流（带计算资源），
       * 顶点/分块运行的是 1 号流。 */
      {"vkgeom first submit, vertex/tiler", VT_BASE | CS_COMPUTE_RES, 0,
       VT_BASE, VT_OPTIONAL, VT_BASE | CS_COMPUTE_RES, 1},
      {"vkgeom first submit, fragment", CS_FRAG_RES, 0, CS_FRAG_RES, 0,
       CS_FRAG_RES, 0},
      {"vkgeom first submit, compute", CS_COMPUTE_RES, 0, CS_COMPUTE_RES, 0,
       CS_COMPUTE_RES, 0},

      /* 不用几何的绘制（vkgfx）：能发计算的设备上也只运行 0 号流，与 pkg-gs 相同。 */
      {"plain draw on a GS device", VT_BASE, 0, VT_BASE, VT_OPTIONAL, VT_BASE,
       0},
      /* RK_VK_GS=0：没有可追加的资源，与上游相同。 */
      {"plain draw with RK_VK_GS=0", VT_BASE, 0, VT_BASE, 0, VT_BASE, 0},

      /* 先有不用几何的提交，再有几何绘制：要补申请计算资源，记账掩码同步更新。
       * 顶点/分块流按 1 号流走，计算资源随之申请。 */
      {"geometry after plain draws", VT_BASE | CS_COMPUTE_RES, VT_BASE, VT_BASE,
       VT_OPTIONAL, VT_BASE | CS_COMPUTE_RES, 1},
      /* 已经带计算资源时，不用几何的提交不再申请，也不释放计算资源。 */
      {"plain draw after geometry", VT_BASE, VT_BASE | CS_COMPUTE_RES, VT_BASE,
       VT_OPTIONAL, 0, 0},
      {"geometry again", VT_BASE | CS_COMPUTE_RES, VT_BASE | CS_COMPUTE_RES,
       VT_BASE, VT_OPTIONAL, 0, 0},

      /* 顶点/分块流上只有计算（例如渲染通道外的统计内核）：仍连 IDVS 与分块一起
       * 申请。 */
      {"compute only on vertex/tiler", CS_COMPUTE_RES, 0, VT_BASE, VT_OPTIONAL,
       VT_BASE | CS_COMPUTE_RES, 1},
      /* 流里没有作业（只有写内存与同步）：不申请。 */
      {"no jobs", 0, 0, VT_BASE, VT_OPTIONAL, 0, 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct req_res_case *c = &cases[i];
      const uint32_t mask =
         panvk_req_resource_mask(c->used, c->held, c->base, c->optional);

      CHECK(mask == c->want_mask, "%s: mask 0x%x, want 0x%x", c->name, mask,
            c->want_mask);
      if (mask) {
         const unsigned stream =
            panvk_req_resource_stream_index(mask, c->optional);
         CHECK(stream == c->want_stream, "%s: stream %u, want %u", c->name,
               stream, c->want_stream);
      }
   }

   /* 同一次提交里两个命令缓冲：掩码按次序累加，最后按累加的结果选流。两种次序
    * 都要落到带计算资源的 1 号流。 */
   {
      uint32_t held = 0, m;

      m = panvk_req_resource_mask(VT_BASE, held, VT_BASE, VT_OPTIONAL);
      held = m ? m : held;
      m = panvk_req_resource_mask(VT_BASE | CS_COMPUTE_RES, held, VT_BASE,
                                  VT_OPTIONAL);
      held = m ? m : held;
      CHECK(held == (VT_BASE | CS_COMPUTE_RES) &&
               panvk_req_resource_stream_index(held, VT_OPTIONAL) == 1,
            "plain then geometry: held 0x%x", held);

      held = 0;
      m = panvk_req_resource_mask(VT_BASE | CS_COMPUTE_RES, held, VT_BASE,
                                  VT_OPTIONAL);
      held = m ? m : held;
      m = panvk_req_resource_mask(VT_BASE, held, VT_BASE, VT_OPTIONAL);
      held = m ? m : held;
      CHECK(held == (VT_BASE | CS_COMPUTE_RES) &&
               panvk_req_resource_stream_index(held, VT_OPTIONAL) == 1,
            "geometry then plain: held 0x%x", held);
   }

   /* 顶点/分块子队列的全部组合：used 取四个资源位的 16 种，held 取 0 与
    * base | optional 的全部子集。合法的 used 只含 base | optional 的位，越界的
    * 由驱动断言，这里不测。 */
   for (uint32_t used = 0; used <= ALL_RES; used++) {
      if (used & ~(VT_BASE | VT_OPTIONAL))
         continue;
      for (uint32_t held = 0; held <= ALL_RES; held++) {
         if (held & ~(VT_BASE | VT_OPTIONAL))
            continue;

         const uint32_t mask =
            panvk_req_resource_mask(used, held, VT_BASE, VT_OPTIONAL);

         if (!(used & ~held)) {
            CHECK(mask == 0, "used 0x%x held 0x%x: mask 0x%x, want 0", used,
                  held, mask);
            continue;
         }
         CHECK((mask & VT_BASE) == VT_BASE && (mask & held) == held &&
                  (mask & used) == used && !(mask & ~(VT_BASE | VT_OPTIONAL)),
               "used 0x%x held 0x%x: mask 0x%x", used, held, mask);
         CHECK(panvk_req_resource_stream_index(mask, VT_OPTIONAL) ==
                  ((mask & CS_COMPUTE_RES) ? 1u : 0u),
               "used 0x%x held 0x%x: stream for mask 0x%x", used, held, mask);
      }
   }
}

/* IDVS 的图元重启位。没有几何着色器时照应用；有几何
 * 着色器时只看 rast 的形状，带索引的两种开、不带索引的两种关，与应用的设置无关。 */
static void
test_idvs_primitive_restart(void)
{
   static const struct {
      enum poly_gs_shape shape;
      bool want;
   } shapes[] = {
      {POLY_GS_SHAPE_DYNAMIC_INDEXED, true},
      {POLY_GS_SHAPE_STATIC_INDEXED, true},
      {POLY_GS_SHAPE_STATIC_PER_PRIM, false},
      {POLY_GS_SHAPE_STATIC_PER_INSTANCE, false},
   };

   for (unsigned a = 0; a < 2; a++) {
      const bool app = a != 0;

      for (unsigned i = 0; i < ARRAY_SIZE(shapes); i++) {
         const unsigned shape = (unsigned)shapes[i].shape;

         CHECK(panvk_idvs_primitive_restart(false, shapes[i].shape, app) == app,
               "no GS, shape %u, app restart %u: want the app setting", shape,
               a);
         CHECK(panvk_idvs_primitive_restart(true, shapes[i].shape, app) ==
                  shapes[i].want,
               "GS shape %u, app restart %u: want %u", shape, a,
               (unsigned)shapes[i].want);
      }
   }

   /* 开发板 gs-dynamic：输出顶点数随图元号变，是动态形状；vkCmdDraw 不带索引，应用
     * 没开重启。 */
   CHECK(panvk_idvs_primitive_restart(true, POLY_GS_SHAPE_DYNAMIC_INDEXED,
                                      false),
         "vkgeom gs-dynamic: the rast draw needs primitive restart");

   /* 关着重启时，主 GS 填的 -1 被当成顶点号。按 poly_nir_lower_gs.c 的动态形状
    * 解码：步长取 max_vertices = 4 的 2 的幂 4，primitives_log2 = log2(4 个图元)，
    * 得实例 0x0FFFFFFF、图元 3；输入顶点 = 实例 × 12 + 图元 × 3，32 位回绕成
    * 0xBFFFFFFD。顶点输出缓冲按 POS、VAR0 两个输出排，gl_Position 的偏移是
    * poly_tcs_in_offs_el × 16（geometry.cl 的 poly_vertex_output_address），多出
    * 约 32 GiB。开发板页错误地址减去这个偏移，得到 16 字节对齐、落在驱动保留段
    * [0x40000000, 0x100000000) 里的顶点输出缓冲基址。 */
   {
      const uint32_t raw = 0xffffffffu;
      const uint32_t stride = 4, primitives_log2 = 2, verts = 12;
      const uint32_t unrolled = raw / stride;
      const uint32_t prim = unrolled & ((1u << primitives_log2) - 1);
      const uint32_t inst = unrolled >> primitives_log2;
      const uint32_t vtx = inst * verts + prim * 3;
      const uint64_t offset =
         (uint64_t)poly_tcs_in_offs_el(vtx, VARYING_SLOT_POS,
                                       VARYING_BIT_POS | VARYING_BIT_VAR(0)) *
         16;
      const uint64_t fault = 0x8fff69180ull;
      const uint64_t base = fault - offset;

      CHECK(prim == 3 && inst == 0x0fffffffu && vtx == 0xbffffffdu,
            "restart index decodes to primitive %u instance 0x%x vertex 0x%x",
            prim, inst, vtx);
      CHECK(offset == 0x7ffffffa0ull,
            "restart index: offset 0x%" PRIx64 ", want 0x7ffffffa0", offset);
      CHECK(base >= 0x40000000ull && base < 0x100000000ull && base % 16 == 0,
            "board fault 0x%" PRIx64 " minus the offset gives 0x%" PRIx64
            ", not a vertex output buffer in the reserved VA",
            fault, base);
   }
}

/* 这次绘制要不要往 v10 的图元大小寄存器写线宽
 * （PRIMITIVE_SIZE.fixed_sized，IDVS 60 号）。有几何着色器时按 GS 的输出拓扑判，
 * 没有时按应用的输入拓扑判；线列表与线带都要。GS 的输出拓扑只有这里列的五种，
 * 与驱动 translate_gs_rast_draw_mode 认的五种一致。 */
static void
test_idvs_line_width(void)
{
   static const enum mesa_prim gs_modes[] = {
      MESA_PRIM_POINTS,    MESA_PRIM_LINES, MESA_PRIM_LINE_STRIP,
      MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP,
   };

   for (unsigned g = 0; g < ARRAY_SIZE(gs_modes); g++) {
      const bool want = gs_modes[g] == MESA_PRIM_LINES ||
                        gs_modes[g] == MESA_PRIM_LINE_STRIP;

      /* 没有几何着色器时输出模式不参与判定，按应用的输入拓扑判。 */
      CHECK(!panvk_idvs_needs_line_width(
                false, gs_modes[g], VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
            "no GS, gs mode %u: the app topology decides", gs_modes[g]);
      CHECK(panvk_idvs_needs_line_width(true, gs_modes[g],
                                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) ==
               want,
            "GS mode %u with triangle input: want %u", gs_modes[g],
            (unsigned)want);
   }

   /* 11 个 SDK 拓扑都输入一遍：没有几何着色器时只有两种线拓扑要线宽。 */
   for (unsigned t = 0; t < ARRAY_SIZE(topologies); t++) {
      CHECK(panvk_idvs_needs_line_width(false, MESA_PRIM_POINTS,
                                        topologies[t]) ==
               (topologies[t] == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
                topologies[t] == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP),
            "no GS, app topology %u: only lines need the line width", t);
   }

   /* 开发板 gs-static 的 P_LINE：vkCmdDraw(3, 1, 6, 0)，绑定的输入拓扑是
    * TRIANGLE_LIST，gs_line2 输出 line_strip（2 顶点，静态数量）。poly 拆段后
    * 形状是 STATIC_PER_INSTANCE、输出模式分解成 LINES，rast 的索引数 2、实例数
     * 1 本来就对；这个组合要写线宽寄存器，y = 48 的整条线才画得出来
     *。 */
   {
      struct panvk_gs_direct_draw in =
         base_draw(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                   POLY_GS_SHAPE_STATIC_PER_INSTANCE);
      struct panvk_gs_direct_params p;

      in.vertex_count = 3;
      in.instance_count = 1;
      in.max_indices = 2;
      CHECK(panvk_gs_fill_direct_params(&p, &in), "gs-static line fill");
      CHECK(p.gp.draw.index_count == 2, "gs-static line index count %u",
            p.gp.draw.index_count);
      CHECK(p.gp.draw.instance_count == 1,
            "gs-static line instance count %u", p.gp.draw.instance_count);
      CHECK(panvk_idvs_needs_line_width(true, MESA_PRIM_LINES,
                                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
            "gs-static line: the rast draw needs the line width");
   }

   /* 同一项的三角形与矩形（gs_tri3、gs_quad4 拆段后都是 TRIANGLES、不带索引）：
    * 行为不变，不写线宽寄存器。 */
   CHECK(!panvk_idvs_needs_line_width(true, MESA_PRIM_TRIANGLES,
                                      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
         "gs-static triangle: no line width write");
}

/* 线框的同一个三角形在三角形列表与三角形带里交给光栅化段的绘制参数。
 *
 * 开发板实测：CTS dEQP-VK.rasterization.culling 的 front_triangles_line（列表）与
 * back_triangle_strip_line（带）都是 vkCmdDraw(6, 1, 0, 0)，顶点相同；列表用例里
 * 三角形 (v3, v4, v5) 的边画在线段上，带用例里同一条边偏一列。多边形模式几何
 * 着色器线模式拆出的形状是动态索引，每个输入图元 6 个索引槽（线带 4 个顶点，
 * 最坏情形逐段发、每段后跟一个重启值）。
 *
 * 两种拓扑只应差在输入图元数与由它推出的量上：图元数 2 与 4、图元号的位数 1 与
 * 2、索引槽数 12 与 24、输入拓扑。其余各项相同：实例数、顶点参数缓冲、顶点输出
 * 缓冲的大小、光栅化段按线带画并带线宽与图元重启。 */
static void
test_polygon_mode_list_strip(void)
{
   struct panvk_gs_direct_params p[2];
   static const VkPrimitiveTopology topology[2] = {
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
   };
   static const uint32_t prims[2] = {2, 4};

   for (unsigned i = 0; i < 2; i++) {
      struct panvk_gs_direct_draw in =
         base_draw(topology[i], POLY_GS_SHAPE_DYNAMIC_INDEXED);

      in.vertex_count = 6;
      in.instance_count = 1;
      in.max_indices = 6;
      in.count_words = 1;
      in.prefix_sum = false;
      in.flat_outputs = 0;
      in.vertex_outputs =
         VARYING_BIT_POS | BITFIELD64_BIT(VARYING_SLOT_VAR0);

      CHECK(panvk_gs_fill_direct_params(&p[i], &in),
            "polygon mode %s: fill", i ? "strip" : "list");

      CHECK(p[i].input_primitives == prims[i] &&
               p[i].gp.grid[0] == prims[i] && p[i].gp.grid[1] == 1,
            "polygon mode %s: %u input primitive(s), grid %u x %u",
            i ? "strip" : "list", p[i].input_primitives, p[i].gp.grid[0],
            p[i].gp.grid[1]);
      CHECK(p[i].gp.primitives_log2 == i + 1,
            "polygon mode %s: primitives_log2 %u", i ? "strip" : "list",
            p[i].gp.primitives_log2);
      CHECK(p[i].gp.draw.index_count == 6 * prims[i] &&
               p[i].rast_vertices == 6 * prims[i] &&
               p[i].output_index_buffer_size == 4 * 6 * prims[i],
            "polygon mode %s: %u rast index(es), index buffer %u byte(s)",
            i ? "strip" : "list", p[i].gp.draw.index_count,
            p[i].output_index_buffer_size);
      CHECK(p[i].gp.input_topology == mesa_prim_for_vk(topology[i]),
            "polygon mode %s: input topology %u", i ? "strip" : "list",
            p[i].gp.input_topology);

      /* 光栅化段按几何着色器的输出图元画：线带要线宽；动态索引形状的索引缓冲
       * 里有重启值，图元重启位要开，与应用的设置无关。 */
      CHECK(panvk_idvs_needs_line_width(true, MESA_PRIM_LINE_STRIP,
                                        topology[i]),
            "polygon mode %s: the rast draw needs the line width",
            i ? "strip" : "list");
      CHECK(panvk_idvs_primitive_restart(true, POLY_GS_SHAPE_DYNAMIC_INDEXED,
                                         false),
            "polygon mode %s: the rast draw needs primitive restart",
            i ? "strip" : "list");
   }

   CHECK(p[0].gp.draw.instance_count == 1 && p[1].gp.draw.instance_count == 1 &&
            p[0].rast_instances == 1 && p[1].rast_instances == 1,
         "polygon mode list/strip: rast instance count %u / %u",
         p[0].gp.draw.instance_count, p[1].gp.draw.instance_count);
   CHECK(memcmp(&p[0].vp, &p[1].vp, sizeof(p[0].vp)) == 0,
         "polygon mode list/strip: vertex params differ");
   CHECK(p[0].vertex_output_buffer_size == 6 * 2 * 16 &&
            p[1].vertex_output_buffer_size == p[0].vertex_output_buffer_size,
         "polygon mode list/strip: vertex output buffer %u / %u byte(s)",
         p[0].vertex_output_buffer_size, p[1].vertex_output_buffer_size);
   CHECK(p[0].count_buffer_size == 16 && p[1].count_buffer_size == 16 &&
            p[0].gp.count_buffer_stride == p[1].gp.count_buffer_stride,
         "polygon mode list/strip: count buffer %u / %u byte(s)",
         p[0].count_buffer_size, p[1].count_buffer_size);

   /* 几何参数缓冲里只有上面列的几项不同：把它们抹平后两份逐字节相同。 */
   struct poly_geometry_params a = p[0].gp, b = p[1].gp;

   b.grid[0] = a.grid[0];
   b.input_primitives = a.input_primitives;
   b.primitives_log2 = a.primitives_log2;
   b.draw.index_count = a.draw.index_count;
   b.input_topology = a.input_topology;
   CHECK(memcmp(&a, &b, sizeof(a)) == 0,
         "polygon mode list/strip: geometry params differ outside the "
         "primitive count, primitives_log2, index count and topology");
}

/* 间接绘制补进软件顶点着色器推常量的起始顶点取命令的
 * 哪个字。软件顶点着色器的顶点号 = 索引缓冲第 x 项（不带索引时是 x）+ 起始顶点
 * （poly 的软件输入装配），间接绘制时推常量由 CPU 按 0 打包、setup 内核也不读那
 * 一字：带索引的间接绘制由命令流从命令副本的第 4 个字补，不带索引的从第 3 个字
 * 补；直接绘制不补。
 * 图元重启时读的还是命令副本：展开内核把 in_draw[3] 原样带进 out_draw[3]
 * （src/panfrost/libpan/geometry.cl 的 pan_gs_unroll_restart）。 */
static void
test_sw_vs_vertex_base(void)
{
   /* 字序号与 VkDraw[Indexed]IndirectCommand 的排布一致。 */
   CHECK(offsetof(VkDrawIndexedIndirectCommand, vertexOffset) ==
               3 * sizeof(uint32_t),
         "vertexOffset is word 3 of the indexed command");
   CHECK(offsetof(VkDrawIndirectCommand, firstVertex) ==
               2 * sizeof(uint32_t),
         "firstVertex is word 2 of the non-indexed command");

   /* 开发板 gs-indirect 的两条绘制命令原样字节：vkCmdDrawIndirect 的
    * VkDrawIndirectCommand {3,1,0,0,0} 在间接缓冲偏移 0，vkCmdDrawIndexedIndirect
    * 的 VkDrawIndexedIndirectCommand {3,1,0,3,0} 在偏移 20、步长 20，索引缓冲
    * idx32 = {0,1,2}
    *。 */
   static const uint32_t non_indexed_cmd[4] = {3, 1, 0, 0};
   static const uint32_t indexed_cmd[5] = {3, 1, 0, 3, 0};
   static const uint32_t idx32[3] = {0, 1, 2};

   /* 第一笔：非索引间接，补命令的第 3 个字 firstVertex。开发板这条是 0，补 0 与按 0 打包相同
    * 按 0 打包相同，vkgeom gs-indirect 的行为不变。 */
   const int nonidx_word = panvk_gs_sw_vs_vertex_base_word(true, 0);

   CHECK(nonidx_word == 2, "indirect non-indexed draw: word %d, want 2",
         nonidx_word);
   if (nonidx_word >= 0 && (unsigned)nonidx_word < ARRAY_SIZE(non_indexed_cmd)) {
      CHECK(non_indexed_cmd[nonidx_word] == 0,
            "board non-indexed command: patches %u, want 0",
            non_indexed_cmd[nonidx_word]);
   }

   /* CTS dEQP-VK.draw.renderpass.basic_draw.draw_indirect
    * .line_list_with_adjacency.45_multi_command 的形状：两条
    * VkDrawIndirectCommand，第一条 firstVertex 为 0，第二条 firstVertex 是
    * [0, OFFSET_LIMIT] 里的随机值（vktBasicDrawTests.cpp 的 createTests，
    * DRAW_COMMAND_TYPE_DRAW_INDIRECT 一支；顶点数 = 4 × 45 + 1 = 181）。这里取
    * firstVertex 7 代表随机值。软件顶点着色器第 x 个线程要取 firstVertex + x 号
    * 顶点；不补时第二条命令取的是 x 号，与第一条画成同一组图元，开发板那 3 条画错。 */
   static const uint32_t cts_cmds[2][4] = {{181, 1, 0, 0}, {181, 1, 7, 0}};

   if (nonidx_word >= 0 && (unsigned)nonidx_word < ARRAY_SIZE(cts_cmds[0])) {
      for (unsigned c = 0; c < ARRAY_SIZE(cts_cmds); c++) {
         for (unsigned x = 0; x < cts_cmds[c][0]; x += 44) {
            CHECK(x + cts_cmds[c][nonidx_word] == x + cts_cmds[c][2],
                  "cts command %u: sw VS fetches vertex %u, want %u", c,
                  x + cts_cmds[c][nonidx_word], x + cts_cmds[c][2]);
         }
      }
   }

   /* 第二笔：带索引的间接绘制，补命令的第 4 个字。起始顶点取 0 时输入装配
    * 取索引值本身的顶点 idx32 = {0,1,2}（vkgeom 顶点缓冲里红三角的 0～2 号），
    * 绿三角的 3～5 号一个像素都画不出；补 3 之后取 idx32[x] + 3 = {3,4,5}。 */
   const int word = panvk_gs_sw_vs_vertex_base_word(true, 4);

   CHECK(word == 3, "indirect indexed draw: word %d, want 3", word);

   /* 字号对不上时后面的取值越界，不读：字号那一项已经报了。 */
   if (word >= 0 && (unsigned)word < ARRAY_SIZE(indexed_cmd)) {
      CHECK(indexed_cmd[word] == 3,
            "board indexed command: word 3 is %u, want 3", indexed_cmd[word]);
      for (unsigned x = 0; x < ARRAY_SIZE(idx32); x++) {
         CHECK(idx32[x] + indexed_cmd[word] == 3u + x,
               "board command: sw VS fetches vertex %u, want %u",
               idx32[x] + indexed_cmd[word], 3u + x);
      }
   }

   /* 带计数的间接绘制（gs-indirect-count）：两条索引命令都按第 4 个字补。计数只
    * 放行第一条，它的 vertexOffset 是 0，补 0 与按 0 打包相同，行为不变
    *。 */
   static const uint32_t count_cmds[2][5] = {{3, 1, 0, 0, 0}, {3, 1, 0, 3, 0}};

   if (word >= 0 && (unsigned)word < ARRAY_SIZE(count_cmds[0])) {
      CHECK(count_cmds[0][word] == 0, "first counted command patches %u, want 0",
            count_cmds[0][word]);
      CHECK(count_cmds[1][word] == 3,
            "second counted command patches %u, want 3", count_cmds[1][word]);
   }

   /* 直接绘制：推常量由 CPU 按 draw->vertex.base 打包，带索引与不带索引都不补
    * （gs-indexed-restart 是直接绘制，行为不变）。 */
   CHECK(panvk_gs_sw_vs_vertex_base_word(false, 4) == -1,
         "direct indexed draw: the CPU packs the vertex base");
   CHECK(panvk_gs_sw_vs_vertex_base_word(false, 0) == -1,
         "direct non-indexed draw: the CPU packs the vertex base");

   /* 三档 VkIndexType 的带索引间接绘制都取第 4 个字（U8、U16 上过板的是
    * gs-indexed-restart 的直接绘制；U32 是 gs-indirect 的间接绘制）。 */
   static const uint32_t index_sizes[] = {1, 2, 4};

   for (unsigned i = 0; i < ARRAY_SIZE(index_sizes); i++) {
      CHECK(panvk_gs_sw_vs_vertex_base_word(true, index_sizes[i]) == 3,
            "index size %u: word %d, want 3", index_sizes[i],
            panvk_gs_sw_vs_vertex_base_word(true, index_sizes[i]));
   }
}

/* 间接绘制补进各段推常量的起始实例取命令的哪个字：带索引第 5 字（4）、不带索引
 * 第 4 字（3），直接绘制不补（-1）。字序号与 VkDraw[Indexed]IndirectCommand 的排布
 * 一致；开发板上的 gs-indirect-inst 与加索引那一笔各验证一条。 */
static void
test_gs_indirect_first_instance(void)
{
   CHECK(offsetof(VkDrawIndexedIndirectCommand, firstInstance) ==
                4 * sizeof(uint32_t),
         "firstInstance is word 4 of the indexed command");
   CHECK(offsetof(VkDrawIndirectCommand, firstInstance) ==
                3 * sizeof(uint32_t),
         "firstInstance is word 3 of the non-indexed command");

   static const uint32_t non_indexed_cmd[4] = {3, 1, 0, 1};
   static const uint32_t indexed_cmd[5] = {3, 1, 0, 0, 2};
   static const uint32_t index_sizes[] = {1, 2, 4};

   const int nonidx_word = panvk_gs_indirect_first_instance_word(true, 0);

   CHECK(nonidx_word == 3, "indirect non-indexed draw: word %d, want 3",
         nonidx_word);
   if (nonidx_word >= 0 && (unsigned)nonidx_word < ARRAY_SIZE(non_indexed_cmd)) {
      CHECK(non_indexed_cmd[nonidx_word] == 1,
            "vkgeom gs-indirect-inst: command word %d is %u, want 1",
            nonidx_word, non_indexed_cmd[nonidx_word]);
   }

   const int word = panvk_gs_indirect_first_instance_word(true, 4);

   CHECK(word == 4, "indirect indexed draw: word %d, want 4", word);
   if (word >= 0 && (unsigned)word < ARRAY_SIZE(indexed_cmd)) {
      /* 带索引那一笔的 firstInstance 是 2（顶点段按实例号右移 32 像素）。 */
      CHECK(indexed_cmd[word] == 2,
            "vkgeom indexed draw: command word %d is %u, want 2", word,
            indexed_cmd[word]);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(index_sizes); i++) {
      CHECK(panvk_gs_indirect_first_instance_word(true, index_sizes[i]) == 4,
            "index size %u: word %d, want 4", index_sizes[i],
            panvk_gs_indirect_first_instance_word(true, index_sizes[i]));
   }

   /* 直接绘制由 CPU 按 draw->instance.base 打包，两种形状都不补。 */
   CHECK(panvk_gs_indirect_first_instance_word(false, 4) == -1,
         "direct indexed draw: the CPU packs the base instance");
   CHECK(panvk_gs_indirect_first_instance_word(false, 0) == -1,
         "direct non-indexed draw: the CPU packs the base instance");
}

/* EndRendering 收尾给统计查询置可用位那一段的暂存寄存器。
 * v10、v11 的 CS_REG_SCRATCH_COUNT 是 18（66～83 号），v12 起是 50（66～115 号）
 *。前六段是同一段里
 * 还在用的寄存器（sync_addr、cs_iter_sb_update、add_val、ringbuf_sync_addr、
 * release_sz、刷缓存号），后三段是统计链的。 */
static void
test_frag_end_scratch_regs(void)
{
   const unsigned v10_count = 83 - 66 + 1, v12_count = 115 - 66 + 1;
   struct panvk_scratch_range regs[] = {
      {"sync_addr", 0, 2},
      {"sb_update", 2, 2},
      {"add_val", 4, 2},
      {"ringbuf_sync_addr", 6, 2},
      {"release_sz", 8, 1},
      {"flush_id", 10, 1},
      {"stats_chain", PANVK_FRAG_END_STATS_CHAIN_REG, 2},
      {"stats_syncobj", PANVK_FRAG_END_STATS_SYNCOBJ_REG, 2},
      {"stats_linked", PANVK_FRAG_END_STATS_LINKED_REG, 1},
   };
   const unsigned n = ARRAY_SIZE(regs);
   const unsigned linked = n - 1;
   unsigned bad = ~0u;

   CHECK(panvk_scratch_ranges_ok(regs, n, v10_count, &bad),
         "v10: %s does not fit or overlaps", regs[bad].name);
   bad = ~0u;
   CHECK(panvk_scratch_ranges_ok(regs, n, v12_count, &bad),
         "v12: %s does not fit or overlaps", regs[bad].name);

   /* 开发板："已挂链"标志在 18 号，v10 录制时断言 start + count <=
    * CS_REG_SCRATCH_COUNT。v12 起有 50 个，同一写法不出错。 */
   regs[linked].start = 18;
   bad = ~0u;
   CHECK(!panvk_scratch_ranges_ok(regs, n, v10_count, &bad) && bad == linked,
         "v10: register 18 must be rejected (bad %u)", bad);
   CHECK(panvk_scratch_ranges_ok(regs, n, v12_count, &bad),
         "v12: register 18 fits");

   /* 与同一段在用的寄存器重叠、空段也要报。 */
   regs[linked].start = 10;
   bad = ~0u;
   CHECK(!panvk_scratch_ranges_ok(regs, n, v10_count, &bad) && bad == linked,
         "overlap with flush_id must be rejected (bad %u)", bad);
   regs[linked].start = PANVK_FRAG_END_STATS_LINKED_REG;
   regs[linked].count = 0;
   bad = ~0u;
   CHECK(!panvk_scratch_ranges_ok(regs, n, v10_count, &bad) && bad == linked,
         "an empty range must be rejected (bad %u)", bad);
}

/* 管线统计计数器的压缩寻址与计算调用的每组线程数。
 * 池子形状按开发板 vkgeom -stats 的三种池子取值（期望值来自 vkgeom.c 的判定式）：
 * stats-cs 只有计算调用位（槽 0，1×1×1 个工作组 × 64 线程，计数 64）；stats-bits
 * 逐位单开九轮加九位全开一轮（全开时计算调用位槽 8、地址基址 + 64，开发板读到 0
 * 就是该位的计数）；stats-fs 顶点调用与片元调用两位（开发板实测 6、156，槽 0、1）。
 *  */
static void
test_pipeline_stat_addr(void)
{
   const uint64_t base = 0x30000000ull;
   const VkQueryPipelineStatisticFlagBits cs_bit =
      VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;

   /* 开发板 stats-cs：只有计算调用位。计数落在基址（槽 0）。 */
   const VkQueryPipelineStatisticFlags cs_only = cs_bit;

   CHECK(panvk_pipeline_stat_slot(cs_only, cs_bit) == 0,
         "cs-only pool: compute invocations must be slot 0");
   CHECK(panvk_pipeline_stat_addr(base, cs_only, cs_bit) == base,
         "cs-only pool: counter address must be the base");
   CHECK(panvk_pipeline_stat_cs_local_threads(64, 1, 1) == 64,
         "stats_cs.comp has 64 threads per workgroup");
   CHECK(panvk_pipeline_stat_cs_local_threads(1, 1, 1) == 1,
         "a 1x1x1 local size counts one thread");

   /* 开发板 stats-bits 全开：八个图形位加计算调用位（SDK vulkan_core.h，计算
    * 调用位是 0x400，细分两位 0x100、0x200 排在它前面但开发板没开）。计算调用位
    * 前面有八个启用的位，槽 8。 */
   const VkQueryPipelineStatisticFlags all9 =
      0xff | VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;

   CHECK(panvk_pipeline_stat_slot(all9, cs_bit) == 8,
         "all-9 pool: compute invocations must be slot 8");
   CHECK(panvk_pipeline_stat_addr(base, all9, cs_bit) == base + 8 * 8,
         "all-9 pool: compute counter must be base + 64");
   CHECK(panvk_pipeline_stat_slot(all9, VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT) == 2,
         "all-9 pool: vertex invocations must be slot 2");
   CHECK(panvk_pipeline_stat_addr(base, all9, VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT) ==
            base + 2 * 8,
         "all-9 pool: vertex counter must be base + 16");

   /* stats-bits 逐位单开的九轮：每位单独成池，槽都是 0，按 SDK 的枚举值逐个输入。 */
   const VkQueryPipelineStatisticFlagBits bits[9] = {
      VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT,
      VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT,
      VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT,
      VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT,
      VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT,
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT,
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT,
      VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT,
      VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT,
   };

   for (unsigned b = 0; b < 9; b++) {
      CHECK(panvk_pipeline_stat_slot(bits[b], bits[b]) == 0,
            "single-bit pool %u: its bit must be slot 0", b);
      CHECK(panvk_pipeline_stat_addr(base, bits[b], bits[b]) == base,
            "single-bit pool %u: counter address must be the base", b);
   }

   /* 没启用的位不写：全开池去掉计算调用位后，这一位的地址是 0。 */
   const VkQueryPipelineStatisticFlags no_cs = all9 & ~cs_bit;

   CHECK(panvk_pipeline_stat_slot(no_cs, cs_bit) == -1,
         "a disabled bit must have no slot");
   CHECK(panvk_pipeline_stat_addr(base, no_cs, cs_bit) == 0,
         "a disabled bit must give no address");

   /* 没上过板的取值，按 SDK 头文件输入：细分控制（0x100）与细分求值（0x200）
    * 两位驱动接受建池（SUPPORTED_BITS 0x7ff）并计数，压缩序里各占一个槽，
    * 计算调用位被挤到它们后面。 */
   const VkQueryPipelineStatisticFlagBits tess_bits[2] = {
      VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT,
      VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT,
   };

   /* 两位各单开一次：单独成池，槽 0，地址是基址。 */
   for (unsigned b = 0; b < 2; b++) {
      CHECK(panvk_pipeline_stat_slot(tess_bits[b], tess_bits[b]) == 0,
            "single tess-bit pool %u: its bit must be slot 0", b);
      CHECK(panvk_pipeline_stat_addr(base, tess_bits[b], tess_bits[b]) == base,
            "single tess-bit pool %u: counter address must be the base", b);
   }

   /* 与计算调用位同开：细分控制在槽 0，计算调用位跟在它后面。 */
   const VkQueryPipelineStatisticFlags tess_cs = tess_bits[0] | cs_bit;

   CHECK(panvk_pipeline_stat_slot(tess_cs, cs_bit) == 1,
         "tess+cs pool: compute invocations must follow the tess slots");
   CHECK(panvk_pipeline_stat_addr(base, tess_cs, cs_bit) == base + 8,
         "tess+cs pool: compute counter must be base + 8");

   /* 11 位全开（0x7ff）：细分控制、细分求值、计算调用依次落槽 8、9、10。 */
   const VkQueryPipelineStatisticFlags all11 = 0x7ff;

   CHECK(panvk_pipeline_stat_slot(all11, tess_bits[0]) == 8,
         "all-11 pool: tess control patches must be slot 8");
   CHECK(panvk_pipeline_stat_slot(all11, tess_bits[1]) == 9,
         "all-11 pool: tess eval invocations must be slot 9");
   CHECK(panvk_pipeline_stat_slot(all11, cs_bit) == 10,
         "all-11 pool: compute invocations must be slot 10");
   CHECK(panvk_pipeline_stat_addr(base, all11, cs_bit) == base + 10 * 8,
         "all-11 pool: compute counter must be base + 80");

   /* 没启用的细分位不写：只有计算调用位的池子里两位的地址都是 0。 */
   CHECK(panvk_pipeline_stat_addr(base, cs_only, tess_bits[0]) == 0,
         "a disabled tess control bit must give no address");
   CHECK(panvk_pipeline_stat_addr(base, cs_only, tess_bits[1]) == 0,
         "a disabled tess eval bit must give no address");

   /* 开发板 stats-fs：顶点调用 + 片元调用两位，槽 0、1，地址差一个报告。 */
   const VkQueryPipelineStatisticFlags vs_fs =
      VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
      VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;

   CHECK(panvk_pipeline_stat_slot(vs_fs, VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT) ==
            1,
         "vs+fs pool: fragment invocations must be slot 1");
   CHECK(panvk_pipeline_stat_addr(base, vs_fs, VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT) ==
            base + 8,
         "vs+fs pool: fragment counter must be base + 8");
}

/* 一次派发发不发计数、发不发计算作业，两件事各自判定。
 * 开发板 vkgeom 的 stats_cs 主体为空，按 v10 编出 0 字节（panvk_nir_lower_poly_test
 * 的 test_empty_compute_shader），没有 SPD；stats-cs 的池子只有计算调用位，
 * stats-bits 逐位单开九轮加九位全开一轮，两组的计算调用都读到 0
 *。 */
static void
test_dispatch_plan(void)
{
   const uint64_t base = 0x30000000ull;
   const VkQueryPipelineStatisticFlagBits cs_bit =
      VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
   const VkQueryPipelineStatisticFlags all9 = 0xff | cs_bit;
   struct panvk_dispatch_plan p;

   /* 开发板 stats-cs：空着色器、只有计算调用位。不派发，但要计数，地址是基址。 */
   p = panvk_dispatch_plan_get(base, cs_bit, false);
   CHECK(p.cs_invocations_addr == base,
         "stats-cs, empty shader: count address 0x%" PRIx64 ", want the base",
         p.cs_invocations_addr);
   CHECK(!p.run_job, "stats-cs, empty shader: the job must be skipped");

   /* 开发板 stats-bits 九位全开：空着色器，计数在槽 8。 */
   p = panvk_dispatch_plan_get(base, all9, false);
   CHECK(p.cs_invocations_addr == base + 8 * 8,
         "stats-bits all, empty shader: count address 0x%" PRIx64
         ", want base + 64",
         p.cs_invocations_addr);
   CHECK(!p.run_job, "stats-bits all, empty shader: the job must be skipped");

   /* stats-bits 逐位单开：只有计算调用位那一轮计数，其余八轮不计。 */
   for (unsigned b = 0; b < 11; b++) {
      const VkQueryPipelineStatisticFlags one = 1u << b;

      p = panvk_dispatch_plan_get(base, one, false);
      CHECK(p.cs_invocations_addr == (one == cs_bit ? base : 0),
            "single-bit pool 0x%x: count address 0x%" PRIx64, one,
            p.cs_invocations_addr);
   }

   /* 有代码的着色器：派发仍然，计数与空着色器相同。 */
   p = panvk_dispatch_plan_get(base, cs_bit, true);
   CHECK(p.cs_invocations_addr == base && p.run_job,
         "stats-cs, shader with code: want count at base and the job");

   /* 没有活动查询（End 把基址与启用位都清 0）：不计数，派发只看着色器。 */
   p = panvk_dispatch_plan_get(0, 0, false);
   CHECK(p.cs_invocations_addr == 0 && !p.run_job,
         "no query, empty shader: nothing to emit");
   p = panvk_dispatch_plan_get(0, 0, true);
   CHECK(p.cs_invocations_addr == 0 && p.run_job,
         "no query, shader with code: the job only");
}

/* 按绘制代码的写法把函数地址写进寄存器对、再 CALL，返回 MOVE48 的立即数。
 * 立即数就是 CALL 跳去的地址（寄存器对的高半由 MOVE48 清零或填上）。 */
static uint64_t
emit_fn_call_imm(uint64_t fn_addr, uint32_t fn_len, unsigned *call_addr_reg)
{
   uint64_t instrs[16] = {0};
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer root = {
      .cpu = instrs,
      /* 开发板建队列时三条初始化流共用的地址，这里只作缓冲的 GPU 地址 */
      .gpu = 0x1fffe4000ull,
      .capacity = ARRAY_SIZE(instrs),
   };

   cs_builder_init(&b, &conf, root);
   cs_move64_to(&b, cs_reg64(&b, 2), fn_addr);
   cs_move32_to(&b, cs_reg32(&b, 1), fn_len);
   cs_call(&b, cs_reg64(&b, 2), cs_reg32(&b, 1));
   const bool valid = cs_is_valid(&b);
   cs_builder_fini(&b);
   CHECK(valid, "fn call 0x%" PRIx64 ": the CS builder rejected the stream",
         fn_addr);

   pan_cast_and_unpack(&instrs[0], CS_MOVE48, mov);
   CHECK(mov.opcode == MALI_CS_OPCODE_MOVE48 && mov.destination == 2,
         "fn call 0x%" PRIx64 ": instr 0 is opcode %u to r%u, want MOVE48 to r2",
         fn_addr, (unsigned)mov.opcode, (unsigned)mov.destination);

   pan_cast_and_unpack(&instrs[2], CS_CALL, call);
   CHECK(call.opcode == MALI_CS_OPCODE_CALL,
         "fn call 0x%" PRIx64 ": instr 2 is opcode %u, want CALL", fn_addr,
         (unsigned)call.opcode);
   *call_addr_reg = call.address;

   return mov.immediate;
}

/* 命令流函数表的地址在 4 GiB 以上时高 32 位保留。
 *
 * 开发板 Blender：设备的 GPU 地址堆是 [0x102000000, 0x200000000)。翻转 FBD provoking vertex 位的
  * 函数表（16 个函数，每个最多 512 字节，共 2 页）映射在 0x1ffff4000。函数地址存进
 * uint32_t，片元子队列 CALL 到 0xffff4000，取指页错误，命令流报 info
 * 0xffff4040。
 */
static void
test_cs_fn_addr(void)
{
   const uint64_t board_table = 0x1ffff4000ull;
   const uint32_t max_fn_size = 512;  /* PROVOKING_VERTEX_FN_MAX_SIZE */
   const uint32_t fn_count = 16;      /* 有无深度模板扩展 × 1～8 个渲染目标 */

   /* 函数按 64 字节补齐（cs_function_end），函数体超过 8 条指令，实际步长至少
    * 128 字节；这里把 64～512 的几档都测一遍。 */
   static const uint32_t strides[] = {64, 128, 192, 256, 512};

   for (unsigned s = 0; s < ARRAY_SIZE(strides); s++) {
      for (uint32_t idx = 0; idx < fn_count; idx++) {
         const uint64_t want = board_table + (uint64_t)idx * strides[s];
         const uint64_t got = panvk_cs_fn_addr(board_table, idx, strides[s]);

         CHECK(got == want,
               "board table, fn %u stride %u: 0x%" PRIx64 ", want 0x%" PRIx64,
               idx, strides[s], got, want);
         CHECK((got >> 32) == 1,
               "board table, fn %u stride %u: high 32 bits 0x%" PRIx64
               ", want 1",
               idx, strides[s], got >> 32);
      }
   }

   /* 最后一个函数按最大长度也不出这 2 页：表尾正好是 0x1ffff6000。 */
   CHECK(panvk_cs_fn_addr(board_table, fn_count - 1, max_fn_size) +
               max_fn_size ==
            board_table + 2 * 4096,
         "board table: the last function must end at 0x1ffff6000");

   /* 开发板的取值按原样过一遍命令流：MOVE48 的立即数是完整地址，CALL 用同一对
    * 寄存器。截成 32 位后立即数是 0xffff4000，正是页错误的那一页。 */
   unsigned call_reg = 0;
   uint64_t imm = emit_fn_call_imm(panvk_cs_fn_addr(board_table, 0, 128), 128,
                                   &call_reg);
   CHECK(imm == board_table,
         "board table, CS: MOVE48 immediate 0x%" PRIx64 ", want 0x1ffff4000",
         imm);
   CHECK(call_reg == 2, "board table, CS: CALL reads r%u, want r2", call_reg);

   imm = emit_fn_call_imm((uint32_t)panvk_cs_fn_addr(board_table, 0, 128), 128,
                          &call_reg);
   CHECK(imm == 0xffff4000ull,
         "board table truncated to 32 bits, CS: MOVE48 immediate 0x%" PRIx64
         ", want the board fault page 0xffff4000",
         imm);

   /* 上游 Linux 的堆在 4 GiB 以下：结果与 32 位算法相同，高 32 位为 0。 */
   const uint64_t low_table = 0xffff4000ull;
   CHECK(panvk_cs_fn_addr(low_table, 3, 128) == 0xffff4180ull,
         "table below 4 GiB: fn 3 stride 128 must be 0xffff4180");

   /* 设想值：第 8 个窗口（最后一个）顶部，高 32 位是 8；跨 4 GiB 边界时进位到
    * 高 32 位。函数表在一块分配里，堆按整窗切，实际不会跨边界。 */
   CHECK(panvk_cs_fn_addr(0x8ffff4000ull, 15, 512) == 0x8ffff5e00ull,
         "window 8 top: fn 15 stride 512 must be 0x8ffff5e00");
   CHECK(panvk_cs_fn_addr(0x1fffffe00ull, 1, 512) == 0x200000000ull,
         "carry across 4 GiB: 0x1fffffe00 + 512 must be 0x200000000");
}

/* 这次绘制能不能按"没有顶点着色器"整个跳过。真实输入两组，都是离线按驱动次序编出
 * 的字节数：
 *
 * - CTS geometry.layered 的空顶点着色器：硬件变体 0 字节、软件变体 256 字节
 *   （panvk_godot_spv 的 test_cts_layered_empty_vs）。开发板这组 100 条全部画错，就是
 *   绑着应用几何着色器的绘制被这一步跳过了。
 * - CTS dEQP-VK.transform_feedback.fuzz.2_level_array.vec4.vertex 的顶点着色器：
 *   只写流输出、不写位置，硬件变体 0 字节、软件变体 768 字节（panvk_godot_spv 的
 *   test_cts_xfb_only_vs）。开发板实测这条用例读回 64 字节全 0，日志里没有任何
 *   panvk 行：绘制在绑直通几何着色器之前被这一步跳过了。
 * - CTS dEQP-VK.pipeline.no_queues.pipeline_cache.tessctrl：外壳着色器
 *   （vertices = 32）向存储缓冲写 1.0，域着色器是空的 main，硬件变体是空二进制。
 *   开发板实测这条用例 Fail，日志一行 "draw on command buffer ... skipped: the
 *   hardware variant of the tessellation evaluation shader has no binary (it
 *   writes no position) ...; vertices 128, instances 1"：外壳着色器一次都没有执行。
 *   有细分时不论硬件变体有没有二进制都不跳过。 */
static void
test_draw_skip_without_vs(void)
{
   static const struct {
      bool vs_hw_has_binary, app_gs_bound, sw_xfb_capture, tess_bound, skip;
      const char *what;
   } cases[] = {
      /* 空顶点着色器、没有几何着色器、不带流输出：没有图元，跳过 */
      {false, false, false, false, true, "empty VS without GS"},
      /* 空顶点着色器、应用几何着色器（geometry.layered 的形状）：仍然画 */
      {false, true, false, false, false, "empty VS with an application GS"},
      /* 只写流输出的顶点着色器（fuzz.*.vertex 的形状）：走直通几何着色器捕获 */
      {false, false, true, false, false, "transform feedback only VS without GS"},
      {false, true, true, false, false, "transform feedback only VS with an application GS"},
      /* 普通顶点着色器：不论有没有几何着色器、带不带流输出都画 */
      {true, false, false, false, false, "VS without GS"},
      {true, true, false, false, false, "VS with an application GS"},
      {true, false, true, false, false, "VS with transform feedback"},
      {true, true, true, false, false, "VS with transform feedback and an application GS"},
      /* 开发板实测（no_queues.pipeline_cache.tessctrl）：空域着色器的硬件变体、
       * 没有几何着色器、不带流输出，外壳着色器写存储缓冲：不跳过 */
      {false, false, false, true, false, "empty TES hardware variant (board: no_queues tessctrl)"},
      /* 空域着色器的硬件变体接应用几何着色器或带流输出：本来就不跳过 */
      {false, true, false, true, false, "empty TES hardware variant with an application GS"},
      {false, false, true, true, false, "transform feedback only TES"},
      /* 普通域着色器：仍然画 */
      {true, false, false, true, false, "TES writing the position"},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      CHECK(panvk_draw_skip_without_vs(cases[i].vs_hw_has_binary,
                                       cases[i].app_gs_bound,
                                       cases[i].sw_xfb_capture,
                                       cases[i].tess_bound) ==
               cases[i].skip,
            "draw skip: %s must %s", cases[i].what,
            cases[i].skip ? "skip the draw" : "keep the draw");
   }
}

/* 走几何链的绘制，rast 段发不发。流输出是 rast 段写的：带流输出的几何着色器不写
 * 位置时也要发，不发就一个字节都不捕获。
 *
 * 真实输入：开发板实测 dEQP-VK.transform_feedback.fuzz.2_level_array.vec4.vertex
 * 读回 64 字节全 0。这条用例只有顶点着色器、带流输出、不写 gl_Position，绑的是驱动
 * 内部的直通几何着色器（poly_gs_info::xfb 为真）；同组的 *.geometry 是应用的几何
 * 着色器写同一个输出块、同样不写位置。两种形状都是"不写位置、带流输出"。 */
static void
test_gs_rast_needed(void)
{
   static const struct {
      bool writes_position, gs_captures_xfb, needed;
      const char *what;
   } cases[] = {
      /* 开发板的形状：不写位置、带流输出，rast 段要发 */
      {false, true, true, "no position with transform feedback"},
      /* 不写位置、只有副作用：没有图元也没有捕获，不发 */
      {false, false, false, "no position without transform feedback"},
      /* 写位置：仍然发 */
      {true, false, true, "position without transform feedback"},
      {true, true, true, "position with transform feedback"},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      CHECK(panvk_gs_rast_needed(cases[i].writes_position,
                                 cases[i].gs_captures_xfb) == cases[i].needed,
            "gs rast: %s must %s the rast segment", cases[i].what,
            cases[i].needed ? "emit" : "skip");
   }
}

/* 图元生成查询这次绘制的计数来源。期望值按规范独立写出：最后一个光栅化前阶段
 * 产生的图元，按流；驱动内部的直通与多边形模式几何着色器不算一个阶段。
 *
 * 换算一并核对：CTS 每次绘制 32 个图元，顶点数由各拓扑的 getNumVertices 给出；
 * 输入拓扑一路按顶点数与拓扑换算，细分一路按细分器生成的索引数换算（用例的外壳
 * 着色器把细分级别都设为 1、域是三角形，每个 3 控制点的补丁出 1 个三角形）。 */
static void
test_prims_generated_source(void)
{
   enum {
      NONE = PANVK_PRIMS_GENERATED_NONE,
      INPUT = PANVK_PRIMS_GENERATED_INPUT_TOPOLOGY,
      TESS = PANVK_PRIMS_GENERATED_TESS_OUT_DRAWS,
      GS = PANVK_PRIMS_GENERATED_GS_COUNTER,
   };
   static const struct {
      uint32_t active_streams;
      bool has_tess, app_gs;
      int source;
      const char *what;
   } cases[] = {
      /* 没开查询：哪种阶段组合都不计数 */
      {0x0, false, false, NONE, "no query, VS only"},
      {0x0, true, false, NONE, "no query, tessellation"},
      {0x0, false, true, NONE, "no query, application GS"},
      /* CTS *.vert.*：只有顶点着色器。带流输出或邻接拓扑时绑的是内部直通几何
       * 着色器，多边形模式 LINE/POINT 时绑的是内部多边形模式几何着色器，都按
       * 没有几何着色器算 */
      {0x1, false, false, INPUT, "stream 0, VS only or internal GS"},
      /* CTS *.tese.*：只有细分；域着色器带流输出时同样绑内部直通几何着色器 */
      {0x1, true, false, TESS, "stream 0, tessellation"},
      /* CTS *.geom.*.pgq_default、pgq_0、pgq_1：应用的几何着色器按流计数 */
      {0x1, false, true, GS, "stream 0, application GS"},
      {0x2, false, true, GS, "stream 1, application GS"},
      {0x1, true, true, GS, "stream 0, tessellation and application GS"},
      {0x8, true, true, GS, "stream 3, tessellation and application GS"},
      /* 非 0 流上的查询、没有应用的几何着色器：这次绘制不产生该流的图元 */
      {0x2, false, false, NONE, "stream 1, VS only"},
      {0x2, true, false, NONE, "stream 1, tessellation"},
      /* 两个流上都开着查询 */
      {0x3, false, false, INPUT, "streams 0 and 1, VS only"},
      {0x3, false, true, GS, "streams 0 and 1, application GS"},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const int got = panvk_prims_generated_source(
         cases[i].active_streams, cases[i].has_tess, cases[i].app_gs);

      CHECK(got == cases[i].source,
            "prims generated source: %s: got %d want %d", cases[i].what, got,
            cases[i].source);
   }

   /* CTS 的拓扑表：32 个图元对应的顶点数（topologyData 的 getNumVertices）。 */
   static const struct {
      enum mesa_prim prim;
      uint32_t vertices;
      const char *name;
   } topologies[] = {
      {MESA_PRIM_POINTS, 32, "point_list"},
      {MESA_PRIM_LINES, 64, "line_list"},
      {MESA_PRIM_LINE_STRIP, 33, "line_strip"},
      {MESA_PRIM_TRIANGLES, 96, "triangle_list"},
      {MESA_PRIM_TRIANGLE_STRIP, 34, "triangle_strip"},
      {MESA_PRIM_TRIANGLE_FAN, 34, "triangle_fan"},
      {MESA_PRIM_LINES_ADJACENCY, 128, "line_list_with_adjacency"},
      {MESA_PRIM_LINE_STRIP_ADJACENCY, 35, "line_strip_with_adjacency"},
      {MESA_PRIM_TRIANGLES_ADJACENCY, 192, "triangle_list_with_adjacency"},
      {MESA_PRIM_TRIANGLE_STRIP_ADJACENCY, 68,
       "triangle_strip_with_adjacency"},
   };

   for (unsigned i = 0; i < sizeof(topologies) / sizeof(topologies[0]); i++) {
      const uint32_t prims = u_decomposed_prims_for_vertices(
         topologies[i].prim, topologies[i].vertices);

      CHECK(prims == 32,
            "prims generated: %s with %u vertices counts %u, want 32",
            topologies[i].name, topologies[i].vertices, prims);
   }

   /* patch_list：96 个顶点、3 个控制点一个补丁，细分器出 32 个三角形即 96 个
    * 索引；输出绘制参数的头两个字是 {96, 1}。 */
   CHECK(u_decomposed_prims_for_vertices(MESA_PRIM_TRIANGLES, 96) * 1 == 32,
         "prims generated: tessellator output of 96 indices must count 32");
}

/* 几何链的 count、前缀和与 pre-GS 三段发不发。生成的图元数是 pre-GS 累加的：
 * 图元生成查询从 poly 的计数器取数时，几何着色器不带流输出、也没开统计，这三段
 * 也要发，不发计数就是 0。
 *
 * CTS *.geom.no_rast.*.pgq_0 的形状：应用的几何着色器不带流输出，没有统计查询。 */
static void
test_gs_count_needed(void)
{
   static const struct {
      bool xfb, gs_stats, clip_stats;
      enum panvk_prims_generated_source source;
      bool needed;
      const char *what;
   } cases[] = {
      {false, false, false, PANVK_PRIMS_GENERATED_GS_COUNTER, true,
       "query counted by the GS counter, nothing else"},
      /* 内部几何着色器下查询走别的来源，这三段不为它发 */
      {false, false, false, PANVK_PRIMS_GENERATED_INPUT_TOPOLOGY, false,
       "query counted from the input topology"},
      {false, false, false, PANVK_PRIMS_GENERATED_TESS_OUT_DRAWS, false,
       "query counted from the tessellator output"},
      {false, false, false, PANVK_PRIMS_GENERATED_NONE, false, "nothing"},
      /* 原有三项照旧 */
      {true, false, false, PANVK_PRIMS_GENERATED_NONE, true,
       "transform feedback"},
      {false, true, false, PANVK_PRIMS_GENERATED_NONE, true,
       "geometry statistics"},
      {false, false, true, PANVK_PRIMS_GENERATED_NONE, true,
       "clipping statistics"},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      CHECK(panvk_gs_count_needed(cases[i].xfb, cases[i].gs_stats,
                                  cases[i].clip_stats,
                                  cases[i].source) == cases[i].needed,
            "gs count segments: %s must %s", cases[i].what,
            cases[i].needed ? "be launched" : "be skipped");
   }
}

/* 主机内存里的一份流输出查询结果与一份图元生成查询结果，外加一个计数槽与汇点。
 * 地址就用主机指针。 */
struct prims_query_mem {
   uint64_t xfb[2]; /* 报告 0：写入的图元数；报告 1：需要的图元数 */
   uint64_t pg;
   uint32_t slot[2]; /* {图元数, 1} */
   uint32_t sink;
};

static uint64_t
host_addr(void *p)
{
   return (uint64_t)(uintptr_t)p;
}

/* pre-GS 对一个流的"生成的图元数"做的事：往计数器指的地址上加 32 位。 */
static void
host_pre_gs_add(uint64_t counter, uint32_t prims)
{
   *(uint32_t *)(uintptr_t)counter += prims;
}

/* 派发链末尾对计数槽做的事，步骤与 csf/panvk_vX_cmd_gs.c 的
 * gs_prims_slots_fanout 相同：计数内核按点图元把 {数量, 实例数} 加到每份报告的
 * 低 32 位上，再把槽的数量清零。 */
static void
host_slot_fanout(const struct panvk_gs_prims_counter_plan *plan)
{
   uint32_t *slot = (uint32_t *)(uintptr_t)plan->counter;

   for (unsigned i = 0; i < plan->fanout_count; i++) {
      *(uint32_t *)(uintptr_t)plan->fanout[i] +=
         u_decomposed_prims_for_vertices(MESA_PRIM_POINTS, slot[0]) * slot[1];
   }

   if (plan->fanout_count)
      slot[0] = 0;
}

/* 一个流上 poly 的计数器接到哪里，以及按这个接法走完几次绘制之后两份报告的值。 */
static void
test_prims_counter_plan(void)
{
   struct prims_query_mem m;
   struct panvk_gs_prims_counter_plan plan;

   /* 两种查询都没开：汇点。 */
   memset(&m, 0, sizeof(m));
   plan = panvk_gs_prims_counter_plan(host_addr(&m.sink), 0, 0,
                                      host_addr(m.slot));
   CHECK(plan.counter == host_addr(&m.sink) && plan.fanout_count == 0,
         "counter plan: no query must use the sink");

   /* 只开流输出查询：直接指向"需要的图元数"报告，不经槽（与只有流输出查询时
    * 与只有流输出查询时的接法相同）。 */
   plan = panvk_gs_prims_counter_plan(host_addr(&m.sink), host_addr(&m.xfb[1]),
                                      0, host_addr(m.slot));
   CHECK(plan.counter == host_addr(&m.xfb[1]) && plan.fanout_count == 0,
         "counter plan: transform feedback query alone must point at its "
         "report");

   /* 只开图元生成查询：直接指向它的报告。 */
   plan = panvk_gs_prims_counter_plan(host_addr(&m.sink), 0, host_addr(&m.pg),
                                      host_addr(m.slot));
   CHECK(plan.counter == host_addr(&m.pg) && plan.fanout_count == 0,
         "counter plan: primitives generated query alone must point at its "
         "report");

   /* CTS *.geom.*.pgq_default_xfb_default.two_draws：应用的几何着色器，两种查询
    * 开在同一个流上，查询期间两次绘制，每次 32 个图元。期望两份报告都是 64。
    * 流输出缓冲只放得下 29 个：第一次写 29 个，第二次写 0 个。 */
   memset(&m, 0, sizeof(m));
   m.slot[1] = 1;
   plan = panvk_gs_prims_counter_plan(host_addr(&m.sink), host_addr(&m.xfb[1]),
                                      host_addr(&m.pg), host_addr(m.slot));
   CHECK(plan.counter == host_addr(m.slot) && plan.fanout_count == 2,
         "counter plan: both queries on one stream must go through the slot "
         "(fanout %u)",
         plan.fanout_count);

   static const uint32_t written[2] = {29, 0};

   for (unsigned d = 0; d < 2; d++) {
      host_pre_gs_add(plan.counter, 32);
      host_pre_gs_add(host_addr(&m.xfb[0]), written[d]);
      host_slot_fanout(&plan);
   }

   CHECK(m.pg == 64,
         "both queries, two draws: primitives generated %" PRIu64 ", want 64",
         m.pg);
   CHECK(m.xfb[1] == 64,
         "both queries, two draws: transform feedback needed %" PRIu64
         ", want 64",
         m.xfb[1]);
   CHECK(m.xfb[0] == 29,
         "both queries, two draws: transform feedback written %" PRIu64
         ", want 29",
         m.xfb[0]);
   CHECK(m.slot[0] == 0 && m.slot[1] == 1,
         "both queries: the slot must be back to {0, 1}, got {%u, %u}",
         m.slot[0], m.slot[1]);

   /* CTS concurrent.two_xfbq_inside_pgq：图元生成查询在 0 号流，流输出查询在 1
    * 号流，五次绘制；第 2 次与第 4 次各包在一条流输出查询里。两个流各有自己的
    * 计数器，不经槽。期望图元生成 160，两条流输出查询需要的图元数各 32。 */
   struct prims_query_mem q[2];
   uint64_t pg = 0;
   uint32_t sink = 0;

   memset(q, 0, sizeof(q));

   for (unsigned d = 0; d < 5; d++) {
      const int xfb_query = d == 1 ? 0 : d == 3 ? 1 : -1;
      const struct panvk_gs_prims_counter_plan s0 =
         panvk_gs_prims_counter_plan(host_addr(&sink), 0, host_addr(&pg),
                                     host_addr(q[0].slot));
      const struct panvk_gs_prims_counter_plan s1 =
         panvk_gs_prims_counter_plan(
            host_addr(&sink),
            xfb_query >= 0 ? host_addr(&q[xfb_query].xfb[1]) : 0, 0,
            host_addr(q[1].slot));

      CHECK(s0.fanout_count == 0 && s1.fanout_count == 0,
            "queries on different streams must not use the slot (draw %u)", d);

      /* 用例的几何着色器在两个流上各发 32 个图元。 */
      host_pre_gs_add(s0.counter, 32);
      host_pre_gs_add(s1.counter, 32);
      host_slot_fanout(&s0);
      host_slot_fanout(&s1);
   }

   CHECK(pg == 160,
         "two_xfbq_inside_pgq: primitives generated %" PRIu64 ", want 160", pg);
   CHECK(q[0].xfb[1] == 32 && q[1].xfb[1] == 32,
         "two_xfbq_inside_pgq: transform feedback needed %" PRIu64 " and %"
         PRIu64 ", want 32 and 32",
         q[0].xfb[1], q[1].xfb[1]);
}

/* 逐实例属性的编码与元素号。硬件按编码取：Frequency 选顶点号或实例号操作数，
 * 除数 0 不看号，不除取号本身，2 的幂除数取号 >> divisor_r；"第一个实例号 × 步长"
 * 由驱动加进描述符偏移。这里按这个取法算出元素号，与规范的式子
 * （panvk_instance_attrib_element）逐个实例比，两条路各一遍：
 *   - 硬件顶点阶段：按实例号取，顶点号操作数是硬件给的顶点号，取什么值都不影响；
 *   - 软件顶点着色器：按顶点号取，顶点号操作数经 panvk_sw_vs_attrib_vertex_operand
 *     换成实例号（掩码里这个属性的位为 1）；逐顶点属性的位为 0，操作数不换。
 *
 * 真实输入：vkgeom gs-inst-attr 的顶点输入（0 号绑定按实例前进、步长 20、不带除数
 * 扩展即除数 1；0 号属性 R32G32_SFLOAT 偏移 0、1 号属性 R32G32B32_SFLOAT 偏移 8，
 * 掩码 0x3），绘制 1 个顶点、2 个实例、firstInstance 0：开发板实测第 2 个实例取不到
 * 自己那一项（硬件顶点阶段的编码给软件顶点着色器用时）。CTS
 * dEQP-VK.geometry.instanced 同样除数 1、firstInstance 0、实例数 2、4、8
 * （vktGeometryInstancedRenderingTests.cpp 的 makeGraphicsPipeline 与 draw）。另输入
 * VK_EXT_vertex_attribute_divisor 允许的 0、2 的幂与非 2 的幂。 */
static void
test_instance_attrib(void)
{
   static const struct {
      uint32_t divisor;
      enum panvk_instance_attrib_kind hw_kind;
      enum panvk_instance_attrib_kind sw_kind;
      uint32_t divisor_r;
   } cases[] = {
      {0, PANVK_INSTANCE_ATTRIB_SHARED, PANVK_INSTANCE_ATTRIB_SHARED, 0},
      /* 除数 1：硬件顶点阶段与 gallium 同写 2 的幂除数、移位 0；软件顶点着色器写
       * 1D，与逐顶点属性同一种取法 */
      {1, PANVK_INSTANCE_ATTRIB_POT, PANVK_INSTANCE_ATTRIB_EACH, 0},
      {2, PANVK_INSTANCE_ATTRIB_POT, PANVK_INSTANCE_ATTRIB_POT, 1},
      {3, PANVK_INSTANCE_ATTRIB_NPOT, PANVK_INSTANCE_ATTRIB_NPOT, 0},
      {4, PANVK_INSTANCE_ATTRIB_POT, PANVK_INSTANCE_ATTRIB_POT, 2},
      {5, PANVK_INSTANCE_ATTRIB_NPOT, PANVK_INSTANCE_ATTRIB_NPOT, 0},
      {7, PANVK_INSTANCE_ATTRIB_NPOT, PANVK_INSTANCE_ATTRIB_NPOT, 0},
      {8, PANVK_INSTANCE_ATTRIB_POT, PANVK_INSTANCE_ATTRIB_POT, 3},
      {256, PANVK_INSTANCE_ATTRIB_POT, PANVK_INSTANCE_ATTRIB_POT, 8},
      {0x80000000u, PANVK_INSTANCE_ATTRIB_POT, PANVK_INSTANCE_ATTRIB_POT, 31},
   };
   static const uint32_t first_instances[] = {0, 1, 5};
   /* 硬件顶点阶段的顶点号操作数：按实例号取时不该影响元素号，取两个不同的值 */
   static const uint32_t hw_vertices[] = {0, 7};
   /* 软件顶点着色器里逐实例属性在掩码里的位：属性 1（vkgeom 的颜色） */
   const unsigned attrib = 1;
   const uint32_t mask = 0x3;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct panvk_instance_attrib hw =
         panvk_instance_attrib_get(cases[i].divisor, false);
      const struct panvk_instance_attrib sw =
         panvk_instance_attrib_get(cases[i].divisor, true);

      CHECK(hw.kind == cases[i].hw_kind && !hw.by_vertex_id,
            "divisor %u, hardware stage: kind %d by %s id, want kind %d by "
            "instance id",
            cases[i].divisor, (int)hw.kind,
            hw.by_vertex_id ? "vertex" : "instance", (int)cases[i].hw_kind);
      CHECK(sw.kind == cases[i].sw_kind && sw.by_vertex_id,
            "divisor %u, software VS: kind %d by %s id, want kind %d by "
            "vertex id",
            cases[i].divisor, (int)sw.kind,
            sw.by_vertex_id ? "vertex" : "instance", (int)cases[i].sw_kind);
      if (hw.kind == PANVK_INSTANCE_ATTRIB_POT) {
         CHECK(hw.divisor_r == cases[i].divisor_r && sw.divisor_r == hw.divisor_r,
               "divisor %u: divisor_r %u / %u, want %u", cases[i].divisor,
               hw.divisor_r, sw.divisor_r, cases[i].divisor_r);
      }
      if (hw.kind == PANVK_INSTANCE_ATTRIB_NPOT)
         continue;

      for (unsigned f = 0; f < ARRAY_SIZE(first_instances); f++) {
         for (uint32_t inst = 0; inst < 64; inst++) {
            const uint64_t want = panvk_instance_attrib_element(
               cases[i].divisor, first_instances[f], inst);

            for (unsigned v = 0; v < ARRAY_SIZE(hw_vertices); v++) {
               const uint64_t got = first_instances[f] +
                  panvk_instance_attrib_fetch(&hw, hw_vertices[v], inst);

               CHECK(got == want,
                     "divisor %u, firstInstance %u, instance %u, hardware "
                     "stage (vertex id %u): element %" PRIu64
                     ", want %" PRIu64,
                     cases[i].divisor, first_instances[f], inst,
                     hw_vertices[v], got, want);
            }

            /* 软件顶点着色器的顶点号是索引值加起始顶点，这里取 0（1 个顶点的点
             * 列表）与 3：都要被换成实例号 */
            for (uint32_t vertex = 0; vertex < 4; vertex += 3) {
               const uint32_t op = panvk_sw_vs_attrib_vertex_operand(
                  mask, attrib, vertex, inst);
               const uint64_t got =
                  first_instances[f] + panvk_instance_attrib_fetch(&sw, op, inst);

               CHECK(got == want,
                     "divisor %u, firstInstance %u, instance %u, software VS "
                     "(vertex %u, operand %u): element %" PRIu64
                     ", want %" PRIu64,
                     cases[i].divisor, first_instances[f], inst, vertex, op,
                     got, want);
            }
         }
      }
   }

   /* 逐顶点属性在掩码里的位为 0：软件顶点着色器的操作数保持顶点号。vkgeom
    * gs-inst-points 的顶点输入（按顶点前进）掩码是 0。 */
   for (uint32_t vertex = 0; vertex < 8; vertex++) {
      CHECK(panvk_sw_vs_attrib_vertex_operand(0x0, 0, vertex, 5) == vertex,
            "per-vertex attribute 0, vertex %u: operand must stay the vertex",
            vertex);
      CHECK(panvk_sw_vs_attrib_vertex_operand(0x2, 0, vertex, 5) == vertex,
            "mask 0x2, attribute 0, vertex %u: operand must stay the vertex",
            vertex);
   }

   /* CTS geometry.instanced 与 vkgeom gs-inst-attr 的形状（除数 1、1 个顶点、
    * firstInstance 0）：软件顶点着色器里第 i 个实例的两个属性都取第 i 项。 */
   static const uint32_t instance_counts[] = {2, 4, 8};
   const struct panvk_instance_attrib sw1 = panvk_instance_attrib_get(1, true);

   for (unsigned c = 0; c < ARRAY_SIZE(instance_counts); c++) {
      for (uint32_t inst = 0; inst < instance_counts[c]; inst++) {
         for (unsigned a = 0; a < 2; a++) {
            const uint32_t op =
               panvk_sw_vs_attrib_vertex_operand(mask, a, 0, inst);

            CHECK(panvk_instance_attrib_element(1, 0, inst) == inst &&
                     panvk_instance_attrib_fetch(&sw1, op, inst) == inst,
                  "%u instances: attribute %u of instance %u must fetch "
                  "element %u",
                  instance_counts[c], a, inst, inst);
         }
      }
   }
}

/* 顶点/分块子队列的阶段掩码。屏障按各子队列的阶段掩码换算源阶段与目的阶段，
 * 阶段位不在任何掩码里时换算出 0 条子队列，屏障什么都不等。
 *
 * 真实输入：CTS synchronization 的图像读操作在几何着色器把图像拷进中间图像之后，
 * 记一条源阶段为几何着色器（0x40）、目的阶段为传输（0x1000）的图像屏障，再用
 * vkCmdCopyImageToBuffer 把中间图像拷进主机缓冲；写操作在着色器之前记一条源阶段
 * 为传输、目的阶段为几何着色器的屏障（vktSynchronizationOperation.cpp 的
 * ImageImplementation::recordCommands）。拷贝在计算子队列上执行。开发板实测：
 * 读阶段是几何着色器、图像为 64×64×8 r32_sfloat 的用例（timeline 两组各 8 条、
 * 栅栏 1 条）都是 "Memory contents don't match"，读阶段是顶点着色器的同名用例
 * 通过。
 *
 * 另按 SDK 头文件把各基本阶段位逐个输入：几何、细分两段、顶点与输入装配、间接
 * 参数、变换反馈属于这条子队列；片段、计算与传输几类不属于，放进来会让这条子队列
 * 多等。NONE、TOP_OF_PIPE、BOTTOM_OF_PIPE 与 ALL_* 由运行时的
 * vk_expand_src_stage_flags2 / vk_expand_dst_stage_flags2 先展开，不在掩码里。
 *
 * 网格与任务两个阶段位也逐个输入：主段是计算作业、光栅段是 IDVS，两段都在这条
 * 子队列上执行，写成源阶段的屏障要让计算子队列上的拷贝等到它们。
 */
static void
test_vertex_tiler_stages(void)
{
   const VkPipelineStageFlags2 vt = panvk_vertex_tiler_stages();

   static const struct {
      VkPipelineStageFlags2 stage;
      bool on_vt;
      const char *what;
   } cases[] = {
      /* CTS 图像读操作的那条屏障：源阶段是几何着色器 */
      {VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT, true, "GEOMETRY_SHADER"},
      {VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT, true, "MESH_SHADER"},
      {VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT, true, "TASK_SHADER"},
      {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, true, "VERTEX_SHADER"},
      {VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT, true,
       "TESSELLATION_CONTROL_SHADER"},
      {VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT, true,
       "TESSELLATION_EVALUATION_SHADER"},
      {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, true, "DRAW_INDIRECT"},
      {VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, true, "INDEX_INPUT"},
      {VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, true,
       "VERTEX_ATTRIBUTE_INPUT"},
      {VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT, true,
       "TRANSFORM_FEEDBACK"},
      /* 其它子队列的阶段 */
      {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, false, "FRAGMENT_SHADER"},
      {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, false,
       "EARLY_FRAGMENT_TESTS"},
      {VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, false,
       "LATE_FRAGMENT_TESTS"},
      {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, false,
       "COLOR_ATTACHMENT_OUTPUT"},
      {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, false, "COMPUTE_SHADER"},
      /* CTS 那条屏障的目的阶段 */
      {VK_PIPELINE_STAGE_2_TRANSFER_BIT, false, "TRANSFER"},
      {VK_PIPELINE_STAGE_2_COPY_BIT, false, "COPY"},
      {VK_PIPELINE_STAGE_2_BLIT_BIT, false, "BLIT"},
      {VK_PIPELINE_STAGE_2_RESOLVE_BIT, false, "RESOLVE"},
      {VK_PIPELINE_STAGE_2_CLEAR_BIT, false, "CLEAR"},
      {VK_PIPELINE_STAGE_2_HOST_BIT, false, "HOST"},
      /* 由运行时先展开的取值 */
      {VK_PIPELINE_STAGE_2_NONE, false, "NONE"},
      {VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, false, "TOP_OF_PIPE"},
      {VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, false, "BOTTOM_OF_PIPE"},
      {VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, false, "ALL_GRAPHICS"},
      {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, false, "ALL_COMMANDS"},
      {VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT, false,
       "PRE_RASTERIZATION_SHADERS"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const bool got = (vt & cases[i].stage) != 0;

      CHECK(got == cases[i].on_vt,
            "vertex/tiler stages: %s (0x%" PRIx64 ") must %s",
            cases[i].what, (uint64_t)cases[i].stage,
            cases[i].on_vt ? "map to the vertex/tiler subqueue"
                           : "not map to the vertex/tiler subqueue");
   }

   /* PRE_RASTERIZATION_SHADERS 展开后的几个着色器阶段里，本驱动能执行的
    * （顶点、细分两段、几何、任务、网格）都要在掩码里，屏障写成这个合成位时才等
    * 得到。任务段本阶段不实现：绑非空时绑定处写原因丢弃，网格段的两段都在掩码里。
    */
   const VkPipelineStageFlags2 pre_rast_supported =
      VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
      VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT |
      VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT |
      VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT |
      VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT |
      VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
   CHECK((vt & pre_rast_supported) == pre_rast_supported,
         "vertex/tiler stages: 0x%" PRIx64
         " must contain every pre-rasterization shader stage 0x%" PRIx64,
         (uint64_t)vt, (uint64_t)pre_rast_supported);
}

/* poly_tess_params 的字段按 4 字节字排，是细分三段的内核与驱动的共用契约。这里
 * 把槽号钉住：偏移变了说明 src/poly 的结构或编译器的补齐规则变了，内核对不上。
 * 主机与设备看到的是同一个头文件，所以主机这一份的偏移就是内核那一份。
 */
static void
test_tess_param_layout(void)
{
   static_assert(sizeof(struct poly_heap) == 4 * 4,
                 "poly_heap must be 4 words");
   /* 末尾的 flip_v 是保留字（细分器内核与降低后的域着色器都不读它），前面的
    * 字段偏移不变，预编译的细分器内核不用重出。 */
   static_assert(sizeof(struct poly_tess_params) == 35 * 4,
                 "poly_tess_params must be 35 words");

   static_assert(offsetof(struct poly_tess_params, heap) == 0,
                 "heap slot");
   static_assert(offsetof(struct poly_tess_params, patch_coord_buffer) == 8,
                 "patch_coord_buffer slot");
   static_assert(offsetof(struct poly_tess_params, coord_allocs) == 16,
                 "coord_allocs slot");
   static_assert(offsetof(struct poly_tess_params, out_draws) == 24,
                 "out_draws slot");
   static_assert(offsetof(struct poly_tess_params, tcs_buffer) == 32,
                 "tcs_buffer slot");
   static_assert(offsetof(struct poly_tess_params, counts) == 40,
                 "counts slot");
   static_assert(offsetof(struct poly_tess_params, index_buffer) == 48,
                 "index_buffer slot");
   static_assert(offsetof(struct poly_tess_params, statistic) == 56,
                 "statistic slot");
   static_assert(offsetof(struct poly_tess_params, tcs_per_vertex_outputs) == 64,
                 "tcs_per_vertex_outputs slot");
   static_assert(offsetof(struct poly_tess_params, tess_level_outer_default) ==
                    72,
                 "tess_level_outer_default slot");
   static_assert(offsetof(struct poly_tess_params, tess_level_inner_default) ==
                    88,
                 "tess_level_inner_default slot");
   static_assert(offsetof(struct poly_tess_params, input_patch_size) == 96,
                 "input_patch_size slot");
   static_assert(offsetof(struct poly_tess_params, output_patch_size) == 100,
                 "output_patch_size slot");
   static_assert(offsetof(struct poly_tess_params, tcs_patch_constants) == 104,
                 "tcs_patch_constants slot");
   static_assert(offsetof(struct poly_tess_params, patches_per_instance) == 108,
                 "patches_per_instance slot");
   static_assert(offsetof(struct poly_tess_params, tcs_stride_el) == 112,
                 "tcs_stride_el slot");
   static_assert(offsetof(struct poly_tess_params, nr_patches) == 116,
                 "nr_patches slot");
   static_assert(offsetof(struct poly_tess_params, partitioning) == 120,
                 "partitioning slot");
   static_assert(offsetof(struct poly_tess_params, points_mode) == 124,
                 "points_mode slot");
   static_assert(offsetof(struct poly_tess_params, isolines) == 128,
                 "isolines slot");
   static_assert(offsetof(struct poly_tess_params, ccw) == 132, "ccw slot");
   static_assert(offsetof(struct poly_tess_params, flip_v) == 136,
                 "flip_v slot");
}

/* 直接绘制的 poly_tess_params 按 hk 的 hk_upload_tess_params 填。这里把 SDK 的
 * 三个域、三种间隔（外加两者的"未指定"零值，外壳着色器那份静态信息就是零值）、
 * 点模式开与关、域原点两种、实例数 1/2/4、补丁控制点数 1/3/4/32、输出补丁顶点数
 * 1/3/4/32 与三种逐顶点输出位图各运行一遍，独立按"每实例补丁数 × 实例数"算尺寸。
 *
 * 开发板还没有细分绘制的日志，按 SDK 头文件把每个枚举的"未指定"取值也输入一遍。
 */
static void
test_tess_direct_params(void)
{
   static const enum tess_primitive_mode modes[] = {
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
      TESS_PRIMITIVE_UNSPECIFIED,
   };
   static const enum gl_tess_spacing spacings[] = {
      TESS_SPACING_EQUAL,
      TESS_SPACING_FRACTIONAL_EVEN,
      TESS_SPACING_FRACTIONAL_ODD,
      TESS_SPACING_UNSPECIFIED,
   };
   static const uint32_t patch_sizes[] = {1, 3, 4, 32};
   static const uint32_t instance_counts[] = {1, 2, 4};
   static const uint32_t per_vertex_masks[] = {0x1, 0x5, 0x81};
   static const uint32_t nr_patch_outputs[] = {0, 1, 2};

   const uint32_t in_patches = 3;
   const uint64_t heap = 0x10000000ull;
   const uint64_t coord_base = 0x20000000ull;
   const uint64_t statistic = 0x30000008ull;

   for (unsigned m = 0; m < ARRAY_SIZE(modes); m++) {
      for (unsigned s = 0; s < ARRAY_SIZE(spacings); s++) {
         for (unsigned p = 0; p < 2; p++) {
            for (unsigned o = 0; o < 2; o++) {
               const bool points = p != 0;
               const bool lower_left = o != 0;

               for (unsigned i = 0; i < ARRAY_SIZE(instance_counts); i++) {
                  for (unsigned ip = 0; ip < ARRAY_SIZE(patch_sizes); ip++) {
                     for (unsigned op = 0; op < ARRAY_SIZE(patch_sizes); op++) {
                        for (unsigned k = 0; k < ARRAY_SIZE(per_vertex_masks);
                             k++) {
                           const uint32_t nr_patch_outputs_el =
                              nr_patch_outputs[k];
                           /* 外壳输出缓冲每补丁的步长按 src/poly 的布局算：细分
                            * 级别 4+2 个字、补丁常量、逐顶点输出。多一项来源，
                            * 与下面按 hk 的单位算出的字节数互相对照。 */
                           const uint32_t stride_el = poly_tcs_out_stride_el(
                              nr_patch_outputs_el, patch_sizes[op],
                              per_vertex_masks[k]);
                           const uint32_t vertex_count =
                              in_patches * patch_sizes[ip];
                           const uint32_t nr_patches = in_patches *
                                                       instance_counts[i];

                           const struct panvk_tess_direct_draw in = {
                              .vertex_count = vertex_count,
                              .instance_count = instance_counts[i],
                              .input_patch_size = patch_sizes[ip],
                              .output_patch_size = patch_sizes[op],
                              .tcs_stride_el = stride_el,
                              .tcs_patch_constants = nr_patch_outputs_el,
                              .tcs_per_vertex_outputs = per_vertex_masks[k],
                              .mode = modes[m],
                              .spacing = spacings[s],
                              .points = points,
                              .ccw = true,
                              .domain_origin_lower_left = lower_left,
                              .heap = heap,
                              .patch_coord_buffer = coord_base,
                              .statistic = statistic,
                           };
                           struct panvk_tess_direct_params out;

                           CHECK(panvk_tess_fill_direct_params(&out, &in),
                                 "tess params: mode %u spacing %u points %u "
                                 "lower-left %u instances %u patch %u out %u "
                                 "must fill",
                                 modes[m], spacings[s], points, lower_left,
                                 instance_counts[i], patch_sizes[ip],
                                 patch_sizes[op]);

                           const enum poly_tess_partitioning want_partitioning =
                              spacings[s] == TESS_SPACING_EQUAL
                                 ? POLY_TESS_PARTITIONING_INTEGER
                              : spacings[s] == TESS_SPACING_FRACTIONAL_ODD
                                 ? POLY_TESS_PARTITIONING_FRACTIONAL_ODD
                                 : POLY_TESS_PARTITIONING_FRACTIONAL_EVEN;
                           const bool ccw_applies =
                              !points && modes[m] != TESS_PRIMITIVE_ISOLINES;

                           CHECK(out.tp.heap == heap,
                                 "tess params: heap address not passed through");
                           CHECK(out.tp.patch_coord_buffer == coord_base,
                                 "tess params: coordinate base not passed "
                                 "through");
                           CHECK(out.tp.statistic == statistic,
                                 "tess params: statistic address not passed "
                                 "through");
                           CHECK(out.tp.tcs_per_vertex_outputs ==
                                    per_vertex_masks[k],
                                 "tess params: per-vertex output mask");
                           CHECK(out.tp.input_patch_size == patch_sizes[ip],
                                 "tess params: input patch size");
                           CHECK(out.tp.output_patch_size == patch_sizes[op],
                                 "tess params: output patch size");
                           CHECK(out.tp.tcs_patch_constants ==
                                    nr_patch_outputs_el,
                                 "tess params: patch constant count");
                           CHECK(out.tp.tcs_stride_el == stride_el,
                                 "tess params: TCS stride");

                           /* 补丁数：每实例补丁数 × 实例数；外壳输出缓冲按每
                            * 补丁一个步长，坐标分配表与计数每补丁一个 u32，
                            * 输出绘制参数一份五个字。 */
                           CHECK(out.in_patches == in_patches &&
                                    out.tp.patches_per_instance == in_patches,
                                 "tess params: %u patches per instance, want "
                                 "%u",
                                 out.tp.patches_per_instance, in_patches);
                           CHECK(out.nr_patches == nr_patches &&
                                    out.tp.nr_patches == nr_patches,
                                 "tess params: %u patches, want %u",
                                 out.tp.nr_patches, nr_patches);
                           CHECK(out.tcs_buffer_size ==
                                    nr_patches * stride_el * 4,
                                 "tess params: TCS buffer %u bytes, want %u",
                                 out.tcs_buffer_size,
                                 nr_patches * stride_el * 4);
                           CHECK(out.coord_allocs_size == nr_patches * 4,
                                 "tess params: coordinate allocations %u "
                                 "bytes",
                                 out.coord_allocs_size);
                           CHECK(out.counts_size == nr_patches * 4,
                                 "tess params: counts %u bytes",
                                 out.counts_size);
                           CHECK(out.out_draws_size == 5 * 4,
                                 "tess params: output draw %u bytes",
                                 out.out_draws_size);

                           CHECK(out.tp.partitioning == want_partitioning,
                                 "tess params: spacing %u gave partitioning "
                                 "%u, want %u",
                                 spacings[s], out.tp.partitioning,
                                 want_partitioning);
                           CHECK(out.tp.points_mode == (points ? 1u : 0u),
                                 "tess params: points mode");
                           CHECK(out.tp.isolines ==
                                    (modes[m] == TESS_PRIMITIVE_ISOLINES ? 1u
                                                                        : 0u),
                                 "tess params: isolines");
                           CHECK(out.tp.ccw ==
                                    (ccw_applies
                                        ? (uint32_t)(1u ^ lower_left)
                                        : 0u),
                                 "tess params: winding (mode %u, points %u, "
                                 "lower-left %u)",
                                 modes[m], points, lower_left);
                           /* 域原点不改域坐标：flip_v 是保留字，恒为 0。 */
                           CHECK(out.tp.flip_v == 0,
                                 "tess params: flip_v (mode %u, points %u, "
                                 "lower-left %u)",
                                 modes[m], points, lower_left);

                           /* Vulkan 没有细分级别缺省值（那是 OpenGL 的），六个字
                            * 必须留 0。 */
                           for (unsigned f = 0; f < 6; f++) {
                              const float level =
                                 f < 4 ? out.tp.tess_level_outer_default[f]
                                       : out.tp.tess_level_inner_default[f - 4];

                              CHECK(level == 0.0f,
                                    "tess params: default level %u must be 0",
                                    f);
                           }
                        }
                     }
                  }
               }
            }
         }
      }
   }
}

/* 一笔具体的直接绘制，按 hk 的 hk_upload_tess_params 手算一遍：三角形域、等距
 * 间隔、3 个实例、补丁控制点数 3、输出补丁 4、逐顶点输出只有位置、补丁常量 1
 * 个。每实例 3 个补丁，共 9 个；每个补丁的外壳输出是 4+2 个字加 1 个补丁常量
 * 再加 4 个顶点的位置，共 4+2+4+4×4 = 26 个字（104 字节）。
 */
static void
test_tess_direct_example(void)
{
   const struct panvk_tess_direct_draw in = {
      .vertex_count = 9,
      .instance_count = 3,
      .input_patch_size = 3,
      .output_patch_size = 4,
      .tcs_stride_el = 26,
      .tcs_patch_constants = 1,
      .tcs_per_vertex_outputs = 0x1,
      .mode = TESS_PRIMITIVE_TRIANGLES,
      .spacing = TESS_SPACING_EQUAL,
      .points = false,
      .ccw = false,
      .domain_origin_lower_left = false,
      .heap = 0x10000000ull,
      .patch_coord_buffer = 0x20000000ull,
      .statistic = 0,
   };
   struct panvk_tess_direct_params out;

   CHECK(panvk_tess_fill_direct_params(&out, &in),
         "example: the direct patch must fill");
   CHECK(out.in_patches == 3 && out.nr_patches == 9,
         "example: want 3 patches per instance and 9 patches, got %u and %u",
         out.in_patches, out.nr_patches);
   CHECK(out.tcs_buffer_size == 9 * 26 * 4,
         "example: TCS output buffer %u bytes, want %u", out.tcs_buffer_size,
         9 * 26 * 4);
   CHECK(out.coord_allocs_size == 9 * 4, "example: coordinate table %u bytes",
         out.coord_allocs_size);
   CHECK(out.counts_size == 9 * 4, "example: counts %u bytes",
         out.counts_size);
   CHECK(out.out_draws_size == 20, "example: output draw %u bytes",
         out.out_draws_size);
   CHECK(out.tp.partitioning == POLY_TESS_PARTITIONING_INTEGER,
         "example: equal spacing must be integer partitioning");
   CHECK(out.tp.ccw == 0, "example: a clockwise domain must not be flipped");
}

/* 开发板实测的两组输入（v10 与 x64 各一份 tess dump）：
 *
 *
 * 绕向用例 tess-winding-lower-left（开发板两个域原点都剔除，正确的判据是两次恰
 * 有一次可见）：四边形域级别 1、等距间隔、补丁 4 进 4 出、单实例单补丁；同一次
 * tess dump 的头一行给出外壳每补丁输出 152 字节（38 个字）、heap 基址
 * 0x1fb400000；域着色器声明 ccw，逐顶点输出是位置与一个 varying（掩码
 * 0x100000001）。两次绘制只差 VkPipelineTessellationDomainOriginStateCreateInfo：
 * UPPER_LEFT 不翻（ccw 1），LOWER_LEFT 翻（ccw 0）；域原点不改域坐标，flip_v
 * 是保留字恒为 0。点模式三笔（tess-point-equal/frac-even/frac-odd）的参数缓冲与
 * UPPER_LEFT 这一笔相同，差别只在多边形模式，不进这份参数缓冲。
 */
static void
test_tess_winding_board(void)
{
   for (unsigned o = 0; o < 2; o++) {
      const bool lower_left = o != 0;

      const struct panvk_tess_direct_draw in = {
         .vertex_count = 4,
         .instance_count = 1,
         .input_patch_size = 4,
         .output_patch_size = 4,
         .tcs_stride_el = 38,
         .tcs_patch_constants = 0,
         .tcs_per_vertex_outputs = 0x100000001ull,
         .mode = TESS_PRIMITIVE_QUADS,
         .spacing = TESS_SPACING_EQUAL,
         .points = false,
         .ccw = true,
         .domain_origin_lower_left = lower_left,
         .heap = 0x1fb400000ull,
         .patch_coord_buffer = 0x1fb400000ull,
         .statistic = 0,
      };
      struct panvk_tess_direct_params out;

      CHECK(panvk_tess_fill_direct_params(&out, &in),
            "board winding: the draw must fill (lower-left %u)", lower_left);
      CHECK(out.nr_patches == 1 && out.in_patches == 1,
            "board winding: one patch, got %u", out.nr_patches);
      CHECK(out.tcs_buffer_size == 152,
            "board winding: TCS output %u bytes, want 152 (board dump)",
            out.tcs_buffer_size);
      CHECK(out.coord_allocs_size == 4 && out.counts_size == 4 &&
               out.out_draws_size == 20,
            "board winding: coordinate table, counts and output draw");
      CHECK(out.tp.flip_v == 0, "board winding: flip_v %u, want 0 (reserved)",
            out.tp.flip_v);
      CHECK(out.tp.ccw == (lower_left ? 0u : 1u),
            "board winding: ccw %u, want %u", out.tp.ccw,
            lower_left ? 0u : 1u);
      CHECK(out.tp.partitioning == POLY_TESS_PARTITIONING_INTEGER,
            "board winding: equal spacing must be integer partitioning");
   }
}

/* 绕向与域原点四种组合下"是否交换"的取值。输入取开发板实测的两组：
 * dEQP-VK.tessellation.winding.* 的 48 条（三角形与四边形域 × ccw/cw × 域原点
 * default/upper_left/lower_left；default 与 upper_left 一组结果相同，lower_left
 * 另一组）与 vkgeom 的 tess-winding-lower-left
 * （四边形域、域着色器声明 ccw、级别 1）。细分器生成的三角形朝向固定，声明的绕向
 * 与域原点相同时用原次序、不同时交换；点模式与等值线域没有三角形，恒不交换。
 */
static void
test_tess_winding_swap(void)
{
   static const struct {
      const char *name;
      enum tess_primitive_mode mode;
      bool points;
      bool ccw;
      bool lower_left;
      bool want;
   } cases[] = {
      /* 开发板实测：default_domain（缺省即 UPPER_LEFT）与 upper_left_domain
       * 一组，lower_left_domain 另一组；两个域、两种声明绕向各一条。 */
      {"board quads ccw upper-left", TESS_PRIMITIVE_QUADS, false, true, false,
       true},
      {"board quads cw upper-left", TESS_PRIMITIVE_QUADS, false, false, false,
       false},
      {"board quads ccw lower-left", TESS_PRIMITIVE_QUADS, false, true, true,
       false},
      {"board quads cw lower-left", TESS_PRIMITIVE_QUADS, false, false, true,
       true},
      {"board triangles ccw upper-left", TESS_PRIMITIVE_TRIANGLES, false, true,
       false, true},
      {"board triangles cw upper-left", TESS_PRIMITIVE_TRIANGLES, false, false,
       false, false},
      {"board triangles ccw lower-left", TESS_PRIMITIVE_TRIANGLES, false, true,
       true, false},
      {"board triangles cw lower-left", TESS_PRIMITIVE_TRIANGLES, false, false,
       true, true},
      /* 点模式（tesscoord 与 primitive_discard 的 *_point_mode）与等值线域没有
       * 三角形，绕向不适用。 */
      {"points mode", TESS_PRIMITIVE_QUADS, true, true, false, false},
      {"points mode lower-left", TESS_PRIMITIVE_QUADS, true, true, true, false},
      {"isolines", TESS_PRIMITIVE_ISOLINES, false, true, false, false},
      {"isolines lower-left", TESS_PRIMITIVE_ISOLINES, false, true, true, false},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const bool got = pan_tess_winding_swap(
         cases[i].mode, cases[i].points, cases[i].ccw, cases[i].lower_left);

      CHECK(got == cases[i].want, "winding swap: %s (got %u, want %u)",
            cases[i].name, got, cases[i].want);
   }
}

/* 派发网格折实例数上限：细分链与几何链各计算段把实例数放在 y 维，超过
 * maxComputeWorkGroupCount（每维 65535）时折成 y、z 两维。核对网格各维都不超过
 * 上限，并按着色器的算式（poly_wg_unfold_y）还原实例号：覆盖 0～N−1、不重复。
 *
 * 实例数取 1、上限本身、上限加一，以及开发板 misc_draw.tess_factor_barrier_bug
 * 的 524288（开发板实测）。每实例的补丁数取 1 与三角形补丁的 3 个控制点。
 */
static void
test_wg_fold_instance(void)
{
   static const uint32_t instance_counts[] = {1, 65535, 65536, 524288};
   static const uint32_t patches_per_instance[] = {1, 3};

   for (unsigned c = 0; c < ARRAY_SIZE(instance_counts); c++) {
      const uint32_t instances = instance_counts[c];

      for (unsigned p = 0; p < ARRAY_SIZE(patches_per_instance); p++) {
         const uint32_t patches = patches_per_instance[p];
         uint32_t grid[3];

         poly_wg_fold_y(patches, instances, grid);

         CHECK(grid[0] == patches && grid[0] <= POLY_WG_COUNT_MAX,
               "fold %u instances x %u patches: x = %u", instances, patches,
               grid[0]);
         CHECK(grid[1] <= POLY_WG_COUNT_MAX && grid[2] <= POLY_WG_COUNT_MAX,
               "fold %u instances x %u patches: grid %u x %u x %u exceeds %u",
               instances, patches, grid[0], grid[1], grid[2],
               POLY_WG_COUNT_MAX);
         CHECK((uint64_t)grid[1] * grid[2] >= instances,
               "fold %u instances: grid covers only %" PRIu64, instances,
               (uint64_t)grid[1] * grid[2]);

         /* 逐工作组还原实例号。最后一层多出来的实例由着色器按实例号挡掉，
          * 这里同样跳过。 */
         uint8_t *seen = calloc(instances, 1);
         CHECK(seen != NULL, "fold %u instances: out of memory", instances);
         if (seen == NULL)
            continue;

         uint32_t max_patch = 0;

         for (uint32_t z = 0; z < grid[2]; z++) {
            for (uint32_t y = 0; y < grid[1]; y++) {
               const uint32_t instance = poly_wg_unfold_y(y, z, instances);

               if (instance >= instances)
                  continue;

               CHECK(!seen[instance],
                     "fold %u instances: instance %u appears twice", instances,
                     instance);
               seen[instance] = 1;

               /* 补丁号 = 实例号 × 每实例补丁数 + 组内补丁号 */
               const uint32_t patch = instance * patches + (grid[0] - 1);
               max_patch = MAX2(max_patch, patch);
            }
         }

         for (uint32_t i = 0; i < instances; i++) {
            if (!seen[i]) {
               CHECK(false, "fold %u instances: instance %u missing", instances,
                     i);
               break;
            }
         }

         CHECK(max_patch == instances * patches - 1,
               "fold %u instances x %u patches: last patch %u, want %u",
               instances, patches, max_patch, instances * patches - 1);

         free(seen);
      }
   }
}

/* 驱动写的派发网格与着色器的还原式放在一起核对。一个计算段由两项决定：
 * dispatch_x 是派发网格的 x 维，per_instance 是每实例的顶点数、补丁数或图元数
 * （还原出的补丁号、行号按后者算，两者不是同一个数）。直接绘制时驱动按
 * poly_wg_fold_y 折网格；间接绘制时三段的工作组数由 setup 内核在 GPU 上写，仍是
 * （dispatch_x，实例数，1），不折。
 *
 * 两组各核对：还原出的实例号覆盖 0～实例数−1、不重复、不遗漏；每实例的第
 * 0～per_instance−1 项（补丁号或行号 = 实例号 × per_instance + 组内项）覆盖
 * 0～实例数 × per_instance − 1、不重复。
 */
static void
check_wg_grid_restore(const char *name, uint32_t dispatch_x,
                      uint32_t per_instance, uint32_t instances, bool indirect)
{
   uint32_t grid[3];

   if (indirect) {
      /* setup 内核写在 GPU 上的三段网格：实例数放在 y 维，没有折。实例数超过上限时
       * 这一维越界，本测试不处理，这一支只运行不超过上限的档位（下面有断言）。 */
      grid[0] = dispatch_x;
      grid[1] = instances;
      grid[2] = 1;
      CHECK(grid[1] <= POLY_WG_COUNT_MAX,
            "%s (indirect): grid y = %u exceeds %u; the setup kernel does not "
            "fold the instance dimension", name, grid[1], POLY_WG_COUNT_MAX);
   } else {
      poly_wg_fold_y(dispatch_x, instances, grid);

      /* 网格的 z 维大于 1 与"实例数超过上限"是同一个判断 */
      CHECK((grid[2] > 1) == poly_wg_folded(instances),
            "%s: grid z = %u, instances = %u", name, grid[2], instances);
      CHECK(grid[0] <= POLY_WG_COUNT_MAX && grid[1] <= POLY_WG_COUNT_MAX &&
               grid[2] <= POLY_WG_COUNT_MAX,
            "%s: grid %u x %u x %u exceeds %u", name, grid[0], grid[1], grid[2],
            POLY_WG_COUNT_MAX);
   }

   CHECK(grid[1] >= 1 && (uint64_t)grid[1] * grid[2] >= instances,
         "%s: grid %u x %u x %u covers only %" PRIu64, name, grid[0], grid[1],
         grid[2], (uint64_t)grid[1] * grid[2]);

   uint8_t *seen_instance = calloc(instances, 1);
   uint8_t *seen_item = calloc((size_t)per_instance * instances, 1);
   CHECK(seen_instance != NULL && seen_item != NULL,
         "%s: out of memory (%u instances x %u per instance)", name, instances,
         per_instance);
   if (seen_instance == NULL || seen_item == NULL) {
      free(seen_instance);
      free(seen_item);
      return;
   }

   /* 逐工作组按着色器的还原式求实例号与每实例的项。最后一层多出来的实例由着色器
    * 按实例号挡掉，这里同样跳过。 */
   for (uint32_t z = 0; z < grid[2]; z++) {
      for (uint32_t y = 0; y < grid[1]; y++) {
         const uint32_t instance = poly_wg_unfold_y(y, z, instances);

         if (instance >= instances)
            continue;

         CHECK(!seen_instance[instance], "%s: instance %u appears twice", name,
               instance);
         seen_instance[instance] = 1;

         for (uint32_t x = 0; x < per_instance; x++) {
            const size_t item = (size_t)instance * per_instance + x;

            CHECK(!seen_item[item], "%s: item %zu appears twice", name, item);
            seen_item[item] = 1;
         }
      }
   }

   for (uint32_t i = 0; i < instances; i++) {
      if (!seen_instance[i]) {
         CHECK(false, "%s: instance %u missing", name, i);
         break;
      }
   }

   for (size_t p = 0; p < (size_t)per_instance * instances; p++) {
      if (!seen_item[p]) {
         CHECK(false, "%s: item %zu missing", name, p);
         break;
      }
   }

   free(seen_instance);
   free(seen_item);
}

/* 顶点着色器软件变体的直接绘制：驱动按 panvk_sw_vs_chunk 分次派发，每次的网格是
 * （每实例顶点数，这一次的实例数，1），程序里实例号 = 线程 y + 这一次的基数，行号 =
 * 实例号 × 每实例顶点数 + 顶点号。核对：每次的实例数在 1～65535 之间，基数是 65535
 * 的整数倍；实例号与行号覆盖全部、不重复。
 */
static void
check_sw_vs_chunks(const char *name, uint32_t verts, uint32_t instances)
{
   const uint32_t chunks = panvk_sw_vs_chunk_count(instances);
   const uint32_t want_chunks = (uint32_t)(((uint64_t)instances +
                                            POLY_WG_COUNT_MAX - 1) /
                                           POLY_WG_COUNT_MAX);

   CHECK(chunks == want_chunks, "%s: %u instances give %u dispatches, want %u",
         name, instances, chunks, want_chunks);
   /* 实例数不超过上限的绘制只派发一次，网格与不分次时相同 */
   CHECK(instances > POLY_WG_COUNT_MAX || chunks == 1,
         "%s: %u instances give %u dispatches, want 1", name, instances, chunks);

   uint8_t *seen_instance = calloc(instances, 1);
   uint8_t *seen_row = calloc((size_t)verts * instances, 1);
   CHECK(seen_instance != NULL && seen_row != NULL,
         "%s: out of memory (%u instances x %u vertices)", name, instances,
         verts);
   if (seen_instance == NULL || seen_row == NULL) {
      free(seen_instance);
      free(seen_row);
      return;
   }

   uint64_t covered = 0;

   for (uint32_t i = 0; i < chunks; i++) {
      const struct panvk_sw_vs_chunk chunk = panvk_sw_vs_chunk(instances, i);

      CHECK(chunk.count >= 1 && chunk.count <= POLY_WG_COUNT_MAX,
            "%s: dispatch %u has %u instances, want 1..%u", name, i,
            chunk.count, POLY_WG_COUNT_MAX);
      CHECK(chunk.base == i * POLY_WG_COUNT_MAX,
            "%s: dispatch %u starts at instance %u, want %u", name, i,
            chunk.base, i * POLY_WG_COUNT_MAX);
      CHECK((uint64_t)chunk.base + chunk.count <= instances,
            "%s: dispatch %u covers instances [%u, %" PRIu64 "), past %u", name,
            i, chunk.base, (uint64_t)chunk.base + chunk.count, instances);
      if ((uint64_t)chunk.base + chunk.count > instances)
         break;

      covered += chunk.count;

      for (uint32_t y = 0; y < chunk.count; y++) {
         const uint32_t instance = chunk.base + y;

         CHECK(!seen_instance[instance], "%s: instance %u appears twice", name,
               instance);
         seen_instance[instance] = 1;

         for (uint32_t x = 0; x < verts; x++) {
            const size_t row = (size_t)instance * verts + x;

            CHECK(!seen_row[row], "%s: row %zu appears twice", name, row);
            seen_row[row] = 1;
         }
      }
   }

   CHECK(covered == instances, "%s: %" PRIu64 " instances covered, want %u",
         name, covered, instances);

   for (uint32_t i = 0; i < instances; i++) {
      if (!seen_instance[i]) {
         CHECK(false, "%s: instance %u missing", name, i);
         break;
      }
   }

   for (size_t r = 0; r < (size_t)verts * instances; r++) {
      if (!seen_row[r]) {
         CHECK(false, "%s: row %zu missing", name, r);
         break;
      }
   }

   free(seen_instance);
   free(seen_row);
}

/* 分次的边界：上限的整数倍、整数倍加一，以及开发板
 * misc_draw.tess_factor_barrier_bug 的那一笔（每实例 4 个顶点、524288 个实例，
 * 分 9 次，最后一次从实例 524280 起、8 个实例）。实例数取 32 位最大值时只核对
 * 次数与首末两次，不逐实例展开。
 */
static void
test_sw_vs_chunks(void)
{
   static const uint32_t instance_counts[] = {
      1, 3, 65535, 65536, 131070, 131071, 524288,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(instance_counts); i++) {
      char name[64];

      snprintf(name, sizeof(name), "sw vs chunks, quad patch, %u instances",
               instance_counts[i]);
      check_sw_vs_chunks(name, 4, instance_counts[i]);
   }

   CHECK(panvk_sw_vs_chunk_count(0) == 0,
         "sw vs chunks: 0 instances give %u dispatches, want 0",
         panvk_sw_vs_chunk_count(0));

   const uint32_t board_chunks = panvk_sw_vs_chunk_count(524288);
   const struct panvk_sw_vs_chunk board_last = panvk_sw_vs_chunk(524288, 8);

   CHECK(board_chunks == 9 && board_last.base == 524280 &&
            board_last.count == 8,
         "sw vs chunks: 524288 instances give %u dispatches, the last one "
         "[%u, +%u), want 9 and [524280, +8)", board_chunks, board_last.base,
         board_last.count);

   const uint32_t max_chunks = panvk_sw_vs_chunk_count(UINT32_MAX);
   const struct panvk_sw_vs_chunk max_first = panvk_sw_vs_chunk(UINT32_MAX, 0);
   const struct panvk_sw_vs_chunk max_last =
      panvk_sw_vs_chunk(UINT32_MAX, max_chunks - 1);

   /* 2^32 − 1 = 65535 × 65537 */
   CHECK(max_chunks == 65537 && max_first.base == 0 &&
            max_first.count == POLY_WG_COUNT_MAX &&
            (uint64_t)max_last.base + max_last.count == UINT32_MAX,
         "sw vs chunks: %u instances give %u dispatches, first [%u, +%u), "
         "last [%u, +%u)", UINT32_MAX, max_chunks, max_first.base,
         max_first.count, max_last.base, max_last.count);
}

/* 直接绘制一组运行全部档位；间接绘制一组只运行实例数不超过上限的档位。
 *
 * 软件顶点着色器的直接绘制不折网格，按实例分次派发（check_sw_vs_chunks）；间接
 * 绘制的网格由 setup 内核写，仍是（顶点数，实例数，1）、一次派发。
 *
 * 开发板实际收到的几笔（第 56 包 p56 的证据）按段分开写：软件顶点着色器的 x 维
 * 是每实例顶点数（tess-domain-tri 3、tess-domain-quad 4、tess-tcs-patch 的 3 个补丁
 * 9），外壳着色器的 x 维是每实例补丁数（tess-stats 是 2 个补丁 × 2 个实例），几何链
 * count 段与主段的 x 维是 ⌈每实例图元数 ÷ 64⌉（vkgfx io16 是 3 个顶点 1 个图元，
 * 所以是 1）。524288 这一档来自 dEQP 的 misc_draw.tess_factor_barrier_bug 用例
 * （开发板实测），不在 p56 的证据里。
 */
static void
test_wg_grid_restore(void)
{
   static const struct {
      const char *name;
      uint32_t dispatch_x;
      uint32_t per_instance;
      uint32_t instances;
      bool sw_vs;
   } stages[] = {
      /* 软件顶点着色器：x 是每实例顶点数 */
      {"sw vs, triangle patch, 1 instance (board tess-domain-tri)", 3, 3, 1,
       true},
      {"sw vs, quad patch, 1 instance (board tess-domain-quad)", 4, 4, 1, true},
      {"sw vs, 3 patches, 1 instance (board tess-tcs-patch)", 9, 9, 1, true},
      {"sw vs, triangle patch, 3 instances", 3, 3, 3, true},
      {"sw vs, triangle patch, 65535 instances", 3, 3, 65535, true},
      {"sw vs, triangle patch, 65536 instances", 3, 3, 65536, true},
      /* 外壳着色器：x 是每实例补丁数 */
      {"tcs, 2 patches x 2 instances (board tess-stats)", 2, 2, 2},
      {"tcs, 1 patch per instance, 3 instances", 1, 1, 3},
      {"tcs, 1 patch per instance, 65535 instances", 1, 1, 65535},
      {"tcs, 1 patch per instance, 65536 instances", 1, 1, 65536},
      /* 几何链计数段与主段：x 是 ceil(每实例图元数 ÷ 64) */
      {"gs count/main, 1 primitive, 1 instance (board vkgfx io16)", 1, 1, 1},
      {"gs count/main, 3 primitives, 3 instances", 1, 3, 3},
      {"gs count/main, 1 primitive, 65535 instances", 1, 1, 65535},
      {"gs count/main, 1 primitive, 65536 instances", 1, 1, 65536},
      /* dEQP 用例 misc_draw.tess_factor_barrier_bug（开发板实测）：524288 个
       * 实例，每实例 1 个补丁、4 个控制点 */
      {"sw vs, quad patch, 524288 instances (tess_factor_barrier_bug)", 4, 4,
       524288, true},
      {"tcs, 1 patch per instance, 524288 instances "
       "(tess_factor_barrier_bug)", 1, 1, 524288},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++) {
      if (stages[i].sw_vs) {
         check_sw_vs_chunks(stages[i].name, stages[i].per_instance,
                            stages[i].instances);
      } else {
         check_wg_grid_restore(stages[i].name, stages[i].dispatch_x,
                               stages[i].per_instance, stages[i].instances,
                               false);
      }
   }

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++) {
      if (stages[i].instances <= POLY_WG_COUNT_MAX)
         check_wg_grid_restore(stages[i].name, stages[i].dispatch_x,
                               stages[i].per_instance, stages[i].instances, true);
   }
}

/* 尺寸超过 32 位或补丁数为 0 时返回丢弃原因，写回出问题的那一项的 64 位取值。 */
static void
test_tess_direct_overflow(void)
{
   const struct panvk_tess_direct_draw base = {
      .vertex_count = 4,
      .instance_count = 1,
      .input_patch_size = 4,
      .output_patch_size = 4,
      .tcs_stride_el = 26,
      .tcs_patch_constants = 1,
      .tcs_per_vertex_outputs = 0x1,
      .mode = TESS_PRIMITIVE_QUADS,
      .spacing = TESS_SPACING_FRACTIONAL_EVEN,
      .points = false,
      .ccw = true,
   };
   struct panvk_tess_direct_params out;

   struct panvk_tess_direct_draw in = base;
   in.input_patch_size = 0;
   CHECK(!panvk_tess_fill_direct_params(&out, &in) &&
            out.status == PANVK_TESS_DIRECT_INPUT_PATCH_SIZE,
         "overflow: patch control points 0 must be rejected");

   in = base;
   in.instance_count = 2;
   in.vertex_count = 0;
   CHECK(panvk_tess_fill_direct_params(&out, &in),
         "overflow: a zero-vertex draw must fill");

   in = base;
   in.input_patch_size = 64;
   in.output_patch_size = 0;
   CHECK(!panvk_tess_fill_direct_params(&out, &in) &&
            out.status == PANVK_TESS_DIRECT_OUTPUT_PATCH_SIZE,
         "overflow: output patch size 0 must be rejected");

   /* 每实例 2^32−1 个补丁，两个实例：补丁数超过 32 位。 */
   in = base;
   in.instance_count = 2;
   in.input_patch_size = 1;
   in.vertex_count = 0xFFFFFFFFu;
   CHECK(!panvk_tess_fill_direct_params(&out, &in) &&
            out.status == PANVK_TESS_DIRECT_PATCHES,
         "overflow: %" PRIu64 " patches must be rejected", out.fail_value);

   /* 补丁数 2^29 乘每补丁 4 个字：外壳输出缓冲正好 2^32 字节。 */
   in = base;
   in.instance_count = 1;
   in.input_patch_size = 1;
   in.vertex_count = 0x20000000u;
   in.tcs_stride_el = 8;
   CHECK(!panvk_tess_fill_direct_params(&out, &in) &&
            out.status == PANVK_TESS_DIRECT_TCS_BUFFER,
         "overflow: TCS buffer of %" PRIu64 " bytes must be rejected",
         out.fail_value);

   /* 每补丁的步长是 0 时外壳输出缓冲不超，坐标分配表先到 2^32 字节。 */
   in = base;
   in.instance_count = 1;
   in.input_patch_size = 1;
   in.vertex_count = 0x40000000u;
   in.tcs_stride_el = 0;
   CHECK(!panvk_tess_fill_direct_params(&out, &in) &&
            out.status == PANVK_TESS_DIRECT_BUFFERS,
         "overflow: coordinate table or counts of %" PRIu64
         " bytes must be rejected",
         out.fail_value);

   /* 三项各自装得下，加起来超过 32 位。 */
   in = base;
   in.instance_count = 1;
   in.input_patch_size = 1;
   in.vertex_count = 0x0FFFFFFFu;
   in.tcs_stride_el = 4;
   CHECK(!panvk_tess_fill_direct_params(&out, &in) &&
            out.status == PANVK_TESS_DIRECT_TOTAL,
         "overflow: a total block of %" PRIu64 " bytes must be rejected",
         out.fail_value);
}

/* 开发板已经收到的枚举值：目前还没有几何着色器的上板日志，按 SDK 头文件把 11 个
 * 拓扑都输入一遍（见上面 topologies[]）。VkIndexType 的三档在 test_indexed。 */
/* 空绘制与失败的区分。
 *
 * 开发板实测：一致性测试 tessellation.misc_draw.triangles_no_patches 与
 * quads_no_patches 各画一次 2 个顶点、1 个实例的细分绘制，补丁控制点数是 3 与 4
 *，驱动写出
 * "draw on command buffer ... dropped: the tessellation dispatch chain could not
 * be set up (VkResult -13); vertices 2, instances 1, index size 0"。这两笔绘制
 * 不足一个补丁，是合法的空绘制：参数仍然填得出来，每实例补丁数为 0，判定函数
 * 必须报"空"，绘制入口据此不写丢弃日志。 */
static void
test_empty_direct_draws(void)
{
   static const struct {
      enum tess_primitive_mode mode;
      uint32_t patch_size;
   } board[] = {
      {TESS_PRIMITIVE_TRIANGLES, 3},
      {TESS_PRIMITIVE_QUADS, 4},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(board); i++) {
      const struct panvk_tess_direct_draw in = {
         .vertex_count = 2,
         .instance_count = 1,
         .input_patch_size = board[i].patch_size,
         .output_patch_size = board[i].patch_size,
         .tcs_stride_el = 26,
         .tcs_patch_constants = 0,
         .tcs_per_vertex_outputs = 0x1,
         .mode = board[i].mode,
         .spacing = TESS_SPACING_EQUAL,
         .points = false,
         .ccw = false,
         .domain_origin_lower_left = false,
         .heap = 0x10000000ull,
         .patch_coord_buffer = 0x20000000ull,
         .statistic = 0,
      };
      struct panvk_tess_direct_params out;

      CHECK(panvk_tess_fill_direct_params(&out, &in),
            "no patches: 2 vertices with %u control points still fill",
            board[i].patch_size);
      CHECK(out.status == PANVK_TESS_DIRECT_OK,
            "no patches: status is OK, got %d", (int)out.status);
      CHECK(out.in_patches == 0 && out.nr_patches == 0,
            "no patches: want 0 patches, got %u and %u", out.in_patches,
            out.nr_patches);
      CHECK(panvk_tess_direct_draw_is_empty(out.in_patches, in.instance_count),
            "no patches: 2 vertices with %u control points is an empty draw",
            board[i].patch_size);
   }

   /* 对照：够一个补丁就不是空绘制；实例数为 0 是空绘制。 */
   CHECK(!panvk_tess_direct_draw_is_empty(1, 1), "one patch is not empty");
   CHECK(panvk_tess_direct_draw_is_empty(1, 0), "zero instances is empty");
   CHECK(panvk_tess_direct_draw_is_empty(0, 0), "nothing at all is empty");

   /* 几何路径：数量在 CPU 上时按输入图元数与实例数判；在 GPU 上时判不出，
    * 按有图元处理。 */
   CHECK(panvk_gs_direct_draw_is_empty(false, 0, 1),
         "no input primitive is an empty geometry draw");
   CHECK(panvk_gs_direct_draw_is_empty(false, 1, 0),
         "zero instances is an empty geometry draw");
   CHECK(!panvk_gs_direct_draw_is_empty(false, 1, 1),
         "one input primitive is not empty");
   CHECK(!panvk_gs_direct_draw_is_empty(true, 0, 1),
         "a draw whose counts live on the GPU is never reported empty");
}

/* 每条 GPU 队列一块 poly heap。内核经命令缓冲内存里
 * 的堆描述符单元（struct poly_heap）分块：base 在录制期填 0、执行时由清零命令流
 * 从子队列上下文补写成执行队列堆的起点，bottom 从零起，size 是整块。这里核对这个
 * 单元的字槽与溢出位的约定；子队列上下文新字段（poly_heap_state/poly_heap_buffer，
 * 执行期命令流按字段偏移装载）的偏移与对齐静态断言在 csf/panvk_cmd_buffer.h，
 * 随每份 CSF 架构编译（本测试的包含路径里没有 vulkan 运行时的头，编不到它）。 */
static void
test_poly_heap_cell(void)
{
   CHECK(offsetof(struct poly_heap, base) == 0,
         "the heap cell base is the first word");
   CHECK(offsetof(struct poly_heap, bottom) == sizeof(uint64_t),
         "the heap cell bottom follows the base");
   CHECK(offsetof(struct poly_heap, size) ==
            offsetof(struct poly_heap, bottom) + sizeof(uint32_t),
         "the heap cell size follows the bottom");
   CHECK(sizeof(struct poly_heap) == 4 * sizeof(uint32_t),
         "the heap cell is four words");

   /* 溢出位在 size 之外：堆大小必须小于 2^31（libpan 在 bottom 的最高位记
    * 溢出，低 31 位的累加不能进位到它；PANVK_POLY_HEAP_SIZE 是 64 MiB，写在
    * csf/panvk_cmd_buffer.h 引的 panvk_device.h）。 */
   CHECK((1u << 31) > 64u * 1024u * 1024u,
         "the heap size (64 MiB) stays below the overflow bit");
}

int
main(void)
{
   test_vertex_tiler_stages();
   test_empty_direct_draws();
   test_poly_heap_cell();
   test_tess_param_layout();
   test_tess_direct_params();
   test_tess_direct_example();
   test_tess_winding_board();
   test_tess_winding_swap();
   test_wg_fold_instance();
   test_wg_grid_restore();
   test_sw_vs_chunks();
   test_tess_direct_overflow();
   test_draw_skip_without_vs();
   test_gs_rast_needed();
   test_prims_generated_source();
   test_gs_count_needed();
   test_prims_counter_plan();
   test_instance_attrib();
   test_topology_and_shapes();
   test_patch_list();
   test_patch_vertices_mismatch();
   test_non_indexed_sink();
   test_indexed();
   test_count_buffer();
   test_vertex_output_buffer();
   test_overflow();
   test_atomic_results_size();
   test_setup_args();
   test_setup_patch_prims();
   test_req_resource();
   test_idvs_primitive_restart();
   test_idvs_line_width();
   test_polygon_mode_list_strip();
   test_sw_vs_vertex_base();
   test_gs_indirect_first_instance();
   test_frag_end_scratch_regs();
   test_pipeline_stat_addr();
   test_dispatch_plan();
   test_cs_fn_addr();

   if (failures) {
      printf("panvk_cmd_gs_params: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_cmd_gs_params: all checks passed\n");
   return 0;
}
