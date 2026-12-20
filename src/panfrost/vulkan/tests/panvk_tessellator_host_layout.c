/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按 src/poly 的真头填布局表，供 panvk_tessellator_host_test 与替身头比较
 * （原因见 panvk_tessellator_host_layout.h）。单测的包含路径里替身目录排在最前面，
 * 这里用相对本文件的路径包含真头，不经过包含路径。
 */
// 文档：VK-GTS-TESS

#include <stddef.h>

#include "../../../poly/geometry.h"
#include "../../../poly/tessellator.h"

#include "panvk_tessellator_host_layout.h"

void
host_poly_real_layout(struct host_poly_layout *out)
{
   unsigned i = 0;

   out->partitioning_fractional_odd = POLY_TESS_PARTITIONING_FRACTIONAL_ODD;
   out->partitioning_fractional_even = POLY_TESS_PARTITIONING_FRACTIONAL_EVEN;
   out->partitioning_integer = POLY_TESS_PARTITIONING_INTEGER;
   out->mode_count = POLY_TESS_MODE_COUNT;
   out->mode_with_counts = POLY_TESS_MODE_WITH_COUNTS;
   out->patch_id_stride = POLY_TES_PATCH_ID_STRIDE;
   out->point_size = sizeof(struct poly_tess_point);
   out->point_u = offsetof(struct poly_tess_point, u);
   out->point_v = offsetof(struct poly_tess_point, v);
   out->heap_base = offsetof(struct poly_heap, base);
   out->heap_bottom = offsetof(struct poly_heap, bottom);
   out->heap_size = offsetof(struct poly_heap, size);
#define HOST_POLY_REAL_OFFSET(name)                                            \
   out->params_offset[i++] = offsetof(struct poly_tess_params, name);
   HOST_POLY_TESS_PARAMS_FIELDS(HOST_POLY_REAL_OFFSET)
#undef HOST_POLY_REAL_OFFSET
}
