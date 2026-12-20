/*
 * Copyright (C) 2022 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_xfb_info.h"
#include "pan_nir.h"

static void
lower_xfb_output(nir_builder *b, nir_intrinsic_instr *intr,
                 unsigned start_component, unsigned num_components,
                 unsigned buffer, unsigned offset_words)
{
   assert(buffer < MAX_XFB_BUFFERS);

   /* 字节步长取 nir_xfb_info（16 位），不经 8 位 dword 的 shader_info.xfb_stride：
    * 后者放不下 1 KiB 以上的步长（D3D11 允许到 2048 字节） */
   uint16_t stride = b->shader->xfb_info->buffers[buffer].stride;
   assert(stride != 0);

   uint16_t offset = offset_words * 4;

   nir_def *index = nir_iadd(
      b, nir_imul(b, nir_load_instance_id(b), nir_load_num_vertices(b)),
      nir_load_raw_vertex_id_pan(b));

   BITSET_SET(b->shader->info.system_values_read,
              SYSTEM_VALUE_VERTEX_ID_ZERO_BASE);
   BITSET_SET(b->shader->info.system_values_read, SYSTEM_VALUE_INSTANCE_ID);

   nir_def *buf = nir_load_xfb_address(b, 64, .base = buffer);
   nir_def *addr = nir_iadd(
      b, buf,
      nir_u2u64(b, nir_iadd_imm(b, nir_imul_imm(b, index, stride), offset)));

   /* start_component 按 varying 槽里的分量计（nir_io_add_intrinsic_xfb_info），
    * store_output 的源从 nir_intrinsic_component 那一个分量起：location_frac 非 0
    * 输出（标量、半个 vec4）按差值取源的通道 */
   const unsigned first = nir_intrinsic_component(intr);
   assert(start_component >= first &&
          start_component + num_components <=
             first + nir_src_num_components(intr->src[0]));

   nir_def *src = intr->src[0].ssa;
   nir_component_mask_t mask = nir_component_mask(num_components);
   nir_def *value = nir_channels(b, src, mask << (start_component - first));
   nir_store_global(b, value, addr);
}

static bool
lower_xfb(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   /* In transform feedback programs, vertex ID becomes zero-based, so apply
    * that lowering even on Valhall.
    */
   if (intr->intrinsic == nir_intrinsic_load_vertex_id) {
      b->cursor = nir_instr_remove(&intr->instr);

      nir_def *repl = nir_iadd(b, nir_load_raw_vertex_id_pan(b),
                               nir_load_raw_vertex_offset_pan(b));

      nir_def_rewrite_uses(&intr->def, repl);
      return true;
   }

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   bool progress = false;

   b->cursor = nir_before_instr(&intr->instr);

   for (unsigned i = 0; i < 2; ++i) {
      nir_io_xfb xfb =
         i ? nir_intrinsic_io_xfb2(intr) : nir_intrinsic_io_xfb(intr);
      for (unsigned j = 0; j < 2; ++j) {
         if (!xfb.out[j].num_components)
            continue;

         lower_xfb_output(b, intr, i * 2 + j, xfb.out[j].num_components,
                          xfb.out[j].buffer, xfb.out[j].offset);
         progress = true;
      }
   }

   nir_instr_remove(&intr->instr);
   return progress;
}

bool
pan_nir_lower_xfb(nir_shader *nir)
{
   return nir_shader_intrinsics_pass(
      nir, lower_xfb, nir_metadata_control_flow, NULL);
}
