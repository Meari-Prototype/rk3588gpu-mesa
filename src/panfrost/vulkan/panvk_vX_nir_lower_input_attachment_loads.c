/*
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_shader.c which is:
 * Copyright © 2019 Google LLC
 *
 * Also derived from anv_pipeline.c which is
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "panvk_device.h"
#include "panvk_shader.h"

#include "vk_graphics_state.h"

#include "nir.h"
#include "nir_builder.h"
#include "pan_nir.h"

struct panvk_lower_input_attachment_load_ctx {
   uint32_t ro_color_mask;
   uint32_t input_attachment_read;
   /* 管线状态的输入附件映射；没有管线状态或状态里没有映射时为空。 */
   const struct vk_input_attachment_location_state *ial;
};

static bool
collect_frag_writes(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_store_deref)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);

   if (deref->modes != nir_var_shader_out)
      return false;

   nir_variable *var = nir_deref_instr_get_variable(deref);
   assert(var);

   if (var->data.location < FRAG_RESULT_DATA0 ||
       var->data.location > FRAG_RESULT_DATA7)
      return false;

   uint32_t *written_mask = data;

   *written_mask |= BITFIELD_BIT(var->data.location - FRAG_RESULT_DATA0);
   return true;
}

static uint32_t
readonly_color_mask(nir_shader *nir,
                    const struct vk_graphics_pipeline_state *state)
{
   if (!state || !state->ial || !state->cal)
      return 0;

   uint32_t in_mask = 0, out_mask = 0;

   for (uint32_t i = 0; i < ARRAY_SIZE(state->ial->color_map); i++) {
      if (i >= state->ial->color_attachment_count)
         break;

      if (state->ial->color_map[i] != MESA_VK_ATTACHMENT_UNUSED)
         in_mask |= BITFIELD_BIT(i);
   }

   NIR_PASS(_, nir, nir_shader_intrinsics_pass, collect_frag_writes,
            nir_metadata_all, &out_mask);

   for (uint32_t i = 0; i < ARRAY_SIZE(state->cal->color_map); i++) {
      if (state->ial->color_map[i] == MESA_VK_ATTACHMENT_UNUSED)
         out_mask &= ~BITFIELD_BIT(i);
   }

   return in_mask & ~out_mask;
}

/* 读颜色附件的瓦片缓冲。只读的颜色附件（ro_color_mask）用 load_tile_res，其余
 * 用 load_tile；target 是颜色附件号。 */
static nir_def *
load_color_attachment(nir_builder *b, nir_intrinsic_instr *intr,
                      const struct panvk_lower_input_attachment_load_ctx *ctx,
                      nir_def *target, nir_def *index_ssa,
                      nir_io_semantics iosem)
{
   nir_alu_type dest_type = nir_intrinsic_dest_type(intr);
   nir_def *conversion = nir_load_input_attachment_conv_pan(b, index_ssa);
   nir_def *is_read_only =
      nir_i2b(b, nir_iand_imm(b, nir_ishl(b, nir_imm_int(b, 1), target),
                              ctx->ro_color_mask));
   nir_def *load_ro_color, *load_rw_color;

   iosem.location = FRAG_RESULT_DATA0;
   nir_push_if(b, is_read_only);
   {
      load_ro_color = nir_load_tile_res_pan(
         b, intr->def.num_components, intr->def.bit_size,
         pan_nir_tile_rt_sample(b, target, intr->src[2].ssa),
         pan_nir_tile_default_coverage(b),
         conversion, .dest_type = dest_type,
         .access = nir_intrinsic_access(intr), .io_semantics = iosem);
   }
   nir_push_else(b, NULL);
   {
      load_rw_color = nir_load_tile_pan(
         b, intr->def.num_components, intr->def.bit_size,
         pan_nir_tile_rt_sample(b, target, intr->src[2].ssa),
         pan_nir_tile_default_coverage(b),
         conversion, .dest_type = dest_type,
         .access = nir_intrinsic_access(intr), .io_semantics = iosem);
   }
   nir_pop_if(b, NULL);
   return nir_if_phi(b, load_ro_color, load_rw_color);
}

/* 读深度模板附件的瓦片缓冲：结果类型为 float 时读深度，否则读模板。 */
static nir_def *
load_zs_attachment(nir_builder *b, nir_intrinsic_instr *intr,
                   nir_def *index_ssa, nir_io_semantics iosem)
{
   nir_alu_type dest_type = nir_intrinsic_dest_type(intr);

#if PAN_ARCH < 9
   /* On v7, we need to pass the depth format around. If we use a
    * conversion of zero, like we do on v9+, the GPU reports an
    * INVALID_INSTR_ENC. */
   struct mali_internal_conversion_packed stencil_conv;

   pan_pack(&stencil_conv, INTERNAL_CONVERSION, cfg) {
      cfg.register_format = MALI_REGISTER_FILE_FORMAT_U32;
      cfg.memory_format = GENX(pan_dithered_format_from_pipe_format)(
         PIPE_FORMAT_S8_UINT, false);
   }

   nir_def *conversion =
      dest_type == nir_type_uint32
         ? nir_imm_int(b, stencil_conv.opaque[0])
         : nir_load_input_attachment_conv_pan(b, index_ssa);
#else
   nir_def *conversion = nir_imm_int(b, 0);
#endif

   iosem.location = dest_type == nir_type_float32 ? FRAG_RESULT_DEPTH
                                                  : FRAG_RESULT_STENCIL;
   /* 这条常量不被用到，之后的死代码消除会去掉。保留它，使目标运行时才定的一支
    * 与上游 mesa 的降低结果逐条相同。 */
   (void)nir_imm_int(b, 0);
   nir_def *load_zs = nir_load_tile_pan(
      b, intr->def.num_components, intr->def.bit_size,
      pan_nir_tile_location_sample(b, iosem.location, intr->src[2].ssa),
      pan_nir_tile_default_coverage(b),
      conversion, .dest_type = dest_type,
      .access = nir_intrinsic_access(intr), .io_semantics = iosem);

   /* If we loaded the stencil value, the upper 24 bits might contain
    * garbage, hence the masking done here. */
   if (iosem.location == FRAG_RESULT_STENCIL)
      load_zs = nir_iand_imm(b, load_zs, BITFIELD_MASK(8));

   return load_zs;
}

static bool
lower_input_attachment_load(nir_builder *b, nir_intrinsic_instr *intr,
                            void *data)
{
   struct panvk_lower_input_attachment_load_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_image_deref_load &&
       intr->intrinsic != nir_intrinsic_image_deref_sparse_load)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   enum glsl_sampler_dim image_dim = glsl_get_sampler_dim(deref->type);
   if (image_dim != GLSL_SAMPLER_DIM_SUBPASS &&
       image_dim != GLSL_SAMPLER_DIM_SUBPASS_MS)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   uint32_t index_imm = 0, range = 1;
   nir_def *index_ssa = NULL;
   if (deref->deref_type == nir_deref_type_array) {
      nir_deref_instr *parent = nir_deref_instr_parent(deref);
      if (nir_src_is_const(deref->arr.index)) {
         index_imm = nir_src_as_uint(deref->arr.index);
      } else {
         index_ssa = deref->arr.index.ssa;
         range = glsl_array_size(parent->type);
      }
      deref = parent;
   }

   /* 下标是常量时 index_ssa 在下面取 nir_imm_int，sysval 降低看到的也是常量。 */
   const bool index_is_const = index_ssa == NULL;

   assert(deref->deref_type == nir_deref_type_var);
   nir_variable *var = deref->var;

   const unsigned base_idx =
      var->data.index != NIR_VARIABLE_NO_INDEX ? var->data.index + 1 : 0;
   index_imm += base_idx;
   index_ssa = index_ssa ?
      nir_iadd_imm(b, index_ssa, base_idx) : nir_imm_int(b, index_imm);

   /* Zero means variable array. */
   range = range == 0 ? 9 - index_imm : range;
   ctx->input_attachment_read |= BITFIELD_RANGE(index_imm, range);

   nir_io_semantics iosem = {0};
   iosem.fb_fetch_output = true;
   iosem.fb_fetch_output_coherent = !!(nir_intrinsic_access(intr) & ACCESS_COHERENT);

   /* 管线状态给了输入附件映射、下标是常量时，sysval 降低按同一个判定
    * （panvk_input_attachment_static_target）把目标折成常量，另一支不可达。这里
    * 只生成会走到的那一支：目标是附件时只读瓦片缓冲，不留经描述符取图像的读，
    * 编出的程序因此不引用这个输入附件变量的描述符集与绑定。没有对应描述符的
    * 输入附件变量（例如驱动自己加的深度读）由此不要求命令缓冲绑定描述符集。
    * 映射里没有这个下标时只留经描述符的读。 */
   if (ctx->ial != NULL && index_is_const) {
      const uint32_t static_target =
         panvk_input_attachment_static_target(ctx->ial, index_imm);
      nir_def *load;

      if (static_target == ~0u) {
         /* 原指令留给下面的 nir_lower_input_attachments 降成经描述符的读。 */
         return true;
      } else if (static_target == PANVK_ZS_ATTACHMENT) {
         load = load_zs_attachment(b, intr, index_ssa, iosem);
      } else {
         load = load_color_attachment(b, intr, ctx,
                                      nir_imm_int(b, static_target),
                                      index_ssa, iosem);
      }

      nir_def_replace(&intr->def, load);
      return true;
   }

   nir_def *target = nir_load_input_attachment_target_pan(b, index_ssa);
   nir_def *load_img, *load_output;

   nir_push_if(b, nir_ine_imm(b, target, ~0));
   {
      nir_def *is_color_att = nir_ilt_imm(b, target, 8);
      nir_def *load_color, *load_zs;

      nir_push_if(b, is_color_att);
      {
         load_color =
            load_color_attachment(b, intr, ctx, target, index_ssa, iosem);
      }
      nir_push_else(b, NULL);
      {
         load_zs = load_zs_attachment(b, intr, index_ssa, iosem);
      }
      nir_pop_if(b, NULL);

      load_output = nir_if_phi(b, load_color, load_zs);
   }
   nir_push_else(b, NULL);
   {
      nir_instr *load_clone = nir_instr_clone(b->shader, &intr->instr);
      nir_builder_instr_insert(b, load_clone);
      load_img = &nir_instr_as_intrinsic(load_clone)->def;
   }
   nir_pop_if(b, NULL);

   nir_def_replace(&intr->def, nir_if_phi(b, load_output, load_img));

   return true;
}

bool
panvk_per_arch(nir_lower_input_attachment_loads)(
   nir_shader *nir,
   const struct vk_graphics_pipeline_state *state,
   uint32_t *input_attachment_read_out)
{
   bool progress = false;
   struct panvk_lower_input_attachment_load_ctx ia_load_ctx = {
      .ro_color_mask = readonly_color_mask(nir, state),
      .ial = state ? state->ial : NULL,
   };

   NIR_PASS(progress, nir, nir_shader_intrinsics_pass,
            lower_input_attachment_load, nir_metadata_none,
            &ia_load_ctx);

   if (input_attachment_read_out)
      *input_attachment_read_out = ia_load_ctx.input_attachment_read;

   /* Lower the remaining input attachment loads. */
   struct nir_input_attachment_options lower_input_attach_opts = { };
   NIR_PASS(progress, nir, nir_lower_input_attachments,
            &lower_input_attach_opts);

   return progress;
}
