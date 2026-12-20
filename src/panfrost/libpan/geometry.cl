/*
 * Copyright 2023 Alyssa Rosenzweig
 * Copyright 2023 Valve Corporation
 * Copyright 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-PRE

/*
 * rk3588gpu-win：geometry shader helpers for gallium panfrost on CSF
 * (v10+), wrapping src/poly the way src/asahi/libagx/geometry.cl does.
 * Differences from libagx:
 *
 *  - Mali v9+ subgroups are 16 wide (pan_subgroup_size()). The prefix sum
 *    uses its own scan: poly_work_group_scan_inclusive_add() takes the
 *    subgroup total from lane 31 and only scans 32 subgroup totals with a
 *    1024-wide workgroup, which needs 32-wide subgroups.
 *
 *  - Heap overflow never aborts. poly_heap_alloc_offs() reports it with
 *    printf + abort, but gallium panfrost never reads its printf buffer back
 *    and abort only ends the invocation, so the following passes would run
 *    with stale pointers. Here a failed allocation drops the draw instead
 *    (all grids and counts zero, all pointers valid) and sets a sticky flag
 *    in heap->bottom for the CPU.
 *
 *  - CSF indirect compute reads workgroup counts from memory, while poly keeps
 *    the grids in threads plus workgroup size. The setup kernel also writes
 *    VkDispatchIndirectCommand grids for the VS and GS dispatches.
 */

#include "compiler/libcl/libcl.h"
#include "compiler/libcl/libcl_vk.h"
#include "compiler/shader_enums.h"
#include "poly/cl/restart.h"
#include "poly/geometry.h"

#if PAN_ARCH >= 10

/* Subgroup size is always 16 on v9+ */
#define PAN_GS_SUBGROUP_SIZE 16

/* One subgroup must be able to scan every subgroup total of the workgroup */
#define PAN_GS_WG_SIZE (PAN_GS_SUBGROUP_SIZE * PAN_GS_SUBGROUP_SIZE)

/* Set in heap->bottom once an allocation failed. Requires heap->size < 2^31
 * and a multiple of 16.
 */
#define PAN_GS_HEAP_OVERFLOW (1u << 31)

/*
 * *out = a * b; false if the product does not fit in 32 bits. Only 32x32
 * products: LLVM turns overflow checks into umul.with.overflow, and the
 * SPIR-V translator widens a 64-bit one to i128, which it then rejects.
 */
static inline bool
pan_gs_mul32(uint a, uint b, uint *out)
{
   uint64_t prod = (uint64_t)a * b;
   *out = (uint)prod;
   return (prod >> 32) == 0;
}

/*
 * Allocate size_B bytes from the heap. Returns false, with *offs_B = 0, when
 * the allocation does not fit. A failed attempt is undone, so repeated
 * failures cannot wrap heap->bottom around, and leaves PAN_GS_HEAP_OVERFLOW
 * set so every later allocation of the batch fails too.
 */
static bool
pan_gs_heap_alloc_offs(global struct poly_heap *heap, uint size_B, uint *offs_B)
{
   volatile atomic_uint *bottom = (volatile atomic_uint *)(&heap->bottom);
   uint heap_size = heap->size;

   *offs_B = 0;

   /* An oversized request never fits; also keeps align() from wrapping */
   if (size_B <= heap_size) {
      size_B = align(size_B, 16);

      uint offs = atomic_fetch_add(bottom, size_B);
      if (offs <= heap_size && size_B <= heap_size - offs) {
         *offs_B = offs;
         return true;
      }

      atomic_fetch_sub(bottom, size_B);
   }

   atomic_fetch_or(bottom, PAN_GS_HEAP_OVERFLOW);
   return false;
}

/* Allocate count elements of el_B bytes each */
static bool
pan_gs_heap_alloc_array(global struct poly_heap *heap, uint count, uint el_B,
                        uint *offs_B)
{
   uint size_B;
   if (!pan_gs_mul32(count, el_B, &size_B))
      size_B = 0xffffffffu; /* larger than any heap: fails */

   return pan_gs_heap_alloc_offs(heap, size_B, offs_B);
}

/* DIV_ROUND_UP() without the n + d - 1 that wraps for n near 2^32 */
static inline uint
pan_gs_div_round_up(uint n, uint d)
{
   return n / d + (n % d != 0);
}

/* grid[0..2] is in threads, grid[3..5] is the workgroup size (nonzero) */
static void
pan_gs_write_wg_count(global VkDispatchIndirectCommand *out,
                      global uint32_t *grid)
{
   out->x = pan_gs_div_round_up(grid[0], grid[3]);
   out->y = pan_gs_div_round_up(grid[1], grid[4]);
   out->z = pan_gs_div_round_up(grid[2], grid[5]);
}

/*
 * Turn the draw into a no-op: every grid and count is zero, and every pointer
 * a later pass may still load from points into the heap.
 */
static void
pan_gs_drop_draw(global struct poly_vertex_params *vp,
                 global struct poly_geometry_params *p,
                 global struct poly_heap *heap, bool is_prefix_summing)
{
   uintptr_t sink = (uintptr_t)heap->base;

   vp->verts_per_instance = 0;
   vp->grid[0] = 0;
   vp->grid[1] = 0;
   vp->output_buffer = sink;

   p->grid[0] = 0;
   p->grid[1] = 0;
   p->input_primitives = 0;
   p->draw.index_count = 0;
   p->draw.instance_count = 0;
   p->draw.first_index = 0;
   p->output_index_buffer = (global uint *)sink;

   if (is_prefix_summing)
      p->count_buffer = (global uint *)sink;

   /* Tell the CPU, as for a failed allocation */
   atomic_fetch_or((volatile atomic_uint *)(&heap->bottom),
                   PAN_GS_HEAP_OVERFLOW);
}

/*
 * poly_gs_setup_indirect() with checked sizes and allocations, plus the
 * workgroup counts for the VS (as compute) and GS dispatches.
 */
KERNEL(1)
panlib_gs_setup_indirect(
   uint64_t index_buffer, constant uint *draw,
   global struct poly_vertex_params *vp /* output */,
   global struct poly_geometry_params *p /* output */,
   global struct poly_heap *heap,
   global VkDispatchIndirectCommand *vs_wg_count /* output */,
   global VkDispatchIndirectCommand *gs_wg_count /* output */,
   uint64_t vs_outputs /* Vertex (TES) output mask */,
   uint32_t index_size_B /* 0 if no index buffer */,
   uint32_t index_buffer_range_el,
   uint32_t prim /* Input primitive type, enum mesa_prim */,
   int is_prefix_summing, uint32_t max_indices,
   uint32_t shape /* enum poly_gs_shape */,
   uint32_t verts_per_patch /* 补丁的控制点数，其余拓扑填 0、不读 */)
{
   uint vertex_count = draw[0];
   uint instance_count = draw[1];

   /* 未细分的补丁作几何段输入（或直送流输出）时每个补丁一个图元，余下不足一个
    * 补丁的顶点不画，与数量在 CPU 上的直接绘制同一算法。其余拓扑等于
    * u_decomposed_prims_for_vertices，与 poly_geometry_params_set_draw 相同。 */
   uint prims_per_inst = poly_decomposed_prims_for_vertices_with_tess(
      (enum mesa_prim)prim, vertex_count, verts_per_patch);

   poly_vertex_params_set_draw(vp, vertex_count, instance_count);
   poly_geometry_params_set_grid(p, (enum poly_gs_shape)shape, max_indices,
                                 prims_per_inst, instance_count);

   if (index_size_B) {
      vp->index_buffer = poly_index_buffer(index_buffer, index_buffer_range_el,
                                           draw[2], index_size_B);

      vp->index_buffer_range_el =
         poly_index_buffer_range_el(index_buffer_range_el, draw[2]);
   }

   vp->outputs = vs_outputs;

   /* poly_geometry_params_set_grid() and poly_tcs_in_size() multiply in 32
    * bits without checking. Any count that does not fit drops the draw
    * instead of handing a wrapped size to the allocator.
    */
   uint prims, verts, rast_verts = max_indices;

   bool ok = pan_gs_mul32(prims_per_inst, instance_count, &prims);
   ok &= pan_gs_mul32(vertex_count, instance_count, &verts);

   if (shape == POLY_GS_SHAPE_DYNAMIC_INDEXED)
      ok &= pan_gs_mul32(prims, max_indices, &rast_verts);
   else if (shape == POLY_GS_SHAPE_STATIC_PER_INSTANCE)
      ok &= pan_gs_mul32(prims_per_inst, max_indices, &rast_verts);

   uint offs_B = 0;

   if (ok && is_prefix_summing) {
      ok = pan_gs_heap_alloc_array(heap, prims, p->count_buffer_stride,
                                   &offs_B);
      p->count_buffer = (global uint *)(heap->base + offs_B);
   }

   if (ok) {
      /* poly_tcs_in_size(): one vec4 per output per vertex */
      ok = pan_gs_heap_alloc_array(heap, verts,
                                   util_bitcount64(vs_outputs) * 16, &offs_B);
      vp->output_buffer = (uintptr_t)(heap->base + offs_B);
   }

   if (ok && shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
      ok = pan_gs_heap_alloc_array(heap, rast_verts, 4, &offs_B);
      p->draw.first_index = offs_B / 4;
      p->output_index_buffer = (global uint *)(heap->base + offs_B);
   }

   if (!ok)
      pan_gs_drop_draw(vp, p, heap, is_prefix_summing);

   pan_gs_write_wg_count(vs_wg_count, vp->grid);
   pan_gs_write_wg_count(gs_wg_count, p->grid);
}

/*
 * poly_unroll_restart() with a checked allocation. If the unrolled index
 * buffer does not fit, the output draw gets a zero count.
 *
 * Dispatch exactly one workgroup per draw. index_buffer_range_el counts from
 * index_buffer (in_draw[2] is applied here); restart_index is compared with
 * the zero-extended index, so pass 0xffff / 0xffffffff to match the size.
 *
 * swapped_flags 不为 0 时，另为每个输出图元存一个字节的对调标志
 * （poly_tri_strip_prim_swapped：三角形带的奇数号三角形为 1，每个重启之后重新
 * 计数），位置见 poly_unrolled_swapped_flag_address：标志区紧贴在展开后的索引区
 * 之前，与索引区是同一次分配。线框的几何着色器按它把线带换回应用给出的顶点序。
 * 为 0 时不分配标志区，输出与没有这个参数时逐位相同。
 */
static void
pan_gs_unroll_restart(global uint32_t *out_draw, global struct poly_heap *heap,
                      constant uint *in_draw, uint64_t index_buffer,
                      uint32_t index_buffer_range_el, uint32_t index_size_B,
                      uint32_t restart_index, uint32_t flatshade_first,
                      enum mesa_prim mode, uint32_t swapped_flags,
                      local uint64_t *out_base, local void *scratch)
{
   uint tid = cl_local_id.x;
   uint count = in_draw[0];
   uint per_prim = mesa_vertices_per_prim(mode);

   if (tid == 0) {
      /* Restarts only shrink the unrolled index buffer, so the size without
       * restarts is an upper bound.
       */
      uint max_prims = u_decomposed_prims_for_vertices(mode, count);

      /* 标志区按 16 字节取整：索引区的起点仍是 16 字节对齐，也是索引大小的
       * 整数倍。索引区的字节数不超过 32 位时 max_prims 不到 2^31，取整不回绕。 */
      uint flags_B = swapped_flags ? align(max_prims, 16) : 0;
      uint index_B, offs_B;
      bool ok = pan_gs_mul32(max_prims, per_prim * index_size_B, &index_B) &&
                flags_B <= 0xffffffffu - index_B;

      /* 算不出大小时按 0xffffffff 字节申请：比任何 heap 都大，分配失败。 */
      ok = pan_gs_heap_alloc_offs(heap, ok ? flags_B + index_B : 0xffffffffu,
                                  &offs_B);

      /* 分配失败时 offs_B 是 0，索引偏移也写 0。 */
      uint index_offs_B = ok ? offs_B + flags_B : 0;

      out_draw[0] = 0;                           /* count, written at the end */
      out_draw[1] = in_draw[1];                  /* instance count */
      out_draw[2] = index_offs_B / index_size_B; /* index offset */
      out_draw[3] = in_draw[3];                  /* index bias */
      out_draw[4] = in_draw[4];                  /* base instance */

      *out_base = ok ? (uint64_t)(uintptr_t)(heap->base + index_offs_B) : 0;
   }

   barrier(CLK_LOCAL_MEM_FENCE);

   /* Uniform across the workgroup, so returning here is safe */
   uintptr_t out_ptr = (uintptr_t)*out_base;
   if (out_ptr == 0)
      return;

   uintptr_t in_ptr = (uintptr_t)(poly_index_buffer(
      index_buffer, index_buffer_range_el, in_draw[2], index_size_B));

   /* in_ptr already includes the first index, so bounds-check against what
    * is left of the buffer after it, as poly_gs_setup_indirect() does for the
    * VS. poly_unroll_restart() checks against the whole buffer and can read
    * up to in_draw[2] elements past its end.
    */
   uint32_t range_el =
      poly_index_buffer_range_el(index_buffer_range_el, in_draw[2]);

   uint out_prims = 0;
   uint needle = 0;
   while (needle < count) {
      /* Search for next restart or the end. Lanes load in parallel. */
      uint next_restart = needle;
      for (;;) {
         uint idx = next_restart + tid;
         bool restart =
            idx >= count ||
            poly_load_index(in_ptr, range_el, idx, index_size_B) ==
               restart_index;

         uint next_offs = poly_work_group_first_true(restart, scratch);

         next_restart += next_offs;
         if (next_offs < cl_local_size.x)
            break;
      }

      /* Emit up to the next restart. Lanes output in parallel */
      uint subcount = next_restart - needle;
      uint subprims = u_decomposed_prims_for_vertices(mode, subcount);
      uint out_prims_base = out_prims;
      for (uint i = tid; i < subprims; i += cl_local_size.x) {
         for (uint vtx = 0; vtx < per_prim; ++vtx) {
            uint id = poly_vertex_id_for_topology(mode, flatshade_first, i,
                                                  vtx, subprims);
            uint offset = needle + id;

            uint x = ((out_prims_base + i) * per_prim) + vtx;
            uint y = poly_load_index(in_ptr, range_el, offset, index_size_B);

            poly_store_index(out_ptr, index_size_B, x, y);
         }

         if (swapped_flags) {
            global uchar *flag =
               (global uchar *)(uintptr_t)poly_unrolled_swapped_flag_address(
                  out_ptr, out_prims_base + i);

            *flag = poly_tri_strip_prim_swapped(mode, i);
         }
      }

      out_prims += subprims;
      needle = next_restart + 1;
   }

   if (tid == 0)
      out_draw[0] = out_prims * per_prim;
}

KERNEL(PAN_GS_WG_SIZE)
panlib_gs_unroll_restart(global struct poly_heap *heap, uint64_t index_buffer,
                         constant uint *in_draw, global uint32_t *out_draw,
                         uint32_t restart_index, uint32_t index_buffer_size_el,
                         uint32_t index_size_log2, uint32_t flatshade_first,
                         uint32_t mode /* enum mesa_prim */,
                         uint32_t swapped_flags)
{
   assert(get_sub_group_size() == PAN_GS_SUBGROUP_SIZE);

   local uint64_t out_base;
   POLY_DECL_UNROLL_RESTART_SCRATCH(scratch, PAN_GS_WG_SIZE);

   pan_gs_unroll_restart(out_draw, heap, in_draw, index_buffer,
                         index_buffer_size_el, 1 << index_size_log2,
                         restart_index, flatshade_first, (enum mesa_prim)mode,
                         swapped_flags, &out_base, scratch);
}

/*
 * Returns (work_group_scan_inclusive_add(x), work_group_sum(x)) for a
 * PAN_GS_WG_SIZE workgroup of 16-wide subgroups: scan within each of the 16
 * subgroups, then one subgroup lane per subgroup total scans the totals.
 */
static inline uint2
pan_gs_work_group_scan_inclusive_add(uint x, local uint *scratch)
{
   uint sg_id = get_sub_group_id();
   uint lane = get_sub_group_local_id();

   /* Partial prefix sum of the subgroup; the last lane holds its total */
   uint sg = sub_group_scan_inclusive_add(x);
   uint sg_sum = sub_group_broadcast(sg, PAN_GS_SUBGROUP_SIZE - 1);

   /* Write out all the subgroup totals. The first barrier keeps the previous
    * call's reads of scratch ahead of these writes.
    */
   barrier(CLK_LOCAL_MEM_FENCE);
   scratch[sg_id] = sg_sum;
   barrier(CLK_LOCAL_MEM_FENCE);

   /* Lane L reads the total of subgroup L; there are exactly as many
    * subgroups as lanes.
    */
   uint other_sum = scratch[lane];

   /* Exclusive sum of the totals = everything before subgroup L */
   uint other_sums = sub_group_scan_exclusive_add(other_sum);
   uint base = sub_group_broadcast(other_sums, sg_id);

   /* Total of the workgroup */
   uint reduction =
      sub_group_broadcast(other_sums + other_sum, PAN_GS_SUBGROUP_SIZE - 1);

   return (uint2)(base + sg, reduction);
}

/* poly_prefix_sum() on top of the 16-wide scan, workgroup PAN_GS_WG_SIZE */
static inline void
pan_gs_prefix_sum(local uint *scratch, global uint *buffer, uint len,
                  uint words, uint word)
{
   uint tid = cl_local_id.x;

   /* Main loop: complete workgroups processing multiple values at once */
   uint i, count = 0;
   uint len_remainder = len % PAN_GS_WG_SIZE;
   uint len_rounded_down = len - len_remainder;

   for (i = tid; i < len_rounded_down; i += PAN_GS_WG_SIZE) {
      global uint *ptr = &buffer[(i * words) + word];
      uint value = *ptr;
      uint2 sums = pan_gs_work_group_scan_inclusive_add(value, scratch);

      *ptr = count + sums[0];
      count += sums[1];
   }

   /* The last iteration is special since we won't have a full workgroup
    * unless the length is divisible by the workgroup size, and we don't
    * advance count.
    */
   global uint *ptr = &buffer[(i * words) + word];
   uint value = (tid < len_remainder) ? *ptr : 0;
   uint scan = pan_gs_work_group_scan_inclusive_add(value, scratch)[0];

   if (tid < len_remainder) {
      *ptr = count + scan;
   }
}

/* Inclusive prefix sum of one count word per workgroup (grid x = words) */
KERNEL(PAN_GS_WG_SIZE)
panlib_gs_prefix_sum(constant struct poly_geometry_params *p)
{
   assert(get_sub_group_size() == PAN_GS_SUBGROUP_SIZE);

   local uint scratch[PAN_GS_SUBGROUP_SIZE];
   pan_gs_prefix_sum(scratch, p->count_buffer, p->input_primitives,
                     p->count_buffer_stride / 4, cl_group_id.x);
}

#endif
