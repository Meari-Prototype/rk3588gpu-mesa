/*
 * Copyright 2023 Alyssa Rosenzweig
 * Copyright 2023 Valve Corporation
 * Copyright 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "compiler/libcl/libcl.h"
#include "compiler/shader_enums.h"

#pragma once

/* Swap the two non-provoking vertices in odd triangles. This generates a vertex
 * ID list with a consistent winding order.
 *
 * Holding prim and flatshade_first constant, the map : [0, 1, 2] -> [0, 1, 2]
 * is its own inverse. It is hence used both vertex fetch and transform
 * feedback.
 */
static inline uint32_t
poly_map_vertex_in_tri_strip(uint32_t prim, uint32_t vert, bool flatshade_first)
{
   unsigned pv = flatshade_first ? 0 : 2;

   bool even = (prim & 1) == 0;
   bool provoking = vert == pv;

   return (provoking || even) ? vert : ((3 - pv) - vert);
}

/* 拓扑 mode 的第 prim 个图元（带在一个重启段内从 0 计）的顶点是不是被
 * poly_map_vertex_in_tri_strip 对调过：只有三角形带的奇数号三角形是。
 *
 * 带展开成列表以后，这一位从展开结果里看不出来（列表的图元号是跨重启段连续
 * 计的，与段内的奇偶无关）。要按应用给出的顶点序处理图元的使用者（线框的线带
 * 与方向有关）让展开一方按本函数另存一份标志。 */
static inline bool
poly_tri_strip_prim_swapped(enum mesa_prim mode, uint32_t prim)
{
   return mode == MESA_PRIM_TRIANGLE_STRIP && (prim & 1) != 0;
}

/* 展开内核另存对调标志时，展开后第 prim 个图元的标志字节的地址。index_buffer 是
 * 展开后索引区的起点。
 *
 * 标志区紧贴在索引区之前，倒着放：读标志的一方（几何着色器）只知道索引区的
 * 起点（struct poly_vertex_params 的 index_buffer），不知道标志区有多长。写的
 * 一方为每个可能的输出图元留一个字节；读的一方要保证 prim 小于图元数。 */
static inline uint64_t
poly_unrolled_swapped_flag_address(uint64_t index_buffer, uint32_t prim)
{
   return index_buffer - 1 - prim;
}

static inline uint32_t
poly_vertex_id_for_line_loop(uint32_t prim, uint32_t vert, uint32_t num_prims)
{
   /* (0, 1), (1, 2), (2, 0) */
   if (prim == (num_prims - 1) && vert == 1)
      return 0;
   else
      return prim + vert;
}

static inline uint32_t
poly_vertex_id_for_tri_fan(uint32_t prim, uint32_t vert, bool flatshade_first)
{
   /* Vulkan spec section 20.1.7 gives (i + 1, i + 2, 0) for a provoking
    * first. OpenGL instead wants (0, i + 1, i + 2) with a provoking last.
    * Piglit clipflat expects us to switch between these orders depending on
    * provoking vertex, to avoid trivializing the fan.
    *
    * Rotate accordingly.
    */
   if (flatshade_first) {
      vert = (vert == 2) ? 0 : (vert + 1);
   }

   /* The simpler form assuming last is provoking. */
   return (vert == 0) ? 0 : prim + vert;
}

static inline uint32_t
poly_vertex_id_for_tri_strip_adj(uint32_t prim, uint32_t vert,
                                 uint32_t num_prims, bool flatshade_first)
{
   /* See Vulkan spec section 20.1.11 "Triangle Strips With Adjancency".
    *
    * There are different cases for first/middle/last/only primitives and for
    * odd/even primitives.  Determine which case we're in.
    */
   bool last = prim == (num_prims - 1);
   bool first = prim == 0;
   bool even = (prim & 1) == 0;
   bool even_or_first = even || first;

   /* When the last vertex is provoking, we rotate the primitives
    * accordingly. This seems required for OpenGL.
    */
   if (!flatshade_first && !even_or_first) {
      vert = (vert + 4u) % 6u;
   }

   /* Offsets per the spec. The spec lists 6 cases with 6 offsets. Luckily,
    * there are lots of patterns we can exploit, avoiding a full 6x6 LUT.
    *
    * Here we assume the first vertex is provoking, the Vulkan default.
    */
   uint32_t offsets[6] = {
      0,
      first ? 1 : (even ? -2 : 3),
      even_or_first ? 2 : 4,
      last ? 5 : 6,
      even_or_first ? 4 : 2,
      even_or_first ? 3 : -2,
   };

   /* Ensure NIR can see thru the local array */
   uint32_t offset = 0;
   for (uint32_t i = 1; i < 6; ++i) {
      if (i == vert)
         offset = offsets[i];
   }

   /* Finally add to the base of the primitive */
   return (prim * 2) + offset;
}

static inline uint32_t
poly_vertex_id_for_topology(enum mesa_prim mode, bool flatshade_first,
                            uint32_t prim, uint32_t vert, uint32_t num_prims)
{
   switch (mode) {
   case MESA_PRIM_POINTS:
   case MESA_PRIM_LINES:
   case MESA_PRIM_TRIANGLES:
   case MESA_PRIM_LINES_ADJACENCY:
   case MESA_PRIM_TRIANGLES_ADJACENCY:
      /* Regular primitive: every N vertices defines a primitive */
      return (prim * mesa_vertices_per_prim(mode)) + vert;

   case MESA_PRIM_LINE_LOOP:
      return poly_vertex_id_for_line_loop(prim, vert, num_prims);

   case MESA_PRIM_LINE_STRIP:
   case MESA_PRIM_LINE_STRIP_ADJACENCY:
      /* (i, i + 1) or (i, ..., i + 3) */
      return prim + vert;

   case MESA_PRIM_TRIANGLE_STRIP: {
      /* Order depends on the provoking vert.
       *
       * First: (0, 1, 2), (1, 3, 2), (2, 3, 4).
       * Last:  (0, 1, 2), (2, 1, 3), (2, 3, 4).
       *
       * Pull the (maybe swapped) vert from the corresponding primitive
       */
      return prim + poly_map_vertex_in_tri_strip(prim, vert, flatshade_first);
   }

   case MESA_PRIM_TRIANGLE_FAN:
      return poly_vertex_id_for_tri_fan(prim, vert, flatshade_first);

   case MESA_PRIM_TRIANGLE_STRIP_ADJACENCY:
      return poly_vertex_id_for_tri_strip_adj(prim, vert, num_prims,
                                              flatshade_first);

   default:
      return 0;
   }
}

#ifndef __OPENCL_VERSION__

/*
 * rk3588gpu-win：poly_unroll_restart()（poly/cl/restart.h）的 CPU 版。把条带拓扑的索引表
 * 在重启索引处切开，再写列表拓扑的顶点表：每个输出图元取 mesa_vertices_per_prim(mode)
 * 个连续项，逐顶点映射与 CL 内核（poly_vertex_id_for_topology）相同。没有图元跨过重启，
 * 不足一个图元的段不产出。
 *
 * out 要有 mesa_vertices_per_prim(mode) × count 项的空间。返回写出的图元数。
 *
 * swapped 不为 NULL 时，另为每个输出图元写一个字节：该图元的顶点被
 * poly_map_vertex_in_tri_strip 对调过时为 1，否则为 0（poly_tri_strip_prim_swapped，
 * 段内的图元号在每个重启之后从 0 重新计）。swapped 要有 count 个字节。
 */
static inline unsigned
poly_unroll_restart_swapped_cpu(enum mesa_prim mode, bool flatshade_first,
                                const uint32_t *in, unsigned count,
                                bool primitive_restart, uint32_t restart_index,
                                uint32_t *out, uint8_t *swapped)
{
   const unsigned per_prim = mesa_vertices_per_prim(mode);
   unsigned out_prims = 0;
   unsigned needle = 0;

   while (needle < count) {
      unsigned end = needle;

      while (end < count && !(primitive_restart && in[end] == restart_index))
         end++;

      unsigned subprims = u_decomposed_prims_for_vertices(mode, end - needle);

      for (unsigned i = 0; i < subprims; i++) {
         for (unsigned v = 0; v < per_prim; v++) {
            unsigned id =
               poly_vertex_id_for_topology(mode, flatshade_first, i, v, subprims);

            out[(out_prims + i) * per_prim + v] = in[needle + id];
         }

         if (swapped)
            swapped[out_prims + i] = poly_tri_strip_prim_swapped(mode, i);
      }

      out_prims += subprims;
      needle = end + 1;
   }

   return out_prims;
}

static inline unsigned
poly_unroll_restart_cpu(enum mesa_prim mode, bool flatshade_first,
                        const uint32_t *in, unsigned count,
                        bool primitive_restart, uint32_t restart_index,
                        uint32_t *out)
{
   return poly_unroll_restart_swapped_cpu(mode, flatshade_first, in, count,
                                          primitive_restart, restart_index,
                                          out, NULL);
}

#endif /* __OPENCL_VERSION__ */
