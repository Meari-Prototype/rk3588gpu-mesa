/*
 * Copyright 2023 Alyssa Rosenzweig
 * Copyright 2023 Valve Corporation
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-STATS、UMC-CC-PRE

/*
 * rk3588gpu-win：管线统计计数与按字节数绘制用的内核。前三个照
 * src/asahi/libagx/geometry.cl 与 src/asahi/libagx/query.cl，
 * 不同处：
 *
 *  - 带图元重启的输入装配统计，把组内各线程的计数改成 16 宽子组的扫描
 *    求和，与 libpan 已有的 panlib_gs_prefix_sum 同一套写法。Mali v9+ 的
 *    子组固定 16 宽，32 宽子组的 1024 线程扫描在 v10 上不能用。
 *
 *  - panlib_xfb_draw_byte_count 是本项目新写的：读计数缓冲，按
 *    vkCmdDrawIndirectByteCountEXT 的公式算顶点数，写成一份间接绘制参数。
 */

#include "compiler/libcl/libcl.h"
#include "compiler/libcl/libcl_vk.h"
#include "compiler/shader_enums.h"
#include "poly/cl/restart.h"
#include "poly/geometry.h"

#if PAN_ARCH >= 10

/* v9+ 的子组固定 16 宽 */
#define PANLIB_STATS_SUBGROUP_SIZE 16

/* 子组总和的扫描需要每个子组占一条 lane，所以组内子组数等于子组宽度 */
#define PANLIB_STATS_WG_SIZE (PANLIB_STATS_SUBGROUP_SIZE * PANLIB_STATS_SUBGROUP_SIZE)

KERNEL(1)
/* draw[0] 是顶点数、draw[1] 是实例数、draw[2] 是首个索引 */
panlib_increment_ia(global uint32_t *ia_vertices,
                    global uint32_t *ia_primitives,
                    global uint32_t *vs_invocations, global uint32_t *c_prims,
                    global uint32_t *c_invs, constant uint32_t *draw,
                    uint32_t prim /* enum mesa_prim */,
                    uint32_t verts_per_patch)
{
   poly_increment_ia(ia_vertices, ia_primitives, vs_invocations, c_prims,
                     c_invs, draw, (enum mesa_prim)prim, verts_per_patch);
}

/* 组内求和：先做子组内扫描，再让一个子组的各条 lane 扫描各子组的和。
 * 与 panlib_gs_prefix_sum 的扫描同一结构，返回全组的和。
 */
static inline uint
panlib_stats_work_group_sum(uint x, local uint *scratch)
{
   uint sg_id = get_sub_group_id();
   uint lane = get_sub_group_local_id();

   uint sg = sub_group_scan_inclusive_add(x);
   uint sg_sum = sub_group_broadcast(sg, PANLIB_STATS_SUBGROUP_SIZE - 1);

   /* 先把上一次调用留下的读做完，再写各子组的和 */
   barrier(CLK_LOCAL_MEM_FENCE);
   scratch[sg_id] = sg_sum;
   barrier(CLK_LOCAL_MEM_FENCE);

   /* lane L 读子组 L 的和；子组数正好等于子组宽度 */
   uint other_sum = scratch[lane];
   uint other_sums = sub_group_scan_exclusive_add(other_sum);

   /* 最后一条 lane 的和是全组的总和 */
   return sub_group_broadcast(other_sums + other_sum,
                              PANLIB_STATS_SUBGROUP_SIZE - 1);
}

/* 每次绘制只派发一个工作组：所有线程走同一段索引，组内求和各线程的计数。
 * draw 的字段与 panlib_increment_ia 相同，draw[2] 是首个索引。
 */
KERNEL(PANLIB_STATS_WG_SIZE)
panlib_increment_ia_restart(
   global uint32_t *ia_vertices, global uint32_t *ia_primitives,
   global uint32_t *vs_invocations, global uint32_t *c_prims,
   global uint32_t *c_invs, constant uint32_t *draw, uint64_t index_buffer,
   uint32_t index_buffer_range_el, uint32_t restart_index,
   uint32_t index_size_B, uint32_t prim /* enum mesa_prim */,
   uint32_t verts_per_patch)
{
   assert(get_sub_group_size() == PANLIB_STATS_SUBGROUP_SIZE);

   uint tid = cl_local_id.x;
   uint count = draw[0];
   uint instances = draw[1];
   uint start = draw[2];

   /* 顶点数：数不是重启值的索引 */
   uint partial = 0;
   for (uint i = tid; i < count; i += PANLIB_STATS_WG_SIZE) {
      uint index = poly_load_index(index_buffer, index_buffer_range_el,
                                   start + i, index_size_B);

      if (index != restart_index)
         partial++;
   }

   local uint scan_scratch[PANLIB_STATS_SUBGROUP_SIZE];
   uint vertices = panlib_stats_work_group_sum(partial, scan_scratch);

   /* 图元数：按重启值切成若干段，每段各算一次图元数。所有线程走同一
    * 循环，找下一个重启值用组内 ballot，与 poly_count_restart_prims()
    * 相同。
    */
   POLY_DECL_UNROLL_RESTART_SCRATCH(ballot_scratch, PANLIB_STATS_WG_SIZE);

   uintptr_t in_ptr = (uintptr_t)poly_index_buffer(
      index_buffer, index_buffer_range_el, start, index_size_B);
   uint32_t range_el =
      poly_index_buffer_range_el(index_buffer_range_el, start);

   uint prims = 0;
   uint needle = 0;
   while (needle < count) {
      uint next_restart = needle;
      for (;;) {
         uint idx = next_restart + tid;
         bool restart =
            idx >= count ||
            poly_load_index(in_ptr, range_el, idx, index_size_B) ==
               restart_index;

         uint next_offs = poly_work_group_first_true(restart, ballot_scratch);

         next_restart += next_offs;
         if (next_offs < cl_local_size.x)
            break;
      }

      uint subcount = next_restart - needle;
      prims += poly_decomposed_prims_for_vertices_with_tess(
         (enum mesa_prim)prim, subcount, verts_per_patch);
      needle = next_restart + 1;
   }

   if (tid == 0) {
      poly_increment_counters(ia_vertices, vs_invocations, NULL,
                              vertices * instances);
      poly_increment_counters(ia_primitives, c_prims, c_invs,
                              prims * instances);
   }
}

/* 计算调用数：grid 是工作组数（x、y、z 依次在后） */
KERNEL(1)
panlib_increment_cs_invocations(global uint *grid, global uint32_t *statistic,
                                uint32_t local_size_threads)
{
   *statistic += local_size_threads * grid[0] * grid[1] * grid[2];
}

/*
 * vkCmdDrawIndirectByteCountEXT：按 Vulkan 规范，顶点数是
 *   floor(max(0, 计数 - counterOffset) / vertexStride)
 * counter_buffer 已经是计数所在的地址（调用方加上 counterBufferOffset）。
 * 结果写成一份 VkDrawIndirectCommand，firstVertex 恒为 0。
 */
KERNEL(1)
panlib_xfb_draw_byte_count(global VkDrawIndirectCommand *out_draw,
                           uint64_t counter_buffer, uint32_t counter_offset,
                           uint32_t vertex_stride, uint32_t instance_count,
                           uint32_t first_instance)
{
   uint32_t count = *(global uint32_t *)(uintptr_t)counter_buffer;
   uint32_t vertex_count = 0;

   if (count > counter_offset && vertex_stride > 0)
      vertex_count = (count - counter_offset) / vertex_stride;

   out_draw->vertexCount = vertex_count;
   out_draw->instanceCount = instance_count;
   out_draw->firstVertex = 0;
   out_draw->firstInstance = first_instance;
}

#endif
