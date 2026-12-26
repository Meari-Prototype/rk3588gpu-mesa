/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-GEOM、VK-GTS-TESS、VK-GTS-MESH、VK-GTS-STATS
 */

/* panvk_vX_cmd_gs.c 拆出的各实现文件（cmd_gs / cmd_tess / cmd_gs_bind /
 * cmd_gs_trace / cmd_xfb）共用的内部头；不对外暴露，不进 panvk_cmd_gs.h。 */

#ifndef PANVK_CMD_GS_PRIV_H
#define PANVK_CMD_GS_PRIV_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "compiler/shader_enums.h"

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_gs.h"

struct panvk_cmd_buffer;
struct panvk_draw_info;
struct panvk_gs_direct_draw;
struct panvk_gs_direct_params;
struct panvk_shader;
struct panvk_shader_variant;
struct poly_gs_info;

static inline struct cs_builder *
get_vt_builder(struct panvk_cmd_buffer *cmdbuf)
{
   return panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
}

void panvk_per_arch(gs_params_set_xfb_trace)(
   struct panvk_gs_direct_params *params, struct panvk_cmd_buffer *cmdbuf,
   const struct poly_gs_info *gsi, const void *gp_cpu,
   uint32_t input_primitives, bool dynamic);

uint32_t panvk_per_arch(gs_params_set_polygon_mode_trace)(
   struct panvk_gs_direct_params *params, struct panvk_cmd_buffer *cmdbuf,
   const struct panvk_gs_direct_draw *in, const struct poly_gs_info *gsi,
   const void *vs_out_cpu, const void *indices_cpu, uint64_t indices_gpu);

void panvk_per_arch(tess_prims_generated_query)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *tcs,
   const struct panvk_shader *tes, uint64_t out_draws);

enum mesa_prim panvk_per_arch(tess_gs_input_prim)(
   const struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *tes);

bool panvk_per_arch(cmd_launch_sw_vs)(struct panvk_cmd_buffer *cmdbuf,
                                      const struct panvk_shader_variant *sw,
                                      uint64_t res_table,
                                      const struct panvk_draw_info *draw);

#endif
