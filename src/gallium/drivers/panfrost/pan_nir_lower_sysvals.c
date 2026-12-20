/*
 * Copyright (C) 2020-2023 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "compiler/nir/nir_builder.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "poly/nir/poly_nir.h"

/* poly 留下的内部指令的驱动侧降低，几何着色器各段与外壳、域两个阶段共用一份。
 * 两个阶段经 src/poly 改写后留下的内部指令与几何着色器同源，两处落法相同，
 * 因此共用一份入口。两个阶段改写后各剩哪几条、各自落成什么，单测
 * pan_tess_poly_test.c 逐个核。 */

/* 编译所需的 *_poly intrinsic 与 poly 留下的系统值。各自从哪里取值：
 * - load_vs_outputs_poly、load_index_size_poly：取 vertex 参数缓冲里的 outputs /
 *   index_size_B（poly_nir_lower_sysvals 把这两条改写为读这两口）；
 * - load_ro_sink_address_poly：PAN_SHADER_OOB_ADDRESS（同 libpan 的 pan_compile.c、
 *   panvk_vX_shader.c）；ro_to_rw_poly 原样返回（lower_ro_to_rw）；
 * - load_provoking_last：常数 0。D3D 恒为首顶点（d3d10umd Rasterizer.cpp 固定
 *   flatshade_first = 1）；
 * - load_rasterization_stream：顶点参数缓冲的保留字（poly_vertex_params::_pad，
 *   绘制接线单按着色器上记的 RasterizedStream 填，见下面的
 *   lower_rasterization_stream_poly）；
 * - load_vertex_param_buffer_poly、load_geometry_param_buffer_poly 与
 *   load_tess_param_buffer_poly：下面 sysval_for_intrinsic 降成 sysval
 *   （PAN_SYSVAL_POLY_*_PARAMS，值取 panfrost_context::poly，绘制接线单填）；
 * - load_stat_query_address_poly：sysval PAN_SYSVAL_POLY_STAT_QUERY；
 * - select_vertex_poly、emit_primitive_poly、load_input_topology_poly：只在 poly
 *   拆出的几何着色器各段里有，外壳与域改写后没有。 */
static bool
lower_rasterization_stream_poly(nir_builder *b, nir_intrinsic_instr *intr,
                                void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_rasterization_stream)
      return false;

   /* 多流的 rast 程序按这个值只留送光栅化的流的顶点
    *（其余把位置置成 NaN）。值在绘制前由 panfrost_gs_plan_upload 填：0..3 =
    * D3D11 的 RasterizedStream，0xFFFFFFFF = D3D11_SO_NO_RASTERIZED_STREAM
    *（与任何流号都不等，全部顶点的位置都被置成 NaN，即"不光栅化"）。
    * 不内联常数：D3D10 只有流 0，单流程序 poly 不发这条指令，多流程序里按流号
    * 内联常数 0 会把 1..3 号流的顶点全置成 NaN。 */
   b->cursor = nir_before_instr(&intr->instr);
   nir_def *vp = nir_load_vertex_param_buffer_poly(b);
   nir_def *value = nir_load_global_constant(
      b, 1, 32, nir_iadd_imm(b, vp, offsetof(struct poly_vertex_params, _pad)),
      .align_mul = 4);
   nir_def_replace(&intr->def, value);
   return true;
}

/* ro_to_rw_poly：poly 把"只读汇点"地址换成可写地址再写（geometry.cl 的 poly_pre_gs 更新
 * 流输出偏移）。panfrost 的只读汇点是 PAN_SHADER_OOB_ADDRESS（第 63 位置 1）：硬件读得 0、
 * 写被丢弃（pan_compiler.h），所以原样返回即可，不需要 Asahi 那样换成 scratch 页。 */
static bool
lower_ro_to_rw(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_ro_to_rw_poly)
      return false;

   nir_def_replace(&intr->def, intr->src[0].ssa);
   return true;
}

void
panfrost_nir_lower_poly_intrinsics(nir_shader *s)
{
   /* 直调、不经 NIR_PASS：五个改写的进度没人看，而 NIR_PASS 的展开总带一个
    * 进度变量——nir.h 的宏在进度分支自带 UNUSED bool _，第一个实参写成 _ 时赋值
    * 就落在它上头——本档 clang 对这个变量照样报 set but not used。NIR_PASS 的
    * 其余展开（跳过、打印、校验）都是调试设施，两个阶段的单测在每层改写后自己调
    * nir_validate_shader。 */
   poly_nir_lower_sysvals(s);
   nir_inline_sysval(s, nir_intrinsic_load_ro_sink_address_poly,
                     PAN_SHADER_OOB_ADDRESS);
   nir_inline_sysval(s, nir_intrinsic_load_provoking_last, 0);
   nir_shader_intrinsics_pass(s, lower_rasterization_stream_poly,
                              nir_metadata_control_flow, NULL);
   nir_shader_intrinsics_pass(s, lower_ro_to_rw,
                              nir_metadata_control_flow, NULL);
}

/* 一次降低处理哪些指令。
 *  - ALL：全部系统值，并把普通 UBO 的编号后移一格给系统值 UBO 让位；
 *  - KEEP_VIEWPORT：同 ALL，只留下视口变换的 load_viewport_scale/offset 不降，
 *    交给编译器按视口号取数组（pan_nir_lower_viewport_index）；
 *  - LATE：在前一次降低的系统值表上补降剩下的系统值指令，表里已有的项保留，
 *    UBO 编号已经后移过，不再移。 */
enum lower_phase {
   LOWER_ALL,
   LOWER_KEEP_VIEWPORT,
   LOWER_LATE,
};

struct ctx {
   unsigned arch;
   enum lower_phase phase;
   struct panfrost_sysvals *sysvals;
   struct hash_table_u64 *sysval_to_id;
};

static unsigned
lookup_sysval(struct hash_table_u64 *sysval_to_id,
              struct panfrost_sysvals *sysvals, int sysval)
{
   /* Try to lookup */
   void *cached = _mesa_hash_table_u64_search(sysval_to_id, sysval);

   if (cached) {
      unsigned id = ((uintptr_t)cached) - 1;
      assert(id < MAX_SYSVAL_COUNT);
      assert(sysvals->sysvals[id] == sysval);
      return id;
   }

   /* Else assign */
   unsigned id = sysvals->sysval_count++;
   assert(id < MAX_SYSVAL_COUNT);
   _mesa_hash_table_u64_insert(sysval_to_id, sysval,
                               (void *)((uintptr_t)id + 1));
   sysvals->sysvals[id] = sysval;
   return id;
}

static unsigned
sysval_for_intrinsic(unsigned arch, nir_intrinsic_instr *intr, unsigned *offset)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_load_ssbo_address:
      if (arch >= 9)
         return ~0;

      assert(nir_src_as_uint(intr->src[1]) == 0);
      return PAN_SYSVAL(SSBO, nir_src_as_uint(intr->src[0]));
   case nir_intrinsic_get_ssbo_size:
      *offset = 8;
      return PAN_SYSVAL(SSBO, nir_src_as_uint(intr->src[0]));

   case nir_intrinsic_load_sampler_lod_parameters:
      /* This is only used for a workaround on Mali-T720, where we don't
       * support dynamic samplers.
       */
      return PAN_SYSVAL(SAMPLER, nir_src_as_uint(intr->src[0]));

   case nir_intrinsic_load_xfb_address:
      return PAN_SYSVAL(XFB, nir_intrinsic_base(intr));

   case nir_intrinsic_load_work_dim:
      return PAN_SYSVAL_WORK_DIM;

   case nir_intrinsic_load_sample_positions_pan:
      return PAN_SYSVAL_SAMPLE_POSITIONS;

   case nir_intrinsic_load_num_vertices:
      return PAN_SYSVAL_NUM_VERTICES;

   case nir_intrinsic_load_raw_vertex_offset_pan:
      return PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS;
   case nir_intrinsic_load_base_vertex:
      *offset = 4;
      return PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS;
   case nir_intrinsic_load_base_instance:
      *offset = 8;
      return PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS;
   case nir_intrinsic_load_first_vertex:
      *offset = 12;
      return PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS;

   case nir_intrinsic_load_draw_id:
      if (arch >= 10)
         return ~0;

      return PAN_SYSVAL_DRAWID;

   case nir_intrinsic_load_multisampled_pan:
      return PAN_SYSVAL_MULTISAMPLED;

   case nir_intrinsic_load_viewport_scale:
      return PAN_SYSVAL_VIEWPORT_SCALE;

   case nir_intrinsic_load_viewport_offset:
      return PAN_SYSVAL_VIEWPORT_OFFSET;

   case nir_intrinsic_load_num_workgroups:
      return PAN_SYSVAL_NUM_WORK_GROUPS;

   case nir_intrinsic_load_workgroup_size:
      return PAN_SYSVAL_LOCAL_GROUP_SIZE;

   case nir_intrinsic_load_printf_buffer_address:
      return PAN_SYSVAL_PRINTF_BUFFER;

   /* 几何着色器程序（pan_gs.c） */
   case nir_intrinsic_load_vertex_param_buffer_poly:
      return PAN_SYSVAL_POLY_VERTEX_PARAMS;
   case nir_intrinsic_load_geometry_param_buffer_poly:
      return PAN_SYSVAL_POLY_GEOMETRY_PARAMS;
   /* 外壳与域读的 tess 参数缓冲，与上面两个同一取法。
    * 值由细分派发链在派发读它的各段之前填 ctx->poly.tess_params；在那之前
    * 补丁拓扑的绘制在 panfrost_draw_vbo 入口早退，这个 sysval 不会被上传 */
   case nir_intrinsic_load_tess_param_buffer_poly:
      return PAN_SYSVAL_POLY_TESS_PARAMS;
   /* pre-GS 读改写的四个管线统计计数器（geometry.cl 的 poly_pre_gs）。id 取
    * PIPE_STAT_QUERY_* 枚举值，驱动据此让每个计数器指向各自的字（pan_cmdstream.c
    * 的 panfrost_upload_sysvals） */
   case nir_intrinsic_load_stat_query_address_poly:
      return PAN_SYSVAL(POLY_STAT_QUERY, nir_intrinsic_base(intr));

   case nir_intrinsic_load_blend_const_color_rgba:
      return PAN_SYSVAL_BLEND_CONSTANTS;

   case nir_intrinsic_load_rt_conversion_pan: {
      unsigned size = nir_alu_type_get_type_size(nir_intrinsic_src_type(intr));
      unsigned rt = nir_intrinsic_base(intr);

      return PAN_SYSVAL(RT_CONVERSION, rt | (size << 4));
   }

   case nir_intrinsic_image_size: {
      uint32_t uindex = nir_src_as_uint(intr->src[0]);
      bool is_array = nir_intrinsic_image_array(intr);
      unsigned dim = nir_intrinsic_dest_components(intr) - is_array;

      return PAN_SYSVAL(IMAGE_SIZE, PAN_TXS_SYSVAL_ID(uindex, dim, is_array));
   }

   default:
      return ~0;
   }
}

static bool
uses_sysvals(unsigned arch, nir_shader *shader)
{
   /* Fragment shaders always use the blend constant sysval */
   if (shader->info.stage == MESA_SHADER_FRAGMENT)
      return true;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               unsigned offset;
               if (sysval_for_intrinsic(arch, intr, &offset) != ~0)
                  return true;
            } else if (instr->type == nir_instr_type_tex) {
               nir_tex_instr *tex = nir_instr_as_tex(instr);
               if (tex->op == nir_texop_txs ||
                   tex->op == nir_texop_query_levels ||
                   tex->op == nir_texop_texture_samples)
                  return true;
            }
         }
      }
   }
   return false;
}

/* Move all UBO indexes after PAN_UBO_SYSVALS up by one to make space for the
 * sysval UBO */
static bool
remap_load_ubo(nir_builder *b, nir_intrinsic_instr *intr)
{
   nir_src *old_idx = &intr->src[0];

   if (nir_src_is_const(*old_idx)) {
      if (nir_src_as_uint(*old_idx) < PAN_UBO_SYSVALS)
         return false;
   } else {
      /* Assume that all dynamic indices are into normal UBOs, not the default
       * UBO0, and so should be adjusted */
      assert(b->shader->info.first_ubo_is_default_ubo);
   }

   nir_src_rewrite(old_idx, nir_iadd_imm(b, old_idx->ssa, 1));
   return true;
}

/* 带动态下标的尺寸与采样数查询读逐槽表（PAN_SYSVAL_TEXTURE_SIZE_TABLE 与
 * PAN_SYSVAL_TEXTURE_SAMPLES_TABLE，表的格式与上传见 pan_context.h 与
 * pan_cmdstream.c）。sysval 那一格是 (表地址低 32 位, 高 32 位, 条数, 0)。
 * 运行时槽号 = 基址槽 + 动态偏移（nir_tex_src_texture_offset 的语义）。槽号不
 * 小于条数时结果为 0：D3D 对没有绑定资源的 resinfo 返回 0。读之前先把槽号夹到
 * 条数之内（条数至少 1），越界的槽号不会读到表外；不加控制流，读出的值按越界
 * 与否二选一。条数为 0 只在表分配失败时出现，此时地址是 PAN_SHADER_OOB_ADDRESS，
 * 读得 0。
 *
 * 没有参考实现：panvk 与 asahi 从显存里的纹理描述符读尺寸，gallium 的
 * panfrost 不把描述符表的地址交给着色器，所以由驱动另建一张只含查询结果的表；
 * 表的取值与常量下标的那一格同一函数算出。 */
static nir_def *
lower_texture_table_query(nir_builder *b, unsigned vec4_index,
                          unsigned base_index, nir_def *dyn_offset,
                          unsigned entry_size, unsigned component_offset,
                          unsigned num_components, unsigned bit_size)
{
   nir_def *slot = nir_load_ubo(
      b, 4, 32, nir_imm_int(b, PAN_UBO_SYSVALS), nir_imm_int(b, vec4_index * 16),
      .align_mul = 16, .align_offset = 0, .range_base = 0, .range = 16);
   nir_def *table = nir_pack_64_2x32(b, nir_channels(b, slot, 0x3));
   nir_def *count = nir_channel(b, slot, 2);
   nir_def *index = nir_iadd_imm(b, dyn_offset, base_index);
   nir_def *in_range = nir_ult(b, index, count);
   nir_def *clamped =
      nir_umin(b, index, nir_iadd_imm(b, nir_umax(b, count, nir_imm_int(b, 1)), -1));
   nir_def *addr = nir_iadd(
      b, table,
      nir_u2u64(b, nir_iadd_imm(b, nir_imul_imm(b, clamped, entry_size),
                                component_offset)));
   nir_def *val = nir_load_global_constant(b, num_components, bit_size, addr,
                                           .align_mul = 4, .align_offset = 0);

   return nir_bcsel(b, in_range, val, nir_imm_zero(b, num_components, bit_size));
}

static bool
lower(nir_builder *b, nir_instr *instr, void *data)
{
   struct ctx *ctx = data;
   nir_def *old = NULL;
   unsigned sysval = ~0, offset = 0;
   int table_offset = -1;
   b->cursor = nir_before_instr(instr);

   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

      if (intr->intrinsic == nir_intrinsic_load_ubo) {
         return ctx->phase != LOWER_LATE && remap_load_ubo(b, intr);
      }

      if (ctx->phase == LOWER_KEEP_VIEWPORT &&
          (intr->intrinsic == nir_intrinsic_load_viewport_scale ||
           intr->intrinsic == nir_intrinsic_load_viewport_offset))
         return false;

      old = &intr->def;
      sysval = sysval_for_intrinsic(ctx->arch, intr, &offset);

      if (sysval == ~0)
         return false;
   } else if (instr->type == nir_instr_type_tex) {
      nir_tex_instr *tex = nir_instr_as_tex(instr);
      old = &tex->def;

      table_offset = nir_tex_instr_src_index(tex, nir_tex_src_texture_offset);

      if (tex->op == nir_texop_texture_samples) {
         /* 后端没有采样数查询（bifrost 编译器遇到未降低的采样数查询时报错），
          * 从 sysval 读视图的采样数。带动态下标时读逐槽的采样数表（见下面 lower_texture_table_query）。 */
         sysval = table_offset >= 0
                     ? PAN_SYSVAL(TEXTURE_SAMPLES_TABLE, 0)
                     : PAN_SYSVAL(TEXTURE_SAMPLES, tex->texture_index);
      } else {
         if (tex->op != nir_texop_txs && tex->op != nir_texop_query_levels)
            return false;

         /* query_levels（d3d10 resinfo 的 .w，经 TGSI SVIEWINFO）与同一视图的 txs
          * 共用一个 vec4，读其中的 .w；尺寸最多用三个分量（二维加层数），不占用 .w。
          */
         unsigned dim;
         if (tex->op == nir_texop_query_levels) {
            dim = tex->sampler_dim == GLSL_SAMPLER_DIM_CUBE
                     ? 2 : glsl_get_sampler_dim_coordinate_components(tex->sampler_dim);
            offset = 12;
         } else {
            dim = nir_tex_instr_dest_size(tex) - (tex->is_array ? 1 : 0);
         }

         /* 带动态下标（nir_tex_src_texture_offset）时一格 sysval 装不下全部
          * 可能的槽，读逐槽的尺寸表；表的 id 只带维度与是否数组。 */
         sysval = table_offset >= 0
                     ? PAN_SYSVAL(TEXTURE_SIZE_TABLE,
                                  PAN_TXS_SYSVAL_ID(0, dim, tex->is_array))
                     : PAN_SYSVAL(TEXTURE_SIZE,
                                  PAN_TXS_SYSVAL_ID(tex->texture_index, dim,
                                                    tex->is_array));
      }
   } else {
      return false;
   }

   /* 补降时表可能已满：这条读按 0 落，写一行原因（同一进程限次） */
   if (ctx->phase == LOWER_LATE &&
       !_mesa_hash_table_u64_search(ctx->sysval_to_id, sysval) &&
       ctx->sysvals->sysval_count >= MAX_SYSVAL_COUNT) {
      static unsigned log_cnt;
      const unsigned n = ++log_cnt;

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("panfrost: sysval table full (%u of %u) when adding sysval "
                   "type %u id %u; the value reads as 0 (#%u)",
                   ctx->sysvals->sysval_count, MAX_SYSVAL_COUNT,
                   PAN_SYSVAL_TYPE(sysval), PAN_SYSVAL_ID(sysval), n);
      b->cursor = nir_after_instr(instr);
      nir_def_rewrite_uses(old, nir_imm_zero(b, old->num_components,
                                             old->bit_size));
      return true;
   }

   unsigned vec4_index = lookup_sysval(ctx->sysval_to_id, ctx->sysvals, sysval);
   unsigned ubo_offset = (vec4_index * 16) + offset;

   b->cursor = nir_after_instr(instr);
   if (table_offset >= 0) {
      nir_tex_instr *tex = nir_instr_as_tex(instr);
      nir_def *val = lower_texture_table_query(
         b, vec4_index, tex->texture_index, tex->src[table_offset].src.ssa,
         PAN_SYSVAL_TYPE(sysval) == PAN_SYSVAL_TEXTURE_SIZE_TABLE
            ? PAN_TEXTURE_SIZE_TABLE_ENTRY_SIZE
            : PAN_TEXTURE_SAMPLES_TABLE_ENTRY_SIZE,
         offset, old->num_components, old->bit_size);
      nir_def_rewrite_uses(old, val);
      return true;
   }

   nir_def *val = nir_load_ubo(
      b, old->num_components, old->bit_size, nir_imm_int(b, PAN_UBO_SYSVALS),
      nir_imm_int(b, ubo_offset), .align_mul = old->bit_size / 8,
      .align_offset = 0, .range_base = offset, .range = old->bit_size / 8);
   nir_def_rewrite_uses(old, val);
   return true;
}

static bool
lower_sysvals(nir_shader *shader, unsigned arch,
              struct panfrost_sysvals *sysvals, enum lower_phase phase)
{
   bool progress = false;

   if (phase == LOWER_LATE) {
      struct ctx late = {
         .arch = arch,
         .phase = phase,
         .sysvals = sysvals,
         .sysval_to_id = _mesa_hash_table_u64_create(NULL),
      };

      for (unsigned i = 0; i < sysvals->sysval_count; i++) {
         _mesa_hash_table_u64_insert(late.sysval_to_id, sysvals->sysvals[i],
                                     (void *)((uintptr_t)i + 1));
      }

      progress = nir_shader_instructions_pass(shader, lower,
                                              nir_metadata_control_flow, &late);
      _mesa_hash_table_u64_destroy(late.sysval_to_id);
      return progress;
   }

   /* The lowerings for SSBOs, etc require constants, so fold now */
   do {
      progress = false;

      NIR_PASS(progress, shader, nir_opt_copy_prop);
      NIR_PASS(progress, shader, nir_opt_constant_folding);
      NIR_PASS(progress, shader, nir_opt_dce);
   } while (progress);

   if (!uses_sysvals(arch, shader))
      return progress;

   struct ctx ctx = {
      .arch = arch,
      .phase = phase,
      .sysvals = sysvals,
      .sysval_to_id = _mesa_hash_table_u64_create(NULL),
   };

   memset(sysvals, 0, sizeof(*sysvals));

   /* If we don't have any UBOs, we need to insert an empty UBO0 to put the
    * sysval at UBO1 */
   shader->info.num_ubos = MAX2(PAN_UBO_SYSVALS, shader->info.num_ubos) + 1;

   /* Reserve the first slot for blend constants, so that they can be accessed
    * from a fixed offset in the blend shader */
   if (shader->info.stage == MESA_SHADER_FRAGMENT)
      lookup_sysval(ctx.sysval_to_id, ctx.sysvals, PAN_SYSVAL_BLEND_CONSTANTS);

   nir_shader_instructions_pass(
      shader, lower, nir_metadata_control_flow, &ctx);

   _mesa_hash_table_u64_destroy(ctx.sysval_to_id);
   return true;
}

bool
panfrost_nir_lower_sysvals(nir_shader *shader, unsigned arch,
                           struct panfrost_sysvals *sysvals)
{
   return lower_sysvals(shader, arch, sysvals, LOWER_ALL);
}

bool
panfrost_nir_lower_sysvals_keep_viewport(nir_shader *shader, unsigned arch,
                                         struct panfrost_sysvals *sysvals)
{
   return lower_sysvals(shader, arch, sysvals, LOWER_KEEP_VIEWPORT);
}

bool
panfrost_nir_lower_sysvals_late(nir_shader *shader, unsigned arch,
                                struct panfrost_sysvals *sysvals)
{
   return lower_sysvals(shader, arch, sysvals, LOWER_LATE);
}

unsigned
panfrost_sysval_slot(struct panfrost_sysvals *sysvals, unsigned sysval)
{
   for (unsigned i = 0; i < sysvals->sysval_count; i++) {
      if (sysvals->sysvals[i] == sysval)
         return i;
   }

   if (sysvals->sysval_count >= MAX_SYSVAL_COUNT)
      return UINT_MAX;

   sysvals->sysvals[sysvals->sysval_count] = sysval;
   return sysvals->sysval_count++;
}
