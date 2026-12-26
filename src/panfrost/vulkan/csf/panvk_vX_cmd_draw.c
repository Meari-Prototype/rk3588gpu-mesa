/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2024 Arm Ltd.
 *
 * Derived from tu_cmd_buffer.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>

#include "panvk_cond_render.h"

/* 以下纯函数与发射函数由生产代码与主机单测（panvk_cond_render_test）共用；
 * 带上 PANVK_LAYER_PLAN_UNIT_TEST 宏时单测只编这一小段，生产编译继续编下面
 * 的全部内容。 */

/* 决定重写 TILER_FLAGS 的脏项。RENDER_STATE 必须在里面：layer_index_enable
 * 与 view_mask 依赖渲染通道的层数与视图掩码，`cmd_init_render_state` 只置
 * RENDER_STATE，切到层数不同的下一个渲染通道时着色器与管线可能没变，不能
 * 漏掉这次重写。主机单测直接展开这个宏核对每一项。 */
#define PANVK_RENDER_TILER_FLAGS_DIRTY(cmdbuf, view_pass)                      \
   (gfx_state_dirty((cmdbuf), VS) ||                                           \
    gfx_state_dirty((cmdbuf), GS) ||                                           \
    gfx_state_dirty((cmdbuf), MS) || fs_user_dirty((cmdbuf)) ||                \
    dyn_gfx_state_dirty((cmdbuf), IA_PRIMITIVE_RESTART_ENABLE) ||              \
    dyn_gfx_state_dirty((cmdbuf), IA_PRIMITIVE_TOPOLOGY) ||                    \
    dyn_gfx_state_dirty((cmdbuf), RS_DEPTH_CLAMP_ENABLE) ||                    \
    dyn_gfx_state_dirty((cmdbuf), RS_DEPTH_CLIP_ENABLE) ||                     \
    gfx_state_dirty((cmdbuf), RENDER_STATE) || (view_pass))

/* 硬件层号索引（TILER_FLAGS.layer_index_enable）是否打开。着色器不写 Layer
 * 时层号恒为 0，关闭。非分层单层帧缓冲（层数 1、无多视图）上写入的 Layer
 * 按规范忽略，也关闭，否则越界图元会被硬件丢弃。多层帧缓冲、多视图与次级
 * 命令缓冲保留层号索引：多视图的层由 view_mask 选，次级命令缓冲记录时不知道
 * 帧缓冲层数（layer_count_unknown），运行时层数由主命令缓冲写入。 */
static inline bool
panvk_render_layer_index_enabled(bool writes_layer, bool layer_count_unknown,
                                 uint32_t view_mask, uint32_t layer_count)
{
   if (!writes_layer)
      return false;
   return layer_count_unknown || view_mask != 0 || layer_count > 1;
}

#define PANVK_EMIT_PRIMS_SCRATCH_BASE 66u

/* 直接绘制图元生成查询的 CS 加法。地址与值用暂存寄存器 0..1、2；条件跳过
 * 缺省用暂存 16 号存谓词值、14 号存地址，与 0..2 不冲突。生产调用处与主机
 * 单测都走这一个函数。 */
static inline void
panvk_emit_prims_generated_direct_add(struct cs_builder *b,
                                      const struct panvk_cond_render_state *cond,
                                      struct cs_index inherit_flag,
                                      unsigned inherit_offset, uint64_t report,
                                      uint32_t prims_generated)
{
   struct cs_index addr = cs_reg64(b, PANVK_EMIT_PRIMS_SCRATCH_BASE + 0);
   struct cs_index value = cs_reg32(b, PANVK_EMIT_PRIMS_SCRATCH_BASE + 2);

   panvk_cond_render_wrap(b, cond,
                          cs_reg32(b, PANVK_EMIT_PRIMS_SCRATCH_BASE + 16),
                          cs_reg64(b, PANVK_EMIT_PRIMS_SCRATCH_BASE + 14),
                          inherit_flag, inherit_offset) {
      cs_move64_to(b, addr, report);
      cs_load32_to(b, value, addr, 0);
      cs_add32(b, value, value, prims_generated);
      cs_store32(b, value, addr, 0);
      cs_flush_stores(b);
   }
}

#ifndef PANVK_LAYER_PLAN_UNIT_TEST
#include <inttypes.h>
#include "genxml/gen_macros.h"

#include "drm-uapi/panthor_drm.h"

#include "panvk_buffer.h"
#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_kmod.h" /* 上板实验的开关查询 */
#endif
#include "util/log.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_fb_preload.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_gs_indirect.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_tess.h"
#include "panvk_cmd_tess_chain.h"
#include "panvk_cmd_tess_indirect.h"
#include "panvk_cmd_tess_params.h"
#include "panvk_cmd_ts.h"
/* rk3588gpu-win: D3D12 的强制采样数照这个头的四个纯函数填帧缓冲描述符、采样位置表与
 * 绘制描述符；取值只由 D3D12 的入口设，Vulkan 驱动那一档恒为 0。 */
#include "panvk_d3d12_core.h"
#include "panvk_device.h"
#include "panvk_draw_set_mask.h"
#include "panvk_entrypoints.h"
#include "panvk_frag_diag.h"
#include "panvk_image.h"
#include "panvk_image_view.h"
#include "panvk_instance.h"
#include "panvk_instr.h"
#include "panvk_istat.h"
#include "panvk_priv_bo.h"
#include "panvk_query_pool.h"
#include "panvk_shader.h"
#include "panvk_tess.h"
#include "panvk_tiler_oom_diag.h"
#include "panvk_tls_layout.h"
#include "panvk_tracepoints.h"
#include "panvk_view_index.h"
#include "panvk_clip_cull.h"
#include "panvk_lvout.h"
#include "panvk_polygon_mode_draw.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_sample_locations.h"
#include "panvk_viewport_array.h"

#include "pan_desc.h"
#include "pan_earlyzs.h"
#include "pan_encoder.h"
#include "pan_format.h"
#include "pan_jc.h"
#include "pan_props.h"
#include "pan_samples.h"
#include "pan_shader.h"

#include "compiler/nir/nir_xfb_info.h"
#include "util/bitscan.h"
#include "util/u_atomic.h"
#include "vk_format.h"
#include "vk_meta.h"
#include "vk_pipeline_layout.h"
#include "vk_render_pass.h"
#include "poly/geometry.h"

static_assert(PANVK_CS_REG_SCRATCH_START == PANVK_EMIT_PRIMS_SCRATCH_BASE &&
                 PANVK_COND_RENDER_VAL_SR == 16 &&
                 PANVK_COND_RENDER_ADDR_SR == 14,
              "panvk_emit_prims_generated_direct_add register constants");

static enum cs_reg_perm
provoking_vertex_fn_reg_perm_cb(struct cs_builder *b, unsigned reg)
{
   return CS_REG_RW;
}

#define PROVOKING_VERTEX_FN_MAX_SIZE 512

static size_t
generate_fn_set_fbds_provoking_vertex(struct panvk_device *dev,
                                      struct cs_buffer fn_mem, bool has_zs_ext,
                                      uint32_t rt_count,
                                      uint32_t *dump_region_size)
{
   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(dev->kmod.dev);

   struct cs_builder b;
   struct cs_builder_conf conf = {
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .reg_perm = provoking_vertex_fn_reg_perm_cb,
      .ls_sb_slot = SB_ID(LS),
   };
   cs_builder_init(&b, &conf, fn_mem);

   struct cs_function function;
   struct cs_function_ctx function_ctx = {
      .ctx_reg = cs_subqueue_ctx_reg(&b),
      .dump_addr_offset =
         offsetof(struct panvk_cs_subqueue_context, reg_dump_addr),
   };

   cs_function_def(&b, &function, function_ctx) {
      uint32_t fbd_sz = get_fbd_size(has_zs_ext, rt_count);

      /* argument passed in by the caller */
      struct cs_index fbd_count = cs_scratch_reg32(&b, 0);

      /* normal scratch regs */
      struct cs_index scratch_reg = cs_scratch_reg32(&b, 1);
      struct cs_index fbd_addr = cs_scratch_reg64(&b, 2);

      cs_add64(&b, fbd_addr, cs_sr_reg64(&b, FRAGMENT, FBD_POINTER), 0);

      cs_while(&b, MALI_CS_CONDITION_GREATER, fbd_count) {
         /* provoking_vertex flag is bit 14 of word 11 */
         unsigned offset = 11 * 4;
         cs_load32_to(&b, scratch_reg, fbd_addr, offset);
         cs_flush_loads(&b);
         cs_add32(&b, scratch_reg, scratch_reg, -(1 << 14));
         cs_store32(&b, scratch_reg, fbd_addr, offset);
         cs_flush_stores(&b);

         cs_add32(&b, fbd_count, fbd_count, -1);
         cs_add64(&b, fbd_addr, fbd_addr, fbd_sz);
      }
   }

   assert(cs_is_valid(&b));
   cs_end(&b);
   cs_builder_fini(&b);

   *dump_region_size = function.dump_size;

   return function.length * sizeof(uint64_t);
}

static uint32_t
get_fn_set_fbds_provoking_vertex_idx(bool has_zs_ext, uint32_t rt_count)
{
   assert(rt_count >= 1 && rt_count <= MAX_RTS);
   uint32_t idx = has_zs_ext * MAX_RTS + (rt_count - 1);
   assert(idx < 2 * MAX_RTS);
   return idx;
}

static uint32_t
calc_fn_set_fbds_provoking_vertex_idx(struct panvk_cmd_buffer *cmdbuf)
{
   const struct pan_fb_info *fb = &cmdbuf->state.gfx.render.fb.info;
   bool has_zs_ext = fb->zs.view.zs || fb->zs.view.s;
   uint32_t rt_count = MAX2(fb->rt_count, 1);

   return get_fn_set_fbds_provoking_vertex_idx(has_zs_ext, rt_count);
}

VkResult
panvk_per_arch(device_draw_context_init)(struct panvk_device *dev)
{
   dev->draw_ctx = vk_zalloc(&dev->vk.alloc,
            sizeof(struct panvk_device_draw_context),
            _Alignof(struct panvk_device_draw_context),
            VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (dev->draw_ctx == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const uint32_t fns_bo_size = PROVOKING_VERTEX_FN_MAX_SIZE * 2 * MAX_RTS;
   VkResult result = panvk_priv_bo_create(
      dev, fns_bo_size,
      panvk_device_adjust_internal_bo_flags(dev, PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &dev->draw_ctx->fns_bo);
   if (result != VK_SUCCESS)
      goto free_draw_ctx;

   for (uint32_t has_zs_ext = 0; has_zs_ext <= 1; has_zs_ext++) {
      for (uint32_t rt_count = 1; rt_count <= MAX_RTS; rt_count++) {
         uint32_t idx =
            get_fn_set_fbds_provoking_vertex_idx(has_zs_ext, rt_count);
         /* Check that we have calculated a fn_stride if we need it to offset
          * addresses. */
         assert(idx == 0 ||
                dev->draw_ctx->fn_set_fbds_provoking_vertex_stride != 0);
         size_t offset =
            idx * dev->draw_ctx->fn_set_fbds_provoking_vertex_stride;

         struct cs_buffer fn_mem = {
            .cpu = dev->draw_ctx->fns_bo->addr.host + offset,
            .gpu = dev->draw_ctx->fns_bo->addr.dev + offset,
            .capacity = PROVOKING_VERTEX_FN_MAX_SIZE / sizeof(uint64_t),
         };

         uint32_t dump_region_size;
         size_t fn_length =
            generate_fn_set_fbds_provoking_vertex(dev, fn_mem, has_zs_ext,
                                                  rt_count, &dump_region_size);

         /* All functions must have the same length */
         assert(idx == 0 ||
                fn_length == dev->draw_ctx->fn_set_fbds_provoking_vertex_stride);
         dev->draw_ctx->fn_set_fbds_provoking_vertex_stride = fn_length;
         dev->dump_region_size[PANVK_SUBQUEUE_VERTEX_TILER] =
            MAX2(dev->dump_region_size[PANVK_SUBQUEUE_VERTEX_TILER],
                 dump_region_size);
      }
   }

   panvk_priv_bo_flush(dev->draw_ctx->fns_bo, 0, fns_bo_size);

   return VK_SUCCESS;

free_draw_ctx:
   vk_free(&dev->vk.alloc, dev->draw_ctx);
   return result;
}

void
panvk_per_arch(device_draw_context_cleanup)(struct panvk_device *dev)
{
   panvk_priv_bo_unref(dev->draw_ctx->fns_bo);
   vk_free(&dev->vk.alloc, dev->draw_ctx);
}

/* sw_vs 为真时写软件顶点着色器那一份：逐实例属性按顶点号取，见
 * panvk_cmd_gs_params.h 的 panvk_instance_attrib_get。逐顶点属性两份相同。
 *
 * zero 为真时写"取零"的那一份（间接执行改写的槽在命令里的地址为 0 时用）：格式取
 * 补丁表按位置号给的取零格式、偏移 0、步长 0，其余字段与载入的那一份相同，读出全
 * 0。与前端把未绑定槽换成取零格式的做法相同。 */
static void
emit_vs_attrib(struct panvk_cmd_buffer *cmdbuf,
               uint32_t attrib_idx, uint32_t vb_desc_offset, bool sw_vs,
               bool zero, struct mali_attribute_packed *desc)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;
   const struct vk_vertex_attribute_state *attrib_info =
      &vi->attributes[attrib_idx];
   const struct vk_vertex_binding_state *buf_info =
      &vi->bindings[attrib_info->binding];
   const uint32_t stride = dyns->vi_binding_strides[attrib_info->binding];
   bool per_instance = buf_info->input_rate == VK_VERTEX_INPUT_RATE_INSTANCE;
   VkFormat vk_format = attrib_info->format;

   if (zero) {
      const struct panvk_d3d12_istat_desc *istat_desc =
         cmdbuf->state.istat.desc;

      /* 取零格式由前端按管线状态的属性格式给出。补丁表没有这一项时退回属性自己
       * 的格式，保证描述符有效：地址为 0 的槽仍写偏移 0、步长 0。 */
      assert(istat_desc != NULL);
      vk_format = (VkFormat)istat_desc->zero_formats[attrib_idx];
      if (vk_format == VK_FORMAT_UNDEFINED)
         vk_format = attrib_info->format;
   }

   enum pipe_format f = vk_format_to_pipe_format(vk_format);
   unsigned buf_idx = vb_desc_offset + attrib_info->binding;

   pan_pack(desc, ATTRIBUTE, cfg) {
      cfg.offset = zero ? 0u : attrib_info->offset;

      if (per_instance && !zero)
         cfg.offset += cmdbuf->state.gfx.sysvals.vs.base_instance * stride;

      cfg.format = GENX(pan_format_from_pipe_format)(f)->hw;
      cfg.table = 0;
      cfg.buffer_index = buf_idx;
      cfg.stride = zero ? 0 : stride;

      /* 逐实例属性的编码见 panvk_instance_attrib_get：硬件顶点阶段按实例号取，
       * 软件顶点着色器那一份按顶点号取（着色器把操作数换成实例号）。 */
      const struct panvk_instance_attrib inst =
         panvk_instance_attrib_get(buf_info->divisor, sw_vs);
      const enum mali_attribute_frequency inst_freq =
         inst.by_vertex_id ? MALI_ATTRIBUTE_FREQUENCY_VERTEX
                           : MALI_ATTRIBUTE_FREQUENCY_INSTANCE;

      if (!per_instance) {
         /* Per-vertex */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
         cfg.offset_enable = true;
      } else if (inst.kind == PANVK_INSTANCE_ATTRIB_SHARED) {
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         /* HW doesn't support a zero divisor, but we can achieve the same by
          * not using a divisor and setting the stride to zero */
         cfg.frequency = inst_freq;
         cfg.stride = 0;
      } else if (inst.kind == PANVK_INSTANCE_ATTRIB_EACH) {
         /* 软件顶点着色器的除数 1：与逐顶点属性同一种取法，号是实例号 */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.frequency = inst_freq;
      } else if (inst.kind == PANVK_INSTANCE_ATTRIB_POT) {
         /* Per-instance, POT divisor */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D_POT_DIVISOR;
         cfg.frequency = inst_freq;
         cfg.divisor_r = inst.divisor_r;
      } else {
         /* Per-instance, NPOT divisor */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D_NPOT_DIVISOR;
         cfg.frequency = inst_freq;
         cfg.divisor_d = pan_compute_npot_divisor(
            buf_info->divisor, &cfg.divisor_r, &cfg.divisor_e);
      }
   }
}

static bool
vs_driver_set_is_dirty(struct panvk_cmd_buffer *cmdbuf)
{
   /* rk3588gpu-win：GS/细分阶段脏时也重建，软件顶点着色器那一份驱动集只在这两种
    * 绘制路径上生成 */
   return dyn_gfx_state_dirty(cmdbuf, VI) ||
          dyn_gfx_state_dirty(cmdbuf, VI_BINDINGS_VALID) ||
          dyn_gfx_state_dirty(cmdbuf, VI_BINDING_STRIDES) ||
          gfx_state_dirty(cmdbuf, VB) || gfx_state_dirty(cmdbuf, VS) ||
          gfx_state_dirty(cmdbuf, GS) || gfx_state_dirty(cmdbuf, TCS) ||
          gfx_state_dirty(cmdbuf, TES) || gfx_state_dirty(cmdbuf, DESC_STATE);
}

/* rk3588gpu-win：这次绘制要用的几何着色器。元操作（清屏、拷贝、解析）内部绑的
 * 图形管线没有几何阶段，运行时会按 NULL 绑定，绑定处不动应用的指针。元操作的绘制
 * 走硬件顶点着色器，所以这里遇到 vk_meta 一律当作没有几何着色器。
 */
static const struct panvk_shader *
get_gs(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.gs.shader;
}

/* rk3588gpu-win：这次绘制绑定的网格着色器。元操作内部的图形管线没有网格阶段，理由同
 * get_gs：绑定处不改应用的指针，这里遇到 vk_meta 一律当作没有网格着色器。
 */
static const struct panvk_shader *
get_ms(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.ms.shader;
}

/* rk3588gpu-win：网格光栅段画的图元。网格只输出点列、线列、三角列（规范没有带），
 * 布局按每图元顶点数记下是哪种，这里换回 mesa_prim 供 TILER_FLAGS 的 draw_mode、
 * 点与线的判定共用。只在绑了网格着色器时调用。
 */
static enum mesa_prim
mesh_output_prim(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *ms = get_ms(cmdbuf);

   assert(ms != NULL);

   switch (ms->mesh_layout.prim_verts) {
   case 1:
      return MESA_PRIM_POINTS;
   case 2:
      return MESA_PRIM_LINES;
   case 3:
      return MESA_PRIM_TRIANGLES;
   default:
      UNREACHABLE("Invalid mesh output primitive");
   }
}

/* rk3588gpu-win：这次绘制绑定的外壳与域着色器。元操作的内部管线没有细分阶段，
 * 理由同 get_gs。
 */
static const struct panvk_shader *
get_tcs(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.tcs.shader;
}

static const struct panvk_shader *
get_tes(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.tes.shader;
}

/* rk3588gpu-win：这次绘制的硬件顶点阶段（IDVS 的顶点着色器）写不写位置。
 *
 * 应用绑了几何着色器时是它的 rast 段（自己写位置；多边形模式变体的 rast 段写的
 * 是换法之后的位置，应用不写位置时不编变体）；有细分时是域着色器的硬件变体；
 * 绑了网格着色器时是网格的光栅段（每个图元都写位置，无效的图元写裁剪空间之外的
 * 位置）。其余是顶点着色器。内部两种几何着色器（直通与多边形模式）只搬源阶段的
 * 位置，源阶段不写时它们搬的是未写的槽，因此按源阶段判。
 *
 * 不写位置时图元的位置是未定义值。这时不画 rast：画出来的是未定义图元，而且 tiler
 * 可能一个 tile 都不写回，帧缓冲保持分配时的内容而不是清屏色。改发一次全屏屏障
 * 绘制（cmd_fb_barrier）让 tiler 覆盖整个渲染区域，各 tile 按帧缓冲描述符的清屏位
 * 清成清屏色并写回。副作用不在这里：它在派发链第一步的软件变体里，与这一位无关。
 */
static bool
pre_raster_writes_position(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);

   if (ms != NULL) {
      return panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_RAST)
                ->info.outputs_written &
             BITFIELD64_BIT(VARYING_SLOT_POS);
   }

   if (gs != NULL && !gs->is_passthrough) {
      return panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_RAST)
                ->info.outputs_written &
             BITFIELD64_BIT(VARYING_SLOT_POS);
   }

   if (tes != NULL) {
      return panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW)
                ->info.outputs_written &
             BITFIELD64_BIT(VARYING_SLOT_POS);
   }

   if (cmdbuf->state.gfx.vs.shader != NULL) {
      return panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader)
                ->info.outputs_written &
             BITFIELD64_BIT(VARYING_SLOT_POS);
   }

   /* 没有顶点着色器：这次绘制本来就不画图元，按原样走。 */
   return true;
}

/* 有细分时硬件绘制的是细分器给出的图元，与应用的输入拓扑（补丁列表）无关。
 * 判据与细分接几何着色器时的几何链输入图元共用
 * cmd_tess_output_prim（csf/panvk_vX_cmd_gs.c）。只在绑了域着色器时调用。
 */
static enum mesa_prim
tess_output_prim(const struct panvk_cmd_buffer *cmdbuf)
{
   return panvk_per_arch(cmd_tess_output_prim)(get_tcs(cmdbuf),
                                              get_tes(cmdbuf));
}

/* rk3588gpu-win：硬件顶点阶段实际运行哪一段。绑了网格着色器时是网格的光栅段：
 * 它按顶点号从输出槽取值、写位置与 varying，直接向片段阶段写输出。有几何着色器时
 * 是 rast 段：它逐个输出顶点重运行几何着色器。有细分、没有几何着色器时是域着色器的
 * 硬件变体：细分器写出每个域点的索引，IDVS 按索引画。其余绘制用顶点着色器的硬件
 * 变体。四者的顶点属性、SPD、资源表、推常量都取那一段。
 */
static const struct panvk_shader_variant *
get_vs_variant(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);

   if (ms)
      return panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_RAST);

   if (gs)
      return panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_RAST);

   if (tes)
      return panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW);

   return panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader);
}

/* rk3588gpu-win：这次绘制画的是否点图元。有几何着色器时硬件绘制的是 GS 输出
 * 的图元，与输入拓扑无关。gs_info.mode 是 mesa_prim，输入是 VkPrimitiveTopology，
 * 两个枚举不能混用，分开比较。
 *
 * rk3588gpu-win：有细分时画的是细分器给的图元，同样与应用的输入拓扑无关（应用给的是
 * 补丁列表）。点模式画点，等值线画线，其余按三角形。
 *
 * rk3588gpu-win：绑了网格着色器时画的是光栅段的图元，取网格的输出拓扑。网格管线没有
 * 输入拓扑，应用设的 ia.primitive_topology 与这次绘制无关。
 */
static bool
is_points_primitive(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);

   if (ms)
      return mesh_output_prim(cmdbuf) == MESA_PRIM_POINTS;

   if (gs)
      return gs->gs_info.mode == MESA_PRIM_POINTS;

   if (tes) {
      const struct panvk_shader *tcs = get_tcs(cmdbuf);
      const struct panvk_tess_info info = panvk_tess_info_merge(
         tcs ? tcs->tess_info : (struct panvk_tess_info){0}, tes->tess_info);

      return info.points;
   }

   return cmdbuf->vk.dynamic_graphics_state.ia.primitive_topology ==
          VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
}

/* 间接执行改写的槽上的属性：属性描述符按管线状态另打包一份"取零"的（格式取补丁
 * 表按位置号给的取零格式、偏移 0、步长 0），录补丁时只写它的字 0 与字 2。除数为
 * 0 的逐实例属性在命令里的步长不用，写 0。 */
static void
prepare_vs_vb_patch(struct panvk_cmd_buffer *cmdbuf,
                    const struct vk_vertex_input_state *vi,
                    uint32_t vb_offset, struct panvk_istat_vb_patch *patch)
{
   const struct panvk_istat_state *istat = &cmdbuf->state.istat;

   memset(patch, 0, sizeof(*patch));

   if (!panvk_istat_vb_patch_needed(istat))
      return;

   u_foreach_bit(i, vi->attributes_valid) {
      const uint32_t binding = vi->attributes[i].binding;
      const struct vk_vertex_binding_state *buf_info = &vi->bindings[binding];
      struct mali_attribute_packed zero_desc;

      if (!panvk_istat_vb_slot_changed(istat, binding))
         continue;

      /* 取零的那一份按硬件顶点阶段（sw_vs 假）打包：逐实例属性的频率因此是
       * INSTANCE，软件顶点着色器那一份也用这一份的字 0 与字 2。两者读到的值相同：
       * 地址为 0 的槽指向设备级全零缓冲，步长与偏移都是 0，每个顶点与每个实例读
       * 的都是那 64 字节里的同一项，频率位改不了读出的值。 */
      emit_vs_attrib(cmdbuf, i, vb_offset, false, true, &zero_desc);
      patch->attrib_mask |= BITFIELD_BIT(i);
      patch->attrib_slot[i] = binding;
      patch->attrib_zero_word0[i] = zero_desc.opaque[0];
      patch->attrib_stride_zero[i] =
         buf_info->input_rate == VK_VERTEX_INPUT_RATE_INSTANCE &&
         buf_info->divisor == 0;
   }
}

/* 给一份驱动集录一遍顶点缓冲的补丁。五个暂存寄存器在这里都不承载别的值：6、7 号
 * 存载入的数据与步长，4 号（64 位）存载入的缓冲地址，2 号存驱动集地址，0 号存命
 * 令地址。补丁末尾等存储完成，之后才发读这一份的作业。 */
static void
emit_istat_vb_patch_one(struct panvk_cmd_buffer *cmdbuf, struct cs_builder *b,
                        const struct panvk_istat_vb_patch *patch,
                        uint32_t vb_offset, uint64_t set_addr,
                        uint64_t zero_vb_addr)
{
   const struct panvk_istat_state *istat = &cmdbuf->state.istat;

   panvk_istat_emit_vb_patch(
      b, istat->desc, patch, vb_offset, set_addr, istat->cmd_addr, zero_vb_addr,
      istat->desc->zero_vb_size, cs_scratch_reg32(b, 6),
      cs_scratch_reg32(b, 7), cs_scratch_reg64(b, 4), cs_scratch_reg64(b, 2),
      cs_scratch_reg64(b, 0));
}

/* 间接执行的状态生效时，给这次绘制要读的每份驱动集录一遍补丁：硬件顶点着色器的
 * 那一份（间接多次绘制时每份各一遍）与软件顶点着色器的那一份（几何与细分路径上
 * 才有）。两份都要读同一条命令的缓冲。 */
static void
emit_istat_vb_patches(struct panvk_cmd_buffer *cmdbuf, struct cs_builder *b,
                      const struct panvk_istat_vb_patch *patch,
                      uint32_t vb_offset, uint32_t desc_count,
                      uint32_t repeat_count, uint64_t set_addr,
                      uint64_t sw_set_addr)
{
   const struct panvk_istat_state *istat = &cmdbuf->state.istat;
   uint64_t zero_vb_addr = 0;

   if (!panvk_istat_vb_patch_needed(istat))
      return;

   if (istat->desc->zero_vb != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(panvk_buffer, zero_buf, istat->desc->zero_vb);

      zero_vb_addr = panvk_buffer_gpu_ptr(zero_buf, 0);
   }

   for (uint32_t r = 0; r < repeat_count; r++) {
      emit_istat_vb_patch_one(
         cmdbuf, b, patch, vb_offset,
         set_addr + (uint64_t)r * desc_count * PANVK_ISTAT_DESC_SIZE,
         zero_vb_addr);
   }

   if (sw_set_addr != 0)
      emit_istat_vb_patch_one(cmdbuf, b, patch, vb_offset, sw_set_addr,
                              zero_vb_addr);
}

static VkResult
prepare_vs_driver_set(struct panvk_cmd_buffer *cmdbuf,
                      struct cs_builder *b,
                      const struct panvk_draw_info *draw)
{
   if (!vs_driver_set_is_dirty(cmdbuf))
      return VK_SUCCESS;

   /* 间接执行：起始实例修正内核刚改过本条命令那一份驱动集，派发之后重写图形状态
    * 时沿用它（见 csf/panvk_istat.h 的 keep_vs_driver_set）。资源表仍然按置脏重建，
    * 仍指向这一份。 */
   if (panvk_istat_vs_driver_set_kept(&cmdbuf->state.istat))
      return VK_SUCCESS;

   struct panvk_shader_desc_state *vs_desc_state = &cmdbuf->state.gfx.vs.desc;
   const struct panvk_shader_variant *vs =
      panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader);
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;
   uint32_t vb_count = 0;

   cmdbuf->state.gfx.vi.attribs_changing_on_base_instance = 0;
   u_foreach_bit(i, vi->attributes_valid) {
      const struct vk_vertex_binding_state *binding =
         &vi->bindings[vi->attributes[i].binding];
      const uint32_t stride =
         dyns->vi_binding_strides[vi->attributes[i].binding];
      /* 间接执行改写的槽上的逐实例属性由本条命令的起始实例修正（GPU 上的内核，
       * 见 panvk_istat_instance_offsets），不走这里的常数步长修正。 */
      const bool istat_vb =
         panvk_istat_vb_slot_changed(&cmdbuf->state.istat,
                                     vi->attributes[i].binding);

      if (!istat_vb && binding->input_rate == VK_VERTEX_INPUT_RATE_INSTANCE &&
          stride != 0) {
         cmdbuf->state.gfx.vi.attribs_changing_on_base_instance |=
            BITFIELD_BIT(i);
      }

      vb_count = MAX2(vi->attributes[i].binding + 1, vb_count);
   }

   uint32_t vb_offset = vs->desc_info.dyn_bufs.count + MAX_VS_ATTRIBS + 1;
   uint32_t desc_count = vb_offset + vb_count;
   uint32_t repeat_count = 1;

   if (draw->indirect.draw_count > 1 &&
       cmdbuf->state.gfx.vi.attribs_changing_on_base_instance != 0)
      repeat_count = draw->indirect.draw_count;

   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, repeat_count * desc_count * PANVK_DESCRIPTOR_SIZE,
      PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   for (uint32_t r = 0; r < repeat_count; r++) {
      for (uint32_t i = 0; i < MAX_VS_ATTRIBS; i++) {
         if (vi->attributes_valid & BITFIELD_BIT(i)) {
            emit_vs_attrib(cmdbuf, i, vb_offset, false, false,
                           (struct mali_attribute_packed *)(&descs[i]));
         } else {
            /* Write a NullDescriptor and rely on OOB behavior */
            pan_cast_and_pack(&descs[i], NULL_DESCRIPTOR, cfg)
               ;
         }
      }

      /* Dummy sampler always comes right after the vertex attribs. */
      pan_cast_and_pack(&descs[MAX_VS_ATTRIBS], SAMPLER, cfg) {
         cfg.clamp_integer_array_indices = false;
      }

      panvk_per_arch(cmd_fill_dyn_bufs)(
         desc_state, vs,
         (struct mali_buffer_packed *)(&descs[MAX_VS_ATTRIBS + 1]));

      for (uint32_t i = 0; i < vb_count; i++) {
         const struct panvk_attrib_buf *vb = &cmdbuf->state.gfx.vb.bufs[i];
         const bool nulldesc = (vb->address == 0 && vb->size == 0);

         if ((vi->bindings_valid & BITFIELD_BIT(i)) && !nulldesc) {
            pan_cast_and_pack(&descs[vb_offset + i], BUFFER, cfg) {
               cfg.address = vb->address;
               cfg.size = vb->size;
            }
         } else {
            /* Write a NullDescriptor and rely on OOB behavior */
            pan_cast_and_pack(&descs[vb_offset + i], NULL_DESCRIPTOR, cfg)
               ;
         }
      }

      descs += desc_count;
   }

   vs_desc_state->driver_set.dev_addr = driver_set.gpu;
   vs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;

   /* rk3588gpu-win：软件顶点着色器那一份。照抄第一份（间接多次绘制的各份只差起始实例
    * 的偏移，几何路径的间接绘制按起始实例 0 走，只用第一份），再把属性描述符按
    * 软件顶点着色器的写法重写：逐实例属性按顶点号取。 */
   struct panvk_shader_desc_state *sw_desc_state = &cmdbuf->state.gfx.vs.sw_desc;

   sw_desc_state->driver_set.dev_addr = 0;
   sw_desc_state->driver_set.size = 0;
   /* rk3588gpu-win：几何与细分两条路都要软件顶点着色器（细分时它写外壳的输入控制点） */
   if (get_gs(cmdbuf) != NULL || get_tcs(cmdbuf) != NULL) {
      const size_t set_size = (size_t)desc_count * PANVK_DESCRIPTOR_SIZE;
      struct pan_ptr sw_set = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, set_size, PANVK_DESCRIPTOR_SIZE);

      if (!sw_set.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      struct panvk_opaque_desc *sw_descs = sw_set.cpu;

      memcpy(sw_descs, driver_set.cpu, set_size);
      u_foreach_bit(i, vi->attributes_valid & BITFIELD_MASK(MAX_VS_ATTRIBS)) {
         emit_vs_attrib(cmdbuf, i, vb_offset, true, false,
                        (struct mali_attribute_packed *)(&sw_descs[i]));
      }

      sw_desc_state->driver_set.dev_addr = sw_set.gpu;
      sw_desc_state->driver_set.size = set_size;
   }

   /* 间接执行改写的槽：本条命令的缓冲地址、大小与各属性的步长在 GPU 上补进两份
    * 驱动集。两份都在 CPU 上按状态打包完毕之后才录，补丁不会改到别的绘制还要读的
    * 内存。 */
   struct panvk_istat_vb_patch vb_patch;

   prepare_vs_vb_patch(cmdbuf, vi, vb_offset, &vb_patch);
   emit_istat_vb_patches(cmdbuf, b, &vb_patch, vb_offset, desc_count,
                         repeat_count, driver_set.gpu,
                         sw_desc_state->driver_set.dev_addr);

   gfx_state_set_dirty(cmdbuf, DESC_STATE);
   return VK_SUCCESS;
}

/* rk3588gpu-win：这次绘制的 varying 缓冲固定槽掩码。与编译着色器时的判断是同
 * 一个（panvk_vX_shader.c 填 pan_compile_inputs 的那一处）：只看设备报出的能力，不看
 * 各阶段写了/读了什么，片元着色器与顶点着色器才会排出同一个布局。不打开 multiViewport
 * 时是 0，缓冲的槽号不变。见 panvk_viewport_array.h。
 *
 * rk3588gpu-win：打开 shaderClipDistance 时，裁剪距离的两个 vec4 槽也排进固定槽
 * （见 panvk_clip_cull.h）。rk3588gpu-win：打开 shaderCullDistance 时，剔除距离
 * 的两个槽（CULL_DIST0/1）与剔除插值量的两个槽（槽号 28/29）也排进固定槽，不然它们
 * 与 VAR0 同偏移。
 *
 * rk3588gpu-win：打开 fillModeNonSolid 时，多边形模式几何着色器的朝向槽
 * （VARYING_SLOT_FACE，槽号 24）也排进固定槽（见 panvk_polygon_mode_gs.h）。能力
 * 没打开时不加位，槽号不变。
 */
static uint32_t
get_fixed_varying_mask(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   return panvk_fixed_varying_mask(dev->vk.enabled_features.multiViewport) |
          panvk_clip_cull_fixed_varying_mask(
             dev->vk.enabled_features.shaderClipDistance,
             dev->vk.enabled_features.shaderCullDistance) |
          panvk_polygon_mode_fixed_varying_mask(
             dev->vk.enabled_features.fillModeNonSolid);
}

static uint32_t
get_varying_slots(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   uint32_t varying_slots = 0;

   if (fs) {
      /* v10 的 output_count/input_count 已经是一般 varying 的个数；固定槽在 varying
       * 表前部，不能再按这两个数去扫描表尾，否则全能力开启时 6 个固定槽加 1 个颜色
       * 会少算颜色那一槽。无固定槽时仍沿用旧路径的 max(output_count, input_count)。
       */
      varying_slots = panvk_varying_slot_count(
         get_fixed_varying_mask(cmdbuf), vs->info.varyings.output_count,
         fs->info.varyings.input_count);
   }

   return varying_slots;
}

static void
emit_varying_descs(const struct panvk_cmd_buffer *cmdbuf,
                   struct mali_attribute_packed *descs)
{
   uint32_t varying_slots = get_varying_slots(cmdbuf);
   /* Assumes 16 byte slots. We could do better. */
   uint32_t varying_size = varying_slots * PANVK_VARYING_SLOT_BYTES;

   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   const uint32_t fixed_mask = get_fixed_varying_mask(cmdbuf);

   for (uint32_t i = 0; i < varying_slots; i++) {
      const struct pan_shader_varying *var = &fs->info.varyings.input[i];
      /* rk3588gpu-win：固定槽（视口号）占 varying 缓冲的第 0～15 字节，槽里的值
       * 是最后一个光栅化前阶段写的视口号；顶点着色器、域着色器与几何着色器没写
       * 视口号时都补写 0（panvk_nir_init_viewport_index）。链接留
       * PIPE_FORMAT_NONE 的那一支只在 v6/v7。描述符与偏移见 panvk_viewport_array.h。
       */
      const bool fixed_slot = (fixed_mask & BITFIELD_BIT(var->location)) != 0;

      /* Skip special varyings that are not laid out in the varying buffer. */
      if (var->location < VARYING_SLOT_VAR0 && !fixed_slot)
         continue;

      pan_pack(&descs[i], ATTRIBUTE, cfg) {
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_VERTEX_PACKET;
         cfg.offset_enable = false;
         cfg.format = GENX(pan_format_from_pipe_format)(var->format)->hw;
         cfg.table = 61;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
         cfg.offset = 1024 + panvk_varying_byte_offset(var->location, fixed_mask);
         /* On v12+, the hardware-controlled buffer is at index 1 for varyings */
         cfg.buffer_index = PAN_ARCH >= 12 ? 1 : 0;
         cfg.attribute_stride = varying_size;
         cfg.packet_stride = varying_size + 16;
      }
   }
}

static VkResult
prepare_fs_driver_set(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_shader_desc_state *fs_desc_state = &cmdbuf->state.gfx.fs.desc;
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(cmdbuf->state.gfx.fs.shader);
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   /* If the shader is using LD_VAR_BUF[_IMM], we do not have to set up
    * Attribute Descriptors for varying loads. */
   const uint32_t desc_count =
      fs->desc_info.fs_varying_attr_desc_count +
      fs->desc_info.dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (desc_count && !driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (fs->desc_info.fs_varying_attr_desc_count > 0)
      emit_varying_descs(cmdbuf, (struct mali_attribute_packed *)(&descs[0]));

   /* Dummy sampler always comes right after the varyings. */
   const uint32_t sampler_idx = fs->desc_info.fs_varying_attr_desc_count;
   pan_cast_and_pack(&descs[sampler_idx], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(
      desc_state, fs,
      (struct mali_buffer_packed *)(&descs[sampler_idx + 1]));

   fs_desc_state->driver_set.dev_addr = driver_set.gpu;
   fs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   gfx_state_set_dirty(cmdbuf, DESC_STATE);
   return VK_SUCCESS;
}

/* rk3588gpu-win：几何着色器的驱动集。它没有顶点属性，也没有 varying 描述符，
 * 驱动表只有 0 号的哑采样器与紧随其后的动态缓冲。这与描述符降低时的下标一致
 * （panvk_vX_nir_lower_descriptors.c 的 create_copy_table：GEOMETRY 的哑采样器取
 * 0 号，动态缓冲从 1 号起）。
 */
static VkResult
prepare_gs_driver_set(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_shader_desc_state *gs_desc_state = &cmdbuf->state.gfx.gs.desc;
   const struct panvk_shader_variant *rast =
      panvk_shader_gs_variant(cmdbuf->state.gfx.gs.shader,
                              PANVK_GS_VARIANT_RAST);
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   const uint32_t desc_count = rast->desc_info.dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(&descs[0], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(desc_state, rast,
                                     (struct mali_buffer_packed *)(&descs[1]));

   gs_desc_state->driver_set.dev_addr = driver_set.gpu;
   gs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   return VK_SUCCESS;
}

/* rk3588gpu-win：每绘制准备几何着色器的描述符与推常量。资源表四段共用一张，
 * 只在绑定的着色器或描述符状态变了时重建；推常量四段各一份，每绘制重打包。
 *
 * rast 的那份推常量要写进 VERTEX_FAU，地址每绘制变，所以这里把顶点推常量置脏。
 */
static VkResult
prepare_gs(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *gs = get_gs(cmdbuf);

   if (!gs)
      return VK_SUCCESS;

   if (gfx_state_dirty(cmdbuf, GS) || gfx_state_dirty(cmdbuf, DESC_STATE)) {
      VkResult result = prepare_gs_driver_set(cmdbuf);
      if (result != VK_SUCCESS)
         return result;

      result = panvk_per_arch(cmd_prepare_gs_res_table)(
         cmdbuf, &cmdbuf->state.gfx.desc_state, gs,
         &cmdbuf->state.gfx.gs.desc);
      if (result != VK_SUCCESS)
         return result;
   }

   for (unsigned i = 0; i < PANVK_GS_VARIANTS; i++) {
      VkResult result = panvk_per_arch(cmd_prepare_push_uniforms)(
         cmdbuf, panvk_shader_gs_variant(gs, i), 1);
      if (result != VK_SUCCESS)
         return result;
   }

   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   return VK_SUCCESS;
}

/* rk3588gpu-win：网格光栅段的推常量每批重打包：图形 sysval 里的起始组号每批都变，命令
 * 录制在发主段之前把这一批的起始组号写进 sysval。因此不看脏位，每次绘制都打包一次；
 * 地址存在 ms.push_uniforms 的光栅段槽，prepare_push_uniforms 把它写进 VERTEX_FAU。
 *
 * 主段的推常量由命令录制在每批派发之前打包（见 csf/panvk_vX_cmd_mesh.c）；两段的
 * 资源表共用主段那一张，这里都不碰。
 */
static VkResult
prepare_ms(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *ms = get_ms(cmdbuf);

   if (!ms)
      return VK_SUCCESS;

   VkResult result = panvk_per_arch(cmd_prepare_push_uniforms)(
      cmdbuf, panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_RAST), 1);
   if (result != VK_SUCCESS)
      return result;

   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   return VK_SUCCESS;
}

/* rk3588gpu-win：外壳与域着色器的驱动集。两个阶段都没有顶点属性，也没有 varying
 * 描述符，驱动表只有 0 号的哑采样器与紧随其后的动态缓冲，与几何着色器相同
 * （描述符降低时这两个阶段的哑采样器也取 0 号，动态缓冲从 1 号起）。
 */
static VkResult
prepare_tess_driver_set(struct panvk_cmd_buffer *cmdbuf,
                        const struct panvk_shader_variant *shader,
                        struct panvk_shader_desc_state *shader_desc_state)
{
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   const uint32_t desc_count = shader->desc_info.dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(&descs[0], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(
      desc_state, shader, (struct mali_buffer_packed *)(&descs[1]));

   shader_desc_state->driver_set.dev_addr = driver_set.gpu;
   shader_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   return VK_SUCCESS;
}

/* rk3588gpu-win：每绘制准备外壳与域着色器的描述符与推常量。资源表两个阶段各一张，
 * 只在绑定的着色器或描述符状态变了时重建；推常量各变体一份，每绘制重打包
 * （sysval 里的参数缓冲与统计地址每绘制都变）。
 *
 * 域着色器的硬件变体是 IDVS 的顶点阶段，它的那份推常量要写进 VERTEX_FAU，
 * 地址每绘制变，所以这里把顶点推常量置脏。
 */
static VkResult
prepare_tess(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *tcs = get_tcs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);

   if (!tcs && !tes)
      return VK_SUCCESS;

   if (tcs && (gfx_state_dirty(cmdbuf, TCS) ||
               gfx_state_dirty(cmdbuf, DESC_STATE))) {
      VkResult result = prepare_tess_driver_set(
         cmdbuf, panvk_shader_only_variant(tcs), &cmdbuf->state.gfx.tcs.desc);
      if (result != VK_SUCCESS)
         return result;

      result = panvk_per_arch(cmd_prepare_tcs_res_table)(
         cmdbuf, &cmdbuf->state.gfx.desc_state, tcs,
         &cmdbuf->state.gfx.tcs.desc);
      if (result != VK_SUCCESS)
         return result;
   }

   if (tes && (gfx_state_dirty(cmdbuf, TES) ||
               gfx_state_dirty(cmdbuf, DESC_STATE))) {
      VkResult result = prepare_tess_driver_set(
         cmdbuf, panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW),
         &cmdbuf->state.gfx.tes.desc);
      if (result != VK_SUCCESS)
         return result;

      result = panvk_per_arch(cmd_prepare_tes_res_table)(
         cmdbuf, &cmdbuf->state.gfx.desc_state, tes,
         &cmdbuf->state.gfx.tes.desc);
      if (result != VK_SUCCESS)
         return result;
   }

   for (unsigned v = 0; tcs && v < panvk_shader_num_variants(tcs->vk.stage);
        v++) {
      VkResult result = panvk_per_arch(cmd_prepare_push_uniforms)(
         cmdbuf, &tcs->variants[v], 1);
      if (result != VK_SUCCESS)
         return result;
   }

   for (unsigned v = 0; tes && v < PANVK_TES_VARIANTS; v++) {
      VkResult result = panvk_per_arch(cmd_prepare_push_uniforms)(
         cmdbuf, &tes->variants[v], 1);
      if (result != VK_SUCCESS)
         return result;
   }

   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   return VK_SUCCESS;
}

static bool
has_depth_att(struct panvk_cmd_buffer *cmdbuf)
{
   return (cmdbuf->state.gfx.render.bound_attachments &
           MESA_VK_RP_ATTACHMENT_DEPTH_BIT) != 0;
}

static bool
has_stencil_att(struct panvk_cmd_buffer *cmdbuf)
{
   return (cmdbuf->state.gfx.render.bound_attachments &
           MESA_VK_RP_ATTACHMENT_STENCIL_BIT) != 0;
}

static bool
writes_depth(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_depth_stencil_state *ds =
      &cmdbuf->vk.dynamic_graphics_state.ds;

   return has_depth_att(cmdbuf) && ds->depth.test_enable &&
          ds->depth.write_enable && ds->depth.compare_op != VK_COMPARE_OP_NEVER;
}

static bool
writes_stencil(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_depth_stencil_state *ds =
      &cmdbuf->vk.dynamic_graphics_state.ds;

   return has_stencil_att(cmdbuf) && ds->stencil.test_enable &&
          ((ds->stencil.front.write_mask &&
            (ds->stencil.front.op.fail != VK_STENCIL_OP_KEEP ||
             ds->stencil.front.op.pass != VK_STENCIL_OP_KEEP ||
             ds->stencil.front.op.depth_fail != VK_STENCIL_OP_KEEP)) ||
           (ds->stencil.back.write_mask &&
            (ds->stencil.back.op.fail != VK_STENCIL_OP_KEEP ||
             ds->stencil.back.op.pass != VK_STENCIL_OP_KEEP ||
             ds->stencil.back.op.depth_fail != VK_STENCIL_OP_KEEP)));
}

static bool
ds_test_always_passes(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_depth_stencil_state *ds =
      &cmdbuf->vk.dynamic_graphics_state.ds;

   if (!has_depth_att(cmdbuf))
      return true;

   if (ds->depth.test_enable && ds->depth.compare_op != VK_COMPARE_OP_ALWAYS)
      return false;

   if (ds->stencil.test_enable &&
       (ds->stencil.front.op.compare != VK_COMPARE_OP_ALWAYS ||
        ds->stencil.back.op.compare != VK_COMPARE_OP_ALWAYS))
      return false;

   return true;
}

static inline enum mali_func
translate_compare_func(VkCompareOp comp)
{
   STATIC_ASSERT(VK_COMPARE_OP_NEVER == (VkCompareOp)MALI_FUNC_NEVER);
   STATIC_ASSERT(VK_COMPARE_OP_LESS == (VkCompareOp)MALI_FUNC_LESS);
   STATIC_ASSERT(VK_COMPARE_OP_EQUAL == (VkCompareOp)MALI_FUNC_EQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_LESS_OR_EQUAL == (VkCompareOp)MALI_FUNC_LEQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_GREATER == (VkCompareOp)MALI_FUNC_GREATER);
   STATIC_ASSERT(VK_COMPARE_OP_NOT_EQUAL == (VkCompareOp)MALI_FUNC_NOT_EQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_GREATER_OR_EQUAL ==
                 (VkCompareOp)MALI_FUNC_GEQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_ALWAYS == (VkCompareOp)MALI_FUNC_ALWAYS);

   return (enum mali_func)comp;
}

static enum mali_stencil_op
translate_stencil_op(VkStencilOp in)
{
   switch (in) {
   case VK_STENCIL_OP_KEEP:
      return MALI_STENCIL_OP_KEEP;
   case VK_STENCIL_OP_ZERO:
      return MALI_STENCIL_OP_ZERO;
   case VK_STENCIL_OP_REPLACE:
      return MALI_STENCIL_OP_REPLACE;
   case VK_STENCIL_OP_INCREMENT_AND_CLAMP:
      return MALI_STENCIL_OP_INCR_SAT;
   case VK_STENCIL_OP_DECREMENT_AND_CLAMP:
      return MALI_STENCIL_OP_DECR_SAT;
   case VK_STENCIL_OP_INCREMENT_AND_WRAP:
      return MALI_STENCIL_OP_INCR_WRAP;
   case VK_STENCIL_OP_DECREMENT_AND_WRAP:
      return MALI_STENCIL_OP_DECR_WRAP;
   case VK_STENCIL_OP_INVERT:
      return MALI_STENCIL_OP_INVERT;
   default:
      UNREACHABLE("Invalid stencil op");
   }
}

static enum mali_draw_mode
translate_prim_topology(VkPrimitiveTopology in)
{
   /* Test VK_PRIMITIVE_TOPOLOGY_META_RECT_LIST_MESA separately, as it's not
    * part of the VkPrimitiveTopology enum.
    */
   if (in == VK_PRIMITIVE_TOPOLOGY_META_RECT_LIST_MESA)
      return MALI_DRAW_MODE_TRIANGLES;

   switch (in) {
   case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
      return MALI_DRAW_MODE_POINTS;
   case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
      return MALI_DRAW_MODE_LINES;
   case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
      return MALI_DRAW_MODE_LINE_STRIP;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
      return MALI_DRAW_MODE_TRIANGLES;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
      return MALI_DRAW_MODE_TRIANGLE_STRIP;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:
      return MALI_DRAW_MODE_TRIANGLE_FAN;
   /* rk3588gpu-win：邻接拓扑。有应用几何着色器时 rast 按 GS 的输出拓扑画；
    * 没有应用几何着色器时，直通几何着色器把邻接图元收成线带或三角带，rast 仍按
    * GS 的输出拓扑画。正常绘制走这条真实路径，到不了这里。这一支只避免落到
    * UNREACHABLE，不保证画面：按去掉邻接后的模式画，会把 4 个顶点画成 2 条线
    * （LINE_LIST_WITH_ADJACENCY 返回 LINES）。 */
   case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
      return MALI_DRAW_MODE_LINES;
   case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
      return MALI_DRAW_MODE_LINE_STRIP;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:
      return MALI_DRAW_MODE_TRIANGLES;
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY:
      return MALI_DRAW_MODE_TRIANGLE_STRIP;
   case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
   default:
      UNREACHABLE("Invalid primitive type");
   }
}

static VkResult
update_tls(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_tls_state *state = &cmdbuf->state.tls;
   const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(cmdbuf->state.gfx.fs.shader);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   if (!cmdbuf->state.gfx.tsd) {
      if (!state->desc.gpu) {
         state->desc = panvk_cmd_alloc_desc(cmdbuf, LOCAL_STORAGE);
         if (!state->desc.gpu)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }

      cmdbuf->state.gfx.tsd = state->desc.gpu;

      cs_update_vt_ctx(b) {
#if PAN_ARCH >= 12
         cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_TSD),
                      state->desc.gpu);
         cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_TSD),
                      state->desc.gpu);
#else
         cs_move64_to(b, cs_sr_reg64(b, IDVS, TSD_0), state->desc.gpu);
#endif
      }
   }

   state->info.tls.size =
      MAX3(vs->info.tls_size, fs ? fs->info.tls_size : 0, state->info.tls.size);
   return VK_SUCCESS;
}

static enum mali_index_type
index_size_to_index_type(uint32_t size)
{
   switch (size) {
   case 0:
      return MALI_INDEX_TYPE_NONE;
   case 1:
      return MALI_INDEX_TYPE_UINT8;
   case 2:
      return MALI_INDEX_TYPE_UINT16;
   case 4:
      return MALI_INDEX_TYPE_UINT32;
   default:
      assert(!"Invalid index size");
      return MALI_INDEX_TYPE_NONE;
   }
}

static VkResult
prepare_blend(struct panvk_cmd_buffer *cmdbuf)
{
   bool dirty = dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_ONE_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, CB_LOGIC_OP_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, CB_LOGIC_OP) ||
                dyn_gfx_state_dirty(cmdbuf, CB_ATTACHMENT_COUNT) ||
                dyn_gfx_state_dirty(cmdbuf, CB_COLOR_WRITE_ENABLES) ||
                dyn_gfx_state_dirty(cmdbuf, CB_BLEND_ENABLES) ||
                dyn_gfx_state_dirty(cmdbuf, CB_BLEND_EQUATIONS) ||
                dyn_gfx_state_dirty(cmdbuf, CB_WRITE_MASKS) ||
                dyn_gfx_state_dirty(cmdbuf, CB_BLEND_CONSTANTS) ||
                dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP) ||
                fs_user_dirty(cmdbuf) || gfx_state_dirty(cmdbuf, RENDER_STATE);

   if (!dirty)
      return VK_SUCCESS;

   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   uint32_t bd_count = MAX2(cmdbuf->state.gfx.render.fb.info.rt_count, 1);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct pan_ptr ptr = panvk_cmd_alloc_desc_array(cmdbuf, bd_count, BLEND);
   struct mali_blend_packed *bds = ptr.cpu;

   if (bd_count && !ptr.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (fs) {
      panvk_per_arch(blend_emit_descs)(cmdbuf, bds);
   } else {
      for (unsigned i = 0; i < bd_count; i++) {
         pan_pack(&bds[i], BLEND, cfg) {
            cfg.enable = false;
            cfg.internal.mode = MALI_BLEND_MODE_OFF;
         }
      }
   }

   cs_update_vt_ctx(b)
      cs_move64_to(b, cs_sr_reg64(b, IDVS, BLEND_DESC), ptr.gpu | bd_count);

   return VK_SUCCESS;
}

#if PAN_ARCH >= 12
static void
prepare_vp(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const VkViewport *viewport =
      &cmdbuf->vk.dynamic_graphics_state.vp.viewports[0];
   const VkRect2D *scissor = &cmdbuf->vk.dynamic_graphics_state.vp.scissors[0];

   /* XXX: Switch scissor_array_enable to true and use array based variant
    * for future proofness */

   if (dyn_gfx_state_dirty(cmdbuf, VP_SCISSORS)) {
      struct mali_scissor_packed scissor_box;
      pan_pack(&scissor_box, SCISSOR, cfg) {
         assert(scissor->offset.x >= 0 && scissor->offset.y >= 0);

         int minx = scissor->offset.x;
         int miny = scissor->offset.y;
         int maxx = scissor->offset.x + scissor->extent.width;
         int maxy = scissor->offset.y + scissor->extent.height;

         /* Make sure we don't end up with a max < min when width/height is 0 */
         maxx = maxx > minx ? maxx - 1 : maxx;
         maxy = maxy > miny ? maxy - 1 : maxy;

         /* Clamp scissor to valid range */
         cfg.scissor_minimum_x = CLAMP(minx, 0, UINT16_MAX);
         cfg.scissor_minimum_y = CLAMP(miny, 0, UINT16_MAX);
         cfg.scissor_maximum_x = CLAMP(maxx, 0, UINT16_MAX);
         cfg.scissor_maximum_y = CLAMP(maxy, 0, UINT16_MAX);
      }

      struct mali_scissor_packed *scissor_box_ptr = &scissor_box;
      cs_move64_to(b, cs_sr_reg64(b, IDVS, SCISSOR_BOX),
                   *((uint64_t *)scissor_box_ptr));
   }

   if (dyn_gfx_state_dirty(cmdbuf, VP_VIEWPORTS) ||
       dyn_gfx_state_dirty(cmdbuf, VP_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLIP_ENABLE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLAMP_ENABLE)) {
      struct mali_viewport_packed mali_viewport;
      pan_pack(&mali_viewport, VIEWPORT, cfg) {
         /* The spec says "width must be greater than 0.0" */
         assert(viewport->width >= 0);
         int minx = (int)viewport->x;
         int maxx = (int)(viewport->x + viewport->width);

         /* Viewport height can be negative */
         int miny =
            MIN2((int)viewport->y, (int)(viewport->y + viewport->height));
         int maxy =
            MAX2((int)viewport->y, (int)(viewport->y + viewport->height));

         /* Make sure we don't end up with a max < min when width/height is 0 */
         maxx = maxx > minx ? maxx - 1 : maxx;
         maxy = maxy > miny ? maxy - 1 : maxy;

         /* Clamp viewport to valid range */
         cfg.min_x = CLAMP(minx, 0, UINT16_MAX);
         cfg.min_y = CLAMP(miny, 0, UINT16_MAX);
         cfg.max_x = CLAMP(maxx, 0, UINT16_MAX);
         cfg.max_y = CLAMP(maxy, 0, UINT16_MAX);

         float z_min, z_max;
         panvk_depth_range(&cmdbuf->state.gfx,
                           &cmdbuf->vk.dynamic_graphics_state.vp, &z_min, &z_max);
         cfg.min_depth = CLAMP(z_min, 0.0f, 1.0f);
         cfg.max_depth = CLAMP(z_max, 0.0f, 1.0f);
      }

      uint64_t *mali_viewport_ptr = (uint64_t *)&mali_viewport;
      cs_move64_to(b, cs_sr_reg64(b, IDVS, VIEWPORT_HIGH),
                   mali_viewport_ptr[0]);
      cs_move64_to(b, cs_sr_reg64(b, IDVS, VIEWPORT_LOW),
                   mali_viewport_ptr[1]);
   }
}
#else
/* rk3588gpu-win：多视口。硬件裁剪框只有一组，写各活动视口的"视口 ∩ 裁剪框"
 * 里有像素的那些框的并集，各视口自己的框留给片元着色器判；全部为空时写一格，由
 * prepare_dcd 两面剔除。深度夹取寄存器也只有一组，写所有活动视口深度范围的并集：
 * 并集不比任何一个视口自己的范围更紧，各视口范围不同时两个方向都由片元着色器按视口号
 * 再判一次，开夹取时夹、开裁剪时把范围外的片元丢弃（见 panvk_viewport_depth_state）。
 * 视口个数为 1、框里有像素时并集就是那一个视口的框。v12 起另一段代码按单个视口写
 * VIEWPORT_HIGH/LOW，多视口能力只在 v10 报，那边不动。
 */
static void
prepare_vp(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct vk_viewport_state *vp = &cmdbuf->vk.dynamic_graphics_state.vp;
   const unsigned viewport_count = MAX2(vp->viewport_count, 1);

   if (gfx_viewport_scissors_dirty(cmdbuf)) {
      struct panvk_viewport_scissor_state boxes;
      struct mali_scissor_packed scissor_box;

      /* 与片元着色器读的逐视口数组、prepare_dcd 的两面剔除取自同一份算式
       * （panvk_viewport_scissor_state）。空的框不进并集；全部为空时硬件框是一格，
       * 那一格里的覆盖由 prepare_dcd 剔除。 */
      panvk_viewport_scissor_state_init(&boxes, vp->viewports, vp->scissors,
                                        viewport_count);

      pan_pack(&scissor_box, SCISSOR, cfg) {
         cfg.scissor_minimum_x = boxes.hw_box[0];
         cfg.scissor_minimum_y = boxes.hw_box[1];
         cfg.scissor_maximum_x = boxes.hw_box[2];
         cfg.scissor_maximum_y = boxes.hw_box[3];
      }

      struct mali_scissor_packed *scissor_box_ptr = &scissor_box;
      cs_move64_to(b, cs_sr_reg64(b, IDVS, SCISSOR_BOX),
                   *((uint64_t *)scissor_box_ptr));
   }

   if (gfx_viewports_dirty(cmdbuf) ||
       dyn_gfx_state_dirty(cmdbuf, VP_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLIP_ENABLE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLAMP_ENABLE)) {
      const bool depth_clip_enable = vk_rasterization_state_depth_clip_enable(
         &cmdbuf->vk.dynamic_graphics_state.rs);
      struct panvk_viewport_depth_state ranges;

      /* 夹取寄存器写所有活动视口深度范围的并集。并集不比任何一个视口自己的范围更紧，
       * 既不会夹进本视口的范围、也不会裁掉范围外的图元；各视口范围不同时，片元着色器
       * 按视口号取所属视口的范围再判一次，开夹取时夹、开裁剪时丢弃
       * （panvk_viewport_depth_state 与 panvk_nir_lower_fs_viewport_depth_clamp），
       * 两处的算式取同一份。倒置的范围按小到大写进夹取寄存器，与只有 0 号视口时的
       * 取法一致。 */
      panvk_viewport_depth_state_init(&ranges, depth_clip_enable, vp->viewports,
                                      viewport_count);

      cs_move32_to(b, cs_sr_reg32(b, IDVS, LOW_DEPTH_CLAMP),
                   fui(ranges.union_lo));
      cs_move32_to(b, cs_sr_reg32(b, IDVS, HIGH_DEPTH_CLAMP),
                   fui(ranges.union_hi));
   }
}
#endif

#if PAN_ARCH >= 12
static inline uint64_t
get_vs_all_spd(const struct panvk_cmd_buffer *cmdbuf,
               const struct panvk_shader_variant *vs)
{
   assert(vs);
   return is_points_primitive(cmdbuf)
             ? panvk_priv_mem_dev_addr(vs->spds.all_points)
             : panvk_priv_mem_dev_addr(vs->spds.all_triangles);
}
#else
static inline uint64_t
get_vs_pos_spd(const struct panvk_cmd_buffer *cmdbuf,
               const struct panvk_shader_variant *vs)
{
   assert(vs);
   return is_points_primitive(cmdbuf)
             ? panvk_priv_mem_dev_addr(vs->spds.pos_points)
             : panvk_priv_mem_dev_addr(vs->spds.pos_triangles);
}
#endif

static void
prepare_tiler_primitive_size(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct vk_input_assembly_state *ia =
      &cmdbuf->vk.dynamic_graphics_state.ia;
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   float primitive_size;

   /* 绑定的几何着色器也决定这次画的是不是线：换管线时 VS 与 GS 的脏位一起置
    * （panvk_cmd_bind_shaders），所以这里不用单看 GS 的脏位。网格着色器同理：换管线
    * 时 MS 与 VS 的脏位一起置，画的是光栅段的输出。 */
   if (!dyn_gfx_state_dirty(cmdbuf, IA_PRIMITIVE_TOPOLOGY) &&
       !dyn_gfx_state_dirty(cmdbuf, RS_LINE_WIDTH) &&
       !gfx_state_dirty(cmdbuf, VS))
      return;

   /* From the Vulkan spec 1.3.293:
    *
    *    "If maintenance5 is enabled and a value is not written to a variable
    *    decorated with PointSize, a value of 1.0 is used as the size of
    *    points."
    *
    * If no point size is written, ensure that the size is always 1.0f.
    * On v13+, the point size default to 1.0f.
    *
    * 有几何着色器时按 rast 段的输出判。线图元按同一写法判：
    * 此前只看应用的输入拓扑，输入三角形、输出线带的绘制不写
    * 这个寄存器，v10 的线宽保持 0，整条线画不出来。
    */
   if (is_points_primitive(cmdbuf)) {
#if PAN_ARCH < 13
      const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);

      if (vs->info.vs.writes_point_size)
         return;

      primitive_size = 1.0f;
#else
      return;
#endif
   } else if (panvk_idvs_needs_line_width(
                 ms != NULL || gs != NULL || tes != NULL,
                 ms ? mesh_output_prim(cmdbuf)
                    : gs ? gs->gs_info.mode
                         : tes ? tess_output_prim(cmdbuf)
                               : MESA_PRIM_POINTS,
                 ia->primitive_topology)) {
      primitive_size = cmdbuf->vk.dynamic_graphics_state.rs.line.width;
   } else {
      return;
   }

#if PAN_ARCH >= 13
   cs_move32_to(b, cs_sr_reg32(b, IDVS, LINE_WIDTH),
                fui(primitive_size));
#else
   cs_move32_to(b, cs_sr_reg32(b, IDVS, PRIMITIVE_SIZE),
                fui(primitive_size));
#endif
}

static uint32_t
calc_enabled_layer_count(struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.render.view_mask ?
      util_bitcount(cmdbuf->state.gfx.render.view_mask) :
      cmdbuf->state.gfx.render.layer_count;
}

static uint32_t
calc_fbd_size(struct panvk_cmd_buffer *cmdbuf)
{
   const struct pan_fb_info *fb = &cmdbuf->state.gfx.render.fb.info;
   bool has_zs_ext = fb->zs.view.zs || fb->zs.view.s;
   uint32_t rt_count = MAX2(fb->rt_count, 1);

   return get_fbd_size(has_zs_ext, rt_count);
}

static uint32_t
calc_render_descs_size(struct panvk_cmd_buffer *cmdbuf)
{
   const uint32_t ir_scratch_fbd = 1;
   uint32_t fbd_count = calc_enabled_layer_count(cmdbuf) + ir_scratch_fbd;
   uint32_t td_count = DIV_ROUND_UP(cmdbuf->state.gfx.render.layer_count,
                                    MAX_LAYERS_PER_TILER_DESC);

   return (calc_fbd_size(cmdbuf) * fbd_count) +
          (td_count * pan_size(TILER_CONTEXT));
}

static void
cs_render_desc_ringbuf_reserve(struct cs_builder *b, uint32_t size)
{
   /* Make sure we don't allocate more than the ringbuf size. */
   assert(size <= RENDER_DESC_RINGBUF_SIZE);

   /* Make sure the allocation is 64-byte aligned. */
   assert(util_is_aligned(size, 64));

   struct cs_index ringbuf_sync = cs_scratch_reg64(b, 0);
   struct cs_index sz_reg = cs_scratch_reg32(b, 2);

   cs_load64_to(
      b, ringbuf_sync, cs_subqueue_ctx_reg(b),
      offsetof(struct panvk_cs_subqueue_context, render.desc_ringbuf.syncobj));

   /* Wait for the other end to release memory. */
   cs_move32_to(b, sz_reg, size - 1);
   cs_sync32_wait(b, false, MALI_CS_CONDITION_GREATER, sz_reg, ringbuf_sync);

   /* Decrement the syncobj to reflect the fact we're reserving memory. */
   cs_move32_to(b, sz_reg, -size);
   cs_sync32_add(b, false, MALI_CS_SYNC_SCOPE_CSG, sz_reg, ringbuf_sync,
                 cs_now());
}

static void
cs_render_desc_ringbuf_move_ptr(struct cs_builder *b, uint32_t size,
                                bool wrap_around)
{
   struct cs_index scratch_reg = cs_scratch_reg32(b, 0);
   /* rk3588gpu-win：环的指针按 64 位加。上游只加低 32 位，靠环的地址
    * 按两倍环大小对齐来保证不进位；地址堆移到 4 GiB 以上后高 32 位不再是 0，
    * 按 64 位加就不再依赖这条对齐。指令条数不变。 */
   struct cs_index ptr = cs_scratch_reg64(b, 2);
   struct cs_index pos = cs_scratch_reg32(b, 4);

   cs_load_to(
      b, cs_scratch_reg_tuple(b, 2, 3), cs_subqueue_ctx_reg(b),
      BITFIELD_MASK(3),
      offsetof(struct panvk_cs_subqueue_context, render.desc_ringbuf.ptr));

   /* Update the relative position and absolute address. */
   cs_add64(b, ptr, ptr, size);
   cs_add32(b, pos, pos, size);

   /* Wrap-around. */
   if (likely(wrap_around)) {
      cs_add32(b, scratch_reg, pos, -RENDER_DESC_RINGBUF_SIZE);

      cs_if(b, MALI_CS_CONDITION_GEQUAL, scratch_reg) {
         cs_add64(b, ptr, ptr, -RENDER_DESC_RINGBUF_SIZE);
         cs_add32(b, pos, pos, -RENDER_DESC_RINGBUF_SIZE);
      }
   }

   cs_store(
      b, cs_scratch_reg_tuple(b, 2, 3), cs_subqueue_ctx_reg(b),
      BITFIELD_MASK(3),
      offsetof(struct panvk_cs_subqueue_context, render.desc_ringbuf.ptr));
   cs_flush_stores(b);
}

static bool get_first_provoking_vertex(struct panvk_cmd_buffer *cmdbuf);

/* panvk_lvout.h 的层数换算与这里 tiler 描述符的切分必须同值。 */
static_assert(PANVK_LVOUT_LAYERS_PER_TD == MAX_LAYERS_PER_TILER_DESC,
              "PANVK_LVOUT_LAYERS_PER_TD != MAX_LAYERS_PER_TILER_DESC");

/* 全屏绘制（RUN_FULLSCREEN，帧缓冲屏障用）的图元标志。view_mask 选中当前 tiler
 * 描述符上的哪几层。 */
static uint32_t
fullscreen_tiler_flags(uint32_t view_mask)
{
   struct mali_primitive_flags_packed tiler_flags;
   pan_pack(&tiler_flags, PRIMITIVE_FLAGS, cfg) {
      cfg.draw_mode = MALI_DRAW_MODE_TRIANGLES;
      cfg.position_fifo_format = MALI_FIFO_FORMAT_BASIC;
      cfg.view_mask = view_mask;
   }

   return tiler_flags.opaque[0];
}

/* 把渲染通道的分层信息写进顶点与 tiler 子队列的上下文（render.layered），给不知道
 * 帧缓冲层数的次级命令缓冲在运行期读（layer_count_unknown）。多视图时 tiler 描述符
 * 只有一个，最后一个描述符的掩码就是视图掩码。用 0、1 号暂存寄存器。 */
static void
store_layered_ctx(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const uint32_t layer_count = cmdbuf->state.gfx.render.layer_count;
   const uint32_t view_mask = cmdbuf->state.gfx.render.view_mask;
   const uint32_t last_mask =
      view_mask ? view_mask : panvk_lvout_last_td_layer_mask(layer_count);

   /* 两个字一次存，必须相邻。 */
   STATIC_ASSERT(offsetof(struct panvk_cs_subqueue_context,
                          render.layered.last_td_fullscreen_flags) ==
                 offsetof(struct panvk_cs_subqueue_context,
                          render.layered.td_count) + sizeof(uint32_t));

   cs_move32_to(b, cs_scratch_reg32(b, 0), panvk_lvout_td_count(layer_count));
   cs_move32_to(b, cs_scratch_reg32(b, 1), fullscreen_tiler_flags(last_mask));
   cs_store(b, cs_scratch_reg_tuple(b, 0, 2), cs_subqueue_ctx_reg(b),
            BITFIELD_MASK(2),
            offsetof(struct panvk_cs_subqueue_context, render.layered.td_count));
}

static VkResult
get_tiler_desc(struct panvk_cmd_buffer *cmdbuf)
{
   assert(cmdbuf->state.gfx.render.invalidate_inherited_ctx ||
          !inherits_render_ctx(cmdbuf));

   if (cmdbuf->state.gfx.render.tiler)
      return VK_SUCCESS;

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   const bool tracing_enabled = PANVK_DEBUG(TRACE);
   struct pan_tiler_features tiler_features =
      pan_query_tiler_features(&phys_dev->kmod.dev->props);
   bool simul_use =
      cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
   struct pan_ptr tiler_desc = {0};
   struct mali_tiler_context_packed tiler_tmpl;
   uint32_t td_count = DIV_ROUND_UP(cmdbuf->state.gfx.render.layer_count,
                                    MAX_LAYERS_PER_TILER_DESC);

   if (!simul_use) {
      tiler_desc = panvk_cmd_alloc_desc_array(cmdbuf, td_count, TILER_CONTEXT);
      if (!tiler_desc.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   const struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;

   /* At this point, we should know sample count and the tile size should have
    * been calculated */
   assert(fbinfo->nr_samples > 0 && fbinfo->tile_size > 0);

   pan_pack(&tiler_tmpl, TILER_CONTEXT, cfg) {
      unsigned max_levels = tiler_features.max_levels;
      assert(max_levels >= 2);

      /* 一个描述符管的全部层的分块指针表要放得进一个堆块：预算按描述符的层数
       * 分摊（panvk_csf_tiler_bin_ptr_budget，依据见该处）。各描述符共用这一份
       * 掩码，按层数最多的描述符取。 */
      const uint32_t layers_in_td =
         MIN2(MAX2(cmdbuf->state.gfx.render.layer_count, 1),
              MAX_LAYERS_PER_TILER_DESC);

      cfg.hierarchy_mask = panvk_select_tiler_hierarchy_mask(
         phys_dev, &cmdbuf->state.gfx,
         panvk_csf_tiler_bin_ptr_budget(phys_dev->csf.tiler.chunk_size,
                                        layers_in_td));
      cfg.fb_width = fbinfo->width;
      cfg.fb_height = fbinfo->height;

#if PAN_ARCH >= 12
      cfg.effective_tile_size = fbinfo->tile_size;
#endif

      cfg.sample_pattern = pan_sample_pattern(fbinfo->nr_samples);

      cfg.first_provoking_vertex = get_first_provoking_vertex(cmdbuf);

      /* This will be overloaded. */
      cfg.layer_count = 1;
      cfg.layer_offset = 0;
   }

   /* When simul_use=true, the tiler descriptors are allocated from the
    * descriptor ringbuf. We set state.gfx.render.tiler to a non-NULL
    * value to satisfy the is_tiler_desc_allocated() tests, but we want
    * it to point to a faulty address so that we can easily detect if it's
    * used in the command stream/framebuffer descriptors. */
   cmdbuf->state.gfx.render.tiler =
      simul_use ? 0xdeadbeefdeadbeefull : tiler_desc.gpu;

   struct cs_index tiler_ctx_addr = cs_sr_reg64(b, IDVS, TILER_CTX);

   if (simul_use) {
      uint32_t descs_sz = calc_render_descs_size(cmdbuf);

      cs_render_desc_ringbuf_reserve(b, descs_sz);

      /* Reserve ringbuf mem. */
      cs_update_vt_ctx(b) {
         cs_load64_to(b, tiler_ctx_addr, cs_subqueue_ctx_reg(b),
                      offsetof(struct panvk_cs_subqueue_context,
                               render.desc_ringbuf.ptr));
      }

      cs_render_desc_ringbuf_move_ptr(b, descs_sz, !tracing_enabled);
   } else {
      cs_update_vt_ctx(b) {
         cs_move64_to(b, tiler_ctx_addr, tiler_desc.gpu);
      }
   }

   /* Reset the polygon list. */
   cs_move64_to(b, cs_scratch_reg64(b, 0), 0);

   /* Lay out words 2, 3 and 5, so they can be stored along the other updates.
    * Word 4 contains layer information and will be updated in the loop. */
   cs_move64_to(b, cs_scratch_reg64(b, 2),
                tiler_tmpl.opaque[2] | (uint64_t)tiler_tmpl.opaque[3] << 32);
   cs_move32_to(b, cs_scratch_reg32(b, 5), tiler_tmpl.opaque[5]);

   /* Load the tiler_heap and geom_buf from the context. */
   cs_load_to(b, cs_scratch_reg_tuple(b, 6, 4), cs_subqueue_ctx_reg(b),
              BITFIELD_MASK(4),
              offsetof(struct panvk_cs_subqueue_context, render.tiler_heap));

   /* If we don't know what provoking vertex mode the application wants yet,
    * leave space to patch it later */
   if (cmdbuf->state.gfx.render.first_provoking_vertex == U_TRISTATE_UNSET) {
      cs_maybe(b, &cmdbuf->state.gfx.render.maybe_set_tds_provoking_vertex)
         /* provoking_vertex flag is bit 18 of word 2 */
         cs_add32(b, cs_scratch_reg32(b, 2), cs_scratch_reg32(b, 2),
                  -(1 << 18));
   }

   /* Fill extra fields with zeroes so we can reset the completed
    * top/bottom and private states. */
   cs_move64_to(b, cs_scratch_reg64(b, 10), 0);
   cs_move64_to(b, cs_scratch_reg64(b, 12), 0);
   cs_move64_to(b, cs_scratch_reg64(b, 14), 0);

   /* Take care of the tiler desc with layer_offset=0 outside of the loop. */
   cs_move32_to(b, cs_scratch_reg32(b, 4),
                MIN2(cmdbuf->state.gfx.render.layer_count - 1,
                     MAX_LAYERS_PER_TILER_DESC - 1));

   /* Replace words 0:13 and 24:31. */
   cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
            BITFIELD_MASK(16), 0);
   cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
            BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 64);
   cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
            BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 96);

   uint32_t remaining_layers =
      td_count > 1
         ? cmdbuf->state.gfx.render.layer_count % MAX_LAYERS_PER_TILER_DESC
         : 0;
   uint32_t full_td_count =
      cmdbuf->state.gfx.render.layer_count / MAX_LAYERS_PER_TILER_DESC;

   if (remaining_layers) {
      int32_t layer_offset =
         -(cmdbuf->state.gfx.render.layer_count - remaining_layers) &
         BITFIELD_MASK(9);

      /* If the last tiler descriptor is not full, we emit it outside of the
       * loop to pass the right layer count. All this would be a lot simpler
       * if we had OR/AND instructions, but here we are. */
      cs_update_vt_ctx(b)
         cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                  pan_size(TILER_CONTEXT) * full_td_count);
      cs_move32_to(b, cs_scratch_reg32(b, 4),
                   (layer_offset << 8) | (remaining_layers - 1));
      cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
               BITFIELD_MASK(16), 0);
      cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
               BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 64);
      cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
               BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 96);

      cs_update_vt_ctx(b)
         cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                  -pan_size(TILER_CONTEXT));
   } else if (full_td_count > 1) {
      cs_update_vt_ctx(b)
         cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                  pan_size(TILER_CONTEXT) * (full_td_count - 1));
   }

   if (full_td_count > 1) {
      struct cs_index counter_reg = cs_scratch_reg32(b, 17);
      uint32_t layer_offset =
         (-MAX_LAYERS_PER_TILER_DESC * (full_td_count - 1)) & BITFIELD_MASK(9);

      cs_move32_to(b, counter_reg, full_td_count - 1);
      cs_move32_to(b, cs_scratch_reg32(b, 4),
                   (layer_offset << 8) | (MAX_LAYERS_PER_TILER_DESC - 1));

      /* We iterate the remaining full tiler descriptors in reverse order, so we
       * can start from the smallest layer offset, and increment it by
       * MAX_LAYERS_PER_TILER_DESC << 8 at each iteration. Again, the split is
       * mostly due to the lack of AND instructions, and the fact layer_offset
       * is a 9-bit signed integer inside a 32-bit word, which ADD32 can't deal
       * with unless the number we add is positive.
       */
      cs_while(b, MALI_CS_CONDITION_GREATER, counter_reg) {
         /* Replace words 0:13 and 24:31. */
         cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
                  BITFIELD_MASK(16), 0);
         cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
                  BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 64);
         cs_store(b, cs_scratch_reg_tuple(b, 0, 16), tiler_ctx_addr,
                  BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 96);

         cs_add32(b, cs_scratch_reg32(b, 4), cs_scratch_reg32(b, 4),
                  MAX_LAYERS_PER_TILER_DESC << 8);

         cs_add32(b, counter_reg, counter_reg, -1);
         cs_update_vt_ctx(b)
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     -pan_size(TILER_CONTEXT));
      }
   }

   /* 次级命令缓冲在这之后才执行，下面的冲刷一并等这两个字写完。 */
   store_layered_ctx(cmdbuf);

   /* Flush all stores to tiler_ctx_addr. */
   cs_flush_stores(b);

   cs_next_iter_sb(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER,
                   cs_scratch_reg_tuple(b, 0, 2));

   cs_vt_start(b, cs_now());
   return VK_SUCCESS;
}

static uint8_t
prepare_fb_desc(struct panvk_cmd_buffer *cmdbuf, struct pan_fb_info *fbinfo,
                uint32_t layer, void *fbd)
{
   struct pan_tiler_context tiler_ctx = {
      .valhall.layer_offset = layer - (layer % MAX_LAYERS_PER_TILER_DESC),
   };

   if (!(cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) &&
       (cmdbuf->state.gfx.render.tiler != 0)) {
      uint32_t td_idx = layer / MAX_LAYERS_PER_TILER_DESC;

      tiler_ctx.valhall.desc =
         cmdbuf->state.gfx.render.tiler + (td_idx * pan_size(TILER_CONTEXT));
   }

   return GENX(pan_emit_fbd)(fbinfo, layer, NULL, &tiler_ctx, fbd);
}

static VkResult
prepare_incremental_rendering_fbinfos(
   struct panvk_cmd_buffer *cmdbuf, const struct pan_fb_info *fbinfo,
   struct pan_fb_info ir_fbinfos[PANVK_IR_PASS_COUNT])
{
   /* First incremental rendering pass: don't discard result */

   struct pan_fb_info *ir_fb = &ir_fbinfos[PANVK_IR_FIRST_PASS];

   memcpy(ir_fb, fbinfo, sizeof(*ir_fb));
   for (unsigned i = 0; i < fbinfo->rt_count; i++)
      ir_fb->rts[i].discard = false;
   ir_fb->zs.discard.z = false;
   ir_fb->zs.discard.s = false;

   /* Subsequent incremental rendering passes: preload old content and don't
    * discard result */

   struct pan_fb_info *prev_ir_fb = ir_fb;
   ir_fb = &ir_fbinfos[PANVK_IR_MIDDLE_PASS];
   memcpy(ir_fb, prev_ir_fb, sizeof(*ir_fb));

   bool preload_changed = false;

   for (unsigned i = 0; i < fbinfo->rt_count; i++) {
      if (fbinfo->rts[i].view && !fbinfo->rts[i].preload) {
         ir_fb->rts[i].preload = true;
         preload_changed = true;
      }

      if (ir_fb->rts[i].clear) {
         ir_fb->rts[i].clear = false;
         preload_changed = true;
      }
   }
   if (fbinfo->zs.view.zs && !fbinfo->zs.preload.z && !fbinfo->zs.preload.s) {
      ir_fb->zs.preload.z = true;
      ir_fb->zs.preload.s = true;
      preload_changed = true;
   } else if (fbinfo->zs.view.s && !fbinfo->zs.preload.s) {
      ir_fb->zs.preload.s = true;
      preload_changed = true;
   }

   if (ir_fb->zs.clear.z || ir_fb->zs.clear.s) {
      ir_fb->zs.clear.z = false;
      ir_fb->zs.clear.s = false;
      preload_changed = true;
   }

   if (preload_changed) {
      memset(&ir_fb->bifrost.pre_post.dcds, 0x0,
             sizeof(ir_fb->bifrost.pre_post.dcds));
      VkResult result = panvk_per_arch(cmd_fb_preload)(cmdbuf, ir_fb);
      if (result != VK_SUCCESS)
         return result;
   }

   /* Last incremental rendering pass: preload previous content and deal with
    * results as specified by user */

   prev_ir_fb = ir_fb;
   ir_fb = &ir_fbinfos[PANVK_IR_LAST_PASS];
   memcpy(ir_fb, prev_ir_fb, sizeof(*ir_fb));

   for (unsigned i = 0; i < fbinfo->rt_count; i++)
      ir_fb->rts[i].discard = fbinfo->rts[i].discard;
   ir_fb->zs.discard.z = fbinfo->zs.discard.z;
   ir_fb->zs.discard.s = fbinfo->zs.discard.s;

   return VK_SUCCESS;
}

/* rk3588gpu-win：应用的采样位置状态不合硬件表格式时，沿用设备建时上传的
 * 固定表。硬件表只有 32 个采样点槽、一种网格、每像素一张表，三种情形表达不了：
 * 没给位置表、每像素点数与帧缓冲采样数不同、网格大于 1×1。每种原因前 4 次记，
 * 之后每 1024 次记一次（写法照 csf/panvk_vX_cmd_gs.c 的 gs_skip），写对象
 * （命令缓冲）、字段与取值。 */
enum panvk_sloc_keep_fixed_reason {
   PANVK_SLOC_KEEP_FIXED_NO_STATE,  /* 打开了自定义位置但没有给出位置表 */
   PANVK_SLOC_KEEP_FIXED_PER_PIXEL, /* 每像素点数与帧缓冲采样数不同 */
   PANVK_SLOC_KEEP_FIXED_GRID,      /* 采样位置网格不是 1×1 */
   PANVK_SLOC_KEEP_FIXED_REASON_COUNT,
};

static const char *
sloc_keep_fixed_reason_str(enum panvk_sloc_keep_fixed_reason reason)
{
   switch (reason) {
   case PANVK_SLOC_KEEP_FIXED_NO_STATE:
      return "no sample locations were set";
   case PANVK_SLOC_KEEP_FIXED_PER_PIXEL:
      return "sampleLocationsPerPixel differs from the framebuffer sample count";
   case PANVK_SLOC_KEEP_FIXED_GRID:
      return "the sample location grid is larger than 1x1";
   default:
      return "unknown reason";
   }
}

static void
sloc_keep_fixed(struct panvk_cmd_buffer *cmdbuf,
                const struct pan_fb_info *fbinfo,
                const struct vk_sample_locations_state *sl,
                enum panvk_sloc_keep_fixed_reason reason)
{
   static unsigned counter[PANVK_SLOC_KEEP_FIXED_REASON_COUNT];
   unsigned n = p_atomic_inc_return(&counter[reason]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: custom sample locations on command buffer %p ignored, "
             "using the fixed sample position table: %s (per_pixel %u, "
             "framebuffer samples %u, grid %ux%u; #%u of this kind)",
             (void *)cmdbuf, sloc_keep_fixed_reason_str(reason),
             sl ? (unsigned)sl->per_pixel : 0u, fbinfo->nr_samples,
             sl ? (unsigned)sl->grid_size.width : 0u,
             sl ? (unsigned)sl->grid_size.height : 0u, n);
}

/* 强制采样数到达发射处（填帧缓冲描述符）时每进程、每种（命令缓冲上的取值，
 * 描述符取值，帧缓冲采样数）写一行，限频写法与 gallium 的
 * panfrost_log_fb_force_samples 相同 [参考:
 * src/gallium/drivers/panfrost/pan_cmdstream.c]。两个取值可能不同：1 配单采样
 * 目标在填描述符之前归 0。取值为 0 时不写，Vulkan 驱动那一档的日志因此不变。
 * 下一次上板用这一行看取值有没有到达发射处。 */
static void
log_fb_forced_samples(const struct panvk_cmd_buffer *cmdbuf,
                      const struct pan_fb_info *fbinfo)
{
   const unsigned requested = cmdbuf->state.forced_sample_count;
   const unsigned descriptor = fbinfo->force_samples;
   const unsigned fb_samples = fbinfo->nr_samples;
   /* 采样数 0..16。 */
   static bool seen[17][17][17];
   static bool seen_other;

   if (!requested && !descriptor)
      return;

   if (requested <= 16 && descriptor <= 16 && fb_samples <= 16) {
      if (seen[requested][descriptor][fb_samples])
         return;
      seen[requested][descriptor][fb_samples] = true;
   } else if (seen_other) {
      return;
   } else {
      seen_other = true;
   }

   mesa_logi("panvk: framebuffer ForcedSampleCount=%u descriptor=%u "
             "fb_samples=%u (logged once per value)",
             requested, descriptor, fb_samples);
}

static VkResult
get_fb_descs(struct panvk_cmd_buffer *cmdbuf)
{
   assert(cmdbuf->state.gfx.render.invalidate_inherited_ctx ||
          !inherits_render_ctx(cmdbuf));

   if (cmdbuf->state.gfx.render.fbds.gpu ||
       !cmdbuf->state.gfx.render.layer_count)
      return VK_SUCCESS;

   const uint32_t ir_scratch_fbd = 1;
   uint32_t fbd_sz = calc_fbd_size(cmdbuf);
   uint32_t fbds_sz =
      (calc_enabled_layer_count(cmdbuf) + ir_scratch_fbd) * fbd_sz;

   cmdbuf->state.gfx.render.fbds = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, fbds_sz, pan_alignment(FRAMEBUFFER));
   if (!cmdbuf->state.gfx.render.fbds.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;

   /* At this point, we should know sample count and the tile size should have
    * been calculated */
   assert(fbinfo->nr_samples > 0 && fbinfo->tile_size > 0);

   /* rk3588gpu-win: D3D12 的强制采样数。填进帧缓冲信息之后，帧缓冲描述符的
    * sample_count 与 sample_pattern 由 pan_desc.c 按它选三档，采样位置表与绘制
    * 描述符按同一份取值走（下面与 prepare_dcd 各一处）。取值为 0 时写回 0，
    * 描述符不变。 */
   fbinfo->force_samples = panvk_d3d12_forced_samples_descriptor(
      cmdbuf->state.forced_sample_count, fbinfo->nr_samples);
   log_fb_forced_samples(cmdbuf, fbinfo);

   bool simul_use =
      cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;

   /* The only bit we patch in FBDs is the tiler pointer. If tiler is not
    * involved (clear job) or if the update can happen in place (not
    * simultaneous use of the command buffer), we can avoid the
    * copy.
    *
    * According to VUID-VkSubmitInfo2KHR-commandBuffer-06192 and
    * VUID-VkSubmitInfo2KHR-commandBuffer-06010, suspend/resume operations
    * can't cross the vkQueueSubmit2() boundary, so no need to dynamically
    * allocate descriptors in that case:
    * "
    *   If any commandBuffer member of an element of pCommandBufferInfos
    *   contains any suspended render pass instances, they must be resumed by a
    *   render pass instance later in submission order within
    *   pCommandBufferInfos.
    *
    *   If any commandBuffer member of an element of pCommandBufferInfos
    *   contains any resumed render pass instances, they must be suspended by a
    *   render pass instance earlier in submission order within
    *   pCommandBufferInfos.
    * "
    */
   bool copy_fbds = simul_use && cmdbuf->state.gfx.render.tiler;
   struct pan_ptr fbds = cmdbuf->state.gfx.render.fbds;
   uint32_t fbd_flags = 0;

   /* rk3588gpu-win：帧缓冲描述符指向的采样位置表。应用打开
    * VK_EXT_sample_locations 并给了合乎硬件格式的表（网格 1×1、每像素点数等于
    * 帧缓冲采样数）时，把坐标换算成 8:8 定点写进命令缓冲内存，指针指过去；
    * 否则沿用设备建时上传的固定表，行为与不报扩展时相同。一个渲染通道实例内表
    * 不变（variableSampleLocations 报 false），第一次建帧缓冲描述符时生成一次。
    * 表格式与换算见 panvk_sample_locations.h。 */
   const struct vk_dynamic_graphics_state *dyn =
      &cmdbuf->vk.dynamic_graphics_state;
   const bool sloc_ext = panvk_has_sample_locations(PAN_ARCH) &&
                         dev->vk.enabled_extensions.EXT_sample_locations;
   bool use_app_sloc_table = false;

   if (sloc_ext && dyn->ms.sample_locations_enable) {
      const struct vk_sample_locations_state *sl = dyn->ms.sample_locations;

      if (!sl) {
         sloc_keep_fixed(cmdbuf, fbinfo, NULL, PANVK_SLOC_KEEP_FIXED_NO_STATE);
      } else if ((unsigned)sl->per_pixel != fbinfo->nr_samples) {
         sloc_keep_fixed(cmdbuf, fbinfo, sl, PANVK_SLOC_KEEP_FIXED_PER_PIXEL);
      } else if (sl->grid_size.width != 1 || sl->grid_size.height != 1) {
         sloc_keep_fixed(cmdbuf, fbinfo, sl, PANVK_SLOC_KEEP_FIXED_GRID);
      } else {
         struct pan_ptr sloc_table =
            panvk_cmd_alloc_dev_mem(cmdbuf, desc, PANVK_SAMPLE_LOCATION_TABLE_SIZE,
                                    PANVK_SAMPLE_LOCATION_TABLE_ALIGN);
         if (!sloc_table.gpu)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;

         panvk_sample_locations_fill(sloc_table.cpu, sl->locations,
                                     (uint32_t)sl->per_pixel);
         fbinfo->sample_positions = sloc_table.gpu;
         use_app_sloc_table = true;
      }
   }

   if (!use_app_sloc_table) {
      /* rk3588gpu-win: 表跟帧缓冲描述符的图样走，带上强制采样数（见
       * panvk_d3d12_forced_samples_positions）。取值为 0 时按目标采样数，
       * 不变。 */
      fbinfo->sample_positions =
         dev->sample_positions->addr.dev +
         pan_sample_positions_offset(pan_sample_pattern(
            panvk_d3d12_forced_samples_positions(fbinfo->force_samples,
                                                 fbinfo->nr_samples)));
   }
   fbinfo->first_provoking_vertex = get_first_provoking_vertex(cmdbuf);

   VkResult result = panvk_per_arch(cmd_fb_preload)(cmdbuf, fbinfo);
   if (result != VK_SUCCESS)
      return result;

   struct pan_fb_info ir_fbinfos[PANVK_IR_PASS_COUNT];
   result = prepare_incremental_rendering_fbinfos(cmdbuf, fbinfo, ir_fbinfos);
   if (result != VK_SUCCESS)
      return result;

   /* We prepare all FB descriptors upfront. For multiview, only create FBDs
    * for enabled views. */
   uint32_t view_mask_temp = cmdbuf->state.gfx.render.view_mask;
   uint32_t enabled_layer_count = calc_enabled_layer_count(cmdbuf);
   bool multiview = cmdbuf->state.gfx.render.view_mask;

   for (uint32_t i = 0; i < enabled_layer_count; i++) {
      uint32_t layer_idx = multiview ? u_bit_scan(&view_mask_temp) : i;

      uint32_t layer_offset = fbd_sz * i;
      uint32_t new_fbd_flags =
         prepare_fb_desc(cmdbuf, fbinfo, layer_idx, fbds.cpu + layer_offset);

      /* Make sure all FBDs have the same flags. */
      assert(i == 0 || new_fbd_flags == fbd_flags);
      fbd_flags = new_fbd_flags;
   }

   /* 三轮增量渲染各建一组完整的描述符，与普通描述符数组同样排列：每个启用的层
    * 一份，层号取同一个视图掩码。平铺器内存不足的处理程序与通道末尾的片元作业
    * 按层把它整份复制到暂存描述符（cs_copy_ir_fbd）。做法同上游 get_fb_descs
    * 。数组在命令缓冲的描述符内存里，录制之后不再改：并发
    * 使用的命令缓冲在几个队列上同时执行时读的是同一份，各队列各自的内容（Tiler、
    * 首发顶点）由 cs_copy_ir_fbd 从普通描述符的运行期副本取。
    *
    * 数组地址写进片元子队列的上下文，时机与此前写各轮配置的时机相同（建描述符
    * 的命令缓冲的片元命令流里），继承渲染通道、由别的命令缓冲收尾的情形照旧
    * 可用。三个地址各占两个暂存寄存器，一次冲刷。 */
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   for (uint32_t ir_pass = 0; ir_pass < PANVK_IR_PASS_COUNT; ir_pass++) {
      struct pan_ptr ir_fbds = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, fbd_sz * enabled_layer_count, pan_alignment(FRAMEBUFFER));
      if (!ir_fbds.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      uint32_t ir_view_mask_temp = cmdbuf->state.gfx.render.view_mask;

      for (uint32_t i = 0; i < enabled_layer_count; i++) {
         uint32_t layer_idx = multiview ? u_bit_scan(&ir_view_mask_temp) : i;
         ASSERTED uint32_t new_fbd_flags =
            prepare_fb_desc(cmdbuf, &ir_fbinfos[ir_pass], layer_idx,
                            ir_fbds.cpu + (fbd_sz * i));

         /* Make sure all FBDs have the same flags. */
         assert(new_fbd_flags == fbd_flags);
      }

      struct cs_index ir_fbds_reg = cs_scratch_reg64(b, 2 * ir_pass);

      cs_move64_to(b, ir_fbds_reg, ir_fbds.gpu);
      cs_store64(b, ir_fbds_reg, cs_subqueue_ctx_reg(b),
                 TILER_OOM_CTX_FIELD_OFFSET(ir_descs) +
                    ir_pass * sizeof(uint64_t));
   }

   /* Wait for ir pass info to complete */
   cs_wait_slot(b, SB_ID(LS));

   bool unset_provoking_vertex =
      cmdbuf->state.gfx.render.first_provoking_vertex == U_TRISTATE_UNSET;

   if (copy_fbds) {
      struct cs_index cur_tiler = cs_reg64(b, 38);
      struct cs_index dst_fbd_ptr = cs_sr_reg64(b, FRAGMENT, FBD_POINTER);
      struct cs_index fbd_idx = cs_reg32(b, 47);
      struct cs_index src_fbd_ptr = cs_reg64(b, 48);
      struct cs_index remaining_layers_in_td = cs_reg32(b, 50);
      uint32_t td_count = DIV_ROUND_UP(cmdbuf->state.gfx.render.layer_count,
                                       MAX_LAYERS_PER_TILER_DESC);

      cs_update_frag_ctx(b) {
         cs_load64_to(b, cur_tiler, cs_subqueue_ctx_reg(b),
                      offsetof(struct panvk_cs_subqueue_context,
                               render.desc_ringbuf.ptr));
         cs_add64(b, dst_fbd_ptr, cur_tiler,
                  pan_size(TILER_CONTEXT) * td_count);
      }

      cs_move64_to(b, src_fbd_ptr, fbds.gpu);

      /* Copy FBDs for layer regular pass */
      cs_move32_to(b, remaining_layers_in_td, MAX_LAYERS_PER_TILER_DESC);
      cs_move32_to(b, fbd_idx, enabled_layer_count);
      cs_while(b, MALI_CS_CONDITION_GREATER, fbd_idx) {
         cs_add32(b, fbd_idx, fbd_idx, -1);

         /* Our loop is copying 64-bytes at a time, so make sure the
          * framebuffer size is aligned on 64-bytes. */
         assert(fbd_sz == ALIGN_POT(fbd_sz, 64));

         for (uint32_t fbd_off = 0; fbd_off < fbd_sz; fbd_off += 64) {
            if (fbd_off == 0) {
               cs_load_to(b, cs_scratch_reg_tuple(b, 0, 14), src_fbd_ptr,
                          BITFIELD_MASK(14), fbd_off);
               cs_add64(b, cs_scratch_reg64(b, 14), cur_tiler, 0);

               /* If we don't know what provoking vertex mode the
                * application wants yet, leave space to patch it later. */
               if (unset_provoking_vertex) {
                  /* Provoking_vertex flag is bit 14 of word 11 */
                  struct cs_index word = cs_scratch_reg32(b, 11);
                  cs_maybe(
                     b,
                     &cmdbuf->state.gfx.render.maybe_set_fbds_provoking_vertex)
                     cs_add32(b, word, word, -(1 << 14));
               }
            } else {
               cs_load_to(b, cs_scratch_reg_tuple(b, 0, 16), src_fbd_ptr,
                          BITFIELD_MASK(16), fbd_off);
            }
            cs_store(b, cs_scratch_reg_tuple(b, 0, 16), dst_fbd_ptr,
                     BITFIELD_MASK(16), fbd_off);
         }

         /* Finish stores to pass_dst_fbd_ptr. */
         cs_flush_stores(b);

         cs_add64(b, src_fbd_ptr, src_fbd_ptr, fbd_sz);
         cs_update_frag_ctx(b)
            cs_add64(b, dst_fbd_ptr, dst_fbd_ptr, fbd_sz);

         cs_add32(b, remaining_layers_in_td, remaining_layers_in_td, -1);
         cs_if(b, MALI_CS_CONDITION_LEQUAL, remaining_layers_in_td) {
            cs_update_frag_ctx(b)
               cs_add64(b, cur_tiler, cur_tiler, pan_size(TILER_CONTEXT));
            cs_move32_to(b, remaining_layers_in_td,
                         MAX_LAYERS_PER_TILER_DESC);
         }
      }

      cs_update_frag_ctx(b) {
         uint32_t full_td_count =
            cmdbuf->state.gfx.render.layer_count / MAX_LAYERS_PER_TILER_DESC;

         /* If the last tiler descriptor is not full, cur_tiler points to the
          * last tiler descriptor, not the FBD that follows. */
         if (full_td_count < td_count)
            cs_add64(b, dst_fbd_ptr, cur_tiler,
                     fbd_flags + pan_size(TILER_CONTEXT));
         else
            cs_add64(b, dst_fbd_ptr, cur_tiler, fbd_flags);

         cs_add64(b, cur_tiler, cur_tiler,
                  -(full_td_count * pan_size(TILER_CONTEXT)));
      }
   } else {
      cs_update_frag_ctx(b) {
         cs_move64_to(b, cs_sr_reg64(b, FRAGMENT, FBD_POINTER),
                      fbds.gpu | fbd_flags);
         cs_move64_to(b, cs_reg64(b, 38), cmdbuf->state.gfx.render.tiler);
      }

      /* If we don't know what provoking vertex mode the application wants yet,
       * leave space to patch it later */
      if (cmdbuf->state.gfx.render.first_provoking_vertex == U_TRISTATE_UNSET) {
         /* 只补普通描述符：暂存描述符每次用之前整份重写，含首发顶点的字取自
          * 补过的普通描述符（cs_copy_ir_fbd）。 */
         uint32_t fbd_count = calc_enabled_layer_count(cmdbuf);
         /* passed to fn_set_fbds_provoking_vertex */
         struct cs_index fbd_count_reg = cs_scratch_reg32(b, 0);
         cs_move32_to(b, fbd_count_reg, fbd_count);

         struct cs_index length_reg = cs_scratch_reg32(b, 1);
         struct cs_index addr_reg = cs_scratch_reg64(b, 2);
         uint32_t fn_idx = calc_fn_set_fbds_provoking_vertex_idx(cmdbuf);
         uint32_t fn_stride =
            dev->draw_ctx->fn_set_fbds_provoking_vertex_stride;
         /* rk3588gpu-win：地址不经 32 位变量。上游写的是
          * uint32_t fn_addr，堆在 4 GiB 以上时高 32 位丢掉，片元子队列 CALL
          * 到 0xffff4000 取指页错误（开发板 Blender，函数表在 0x1ffff4000）。 */
         cs_move64_to(b, addr_reg,
                      panvk_cs_fn_addr(dev->draw_ctx->fns_bo->addr.dev, fn_idx,
                                       fn_stride));
         cs_move32_to(b, length_reg, fn_stride);

         cs_maybe(b, &cmdbuf->state.gfx.render.maybe_set_fbds_provoking_vertex)
            cs_call(b, addr_reg, length_reg);
      }
   }

   return VK_SUCCESS;
}

static bool
get_first_provoking_vertex(struct panvk_cmd_buffer *cmdbuf)
{
   switch (cmdbuf->state.gfx.render.first_provoking_vertex) {
      case U_TRISTATE_NO:
         return false;
      case U_TRISTATE_YES:
         return true;
      /* If we don't know the provoking vertex mode yet, guess that it will
       * be PROVOKING_VERTEX_MODE_FIRST. This is the vulkan default, and so
       * likely to be right more often. */
      case U_TRISTATE_UNSET:
         return true;
      default:
         UNREACHABLE("Invalid u_tristate");
   }
}

static void
set_provoking_vertex_mode(struct panvk_cmd_buffer *cmdbuf,
                          enum u_tristate first_provoking_vertex)
{
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;

   if (first_provoking_vertex != U_TRISTATE_UNSET) {
      /* If this is not the first draw, first_provoking_vertex should match
       * the one from the previous draws. Unfortunately, we can't check it
       * when the render pass is inherited. */
      assert(state->render.first_provoking_vertex == U_TRISTATE_UNSET ||
             state->render.first_provoking_vertex == first_provoking_vertex);
      state->render.first_provoking_vertex = first_provoking_vertex;
   }

   /* If the application uses PROVOKING_VERTEX_MODE_LAST after we previously
    * emitted FBDs/TDs with the wrong mode set, patch the CS to flip the
    * provoking vertex mode bits. */
   if (state->render.first_provoking_vertex == U_TRISTATE_NO &&
       state->render.maybe_set_tds_provoking_vertex)
   {
      struct cs_builder *b =
         panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
      cs_patch_maybe(b, state->render.maybe_set_tds_provoking_vertex);
      state->render.maybe_set_tds_provoking_vertex = NULL;
   }
   if (state->render.first_provoking_vertex == U_TRISTATE_NO &&
       state->render.maybe_set_fbds_provoking_vertex) {
      struct cs_builder *b =
         panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
      cs_patch_maybe(b, state->render.maybe_set_fbds_provoking_vertex);
      state->render.maybe_set_fbds_provoking_vertex = NULL;
   }
}

static VkResult
get_render_ctx(struct panvk_cmd_buffer *cmdbuf)
{
   panvk_per_arch(cmd_select_tile_size)(cmdbuf);

   VkResult result = get_tiler_desc(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   return get_fb_descs(cmdbuf);
}

static VkResult
prepare_vs(struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw)
{
   struct panvk_descriptor_state *desc_state = &cmdbuf->state.gfx.desc_state;
   struct panvk_shader_desc_state *vs_desc_state = &cmdbuf->state.gfx.vs.desc;
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   bool upd_res_table = false;

   /* 软件顶点着色器读顶点属性，驱动集仍要备好；有 GS 时资源表由派发链给软件
    * 顶点着色器单独建（见第 9 节）。
    *
    * 网格光栅段不读顶点属性，也不读任何描述符：它按顶点号从 poly heap 的输出槽
    * 取值。所以不建顶点属性的驱动集，也不建它自己的资源表，VERTEX_SRT 直接用主段
    * 那一张（主段的表在命令录制的每批之前建好，见 csf/panvk_vX_cmd_mesh.c）。
    */
   VkResult result = VK_SUCCESS;

   if (!ms) {
      result = prepare_vs_driver_set(cmdbuf, b, draw);
      if (result != VK_SUCCESS)
         return result;
   }

   if (ms) {
      /* 光栅段每次绘制都重发 SRT 与 SPD：主段的计算作业与统计内核刚写过 IDVS 的
       * 0～39 号暂存寄存器（见 panvk_cmd_draw_bound 的置脏处）。
       */
      upd_res_table = gfx_state_dirty(cmdbuf, VS) ||
                      gfx_state_dirty(cmdbuf, MS) ||
                      gfx_state_dirty(cmdbuf, DESC_STATE);
   } else if (gs) {
      /* rk3588gpu-win：硬件顶点阶段是 rast 段。它不读顶点属性，资源表用四段
       * 共用的那一张（在 prepare_gs 里建好）。
       */
      upd_res_table = gfx_state_dirty(cmdbuf, VS) ||
                      gfx_state_dirty(cmdbuf, GS) ||
                      gfx_state_dirty(cmdbuf, DESC_STATE);
   } else if (tes) {
      /* rk3588gpu-win：硬件顶点阶段是域着色器的硬件变体。资源表用细分那一张（在
       * prepare_tess 里建好），SPD 取域着色器的硬件变体。
       */
      upd_res_table = gfx_state_dirty(cmdbuf, VS) ||
                      gfx_state_dirty(cmdbuf, TES) ||
                      gfx_state_dirty(cmdbuf, DESC_STATE);
   } else if (gfx_state_dirty(cmdbuf, VS) ||
              gfx_state_dirty(cmdbuf, DESC_STATE) ||
              vs_driver_set_is_dirty(cmdbuf)) {
      uint32_t repeat_count = 1;

      if (draw->indirect.draw_count > 1 &&
          cmdbuf->state.gfx.vi.attribs_changing_on_base_instance != 0)
         repeat_count = draw->indirect.draw_count;

      result = panvk_per_arch(cmd_prepare_shader_res_table)(
         cmdbuf, desc_state, vs, vs_desc_state, repeat_count);
      if (result != VK_SUCCESS)
         return result;

      upd_res_table = true;
   }

   cs_update_vt_ctx(b) {
      if (upd_res_table) {
         const uint64_t res_table =
            ms ? cmdbuf->state.gfx.ms.desc.res_table
               : gs ? cmdbuf->state.gfx.gs.desc.res_table
                    : tes ? cmdbuf->state.gfx.tes.desc.res_table
                          : vs_desc_state->res_table;

         cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_SRT), res_table);
      }

#if PAN_ARCH >= 12
      if (gfx_state_dirty(cmdbuf, VS) ||
          dyn_gfx_state_dirty(cmdbuf, IA_PRIMITIVE_TOPOLOGY))
         cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_SPD),
                      get_vs_all_spd(cmdbuf, vs));
#else
      if (gfx_state_dirty(cmdbuf, VS) ||
          dyn_gfx_state_dirty(cmdbuf, IA_PRIMITIVE_TOPOLOGY))
         cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_POS_SPD),
                      get_vs_pos_spd(cmdbuf, vs));

      if (gfx_state_dirty(cmdbuf, VS))
         cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_VARY_SPD),
                      panvk_priv_mem_dev_addr(vs->spds.var));
#endif
   }

   return VK_SUCCESS;
}

static VkResult
prepare_fs(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   struct panvk_shader_desc_state *fs_desc_state = &cmdbuf->state.gfx.fs.desc;
   struct panvk_descriptor_state *desc_state = &cmdbuf->state.gfx.desc_state;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   if (fs &&
       (gfx_state_dirty(cmdbuf, FS) || gfx_state_dirty(cmdbuf, DESC_STATE))) {
      VkResult result = prepare_fs_driver_set(cmdbuf);
      if (result != VK_SUCCESS)
         return result;

      result = panvk_per_arch(cmd_prepare_shader_res_table)(
         cmdbuf, desc_state, fs, fs_desc_state, 1);
      if (result != VK_SUCCESS)
         return result;
   }

   cs_update_vt_ctx(b) {
      if (fs_user_dirty(cmdbuf) || gfx_state_dirty(cmdbuf, DESC_STATE))
         cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_SRT),
                      fs ? fs_desc_state->res_table : 0);
      if (fs_user_dirty(cmdbuf))
         cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_SPD),
                      fs ? panvk_priv_mem_dev_addr(fs->spd) : 0);
   }

   return VK_SUCCESS;
}

static VkResult
prepare_push_uniforms(struct panvk_cmd_buffer *cmdbuf,
                      const struct panvk_draw_info *draw)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   VkResult result;

   if (gfx_state_dirty(cmdbuf, VS_PUSH_UNIFORMS)) {
      uint64_t fau_ptr;

      if (ms) {
         /* rk3588gpu-win：硬件顶点阶段是网格的光栅段。它那一份在 prepare_ms 里按这一批
          * 的起始组号重打包，这里只把地址写进 VERTEX_FAU。
          */
         fau_ptr = cmdbuf->state.gfx.ms.push_uniforms[PANVK_MS_VARIANT_RAST] |
                   ((uint64_t)vs->fau.total_count << 56);
      } else if (gs) {
         /* rk3588gpu-win：有几何着色器时，硬件顶点阶段的推常量是 rast 段的
          * 那一份（prepare_gs 每绘制重打包）。 */
         fau_ptr = cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_RAST] |
                   ((uint64_t)vs->fau.total_count << 56);
      } else if (tes) {
         /* rk3588gpu-win：有细分时硬件顶点阶段是域着色器的硬件变体，推常量取它那一份
          * （prepare_tess 每绘制重打包）。 */
         fau_ptr = cmdbuf->state.gfx.tes.push_uniforms[PANVK_TES_VARIANT_HW] |
                   ((uint64_t)vs->fau.total_count << 56);
      } else {
         uint32_t repeat_count = 1;

         if (draw->indirect.draw_count > 1 &&
             (shader_uses_sysval(vs, graphics, vs.first_vertex) ||
              shader_uses_sysval(vs, graphics, vs.base_instance)))
            repeat_count = draw->indirect.draw_count;

         result =
            panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, vs, repeat_count);
         if (result != VK_SUCCESS)
            return result;

         fau_ptr = cmdbuf->state.gfx.vs.push_uniforms |
                   ((uint64_t)vs->fau.total_count << 56);
      }

      cs_update_vt_ctx(b) {
         cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_FAU), fau_ptr);
      }
   }

   if (fs_user_dirty(cmdbuf) || gfx_state_dirty(cmdbuf, FS_PUSH_UNIFORMS)) {
      uint64_t fau_ptr = 0;

      if (fs) {
         result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, fs, 1);
         if (result != VK_SUCCESS)
            return result;

         fau_ptr = cmdbuf->state.gfx.fs.push_uniforms |
                   ((uint64_t)fs->fau.total_count << 56);
      }

      cs_update_vt_ctx(b)
         cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_FAU), fau_ptr);
   }

   return VK_SUCCESS;
}

static VkResult
prepare_ds(struct panvk_cmd_buffer *cmdbuf, struct pan_earlyzs_state earlyzs)
{
   bool dirty = dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_TEST_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_WRITE_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_COMPARE_OP) ||
                dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_TEST_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_OP) ||
                dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_COMPARE_MASK) ||
                dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_WRITE_MASK) ||
                dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_REFERENCE) ||
                dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLAMP_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLIP_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_BIAS_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_BIAS_FACTORS) ||
                dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_COVERAGE_ENABLE) ||
                dyn_gfx_state_dirty(cmdbuf, INPUT_ATTACHMENT_MAP) ||
                fs_user_dirty(cmdbuf) || gfx_state_dirty(cmdbuf, OQ) ||
                /* 多边形模式几何着色器的绑定与解绑改 depth_bias_enable */
                gfx_state_dirty(cmdbuf, GS);

   if (!dirty)
      return VK_SUCCESS;

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_depth_stencil_state *ds = &dyns->ds;
   const struct vk_rasterization_state *rs = &dyns->rs;
   bool test_s = has_stencil_att(cmdbuf) && ds->stencil.test_enable;
   bool test_z = has_depth_att(cmdbuf) && ds->depth.test_enable;
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   const struct panvk_shader *gs = get_gs(cmdbuf);

   struct pan_ptr zsd = panvk_cmd_alloc_desc(cmdbuf, DEPTH_STENCIL);
   if (!zsd.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(zsd.cpu, DEPTH_STENCIL, cfg) {
      cfg.stencil_test_enable = test_s;
      if (test_s) {
         cfg.front_compare_function =
            translate_compare_func(ds->stencil.front.op.compare);
         cfg.front_stencil_fail =
            translate_stencil_op(ds->stencil.front.op.fail);
         cfg.front_depth_fail =
            translate_stencil_op(ds->stencil.front.op.depth_fail);
         cfg.front_depth_pass = translate_stencil_op(ds->stencil.front.op.pass);
         cfg.back_compare_function =
            translate_compare_func(ds->stencil.back.op.compare);
         cfg.back_stencil_fail = translate_stencil_op(ds->stencil.back.op.fail);
         cfg.back_depth_fail =
            translate_stencil_op(ds->stencil.back.op.depth_fail);
         cfg.back_depth_pass = translate_stencil_op(ds->stencil.back.op.pass);
      }

      cfg.stencil_from_shader = fs ? fs->info.fs.writes_stencil : 0;
      cfg.front_write_mask = ds->stencil.front.write_mask;
      cfg.back_write_mask = ds->stencil.back.write_mask;
      cfg.front_value_mask = ds->stencil.front.compare_mask;
      cfg.back_value_mask = ds->stencil.back.compare_mask;
      cfg.front_reference_value = ds->stencil.front.reference;
      cfg.back_reference_value = ds->stencil.back.reference;

      cfg.depth_cull_enable = vk_rasterization_state_depth_clip_enable(rs);
      if (rs->depth_clamp_enable)
         cfg.depth_clamp_mode = MALI_DEPTH_CLAMP_MODE_BOUNDS;

      if (fs) {
#if PAN_ARCH == 10
         cfg.shader_read_only_z_s = earlyzs.shader_readonly_zs;
#elif PAN_ARCH == 11
         cfg.separated_dependency_tracking = true;
#endif
         cfg.depth_source = pan_depth_source(&fs->info);
      }

      cfg.depth_write_enable = test_z && ds->depth.write_enable;
      /* 线框与点填充的深度偏移由多边形模式几何着色器按原三角形加在顶点深度上
       * （硬件只对三角形图元加），绑了它的绘制这里关掉，偏移只有一处。 */
      cfg.depth_bias_enable = panvk_polygon_mode_hw_depth_bias(
         gs != NULL && gs->is_polygon_mode, rs->depth_bias.enable);
      cfg.depth_function = test_z ? translate_compare_func(ds->depth.compare_op)
                                  : MALI_FUNC_ALWAYS;
      cfg.depth_units = rs->depth_bias.constant_factor;
      cfg.depth_factor = rs->depth_bias.slope_factor;
      cfg.depth_bias_clamp = rs->depth_bias.clamp;
   }

   cs_update_vt_ctx(b)
      cs_move64_to(b, cs_sr_reg64(b, IDVS, ZSD), zsd.gpu);

   return VK_SUCCESS;
}

static VkResult
wrap_prev_oq(struct panvk_cmd_buffer *cmdbuf)
{
   uint64_t last_syncobj = cmdbuf->state.gfx.render.oq.last;

   if (!last_syncobj)
      return VK_SUCCESS;

   /* We need to signal n_views consecutive queries for multiview. */
   const uint32_t n_views =
      MAX2(1, util_bitcount(cmdbuf->state.gfx.render.view_mask));

   for (uint32_t view_idx = 0; view_idx < n_views; ++view_idx) {
      struct pan_ptr new_oq_node = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, sizeof(struct panvk_cs_occlusion_query), 8);


      if (!new_oq_node.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      cmdbuf->state.gfx.render.oq.chain = new_oq_node.gpu;

      struct panvk_cs_occlusion_query *oq = new_oq_node.cpu;

      *oq = (struct panvk_cs_occlusion_query){
         .node = {.next = 0},
         .syncobj = last_syncobj + view_idx * sizeof(struct panvk_query_available_obj),
      };

      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
      struct cs_index new_node_ptr = cs_scratch_reg64(b, 0);
      cs_move64_to(b, new_node_ptr, new_oq_node.gpu);
      cs_single_link_list_add_tail(
         b, cs_subqueue_ctx_reg(b),
         offsetof(struct panvk_cs_subqueue_context, render.oq_chain), new_node_ptr,
         offsetof(struct panvk_cs_occlusion_query, node),
         cs_scratch_reg_tuple(b, 10, 4));
   }

   return VK_SUCCESS;
}

static VkResult
prepare_oq(struct panvk_cmd_buffer *cmdbuf)
{
   if (!gfx_state_dirty(cmdbuf, OQ) ||
       cmdbuf->state.gfx.occlusion_query.mode == MALI_OCCLUSION_MODE_DISABLED ||
       cmdbuf->state.gfx.occlusion_query.syncobj ==
          cmdbuf->state.gfx.render.oq.last)
      return VK_SUCCESS;

   VkResult result = wrap_prev_oq(cmdbuf);
   if (result)
      return result;

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   cs_move64_to(b, cs_sr_reg64(b, IDVS, OQ),
                cmdbuf->state.gfx.occlusion_query.ptr);

   cmdbuf->state.gfx.render.oq.last =
      cmdbuf->state.gfx.occlusion_query.syncobj;
   return VK_SUCCESS;
}

static void
prepare_dcd(struct panvk_cmd_buffer *cmdbuf,
            struct pan_earlyzs_state *earlyzs)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = cmdbuf->state.gfx.gs.shader;
   const bool polygon_gs_bound = gs != NULL && gs->is_polygon_mode;

   /* 细分的光栅路径要不要把正面的判法翻一次。细分器生成的三角形朝向固定，声明的
    * 绕向与域原点决定实际需要的次序（pan_tess_draw.h 的 pan_tess_winding_swap，与
    * poly_tess_params::ccw 同一个值）。硬件按屏幕朝向判面，翻正面判法与把每个
    * 三角形的第 2、3 个顶点交换等价；索引缓冲由细分器写在 poly heap 上，驱动改
    * 不了它。细分接几何链时 poly_load_tes_index 已经按同一个值换过索引，这里不再
    * 翻（绑了几何阶段就不翻）。
    */
   bool tess_winding_flip = false;

   if (get_tes(cmdbuf) != NULL && gs == NULL) {
      const struct panvk_shader *tcs = get_tcs(cmdbuf);
      const struct panvk_shader *tes = get_tes(cmdbuf);
      const struct panvk_tess_info info = panvk_tess_info_merge(
         tcs ? tcs->tess_info : (struct panvk_tess_info){0}, tes->tess_info);

      tess_winding_flip = pan_tess_winding_swap(
         info.mode, info.points, info.ccw,
         cmdbuf->vk.dynamic_graphics_state.ts.domain_origin ==
            VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT);
   }

   bool dcd2_dirty =
      fs_user_dirty(cmdbuf) ||
      dyn_gfx_state_dirty(cmdbuf, INPUT_ATTACHMENT_MAP) ||
      dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP);
   bool dcd0_dirty =
      /* 多边形模式 GS 的绑定决定是否关闭硬件二次剔除。 */
      gfx_state_dirty(cmdbuf, GS) ||
      /* 网格光栅段的绑定改变这次绘制画的是不是线（Bresenham 线那一支要关 MSAA）。 */
      gfx_state_dirty(cmdbuf, MS) ||
      /* 各视口的裁剪框全部为空时两面都剔除 */
      gfx_viewport_scissors_dirty(cmdbuf) ||
      dyn_gfx_state_dirty(cmdbuf, RS_RASTERIZER_DISCARD_ENABLE) ||
      dyn_gfx_state_dirty(cmdbuf, RS_CULL_MODE) ||
      dyn_gfx_state_dirty(cmdbuf, RS_LINE_MODE) ||
      dyn_gfx_state_dirty(cmdbuf, RS_FRONT_FACE) ||
      dyn_gfx_state_dirty(cmdbuf, MS_RASTERIZATION_SAMPLES) ||
      dyn_gfx_state_dirty(cmdbuf, MS_SAMPLE_MASK) ||
      dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_COVERAGE_ENABLE) ||
      dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_ONE_ENABLE) ||
      /* writes_depth() uses vk_depth_stencil_state */
      dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_TEST_ENABLE) ||
      dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_WRITE_ENABLE) ||
      dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_COMPARE_OP) ||
      /* writes_stencil() uses vk_depth_stencil_state */
      dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_TEST_ENABLE) ||
      dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_OP) ||
      dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_WRITE_MASK) ||
      /* fpk enablement depends on vk_color_blend_attachment_state */
      dyn_gfx_state_dirty(cmdbuf, CB_BLEND_ENABLES) ||
      dyn_gfx_state_dirty(cmdbuf, CB_BLEND_EQUATIONS) ||
      dyn_gfx_state_dirty(cmdbuf, CB_WRITE_MASKS) ||
      /* line mode needs primitive topology */
      dyn_gfx_state_dirty(cmdbuf, IA_PRIMITIVE_TOPOLOGY) ||
      dyn_gfx_state_dirty(cmdbuf, INPUT_ATTACHMENT_MAP) ||
      fs_user_dirty(cmdbuf) || gfx_state_dirty(cmdbuf, RENDER_STATE) ||
      gfx_state_dirty(cmdbuf, OQ) || dcd2_dirty ||
      /* 细分的绕向翻不翻决定正面判法：换绑外壳/域着色器或改域原点都要重发。 */
      gfx_state_dirty(cmdbuf, TCS) || gfx_state_dirty(cmdbuf, TES) ||
      dyn_gfx_state_dirty(cmdbuf, TS_DOMAIN_ORIGIN);
   bool dcd1_dirty = dyn_gfx_state_dirty(cmdbuf, MS_RASTERIZATION_SAMPLES) ||
                     dyn_gfx_state_dirty(cmdbuf, MS_SAMPLE_MASK) ||
                     /* line mode needs primitive topology */
                     dyn_gfx_state_dirty(cmdbuf, RS_LINE_MODE) ||
                     dyn_gfx_state_dirty(cmdbuf, IA_PRIMITIVE_TOPOLOGY) ||
                     /* 网格光栅段的绑定改变这次绘制画的是不是线 */
                     gfx_state_dirty(cmdbuf, MS) ||
                     dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP) ||
                     fs_user_dirty(cmdbuf) ||
                     gfx_state_dirty(cmdbuf, RENDER_STATE);

   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_rasterization_state *rs =
      &cmdbuf->vk.dynamic_graphics_state.rs;
   const struct vk_input_assembly_state *ia =
      &cmdbuf->vk.dynamic_graphics_state.ia;

   bool alpha_to_coverage = dyns->ms.alpha_to_coverage_enable;
   bool writes_z = writes_depth(cmdbuf);
   bool writes_s = writes_stencil(cmdbuf);
   uint8_t rt_mask = cmdbuf->state.gfx.render.bound_attachments &
                     MESA_VK_RP_ATTACHMENT_ANY_COLOR_BITS;
   uint8_t rt_written = 0, rt_read = 0;

   if (fs) {
      rt_written = color_attachment_written_mask(fs, &dyns->cal);
      rt_read = color_attachment_read_mask(fs, &dyns->ial, rt_mask);
   }

   bool msaa = dyns->ms.rasterization_samples > 1;
   /* 画的是不是线：绑了网格着色器时取网格的输出拓扑，其余取应用的输入拓扑。 */
   const bool line_topology =
      ms ? mesh_output_prim(cmdbuf) == MESA_PRIM_LINES
         : (ia->primitive_topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
            ia->primitive_topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);

   if (line_topology &&
       rs->line.mode == VK_LINE_RASTERIZATION_MODE_BRESENHAM) {
      /* we need to disable MSAA when rendering bresenham lines.
       *
       * From the Vulkan spec:
       *   "When Bresenham lines are being rasterized, sample locations may
       *    all be treated as being at the pixel center (this may affect
       *    attribute and depth interpolation).""
       */
       msaa = false;
   }

   /* rk3588gpu-win: D3D12 的强制采样数。归一与填帧缓冲描述符那一处用同一个函数，两处
    * 因此是同一个值（1 配单采样目标归 0）。带强制采样数时绘制描述符要开多重采样：
    * 覆盖按图样逐点算，SampleMask 也只与输出采样有关（规则见
    * panvk_d3d12_forced_samples_multisample_enable 与
    * panvk_d3d12_forced_samples_sample_mask 的注释）。取值为 0 时这几行不变。
    */
   const unsigned forced_samples = panvk_d3d12_forced_samples_descriptor(
      cmdbuf->state.forced_sample_count, dyns->ms.rasterization_samples);
   const bool dcd_multisample_enable =
      panvk_d3d12_forced_samples_multisample_enable(msaa, forced_samples);

   if (dcd0_dirty) {
      /* 各视口"视口 ∩ 裁剪框"全部为空的绘制一个片元都不产生。硬件 SCISSOR_BOX
       * 不能写成空（见 panvk_viewport_scissor_state），prepare_vp 写的是一格，这里
       * 把正反两面都剔除，那一格里也不留覆盖。位置段仍然执行，流输出、查询与顶点
       * 阶段的内存写不受影响。多边形模式几何着色器关掉的硬件剔除在这种绘制上也
       * 打开：它输出的点与线同样不该产生片元。 */
      const struct vk_viewport_state *vp = &dyns->vp;
      struct panvk_viewport_scissor_state boxes;

      panvk_viewport_scissor_state_init(&boxes, vp->viewports, vp->scissors,
                                        MAX2(vp->viewport_count, 1));

      const bool scissor_culls_all = panvk_viewport_scissor_culls_all(&boxes);

      struct mali_dcd_flags_0_packed dcd0;
      pan_pack(&dcd0, DCD_FLAGS_0, cfg) {
         if (fs) {
            enum pan_earlyzs_zs_tilebuf_read zs_read =
               PAN_EARLYZS_ZS_TILEBUF_NOT_READ;

            if (z_attachment_read(fs, &dyns->ial) ||
                s_attachment_read(fs, &dyns->ial)) {
               if (writes_z || writes_s || PAN_ARCH != 10)
                  zs_read = PAN_EARLYZS_ZS_TILEBUF_READ_NO_OPT;
               else
                  zs_read = PAN_EARLYZS_ZS_TILEBUF_READ_OPT;
            }

            cfg.allow_forward_pixel_to_kill =
               fs->info.fs.can_fpk && !(rt_mask & ~rt_written) &&
               !(rt_read & rt_written) && !alpha_to_coverage &&
               !cmdbuf->state.gfx.cb.info.any_dest_read;

            cfg.allow_forward_pixel_to_be_killed = !fs->info.writes_global;

            bool writes_zs = writes_z || writes_s;
            bool zs_always_passes = ds_test_always_passes(cmdbuf);
            bool oq = cmdbuf->state.gfx.occlusion_query.mode !=
                      MALI_OCCLUSION_MODE_DISABLED;

            *earlyzs =
               pan_earlyzs_get(fs->fs.earlyzs_lut, writes_zs || oq,
                               alpha_to_coverage, zs_always_passes, zs_read);

            cfg.pixel_kill_operation = (enum mali_pixel_kill)earlyzs->kill;
            cfg.zs_update_operation = (enum mali_pixel_kill)earlyzs->update;

            /* Use per-sample shading if required by API. Also use it when a
             * blend shader is used with multisampling, as this is handled by a
             * single ST_TILE in the blend shader with the current sample ID,
             * requiring per-sample shading.
             */
            cfg.evaluate_per_sample =
               (fs->info.fs.sample_shading ||
                cmdbuf->state.gfx.cb.info.needs_shader) &&
               (dyns->ms.rasterization_samples > 1);

            cfg.shader_modifies_coverage = fs->info.fs.writes_coverage ||
                                           fs->info.fs.can_discard ||
                                           alpha_to_coverage;
         } else {
            cfg.allow_forward_pixel_to_kill = true;
            cfg.allow_forward_pixel_to_be_killed = true;
            cfg.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
            cfg.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
            cfg.overdraw_alpha0 = true;
            cfg.overdraw_alpha1 = true;
         }

         /* 诊断开关 PANVK_DEBUG=nofpk：两个方向的前向像素剔除都关掉，用于在开发板上
          * 判断随时序变化的读回是否与它有关。 */
         if (PANVK_DEBUG(NO_FPK)) {
            cfg.allow_forward_pixel_to_kill = false;
            cfg.allow_forward_pixel_to_be_killed = false;
         }

         if (rs->line.mode == VK_LINE_RASTERIZATION_MODE_BRESENHAM)
            cfg.aligned_line_ends = true;

         /* 线框的候选修法（PANVK_DEBUG=polygon_mode_barrier），缺省不设。 */
         cfg.primitive_barrier = panvk_polygon_mode_hw_primitive_barrier(
            polygon_gs_bound && gs->gs_info.mode != MESA_PRIM_POINTS,
            PANVK_DEBUG(POLYGON_MODE_BARRIER));

         cfg.front_face_ccw =
            (rs->front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE) ^
            tess_winding_flip;
         cfg.cull_front_face =
            scissor_culls_all ||
            panvk_polygon_mode_hw_cull_face(
               polygon_gs_bound, (rs->cull_mode & VK_CULL_MODE_FRONT_BIT) != 0);
         cfg.cull_back_face =
            scissor_culls_all ||
            panvk_polygon_mode_hw_cull_face(
               polygon_gs_bound, (rs->cull_mode & VK_CULL_MODE_BACK_BIT) != 0);

         cfg.multisample_enable = dcd_multisample_enable;
         cfg.occlusion_query = cmdbuf->state.gfx.occlusion_query.mode;
         cfg.alpha_to_coverage = alpha_to_coverage;
      }

      cs_update_vt_ctx(b)
         cs_move32_to(b, cs_sr_reg32(b, IDVS, DCD0), dcd0.opaque[0]);
   }

   if (dcd1_dirty) {
      struct mali_dcd_flags_1_packed dcd1;
      pan_pack(&dcd1, DCD_FLAGS_1, cfg) {
         cfg.sample_mask = panvk_d3d12_forced_samples_sample_mask(
            dcd_multisample_enable, forced_samples, rt_mask != 0,
            dyns->ms.sample_mask);
         cfg.render_target_mask = rt_written;
      }

      cs_update_vt_ctx(b)
         cs_move32_to(b, cs_sr_reg32(b, IDVS, DCD1), dcd1.opaque[0]);
   }

   if (dcd2_dirty) {
      struct mali_dcd_flags_2_packed dcd2;
      pan_pack(&dcd2, DCD_FLAGS_2, cfg) {
         cfg.read_mask = rt_read;
         cfg.write_mask = rt_written;
#if PAN_ARCH >= 11
         if (fs) {
            cfg.no_shader_depth_read = !z_attachment_read(fs, &dyns->ial);
            cfg.no_shader_stencil_read = !s_attachment_read(fs, &dyns->ial);
         }
#endif
      }

      cs_update_vt_ctx(b)
         cs_move32_to(b, cs_sr_reg32(b, IDVS, DCD2), dcd2.opaque[0]);
   }
}

static void
prepare_index_buffer(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   if (gfx_state_dirty(cmdbuf, IB)) {
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                   cmdbuf->state.gfx.ib.size);

      cs_move64_to(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER),
                   cmdbuf->state.gfx.ib.dev_addr);

      /* 间接执行改索引缓冲时，两个寄存器的值是 CPU 这一侧写的占位，真实的地址与
       * 字节数在命令里：地址载入 0 号（64 位）、缓冲地址用 2 号（64 位）、字节数
       * 用 4 号，这三个暂存寄存器在这一处不承载别的值。 */
      panvk_istat_emit_ib_regs(b, &cmdbuf->state.istat,
                               cs_sr_reg64(b, IDVS, INDEX_BUFFER),
                               cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                               cs_scratch_reg64(b, 0), cs_scratch_reg64(b, 2),
                               cs_scratch_reg32(b, 4));
   }
}

static void
set_tiler_idvs_flags(struct cs_builder *b, struct panvk_cmd_buffer *cmdbuf,
                     struct panvk_draw_info *draw)
{
   const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);
   const struct panvk_shader *ms = get_ms(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_input_assembly_state *ia = &dyns->ia;
   const struct vk_rasterization_state *rs = &dyns->rs;
   struct mali_primitive_flags_packed tiler_idvs_flags;

   /* When drawing non-point primitives, we use the no_psiz variant which has
    * point size writes patched out. 有几何着色器时 vs 是 rast 段，绑了网格着色器
    * 时是网格的光栅段，下面这几位都按那一段的输出判。
    */
   bool writes_point_size =
      vs->info.vs.writes_point_size && is_points_primitive(cmdbuf);
   bool writes_layer = vs->info.outputs_written & VARYING_BIT_LAYER;
   /* 绑了线模式多边形模式几何着色器的绘制写扩展格式（原因见
    * panvk_polygon_mode_extended_fifo），PANVK_DEBUG=polygon_mode_fifo_basic 退回
    * 基本格式；其余绘制的取值与上游相同。 */
   bool extended_fifo = panvk_polygon_mode_extended_fifo(
      writes_point_size || vs->info.vs.needs_extended_fifo,
      gs != NULL && gs->is_polygon_mode && gs->gs_info.mode != MESA_PRIM_POINTS,
      PANVK_DEBUG(POLYGON_MODE_FIFO_BASIC));
   bool writes_prim_id = vs->info.outputs_written & VARYING_BIT_PRIMITIVE_ID;
   bool fs_reads_prim_id = fs ? fs->info.fs.reads_primitive_id : false;

   /* 层数/视图掩码变了但着色器没变时（同一个管线切到另一个渲染通道）也要
    * 重写 layer_index_enable 与 view_mask；拆成每个视图一遍的绘制，每一遍的
    * view_mask 不同、每一遍都重写，拆完之后入口把几何着色器的状态置脏，下一次
    * 绘制把掩码写回渲染通道的。 */
   bool dirty = PANVK_RENDER_TILER_FLAGS_DIRTY(cmdbuf, draw->view.mask != 0);

   if (dirty) {
      pan_pack(&tiler_idvs_flags, PRIMITIVE_FLAGS, cfg) {
         /* rk3588gpu-win：有几何着色器时画的是 rast 段输出的图元，draw_mode 取
          * GS 的输出拓扑。图元重启按 rast 的形状开，见
          * panvk_idvs_primitive_restart。
          *
          * 有细分、没有几何着色器时画的是细分器给出的图元，draw_mode 取细分输出
          * 图元（点、线、三角形），不能落到 translate_prim_topology：应用绑的是
          * 补丁列表，genxml 的 Draw Mode 没有补丁取值。补丁列表不支持图元重启
          * （Vulkan 要求 primitiveRestartEnable 为假），这里也按关处理。
          *
          * 绑了网格着色器时画的是光栅段的图元，draw_mode 取网格的输出拓扑（点列、
          * 线列、三角列）。网格管线没有输入装配：应用设的输入拓扑与图元重启都与这次
          * 绘制无关，重启一律关。
          */
         if (ms)
            cfg.draw_mode = panvk_gs_rast_draw_mode(mesh_output_prim(cmdbuf));
         else if (gs)
            /* rk3588gpu-win：重心坐标与按顶点输入的绘制里 rast 按图元展开，画的是
             * u_decomposed_prim(gs_info.mode) 的列表（每图元 rast_expand_vertices
             * 个顶点），不是输出拓扑的条带。 */
            cfg.draw_mode = panvk_gs_rast_draw_mode(
               gs->gs_info.rast_expand_vertices != 0
                  ? u_decomposed_prim(gs->gs_info.mode)
                  : gs->gs_info.mode);
         else if (tes)
            cfg.draw_mode =
               panvk_gs_rast_draw_mode(tess_output_prim(cmdbuf));
         else
            cfg.draw_mode = translate_prim_topology(ia->primitive_topology);
         cfg.primitive_index_enable = fs_reads_prim_id;
         cfg.primitive_index_override = writes_prim_id && fs_reads_prim_id;

#if PAN_ARCH < 13
         cfg.point_size_array_format = writes_point_size
            ? MALI_POINT_SIZE_ARRAY_FORMAT_FP16
            : MALI_POINT_SIZE_ARRAY_FORMAT_NONE;
#endif

         cfg.layer_index_enable = panvk_render_layer_index_enabled(
            writes_layer, layer_count_unknown(cmdbuf),
            cmdbuf->state.gfx.render.view_mask,
            cmdbuf->state.gfx.render.layer_count);

         cfg.position_fifo_format = extended_fifo
            ? MALI_FIFO_FORMAT_EXTENDED
            : MALI_FIFO_FORMAT_BASIC;

         cfg.low_depth_cull = cfg.high_depth_cull =
            vk_rasterization_state_depth_clip_enable(rs);

         cfg.secondary_shader = vs->info.vs.secondary_enable && fs != NULL;
         /* 有细分时 rast 画的是细分器写的 u32 索引，索引里的全 1 不是分隔值，
          * 与 hk 一样关掉图元重启（hk_physical_device.c:582 不报补丁列表的
          * 图元重启）。非索引形状让 panvk_idvs_primitive_restart 返回 false。
          * 网格光栅段不带索引，重启一律关。
          */
         cfg.primitive_restart =
            ms ? false
               : panvk_idvs_primitive_restart(
                    gs != NULL || tes != NULL,
                    gs ? gs->gs_info.shape : POLY_GS_SHAPE_STATIC_PER_PRIM,
                    ia->primitive_restart_enable) &&
                    (gs == NULL || gs->gs_info.rast_expand_vertices == 0);
         cfg.view_mask = panvk_view_pass_tiler_mask(
            cmdbuf->state.gfx.render.view_mask, draw->view.mask);
      }

      cs_move32_to(b, cs_sr_reg32(b, IDVS, TILER_FLAGS), tiler_idvs_flags.opaque[0]);
#if PAN_ARCH >= 11
      struct mali_primitive_flags_2_packed tiler_flags_2;
      pan_pack(&tiler_flags_2, PRIMITIVE_FLAGS_2, cfg) {
      }
      cs_move32_to(b, cs_sr_reg32(b, IDVS, TILER_FLAGS2),
                   tiler_flags_2.opaque[0]);
#endif
   }
}

static struct mali_primitive_flags_packed
get_tiler_flags_override(struct panvk_draw_info *draw)
{
   struct mali_primitive_flags_packed flags_override;
   /* Pack with nodefaults so only explicitly set override fields affect the
    * previously set register values */
   pan_pack_nodefaults(&flags_override, PRIMITIVE_FLAGS, cfg) {
      cfg.index_type = index_size_to_index_type(draw->index.size);
   };

   return flags_override;
}

/* rk3588gpu-win：几何各段的计算发完，IDVS 的 0～39 号暂存寄存器全被计算写过：
 * 资源表、推常量、SPD、TSD、GLOBAL_ATTRIBUTE_OFFSET、绘制参数、DCD2、索引缓冲
 * 大小。cmd_gs_compute_reset_idvs 已把这些寄存器对应的图形状态置脏、并清掉
 * state.gfx.tsd，这里按脏位重发。实现直接复用 prepare_vs、prepare_fs 与
 * prepare_dcd，所以比注释此前写的多做了几件事：VS 与 FS 的驱动集会重建，FS 的
 * 资源表会重建（VS 的资源表在 gs 分支不建，由派发链给软件 VS 单独建），DCD0/1/2
 * 因 fs_user_dirty 都会重发。代价是每次 GS 绘制多三份命令缓冲分配（VS 驱动集、
 * FS 驱动集、FS 资源表）；正确性不受影响，本张不改成逐项重发。TILER_FLAGS 在
 * 40 号以上，没有被计算写坏。
 *
 * 脏位留到下一次绘制清：下一次绘制会按自己的状态重写同一批寄存器。
 */
static VkResult
prepare_after_gs_compute(struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_draw_info *draw)
{
   VkResult result = update_tls(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_push_uniforms(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_vs(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_fs(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   struct pan_earlyzs_state earlyzs = {0};

   prepare_dcd(cmdbuf, &earlyzs);
   return VK_SUCCESS;
}

static VkResult
prepare_draw(struct panvk_cmd_buffer *cmdbuf, struct panvk_draw_info *draw)
{
   const struct panvk_shader_variant *vs = get_vs_variant(cmdbuf);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tcs = get_tcs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   struct panvk_descriptor_state *desc_state = &cmdbuf->state.gfx.desc_state;
   bool idvs = vs->info.vs.idvs;
   VkResult result;

   assert(vs);

   /* FIXME: support non-IDVS. 有几何着色器时 vs 是 rast 段。 */
   assert(idvs);

   if (cmdbuf->state.gfx.vk_meta) {
      /* vk_meta doesn't care about the provoking vertex mode, we should use
       * the same mode that the application uses. */
      set_provoking_vertex_mode(cmdbuf, U_TRISTATE_UNSET);
   } else {
      enum u_tristate first_provoking_vertex = u_tristate_make(
         cmdbuf->vk.dynamic_graphics_state.rs.provoking_vertex ==
         VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT);
      set_provoking_vertex_mode(cmdbuf, first_provoking_vertex);
   }

   result = update_tls(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   if (!cmdbuf->vk.dynamic_graphics_state.rs.rasterizer_discard_enable) {
      const struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;
      uint32_t *nr_samples = &cmdbuf->state.gfx.render.fb.nr_samples;
      uint32_t rasterization_samples =
         cmdbuf->vk.dynamic_graphics_state.ms.rasterization_samples;

      /* If there's no attachment, we patch nr_samples to match
       * rasterization_samples, otherwise, we make sure those two numbers match.
       */
      if (!cmdbuf->state.gfx.render.bound_attachments) {
         assert(rasterization_samples > 0);
         *nr_samples = rasterization_samples;
      } else {
         assert(rasterization_samples == *nr_samples);
      }

      /* In case we already emitted tiler/framebuffer descriptors, we ensure
       * that the sample count didn't change
       * XXX: This currently can happen in case we resume a render pass with no
       * attachements and without any draw as the FBD is emitted when suspending.
       */
      assert(fbinfo->nr_samples == 0 ||
             fbinfo->nr_samples == cmdbuf->state.gfx.render.fb.nr_samples);
   }

   if (!inherits_render_ctx(cmdbuf)) {
      result = get_render_ctx(cmdbuf);
      if (result != VK_SUCCESS)
         return result;
   }

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   /* 要上传的推送描述符集取这次绘制所有建资源表的段的并集，包括顶点着色器与
    * 域着色器的软件变体：绑了几何着色器或细分时，派发链按软件变体的集合掩码另建
    * 一张表，只有它用到的推送集也要上传（见 panvk_draw_set_mask.h）。 */
   const struct panvk_shader *app_vs = cmdbuf->state.gfx.vs.shader;
   const struct panvk_draw_set_masks set_masks = {
      .hw_vertex = vs->desc_info.used_set_mask,
      .vs_hw = app_vs ? panvk_shader_vs_variant(app_vs, PANVK_VS_VARIANT_HW)
                           ->desc_info.used_set_mask
                      : 0,
      .vs_sw = app_vs ? panvk_shader_vs_variant(app_vs, PANVK_VS_VARIANT_SW)
                           ->desc_info.used_set_mask
                      : 0,
      .fs = fs ? fs->desc_info.used_set_mask : 0,
      .gs = gs ? panvk_shader_gs_used_set_mask(gs) : 0,
      .tcs = tcs ? panvk_shader_only_variant(tcs)->desc_info.used_set_mask : 0,
      .tes_hw = tes ? panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW)
                         ->desc_info.used_set_mask
                    : 0,
      .tes_sw = tes ? panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_SW)
                         ->desc_info.used_set_mask
                    : 0,
   };
   const uint32_t used_set_mask = panvk_draw_push_set_mask(&set_masks);

   if (gfx_state_dirty(cmdbuf, DESC_STATE) || gfx_state_dirty(cmdbuf, VS) ||
       gfx_state_dirty(cmdbuf, FS) || gfx_state_dirty(cmdbuf, GS) ||
       gfx_state_dirty(cmdbuf, TCS) || gfx_state_dirty(cmdbuf, TES)) {
      result = panvk_per_arch(cmd_prepare_push_descs)(cmdbuf, desc_state,
                                                      used_set_mask);
      if (result != VK_SUCCESS)
         return result;
   }

   result = prepare_blend(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   /* Changes to base_instance will modify the offset of per-instance
    * attributes, so we manually invalidate the VI state to trigger a
    * new attribute table generation in that case. */
   if ((draw->instance.base != cmdbuf->state.gfx.sysvals.vs.base_instance ||
        draw->indirect.buffer_dev_addr) &&
       cmdbuf->state.gfx.vi.attribs_changing_on_base_instance != 0)
      BITSET_SET(cmdbuf->vk.dynamic_graphics_state.dirty, MESA_VK_DYNAMIC_VI);

   panvk_per_arch(cmd_prepare_draw_sysvals)(cmdbuf, draw);

   /* rk3588gpu-win：几何着色器的资源表与四段推常量要先备好，prepare_push_uniforms
    * 与 prepare_vs 会取 rast 那一份写进 VERTEX_SRT、VERTEX_FAU 与 SPD。
    *
    * rk3588gpu-win：细分同理，域着色器的硬件变体是顶点阶段，要先备好它那一份。
    *
    * rk3588gpu-win：网格光栅段的推常量同理，prepare_ms 按这一批的起始组号打包，之后
    * prepare_push_uniforms 把它写进 VERTEX_FAU。两段的资源表由命令录制建好（主段
    * 那一张），这里不再重建。
    */
   result = prepare_tess(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_gs(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_ms(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_push_uniforms(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_vs(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_fs(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   /* Assumes 16 byte slots. We could do better. */
   uint32_t varying_size = get_varying_slots(cmdbuf) * 16;

   cs_update_vt_ctx(b) {
      prepare_index_buffer(cmdbuf);

      set_tiler_idvs_flags(b, cmdbuf, draw);

      cs_move32_to(b, cs_sr_reg32(b, IDVS, VARY_SIZE), varying_size);

      struct pan_earlyzs_state earlyzs = {0};

      prepare_dcd(cmdbuf, &earlyzs);

      result = prepare_ds(cmdbuf, earlyzs);
      if (result != VK_SUCCESS)
         return result;

      result = prepare_oq(cmdbuf);
      if (result != VK_SUCCESS)
         return result;

      prepare_vp(cmdbuf);
      prepare_tiler_primitive_size(cmdbuf);
   }

   clear_dirty_after_draw(cmdbuf);
   return VK_SUCCESS;
}

/* rk3588gpu-win：发一次输入装配统计的内核。带图元重启时只数不是重启值的索引，
 * 那个内核只处理一个工作组，所以按一个工作组派发；不带重启时
 * 内核只要一个线程。
 */
struct panvk_ia_stats_args {
   uint64_t ia_vertices;
   uint64_t ia_primitives;
   uint64_t vs_invocations;
   uint64_t c_primitives;
   uint64_t c_invocations;
   uint64_t draw;
   uint64_t index_buffer;
   uint32_t index_buffer_range_el;
   uint32_t restart_index;
   uint32_t index_size_B;
   enum mesa_prim prim;
   /* 有细分时是补丁控制点数，输入装配图元 = 顶点数 ÷ 它；没有细分时为 0，
    * 按 prim 分解图元。与 hk 的 increment_ia 同一条公式。 */
   uint32_t verts_per_patch;
};

static void
emit_ia_stats(struct panvk_precomp_ctx *precomp,
              const struct panvk_ia_stats_args *args, bool restart)
{
   if (restart) {
      /* 间接执行改索引缓冲时，内核入参里的索引地址与元素数要按本条命令补：登记两个
       * 字段在参数结构里的偏移，dispatch_precomp 把参数拷进推常量块之后补上
       * （csf/panvk_istat.h）。其余情形登记的什么也不做。 */
      panvk_istat_precomp_ib_begin(
         &precomp->cmdbuf->state.istat,
         offsetof(struct panlib_increment_ia_restart_args, index_buffer),
         offsetof(struct panlib_increment_ia_restart_args,
                  index_buffer_range_el));

      panlib_increment_ia_restart(
         precomp, panlib_1d(1), PANLIB_BARRIER_NONE, args->ia_vertices,
         args->ia_primitives, args->vs_invocations, args->c_primitives,
         args->c_invocations, args->draw, args->index_buffer,
         args->index_buffer_range_el, args->restart_index, args->index_size_B,
         args->prim, args->verts_per_patch);
   } else {
      panlib_increment_ia(precomp, panlib_1d(1), PANLIB_BARRIER_NONE,
                          args->ia_vertices, args->ia_primitives,
                          args->vs_invocations, args->c_primitives,
                          args->c_invocations, args->draw, args->prim,
                          args->verts_per_patch);
   }
}

/* rk3588gpu-win：管线统计的输入装配与顶点调用计数。算输入装配顶点、输入装配
 * 图元、顶点调用三项；没有几何着色器时再算裁剪调用与裁剪图元两项，有几何着色器
 * 时那两项由 pre-GS 写，这里传空地址让内核跳过。
 *
 * 计数器的地址按启用位压缩寻址（panvk_pipeline_stat_addr）。
 *
 * 内核发在顶点/分块命令流上，所以调用点在 prepare_draw 之前：计算与 IDVS 共用
 * 0～39 号暂存寄存器，发完之后 prepare_draw 会重写图形状态。
 */
static void
update_ia_stats_query(struct panvk_cmd_buffer *cmdbuf,
                      const struct panvk_draw_info *draw)
{
   const uint64_t base = cmdbuf->state.pipeline_stats.base;
   const VkQueryPipelineStatisticFlags flags =
      cmdbuf->state.pipeline_stats.flags;

   /* 拆成每个视图一遍的绘制只在第一遍记。 */
   if (!base || draw->view.repeat)
      return;

   const bool has_gs = get_gs(cmdbuf) != NULL;
   const bool has_tess = get_tes(cmdbuf) != NULL;
   const bool mesh_rast = draw->mesh_rast;
   /* 网格绘制不计输入装配两项与顶点调用：光栅段的顶点号是驱动按输出槽编出来的
    * 占位，不是应用的输入。裁剪两项照现有机制按光栅段执行的顶点数与网格的输出拓扑
    * 计数（下面 args 的 prim 取网格的输出拓扑）。裁剪两项与片元调用的口径在第二阶段
    * 与网格三项一起核对。
    */
   const uint64_t ia_vertices =
      mesh_rast ? 0
                : panvk_pipeline_stat_addr(
                     base, flags,
                     VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT);
   const uint64_t ia_primitives =
      mesh_rast ? 0
                : panvk_pipeline_stat_addr(
                     base, flags,
                     VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT);
   const uint64_t vs_invocations =
      mesh_rast ? 0
                : panvk_pipeline_stat_addr(
                     base, flags,
                     VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT);
   /* 有几何着色器时裁剪两项由 pre-GS 写；有细分时由细分前缀和写（按细分器生成的
    * 索引数算），这里都传空地址让内核跳过，否则会按控制点数重复计数。 */
   const uint64_t c_primitives =
      (has_gs || has_tess)
         ? 0
         : panvk_pipeline_stat_addr(
              base, flags, VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT);
   const uint64_t c_invocations =
      (has_gs || has_tess)
         ? 0
         : panvk_pipeline_stat_addr(
              base, flags, VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT);

   if (!(ia_vertices | ia_primitives | vs_invocations | c_primitives |
         c_invocations))
      return;

   const struct vk_input_assembly_state *ia =
      &cmdbuf->vk.dynamic_graphics_state.ia;
   const uint32_t index_size_B = draw->index.size;
   const bool restart = index_size_B && ia->primitive_restart_enable;
   const uint32_t restart_index = index_size_B == 4   ? 0xffffffffu
                                  : index_size_B == 2 ? 0xffffu
                                  : index_size_B == 1 ? 0xffu
                                                      : 0;
   /* 网格光栅段按网格的输出拓扑分解，与应用的输入拓扑无关。补丁列表的输入装配
    * 图元是补丁数：内核按顶点数 ÷ 补丁控制点数算。应用绑的是补丁列表，拓扑照取；
    * 补丁列表（有细分，或 D3D12 未细分的补丁送几何段与流输出）补上控制点数，否则
    * 内核除以 0。网格光栅段不是补丁。
    */
   const enum mesa_prim prim =
      mesh_rast ? mesh_output_prim(cmdbuf)
                : vk_topology_to_mesa(ia->primitive_topology);
   const bool patch_input =
      !mesh_rast && (has_tess ||
                     ia->primitive_topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST);
   const uint32_t verts_per_patch =
      patch_input ? cmdbuf->vk.dynamic_graphics_state.ts.patch_control_points : 0;
   struct panvk_ia_stats_args args = {
      .ia_vertices = ia_vertices,
      .ia_primitives = ia_primitives,
      .vs_invocations = vs_invocations,
      .c_primitives = c_primitives,
      .c_invocations = c_invocations,
      .index_buffer = cmdbuf->state.gfx.ib.dev_addr,
      .index_buffer_range_el =
         index_size_B ? cmdbuf->state.gfx.ib.size / index_size_B : 0,
      .restart_index = restart_index,
      .index_size_B = index_size_B,
      .prim = prim,
      .verts_per_patch = verts_per_patch,
   };
   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

   if (!draw->indirect.buffer_dev_addr) {
      /* 直接绘制：数量在 CPU 上，按 poly 的绘制结构写三个字（数量、实例数、
       * 起始索引）。 */
      struct pan_ptr params =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, 3 * sizeof(uint32_t), 4);
      if (!params.gpu)
         return;

      uint32_t *words = params.cpu;
      words[0] = draw->vertex.count;
      words[1] = draw->instance.count;
      words[2] = index_size_B ? draw->index.offset : draw->vertex.base;
      args.draw = params.gpu;

      emit_ia_stats(&precomp, &args, restart);
      return;
   }

   /* 间接绘制：绘制命令的前三个字就是数量、实例数与起始索引，把命令地址给内核。
    * 内核的入参是 CPU 写好的推常量，每次只能指一条命令，所以按 maxDrawCount 逐个
    * 发，超过计数缓冲里的数量的那些用
    * 条件跳过。剩余次数放命令缓冲内存：内核派发会重写暂存寄存器。 */
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct pan_ptr draws_left = {.gpu = 0};

   if (draw->indirect.count_buffer_dev_addr) {
      draws_left = panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(uint32_t), 4);
      if (!draws_left.gpu)
         return;

      struct cs_index count_addr = cs_scratch_reg64(b, 0);
      struct cs_index left = cs_scratch_reg32(b, 2);
      struct cs_index max_draw_count = cs_scratch_reg32(b, 3);

      cs_move64_to(b, count_addr, draw->indirect.count_buffer_dev_addr);
      cs_load32_to(b, left, count_addr, 0);
      cs_move32_to(b, max_draw_count, draw->indirect.draw_count);
      cs_umin32(b, left, left, max_draw_count);
      cs_move64_to(b, count_addr, draws_left.gpu);
      cs_store32(b, left, count_addr, 0);
      cs_flush_stores(b);
   }

   for (uint32_t i = 0; i < draw->indirect.draw_count; i++) {
      args.draw = draw->indirect.buffer_dev_addr +
                  (uint64_t)i * draw->indirect.stride;

      if (!draws_left.gpu) {
         emit_ia_stats(&precomp, &args, restart);
         continue;
      }

      struct cs_index left_addr = cs_scratch_reg64(b, 0);
      struct cs_index left = cs_scratch_reg32(b, 2);

      cs_move64_to(b, left_addr, draws_left.gpu);
      cs_load32_to(b, left, left_addr, 0);
      cs_if(b, MALI_CS_CONDITION_GREATER, left) {
         emit_ia_stats(&precomp, &args, restart);

         /* 内核派发重写过暂存寄存器，剩余次数重新读、减一、写回。 */
         cs_move64_to(b, cs_scratch_reg64(b, 0), draws_left.gpu);
         cs_load32_to(b, cs_scratch_reg32(b, 2), cs_scratch_reg64(b, 0), 0);
         cs_add32(b, cs_scratch_reg32(b, 2), cs_scratch_reg32(b, 2), -1);
         cs_store32(b, cs_scratch_reg32(b, 2), cs_scratch_reg64(b, 0), 0);
      }
   }
}

/* 图元生成查询按输入拓扑累加的一路：最后一个光栅化前阶段是顶点着色器（没有
 * 细分，也没有应用的几何着色器）时，生成的图元就是输入装配的图元。有细分或应用
 * 的几何着色器时计数由各自的派发链完成，这里什么都不发（来源的判据见
 * panvk_cmd_gs_params.h 的 panvk_prims_generated_source）。
 *
 * 直接绘制的数量在 CPU 上，命令流读报告、加立即数、写回；间接绘制与带图元重启的
 * 绘制由 libpan 的两个计数内核在 GPU 上算。都发在顶点/分块命令流上，与查询的清零
 * 和收尾同一条流，所以调用点在 prepare_draw 之前：内核与 IDVS 共用 0～39 号暂存
 * 寄存器，发完之后 prepare_draw 会重写图形状态。开头先等这条流上还没同步的计算
 * 写完：读改写不是原子的，不能与还在运行的计数内核或 pre-GS 重叠。
 */
static void
update_prims_generated_query(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_draw_info *draw)
{
   if (panvk_per_arch(cmd_prims_generated_source)(cmdbuf) !=
       PANVK_PRIMS_GENERATED_INPUT_TOPOLOGY)
      return;

   /* 拆成每个视图一遍的绘制只在第一遍记：下面的计数已经乘了视图数。 */
   if (draw->view.repeat)
      return;

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct vk_input_assembly_state *ia = &cmdbuf->vk.dynamic_graphics_state.ia;
   const uint64_t report = cmdbuf->state.gfx.prims_generated_query.report[0];
   enum mesa_prim prim = vk_topology_to_mesa(ia->primitive_topology);
   uint32_t view_count = cmdbuf->state.gfx.render.view_mask ?
      util_bitcount(cmdbuf->state.gfx.render.view_mask) : 1;

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   if (draw->index.size && ia->primitive_restart_enable) {
      struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_vt)(cmdbuf);

      struct panlib_update_prims_generated_query_restart_args args = {
         .prims_generated = report,
         .index_buffer = cmdbuf->state.gfx.ib.dev_addr,
         .index_buffer_size_el = cmdbuf->state.gfx.ib.size / draw->index.size,
         .cmd_stride = draw->indirect.stride,
         .cmd = draw->indirect.buffer_dev_addr,
         .view_count = view_count,
      };

      struct panlib_precomp_grid grid;
      if (!draw->indirect.buffer_dev_addr) {
         /* 直接绘制没有绘制命令：按 VkDrawIndexedIndirectCommand 的布局在命令
          * 缓冲内存里写一条，内核读它的索引数、实例数与首个索引。 */
         struct pan_ptr cmd = panvk_cmd_alloc_dev_mem(
            cmdbuf, desc, sizeof(VkDrawIndexedIndirectCommand), 4);
         if (!cmd.gpu)
            return;

         *(VkDrawIndexedIndirectCommand *)cmd.cpu =
            (VkDrawIndexedIndirectCommand){
               .indexCount = draw->vertex.count,
               .instanceCount = draw->instance.count,
               .firstIndex = draw->index.offset,
               .vertexOffset = draw->vertex.base,
               .firstInstance = draw->instance.base,
            };
         args.cmd = cmd.gpu;
         args.cmd_stride = sizeof(VkDrawIndexedIndirectCommand);
         grid = panlib_1d(1);
      } else if (draw->indirect.count_buffer_dev_addr) {
         struct cs_index addr = cs_scratch_reg64(b, 0);
         struct cs_index max_draw_count = cs_scratch_reg32(b, 2);

         cs_update_compute_ctx(b) {
            cs_move64_to(b, addr, draw->indirect.count_buffer_dev_addr);
            cs_load32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X), addr, 0);

            cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y), 1);
            cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z), 1);

            cs_move32_to(b, max_draw_count, draw->indirect.draw_count);
            cs_umin32(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X),
                      cs_sr_reg32(b, COMPUTE, JOB_SIZE_X), max_draw_count);
         }

         grid = panlib_dynamic_csf();
      } else {
         grid = panlib_1d(draw->indirect.draw_count);
      }

      /* 不另加等待：这条流上的下一次计算、下一次按输入拓扑的累加与查询的收尾
       * 都先等还没同步的计算写完（cmd_gs_compute_barrier）。间接执行改索引缓冲时，
       * 入参里的索引地址与元素数按本条命令补，登记见 csf/panvk_istat.h。 */
      panvk_istat_precomp_ib_begin(
         &precomp_ctx.cmdbuf->state.istat,
         offsetof(struct panlib_update_prims_generated_query_restart_args,
                  index_buffer),
         offsetof(struct panlib_update_prims_generated_query_restart_args,
                  index_buffer_size_el));

      panlib_update_prims_generated_query_restart_struct(
         &precomp_ctx, grid, PANLIB_BARRIER_NONE, args,
         poly_compact_prim(prim), util_logbase2(draw->index.size));
   } else if (draw->indirect.buffer_dev_addr) {
      struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_vt)(cmdbuf);

      struct panlib_update_prims_generated_query_indirect_args args = {
         .prims_generated = report,
         .draw_count_buffer = draw->indirect.count_buffer_dev_addr,
         .max_draw_count = draw->indirect.draw_count,
         .cmd_stride = draw->indirect.stride,
         .cmd = draw->indirect.buffer_dev_addr,
         .view_count = view_count,
      };

      panlib_update_prims_generated_query_indirect_struct(
         &precomp_ctx, panlib_1d(1), PANLIB_BARRIER_NONE, args,
         poly_compact_prim(prim));
   } else {
      uint32_t prims_per_instance =
         u_decomposed_prims_for_vertices(prim, draw->vertex.count);
      uint32_t prims_generated =
         prims_per_instance * draw->instance.count * view_count;

      panvk_emit_prims_generated_direct_add(
         b, &cmdbuf->state.cond_render, cs_subqueue_ctx_reg(b),
         offsetof(struct panvk_cs_subqueue_context, cond_render_flag), report,
         prims_generated);
   }
}

/* rk3588gpu-win：发一次 RUN_IDVS，画出硬件顶点阶段（普通顶点着色器或 rast 段）
 * 的结果。层数超过 8 时按 tiler 描述符循环发，否则发一次；不知道帧缓冲层数的次级
 * 命令缓冲按运行期读到的描述符个数循环。绘制参数与索引缓冲由调用方先写进 IDVS
 * 寄存器。发完把 TILER_CTX 拨回第一个 tiler 描述符。
 *
 * 间接绘制也走这里。直接绘制与几何路径用 17 号暂存寄存器当循环计
 * 数、0～3 号当追踪暂存；间接绘制的循环体里 0～9 号横跨 RUN_IDVS 存活，追踪暂存
 * 用 10～13 号、循环计数仍用 17 号，两个下标由调用方传入。draw_id 是 RUN_IDVS 的
 * 画号寄存器（gl_DrawID），直接绘制没有画号，传 cs_undef()。
 */
static void
emit_idvs_run(struct panvk_cmd_buffer *cmdbuf,
              struct mali_primitive_flags_packed flags_override,
              struct cs_index draw_id, unsigned counter_sr, unsigned trace_sr)
{
   const struct cs_tracing_ctx *tracing_ctx =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].tracing;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   uint32_t idvs_count = DIV_ROUND_UP(cmdbuf->state.gfx.render.layer_count,
                                      MAX_LAYERS_PER_TILER_DESC);

   if (layer_count_unknown(cmdbuf)) {
      /* 次级命令缓冲不知道帧缓冲层数：描述符个数在运行期从子队列上下文读（主命
       * 令缓冲建 tiler 描述符时写的），照下面的分支逐个发。拨回第一个描述符时再读
       * 一次个数、逐个减回，不另占暂存寄存器：间接绘制的循环体里 0～9 号与 16 号
       * 横跨这里存活。 */
      struct cs_index counter_reg = cs_scratch_reg32(b, counter_sr);
      struct cs_index tiler_ctx_addr = cs_sr_reg64(b, IDVS, TILER_CTX);
      const uint32_t td_count_offset =
         offsetof(struct panvk_cs_subqueue_context, render.layered.td_count);

      cs_load32_to(b, counter_reg, cs_subqueue_ctx_reg(b), td_count_offset);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter_reg) {
#if PAN_ARCH >= 12
         cs_trace_run_idvs2(b, tracing_ctx, cs_scratch_reg_tuple(b, trace_sr, 4),
                            flags_override.opaque[0], true, draw_id,
                            MALI_IDVS_SHADING_MODE_EARLY);
#else
         cs_trace_run_idvs(b, tracing_ctx, cs_scratch_reg_tuple(b, trace_sr, 4),
                           flags_override.opaque[0], true,
                           cs_shader_res_sel(0, 0, 1, 0),
                           cs_shader_res_sel(2, 2, 2, 0), draw_id);
#endif

         cs_add32(b, counter_reg, counter_reg, -1);
         cs_update_vt_ctx(b) {
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     pan_size(TILER_CONTEXT));
         }
      }

      cs_load32_to(b, counter_reg, cs_subqueue_ctx_reg(b), td_count_offset);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter_reg) {
         cs_add32(b, counter_reg, counter_reg, -1);
         cs_update_vt_ctx(b) {
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     -pan_size(TILER_CONTEXT));
         }
      }
   } else if (idvs_count > 1) {
      struct cs_index counter_reg = cs_scratch_reg32(b, counter_sr);
      struct cs_index tiler_ctx_addr = cs_sr_reg64(b, IDVS, TILER_CTX);

      cs_move32_to(b, counter_reg, idvs_count);

      cs_while(b, MALI_CS_CONDITION_GREATER, counter_reg) {
#if PAN_ARCH >= 12
         cs_trace_run_idvs2(b, tracing_ctx, cs_scratch_reg_tuple(b, trace_sr, 4),
                            flags_override.opaque[0], true, draw_id,
                            MALI_IDVS_SHADING_MODE_EARLY);
#else
         cs_trace_run_idvs(b, tracing_ctx, cs_scratch_reg_tuple(b, trace_sr, 4),
                           flags_override.opaque[0], true,
                           cs_shader_res_sel(0, 0, 1, 0),
                           cs_shader_res_sel(2, 2, 2, 0), draw_id);
#endif

         cs_add32(b, counter_reg, counter_reg, -1);
         cs_update_vt_ctx(b) {
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     pan_size(TILER_CONTEXT));
         }
      }

      cs_update_vt_ctx(b) {
         cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                  -(idvs_count * pan_size(TILER_CONTEXT)));
      }
   } else {
#if PAN_ARCH >= 12
      cs_trace_run_idvs2(b, tracing_ctx, cs_scratch_reg_tuple(b, trace_sr, 4),
                         flags_override.opaque[0], true, draw_id,
                         MALI_IDVS_SHADING_MODE_EARLY);
#else
      cs_trace_run_idvs(b, tracing_ctx, cs_scratch_reg_tuple(b, trace_sr, 4),
                        flags_override.opaque[0], true,
                        cs_shader_res_sel(0, 0, 1, 0),
                        cs_shader_res_sel(2, 2, 2, 0), draw_id);
#endif
   }
}

/* 发一次绘制：条件跳过包住整段 RUN_IDVS（含按 tiler 描述符的多层循环与发出之后
 * 把 TILER_CTX 拨回第一个描述符的循环）。13、14 号暂存寄存器在这个循环里不被
 * 使用：追踪暂存用调用方给的号（0～3、或间接绘制的 10～13），循环计数用 17 号，
 * 而外层几何与细分的间接绘制循环把 16 号当循环计数。 */
static void
emit_idvs(struct panvk_cmd_buffer *cmdbuf,
          struct mali_primitive_flags_packed flags_override,
          struct cs_index draw_id, unsigned counter_sr, unsigned trace_sr)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   panvk_cond_render_regs(cmdbuf, b, 13, 14)
      emit_idvs_run(cmdbuf, flags_override, draw_id, counter_sr, trace_sr);
}

/* 装数据用的暂存寄存器：0、1 号放索引缓冲的地址，2、3 号放重排变体的暂存内存
 * 地址，4～15 号装一组数据（PANVK_POLYGON_MODE_VARIANT_GROUP 个字）。 */
#define PM_VARIANT_DATA_REG 4u

/* 线框的对照变体（取值见 panvk_polygon_mode_gs.h 的"对照变体"）：主几何段写完
 * 索引之后、光栅化段那次 RUN_IDVS 之前，由命令流改写实例 0 的索引。调用方先发
 * cmd_gs_compute_barrier，保证主几何段的写已经完成。
 *
 * - 定值变体（KEEP_LAST、SHIFT_LAST、KEEP_SET、INDICES）：每组要改的字先装进
 *   暂存寄存器，再存出。
 * - 重排变体（LAST_FIRST、FAR_EDGE）：先把原索引整段拷进暂存内存，再按
 *   panvk_polygon_mode_variant_copy_source 逐字从暂存内存装回寄存器、存回索引
 *   缓冲。不就地交换：同一组里的源字可能已经被改写。
 *
 * 每组要改的字按 panvk_polygon_mode_variant_group 取，存出时按
 * panvk_polygon_mode_store_runs 拆成连续的段，每段一次 STORE_MULTIPLE，掩码从
 * 第 0 位起连续：带空位的掩码不能把值写到掩码位对应的字上（见该函数的注释）。
 * 每次存出之后等存储完成再装下一组（存储读源寄存器的时刻没有保证，不复用还在
 * 存的寄存器）。最后清理并失效 L2 与 LSC：命令流的写与 IDVS 读索引走的缓存路径
 * 不一定相同。 */
static void
polygon_mode_variant_apply(struct panvk_cmd_buffer *cmdbuf,
                           const struct panvk_polygon_mode_trace_rec *rec)
{
   if (rec->variant == PANVK_POLYGON_MODE_VARIANT_NONE)
      return;

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const uint32_t prims =
      rec->instance_count ? rec->input_primitives / rec->instance_count : 0;
   const uint32_t words = prims * rec->max_indices;
   const bool copies = panvk_polygon_mode_variant_copies(rec->variant);
   const struct panvk_polygon_mode_variant_args args = {
      .variant = rec->variant,
      .keep_mask = rec->keep_mask,
      .indices = rec->override_indices,
      .index_count = rec->override_count,
      .primitives = prims,
      .max_indices = rec->max_indices,
   };
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index tmp = cs_scratch_reg64(b, 2);

   cs_move64_to(b, addr, rec->indices_gpu);

   if (copies) {
      cs_move64_to(b, tmp, rec->variant_tmp_gpu);

      for (uint32_t base = 0; base < words;
           base += PANVK_POLYGON_MODE_VARIANT_GROUP) {
         const uint32_t n =
            MIN2(PANVK_POLYGON_MODE_VARIANT_GROUP, words - base);
         struct cs_index data =
            cs_scratch_reg_tuple(b, PM_VARIANT_DATA_REG, n);

         cs_load_to(b, data, addr, BITFIELD_MASK(n), base * sizeof(uint32_t));
         cs_flush_loads(b);
         cs_store(b, data, tmp, BITFIELD_MASK(n), base * sizeof(uint32_t));
         cs_flush_stores(b);
      }
   }

   for (uint32_t base = 0; base < words;
        base += PANVK_POLYGON_MODE_VARIANT_GROUP) {
      uint32_t values[PANVK_POLYGON_MODE_VARIANT_GROUP];
      const uint32_t mask =
         panvk_polygon_mode_variant_group(&args, base, values);

      if (mask == 0)
         continue;

      u_foreach_bit(j, mask) {
         struct cs_index reg = cs_scratch_reg32(b, PM_VARIANT_DATA_REG + j);

         if (copies)
            cs_load32_to(b, reg, tmp, values[j] * sizeof(uint32_t));
         else
            cs_move32_to(b, reg, values[j]);
      }
      cs_flush_loads(b);

      struct panvk_polygon_mode_store_run runs[PANVK_POLYGON_MODE_VARIANT_GROUP];
      const unsigned run_count =
         panvk_polygon_mode_store_runs(mask, runs, ARRAY_SIZE(runs));

      for (unsigned r = 0; r < run_count; r++) {
         cs_store(b,
                  cs_scratch_reg_tuple(b, PM_VARIANT_DATA_REG + runs[r].first,
                                       runs[r].count),
                  addr, BITFIELD_MASK(runs[r].count),
                  (base + runs[r].first) * sizeof(uint32_t));
      }
      cs_flush_stores(b);
   }

   struct cs_index flush_id = cs_scratch_reg32(b, PM_VARIANT_DATA_REG);

   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN_AND_INVALIDATE,
                   MALI_CS_FLUSH_MODE_CLEAN_AND_INVALIDATE,
                   MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                   cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));
}

/* PANVK_DEBUG=polygon_mode_draw：光栅化段那次 RUN_IDVS 发出之后，把 IDVS 的 0～60
 * 号寄存器与 TILER_CTX 指向的 tiler 描述符的前 16 个字存进转储缓冲（布局见
 * panvk_polygon_mode_draw.h）。RUN_IDVS 在发出时读寄存器，此后到这里只有分层循环
 * 改过 TILER_CTX，并已拨回第一个描述符，存下的就是它用的值。覆盖位与视口 sysval
 * 不在寄存器里，由 CPU 记下。 */
static void
polygon_mode_draw_capture(struct panvk_cmd_buffer *cmdbuf,
                          struct panvk_polygon_mode_trace_rec *rec,
                          struct mali_primitive_flags_packed flags_override)
{
   if (rec->draw_dump_gpu == 0)
      return;

   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_graphics_sysvals *sysvals = &cmdbuf->state.gfx.sysvals;
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index tiler_words =
      cs_scratch_reg_tuple(b, 2, PANVK_POLYGON_MODE_DRAW_TILER_WORDS);

   rec->flags_override = flags_override.opaque[0];
   rec->viewport_scale[0] = sysvals->viewport.scale.x;
   rec->viewport_scale[1] = sysvals->viewport.scale.y;
   rec->viewport_scale[2] = sysvals->viewport.scale.z;
   rec->viewport_offset[0] = sysvals->viewport.offset.x;
   rec->viewport_offset[1] = sysvals->viewport.offset.y;
   rec->viewport_offset[2] = sysvals->viewport.offset.z;

   cs_move64_to(b, addr, rec->draw_dump_gpu);

   for (unsigned i = 0; i < PANVK_POLYGON_MODE_DRAW_SR_COUNT; i += 16) {
      const unsigned n = MIN2(16u, PANVK_POLYGON_MODE_DRAW_SR_COUNT - i);

      cs_store(b, cs_reg_tuple(b, i, n), addr, BITFIELD_MASK(n),
               i * sizeof(uint32_t));
   }

   cs_load_to(b, tiler_words, cs_sr_reg64(b, IDVS, TILER_CTX),
              BITFIELD_MASK(PANVK_POLYGON_MODE_DRAW_TILER_WORDS), 0);
   cs_store(b, tiler_words, addr,
            BITFIELD_MASK(PANVK_POLYGON_MODE_DRAW_TILER_WORDS),
            PANVK_POLYGON_MODE_DRAW_TILER_OFFSET * sizeof(uint32_t));
   cs_flush_stores(b);
}

/* PANVK_DEBUG=polygon_mode_readback：光栅化段那次 RUN_IDVS 之后，等它完成、清理并
 * 失效缓存，再把位置 FIFO 拷进读回缓冲（布局见 panvk_polygon_mode_gs.h 的"读回
 * 位置 FIFO"）。
 *
 * 几何缓冲的地址取 TILER_CTX 指向的 tiler 描述符第 8、9 个字（这次绘制实际用的
 * 那份）：低 12 位是大小右移 12 位，减去 PANVK_CSF_GEOM_BUF_SIZE >> 12 得到地址。
 * 原值另存进头部，读回时可核对大小编码与这里的假设相同。heap 描述符的地址在
 * 第 6、7 个字。拷贝按每次 8 个字循环，用 0～13 号暂存寄存器。视口 sysval 由 CPU
 * 记下，读回时算窗口坐标。 */
static void
polygon_mode_readback_capture(struct panvk_cmd_buffer *cmdbuf,
                              struct panvk_polygon_mode_trace_rec *rec)
{
   if (rec->readback_gpu == 0)
      return;

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_graphics_sysvals *sysvals = &cmdbuf->state.gfx.sysvals;
   struct cs_index src = cs_scratch_reg64(b, 0);
   struct cs_index dst = cs_scratch_reg64(b, 2);
   struct cs_index counter = cs_scratch_reg32(b, 4);
   struct cs_index flush_id = cs_scratch_reg32(b, 5);
   struct cs_index data = cs_scratch_reg_tuple(b, 6, 8);

   rec->viewport_scale[0] = sysvals->viewport.scale.x;
   rec->viewport_scale[1] = sysvals->viewport.scale.y;
   rec->viewport_scale[2] = sysvals->viewport.scale.z;
   rec->viewport_offset[0] = sysvals->viewport.offset.x;
   rec->viewport_offset[1] = sysvals->viewport.offset.y;
   rec->viewport_offset[2] = sysvals->viewport.offset.z;

   cs_wait_slots(b, dev->csf.sb.all_iters_mask);
   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN_AND_INVALIDATE,
                   MALI_CS_FLUSH_MODE_CLEAN_AND_INVALIDATE,
                   MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                   cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));

   /* 头部：几何缓冲字段、heap 描述符地址（tiler 描述符第 6～9 个字），再从 heap
    * 描述符读 8 个字。 */
   cs_move64_to(b, dst, rec->readback_gpu);
   cs_load_to(b, cs_scratch_reg_tuple(b, 6, 4), cs_sr_reg64(b, IDVS, TILER_CTX),
              BITFIELD_MASK(4), 6 * sizeof(uint32_t));
   cs_flush_loads(b);
   cs_store(b, cs_scratch_reg_tuple(b, 8, 2), dst, BITFIELD_MASK(2), 0);
   cs_store(b, cs_scratch_reg_tuple(b, 6, 2), dst, BITFIELD_MASK(2),
            2 * sizeof(uint32_t));
   cs_flush_stores(b);
   cs_add64(b, src, cs_scratch_reg64(b, 6), 0);
   cs_load_to(b, data, src, BITFIELD_MASK(8), 0);
   cs_flush_loads(b);
   cs_store(b, data, dst, BITFIELD_MASK(8),
            PANVK_POLYGON_MODE_FIFO_HEAP_DESC_WORD * sizeof(uint32_t));
   cs_flush_stores(b);

   /* 几何缓冲的内容。 */
   cs_load64_to(b, src, cs_sr_reg64(b, IDVS, TILER_CTX), 8 * sizeof(uint32_t));
   cs_flush_loads(b);
   cs_add64(b, src, src, -(int32_t)(PANVK_CSF_GEOM_BUF_SIZE >> 12));
   cs_add64(b, dst, dst,
            PANVK_POLYGON_MODE_FIFO_HEADER_WORDS * sizeof(uint32_t));
   cs_move32_to(b, counter, PANVK_CSF_GEOM_BUF_SIZE / (8 * sizeof(uint32_t)));
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_load_to(b, data, src, BITFIELD_MASK(8), 0);
      cs_flush_loads(b);
      cs_store(b, data, dst, BITFIELD_MASK(8), 0);
      cs_flush_stores(b);
      cs_add64(b, src, src, 8 * sizeof(uint32_t));
      cs_add64(b, dst, dst, 8 * sizeof(uint32_t));
      cs_add32(b, counter, counter, -1);
   }
}

/* 逐图元分次绘制的循环计数：17 号是 emit_idvs 的分层循环计数，0～3 号是追踪
 * 暂存，16 号在 rast 绘制里没有别的用处。 */
#define PM_SPLIT_COUNTER_REG 16u

/* 候选修法"逐图元分次绘制"（PANVK_DEBUG=polygon_mode_split，见
 * panvk_polygon_mode_gs.h 的 panvk_polygon_mode_split_count）：返回光栅化段要拆成
 * 几次 RUN_IDVS，不拆时为 0。用上与不适用各写一行日志，进程内各前 16 次。 */
static uint32_t
polygon_mode_split_prepare(struct panvk_cmd_buffer *cmdbuf,
                           const struct panvk_shader *gs,
                           const struct panvk_gs_draw_addrs *addrs,
                           unsigned index_size_B)
{
   static unsigned applied, rejected;

   if (!PANVK_DEBUG(POLYGON_MODE_SPLIT) || !gs->is_polygon_mode)
      return 0;

   const bool multi_td =
      layer_count_unknown(cmdbuf) ||
      cmdbuf->state.gfx.render.layer_count > MAX_LAYERS_PER_TILER_DESC;
   const char *why = NULL;
   const uint32_t count = panvk_polygon_mode_split_count(
      gs->gs_info.mode == MESA_PRIM_POINTS, index_size_B == 4, addrs->dynamic,
      multi_td, addrs->rast_instance_count, addrs->rast_index_count,
      gs->gs_info.max_indices, &why);

   if (why != NULL) {
      const unsigned n = p_atomic_inc_return(&rejected);

      if (n <= 16)
         mesa_logw("panvk: polygon mode split not applied on command buffer "
                   "%p (#%u): %s (index count %u, instance count %u, %u index "
                   "slot(s) per primitive)",
                   (void *)cmdbuf, n, why,
                   addrs->dynamic ? 0 : addrs->rast_index_count,
                   addrs->dynamic ? 0 : addrs->rast_instance_count,
                   gs->gs_info.max_indices);
      return 0;
   }

   const unsigned n = p_atomic_inc_return(&applied);

   if (n <= 16)
      mesa_logi("panvk: polygon mode split applied on command buffer %p (#%u): "
                "rast segment drawn as %u RUN_IDVS of %u index slot(s), "
                "index_offset 0 to %u step %u",
                (void *)cmdbuf, n, count, gs->gs_info.max_indices,
                (count - 1) * gs->gs_info.max_indices,
                gs->gs_info.max_indices);

   return count;
}

/* rk3588gpu-win：几何路径的 rast 绘制。画的是 poly 生成的索引：动态形状
 * 用主 GS 写的 u32 输出索引缓冲，STATIC_INDEXED 用命令缓冲里拷好的 u8 静态索引，
 * 其余不带索引。直接绘制的数量与实例数取自 poly_geometry_params.draw，由 CPU 填
 * 好；间接绘制与图元重启的数量只有 GPU 知道，同一处由 setup 内核填。这里用
 * cs_load_to 从内存装前两个字 INDEX_COUNT、INSTANCE_COUNT；索引形状再装第三个字
 * INDEX_OFFSET，非索引形状写 0（写法照 gallium 的 csf_launch_gs_rast）。
 * 各段计算刚写过这些缓冲，发之前先等它们写完、失效只读缓存。
 */
static void
emit_gs_rast_idvs(struct panvk_cmd_buffer *cmdbuf,
                  const struct panvk_draw_info *draw,
                  const struct panvk_shader *gs,
                  const struct panvk_gs_draw_addrs *addrs)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const uint32_t index_size_B = poly_gs_index_size(gs->gs_info.shape);
   struct panvk_draw_info rast_draw = *draw;

   /* PRIMITIVE_FLAGS 的索引类型是每次绘制的覆盖位，按 rast 自己的索引大小取。
    * 展开的形状不带索引，写 0。 */
   rast_draw.index.size =
      gs->gs_info.rast_expand_vertices != 0 ? 0 : index_size_B;

   struct mali_primitive_flags_packed flags_override =
      get_tiler_flags_override(&rast_draw);

   /* 线框与点填充的调试记录只建在直接绘制上（cmd_gs_upload_direct_params）。 */
   struct panvk_polygon_mode_trace_rec *pm_rec =
      !addrs->dynamic && addrs->polygon_mode_rec != 0 &&
            addrs->polygon_mode_rec <= cmdbuf->polygon_mode_trace.count
         ? &cmdbuf->polygon_mode_trace.recs[addrs->polygon_mode_rec - 1]
         : NULL;

   const uint32_t split =
      polygon_mode_split_prepare(cmdbuf, gs, addrs, index_size_B);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   if (pm_rec != NULL)
      polygon_mode_variant_apply(cmdbuf, pm_rec);

   cs_update_vt_ctx(b) {
      cs_move32_to(b, cs_sr_reg32(b, IDVS, GLOBAL_ATTRIBUTE_OFFSET), 0);

      /* rk3588gpu-win：rast 按图元展开的形状（poly_gs_info 的 rast_expand_vertices、
       * rast_expand_prims，重心坐标与按顶点输入的绘制）：无索引、画
       * u_decomposed_prim(mode) 的列表，每实例 rast_expand_prims 个图元、每图元
       * rast_expand_vertices 个顶点；实例数是几何着色器的总调用数（grid[0] ×
       * grid[1]）。直接绘制时这个数由 CPU 填（input_primitives），间接绘制与图元
       * 重启时由 setup 内核写进参数缓冲。画多了不影响结果：超出本实例图元数的
       * 顶点由 rast 把位置写成 NaN 丢弃。 */
      const uint32_t expand_n = gs->gs_info.rast_expand_vertices;

      if (expand_n != 0) {
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_COUNT),
                      gs->gs_info.rast_expand_prims * expand_n);

         if (addrs->dynamic) {
            struct cs_index addr = cs_scratch_reg64(b, 0);

            cs_move64_to(b, addr,
                         addrs->geometry_params +
                            offsetof(struct poly_geometry_params,
                                     input_primitives));
            cs_load32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT), addr, 0);
            cs_wait_slot(b, 0);
         } else {
            cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT),
                         addrs->input_primitives);
         }

         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), 0);
         cs_move64_to(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER), 0);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE), 0);
      } else if (addrs->dynamic) {
         /* draw 的头两个字是索引数、实例数，对应 IDVS 的 INDEX_COUNT 与
          * INSTANCE_COUNT。第三个字只有索引形状才是索引偏移（动态形状是 setup
          * 内核分的 heap 偏移，图元重启是展开后的偏移）；非索引形状它是间接
          * 命令的起始顶点，IDVS 的 INDEX_OFFSET 要写 0，不能装。起始顶点与
          * 起始实例对 rast 没有意义，都填 0。 */
         struct cs_index addr = cs_scratch_reg64(b, 0);

         cs_move64_to(b, addr,
                      addrs->geometry_params + PANVK_GS_DRAW_PARAMS_OFFSET);
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 2), addr,
                    BITFIELD_MASK(2), 0);
         if (poly_gs_indexed(gs->gs_info.shape))
            cs_load32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), addr,
                         2 * sizeof(uint32_t));
         else
            cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
         cs_wait_slot(b, 0);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), 0);

         /* 动态形状的输出索引缓冲在主 GS 之后从堆起点按 first_index 偏移；
          * 静态索引形状用命令缓冲里的 U8 拓扑；其余形状不索引。
          * rk3588gpu-win：堆每条 GPU 队列一块，起点录制期不知道，
          * 从子队列上下文装载执行队列的堆起点。 */
         if (index_size_B == 4) {
            cs_load64_to(b, addr, cs_subqueue_ctx_reg(b),
                         offsetof(struct panvk_cs_subqueue_context,
                                  poly_heap_buffer));
            cs_move_reg64(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER), addr);
            cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                         PANVK_POLY_HEAP_SIZE);
         } else if (index_size_B == 1) {
            cs_move64_to(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER),
                         addrs->raster_index_buffer);
            cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                         addrs->rast_index_count);
         } else {
            cs_move64_to(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER), 0);
            cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE), 0);
         }
      } else {
         /* 分次绘制时每次画一个图元的索引槽，INDEX_OFFSET 在下面的循环里加。 */
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_COUNT),
                      split ? gs->gs_info.max_indices
                            : addrs->rast_index_count);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT),
                      addrs->rast_instance_count);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
         /* 对照变体 SHIFT_LAST 把索引值加 8、顶点偏移写 -8，其余情况为 0。 */
         cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET),
                      (uint32_t)panvk_polygon_mode_variant_vertex_offset(
                         pm_rec ? pm_rec->variant
                                : PANVK_POLYGON_MODE_VARIANT_NONE));
         cs_move64_to(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER),
                      addrs->raster_index_buffer);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                      addrs->rast_index_count * index_size_B);
      }

      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   }

   if (split > 1) {
      /* 每次 RUN_IDVS 在发出时读寄存器，发完再把 INDEX_OFFSET 推到下一个图元。
       * 循环结束时 INDEX_OFFSET 是 split × max_indices，绘制转储存下的是这个值。 */
      struct cs_index counter = cs_scratch_reg32(b, PM_SPLIT_COUNTER_REG);

      cs_move32_to(b, counter, split);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         emit_idvs(cmdbuf, flags_override, cs_undef(), 17, 0);
         cs_add32(b, counter, counter, -1);
         cs_update_vt_ctx(b) {
            cs_add32(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET),
                     cs_sr_reg32(b, IDVS, INDEX_OFFSET),
                     gs->gs_info.max_indices);
         }
      }
   } else {
      emit_idvs(cmdbuf, flags_override, cs_undef(), 17, 0);
   }

   if (pm_rec != NULL) {
      polygon_mode_draw_capture(cmdbuf, pm_rec, flags_override);
      polygon_mode_readback_capture(cmdbuf, pm_rec);
   }

   /* 上面把 INDEX_BUFFER 换成了 rast 的缓冲：下一次绘制要把应用的索引缓冲写回
    * 寄存器，这里把索引缓冲的状态置脏。 */
   gfx_state_set_dirty(cmdbuf, IB);
}

/* 有细分的 rast 绘制。细分器把每个补丁的域点索引写进 heap 上的 u32 索引缓冲，
 * 前缀和写一份输出绘制参数（数量、实例数、首个索引、索引基址、首个实例）；这里
 * 从内存把它们装进 IDVS 的寄存器，再发 RUN_IDVS。写法和 hk 的
 * agx_draw_indexed_indirect(gfx->tess.out_draws, heap 起点, heap 大小, U32, false)
 * 相同：
 *
 *  - 索引宽度固定 u32，图元重启关（前缀和写的索引里没有分隔值，全 1 会被当成
 *    顶点号）。
 *  - INDEX_BUFFER 指向 poly heap 的起点、大小是整块 heap。索引缓冲在 heap 里的
 *    偏移由 out_draws 的第三个字（首个索引，按元素算）给出，装进 INDEX_OFFSET。
 *    不把 INDEX_BUFFER 装成 p->index_buffer：那个地址已经含偏移，再装首个索引
 *    会偏移两次；而且命令流里没有乘法，算不出从偏移起的字节数。
 *  - 实例数是前缀和写的 1：所有实例的补丁在同一个索引缓冲里展开。
 */
static void
emit_tess_rast_idvs(struct panvk_cmd_buffer *cmdbuf,
                    const struct panvk_draw_info *draw,
                    const struct panvk_tess_draw_addrs *addrs)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_draw_info rast_draw = *draw;
   struct mali_primitive_flags_packed flags_override;

   /* PRIMITIVE_FLAGS 的索引类型是每次绘制的覆盖位，按 rast 自己的索引大小取。 */
   rast_draw.index.size = sizeof(uint32_t);
   flags_override = get_tiler_flags_override(&rast_draw);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   cs_update_vt_ctx(b) {
      struct cs_index out_draws = cs_scratch_reg64(b, 0);

      cs_move32_to(b, cs_sr_reg32(b, IDVS, GLOBAL_ATTRIBUTE_OFFSET), 0);

      /* 头两个字是索引数、实例数，第三个字是首个索引（按元素算）。三个字都由
       * 细分前缀和写，刚从计算段出来，装之前已补过等待与只读缓存失效。 */
      cs_move64_to(b, out_draws, addrs->out_draws);
      cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 2), out_draws,
                 BITFIELD_MASK(2), 0);
      cs_load32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), out_draws,
                   2 * sizeof(uint32_t));
      cs_wait_slot(b, 0);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), 0);

      /* 索引缓冲是堆里分出来的一段：基址是堆起点，偏移由首个索引给出。
       * 大小用整块堆，与 hk 一样；从堆起点起算，不会越过堆的末尾。
       * rk3588gpu-win：堆每条 GPU 队列一块，起点录制期不知道，
       * 从子队列上下文装载执行队列的堆起点。 */
      cs_load64_to(b, out_draws, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context,
                            poly_heap_buffer));
      cs_move_reg64(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER), out_draws);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                   PANVK_POLY_HEAP_SIZE);

      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   }

   emit_idvs(cmdbuf, flags_override, cs_undef(), 17, 0);

   /* 上面把 INDEX_BUFFER 换成了细分器的缓冲：下一次绘制要把应用的索引缓冲写回
    * 寄存器，这里把索引缓冲的状态置脏。 */
   gfx_state_set_dirty(cmdbuf, IB);
}

/* 不写位置、带流输出的绘制发了 rast 段时写一行诊断。受 RK_VK_TESS_DIAG 控制（与
 * 细分、16 位槽的诊断同一个开关）：前 16 次与之后每 1024 次各写一行。读回的流输出
 * 不对时，这一行把"rast 段没有发"与"发了但写进去的值不对"分开，并给出 rast 段的
 * 索引数与实例数（动态网格的绘制这两个数在 GPU 上，写 0）。 */
static void
xfb_no_position_diag(const struct panvk_cmd_buffer *cmdbuf,
                     const struct panvk_shader *gs,
                     const struct panvk_gs_draw_addrs *addrs)
{
   static unsigned counter;
   const unsigned n = p_atomic_inc_return(&counter);

   if (n > 16 && (n % 1024) != 0)
      return;

   mesa_logi("panvk: xfb diag: command buffer %p, draw without a position "
             "emits the rast segment of the %s geometry shader for transform "
             "feedback: %u input primitive(s), rast index count %u, rast "
             "instance count %u, dynamic grid %d, transform feedback active %d "
             "(#%u)",
             (void *)cmdbuf, gs->is_passthrough ? "passthrough" : "application",
             addrs->input_primitives,
             addrs->dynamic ? 0 : addrs->rast_index_count,
             addrs->dynamic ? 0 : addrs->rast_instance_count,
             (int)addrs->dynamic, (int)cmdbuf->state.gfx.xfb.active, n);
}

/* 多视图渲染里绑了几何着色器的绘制：每个视图发一遍 emit（见 panvk_view_index.h）。
 * 其余绘制照原样发一次。emit 发的是绑定已经定好之后的整次绘制，每一遍与应用连续
 * 发的两次绘制一样各自准备参数缓冲、派发链与 rast 段，只有 draw->view 不同。
 */
static void
draw_per_view(struct panvk_cmd_buffer *cmdbuf, struct panvk_draw_info *draw,
              void (*emit)(struct panvk_cmd_buffer *, struct panvk_draw_info *))
{
   const uint32_t views = panvk_gs_view_passes(
      get_gs(cmdbuf) != NULL, cmdbuf->state.gfx.render.view_mask);

   if (views == 0) {
      emit(cmdbuf, draw);
      return;
   }

   u_foreach_bit(view, views) {
      draw->view.mask = BITFIELD_BIT(view);
      emit(cmdbuf, draw);
      draw->view.repeat = true;
   }

   draw->view.mask = 0;
   draw->view.repeat = false;

   /* TILER_FLAGS 里留着最后一遍的 view_mask：把几何着色器的状态置脏，下一次绘制
    * 重写这个寄存器（set_tiler_idvs_flags）。 */
   gfx_state_set_dirty(cmdbuf, GS);
}

/* 绘制入口按"硬件顶点阶段没有二进制"跳过一次绘制时写一行原因：对象（命令缓冲）、
 * 哪个阶段、流输出项数与软件变体的字节数。前 4 次与之后每 1024 次各写一行。
 *
 * 不写位置、也不捕获流输出的绘制没有可画的，跳过是规范允许的结果，记 info；带流
 * 输出信息而软件变体没有二进制是驱动的编译判据与绑定判据对不上，记 warning。 */
static void
draw_skip_without_vs_log(const struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_draw_info *draw, const char *stage,
                         unsigned xfb_outputs, size_t sw_bin_size)
{
   static unsigned counter;
   const unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   if (xfb_outputs != 0) {
      mesa_logw("panvk: draw on command buffer %p skipped: the %s shader has "
                "%u transform feedback output(s) but its software variant has "
                "no binary (%zu bytes), so the geometry chain cannot capture "
                "them; vertices %u, instances %u (#%u)",
                (const void *)cmdbuf, stage, xfb_outputs, sw_bin_size,
                draw->vertex.count, draw->instance.count, n);
      return;
   }

   mesa_logi("panvk: draw on command buffer %p skipped: the hardware variant "
             "of the %s shader has no binary (it writes no position), no "
             "application geometry shader is bound and the shader has no "
             "transform feedback output; vertices %u, instances %u (#%u)",
             (const void *)cmdbuf, stage, draw->vertex.count,
             draw->instance.count, n);
}

/* 直接绘制在准备或派发链里失败、整次绘制被丢弃时写一行：对象（命令缓冲）、哪一步、
 * 返回值与绘制的数量。每一步前 4 次与之后每 1024 次各写一行。各步内部多半已经写了
 * 更细的原因；这一行保证任何一条丢弃路径在日志里都有记录。 */
enum panvk_draw_drop_step {
   PANVK_DRAW_DROP_GS_PARAMS,
   PANVK_DRAW_DROP_TESS_PARAMS,
   PANVK_DRAW_DROP_PREPARE,
   PANVK_DRAW_DROP_GS_CHAIN,
   PANVK_DRAW_DROP_TESS_CHAIN,
   PANVK_DRAW_DROP_AFTER_COMPUTE,
   PANVK_DRAW_DROP_STEP_COUNT,
};

static void
draw_drop_log(const struct panvk_cmd_buffer *cmdbuf,
              const struct panvk_draw_info *draw,
              enum panvk_draw_drop_step step, VkResult result)
{
   static const char *const names[PANVK_DRAW_DROP_STEP_COUNT] = {
      [PANVK_DRAW_DROP_GS_PARAMS] = "the geometry parameter buffers",
      [PANVK_DRAW_DROP_TESS_PARAMS] = "the tessellation parameter buffers",
      [PANVK_DRAW_DROP_PREPARE] = "the draw state (prepare_draw)",
      [PANVK_DRAW_DROP_GS_CHAIN] = "the geometry dispatch chain",
      [PANVK_DRAW_DROP_TESS_CHAIN] = "the tessellation dispatch chain",
      [PANVK_DRAW_DROP_AFTER_COMPUTE] =
         "the draw state after the compute dispatches",
   };
   static unsigned counter[PANVK_DRAW_DROP_STEP_COUNT];
   const unsigned n = p_atomic_inc_return(&counter[step]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: draw on command buffer %p dropped: %s could not be set "
             "up (VkResult %d); vertices %u, instances %u, index size %u (#%u "
             "of this kind)",
             (const void *)cmdbuf, names[step], (int)result,
             draw->vertex.count, draw->instance.count, draw->index.size, n);
}

static void panvk_cmd_draw_bound(struct panvk_cmd_buffer *cmdbuf,
                                 struct panvk_draw_info *draw);

static void
panvk_cmd_draw_body(struct panvk_cmd_buffer *cmdbuf, struct panvk_draw_info *draw)
{
   /* rk3588gpu-win：网格光栅段。硬件顶点阶段是驱动按输出槽生成的光栅段，应用的顶点、
    * 外壳、域与几何阶段都不参与；没有应用的顶点着色器，也没有顶点缓冲与输入装配。
    * 无顶点着色器的跳过判定与两套内部几何着色器的选路都不适用，直接进绘制的后面
    * 几段。 */
   if (draw->mesh_rast) {
      draw_per_view(cmdbuf, draw, panvk_cmd_draw_bound);
      return;
   }

   const struct panvk_shader_variant *vs =
      panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader);

   /* If there's no vertex shader, we can skip the draw.
    *
    * rk3588gpu-win：应用的几何着色器自己生成图元，顶点着色器编出空二进制时也要画（见
    * panvk_draw_skip_without_vs）。要在下面绑内部几何着色器之前判：那时绑着的
    * 只可能是应用的，或上一次绘制留下的内部几何着色器（is_passthrough）。
    *
    * rk3588gpu-win：有细分时一律不跳过。顶点着色器的软件变体与外壳着色器在细分派发
    * 链里按计算作业执行，它们写内存的结果不依赖域着色器的硬件变体；域着色器
    * 不写位置、硬件变体是空二进制时，panvk_cmd_draw_bound 照发派发链，rast 改为
    * 全屏屏障绘制（理由见 panvk_draw_skip_without_vs）。
    *
    * rk3588gpu-win：最后一个光栅化前阶段只写流输出、不写位置时，硬件变体同样是空
    * 二进制，但捕获由软件变体与直通几何着色器完成，不能跳过：下面的
    * cmd_gs_bind_passthrough 为它绑直通几何着色器，绘制走几何链。元操作的绘制
    * 不绑直通几何着色器，不算。
    */
   const struct panvk_shader *bound_gs = get_gs(cmdbuf);
   const struct panvk_shader *bound_tes = get_tes(cmdbuf);
   const struct panvk_shader *xfb_src =
      bound_tes ? bound_tes : cmdbuf->state.gfx.vs.shader;
   const bool hw_vs_has_binary =
      bound_tes
         ? panvk_priv_mem_check_alloc(
              panvk_shader_tes_variant(bound_tes, PANVK_TES_VARIANT_HW)->spd)
         : panvk_priv_mem_check_alloc(vs->spd);
   const unsigned xfb_outputs =
      !cmdbuf->state.gfx.vk_meta && xfb_src->xfb_info != NULL
         ? xfb_src->xfb_info->output_count
         : 0;
   const size_t sw_bin_size =
      (bound_tes
          ? panvk_shader_tes_variant(bound_tes, PANVK_TES_VARIANT_SW)
          : panvk_shader_vs_variant(xfb_src, PANVK_VS_VARIANT_SW))
         ->bin_size;
   if (panvk_draw_skip_without_vs(
          hw_vs_has_binary, bound_gs != NULL && !bound_gs->is_passthrough,
          xfb_outputs != 0 && sw_bin_size != 0, bound_tes != NULL)) {
      draw_skip_without_vs_log(cmdbuf, draw,
                               bound_tes ? "tessellation evaluation" : "vertex",
                               xfb_outputs, sw_bin_size);
      return;
   }

   /* rk3588gpu-win：多边形模式 LINE/POINT 的选路。要在直通绑定之前：两套
    * 内部几何着色器共用一个绑定槽，这一边先把绑定定下来（含解绑），那一边见到
    * 绑着的多边形模式几何着色器就跳过。能力没报或模式是 FILL 的绘制在这里只判
    * 几个标志，命令流不变。 */
   if (!panvk_per_arch(cmd_gs_bind_polygon_mode)(cmdbuf, draw, false))
      return;

   /* rk3588gpu-win：没有应用的几何着色器、而顶点着色器带流输出或拓扑是邻接
    * 时，生成并绑定内部直通几何着色器。要在 get_gs 之前：绑定之后后面的准备与
    * 派发链都按"有几何着色器"走。不需要的绘制在这里只判几个标志，命令流不变。
    *
    * rk3588gpu-win：顶点着色器写内存时也在这里绑（不带流输出），见
    * cmd_gs_bind_passthrough。
    */
   if (!panvk_per_arch(cmd_gs_bind_passthrough)(cmdbuf))
      return;

   draw_per_view(cmdbuf, draw, panvk_cmd_draw_bound);
}

/* 条件渲染：录制这次绘制期间发出的预编译内核（输入装配与顶点调用的统计、图元
 * 生成查询、几何与细分的准备内核）各自受谓词控制，由 dispatch_precomp 包上。
 * 绘制自身的 RUN_IDVS 与各段 RUN_COMPUTE 另在各发作业处包装。 */
static void
panvk_cmd_draw(struct panvk_cmd_buffer *cmdbuf, struct panvk_draw_info *draw)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);

   panvk_cmd_draw_body(cmdbuf, draw);
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

/* rk3588gpu-win：网格光栅段的一次绘制。顶点号按 panvk_mesh_layout.h 的算式给出组、图元
 * 与角，所以不带索引、只有一个实例、首个顶点为 0。顶点数取自 vertex_count_addr
 * 指向的 32 位字：压缩后的顶点数只有 GPU 才知道，命令流在每批之前把它从控制块抄进
 * 命令缓冲内存的那一个字。其余步骤与 panvk_cmd_draw_bound 的网格一支相同，只是把
 * IDVS 顶点数寄存器的写入换成一次从内存的装入，照 panvk_cmd_draw_indirect_body 装
 * 这一组寄存器的写法。
 *
 * stats_vertex_count 不进 IDVS：它按最大输出换算，只给按输入顶点数计数的统计当上界。
 */
void
panvk_per_arch(cmd_draw_mesh_rast)(struct panvk_cmd_buffer *cmdbuf,
                                   uint64_t vertex_count_addr,
                                   uint32_t stats_vertex_count)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   struct panvk_draw_info draw = {
      .vertex = {
         .base = 0,
         .count = stats_vertex_count,
      },
      .instance = {
         .base = 0,
         .count = 1,
      },
      .mesh_rast = true,
   };
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);
   const bool writes_position = pre_raster_writes_position(cmdbuf);
   VkResult result;

   cmdbuf->state.gfx.fs.required =
      fs_required(&cmdbuf->state.gfx, &cmdbuf->vk.dynamic_graphics_state);

   /* 输入装配与顶点调用的统计：网格的取值都是 0（见 update_ia_stats_query）。 */
   update_ia_stats_query(cmdbuf, &draw);

   /* 网格的光栅段不是应用的绘制：图元生成查询按网格的输出算，不按这组占位顶点
    * 换算，与 panvk_cmd_draw_bound 的同名判定相同，这里不调它。 */
   panvk_per_arch(cmd_gs_compute_reset_idvs)(cmdbuf);

   result = prepare_draw(cmdbuf, &draw);
   if (result != VK_SUCCESS) {
      draw_drop_log(cmdbuf, &draw, PANVK_DRAW_DROP_PREPARE, result);
      goto out;
   }

   /* 光栅段不写位置时画出来的是未定义图元，补一次全屏屏障绘制让帧缓冲保持清屏色
    * （理由见 pre_raster_writes_position）。 */
   if (!writes_position) {
      panvk_cond_render(cmdbuf, b)
         panvk_per_arch(cmd_fb_barrier)(cmdbuf);
      goto out;
   }

   /* 顶点数从命令缓冲内存装。地址与值在这一处才定下来，装载完成之前不能发
    * RUN_IDVS：cs_flush_loads 等装这一组寄存器的计分板。装载写在 vt 上下文的
    * 包裹里：IDVS 的暂存寄存器在这个包裹之外只读。 */
   cs_move64_to(b, cs_scratch_reg64(b, 0), vertex_count_addr);

   cs_update_vt_ctx(b) {
      cs_load32_to(b, cs_sr_reg32(b, IDVS, INDEX_COUNT), cs_scratch_reg64(b, 0),
                   0);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, GLOBAL_ATTRIBUTE_OFFSET), 0);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT), 1);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), 0);
      /* NIR expects zero-based instance ID, but even if it did have an intrinsic to
       * load the absolute instance ID, we'd want to keep it zero-based to work
       * around Mali's limitation on non-zero firstInstance. */
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   }

   cs_flush_loads(b);

   /* 主段与统计内核刚在这条流上发过、写还没同步时，先等它们写完再发 IDVS。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   emit_idvs(cmdbuf, get_tiler_flags_override(&draw), cs_undef(), 17, 0);

out:
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

/* 直接绘制在几何着色器的绑定定好之后的部分。多视图渲染里绑了几何着色器时每个
 * 视图调一次，draw->view 给出这一遍的视图。 */
static void
panvk_cmd_draw_bound(struct panvk_cmd_buffer *cmdbuf,
                     struct panvk_draw_info *draw)
{
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader *tcs = get_tcs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   struct panvk_gs_draw_addrs gs_addrs;
   struct panvk_tess_draw_addrs tess_addrs;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   VkResult result;

   /* rk3588gpu-win：硬件顶点阶段写不写位置。不写时这次绘制不画图元，只执行
    * 副作用并让帧缓冲保持清屏色（见 pre_raster_writes_position）。 */
   const bool writes_position = pre_raster_writes_position(cmdbuf);

   /* Needs to be done before get_fs() is called because it depends on
    * fs.required being initialized. */
   cmdbuf->state.gfx.fs.required =
      fs_required(&cmdbuf->state.gfx, &cmdbuf->vk.dynamic_graphics_state);

   /* rk3588gpu-win：有几何着色器时先把两个参数缓冲备好，把地址写进
    * sysval。各段的推常量在 prepare_draw 里按这份 sysval 打包，所以要在它之前。
    * 直接绘制由 CPU 填；带图元重启时要先展开索引，参数缓冲由 setup 内核在 GPU 上
    * 填。flat_outputs 填片元着色器的平直输入槽：多边形模式的换法按它让平直输出取
    * 原三角形 provoking 顶点的值（panvk_polygon_mode_flat_corner），其余几何着色器
    * 不读。
    */
   if (gs) {
      const struct vk_input_assembly_state *ia =
         &cmdbuf->vk.dynamic_graphics_state.ia;
      const bool restart =
         draw->index.size && ia->primitive_restart_enable;

      if (restart) {
         /* 展开内核按应用原有的拓扑展开，展开后换成分解的列表图元，由
          * cmd_gs_prepare_gpu_params 处理。 */
         if (!panvk_per_arch(cmd_gs_prepare_gpu_params)(
                cmdbuf, draw, cmdbuf->state.gfx.vs.shader, &gs->gs_info,
                vk_topology_to_mesa(ia->primitive_topology),
                panvk_cmd_fs_flat_inputs(cmdbuf), false, &gs_addrs)) {
            draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_PARAMS,
                          VK_ERROR_UNKNOWN);
            return;
         }
      } else if (!panvk_per_arch(cmd_gs_upload_direct_params)(
                    cmdbuf, draw, cmdbuf->state.gfx.vs.shader, &gs->gs_info,
                    vk_topology_to_mesa(ia->primitive_topology),
                    panvk_cmd_fs_flat_inputs(cmdbuf), &gs_addrs)) {
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_PARAMS,
                       VK_ERROR_UNKNOWN);
         return;
      }

      cmdbuf->state.gfx.sysvals.poly.vertex_params = gs_addrs.vertex_params;
      cmdbuf->state.gfx.sysvals.poly.geometry_params = gs_addrs.geometry_params;
   } else if (tes) {
      /* 有细分、没有几何着色器：先把细分的 poly_tess_params 与四块命令缓冲内存
       * 备好，再备软件顶点着色器的 poly_vertex_params，把两个地址写进 sysval。
       * 三段程序的推常量在 prepare_draw 里按这份 sysval 打包，所以要在它之前。
       * 补丁控制点数取动态状态，实例在补丁里展开。 */
      if (!panvk_per_arch(cmd_tess_upload_direct_params)(cmdbuf, draw, tcs, tes,
                                                         &tess_addrs)) {
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_TESS_PARAMS,
                       VK_ERROR_UNKNOWN);
         return;
      }

      if (!panvk_per_arch(cmd_tess_upload_vertex_params)(
             cmdbuf, draw, cmdbuf->state.gfx.vs.shader)) {
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_TESS_PARAMS,
                       VK_ERROR_UNKNOWN);
         return;
      }
   }

   /* rk3588gpu-win：输入装配与顶点调用的统计。发在 prepare_draw 写 IDVS 寄存器
    * 之前：内核与 IDVS 共用 0～39 号暂存寄存器。 */
   update_ia_stats_query(cmdbuf, draw);

   /* rk3588gpu-win：网格光栅段不是应用的绘制：顶点号是驱动按输出槽编的占位，图元生成
    * 查询不能按它的顶点数换算。网格的图元生成计数在第二阶段与网格三项一起做。 */
   if (!draw->mesh_rast)
      update_prims_generated_query(cmdbuf, draw);

   /* rk3588gpu-win：网格光栅段之前刚发过主段的计算作业（命令录制在每一批里发），统计
    * 内核同样是计算作业。计算与 IDVS 共用 0～39 号暂存寄存器，所以这里按计算写过
    * 这些寄存器置脏，prepare_draw 按新状态重写 SRT、FAU、SPD、DCD 与 TSD。 */
   if (draw->mesh_rast)
      panvk_per_arch(cmd_gs_compute_reset_idvs)(cmdbuf);

   result = prepare_draw(cmdbuf, draw);
   if (result != VK_SUCCESS) {
      draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_PREPARE, result);
      return;
   }

   if (gs) {
      /* 各段的计算发在这条命令流上，发完 IDVS 的 0～39 号寄存器都被写过。按置脏
       * 后的状态重写一遍，再发 rast 的 IDVS。 */
      if (!panvk_per_arch(cmd_gs_launch_chain)(
             cmdbuf, gs, cmdbuf->state.gfx.vs.shader, draw, &gs_addrs)) {
         /* 没有输入图元（细分接几何着色器时是没有补丁）的绘制是合法的空绘制，
          * 派发链不发、也不算丢弃；其余才是失败。 */
         const bool empty =
            tes ? panvk_tess_direct_draw_is_empty(gs_addrs.tess.in_patches,
                                                  draw->instance.count)
                : panvk_gs_direct_draw_is_empty(gs_addrs.dynamic,
                                                gs_addrs.input_primitives,
                                                draw->instance.count);

         if (!empty)
            draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_CHAIN,
                          VK_ERROR_UNKNOWN);
         return;
      }

      result = prepare_after_gs_compute(cmdbuf, draw);
      if (result != VK_SUCCESS) {
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_AFTER_COMPUTE, result);
         return;
      }

      /* rk3588gpu-win：这个阶段不写位置时 rast 段画不出图元（见
       * pre_raster_writes_position）。副作用已经在派发链第一步的软件变体里执行
       * 完，补一次全屏屏障绘制，让帧缓冲保持清屏色。
       *
       * 带流输出的几何着色器不写位置时 rast 段照发：捕获是 rast 段写的，判据与
       * 理由见 panvk_gs_rast_needed。全屏屏障绘制排在它之后，两者互不影响（屏障
       * 绘制自己保存并写回它改的 IDVS 寄存器）。 */
      if (panvk_gs_rast_needed(writes_position, gs->gs_info.xfb)) {
         if (!writes_position && panvk_tls_env()->tess_diag)
            xfb_no_position_diag(cmdbuf, gs, &gs_addrs);

         emit_gs_rast_idvs(cmdbuf, draw, gs, &gs_addrs);
      }

      if (!writes_position) {
         panvk_cond_render(cmdbuf, b)
            panvk_per_arch(cmd_fb_barrier)(cmdbuf);
      }

      return;
   }

   if (tes) {
      /* 细分的三段与软件顶点着色器都发在这条命令流上，发完 IDVS 的 0～39 号
       * 寄存器都被写过。按置脏后的状态重写一遍，再发 rast 的 IDVS。 */
      if (!panvk_per_arch(cmd_tess_launch_chain)(
             cmdbuf, tcs, tes, cmdbuf->state.gfx.vs.shader, draw,
             &tess_addrs)) {
         /* 顶点数不足一个补丁或实例数为 0 的绘制是合法的空绘制，派发链不发、
          * 也不算丢弃；其余才是失败。 */
         if (!panvk_tess_direct_draw_is_empty(tess_addrs.in_patches,
                                              draw->instance.count))
            draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_TESS_CHAIN,
                          VK_ERROR_UNKNOWN);
         return;
      }

      result = prepare_after_gs_compute(cmdbuf, draw);
      if (result != VK_SUCCESS) {
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_AFTER_COMPUTE, result);
         return;
      }

      /* rk3588gpu-win：理由同上，判的是域着色器的硬件变体。 */
      if (!writes_position) {
         panvk_cond_render(cmdbuf, b)
            panvk_per_arch(cmd_fb_barrier)(cmdbuf);
         return;
      }

      emit_tess_rast_idvs(cmdbuf, draw, &tess_addrs);
      return;
   }

   /* rk3588gpu-win：顶点着色器不写位置时不发 IDVS，改发一次全屏屏障绘制，
    * 理由见 pre_raster_writes_position。 */
   if (!writes_position) {
      panvk_cond_render(cmdbuf, b)
         panvk_per_arch(cmd_fb_barrier)(cmdbuf);
      return;
   }

   cs_update_vt_ctx(b) {
      cs_move32_to(b, cs_sr_reg32(b, IDVS, GLOBAL_ATTRIBUTE_OFFSET), 0);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_COUNT), draw->vertex.count);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT),
                   draw->instance.count);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), draw->index.offset);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), draw->vertex.base);
      /* NIR expects zero-based instance ID, but even if it did have an
       * intrinsic to load the absolute instance ID, we'd want to keep it
       * zero-based to work around Mali's limitation on non-zero firstInstance
       * when a instance divisor is used.
       */
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   }

   /* rk3588gpu-win：几何各段或软件 VS 在这条流上发过、写还没同步时，等它写完
    * 再发 IDVS。没有发过计算时这条语句什么都不发，命令流与起点相同。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   emit_idvs(cmdbuf, get_tiler_flags_override(draw), cs_undef(), 17, 0);
}

/* rk3588gpu-win：带几何着色器的间接绘制。数量、两个参数缓冲与两个工作组数都
 * 由 setup 内核在 GPU 上填；图元重启还要先展开索引。带计数的间接绘制按
 * maxDrawCount 逐个发链，超过计数缓冲里的数量的那些用命令流条件跳过（cs_if 比较
 * 从计数缓冲读到的值）。
 *
 * 每次绘制把 5 字绘制命令从应用的间接缓冲拷进命令缓冲内存，setup 内核读那份副
 * 本：间接缓冲可以是设备内存，命令流读比 CPU 读安全，而且参数缓冲只有一份。
 *
 * 参数缓冲与工作组数每次循环复用（内容在 GPU 上填，不占命令缓冲内存）。复用要求
 * 上一次的 rast 先读完：循环开始前把 gs_compute_unsynced 置上，于是循环里第一段
 * 计算前的屏障会等全部 iter 槽（含上一次的 IDVS）。heap 的清零也发在循环体里，
 * 所以每次绘制从 0 开始分，上一次的分配不会累积到下一次。
 *
 * 循环的游标与剩余绘制数放命令缓冲内存：循环体用到的 0～12 与 17 号暂存寄存器都会
 * 被各段重写，放寄存器里活不过一次循环。循环次数用 16 号暂存寄存器（16 号不在
 * 循环体用到的那组里，留给它）。
 */
struct panvk_gs_indirect_state {
   uint64_t cursor;
   uint32_t draws_left;
};

/* 发一次间接绘制：拷绘制命令、发派发链、重写 IDVS 寄存器、发 rast。返回 false
 * 表示录制期要丢弃这次绘制（heap、内部程序或内存分配的问题，已写日志）。
 */
static bool
emit_gs_indirect_draw(struct panvk_cmd_buffer *cmdbuf,
                      struct panvk_draw_info *draw,
                      const struct panvk_shader *gs,
                      const struct panvk_gs_draw_addrs *addrs,
                      uint64_t state_addr)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index state = cs_scratch_reg64(b, 0);
   struct cs_index cursor = cs_scratch_reg64(b, 2);
   struct cs_index draws_left = cs_scratch_reg32(b, 12);
   VkResult result;
   bool ok = true;

   cs_move64_to(b, state, state_addr);
   cs_load_to(b, cursor, state, BITFIELD_MASK(2), 0);
   cs_load32_to(b, draws_left, state,
                offsetof(struct panvk_gs_indirect_state, draws_left));

   /* draws_left 是 min(计数缓冲里的数量, maxDrawCount) 减去已发次数。到 0 时后面
    * 的次数全部跳过：结构体仍按 maxDrawCount 走，命令流里不多发作业。 */
   cs_if(b, MALI_CS_CONDITION_GREATER, draws_left) {
      struct cs_index cmd = cs_scratch_reg_tuple(b, 4, 5);
      struct cs_index slot = cs_scratch_reg64(b, 10);

      cs_load_to(b, cmd, cursor, BITFIELD_MASK(5), 0);
      cs_move64_to(b, slot, addrs->unroll_in_draw);
      cs_store(b, cmd, slot, BITFIELD_MASK(5), 0);
      cs_flush_stores(b);

      if (!panvk_per_arch(cmd_gs_launch_chain)(cmdbuf, gs,
                                               cmdbuf->state.gfx.vs.shader,
                                               draw, addrs)) {
         ok = false;
      } else {
         result = prepare_after_gs_compute(cmdbuf, draw);
         if (result != VK_SUCCESS) {
            ok = false;
         } else {
            emit_gs_rast_idvs(cmdbuf, draw, gs, addrs);
         }
      }

      /* 推进状态。上面 0～12 与 17 号暂存寄存器都写过，游标与剩余数重新读。 */
      cs_move64_to(b, state, state_addr);
      cs_load_to(b, cursor, state, BITFIELD_MASK(2), 0);
      cs_add64(b, cursor, cursor, draw->indirect.stride);
      cs_store64(b, cursor, state, 0);
      cs_load32_to(b, draws_left, state,
                   offsetof(struct panvk_gs_indirect_state, draws_left));
      cs_add32(b, draws_left, draws_left, -1);
      cs_store32(b, draws_left, state,
                 offsetof(struct panvk_gs_indirect_state, draws_left));
      cs_flush_stores(b);
   }

   return ok;
}

static void
panvk_cmd_draw_gs_indirect(struct panvk_cmd_buffer *cmdbuf,
                           struct panvk_draw_info *draw)
{
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct panvk_shader_variant *vs =
      panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader);
   const struct vk_input_assembly_state *ia =
      &cmdbuf->vk.dynamic_graphics_state.ia;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct panvk_gs_draw_addrs addrs;
   struct pan_ptr state;
   VkResult result;

   /* If there's no vertex shader, we can skip the draw.
    *
    * rk3588gpu-win：应用的几何着色器自己生成图元，顶点着色器编出空二进制时仍然画；
    * 这里绑着的内部几何着色器只搬运顶点段的输出，空顶点段时仍跳过；它带流输出
    * 时例外，捕获不用硬件变体（见 panvk_draw_skip_without_vs）。直通几何着色器
    * 带流输出信息，说明绑定时顶点着色器带流输出信息、软件变体已编。 */
   if (panvk_draw_skip_without_vs(panvk_priv_mem_check_alloc(vs->spd),
                                  !gs->is_passthrough,
                                  gs->is_passthrough && gs->gs_info.xfb,
                                  false)) {
      draw_skip_without_vs_log(cmdbuf, draw, "vertex", 0, 0);
      return;
   }

   /* Needs to be done before get_fs() is called because it depends on
    * fs.required being initialized. */
   cmdbuf->state.gfx.fs.required =
      fs_required(&cmdbuf->state.gfx, &cmdbuf->vk.dynamic_graphics_state);

   enum mesa_prim prim = vk_topology_to_mesa(ia->primitive_topology);

   if (!panvk_per_arch(cmd_gs_prepare_gpu_params)(
          cmdbuf, draw, cmdbuf->state.gfx.vs.shader, &gs->gs_info, prim,
          panvk_cmd_fs_flat_inputs(cmdbuf), true, &addrs)) {
      draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_PARAMS, VK_ERROR_UNKNOWN);
      return;
   }

   cmdbuf->state.gfx.sysvals.poly.vertex_params = addrs.vertex_params;
   cmdbuf->state.gfx.sysvals.poly.geometry_params = addrs.geometry_params;

   /* Force a new push uniform block to be allocated */
   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);

   /* rk3588gpu-win：输入装配与顶点调用的统计，发在 prepare_draw 之前。 */
   update_ia_stats_query(cmdbuf, draw);
   update_prims_generated_query(cmdbuf, draw);

   result = prepare_draw(cmdbuf, draw);
   if (result != VK_SUCCESS) {
      draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_PREPARE, result);
      return;
   }

   state = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct panvk_gs_indirect_state), 8);
   if (!state.gpu) {
      draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_PARAMS,
                    VK_ERROR_OUT_OF_DEVICE_MEMORY);
      return;
   }

   struct cs_index loops = cs_scratch_reg32(b, 16);
   struct cs_index state_addr = cs_scratch_reg64(b, 0);
   struct cs_index max_draws = cs_scratch_reg32(b, 2);
   struct cs_index count_addr = cs_scratch_reg64(b, 4);

   /* 初始化循环状态：游标指向间接缓冲的起点；剩余数取计数缓冲里的数量与
    * maxDrawCount 的较小值，没有计数缓冲时就是 drawCount。 */
   cs_move64_to(b, state_addr, state.gpu);
   cs_move64_to(b, cs_scratch_reg64(b, 4), draw->indirect.buffer_dev_addr);
   cs_store64(b, cs_scratch_reg64(b, 4), state_addr, 0);
   cs_move32_to(b, max_draws, draw->indirect.draw_count);

   if (draw->indirect.count_buffer_dev_addr) {
      cs_move64_to(b, count_addr, draw->indirect.count_buffer_dev_addr);
      cs_load32_to(b, max_draws, count_addr, 0);
      cs_move32_to(b, cs_scratch_reg32(b, 3), draw->indirect.draw_count);
      cs_umin32(b, max_draws, max_draws, cs_scratch_reg32(b, 3));
   }
   cs_store32(b, max_draws, state_addr,
              offsetof(struct panvk_gs_indirect_state, draws_left));
   cs_flush_stores(b);

   /* 上一次循环的 rast 可能还在读参数缓冲与 heap：置上未同步，循环里第一段计算
    * 前的屏障才会发出来（见 cmd_gs_compute_barrier）。 */
   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;

   cs_move32_to(b, loops, draw->indirect.draw_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, loops) {
      bool ok = emit_gs_indirect_draw(cmdbuf, draw, gs, &addrs, state.gpu);

      if (!ok) {
         /* 录制期丢弃：把循环次数清零，收尾的回跳在运行期不成立，命令流到此为
          * 止。已经发出的拷贝与部分派发链不会画出东西。 */
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_CHAIN,
                       VK_ERROR_UNKNOWN);
         cs_move32_to(b, loops, 0);
         continue;
      }

      cs_add32(b, loops, loops, -1);
   }
}

/* 间接细分的循环状态分不出来时丢弃这次绘制。限次写日志：对象是命令缓冲，
 * 字段是块名与请求的字节数。
 */
static void
tess_indirect_state_alloc_skip(struct panvk_cmd_buffer *cmdbuf, uint32_t size)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: indirect tessellation draw on command buffer %p skipped: "
             "command buffer memory allocation failed (block indirect draw "
             "state, %u bytes; #%u of this kind)",
             (void *)cmdbuf, size, n);
}

/* 间接细分的循环状态。循环体用到的 0～12 与 17 号暂存寄存器会被各段重写，游标
 * 与剩余绘制数只能放命令缓冲内存；16 号留给循环次数。 */
struct panvk_tess_indirect_state {
   uint64_t cursor;
   uint32_t draws_left;
};

/* 发一次间接细分：把这一笔的五个字拷进命令副本，发细分派发链；没有几何着色器时
 * 重写 IDVS 寄存器、按前缀和写的输出绘制参数发 rast，绑了几何着色器时接几何链
 * （细分链的输出绘制参数是几何链的输入绘制命令）。返回 false 表示录制期要丢弃
 * 这次绘制（heap、内部程序或内存分配的问题，已写日志）。
 */
static bool
emit_tess_indirect_draw(struct panvk_cmd_buffer *cmdbuf,
                        struct panvk_draw_info *draw,
                        const struct panvk_shader *tcs,
                        const struct panvk_shader *tes,
                        const struct panvk_shader *gs,
                        const struct panvk_gs_draw_addrs *gs_addrs,
                        const struct panvk_tess_indirect_addrs *addrs,
                        uint64_t state_addr)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index state = cs_scratch_reg64(b, 0);
   struct cs_index cursor = cs_scratch_reg64(b, 2);
   struct cs_index draws_left = cs_scratch_reg32(b, 12);
   VkResult result;
   bool ok = true;

   cs_move64_to(b, state, state_addr);
   cs_load_to(b, cursor, state, BITFIELD_MASK(2), 0);
   cs_load32_to(b, draws_left, state,
                offsetof(struct panvk_tess_indirect_state, draws_left));

   /* 剩余数为 0 时后面各次全部跳过：结构体仍按 maxDrawCount 走，命令流里不多
    * 发作业。 */
   cs_if(b, MALI_CS_CONDITION_GREATER, draws_left) {
      struct cs_index cmd = cs_scratch_reg_tuple(b, 4, 5);
      struct cs_index slot = cs_scratch_reg64(b, 10);

      cs_load_to(b, cmd, cursor, BITFIELD_MASK(5), 0);
      cs_move64_to(b, slot, addrs->draw_cmd);
      cs_store(b, cmd, slot, BITFIELD_MASK(5), 0);
      cs_flush_stores(b);

      if (!panvk_per_arch(cmd_tess_launch_chain_indirect)(
             cmdbuf, tcs, tes, cmdbuf->state.gfx.vs.shader, draw, addrs)) {
         ok = false;
      } else if (gs != NULL) {
         /* 细分接几何链：细分链运行完第 5 段之后不画，前缀和写的输出绘制参数（五个
          * 字，索引数、实例数、首个索引、0、0）当作几何链的输入绘制命令；几何链
          * 的 setup 内核按间接路径从它取数量，索引缓冲取 heap 里的 u32 索引，
          * 第一段是域着色器的软件变体（照直接绘制的接法与 hk 的 hk_draw）。 */
         if (!panvk_per_arch(cmd_tess_gs_launch_chain_indirect)(cmdbuf, gs,
                                                                draw,
                                                                gs_addrs)) {
            ok = false;
         } else {
            result = prepare_after_gs_compute(cmdbuf, draw);
            if (result != VK_SUCCESS) {
               ok = false;
            } else {
               /* rast 段画的是几何着色器的输出；不写位置时与直接绘制一样按
                * panvk_gs_rast_needed 判，带流输出的照发，并补一次全屏屏障绘制
                * 让帧缓冲保持清屏色（写法照 panvk_cmd_draw_bound 的几何分支）。 */
               const bool writes_position = pre_raster_writes_position(cmdbuf);

               if (panvk_gs_rast_needed(writes_position, gs->gs_info.xfb))
                  emit_gs_rast_idvs(cmdbuf, draw, gs, gs_addrs);

               if (!writes_position) {
                  panvk_cond_render_regs(cmdbuf, b, 13, 14)
                     panvk_per_arch(cmd_fb_barrier)(cmdbuf);
               }
            }
         }
      } else {
         result = prepare_after_gs_compute(cmdbuf, draw);
         if (result != VK_SUCCESS) {
            ok = false;
         } else if (!pre_raster_writes_position(cmdbuf)) {
            /* 域着色器的硬件变体不写位置：与直接绘制一样不发 rast，补一次全屏
             * 屏障绘制让帧缓冲保持清屏色（见 pre_raster_writes_position）。 */
            panvk_cond_render_regs(cmdbuf, b, 13, 14)
               panvk_per_arch(cmd_fb_barrier)(cmdbuf);
         } else {
            emit_tess_rast_idvs(cmdbuf, draw, &addrs->tess);
         }
      }

      /* 推进状态。上面 0～12 与 17 号暂存寄存器都写过，游标与剩余数重新读。 */
      cs_move64_to(b, state, state_addr);
      cs_load_to(b, cursor, state, BITFIELD_MASK(2), 0);
      cs_add64(b, cursor, cursor, draw->indirect.stride);
      cs_store64(b, cursor, state, 0);
      cs_load32_to(b, draws_left, state,
                   offsetof(struct panvk_tess_indirect_state, draws_left));
      cs_add32(b, draws_left, draws_left, -1);
      cs_store32(b, draws_left, state,
                 offsetof(struct panvk_tess_indirect_state, draws_left));
      cs_flush_stores(b);
   }

   return ok;
}

/* 间接与带计数的间接细分绘制。数量、各段网格与各块缓冲都在 GPU 上：CPU 只备
 * 常数部分，setup 内核算尺寸并从 heap 分块。带计数时按 maxDrawCount 逐个发链，
 * 超过计数缓冲里的数量的那些用命令流条件跳过。
 *
 * 绑了几何着色器时同一循环发两条链：细分链的输出绘制参数由几何链的 setup 内核
 * 读（见 emit_tess_indirect_draw）。细分的参数缓冲与命令副本先上传（地址在循环
 * 里复用），几何链的两个参数缓冲、工作组数与计数槽由
 * cmd_tess_gs_prepare_indirect_params 在同一份细分参数上补齐。
 *
 * 参数缓冲、工作组数与命令副本每次循环复用（内容在 GPU 上填）。复用要求上一次
 * 的 rast 先读完：循环开始前把 gs_compute_unsynced 置上，循环里第一段计算前的
 * 屏障会等全部 iter 槽。
 */
static void
panvk_cmd_draw_tess_indirect(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_draw_info *draw)
{
   const struct panvk_shader *tcs = get_tcs(cmdbuf);
   const struct panvk_shader *tes = get_tes(cmdbuf);
   const struct panvk_shader *gs = get_gs(cmdbuf);
   const struct vk_input_assembly_state *ia =
      &cmdbuf->vk.dynamic_graphics_state.ia;
   struct panvk_tess_indirect_addrs addrs;
   struct panvk_gs_draw_addrs gs_addrs;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct pan_ptr state;
   VkResult result;

   /* 域着色器的硬件变体什么都不写（空二进制）时也不跳过：顶点着色器的软件变体与
    * 外壳着色器仍要执行，rast 由 emit_tess_indirect_draw 换成全屏屏障绘制。判据
    * 与直接绘制相同，见 panvk_draw_skip_without_vs。 */

   /* Needs to be done before get_fs() is called because it depends on
    * fs.required being initialized. */
   cmdbuf->state.gfx.fs.required =
      fs_required(&cmdbuf->state.gfx, &cmdbuf->vk.dynamic_graphics_state);

   /* 细分侧的参数两种情形都在这里备；绑了几何着色器时接着补几何链的一侧。
    * input_prim 传应用的拓扑，细分接几何链在 prepare 里换成细分输出图元。 */
   if (!panvk_per_arch(cmd_tess_upload_indirect_params)(
          cmdbuf, draw, tcs, tes, cmdbuf->state.gfx.vs.shader, &addrs))
      return;

   if (gs != NULL) {
      if (!panvk_per_arch(cmd_tess_gs_prepare_indirect_params)(
             cmdbuf, draw, cmdbuf->state.gfx.vs.shader, &gs->gs_info,
             vk_topology_to_mesa(ia->primitive_topology), &addrs, &gs_addrs)) {
         draw_drop_log(cmdbuf, draw, PANVK_DRAW_DROP_GS_PARAMS,
                       VK_ERROR_UNKNOWN);
         return;
      }

      cmdbuf->state.gfx.sysvals.poly.vertex_params = gs_addrs.vertex_params;
      cmdbuf->state.gfx.sysvals.poly.geometry_params = gs_addrs.geometry_params;

      /* Force a new push uniform block to be allocated */
      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   }

   /* 输入装配与顶点调用的统计，发在 prepare_draw 写 IDVS 寄存器之前。 */
   update_ia_stats_query(cmdbuf, draw);

   result = prepare_draw(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return;

   state = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct panvk_tess_indirect_state), 8);
   if (!state.gpu) {
      tess_indirect_state_alloc_skip(
         cmdbuf, sizeof(struct panvk_tess_indirect_state));
      return;
   }

   struct cs_index loops = cs_scratch_reg32(b, 16);
   struct cs_index state_addr = cs_scratch_reg64(b, 0);
   struct cs_index max_draws = cs_scratch_reg32(b, 2);
   struct cs_index count_addr = cs_scratch_reg64(b, 4);

   /* 游标指向间接缓冲的起点；剩余数取计数缓冲里的数量与 maxDrawCount 的较小
    * 值，没有计数缓冲时就是 drawCount。 */
   cs_move64_to(b, state_addr, state.gpu);
   cs_move64_to(b, cs_scratch_reg64(b, 4), draw->indirect.buffer_dev_addr);
   cs_store64(b, cs_scratch_reg64(b, 4), state_addr, 0);
   cs_move32_to(b, max_draws, draw->indirect.draw_count);

   if (draw->indirect.count_buffer_dev_addr) {
      cs_move64_to(b, count_addr, draw->indirect.count_buffer_dev_addr);
      cs_load32_to(b, max_draws, count_addr, 0);
      cs_move32_to(b, cs_scratch_reg32(b, 3), draw->indirect.draw_count);
      cs_umin32(b, max_draws, max_draws, cs_scratch_reg32(b, 3));
   }
   cs_store32(b, max_draws, state_addr,
              offsetof(struct panvk_tess_indirect_state, draws_left));
   cs_flush_stores(b);

   /* 上一次绘制（含 rast 读 heap 上的索引缓冲）要先运行完，链首的 heap 清零才
    * 不会抹掉它还在读的块。 */
   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;

   cs_move32_to(b, loops, draw->indirect.draw_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, loops) {
      bool ok = emit_tess_indirect_draw(cmdbuf, draw, tcs, tes, gs,
                                        gs != NULL ? &gs_addrs : NULL, &addrs,
                                        state.gpu);

      if (!ok) {
         /* 录制期丢弃：把循环次数清零，收尾的回跳在运行期不成立。已经发出的
          * 拷贝与部分派发链不会画出东西。 */
         cs_move32_to(b, loops, 0);
         continue;
      }

      cs_add32(b, loops, loops, -1);
   }
}

VkResult
panvk_per_arch(cmd_prepare_exec_cmd_for_draws)(
   struct panvk_cmd_buffer *primary,
   struct panvk_cmd_buffer *secondary)
{
   if (!(secondary->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT))
      return VK_SUCCESS;

   panvk_per_arch(cmd_flush_pending_sync)(primary,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(primary, PANVK_SUBQUEUE_FRAGMENT);

   if (!inherits_render_ctx(primary)) {
      enum u_tristate first_provoking_vertex =
         secondary->state.gfx.render.first_provoking_vertex;
      set_provoking_vertex_mode(primary, first_provoking_vertex);
      VkResult result  = get_render_ctx(primary);
      if (result != VK_SUCCESS)
         return result;
   }

   return prepare_oq(primary);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDraw)(VkCommandBuffer commandBuffer, uint32_t vertexCount,
                        uint32_t instanceCount, uint32_t firstVertex,
                        uint32_t firstInstance)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (instanceCount == 0 || vertexCount == 0)
      return;

   /* gl_BaseVertexARB is a signed integer, and it should expose the value of
    * firstVertex in a non-indexed draw. */
   assert(firstVertex < INT32_MAX);

   /* gl_BaseInstance is a signed integer, and it should expose the value of
    * firstInstnace. */
   assert(firstInstance < INT32_MAX);

   struct panvk_draw_info draw = {
      .vertex.base = firstVertex,
      .vertex.count = vertexCount,
      .instance.base = firstInstance,
      .instance.count = instanceCount,
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexed)(VkCommandBuffer commandBuffer,
                               uint32_t indexCount, uint32_t instanceCount,
                               uint32_t firstIndex, int32_t vertexOffset,
                               uint32_t firstInstance)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (instanceCount == 0 || indexCount == 0)
      return;

   /* gl_BaseInstance is a signed integer, and it should expose the value of
    * firstInstnace. */
   assert(firstInstance < INT32_MAX);

   struct panvk_draw_info draw = {
      .index.size = cmdbuf->state.gfx.ib.index_size,
      .index.offset = firstIndex,
      .vertex.base = vertexOffset,
      .vertex.count = indexCount,
      .instance.count = instanceCount,
      .instance.base = firstInstance,
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

/* 起始实例修正内核的参数在 pregen 生成的头里另有一份（pregen 的编译期断言核它的
 * 四个字段），派发处按字段抄一遍：两份的大小必须相同，否则抄漏了字段。 */
static_assert(sizeof(struct panvk_istat_instance_args) ==
                 sizeof(struct panlib_istat_instance_offsets_args),
              "the instance offset arguments must match the kernel structure");

static void
panvk_cmd_draw_indirect_body(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_draw_info *draw)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   const struct panvk_shader_variant *vs =
      panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader);
   const struct panvk_shader *gs;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   VkResult result;

   /* rk3588gpu-win：间接绘制也要在取几何着色器之前走直通绑定规则。带计数的
    * 间接绘制与按流输出字节数的绘制同样进这里：CmdDrawIndirect、
    * CmdDrawIndexedIndirect、CmdDrawIndirectCount、CmdDrawIndexedIndirectCount 与
    * CmdDrawIndirectByteCountEXT 五个入口都调用本函数。 */
   /* rk3588gpu-win：多边形模式的选路同样排在前头，与直接绘制同一处。选路本身不区分
    * 直接与间接：细分输出三角形的间接绘制与直接绘制一样绑多边形模式几何着色器，
    * 走下面的细分接几何链。 */
   if (!panvk_per_arch(cmd_gs_bind_polygon_mode)(cmdbuf, draw, true))
      return;

   if (!panvk_per_arch(cmd_gs_bind_passthrough)(cmdbuf))
      return;

   gs = get_gs(cmdbuf);

   /* rk3588gpu-win：有几何着色器时走自己的派发链：数量与参数缓冲由 setup 内核
    * 在 GPU 上填，rast 从内存装绘制参数。间接绘制与图元重启都在那里实现。
    *
    * 有细分又有几何着色器（应用的、域着色器带流输出或写内存时内部直通的、多边形
    * 模式的）时走细分接几何链：细分链运行完之后不画，细分前缀和写的输出绘制参数
    * 当作几何链的输入绘制命令，几何链的 setup 内核按间接路径取数量。三种几何
    * 着色器来源都走这一条。 */
   if (gs) {
      if (get_tes(cmdbuf) != NULL) {
         draw_per_view(cmdbuf, draw, panvk_cmd_draw_tess_indirect);
         return;
      }

      draw_per_view(cmdbuf, draw, panvk_cmd_draw_gs_indirect);
      return;
   }

   /* 有细分、没有几何着色器：走间接细分链。数量由 setup 内核从命令里算，各段
    * 网格写在同一段命令缓冲内存里。 */
   if (get_tes(cmdbuf) != NULL) {
      panvk_cmd_draw_tess_indirect(cmdbuf, draw);
      return;
   }

   /* If there's no vertex shader, we can skip the draw. */
   if (!panvk_priv_mem_check_alloc(vs->spd))
      return;

   /* Needs to be done before get_fs() is called because it depends on
    * fs.required being initialized. */
   cmdbuf->state.gfx.fs.required =
      fs_required(&cmdbuf->state.gfx, &cmdbuf->vk.dynamic_graphics_state);

   /* 分层的间接绘制照直接绘制发 RUN_IDVS：层数超过 8 时按 tiler 描
    * 述符循环（emit_idvs）。多视图最多 8 个视图（maxMultiviewViewCount），一个
    * tiler 描述符装得下，PRIMITIVE_FLAGS 的 view_mask 一次选完。layer_count == 0
    * 允许：不知道帧缓冲层数的次级命令缓冲里会出现，emit_idvs 在运行期读描述符
    * 个数（layer_count_unknown）。 */

   /* Force a new push uniform block to be allocated */
   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);

   /* rk3588gpu-win：输入装配与顶点调用的统计，发在 prepare_draw 之前。 */
   update_ia_stats_query(cmdbuf, draw);
   update_prims_generated_query(cmdbuf, draw);

   result = prepare_draw(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return;

   /* 被签名改写的槽上的逐实例属性：属性偏移要加"起始实例 × 运行期步长"。起始实例
    * 在命令里，v10 的命令流做不了寄存器相乘，所以由 libpan 的内核在本条命令的
    * RUN_IDVS 之前于 GPU 上算，写回刚打包的那一份驱动集（见 panvk_istat.h）。
    *
    * 位置：在 prepare_draw 打包并补完驱动集之后、下面的计算屏障之前，屏障之后的
    * RUN_IDVS 才读这一份驱动集；派发之后重写图形状态（见下）。状态不
    * 生效、补丁表里没有顶点缓冲项、被改写的槽上没有逐实例属性时一条也不发。内核经
    * precomp_vt 发在顶点/分块命令流上，绘制期间发出的预编译内核一律受条件渲染的
    * 守卫与谓词控制（dispatch_precomp 里包住作业的那一段），同步与等待在包装之外。
    *
    * 前端的逐条展开每条命令只录一次间接绘制，draw_count 恒为 1，驱动集只有一份；
    * 签名带顶点缓冲项时每条命令都重新打包驱动集，所以这里的地址是本条命令那一份。 */
   uint32_t istat_instance_attribs = 0;

   if (panvk_istat_vb_patch_needed(&cmdbuf->state.istat)) {
      const struct vk_vertex_input_state *istat_vi =
         cmdbuf->vk.dynamic_graphics_state.vi;

      u_foreach_bit(i, istat_vi->attributes_valid) {
         const uint32_t binding = istat_vi->attributes[i].binding;

         if (panvk_istat_instance_attrib(
                &cmdbuf->state.istat, binding,
                istat_vi->bindings[binding].input_rate ==
                   VK_VERTEX_INPUT_RATE_INSTANCE))
            istat_instance_attribs |= BITFIELD_BIT(i);
      }
   }

   struct panvk_istat_instance_args istat_args;

   if (panvk_istat_instance_args(&cmdbuf->state.istat,
                                 cmdbuf->state.gfx.vs.desc.driver_set.dev_addr,
                                 draw->indirect.buffer_dev_addr,
                                 istat_instance_attribs,
                                 draw->index.size != 0, &istat_args)) {
      /* 起始实例在命令里：一条命令一条间接绘制，各命令的起始实例不能共用一次派发。 */
      assert(draw->indirect.draw_count == 1);

      struct panvk_precomp_ctx istat_precomp = panvk_per_arch(precomp_vt)(cmdbuf);
      const struct panlib_istat_instance_offsets_args args = {
         .driver_set = istat_args.driver_set,
         .draw_params = istat_args.draw_params,
         .attrib_mask = istat_args.attrib_mask,
         .indexed = istat_args.indexed,
      };

      panlib_istat_instance_offsets_struct(&istat_precomp, panlib_1d(1),
                                           PANLIB_BARRIER_NONE, args);

      /* 内核是计算作业，写过 IDVS 的 0～39 号暂存寄存器，派发处已把对应的图形
       * 状态置脏。按置脏的状态再走一遍 prepare_draw 重写这些寄存器，驱动集沿用
       * 内核改过的那一份；不重写时下面的 RUN_IDVS 用的是内核的资源表、推常量与
       * 着色器。 */
      panvk_istat_keep_vs_driver_set_begin(&cmdbuf->state.istat);
      result = prepare_draw(cmdbuf, draw);
      panvk_istat_keep_vs_driver_set_end(&cmdbuf->state.istat);
      if (result != VK_SUCCESS)
         return;
   }

   /* 计算写还没同步时，先等它写完再发 IDVS；没发过计算时这条语句什么都不发。
    * 放在取绘制参数之前、循环外，一次绘制只补一次：屏障用 0 号暂存寄存器。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   struct panvk_shader_desc_state *vs_desc_state =
      &cmdbuf->state.gfx.vs.desc;
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;

   struct mali_primitive_flags_packed flags_override =
      get_tiler_flags_override(draw);

   uint32_t patch_attribs =
      cmdbuf->state.gfx.vi.attribs_changing_on_base_instance;
   uint32_t vs_res_table_size =
      panvk_shader_res_table_count(&cmdbuf->state.gfx.vs.desc) *
      pan_size(RESOURCE);
   bool patch_faus = shader_uses_sysval(vs, graphics, vs.first_vertex) ||
                     shader_uses_sysval(vs, graphics, vs.base_instance);
   struct cs_index draw_params_addr = cs_scratch_reg64(b, 0);
   struct cs_index vs_drv_set = cs_scratch_reg64(b, 2);
   struct cs_index attrib_offset = cs_scratch_reg32(b, 4);
   struct cs_index multiplicand = cs_scratch_reg32(b, 5);
   struct cs_index draw_count = cs_scratch_reg32(b, 6);
   struct cs_index max_draw_count = cs_scratch_reg32(b, 7);
   struct cs_index draw_id = cs_scratch_reg32(b, 7);
   struct cs_index vs_fau_addr = cs_scratch_reg64(b, 8);
   uint32_t vs_fau_count = vs->fau.total_count;

   if (draw->indirect.count_buffer_dev_addr) {
      cs_move32_to(b, max_draw_count, draw->indirect.draw_count);
      cs_move64_to(b, draw_params_addr, draw->indirect.count_buffer_dev_addr);
      cs_load32_to(b, draw_count, draw_params_addr, 0);
      cs_umin32(b, draw_count, draw_count, max_draw_count);
   } else {
      cs_move32_to(b, draw_count, draw->indirect.draw_count);
   }

   if (patch_faus)
      cs_move64_to(b, vs_fau_addr, cmdbuf->state.gfx.vs.push_uniforms);

   if (patch_attribs != 0)
      cs_move64_to(b, vs_drv_set, vs_desc_state->driver_set.dev_addr);

   cs_move64_to(b, draw_params_addr, draw->indirect.buffer_dev_addr);
   cs_move32_to(b, draw_id, 0);

   cs_while(b, MALI_CS_CONDITION_GREATER, draw_count) {
      cs_update_vt_ctx(b) {
         cs_move32_to(b, cs_sr_reg32(b, IDVS, GLOBAL_ATTRIBUTE_OFFSET), 0);
         /* Load SR33-37 from indirect buffer. */
         unsigned reg_mask = draw->index.size ? 0b11111 : 0b11011;
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 5),
                    draw_params_addr, reg_mask, 0);
      }

      if (patch_faus) {
         if (shader_uses_sysval(vs, graphics, vs.first_vertex)) {
            cs_store32(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), vs_fau_addr,
                       shader_remapped_sysval_offset(
                          vs, sysval_offset(graphics, vs.first_vertex)));
         }

         if (shader_uses_sysval(vs, graphics, vs.base_instance)) {
            cs_store32(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), vs_fau_addr,
                       shader_remapped_sysval_offset(
                          vs, sysval_offset(graphics, vs.base_instance)));
         }

         /* 下面发 RUN_IDVS 读这一块：存储完成之前不能发。 */
         cs_flush_stores(b);
      }

      if (patch_attribs != 0) {
         /* If firstInstance=0, skip the offset adjustment. */
         cs_if(b, MALI_CS_CONDITION_NEQUAL,
               cs_sr_reg32(b, IDVS, INSTANCE_OFFSET)) {
            u_foreach_bit(i, patch_attribs) {
               const struct vk_vertex_attribute_state *attrib_info =
                  &vi->attributes[i];
               const uint32_t stride =
                  dyns->vi_binding_strides[attrib_info->binding];

               cs_load32_to(b, attrib_offset, vs_drv_set,
                            pan_size(ATTRIBUTE) * i + (2 * sizeof(uint32_t)));

               /* Emulated immediate multiply: we walk the bits in
                * base_instance, and accumulate (stride << bit_pos) if the bit
                * is present. This is sub-optimal, but it's simple :-). */
               cs_move_reg32(b, multiplicand,
                             cs_sr_reg32(b, IDVS, INSTANCE_OFFSET));

               /* Flush the loads here so that we don't get automatic flushes
                * over and over again due to the divergent nature of the if/else
                * in the loop below. */
               cs_flush_loads(b);
               for (uint32_t i = 31; i > 0; i--) {
                  uint32_t add = stride << i;

                  /* bit31 is the sign bit, so we don't need to subtract to
                   * check the presence of the bit. */
                  if (i < 31)
                     cs_add32(b, multiplicand, multiplicand, -(1 << i));

                  if (add) {
                     cs_if(b, MALI_CS_CONDITION_LESS, multiplicand)
                        cs_add32(b, multiplicand, multiplicand, 1 << i);
                     cs_else(b)
                        cs_add32(b, attrib_offset, attrib_offset, add);
                  } else {
                     cs_if(b, MALI_CS_CONDITION_LESS, multiplicand)
                        cs_add32(b, multiplicand, multiplicand, 1 << i);
                  }
               }

               cs_if(b, MALI_CS_CONDITION_NEQUAL, multiplicand)
                  cs_add32(b, attrib_offset, attrib_offset, stride);

               cs_store32(b, attrib_offset, vs_drv_set,
                          pan_size(ATTRIBUTE) * i + (2 * sizeof(uint32_t)));
               cs_flush_stores(b);
            }
         }
      }

      /* NIR expects zero-based instance ID, but even if it did have an
       * intrinsic to load the absolute instance ID, we'd want to keep it
       * zero-based to work around Mali's limitation on non-zero firstInstance
       * when a instance divisor is used.
       */
      cs_update_vt_ctx(b)
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);

      /* 层数超过 8 时按 tiler 描述符循环发，每发一个拨一次
       * TILER_CTX，发完拨回。计数用 17 号暂存寄存器，追踪暂存用 10～13 号：循环
       * 体里 0～9 号横跨 RUN_IDVS 存活（绘制参数地址、画号、实例偏移的修正量都
       * 在发完之后推进）。 */
      emit_idvs(cmdbuf, flags_override, draw_id, 17, 10);

      cs_add32(b, draw_count, draw_count, -1);
      cs_add32(b, draw_id, draw_id, 1);
      cs_add64(b, draw_params_addr, draw_params_addr,
               draw->indirect.stride);

      if (patch_faus) {
         cs_add64(b, vs_fau_addr, vs_fau_addr, vs_fau_count * sizeof(uint64_t));
         cs_update_vt_ctx(b) {
            cs_add64(b, cs_sr_reg64(b, IDVS, VERTEX_FAU),
                     cs_sr_reg64(b, IDVS, VERTEX_FAU),
                     vs_fau_count * sizeof(uint64_t));
         }

      }

      if (patch_attribs != 0) {
         cs_add64(b, vs_drv_set, vs_drv_set,
                  vs_desc_state->driver_set.size);
         cs_update_vt_ctx(b) {
            cs_add64(b, cs_sr_reg64(b, IDVS, VERTEX_SRT),
                     cs_sr_reg64(b, IDVS, VERTEX_SRT), vs_res_table_size);
         }
      }
   }
}

/* 与直接绘制相同：录制这次间接绘制期间发出的预编译内核各自受谓词控制。 */
static void
panvk_cmd_draw_indirect(struct panvk_cmd_buffer *cmdbuf,
                        struct panvk_draw_info *draw)
{
   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);

   panvk_cmd_draw_indirect_body(cmdbuf, draw);
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndirect)(VkCommandBuffer commandBuffer, VkBuffer _buffer,
                                VkDeviceSize offset, uint32_t drawCount,
                                uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   if (drawCount == 0)
      return;

   struct panvk_draw_info draw = {
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.draw_count = drawCount,
      .indirect.stride = stride,
   };

   panvk_cmd_draw_indirect(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexedIndirect)(VkCommandBuffer commandBuffer,
                                       VkBuffer _buffer, VkDeviceSize offset,
                                       uint32_t drawCount, uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   if (drawCount == 0)
      return;

   struct panvk_draw_info draw = {
      .index.size = cmdbuf->state.gfx.ib.index_size,
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.draw_count = drawCount,
      .indirect.stride = stride,
   };

   panvk_cmd_draw_indirect(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndirectCount)(VkCommandBuffer commandBuffer,
                                     VkBuffer _buffer,
                                     VkDeviceSize offset,
                                     VkBuffer countBuffer,
                                     VkDeviceSize countBufferOffset,
                                     uint32_t maxDrawCount,
                                     uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   VK_FROM_HANDLE(panvk_buffer, count_buffer, countBuffer);

   if (maxDrawCount == 0)
      return;

   struct panvk_draw_info draw = {
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.count_buffer_dev_addr =
         panvk_buffer_gpu_ptr(count_buffer, countBufferOffset),
      .indirect.draw_count = maxDrawCount,
      .indirect.stride = stride,
   };

   panvk_cmd_draw_indirect(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexedIndirectCount)(VkCommandBuffer commandBuffer,
                                            VkBuffer _buffer,
                                            VkDeviceSize offset,
                                            VkBuffer countBuffer,
                                            VkDeviceSize countBufferOffset,
                                            uint32_t maxDrawCount,
                                            uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   VK_FROM_HANDLE(panvk_buffer, count_buffer, countBuffer);

   if (maxDrawCount == 0)
      return;

   struct panvk_draw_info draw = {
      .index.size = cmdbuf->state.gfx.ib.index_size,
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.count_buffer_dev_addr =
         panvk_buffer_gpu_ptr(count_buffer, countBufferOffset),
      .indirect.draw_count = maxDrawCount,
      .indirect.stride = stride,
   };

   panvk_cmd_draw_indirect(cmdbuf, &draw);
}

/* rk3588gpu-win：计数缓冲没有设备地址，这次按字节数绘制丢弃。前 4 次写一行，
 * 之后每 1024 次写一次；写法照 csf/panvk_vX_cmd_gs.c 的 xfb_skip_bad_buffer。 */
static void
xfb_byte_count_skip(struct panvk_cmd_buffer *cmdbuf, uint64_t counter_offset)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: vkCmdDrawIndirectByteCountEXT on command buffer %p "
             "skipped: the counter buffer has no device address "
             "(counter buffer offset %" PRIu64 " bytes); #%u of this kind",
             (void *)cmdbuf, counter_offset, n);
}

/* rk3588gpu-win：按字节数绘制。Asahi 的 Vulkan 驱动没有实现（报
 * transformFeedbackDraw = false）；这里用 libpan 的预编译内核在 GPU 上按规范算
 * 顶点数：
 *
 *   floor(max(0, 计数 - counterOffset) / vertexStride)
 *
 * 结果写成一份 VkDrawIndirectCommand（firstVertex 0），再走普通的间接绘制路径。
 * 有几何着色器时由 setup 内核读这份绘制命令，没有时由命令流装 IDVS 寄存器。
 *
 * 内核经 precomp_vt 发在顶点/分块命令流上：屏障、置脏与未同步标志都由
 * dispatch_precomp 负责。谓词覆盖从预处理之前开始，到普通间接绘制结束才恢复，
 * 谓词为零时生成绘制命令的内核同样跳过。发完立刻补一次计算屏障，因为后面的间接
 * 绘制要用命令流从这份绘制命令装寄存器，不等就会读到内核还没写完的内容。
 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndirectByteCountEXT)(
   VkCommandBuffer commandBuffer, uint32_t instanceCount,
   uint32_t firstInstance, VkBuffer _counterBuffer,
   VkDeviceSize counterBufferOffset, uint32_t counterOffset,
   uint32_t vertexStride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, counter_buffer, _counterBuffer);

   if (instanceCount == 0)
      return;

   const uint64_t counter_addr =
      panvk_buffer_gpu_ptr(counter_buffer, counterBufferOffset);

   if (!counter_addr) {
      xfb_byte_count_skip(cmdbuf, counterBufferOffset);
      return;
   }

   /* 一份 VkDrawIndirectCommand 是 4 个字。有几何着色器时命令流按
    * poly_indirect_draw 的 5 个 u32 拷绘制命令，所以按 5 个字分并清零，多出的
    * 一个字内核不写、一直为 0。 */
   struct pan_ptr out_draw = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct poly_indirect_draw), 4);
   if (!out_draw.gpu)
      return;

   memset(out_draw.cpu, 0, sizeof(struct poly_indirect_draw));

   const bool cover_precomp_prev =
      panvk_cond_render_cover_precomp_begin(cmdbuf);
   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

   panlib_xfb_draw_byte_count(&precomp, panlib_1d(1), PANLIB_BARRIER_NONE,
                              out_draw.gpu, counter_addr, counterOffset,
                              vertexStride, instanceCount, firstInstance);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   struct panvk_draw_info draw = {
      .indirect.buffer_dev_addr = out_draw.gpu,
      .indirect.draw_count = 1,
      .indirect.stride = sizeof(struct poly_indirect_draw),
      .instance.base = firstInstance,
   };

   panvk_cmd_draw_indirect(cmdbuf, &draw);
   panvk_cond_render_cover_precomp_end(cmdbuf, cover_precomp_prev);
}

void
panvk_per_arch(cmd_inherit_render_state)(
   struct panvk_cmd_buffer *cmdbuf,
   const VkCommandBufferBeginInfo *pBeginInfo)
{
   if (cmdbuf->vk.level != VK_COMMAND_BUFFER_LEVEL_SECONDARY ||
       !(pBeginInfo->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT))
      return;

   assert(pBeginInfo->pInheritanceInfo);
   char gcbiar_data[VK_GCBIARR_DATA_SIZE(MAX_RTS)];
   const VkRenderingInfo *resume_info =
      vk_get_command_buffer_inheritance_as_rendering_resume(cmdbuf->vk.level,
                                                            pBeginInfo,
                                                            gcbiar_data);
   if (resume_info) {
      panvk_per_arch(cmd_init_render_state)(cmdbuf, resume_info);
      return;
   }

   const VkCommandBufferInheritanceRenderingInfo *inheritance_info =
      vk_get_command_buffer_inheritance_rendering_info(cmdbuf->vk.level,
                                                       pBeginInfo);
   assert(inheritance_info);
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;

   cmdbuf->state.gfx.render.first_provoking_vertex = U_TRISTATE_UNSET;
   cmdbuf->state.gfx.render.maybe_set_tds_provoking_vertex = NULL;
   cmdbuf->state.gfx.render.maybe_set_fbds_provoking_vertex = NULL;
   cmdbuf->state.gfx.render.suspended = false;
   cmdbuf->state.gfx.render.flags = inheritance_info->flags;
   /* 带 RENDER_PASS_CONTINUE 的次级命令缓冲从一开始就在渲染通道里。 */
   cmdbuf->state.gfx.render.in_render_pass = true;

   gfx_state_set_dirty(cmdbuf, RENDER_STATE);
   memset(cmdbuf->state.gfx.render.fb.crc_valid, 0,
          sizeof(cmdbuf->state.gfx.render.fb.crc_valid));
   memset(&cmdbuf->state.gfx.render.color_attachments, 0,
          sizeof(cmdbuf->state.gfx.render.color_attachments));
   memset(&cmdbuf->state.gfx.render.z_attachment, 0,
          sizeof(cmdbuf->state.gfx.render.z_attachment));
   memset(&cmdbuf->state.gfx.render.s_attachment, 0,
          sizeof(cmdbuf->state.gfx.render.s_attachment));
   cmdbuf->state.gfx.render.bound_attachments = 0;

   cmdbuf->state.gfx.render.view_mask = inheritance_info->viewMask;
   cmdbuf->state.gfx.render.layer_count = inheritance_info->viewMask ?
      util_last_bit(inheritance_info->viewMask) :
      0;

   /* If a draw was performed, the inherited sample count should match our current sample count */
   assert(fbinfo->nr_samples == 0 || inheritance_info->rasterizationSamples == fbinfo->nr_samples);
   *fbinfo = (struct pan_fb_info){
      .tile_buf_budget = pan_query_optimal_tib_size(PAN_ARCH, phys_dev->model),
      .z_tile_buf_budget = pan_query_optimal_z_tib_size(PAN_ARCH, phys_dev->model),
      .tile_size = fbinfo->tile_size,
      .cbuf_allocation = fbinfo->cbuf_allocation,
      .nr_samples = inheritance_info->rasterizationSamples,
      .rt_count = inheritance_info->colorAttachmentCount,
   };
   cmdbuf->state.gfx.render.fb.nr_samples = inheritance_info->rasterizationSamples;

   assert(inheritance_info->colorAttachmentCount <= ARRAY_SIZE(fbinfo->rts));

   for (uint32_t i = 0; i < inheritance_info->colorAttachmentCount; i++) {
      cmdbuf->state.gfx.render.bound_attachments |=
         MESA_VK_RP_ATTACHMENT_COLOR_BIT(i);
      cmdbuf->state.gfx.render.color_attachments.fmts[i] =
         inheritance_info->pColorAttachmentFormats[i];
      cmdbuf->state.gfx.render.color_attachments.samples[i] =
         inheritance_info->rasterizationSamples;
   }

   if (inheritance_info->depthAttachmentFormat) {
      cmdbuf->state.gfx.render.bound_attachments |=
         MESA_VK_RP_ATTACHMENT_DEPTH_BIT;
      cmdbuf->state.gfx.render.z_attachment.fmt =
         inheritance_info->depthAttachmentFormat;
   }

   if (inheritance_info->stencilAttachmentFormat) {
      cmdbuf->state.gfx.render.bound_attachments |=
         MESA_VK_RP_ATTACHMENT_STENCIL_BIT;
      cmdbuf->state.gfx.render.s_attachment.fmt =
         inheritance_info->stencilAttachmentFormat;
   }

   const VkRenderingAttachmentLocationInfoKHR att_loc_info_default = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO_KHR,
      .colorAttachmentCount = inheritance_info->colorAttachmentCount,
   };
   const VkRenderingAttachmentLocationInfoKHR *att_loc_info =
      vk_get_command_buffer_rendering_attachment_location_info(
         cmdbuf->vk.level, pBeginInfo);
   if (att_loc_info == NULL)
      att_loc_info = &att_loc_info_default;

   vk_cmd_set_rendering_attachment_locations(&cmdbuf->vk, att_loc_info);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginRendering)(VkCommandBuffer commandBuffer,
                                  const VkRenderingInfo *pRenderingInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   bool resuming = pRenderingInfo->flags & VK_RENDERING_RESUMING_BIT;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);

   panvk_per_arch(cmd_init_render_state)(cmdbuf, pRenderingInfo);

   /* If we're not resuming, the FBD should be NULL. */
   assert(!state->render.fbds.gpu || resuming);

   panvk_per_arch(panvk_instr_begin_work)(PANVK_SUBQUEUE_VERTEX_TILER, cmdbuf,
                                          PANVK_INSTR_WORK_TYPE_RENDER);
   panvk_per_arch(panvk_instr_begin_work)(PANVK_SUBQUEUE_FRAGMENT, cmdbuf,
                                          PANVK_INSTR_WORK_TYPE_RENDER);

   if (!resuming)
      panvk_per_arch(cmd_preload_render_area_border)(cmdbuf, pRenderingInfo);
}

static void
set_run_fullscreen_tiler_flags(struct cs_builder *b, uint32_t view_mask)
{
   cs_update_vt_ctx(b)
      cs_move32_to(b, cs_sr_reg32(b, IDVS, TILER_FLAGS),
                   fullscreen_tiler_flags(view_mask));
}

static void
cmd_run_fullscreen(struct panvk_cmd_buffer *cmdbuf,
                   uint64_t dcd, bool ignore_scissor)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   const struct cs_tracing_ctx *tracing_ctx =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].tracing;
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   if (!inherits_render_ctx(cmdbuf)) {
      VkResult result = get_render_ctx(cmdbuf);
      if (result != VK_SUCCESS)
         return;
   }

   struct cs_index draw_ptr = cs_scratch_reg64(b, 0);
   struct cs_index tf_tmp = cs_scratch_reg32(b, 2);
#if PAN_ARCH >= 11
   struct cs_index tf2_tmp = cs_scratch_reg32(b, 3);
#endif
#if PAN_ARCH >= 13
   struct cs_index dcd0_tmp = cs_scratch_reg32(b, 4);
   struct cs_index dcd1_tmp = cs_scratch_reg32(b, 5);
   struct cs_index dcd2_tmp = cs_scratch_reg32(b, 6);
#endif
   struct cs_index scissor_tmp = cs_scratch_reg64(b, 8);
   struct cs_index counter = cs_scratch_reg32(b, 10);
   struct cs_index trace_regs = cs_scratch_reg_tuple(b, 12, 4);

   cs_move64_to(b, draw_ptr, dcd);

   /* We need to set our own tiler flags so save them off */
   cs_move_reg32(b, tf_tmp, cs_sr_reg32(b, IDVS, TILER_FLAGS));

#if PAN_ARCH >= 11
   cs_move_reg32(b, tf2_tmp, cs_sr_reg32(b, IDVS, TILER_FLAGS2));
   cs_update_vt_ctx(b) {
      struct mali_primitive_flags_2_packed tiler_flags_2;
      pan_pack(&tiler_flags_2, PRIMITIVE_FLAGS_2, cfg) {
      }
      cs_move32_to(b, cs_sr_reg32(b, IDVS, TILER_FLAGS2),
                   tiler_flags_2.opaque[0]);
   }
#endif

   /* Starting with v13, the DCD flag registers have to match the flag fields
    * in the DrawCallDescriptor we provide in memory so we have to save them
    * off.
    */
#if PAN_ARCH >= 13
   cs_move_reg32(b, dcd0_tmp, cs_sr_reg32(b, IDVS, DCD0));
   cs_move_reg32(b, dcd1_tmp, cs_sr_reg32(b, IDVS, DCD1));
   cs_move_reg32(b, dcd2_tmp, cs_sr_reg32(b, IDVS, DCD2));

   cs_update_vt_ctx(b) {
      cs_load32_to(b, cs_sr_reg32(b, IDVS, DCD0), draw_ptr, 0);
      cs_load32_to(b, cs_sr_reg32(b, IDVS, DCD1), draw_ptr, 1 * 4);
      cs_load32_to(b, cs_sr_reg32(b, IDVS, DCD2), draw_ptr, 5 * 4);
   }
#endif

   /* RUN_FULLSCREEN respects scissors but for some things like barrier draws,
    * we want to ignore the scissor so we have to save off the old one and use
    * a default.
    */
   if (ignore_scissor) {
      struct mali_scissor_packed scissor;
      pan_pack(&scissor, SCISSOR, cfg) {
         cfg.scissor_minimum_x = 0;
         cfg.scissor_minimum_y = 0;
         cfg.scissor_maximum_x = UINT16_MAX;
         cfg.scissor_maximum_y = UINT16_MAX;
      }

      cs_move_reg64(b, scissor_tmp, cs_sr_reg64(b, IDVS, SCISSOR_BOX));

      cs_update_vt_ctx(b) {
         cs_move64_to(b, cs_sr_reg64(b, IDVS, SCISSOR_BOX),
                      scissor.opaque[0] | (uint64_t)scissor.opaque[1] << 32);
      }
   }

   uint32_t layer_count = cmdbuf->state.gfx.render.layer_count;
   uint32_t view_mask = cmdbuf->state.gfx.render.view_mask;
   uint32_t tiler_count = DIV_ROUND_UP(layer_count, MAX_LAYERS_PER_TILER_DESC);
   if (layer_count_unknown(cmdbuf)) {
      /* 次级命令缓冲不知道帧缓冲层数。按记录时的层数（0）取掩码得 0，全屏绘制选不中
       * 1 层及以后的层，帧缓冲屏障在那些层上等于没发：两次绘制之间按屏障读写存储
       * 图像的片元，从 1 层起读到的是前一次绘制写之前的值。描述符个数与最后一个描述
       * 符的标志在运行期从子队列上下文读，其余描述符用满掩码，循环写法同下面的已知
       * 层数分支。 */
      struct cs_index tiler_ctx_addr = cs_sr_reg64(b, IDVS, TILER_CTX);
      const uint32_t td_count_offset =
         offsetof(struct panvk_cs_subqueue_context, render.layered.td_count);

      set_run_fullscreen_tiler_flags(b,
         BITFIELD_MASK(MAX_LAYERS_PER_TILER_DESC));

      cs_load32_to(b, counter, cs_subqueue_ctx_reg(b), td_count_offset);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         cs_add32(b, counter, counter, -1);
         cs_if(b, MALI_CS_CONDITION_EQUAL, counter) {
            cs_update_vt_ctx(b) {
               cs_load32_to(b, cs_sr_reg32(b, IDVS, TILER_FLAGS),
                            cs_subqueue_ctx_reg(b),
                            offsetof(struct panvk_cs_subqueue_context,
                                     render.layered.last_td_fullscreen_flags));
            }
         }

         cs_trace_run_fullscreen(b, tracing_ctx, trace_regs, 0, draw_ptr);

         cs_update_vt_ctx(b) {
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     pan_size(TILER_CONTEXT));
         }
      }

      cs_load32_to(b, counter, cs_subqueue_ctx_reg(b), td_count_offset);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         cs_add32(b, counter, counter, -1);
         cs_update_vt_ctx(b) {
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     -pan_size(TILER_CONTEXT));
         }
      }
   } else if (tiler_count > 1) {
      struct cs_index tiler_ctx_addr = cs_sr_reg64(b, IDVS, TILER_CTX);

      /* Multiview always fits inside a single tiler context */
      assert(view_mask == 0);

      /* Start off with a full view mask */
      set_run_fullscreen_tiler_flags(b,
         BITFIELD_MASK(MAX_LAYERS_PER_TILER_DESC));

      cs_move32_to(b, counter, tiler_count);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         cs_add32(b, counter, counter, -1);
         /* 层数是 8 的倍数时最后一个描述符也是满的，见
          * panvk_lvout_last_td_layer_mask。 */
         cs_if(b, MALI_CS_CONDITION_EQUAL, counter) {
            set_run_fullscreen_tiler_flags(b,
               panvk_lvout_last_td_layer_mask(layer_count));
         }

         cs_trace_run_fullscreen(b, tracing_ctx, trace_regs, 0, draw_ptr);

         cs_update_vt_ctx(b) {
            cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                     pan_size(TILER_CONTEXT));
         }
      }

      cs_update_vt_ctx(b) {
         cs_add64(b, tiler_ctx_addr, tiler_ctx_addr,
                  -(tiler_count * pan_size(TILER_CONTEXT)));
      }
   } else {
      set_run_fullscreen_tiler_flags(b,
         view_mask ? view_mask : BITFIELD_MASK(layer_count));

      cs_trace_run_fullscreen(b, tracing_ctx, trace_regs, 0, draw_ptr);
   }

   cs_update_vt_ctx(b) {
      cs_move_reg32(b, cs_sr_reg32(b, IDVS, TILER_FLAGS), tf_tmp);
#if PAN_ARCH >= 11
      cs_move_reg32(b, cs_sr_reg32(b, IDVS, TILER_FLAGS2), tf2_tmp);
#endif
#if PAN_ARCH >= 13
      cs_move_reg32(b, cs_sr_reg32(b, IDVS, DCD0), dcd0_tmp);
      cs_move_reg32(b, cs_sr_reg32(b, IDVS, DCD1), dcd1_tmp);
      cs_move_reg32(b, cs_sr_reg32(b, IDVS, DCD2), dcd2_tmp);
#endif
      if (ignore_scissor)
         cs_move_reg64(b, cs_sr_reg64(b, IDVS, SCISSOR_BOX), scissor_tmp);
   }
}

void
panvk_per_arch(cmd_fb_barrier)(struct panvk_cmd_buffer *cmdbuf)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);

   struct pan_ptr zsd = panvk_cmd_alloc_desc(cmdbuf, DEPTH_STENCIL);
   if (!zsd.gpu)
      return;

   pan_cast_and_pack(zsd.cpu, DEPTH_STENCIL, cfg) {
      cfg.stencil_test_enable = false;
      cfg.depth_write_enable = false;
      cfg.depth_function = MALI_FUNC_ALWAYS;
   };

   struct pan_ptr dcd = panvk_cmd_alloc_desc(cmdbuf, DRAW);
   if (!dcd.gpu)
      return;

   pan_cast_and_pack(dcd.cpu, DRAW, cfg) {
      cfg.flags_0.allow_forward_pixel_to_kill = false;
      cfg.flags_0.allow_forward_pixel_to_be_killed = false;
      cfg.flags_0.primitive_barrier = true;
      cfg.flags_0.occlusion_query = MALI_OCCLUSION_MODE_DISABLED;

      cfg.flags_2.read_mask = 0;
      cfg.flags_2.write_mask = 0;
#if PAN_ARCH >= 11
      cfg.flags_2.no_shader_depth_read = true;
      cfg.flags_2.no_shader_stencil_read = true;
#endif

      cfg.depth_stencil = zsd.gpu;
   };

   cmd_run_fullscreen(cmdbuf, dcd.gpu, true);
}

/*
 * 上板实验 frag_sync_log：标志打开时，flush_tiling 与 wait_finish_tiling 在队列
 * 同步对象数组之后的那一行（panvk_frag_diag.h）记下遍号、等分块完成的门限与等完
 * 之后读到的顶点与分块同步对象序号，供 KMD 的命令流转储（pfdump）读出来。只写
 * 诊断记录，不改任何等待与信号；标志关时不生成这几条存取。
 */
static bool
frag_sync_log(struct panvk_cmd_buffer *cmdbuf)
{
#ifdef PAN_WDDM
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   return (pan_wddm_kmod_coherency_diag(dev->kmod.dev) &
           PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG) != 0;
#else
   (void)cmdbuf;
   return false;
#endif
}

/*
 * 上板实验 frag_plist_snap：标志打开时，wait_finish_tiling 在等完分块之后把这一遍的
 * 平铺器上下文与分块指针表开头抄进同步对象数组之后的快照环（8 槽，
 * panvk_frag_diag.h 的 panvk_frag_plist_snap_*），供 KMD 的命令流转储与出错时的
 * 内存对照。只读这两段、只写诊断记录，不改任何等待与信号；标志关时不生成这几条
 * 存取。
 */
static bool
frag_plist_snap(struct panvk_cmd_buffer *cmdbuf)
{
#ifdef PAN_WDDM
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   return (pan_wddm_kmod_coherency_diag(dev->kmod.dev) &
           PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP) != 0;
#else
   (void)cmdbuf;
   return false;
#endif
}

/* 上板实验 frag_start_delay：快照的对照空转（panvk_frag_diag.h）。与
 * frag_plist_snap 同开时不空转，只做快照。 */
static bool
frag_start_delay(struct panvk_cmd_buffer *cmdbuf)
{
#ifdef PAN_WDDM
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const uint32_t diag = pan_wddm_kmod_coherency_diag(dev->kmod.dev);

   return (diag & PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY) &&
          !(diag & PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP);
#else
   (void)cmdbuf;
   return false;
#endif
}

/* 上板实验 vt_sync_system：结束分块之后给片元流的那次同步加一用 SYSTEM 作用域
 * （kmod 的 PAN_WDDM_COHERENCY_DIAG，见 pan_wddm_kmod.h）。开关关时是 CSG，与上游
 * 相同。 */
static enum mali_cs_sync_scope
vt_sync_scope(struct panvk_cmd_buffer *cmdbuf)
{
#ifdef PAN_WDDM
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   if (pan_wddm_kmod_coherency_diag(dev->kmod.dev) &
       PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM)
      return MALI_CS_SYNC_SCOPE_SYSTEM;
#else
   (void)cmdbuf;
#endif
   return MALI_CS_SYNC_SCOPE_CSG;
}

static void
flush_tiling(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);

   if (!cmdbuf->state.gfx.render.tiler && !inherits_render_ctx(cmdbuf))
      return;

   /* 上板实验 frag_sync_log：进入这一遍的结束分块，先把顶点与分块流的遍号加一
    * （panvk_frag_diag.h），再发出结束分块与同步对象自增：本遍的信号一定晚于遍号，
    * 片元流按遍号对照时不会因为这条流停在两者之间而多数一遍。0、1 与 6 号暂存
    * 寄存器此处不承载别的内容，0、1 号下面会重新装入。 */
   if (frag_sync_log(cmdbuf)) {
      struct cs_index diag_syncobjs = cs_scratch_reg64(b, 0);

      cs_load64_to(b, diag_syncobjs, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, syncobjs));
      panvk_frag_diag_vt_pass(b, diag_syncobjs, cs_scratch_reg32(b, 6));
   }

   /* Flush the tiling operations and signal the internal sync object. */
   cs_finish_tiling(b);

   /* We're relying on PANVK_SUBQUEUE_VERTEX_TILER being the first queue to
    * skip an ADD operation on the syncobjs pointer. */
   STATIC_ASSERT(PANVK_SUBQUEUE_VERTEX_TILER == 0);

#if PAN_ARCH >= 11
   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index add_val = cs_scratch_reg64(b, 2);

   cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, syncobjs));

   cs_move64_to(b, add_val, 1);
   cs_vt_end(b, cs_defer_indirect());
   panvk_instr_sync64_add(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER, true,
                          vt_sync_scope(cmdbuf), add_val, sync_addr,
                          cs_defer_indirect());
#else
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index add_val = cs_scratch_reg64(b, 2);
   /* rk3588gpu-win：v10 结束分块的延迟 vt_end 与同步对象自增必须等全部迭代槽
    * （dev->csf.sb.all_iters_mask），不能只等当前槽 SB_WAIT_ITER(x)：
    *   1. 同命令缓冲里紧跟的第二个渲染通道会立刻切到下一个迭代槽并行运行；若第
    *      二个通道（如 GL ReadPixels 的格式转换 blit 或小绘制）先于第一个慢通道
    *      结束，只等当前槽会让它的 SYNC_ADD64 乱序抢先把 VT 同步对象加一，片元
    *      子队列因此提前启动第一遍的 RUN_FRAGMENT，读到未写完的 varying/位置
    *      （开发板实测 KHR-GL46.geometry_shader.limits.max_texture_units 与无 GS
    *      慢 VS + 快 RP2 均 100% 复现并经此修法归零）。
    *   2. 预编译内核发到顶点/分块流上也会换槽，只等当前槽会漏等换槽前的分块。
    * 信号槽是 DEFERRED_SYNC（1），不在迭代槽掩码（3..7）内，不会自等。 */
   const uint32_t wait_mask = dev->csf.sb.all_iters_mask;

   cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, syncobjs));

   cs_move64_to(b, add_val, 1);

   cs_vt_end(b, cs_defer(wait_mask, SB_ID(DEFERRED_SYNC)));
   panvk_instr_sync64_add(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER, true,
                          vt_sync_scope(cmdbuf), add_val, sync_addr,
                          cs_defer(wait_mask, SB_ID(DEFERRED_SYNC)));
#endif

   /* Update the vertex seqno. One logical add regardless of v10 match arms. */
   cmdbuf->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER]++;
   ++cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].relative_sync_point;
}

/* 单测钩子（tests/panvk_query_ts_mask_test.c 自带同一原型、按架构名调用）：定义前
 * 先声明一次，Linux 档的 -Werror=missing-prototypes 才不拒绝这个外部定义。 */
void panvk_per_arch(cmd_flush_tiling_for_test)(struct panvk_cmd_buffer *cmdbuf);

void
panvk_per_arch(cmd_flush_tiling_for_test)(struct panvk_cmd_buffer *cmdbuf)
{
   flush_tiling(cmdbuf);
}

static void
wait_finish_tiling(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   struct cs_index vt_sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index vt_sync_point = cs_scratch_reg64(b, 2);
   uint64_t rel_vt_sync_point =
      cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].relative_sync_point;

   cs_load64_to(b, vt_sync_addr, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, syncobjs));

   cs_add64(b, vt_sync_point,
            cs_progress_seqno_reg(b, PANVK_SUBQUEUE_VERTEX_TILER),
            rel_vt_sync_point);

   panvk_instr_sync64_wait(cmdbuf, PANVK_SUBQUEUE_FRAGMENT, false,
                           MALI_CS_CONDITION_GREATER, vt_sync_point,
                           vt_sync_addr);

   /* 上板实验 frag_sync_log：等完之后记下门限、此刻读到的顶点与分块同步对象
    * 序号、本流的遍号，供 KMD 的命令流转储判读（位置见 panvk_frag_diag.h）。
    * 这一遍有没有分块与 flush_tiling 入口的判断相同（没有分块时它不发信号）。
    * vt_sync_addr 就是同步对象数组的地址（顶点与分块子队列的同步对象是第 0 个）；
    * 0～3 号暂存寄存器在这里只读，另用 4～7 号。 */
   if (frag_sync_log(cmdbuf)) {
      const bool tiled =
         cmdbuf->state.gfx.render.tiler || inherits_render_ctx(cmdbuf);

      panvk_frag_diag_frag_wait(b, vt_sync_addr, vt_sync_point,
                                cs_scratch_reg64(b, 4), cs_scratch_reg32(b, 6),
                                cs_scratch_reg32(b, 7), tiled);
   }

   /* 上板实验 frag_plist_snap：发出片元作业之前抄下这一遍的平铺器上下文与分块
    * 指针表开头（panvk_frag_diag.h）。平铺器上下文的地址要在录制时就知道：并发
    * 使用的命令缓冲从描述符环里取（render.tiler 是占位值），继承渲染上下文的次级
    * 命令缓冲没有自己的上下文，这两种都不抄。vt_sync_addr（0、1 号）就是同步对象
    * 数组的地址，只读；2～15 号此后不再承载别的内容，issue_fragment_jobs 往下会
    * 重新装入。 */
   if (frag_plist_snap(cmdbuf) && cmdbuf->state.gfx.render.tiler &&
       !(cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) {
      panvk_frag_diag_plist_snap(b, vt_sync_addr,
                                 cmdbuf->state.gfx.render.tiler,
                                 cs_scratch_reg64(b, 14),
                                 cs_scratch_reg64(b, 2),
                                 cs_scratch_reg_tuple(b, 4, 8),
                                 cs_scratch_reg32(b, 12),
                                 cs_scratch_reg32(b, 13));
   }

   /* 上板实验 frag_start_delay：在同一处、对同样的渲染遍做快照的对照空转，只读写
    * 同步对象数组那块分配，寄存器同上（2～15 号）。 */
   if (frag_start_delay(cmdbuf) && cmdbuf->state.gfx.render.tiler &&
       !(cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT)) {
      panvk_frag_diag_start_delay(b, vt_sync_addr, cs_scratch_reg64(b, 2),
                                  cs_scratch_reg64(b, 14),
                                  cs_scratch_reg_tuple(b, 4, 8),
                                  cs_scratch_reg32(b, 13));
   }
}

static uint32_t
calc_tiler_oom_handler_idx(struct panvk_cmd_buffer *cmdbuf)
{
   const struct pan_fb_info *fb = &cmdbuf->state.gfx.render.fb.info;
   bool has_zs_ext = fb->zs.view.zs || fb->zs.view.s;
   uint32_t rt_count = MAX2(fb->rt_count, 1);

   return get_tiler_oom_handler_idx(has_zs_ext, rt_count);
}

static void
setup_tiler_oom_ctx(struct panvk_cmd_buffer *cmdbuf)
{
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);

   /* 描述符数组里只有启用的层（多视图时是启用的视图）：处理程序按这个数走，暂存
    * 描述符紧跟在它们之后（get_fb_descs）。平铺器描述符的个数仍按最高层号算，
    * 与 get_tiler_desc 相同。 */
   uint32_t layer_count = calc_enabled_layer_count(cmdbuf);
   uint32_t td_count = DIV_ROUND_UP(cmdbuf->state.gfx.render.layer_count,
                                    MAX_LAYERS_PER_TILER_DESC);
   uint32_t fbd_sz = calc_fbd_size(cmdbuf);
   const uint32_t fbd_scratch_offset = fbd_sz * layer_count;

   struct cs_index counter = cs_scratch_reg32(b, 1);
   cs_move32_to(b, counter, 0);
   cs_store32(b, counter, cs_subqueue_ctx_reg(b),
              TILER_OOM_CTX_FIELD_OFFSET(counter));

   /* 上下文里存不带指针标记的描述符地址：异常处理程序以它们为基址读写，交给
    * RUN_FRAGMENT 时才加上标记（panvk_fbd_pointer_tag）。 */
   const struct pan_fb_info *fb = &cmdbuf->state.gfx.render.fb.info;
   const uint32_t fbd_tag = panvk_fbd_pointer_tag(
      fb->zs.view.zs || fb->zs.view.s, MAX2(fb->rt_count, 1));
   struct cs_index fbd_ptr_reg = cs_scratch_reg64(b, 6);
   cs_add64(b, fbd_ptr_reg, cs_sr_reg64(b, FRAGMENT, FBD_POINTER),
            -(int32_t)fbd_tag);
   cs_store64(b, fbd_ptr_reg, cs_subqueue_ctx_reg(b),
              TILER_OOM_CTX_FIELD_OFFSET(layer_fbd_ptr));

   struct cs_index scratch_fbd_ptr_reg = cs_scratch_reg64(b, 2);
   cs_add64(b, scratch_fbd_ptr_reg, fbd_ptr_reg, fbd_scratch_offset);
   cs_store64(b, scratch_fbd_ptr_reg, cs_subqueue_ctx_reg(b),
              TILER_OOM_CTX_FIELD_OFFSET(ir_scratch_fbd_ptr));

   struct cs_index td_count_reg = cs_scratch_reg32(b, 4);
   cs_move32_to(b, td_count_reg, td_count);
   cs_store32(b, td_count_reg, cs_subqueue_ctx_reg(b),
              TILER_OOM_CTX_FIELD_OFFSET(td_count));

   struct cs_index layer_count_index = cs_scratch_reg32(b, 5);
   cs_move32_to(b, layer_count_index, layer_count);
   cs_store32(b, layer_count_index, cs_subqueue_ctx_reg(b),
              TILER_OOM_CTX_FIELD_OFFSET(layer_count));

   cs_flush_stores(b);
}

/* 通道末尾的诊断（PANVK_DEBUG=tiler_oom_diag，ISS-VK-CMD-GFX-T560 的一次性探针；布局见
 * panvk_tiler_oom_diag.h 的通道末尾小环）：发生过增量渲染的通道在最后一遍
 * RUN_FRAGMENT 之前取小环的一格，写最近一轮的轮序号（上下文 diag_seq 减一）。返回
 * 时 slot 是这一格的地址，调用方在 RUN_FRAGMENT 前后写 t_last_issue 与 t_last_done。
 * 只用 14～17 号暂存寄存器（增量渲染一支的复制与发作业用 0～13 号）。小环的头在
 * 缓冲里：剩余格数为 0 时写指针回到第 0 格。开关关时不调用，命令流不变。 */
static struct cs_index
emit_tiler_oom_diag_last_slot(struct cs_builder *b)
{
   struct cs_index hdr = cs_scratch_reg64(b, 14);
   struct cs_index seq = cs_scratch_reg32(b, 14);
   struct cs_index slots_left = cs_scratch_reg32(b, 16);
   struct cs_index slot = cs_scratch_reg64(b, 16);
   const int hdr_to_slot0 = (int)(PANVK_TILER_OOM_DIAG_LAST_OFFSET -
                                  PANVK_TILER_OOM_DIAG_LAST_HDR_OFFSET);

   cs_load64_to(b, hdr, cs_subqueue_ctx_reg(b),
                TILER_OOM_CTX_FIELD_OFFSET(diag_base));
   cs_add64(b, hdr, hdr, PANVK_TILER_OOM_DIAG_LAST_HDR_OFFSET);
   cs_load32_to(b, slots_left, hdr,
                offsetof(struct panvk_tiler_oom_diag_last_hdr, slots_left));
   cs_if(b, MALI_CS_CONDITION_EQUAL, slots_left) {
      /* 回到第 0 格：next = 头 + hdr_to_slot0。用 hdr 本身算出再写回头里。 */
      cs_move32_to(b, slots_left, PANVK_TILER_OOM_DIAG_LAST_SLOTS);
      cs_add64(b, hdr, hdr, hdr_to_slot0);
      cs_store64(b, hdr, hdr,
                 -hdr_to_slot0 +
                    (int)offsetof(struct panvk_tiler_oom_diag_last_hdr, next));
      cs_flush_stores(b);
      cs_add64(b, hdr, hdr, -hdr_to_slot0);
   }
   cs_add32(b, slots_left, slots_left, -1);
   cs_store32(b, slots_left, hdr,
              offsetof(struct panvk_tiler_oom_diag_last_hdr, slots_left));
   cs_flush_stores(b);
   /* slots_left 与 slot 共用 16 号寄存器：剩余格数写回之后再装写指针。 */
   cs_load64_to(b, slot, hdr, offsetof(struct panvk_tiler_oom_diag_last_hdr, next));
   cs_add64(b, slot, slot, sizeof(struct panvk_tiler_oom_diag_last));
   cs_store64(b, slot, hdr, offsetof(struct panvk_tiler_oom_diag_last_hdr, next));
   cs_flush_stores(b);
   cs_add64(b, slot, slot, -(int)sizeof(struct panvk_tiler_oom_diag_last));
   /* hdr 用完：14 号改装最近一轮的轮序号。 */
   cs_load32_to(b, seq, cs_subqueue_ctx_reg(b),
                TILER_OOM_CTX_FIELD_OFFSET(diag_seq));
   cs_add32(b, seq, seq, -1);
   cs_store32(b, seq, slot, offsetof(struct panvk_tiler_oom_diag_last, seq));
   cs_flush_stores(b);
   return slot;
}

static VkResult
issue_fragment_jobs(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct cs_tracing_ctx *tracing_ctx =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_FRAGMENT].tracing;
   struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);
   bool has_oq_chain = cmdbuf->state.gfx.render.oq.chain != 0;
   bool has_stats_chain = cmdbuf->state.gfx.render.stats_chain;

   /* Now initialize the fragment bits. */
   cs_update_frag_ctx(b) {
      cs_move32_to(b, cs_sr_reg32(b, FRAGMENT, BBOX_MIN),
                   (fbinfo->draw_extent.miny << 16) | fbinfo->draw_extent.minx);
      cs_move32_to(b, cs_sr_reg32(b, FRAGMENT, BBOX_MAX),
                   (fbinfo->draw_extent.maxy << 16) | fbinfo->draw_extent.maxx);
   }

   bool simul_use =
      cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;

   /* The only bit we patch in FBDs is the tiler pointer. If tiler is not
    * involved (clear job) or if the update can happen in place (not
    * simultaneous use of the command buffer), we can avoid the
    * copy. */
   bool needs_tiling =
      cmdbuf->state.gfx.render.tiler || inherits_render_ctx(cmdbuf);

   /* If the command buffer can run in parallel on different queues, we need
    * to make sure each instance has its own descriptors, unless tiling is
    * not needed (AKA RUN_FRAGMENT used for clears), because then the FBD
    * descriptors are constant (no need to patch them at runtime). */
   bool free_render_descs = simul_use && needs_tiling;
   uint32_t fbd_sz = calc_fbd_size(cmdbuf);
   /* 描述符数组里只有启用的层，暂存描述符紧跟其后（见 setup_tiler_oom_ctx）。 */
   const uint32_t enabled_layer_count = calc_enabled_layer_count(cmdbuf);
   uint32_t scratch_fbd_offset = fbd_sz * enabled_layer_count;
   uint32_t td_count = 0;
   if (needs_tiling) {
      td_count = DIV_ROUND_UP(cmdbuf->state.gfx.render.layer_count,
                              MAX_LAYERS_PER_TILER_DESC);
   }

   /* Update the Tiler OOM context */
   setup_tiler_oom_ctx(cmdbuf);

   /* Enable the oom handler before waiting for the vertex/tiler work.
    * At this point, the tiler oom context has been set up with the correct
    * state for this renderpass, so it's safe to enable. */
   struct cs_index addr_reg = cs_scratch_reg64(b, 0);
   struct cs_index length_reg = cs_scratch_reg32(b, 2);
   uint32_t handler_idx = calc_tiler_oom_handler_idx(cmdbuf);
   uint64_t handler_addr = dev->tiler_oom.handlers_bo->addr.dev +
                           handler_idx * dev->tiler_oom.handler_stride;
   cs_move64_to(b, addr_reg, handler_addr);
   cs_move32_to(b, length_reg, dev->tiler_oom.handler_stride);
   cs_set_exception_handler(b, MALI_CS_EXCEPTION_TYPE_TILER_OOM, addr_reg,
                            length_reg);

   /* Wait for the tiling to be done before submitting the fragment job. */
   wait_finish_tiling(cmdbuf);

   /* Disable the oom handler once the vertex/tiler work has finished.
    * We need to disable the handler at this point as the vertex/tiler subqueue
    * might continue on to the next renderpass and hit an out-of-memory
    * exception prior to the fragment subqueue setting up the tiler oom context
    * for the next renderpass.
    * By disabling the handler here, any exception will be left pending until a
    * new hander is registered, at which point the correct state has been set
    * up. */
   cs_move64_to(b, addr_reg, 0);
   cs_move32_to(b, length_reg, 0);
   cs_set_exception_handler(b, MALI_CS_EXCEPTION_TYPE_TILER_OOM, addr_reg,
                            length_reg);

   /* Use the scratch FBD if incremental render occurred. */
   struct cs_index counter = cs_scratch_reg32(b, 0);
   cs_load32_to(
      b, counter, cs_subqueue_ctx_reg(b),
      offsetof(struct panvk_cs_subqueue_context, tiler_oom_ctx.counter));
   cs_wait_slot(b, SB_ID(LS));
   cs_if(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_update_frag_ctx(b) {
         cs_add64(b, cs_sr_reg64(b, FRAGMENT, FBD_POINTER),
                     cs_sr_reg64(b, FRAGMENT, FBD_POINTER), scratch_fbd_offset);
      }
   }

   /* Applications tend to forget to describe subpass dependencies, especially
    * when it comes to write -> read dependencies on attachments. The
    * proprietary driver forces "others" invalidation as a workaround, and this
    * invalidation even became implicit (done as part of the RUN_FRAGMENT) on
    * v13+. We don't do that in panvk, but we provide a debug flag to help
    * identify those issues. */
   if (PANVK_DEBUG(IMPLICIT_OTHERS_INV)) {
      cs_flush_caches(b, MALI_CS_FLUSH_MODE_NONE, MALI_CS_FLUSH_MODE_NONE,
                      MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, length_reg,
                      cs_defer(0x0, SB_ID(IMM_FLUSH)));
      cs_wait_slot(b, SB_ID(IMM_FLUSH));
   }

   const struct pan_fb_info *fb = &cmdbuf->state.gfx.render.fb.info;
   const bool has_zs_ext = fb->zs.view.zs || fb->zs.view.s;
   const uint32_t rt_count = MAX2(fb->rt_count, 1);

   /* IR was hit: set up IR FBD */
   cs_if(b, MALI_CS_CONDITION_GREATER, counter) {
      /* FBD patching registers */
      struct cs_index scratch_regs = cs_scratch_reg_tuple(b, 0, 5);
      struct cs_index layer_count = cs_scratch_reg32(b, 7);
      struct cs_index layer_fbd_ptr_reg = cs_scratch_reg64(b, 8);
      /* 最后一轮的描述符数组里本层那一份的地址。 */
      struct cs_index ir_fbd_ptr_reg = cs_scratch_reg64(b, 10);
      struct cs_index scratch_fbd_ptr_reg = cs_scratch_reg64(b, 12);

      /* Run fragment is only used after FBD patching */
      struct cs_index run_fragment_regs = cs_scratch_reg_tuple(b, 0, 5);

      /* Get base fbd ptr */
      /* FBD_POINTER 此时指向暂存描述符并带指针标记；读写用的两个基址减去标记
       * （panvk_fbd_pointer_tag），RUN_FRAGMENT 仍用 FBD_POINTER。 */
      const uint32_t fbd_tag = panvk_fbd_pointer_tag(has_zs_ext, rt_count);
      cs_add64(b, layer_fbd_ptr_reg, cs_sr_reg64(b, FRAGMENT, FBD_POINTER),
               -(int32_t)(scratch_fbd_offset + fbd_tag));
      cs_add64(b, scratch_fbd_ptr_reg, cs_sr_reg64(b, FRAGMENT, FBD_POINTER),
               -(int32_t)fbd_tag);

      /* 最后一轮的描述符数组（get_fb_descs 写进上下文的地址）。 */
      cs_load64_to(b, ir_fbd_ptr_reg, cs_subqueue_ctx_reg(b),
                   TILER_OOM_CTX_FIELD_OFFSET(ir_descs) +
                      sizeof(uint64_t) * PANVK_IR_LAST_PASS);

      /* 通道末尾的诊断（PANVK_DEBUG=tiler_oom_diag）：最后一遍片元作业前后各一个
       * GPU 时间戳，带最近一轮增量渲染的轮序号。开关关时不发这些指令。 */
      const bool oom_diag = PANVK_DEBUG(TILER_OOM_DIAG);
      struct cs_index last_slot = cs_scratch_reg64(b, 16);
      if (oom_diag)
         last_slot = emit_tiler_oom_diag_last_slot(b);

      if (enabled_layer_count <= 1) {
         panvk_per_arch(cs_copy_ir_fbd)(b, has_zs_ext, rt_count,
                                        layer_fbd_ptr_reg, ir_fbd_ptr_reg,
                                        scratch_fbd_ptr_reg, scratch_regs);

         if (oom_diag)
            cs_store_state(b, last_slot,
                           offsetof(struct panvk_tiler_oom_diag_last, t_last_issue),
                           MALI_CS_STATE_TIMESTAMP, cs_now());
         cs_trace_run_fragment(b, tracing_ctx, run_fragment_regs, false,
                               MALI_TILE_RENDER_ORDER_Z_ORDER);
         /* 片元作业做完时记（延迟到全部迭代槽，不挡后面的命令流）。 */
         if (oom_diag)
            cs_store_state(b, last_slot,
                           offsetof(struct panvk_tiler_oom_diag_last, t_last_done),
                           MALI_CS_STATE_TIMESTAMP,
                           cs_defer(dev->csf.sb.all_iters_mask,
                                    SB_ID(DEFERRED_SYNC)));
      } else {
         cs_move32_to(b, layer_count, enabled_layer_count);
         cs_while(b, MALI_CS_CONDITION_GREATER, layer_count) {
            cs_add32(b, layer_count, layer_count, -1);

            panvk_per_arch(cs_copy_ir_fbd)(b, has_zs_ext, rt_count,
                                           layer_fbd_ptr_reg, ir_fbd_ptr_reg,
                                           scratch_fbd_ptr_reg, scratch_regs);

            /* 诊断：多层通道留最后一层的两个时间戳。 */
            if (oom_diag)
               cs_store_state(b, last_slot,
                              offsetof(struct panvk_tiler_oom_diag_last, t_last_issue),
                              MALI_CS_STATE_TIMESTAMP, cs_now());
            cs_trace_run_fragment(b, tracing_ctx, run_fragment_regs, false,
                                  MALI_TILE_RENDER_ORDER_Z_ORDER);

            /* 两个数组各前进一层。 */
            cs_add64(b, layer_fbd_ptr_reg, layer_fbd_ptr_reg, fbd_sz);
            cs_add64(b, ir_fbd_ptr_reg, ir_fbd_ptr_reg, fbd_sz);

            /* Serialize run fragments since we reuse FBD for the runs */
            cs_wait_slots(b, dev->csf.sb.all_iters_mask);
            if (oom_diag)
               cs_store_state(b, last_slot,
                              offsetof(struct panvk_tiler_oom_diag_last, t_last_done),
                              MALI_CS_STATE_TIMESTAMP, cs_now());
         }
      }
   }
   cs_else(b) {
      if (cmdbuf->state.gfx.render.layer_count <= 1) {
         cs_trace_run_fragment(b, tracing_ctx, cs_scratch_reg_tuple(b, 0, 4),
                               false, MALI_TILE_RENDER_ORDER_Z_ORDER);
      } else {
         struct cs_index run_fragment_regs = cs_scratch_reg_tuple(b, 0, 4);
         struct cs_index remaining_layers = cs_scratch_reg32(b, 4);

         cs_move32_to(b, remaining_layers, calc_enabled_layer_count(cmdbuf));
         cs_while(b, MALI_CS_CONDITION_GREATER, remaining_layers) {
            cs_add32(b, remaining_layers, remaining_layers, -1);

            cs_trace_run_fragment(b, tracing_ctx, run_fragment_regs, false,
                                  MALI_TILE_RENDER_ORDER_Z_ORDER);

            cs_update_frag_ctx(b)
               cs_add64(b, cs_sr_reg64(b, FRAGMENT, FBD_POINTER),
                        cs_sr_reg64(b, FRAGMENT, FBD_POINTER), fbd_sz);
         }
      }
   }

   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index sb_update_scratch_regs = cs_scratch_reg_tuple(b, 2, 2);
   struct cs_index add_val = cs_scratch_reg64(b, 4);
   struct cs_index add_val_lo = cs_scratch_reg32(b, 4);
   struct cs_index ringbuf_sync_addr = cs_scratch_reg64(b, 6);
   struct cs_index release_sz = cs_scratch_reg32(b, 8);

   struct cs_index completed = cs_scratch_reg_tuple(b, 10, 4);
   struct cs_index completed_top = cs_scratch_reg64(b, 10);
   struct cs_index completed_bottom = cs_scratch_reg64(b, 12);
   struct cs_index cur_tiler = cs_reg64(b, 38);
   struct cs_index tiler_count = cs_reg32(b, 47);
   struct cs_index oq_chain = cs_scratch_reg64(b, 10);
   struct cs_index oq_chain_lo = cs_scratch_reg32(b, 10);
   struct cs_index oq_syncobj = cs_scratch_reg64(b, 12);

   cs_move64_to(b, add_val, 1);

   if (free_render_descs) {
      cs_move32_to(b, release_sz, calc_render_descs_size(cmdbuf));
      cs_load64_to(b, ringbuf_sync_addr, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context,
                            render.desc_ringbuf.syncobj));
   }

   cs_move32_to(b, tiler_count, td_count);

   cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, syncobjs));
   cs_add64(b, sync_addr, sync_addr,
            PANVK_SUBQUEUE_FRAGMENT * sizeof(struct panvk_cs_sync64));

   cs_iter_sb_update(cmdbuf, PANVK_SUBQUEUE_FRAGMENT, sb_update_scratch_regs,
                     sb_upd_ctx) {
      /* 这后面的三处延迟操作都等下一个槽以外的全部迭代槽。片元流在预编译内核发
       * 到它上面时会换槽，换槽之前发出的片元作业留在旧槽上；只等当前槽就等不到
       * 它，下一遍的分块器会在它还在读多边形列表时重写它用的块。上游只等当前槽，
       * 因为它没有这种换槽。
       * 信号仍置下一个槽，下一遍的这段代码在本遍结束之前不会开始，用过的堆块不
       * 会提前退回。
       */
#if PAN_ARCH >= 11
      const struct cs_async_op async = cs_defer_indirect();

      cs_set_state(b, MALI_CS_SET_STATE_TYPE_SB_SEL_DEFERRED,
                   sb_upd_ctx.regs.next_sb);
#else
      /* 11 起的延迟操作经间接掩码表达，等哪一槽由 cs_iter_sb_update 的上下文决
       * 定，不吃这个掩码；本板的 Mali-G610 走这一支。
       * 掩码去掉下一个槽：结束片元作业的信号置在这一槽上，信号槽在等待开始之前
       * 就已加一，掩码含它就是等自己，cs_defer 断言不许这样。去掉它不少等任何
       * 作业：这个分支的前导已经同步等过下一个槽。 */
      const uint32_t wait_mask =
         dev->csf.sb.all_iters_mask & ~SB_WAIT_ITER(sb_upd_ctx.next_sb);
      struct cs_async_op async =
         cs_defer(wait_mask, SB_ITER(sb_upd_ctx.next_sb));
#endif

      if (td_count == 1) {
         cs_load_to(b, completed, cur_tiler, BITFIELD_MASK(4), 40);
         cs_finish_fragment(b, true, completed_top, completed_bottom, async);
      } else if (td_count > 1) {
         cs_while(b, MALI_CS_CONDITION_GREATER, tiler_count) {
            cs_load_to(b, completed, cur_tiler, BITFIELD_MASK(4), 40);
            cs_finish_fragment(b, false, completed_top, completed_bottom,
                               async);
            cs_update_frag_ctx(b)
               cs_add64(b, cur_tiler, cur_tiler, pan_size(TILER_CONTEXT));
            cs_add32(b, tiler_count, tiler_count, -1);
         }
         cs_frag_end(b, async);
      }

#if PAN_ARCH >= 11
      cs_set_state_imm32(b, MALI_CS_SET_STATE_TYPE_SB_SEL_DEFERRED,
                         SB_ID(DEFERRED_SYNC));
#else
      async = cs_defer(wait_mask, SB_ID(DEFERRED_SYNC));
#endif

      if (free_render_descs) {
         cs_sync32_add(b, true, MALI_CS_SYNC_SCOPE_CSG, release_sz,
                       ringbuf_sync_addr, async);
      }

      if (has_oq_chain) {
         struct cs_index flush_id = oq_chain_lo;
         cs_move32_to(b, flush_id, 0);

#if PAN_ARCH >= 11
         /* FLUSH_CACHE2 is part of the deferred group so we need to
          * temporarily set DEFERRED_FLUSH here to use the right scoreboard in
          * indirect mode */
         cs_set_state_imm32(b, MALI_CS_SET_STATE_TYPE_SB_SEL_DEFERRED,
                            SB_ID(DEFERRED_FLUSH));
#else
         async = cs_defer(wait_mask, SB_ID(DEFERRED_FLUSH));
#endif
         cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                         MALI_CS_OTHER_FLUSH_MODE_NONE, flush_id, async);
#if PAN_ARCH >= 11
         cs_set_state_imm32(b, MALI_CS_SET_STATE_TYPE_SB_SEL_DEFERRED,
                            SB_ID(DEFERRED_SYNC));
#else
         async = cs_defer(wait_mask, SB_ID(DEFERRED_SYNC));
#endif

         cs_load64_to(b, oq_chain, cs_subqueue_ctx_reg(b),
                      offsetof(struct panvk_cs_subqueue_context, render.oq_chain));

         /* For WAR dependency on subqueue_context.render.oq_chain. */
         cs_flush_loads(b);

         /* We use oq_syncobj as a placeholder to reset the oq_chain. */
         cs_move64_to(b, oq_syncobj, 0);
         cs_store64(b, oq_syncobj, cs_subqueue_ctx_reg(b),
                    offsetof(struct panvk_cs_subqueue_context, render.oq_chain));

         cs_single_link_list_for_each_from(b, oq_chain,
                                           struct panvk_cs_occlusion_query, node) {
            cs_load64_to(b, oq_syncobj, oq_chain,
                         offsetof(struct panvk_cs_occlusion_query, syncobj));
            cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, add_val_lo, oq_syncobj,
                          cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
         }
      }

      /* rk3588gpu-win：含片元调用位的统计查询在渲染通道内结束时，这里才置
       * 可用位。片元调用的原子加就在刚发的片元作业里，所以这一次刷缓存等全部
       * iter 槽：本作业的结束信号就在其中一个槽上（遮挡查询的计数在 tiler 上，
       * wait_finish_tiling 已经等过，可以只等上一作业）。刷缓存写回之后才置
       * 可用位。
       */
      if (has_stats_chain) {
         /* rk3588gpu-win：三个寄存器号与这一段在用的其它寄存器见
          * panvk_cmd_gs_params.h；v10、v11 只有 0～17 号暂存寄存器。 */
         STATIC_ASSERT(PANVK_FRAG_END_STATS_CHAIN_REG + 2 <= CS_REG_SCRATCH_COUNT);
         STATIC_ASSERT(PANVK_FRAG_END_STATS_SYNCOBJ_REG + 2 <=
                       CS_REG_SCRATCH_COUNT);
         STATIC_ASSERT(PANVK_FRAG_END_STATS_LINKED_REG + 1 <=
                       CS_REG_SCRATCH_COUNT);

         struct cs_index stats_flush_id = oq_chain_lo;
         struct cs_index stats_chain =
            cs_scratch_reg64(b, PANVK_FRAG_END_STATS_CHAIN_REG);
         struct cs_index stats_syncobj =
            cs_scratch_reg64(b, PANVK_FRAG_END_STATS_SYNCOBJ_REG);
         struct cs_index stats_linked =
            cs_scratch_reg32(b, PANVK_FRAG_END_STATS_LINKED_REG);

         cs_move32_to(b, stats_flush_id, 0);
         cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                         MALI_CS_OTHER_FLUSH_MODE_NONE, stats_flush_id,
                         cs_defer(dev->csf.sb.all_iters_mask,
                                  SB_ID(DEFERRED_FLUSH)));

         cs_load64_to(b, stats_chain, cs_subqueue_ctx_reg(b),
                      offsetof(struct panvk_cs_subqueue_context,
                               render.stats_chain));

         /* For WAR dependency on subqueue_context.render.stats_chain. */
         cs_flush_loads(b);

         /* We use stats_syncobj as a placeholder to reset the chain. */
         cs_move64_to(b, stats_syncobj, 0);
         cs_store64(b, stats_syncobj, cs_subqueue_ctx_reg(b),
                    offsetof(struct panvk_cs_subqueue_context,
                             render.stats_chain));

         cs_single_link_list_for_each_from(b, stats_chain,
                                           struct panvk_cs_stats_query, node) {
            cs_load64_to(b, stats_syncobj, stats_chain,
                         offsetof(struct panvk_cs_stats_query, syncobj));
            /* rk3588gpu-win：收尾过就把节点标为未挂链，下一条渲染通道再执行
             * 同一个次级命令缓冲时可以重新挂。 */
            cs_move32_to(b, stats_linked, 0);
            cs_store32(b, stats_linked, stats_chain,
                       offsetof(struct panvk_cs_stats_query, linked));
            cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, add_val_lo,
                          stats_syncobj,
                          cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
         }
         cs_flush_stores(b);

         /* 收尾过就清标志；暂停的渲染通道不清，等恢复那一段的 EndRendering。 */
         cmdbuf->state.gfx.render.stats_chain = false;
      }

      panvk_instr_sync64_add(cmdbuf, PANVK_SUBQUEUE_FRAGMENT, true,
                             MALI_CS_SYNC_SCOPE_CSG, add_val, sync_addr, async);
   }

   /* Update the ring buffer position. */
   if (free_render_descs) {
      cs_render_desc_ringbuf_move_ptr(b, calc_render_descs_size(cmdbuf),
                                      !tracing_ctx->enabled);
   }

   /* Update the frag seqno. One logical add regardless of v10 match arms. */
   cmdbuf->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT]++;
   ++cmdbuf->state.cs[PANVK_SUBQUEUE_FRAGMENT].relative_sync_point;


   return VK_SUCCESS;
}

/* 单测钩子（tests/panvk_query_ts_mask_test.c 自带同一原型、按架构名调用）：定义前
 * 先声明一次，Linux 档的 -Werror=missing-prototypes 才不拒绝这个外部定义。 */
VkResult panvk_per_arch(cmd_issue_fragment_jobs_for_test)(
   struct panvk_cmd_buffer *cmdbuf);

VkResult
panvk_per_arch(cmd_issue_fragment_jobs_for_test)(
   struct panvk_cmd_buffer *cmdbuf)
{
   return issue_fragment_jobs(cmdbuf);
}

static void
handle_deferred_queries(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   for (uint32_t sq = 0; sq < PANVK_SUBQUEUE_COUNT; ++sq) {
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, sq);
      struct cs_index current = cs_scratch_reg64(b, 0);
      struct cs_index reports = cs_scratch_reg64(b, 2);
      struct cs_index next = cs_scratch_reg64(b, 4);
      int offset = sizeof(uint64_t) * sq;

      cs_load64_to(
         b, current, cs_subqueue_ctx_reg(b),
         offsetof(struct panvk_cs_subqueue_context, render.ts_chain.head));

      cs_while(b, MALI_CS_CONDITION_NEQUAL, current) {

         cs_load64_to(b, reports, current,
                      offsetof(struct panvk_cs_timestamp_query, reports));

         cs_if(b, MALI_CS_CONDITION_NEQUAL, reports)
            cs_store_state(b, reports, offset, MALI_CS_STATE_TIMESTAMP,
                           cs_defer(dev->csf.sb.all_iters_mask, SB_ID(LS)));

         cs_load64_to(b, next, current,
                      offsetof(struct panvk_cs_timestamp_query, node.next));

         if (sq == PANVK_QUERY_TS_INFO_SUBQUEUE) {
            /* WAR on panvk_cs_timestamp_query::next. */
            cs_flush_loads(b);
            struct cs_index tmp = cs_scratch_reg64(b, 6);
            cs_move64_to(b, tmp, 0);
            cs_store64(b, tmp, current,
                       offsetof(struct panvk_cs_timestamp_query, node.next));

            cs_single_link_list_add_tail(
               b, cs_subqueue_ctx_reg(b),
               offsetof(struct panvk_cs_subqueue_context, render.ts_done_chain),
               current, offsetof(struct panvk_cs_timestamp_query, node),
               cs_scratch_reg_tuple(b, 10, 4));
         }

         cs_add64(b, current, next, 0);
      }

      cs_move64_to(b, current, 0);
      cs_store64(
         b, current, cs_subqueue_ctx_reg(b),
         offsetof(struct panvk_cs_subqueue_context, render.ts_chain.head));
      cs_flush_stores(b);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndRendering)(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   bool suspending = cmdbuf->state.gfx.render.flags & VK_RENDERING_SUSPENDING_BIT;
   VkResult result;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_FRAGMENT);

   if (!suspending) {
      struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;

      /* If no draw was performed, we should ensure sample count is valid and that we emit tile size */
      panvk_per_arch(cmd_select_tile_size)(cmdbuf);

      bool clear = fbinfo->zs.clear.z | fbinfo->zs.clear.s;
      for (unsigned i = 0; i < fbinfo->rt_count; i++)
         clear |= fbinfo->rts[i].clear;

      if (clear && !inherits_render_ctx(cmdbuf)) {
         result = get_fb_descs(cmdbuf);
         if (result != VK_SUCCESS)
            return;
      }

      /* Flush the last occlusion query before ending the render pass if
       * this query has ended while we were inside the render pass. */
      if (cmdbuf->state.gfx.render.oq.last !=
          cmdbuf->state.gfx.occlusion_query.syncobj) {
         result = wrap_prev_oq(cmdbuf);
         if (result != VK_SUCCESS)
            return;
      }

      if (cmdbuf->state.gfx.render.fbds.gpu || inherits_render_ctx(cmdbuf)) {
         flush_tiling(cmdbuf);
         issue_fragment_jobs(cmdbuf);

         handle_deferred_queries(cmdbuf);
      }
   } else if (!inherits_render_ctx(cmdbuf)) {
      /* If we're suspending the render pass and we didn't inherit the render
       * context, we need to emit it now, so it's available when the render pass
       * is resumed. */
      VkResult result = get_render_ctx(cmdbuf);
      if (result != VK_SUCCESS)
         return;
   }

   memset(&cmdbuf->state.gfx.render.fbds, 0,
          sizeof(cmdbuf->state.gfx.render.fbds));
   memset(&cmdbuf->state.gfx.render.oq, 0, sizeof(cmdbuf->state.gfx.render.oq));
   cmdbuf->state.gfx.render.tiler = 0;

   /* If we're finished with this render pass, make sure we reset the flags
    * so any barrier encountered after EndRendering() doesn't try to flush
    * draws. */
   cmdbuf->state.gfx.render.flags = 0;
   cmdbuf->state.gfx.render.suspended = suspending;
   cmdbuf->state.gfx.render.in_render_pass = false;

   /* If we're not suspending, we need to resolve attachments. */
   if (!suspending)
      panvk_per_arch(cmd_meta_resolve_attachments)(cmdbuf);

   struct panvk_instr_end_args instr_info = {
      .render = {
         .flags = cmdbuf->state.gfx.render.flags,
         .fb = &cmdbuf->state.gfx.render.fb.info,
      }};
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   panvk_per_arch(panvk_instr_end_work_async)(
      PANVK_SUBQUEUE_VERTEX_TILER, cmdbuf, PANVK_INSTR_WORK_TYPE_RENDER,
      &instr_info, cs_defer(dev->csf.sb.all_iters_mask, 0));
   panvk_per_arch(panvk_instr_end_work_async)(
      PANVK_SUBQUEUE_FRAGMENT, cmdbuf, PANVK_INSTR_WORK_TYPE_RENDER,
      &instr_info, cs_defer(dev->csf.sb.all_iters_mask, 0));
}
#endif /* !PANVK_LAYER_PLAN_UNIT_TEST */
