/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_cmdstream.c 与按架构编的 pan_cmdstream_gs.c、pan_cmdstream_tess.c 之间的声明（拆分方案 v2 #24）。
 * 三个文件都包含它；它只有声明、别名与线框光栅遍的小结构。三个文件进同一个按架构的静态库，
 * v10/v12/v13 的库又链进同一个 DLL，所以跨文件的名字一律经下面的别名带架构后缀（GENX），
 * 定义与调用点照写原名（gw code 按原名照样查得到定义）。上游 static 不去 static、不改名，
 * 给两个新文件用的是 pan_cmdstream.c 末尾的 <名字>_shim 垫片。
 */
// 文档：D3D-GSSO、D11-TESS-CHAIN

#ifndef PAN_CMDSTREAM_PRIV_H
#define PAN_CMDSTREAM_PRIV_H

#ifndef PAN_ARCH
#error "pan_cmdstream_priv.h is per-arch: include it from a PAN_ARCH translation unit"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "compiler/shader_enums.h" /* enum mesa_prim、mesa_shader_stage */
#include "genxml/gen_macros.h"     /* GENX */
#include "pan_sidefx.h"            /* enum pan_draw_gs_route、enum pan_wireframe_passes */
#include "pan_tess_stats.h"        /* enum pan_ia_stats_path */

/* 导出名带架构后缀（panfrost_tess_draw_vbo -> panfrost_tess_draw_vbo_v10 等） */
#define panfrost_set_base_instance GENX(panfrost_set_base_instance)
#define panfrost_batch_empty_fb_rast_range GENX(panfrost_batch_empty_fb_rast_range)
#define panfrost_indirect_command GENX(panfrost_indirect_command)
#define panfrost_wireframe_triangles GENX(panfrost_wireframe_triangles)
#define panfrost_app_gs_rasterizes_triangles GENX(panfrost_app_gs_rasterizes_triangles)
#define panfrost_wireframe_drawn_filled GENX(panfrost_wireframe_drawn_filled)
#define panfrost_wireframe_rerun GENX(panfrost_wireframe_rerun)
#define panfrost_wireframe_raster_begin GENX(panfrost_wireframe_raster_begin)
#define panfrost_wireframe_raster_end GENX(panfrost_wireframe_raster_end)
#define panfrost_gs_dispatch_chain GENX(panfrost_gs_dispatch_chain)
#define panfrost_prerast_side_effects GENX(panfrost_prerast_side_effects)
#define panfrost_gs_bound_draw GENX(panfrost_gs_bound_draw)
#define panfrost_gs_route_draw GENX(panfrost_gs_route_draw)
#define panfrost_ia_stats GENX(panfrost_ia_stats)
#define panfrost_ia_stats_active GENX(panfrost_ia_stats_active)
#define panfrost_draw_indirect_fallback GENX(panfrost_draw_indirect_fallback)
#define panfrost_tess_draw_vbo GENX(panfrost_tess_draw_vbo)
#define panfrost_emit_compute_shader_meta_shim GENX(panfrost_emit_compute_shader_meta_shim)
#define panfrost_emit_images_shim GENX(panfrost_emit_images_shim)
#define panfrost_emit_ssbos_shim GENX(panfrost_emit_ssbos_shim)
#define panfrost_emit_const_buf_shim GENX(panfrost_emit_const_buf_shim)
#define panfrost_emit_texture_descriptors_shim GENX(panfrost_emit_texture_descriptors_shim)
#define panfrost_emit_sampler_descriptors_shim GENX(panfrost_emit_sampler_descriptors_shim)
#define panfrost_update_shader_state_shim GENX(panfrost_update_shader_state_shim)
#define panfrost_update_state_3d_shim GENX(panfrost_update_state_3d_shim)
#define panfrost_increase_vertex_count_shim GENX(panfrost_increase_vertex_count_shim)
#define panfrost_update_active_prim_shim GENX(panfrost_update_active_prim_shim)
#define prepare_draw_shim GENX(prepare_draw_shim)

struct panfrost_batch;
struct panfrost_context;
struct panfrost_gs_plan;
struct panfrost_query;
struct panfrost_uncompiled_shader;
struct pipe_context;
struct pipe_draw_indirect_info;
struct pipe_draw_info;
struct pipe_draw_start_count_bias;

/* 线框光栅遍：管线统计查询先摘下（统计由捕获遍记，两遍画时才摘；一遍画时照记），
 * 画完挂回 */
struct panfrost_wireframe_raster {
   struct panfrost_query *stats;
   bool muted;
};

/* pan_cmdstream.c 去掉 static 的自有函数：被搬代码调的三个、线框一组（Tess 段与 panfrost_draw_vbo 共用） */
void
panfrost_set_base_instance(struct panfrost_context *ctx, unsigned base_instance);
#if PAN_ARCH >= 10
void
panfrost_batch_empty_fb_rast_range(struct panfrost_batch *batch);
#endif
uint64_t
panfrost_indirect_command(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info,
                          const struct pipe_draw_indirect_info *indirect);
bool
panfrost_wireframe_triangles(const struct panfrost_context *ctx,
                             enum mesa_prim reduced);
bool
panfrost_app_gs_rasterizes_triangles(const struct panfrost_context *ctx);
void
panfrost_wireframe_drawn_filled(const struct panfrost_context *ctx,
                                const struct pipe_draw_info *info,
                                unsigned count);
void
panfrost_wireframe_rerun(const struct pipe_draw_info *info, unsigned count,
                         const char *stages);
struct panfrost_wireframe_raster
panfrost_wireframe_raster_begin(struct panfrost_context *ctx,
                                enum pan_wireframe_passes passes);
void
panfrost_wireframe_raster_end(struct panfrost_context *ctx,
                              const struct panfrost_wireframe_raster *r);

/* pan_cmdstream_gs.c：panfrost_draw_vbo 与 Tess 段跨文件调的 */
#if PAN_ARCH >= 10
void
panfrost_gs_dispatch_chain(struct pipe_context *pipe,
                           struct panfrost_batch *batch, unsigned drawid,
                           struct panfrost_gs_plan *plan);
bool
panfrost_prerast_side_effects(const struct panfrost_context *ctx, bool tess);
#endif
void
panfrost_gs_bound_draw(struct pipe_context *pipe,
                       struct panfrost_uncompiled_shader *gs,
                       bool polygon_mode,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect,
                       const struct pipe_draw_start_count_bias *draws,
                       unsigned num_draws);
void
panfrost_gs_route_draw(struct pipe_context *pipe, enum pan_draw_gs_route route,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect,
                       const struct pipe_draw_start_count_bias *draws,
                       unsigned num_draws);
#if PAN_ARCH >= 10
void
panfrost_ia_stats(struct panfrost_context *ctx, const struct pipe_draw_info *info,
                  const struct pipe_draw_indirect_info *indirect,
                  const struct pipe_draw_start_count_bias *draws,
                  unsigned num_draws, enum pan_ia_stats_path path);
bool
panfrost_ia_stats_active(const struct panfrost_context *ctx);
#endif
bool
panfrost_draw_indirect_fallback(struct pipe_context *pipe,
                                const struct pipe_draw_info *info,
                                unsigned drawid_offset,
                                const struct pipe_draw_indirect_info *indirect);

/* pan_cmdstream_tess.c：panfrost_draw_vbo 跨文件调的 */
void
panfrost_tess_draw_vbo(struct pipe_context *pipe,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect,
                       const struct pipe_draw_start_count_bias *draws,
                       unsigned num_draws);

/* pan_cmdstream.c 末尾给两个新文件用的上游 static 垫片 */
#if PAN_ARCH >= 10
uint64_t
panfrost_emit_compute_shader_meta_shim(struct panfrost_batch *batch,
                                       mesa_shader_stage stage);
uint64_t
panfrost_emit_images_shim(struct panfrost_batch *batch, mesa_shader_stage stage);
uint64_t
panfrost_emit_ssbos_shim(struct panfrost_batch *batch, mesa_shader_stage st);
uint64_t
panfrost_emit_const_buf_shim(struct panfrost_batch *batch,
                             mesa_shader_stage stage, unsigned *buffer_count,
                             uint64_t *push_constants, unsigned *pushed_words);
uint64_t
panfrost_emit_texture_descriptors_shim(struct panfrost_batch *batch,
                                       mesa_shader_stage stage);
uint64_t
panfrost_emit_sampler_descriptors_shim(struct panfrost_batch *batch,
                                       mesa_shader_stage stage);
void
panfrost_update_shader_state_shim(struct panfrost_batch *batch,
                                  mesa_shader_stage st);
void
panfrost_update_state_3d_shim(struct panfrost_batch *batch);
void
panfrost_increase_vertex_count_shim(struct panfrost_batch *batch, uint32_t increment);
void
panfrost_update_active_prim_shim(struct panfrost_context *ctx,
                                 const struct pipe_draw_info *info);
struct panfrost_batch *
prepare_draw_shim(struct pipe_context *pipe, const struct pipe_draw_info *info);
#endif

#endif /* PAN_CMDSTREAM_PRIV_H */
