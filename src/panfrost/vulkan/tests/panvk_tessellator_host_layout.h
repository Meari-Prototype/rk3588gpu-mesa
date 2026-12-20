/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_tessellator_host_test 的替身头（tests/poly_host/）与真头
 * （src/poly/tessellator.h、src/poly/geometry.h）的布局核对。
 *
 * 两份头的结构体同名，不能在同一个编译单元里一起包含。真头由
 * panvk_tessellator_host_layout.c 单独包含（主机上的写法：DEVICE() 指针字段是
 * uint64_t），替身由单测本身包含；两边各按同一张字段表填一份 host_poly_layout，单测
 * 逐项比较。只在 x64 主机上运行：那里的主机指针与 uint64_t 都是 8 字节，字段偏移应当
 * 逐项相同。
 */
// 文档：VK-GTS-TESS

#pragma once

#include <stdint.h>

/* poly_tess_params 的字段表，次序照 src/poly/tessellator.h */
#define HOST_POLY_TESS_PARAMS_FIELDS(X)                                        \
   X(heap)                                                                     \
   X(patch_coord_buffer)                                                       \
   X(coord_allocs)                                                             \
   X(out_draws)                                                                \
   X(tcs_buffer)                                                               \
   X(counts)                                                                   \
   X(index_buffer)                                                             \
   X(statistic)                                                                \
   X(tcs_per_vertex_outputs)                                                   \
   X(tess_level_outer_default)                                                 \
   X(tess_level_inner_default)                                                 \
   X(input_patch_size)                                                         \
   X(output_patch_size)                                                        \
   X(tcs_patch_constants)                                                      \
   X(patches_per_instance)                                                     \
   X(tcs_stride_el)                                                            \
   X(nr_patches)                                                               \
   X(partitioning)                                                             \
   X(points_mode)                                                              \
   X(isolines)                                                                 \
   X(ccw)                                                                      \
   X(flip_v)

#define HOST_POLY_FIELD_COUNT_ONE(name) +1
enum {
   HOST_POLY_TESS_PARAMS_FIELD_COUNT = 0 HOST_POLY_TESS_PARAMS_FIELDS(HOST_POLY_FIELD_COUNT_ONE),
};

struct host_poly_layout {
   uint32_t partitioning_fractional_odd;
   uint32_t partitioning_fractional_even;
   uint32_t partitioning_integer;
   uint32_t mode_count;
   uint32_t mode_with_counts;
   uint32_t patch_id_stride;
   uint32_t point_size;
   uint32_t point_u;
   uint32_t point_v;
   uint32_t heap_base;
   uint32_t heap_bottom;
   uint32_t heap_size;
   uint32_t params_offset[HOST_POLY_TESS_PARAMS_FIELD_COUNT];
};

/* 按真头填（panvk_tessellator_host_layout.c） */
void host_poly_real_layout(struct host_poly_layout *out);
