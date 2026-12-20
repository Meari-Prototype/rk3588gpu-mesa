/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 在主机上编译 src/poly/cl/tessellator.h 用的替身头（只给
 * panvk_tessellator_host_test 用）。
 *
 * src/poly/cl/tessellator.h 按 OpenCL C 写，开头包含 "poly/geometry.h" 与
 * "poly/tessellator.h"。主机上那两份头的 DEVICE() 指针字段展开成 uint64_t，细分器
 * 代码里的 p->heap->base、p->counts[i] 编不过。单测把本目录排在包含路径的最前面，
 * 这两个名字解析到这里的替身：结构体的字段名与次序照 src/poly/tessellator.h 的
 * poly_tess_params，指针字段换成主机指针；细分器只读写其中的 heap、coord_allocs、
 * tcs_buffer、tcs_stride_el、counts、index_buffer、statistic、partitioning 与
 * points_mode。src/poly 本身不改。枚举值与字段偏移由单测的 test_layout 与真头逐项
 * 比较（真头在 panvk_tessellator_host_layout.c 里单独包含），两边不一致时单测失败。
 */
// 文档：VK-GTS-TESS

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "poly/geometry.h"

enum poly_tess_partitioning {
   POLY_TESS_PARTITIONING_FRACTIONAL_ODD,
   POLY_TESS_PARTITIONING_FRACTIONAL_EVEN,
   POLY_TESS_PARTITIONING_INTEGER,
};

enum poly_tess_mode {
   POLY_TESS_MODE_COUNT,
   POLY_TESS_MODE_WITH_COUNTS,
};

struct poly_tess_point {
   uint32_t u;
   uint32_t v;
};

struct poly_tess_params {
   struct poly_heap *heap;
   struct poly_tess_point *patch_coord_buffer;
   uint32_t *coord_allocs;
   uint32_t *out_draws;
   float *tcs_buffer;
   uint32_t *counts;
   uint32_t *index_buffer;
   uint32_t *statistic;
   uint64_t tcs_per_vertex_outputs;
   float tess_level_outer_default[4];
   float tess_level_inner_default[2];
   uint32_t input_patch_size;
   uint32_t output_patch_size;
   uint32_t tcs_patch_constants;
   uint32_t patches_per_instance;
   uint32_t tcs_stride_el;
   uint32_t nr_patches;
   enum poly_tess_partitioning partitioning;
   uint32_t points_mode;
   uint32_t isolines;
   uint32_t ccw;
   uint32_t flip_v;
};
