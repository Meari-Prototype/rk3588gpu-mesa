/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ShaderTestHarness.c -- 着色器翻译链单测的公共基座：假 pipe_screen 与整链。
 *
 * 假屏、整链函数和结果结构从 ShaderTGSI_test.c 抽出，两个单测程序共用。
 * 用例、判据和 RESULT 行格式留在各自的 *_test.c 里。
 * 文档：D11-SM5-CORP
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ShaderDump.h"
#include "ShaderParse.h"
#include "ShaderTestHarness.h"

#include "nir_builder.h"
#include "poly/nir/poly_nir.h"
#include "tgsi/tgsi_dump.h"

/* vary 缓冲的固定槽掩码、LD_VAR_BUF 的取舍与片段着色器读层号的改写：与驱动的
 * panfrost_shader_compile 用同一份（pan_tess.h） */
#include "gallium/drivers/panfrost/pan_tess.h"

/* ---- 假屏 ---- */

struct pipe_screen g_screen;

bool g_print_tgsi;
bool g_print_nir;
unsigned g_failures;
bool g_vs_sw;
bool g_dual_src;
unsigned g_fs_clip_plane_enable;
uint32_t g_vs_mirror_strip;
const D3D10DDIARG_STAGE_IO_SIGNATURES *g_ps_signatures;

void
init_screen(void)
{
   struct pipe_caps *caps = (struct pipe_caps *)&g_screen.caps;

   caps->fs_face_is_integer_sysval = true;
   caps->fs_position_is_sysval = true;
   caps->fs_point_is_sysval = true;
   /* panfrost v6 及以后只原生给整数像素中心（pan_screen.c 的
    * fs_coord_pixel_center_*）；tgsi_to_nir 据此给 D3D 的半像素中心补 0.5 */
   caps->fs_coord_pixel_center_integer = true;
   caps->fs_coord_pixel_center_half_integer = false;
   /* tgsi_to_nir 读的几项着色器能力取 panfrost 对 v10 报的值（pan_screen.c 的
    * panfrost_init_shader_caps）：顶点输入上限 32，采样视图与采样器按 gallium 的
    * 上限。不填时为 0，tgsi_to_nir 会把任何顶点输入与相对下标的资源都当越界。 */
   for (unsigned i = 0; i <= MESA_SHADER_COMPUTE; i++) {
      struct pipe_shader_caps *sc =
         (struct pipe_shader_caps *)&g_screen.shader_caps[i];

      sc->integers = true;
      sc->max_inputs = 32;
      sc->max_sampler_views = PIPE_MAX_SHADER_SAMPLER_VIEWS;
      sc->max_texture_samplers = PIPE_MAX_SAMPLERS;
      g_screen.nir_options[i] = pan_get_nir_shader_compiler_options(10);
   }
}
/* ---- 检查 ---- */

#define MAX_TEST_ARRAYS 1024

static void
check_tgsi_reg(const struct tgsi_ind_register *ind, unsigned file, unsigned index,
               const unsigned *first, const unsigned *last, unsigned narrays,
               struct tgsi_stats *st, bool write)
{
   if (file == TGSI_FILE_IMMEDIATE) {
      st->imm_ind_reads++;
      return;
   }
   if (file != TGSI_FILE_TEMPORARY)
      return;
   if (write)
      st->temp_ind_writes++;
   else
      st->temp_ind_reads++;
   if (!ind->ArrayID || ind->ArrayID > narrays ||
       index < first[ind->ArrayID - 1] || index > last[ind->ArrayID - 1])
      st->bad_temp_ind++;
}

void
scan_tgsi(const struct tgsi_token *tokens, struct tgsi_stats *st)
{
   static unsigned first[MAX_TEST_ARRAYS], last[MAX_TEST_ARRAYS];
   struct tgsi_parse_context ctx;
   unsigned narrays = 0;

   memset(st, 0, sizeof *st);
   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *d = &ctx.FullToken.FullDeclaration;
         if (d->Declaration.File == TGSI_FILE_TEMPORARY && d->Declaration.Array &&
             d->Array.ArrayID && d->Array.ArrayID <= MAX_TEST_ARRAYS) {
            first[d->Array.ArrayID - 1] = d->Range.First;
            last[d->Array.ArrayID - 1] = d->Range.Last;
            narrays = MAX2(narrays, d->Array.ArrayID);
            st->arrays++;
         }
      } else if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
         const struct tgsi_full_instruction *in = &ctx.FullToken.FullInstruction;
         for (unsigned i = 0; i < in->Instruction.NumDstRegs; i++) {
            if (in->Dst[i].Register.Indirect)
               check_tgsi_reg(&in->Dst[i].Indirect, in->Dst[i].Register.File,
                              in->Dst[i].Register.Index, first, last, narrays, st, true);
         }
         for (unsigned i = 0; i < in->Instruction.NumSrcRegs; i++) {
            if (in->Src[i].Register.Indirect)
               check_tgsi_reg(&in->Src[i].Indirect, in->Src[i].Register.File,
                              in->Src[i].Register.Index, first, last, narrays, st, false);
         }
      }
   }
   tgsi_parse_free(&ctx);
}
static bool
deref_is_indirect(nir_deref_instr *d)
{
   for (; d && d->deref_type != nir_deref_type_var; d = nir_deref_instr_parent(d)) {
      if (d->deref_type == nir_deref_type_array && !nir_src_is_const(d->arr.index))
         return true;
   }
   return false;
}

void
scan_nir(nir_shader *nir, struct nir_stats *st)
{
   memset(st, 0, sizeof *st);
   st->clip_distance_count = nir->info.clip_distance_array_size;
   st->cull_distance_count = nir->info.cull_distance_array_size;
   nir_foreach_shader_in_variable(var, nir) {
      if (var->data.location == VARYING_SLOT_CLIP_DIST0)
         st->clip_input_mask |= BITFIELD_BIT(0);
      else if (var->data.location == VARYING_SLOT_CLIP_DIST1)
         st->clip_input_mask |= BITFIELD_BIT(1);
      else if (var->data.location >= VARYING_SLOT_VAR0 &&
               var->data.location < VARYING_SLOT_VAR0 + 32)
         st->generic_input_mask |= BITFIELD_BIT(var->data.location -
                                                VARYING_SLOT_VAR0);
   }
   nir_foreach_shader_out_variable(var, nir) {
      if (var->data.location == VARYING_SLOT_CLIP_DIST0)
         st->clip_output_mask |= BITFIELD_BIT(0);
      else if (var->data.location == VARYING_SLOT_CLIP_DIST1)
         st->clip_output_mask |= BITFIELD_BIT(1);
   }
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         unsigned loop_depth = 0;
         for (nir_cf_node *n = &block->cf_node; n; n = n->parent) {
            if (n->type == nir_cf_node_loop)
               loop_depth++;
         }
         st->max_loop_depth = MAX2(st->max_loop_depth, loop_depth);
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_jump &&
                nir_instr_as_jump(instr)->type == nir_jump_continue) {
               /* switch 会包一层只运行一次的合成循环；
                * 正确的 nir_jump_continue 应该落在原 TGSI 循环里（祖先
                * nir_loop 层数 = 1），而不是合成的 switch 循环里（层数 =
                * 2，因为它还套在 TGSI 循环里）。本用例选择子动态，continue
                * 会被常量折叠折没（cont_jumps == 0；opt_if_loop_last_continue
                * 反转分支），此时看整函数的 max_loop_depth：正确实现实测
                * 1（TGSI 循环还在），把 CONT 直接打给合成循环的实现实测 0
                * （结果里一个 nir_loop 都不剩），== 1 足以区分。
                */
               st->cont_min_loop_depth =
                  st->cont_jumps == 0 ? loop_depth
                                      : MIN2(st->cont_min_loop_depth, loop_depth);
               st->cont_jumps++;
            }
            if (instr->type == nir_instr_type_tex) {
               nir_tex_instr *tex = nir_instr_as_tex(instr);
               switch (tex->op) {
               case nir_texop_tg4:
                  st->tex_tg4++;
                  if (nir_tex_instr_src_index(tex, nir_tex_src_offset) >= 0)
                     st->tex_tg4_offset++;
                  break;
               case nir_texop_lod: st->tex_lod++; break;
               case nir_texop_txf_ms: st->tex_txf_ms++; break;
               case nir_texop_texture_samples: st->tex_samples++; break;
               default: break;
               }
               if (tex->sampler_dim == GLSL_SAMPLER_DIM_CUBE && tex->is_array)
                  st->tex_cube_array++;
               continue;
            }
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_load_sample_id)
               st->sample_id++;
            if (intr->intrinsic == nir_intrinsic_load_primitive_id)
               st->prim_id++;
            /* 计算阶段的系统值。另两个线程编号由这两个算出来。 */
            if (intr->intrinsic == nir_intrinsic_load_local_invocation_id)
               st->local_invocation_id++;
            if (intr->intrinsic == nir_intrinsic_load_workgroup_id)
               st->workgroup_id++;
            /* 组内共享内存的读写与原子。 */
            if (intr->intrinsic == nir_intrinsic_load_shared)
               st->load_shared++;
            if (intr->intrinsic == nir_intrinsic_store_shared)
               st->store_shared++;
            if (intr->intrinsic == nir_intrinsic_shared_atomic)
               st->shared_atomic++;
            if (intr->intrinsic == nir_intrinsic_shared_atomic_swap)
               st->shared_atomic_swap++;
            /* 屏障的作用范围与内存范围。 */
            if (intr->intrinsic == nir_intrinsic_barrier) {
               mesa_scope exec = nir_intrinsic_execution_scope(intr);
               mesa_scope mem = nir_intrinsic_memory_scope(intr);
               nir_variable_mode modes = nir_intrinsic_memory_modes(intr);

               st->barriers++;
               if (exec == SCOPE_WORKGROUP)
                  st->barrier_exec++;
               if (modes & nir_var_mem_shared)
                  st->barrier_shared++;
               if (modes & nir_var_mem_global)
                  st->barrier_global++;
               if (mem > st->barrier_mem_scope)
                  st->barrier_mem_scope = mem;
            }
            /* tgsi_to_nir 发 load_ubo(dim - 1)，收尾的 lower_uniforms_to_ubo
             * 再 +1（first_ubo_is_default_ubo），即 gallium 的常量缓冲槽号 */
            if (intr->intrinsic == nir_intrinsic_load_ubo && nir_src_is_const(intr->src[0]) &&
                nir_src_as_uint(intr->src[0]) == D3D10UMD_RASTER_CB_SLOT)
               st->raster_cb++;
            if (intr->intrinsic != nir_intrinsic_load_deref &&
                intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_deref_instr *d = nir_src_as_deref(intr->src[0]);
            nir_variable *var = nir_deref_instr_get_variable(d);
            if (var && var->data.mode == nir_var_shader_out &&
                intr->intrinsic == nir_intrinsic_store_deref) {
               st->out_stores++;
               if (block->cf_node.parent != &impl->cf_node)
                  st->out_stores_in_cf++;
            }
            if (var && var->data.mode == nir_var_shader_in &&
                intr->intrinsic == nir_intrinsic_load_deref) {
               st->in_loads++;
               if (var->data.location == VARYING_SLOT_PRIMITIVE_ID)
                  st->in_primid_loads++;
            }
            if (!var || !(var->data.mode & (nir_var_function_temp | nir_var_shader_temp)))
               continue;
            if (!deref_is_indirect(d))
               continue;
            if (intr->intrinsic == nir_intrinsic_load_deref)
               st->ind_loads++;
            else
               st->ind_stores++;
         }
      }
   }
   if (nir->info.stage == MESA_SHADER_FRAGMENT) {
      nir_foreach_shader_in_variable(var, nir) {
         st->in_centroid += var->data.centroid;
         st->in_sample += var->data.sample;
      }
      nir_foreach_shader_out_variable(var, nir) {
         if (var->data.location == FRAG_RESULT_SAMPLE_MASK)
            st->out_sample_mask++;
      }
      st->sample_shading = nir->info.fs.uses_sample_shading;
   }
   if (mesa_shader_stage_is_compute(nir->info.stage)) {
      for (unsigned i = 0; i < 3; i++)
         st->workgroup_size[i] = nir->info.workgroup_size[i];
      st->workgroup_size_variable = nir->info.workgroup_size_variable;
      st->shared_size = nir->info.shared_size;
   }
}

/* tgsi_to_nir 之后、panfrost 处理之前：输出变量上的 store_deref 的值（常量折叠后） */
bool
nir_output_value(nir_shader *nir, int location, unsigned out[4])
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_variable *var = nir_intrinsic_get_var(intr, 0);
            if (!var || var->data.mode != nir_var_shader_out || var->data.location != location)
               continue;
            if (!nir_src_is_const(intr->src[1]) || intr->src[1].ssa->num_components < 4)
               return false;
            for (unsigned c = 0; c < 4; c++)
               out[c] = (unsigned)nir_src_comp_as_uint(intr->src[1], c);
            return true;
         }
      }
   }
   return false;
}

/* 输出变量上的 store_deref 的值若直接是某个输入变量的整体 load，
 * 返回该输入的 driver_location（输入下标折成常量后的样子），否则 -1 */
int
nir_output_input(nir_shader *nir, int location)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_variable *var = nir_intrinsic_get_var(intr, 0);
            if (!var || var->data.mode != nir_var_shader_out || var->data.location != location)
               continue;
            nir_instr *src = nir_def_instr(intr->src[1].ssa);
            if (src->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(src)->intrinsic != nir_intrinsic_load_deref)
               return -1;
            nir_variable *in = nir_intrinsic_get_var(nir_instr_as_intrinsic(src), 0);
            return (in && in->data.mode == nir_var_shader_in) ? (int)in->data.driver_location : -1;
         }
      }
   }
   return -1;
}
/* ---- panfrost：pan_shader.c 的 panfrost_create_shader_state + panfrost_shader_compile ---- */

int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}
/* 数 VS 的 load_input 按 dest_type（f32 = 后端发 LD_ATTR.f32，整数顶点
 * 格式会被转成浮点；u32 = LD_ATTR.auto，位型原样） */
static void
count_vs_input_types(nir_shader *s, struct pan_result *r)
{
   if (s->info.stage != MESA_SHADER_VERTEX)
      return;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output) {
               nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
               if (sem.location >= PAN_CULL_INSIDE_SLOT0 &&
                   sem.location < PAN_CULL_INSIDE_SLOT0 + PAN_CULL_INSIDE_SLOTS) {
                  unsigned slot = sem.location - PAN_CULL_INSIDE_SLOT0;
                  r->cull_inside_stores++;
                  r->cull_inside_mask[slot] |= nir_intrinsic_write_mask(intr);
               }
            }
            if (intr->intrinsic == nir_intrinsic_load_attribute_pan) {
               r->vs_attr_pan++;
               if (pan_res_handle_get_table(nir_intrinsic_base(intr)) != PAN_TABLE_ATTRIBUTE)
                  r->vs_attr_pan_bad_table++;
            }
            if (intr->intrinsic != nir_intrinsic_load_input)
               continue;
            if (nir_intrinsic_dest_type(intr) == nir_type_float32)
               r->vs_in_f32++;
            else if (nir_intrinsic_dest_type(intr) == nir_type_uint32)
               r->vs_in_u32++;
         }
      }
   }
}

/* 数 FS 的 store_output：落在 DATA1 的、带 dual_source_blend_index = 1 的 */
static void
count_fs_color_stores(nir_shader *s, struct pan_result *r)
{
   if (s->info.stage != MESA_SHADER_FRAGMENT)
      return;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;
            nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
            if (sem.location == FRAG_RESULT_DATA1)
               r->data1_stores++;
            if (sem.dual_source_blend_index == 1)
               r->dual_src_stores++;
         }
      }
   }
}
bool compile_panfrost_variant_ex(const nir_shader *nir, struct pan_result *r,
                                 bool sw_before_gs);

bool
compile_panfrost_variant(const nir_shader *nir, struct pan_result *r)
{
   return compile_panfrost_variant_ex(nir, r, false);
}

/* sw / sw_ok：非 NULL 时（VS）另编软件变体，同驱动 create_vs_state 的顺序：
 * I/O lowering 之后、postprocess 之前克隆（panfrost_gs_vs_sw_nir），各自 postprocess */
bool
compile_panfrost(nir_shader *nir, struct pan_result *r, struct pan_result *sw, bool *sw_ok)
{
   /* panfrost_create_shader_state（pan_shader.c，PLS 段不适用）。
    * NIR pass 直接调用、末尾统一 nir_validate_shader：NIR_PASS 宏里的
    * "UNUSED bool _" 在 clang-cl 上出 -Wunused 告警（nir.h）。 */
   if (nir->info.stage == MESA_SHADER_FRAGMENT &&
       nir->info.outputs_written & BITFIELD_BIT(FRAG_RESULT_COLOR))
      nir_lower_fragcolor(nir, nir->info.fs.color_is_dual_source ? 1 : 8);
   pan_preprocess_nir(nir, TEST_GPU_ID);
   pan_nir_lower_texture_early(nir, TEST_GPU_ID);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out,
                glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);
   nir_shader *sw_nir = (sw && nir->info.stage == MESA_SHADER_VERTEX)
                           ? panfrost_gs_vs_sw_nir(nir, NULL) : NULL;
   pan_postprocess_nir(nir, TEST_GPU_ID);
   /* pan_shader.c 在 postprocess 之后对 TGSI 来的着色器调这一步（v10 ≥ 6） */
   panfrost_nir_retype_tgsi_vs_inputs(nir);

   if (sw_nir) {
      /* pan_gs.c panfrost_gs_compile_vs_sw：postprocess、retype，按 key.vs.sw_before_gs 编 */
      pan_postprocess_nir(sw_nir, TEST_GPU_ID);
      panfrost_nir_retype_tgsi_vs_inputs(sw_nir);
      nir_validate_shader(sw_nir, "S10-11 test: VS software variant");
      *sw_ok = compile_panfrost_variant_ex(sw_nir, sw, true) && sw->sysvals_unknown == 0;
      ralloc_free(sw_nir);
   }

   return compile_panfrost_variant(nir, r);
}
static unsigned
test_pan_instrs(const struct pan_stats *stats)
{
   return stats->isa == PAN_STAT_VALHALL ? stats->valhall.instrs :
          stats->isa == PAN_STAT_BIFROST ? stats->bifrost.instrs : 0;
}

/* panfrost_shader_compile（pan_shader.c，缺省 key；g_dual_src = key.fs.dual_src_blend）。
 * XFB 程序（流输出用例）也走这一段。
 * 计算程序先运行 preprocess / postprocess（pan_shader.c 对计算阶段的做法）；
 * sw_before_gs = VS 软件变体（key.vs.sw_before_gs：不用 IDVS）。 */
bool
compile_panfrost_variant_ex(const nir_shader *nir, struct pan_result *r, bool sw_before_gs)
{
   memset(r, 0, sizeof *r);

   nir_shader *s = nir_shader_clone(NULL, nir);
   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
   };
   if (mesa_shader_stage_is_compute(s->info.stage)) {
      pan_preprocess_nir(s, TEST_GPU_ID);
      pan_nir_lower_texture_early(s, TEST_GPU_ID);
      pan_postprocess_nir(s, TEST_GPU_ID);
   }
   if (s->info.stage == MESA_SHADER_FRAGMENT) {
      /* 读层号改读帧缓冲描述符的层号，先于固定槽掩码（驱动在 v9 起做，这里是 v10） */
      panfrost_nir_lower_fs_layer_input(s);
      inputs.fixed_varying_mask = pan_get_fixed_varying_mask(s->info.inputs_read);
      /* pan_shader.c 在 FS 段对 dual_src_blend 变体调这一步；key 为假时不调 */
      if (g_dual_src)
         panfrost_nir_lower_tgsi_dual_src(s);
      /* 文件重放的定向用例显式打开裁剪面，顺序与驱动的 FS 变体一致。 */
      if (g_fs_clip_plane_enable) {
         nir_opt_dce(s);
         nir_remove_dead_variables(s, nir_var_shader_in, NULL);
         nir_lower_clip_fs(s, g_fs_clip_plane_enable, false, true);
         nir_recompute_io_bases(s, nir_var_shader_in);
         inputs.fixed_varying_mask = pan_get_fixed_varying_mask(s->info.inputs_read);
      }
   } else if (s->info.stage == MESA_SHADER_VERTEX) {
      inputs.no_idvs = s->info.has_transform_feedback_varyings || sw_before_gs;
      /* 与驱动相同：只有光栅化变体按 key.vs.mirror_strip 删另写份，软件变体
       * （sw_before_gs、sw_before_tcs 两种键编的是同一份 NIR）与 XFB 程序全留。 */
      if (!inputs.no_idvs)
         (void)panfrost_nir_strip_register_mirrors(s, g_vs_mirror_strip);
      r->vs_outputs_written = s->info.outputs_written;
      /* 与驱动相同：只有光栅化变体写剔除插值量，并在固定槽掩码之前加入。 */
      if (!inputs.no_idvs)
         panfrost_nir_store_cull_inside(
            s, s->info.clip_distance_array_size,
            pan_cull_inside_count(s->info.clip_distance_array_size,
                                   s->info.cull_distance_array_size));
      /* 层号与图元编号写进位置流、不占 vary 缓冲的槽，与驱动同扣 */
      inputs.fixed_varying_mask = pan_tess_varying_fixed_mask(s->info.outputs_written);
      /* pan_shader.c 对 XFB 程序再运行这三步（预先降好的克隆上什么也不做） */
      if (s->info.has_transform_feedback_varyings) {
         nir_opt_constant_folding(s);
         nir_io_add_intrinsic_xfb_info(s);
         pan_nir_lower_xfb(s);
      }
      nir_inline_sysval(s, nir_intrinsic_load_noperspective_varyings_pan, 0);
   }
   struct panfrost_sysvals sysvals = {0};
   panfrost_nir_lower_sysvals(s, 10, &sysvals);
   /* panfrost_shader_get 编完会对每个 sysval 调 panfrost_analyze_sysvals
    * （pan_shader.c），这里用同一张表核：漏了的类型在开发板上是进程级 abort */
   r->sysvals = sysvals.sysval_count;
   for (unsigned i = 0; i < sysvals.sysval_count; i++) {
      unsigned dirty_3d = 0, dirty_shader = 0;
      if (!panfrost_sysval_dirty_flags(sysvals.sysvals[i], &dirty_3d, &dirty_shader))
         r->sysvals_unknown++;
      if ((sysvals.sysvals[i] & 0xffff) == PAN_SYSVAL_TEXTURE_SAMPLES) {
         r->sysval_tex_samples++;
         if (dirty_shader & PAN_DIRTY_STAGE_TEXTURE)
            r->sysval_tex_samples_dirty++;
      }
   }
   inputs.pushable_ubos = BITFIELD_BIT(0);
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(1); /* PAN_UBO_SYSVALS */
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.valhall.use_ld_var_buf = pan_fs_use_ld_var_buf(s->info.inputs_read);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof info);
   nir_validate_shader(s, "S8-37 test: before pan_shader_compile");
   /* panfrost_shader_compile 的断言（pan_shader.c），这里照核，不让进程 abort */
   if (!s->info.first_ubo_is_default_ubo) {
      fprintf(stderr, "compile_panfrost_variant: first_ubo_is_default_ubo is not set "
                      "(panfrost_shader_compile asserts it)\n");
      ralloc_free(s);
      return false;
   }
   count_vs_input_types(s, r);
   count_fs_color_stores(s, r);
   pan_shader_compile(s, &inputs, &binary, &info);
   r->bytes = binary.size;
   r->tls_size = info.tls_size;
   r->work_regs = info.work_reg_count;
   r->instrs = test_pan_instrs(&info.stats);
   r->wls_size = info.wls_size;
   if (s->info.stage == MESA_SHADER_VERTEX && info.vs.idvs) {
      r->instrs_var = test_pan_instrs(&info.stats_idvs_varying);
      r->regs_var = info.vs.secondary_enable ? info.vs.secondary_work_reg_count : 0;
   }
   if (s->info.stage == MESA_SHADER_FRAGMENT) {
      r->blend_src1_type = info.bifrost.blend_src1_type;
      r->fs_reads_primid = info.fs.reads_primitive_id;
      r->fs_fixed_varyings = info.varyings.fixed_varyings;
      r->fs_ld_var_buf = inputs.valhall.use_ld_var_buf;
   }
   {
      unsigned char digest[SHA1_DIGEST_LENGTH];
      _mesa_sha1_compute(binary.data, binary.size, digest);
      _mesa_sha1_format(r->sha1, digest);
   }
   util_dynarray_fini(&binary);
   ralloc_free(s);
   return r->bytes > 0;
}
/* ---- 几何着色器 ---- */

const int gs_tracked_loc[GS_T_COUNT] = {
   VARYING_SLOT_POS, VARYING_SLOT_VAR1, VARYING_SLOT_VAR2, VARYING_SLOT_LAYER, VARYING_SLOT_VIEWPORT,
   VARYING_SLOT_PRIMITIVE_ID,
};

static struct gs_src
gs_classify(nir_def *v)
{
   struct gs_src s = {-1, -1, -1};
   nir_intrinsic_instr *intr;

   if (v->num_components == 1) {
      nir_scalar sc = nir_scalar_chase_movs(nir_get_scalar(v, 0));
      intr = nir_scalar_as_intrinsic(sc);
      if (intr && intr->intrinsic == nir_intrinsic_load_deref)
         s.comp = sc.comp;
   } else {
      intr = nir_def_as_intrinsic_or_null(v);
   }
   if (!intr)
      return s;
   if (intr->intrinsic == nir_intrinsic_load_primitive_id) {
      s.loc = -2;
      return s;
   }
   if (intr->intrinsic != nir_intrinsic_load_deref)
      return s;
   nir_deref_instr *d = nir_src_as_deref(intr->src[0]);
   nir_variable *var = nir_deref_instr_get_variable(d);
   if (d->deref_type != nir_deref_type_array || !nir_src_is_const(d->arr.index) ||
       !var || var->data.mode != nir_var_shader_in)
      return s;
   s.loc = var->data.location;
   s.vtx = (int)nir_src_as_uint(d->arr.index);
   return s;
}

void
scan_gs(nir_shader *nir, struct gs_result *g)
{
   nir_intrinsic_instr *last[GS_T_COUNT] = {0};

   g->input_primitive = nir->info.gs.input_primitive;
   g->output_primitive = nir->info.gs.output_primitive;
   g->vertices_in = nir->info.gs.vertices_in;
   g->vertices_out = nir->info.gs.vertices_out;
   g->invocations = nir->info.gs.invocations;
   g->active_stream_mask = nir->info.gs.active_stream_mask;
   g->uses_end_primitive = nir->info.gs.uses_end_primitive;
   for (unsigned t = 0; t < GS_T_COUNT; t++) {
      nir_variable *var = nir_find_variable_with_location(nir, nir_var_shader_out, gs_tracked_loc[t]);
      g->out_type[t] = var ? (int)glsl_get_base_type(var->type) : -1;
   }
   /* 程序顺序走一遍（用例都是直线代码或单层循环；只记前 TEST_GS_MAX_EMITS 个 emit） */
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            switch (intr->intrinsic) {
            case nir_intrinsic_emit_vertex:
               /* tgsi_to_nir 接受 0～3 号流（SM5 的多流），
                * 只有超出上限的流号才算形状错误。 */
               if (nir_intrinsic_stream_id(intr) >= 4)
                  g->bad_stream++;
               if (g->emits < TEST_GS_MAX_EMITS) {
                  for (unsigned t = 0; t < GS_T_COUNT; t++) {
                     struct gs_src none = {-3, -1, -1};
                     g->src[g->emits][t] = last[t] ? gs_classify(last[t]->src[1].ssa) : none;
                  }
               }
               g->emits++;
               break;
            case nir_intrinsic_end_primitive:
               if (nir_intrinsic_stream_id(intr) >= 4)
                  g->bad_stream++;
               g->ends++;
               break;
            case nir_intrinsic_load_primitive_id:
               g->prim_id_loads++;
               break;
            case nir_intrinsic_load_deref:
            case nir_intrinsic_store_deref: {
               nir_deref_instr *d = nir_src_as_deref(intr->src[0]);
               nir_variable *var = nir_deref_instr_get_variable(d);
               if (!var)
                  break;
               if (intr->intrinsic == nir_intrinsic_load_deref && var->data.mode == nir_var_shader_in) {
                  g->in_loads++;
                  if (d->deref_type == nir_deref_type_array && !nir_src_is_const(d->arr.index))
                     g->in_loads_dyn_vertex++;
               }
               if (intr->intrinsic == nir_intrinsic_store_deref && var->data.mode == nir_var_shader_out) {
                  for (unsigned t = 0; t < GS_T_COUNT; t++) {
                     if (var->data.location == gs_tracked_loc[t])
                        last[t] = intr;
                  }
               }
               break;
            }
            default:
               break;
            }
         }
      }
   }
}

bool
run_gs_pipeline(nir_shader *nir, struct gs_result *g)
{
   nir_shader *s = nir_shader_clone(NULL, nir);

   nir_lower_io(s, nir_var_shader_in | nir_var_shader_out, glsl_type_size, 0);
   nir_validate_shader(s, "S10-9 test: GS after nir_lower_io");
   nir_lower_io_to_scalar(s, nir_var_shader_out, NULL, NULL);
   nir_validate_shader(s, "S10-9 test: GS after nir_lower_io_to_scalar");
   nir_lower_gs_intrinsics(s, nir_lower_gs_intrinsics_per_stream |
                              nir_lower_gs_intrinsics_count_primitives |
                              nir_lower_gs_intrinsics_count_vertices_per_primitive |
                              nir_lower_gs_intrinsics_overwrite_incomplete);
   nir_validate_shader(s, "S10-9 test: GS after nir_lower_gs_intrinsics");
   nir_lower_vars_to_ssa(s);
   nir_opt_dce(s);
   nir_validate_shader(s, "S10-9 test: GS after vars_to_ssa");

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_emit_vertex:
            case nir_intrinsic_end_primitive:
               g->emits_left++;
               break;
            case nir_intrinsic_emit_vertex_with_counter:
               g->emits_counter++;
               break;
            case nir_intrinsic_end_primitive_with_counter:
               g->ends_counter++;
               break;
            case nir_intrinsic_set_vertex_and_primitive_count:
               g->set_counts++;
               break;
            case nir_intrinsic_load_per_vertex_input:
               g->per_vertex_loads++;
               break;
            case nir_intrinsic_store_output:
               g->store_outputs++;
               break;
            default:
               break;
            }
         }
      }
   }
   ralloc_free(s);

   /* 有 emit 的着色器：全换成带计数的形式、末尾报顶点 / 图元数；读了输入就要出逐顶点读 */
   return g->emits_left == 0 && g->bad_stream == 0 &&
          (g->emits == 0 || (g->emits_counter >= 1 && g->set_counts >= 1)) &&
          (g->in_loads == 0 || g->per_vertex_loads >= 1);
}
/* ---- 几何着色器进 panfrost ---- */

static const char *const gsp_name[GSP_COUNT_] = {"main", "count", "pre_gs", "rast"};

static unsigned
count_intrinsic_in(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }
   return n;
}

static void
scan_gs_atomic_forwarding(nir_shader *s, unsigned part,
                          struct gs_pan_result *gp)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (part == GSP_MAIN) {
               if (nir_intrinsic_has_atomic_op(intr))
                  gp->main_atomics++;
               if (intr->intrinsic == nir_intrinsic_store_global &&
                   nir_def_instr(intr->src[0].ssa)->type ==
                      nir_instr_type_intrinsic &&
                   nir_intrinsic_has_atomic_op(nir_instr_as_intrinsic(
                      nir_def_instr(intr->src[0].ssa))))
                  gp->main_atomic_stores++;
               continue;
            }

            if (nir_intrinsic_writes_external_memory(intr))
               gp->rast_external_writes++;
            if (intr->intrinsic == nir_intrinsic_load_global)
               gp->rast_load_global++;
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location == VARYING_SLOT_POS)
               continue;

            gp->rast_value_outputs++;
         }
      }
   }
}

void
compile_gs_panfrost(const nir_shader *gs_in, struct gs_pan_result *gp)
{
   memset(gp, 0, sizeof *gp);

   nir_shader *s = nir_shader_clone(NULL, gs_in);
   panfrost_gs_prepare_nir(s, TEST_GPU_ID);
   nir_validate_shader(s, "S10-11 test: GS after panfrost_gs_prepare_nir");

   struct panfrost_gs_nir g;
   panfrost_gs_lower_nir(s, TEST_GPU_ID, &g);
   gp->info = g.info;

   nir_shader *parts[GSP_COUNT_] = {g.main, g.count, g.pre_gs, g.rast};
   gp->ok = true;
   for (unsigned i = 0; i < GSP_COUNT_; i++) {
      if (!parts[i]) {
         /* 只有 count 可以没有（输出数量是常数） */
         if (i != GSP_COUNT)
            gp->ok = false;
         continue;
      }
      gp->has[i] = true;
      nir_validate_shader(parts[i], "S10-11 test: GS program after panfrost_gs_lower_nir");
      if (g_print_nir) {
         fprintf(stdout, "---- GS program %s NIR\n", gsp_name[i]);
         nir_print_shader(parts[i], stdout);
      }
      if (i == GSP_RAST)
         gp->rast_store_global = count_intrinsic_in(parts[i], nir_intrinsic_store_global);
      if (i == GSP_MAIN || i == GSP_RAST)
         scan_gs_atomic_forwarding(parts[i], i, gp);

      const char *bad = panfrost_gs_unsupported_intrinsic(parts[i]);
      if (bad) {
         gp->bad = bad;
         gp->ok = false;
         continue;
      }

      gp->prog_ok[i] = compile_panfrost_variant(parts[i], &gp->prog[i]);
      /* 静态拓扑、没有副作用时主 GS 编出来是空的，驱动不留、不派发（pan_gs.c） */
      if (i == GSP_MAIN && !gp->prog_ok[i] && gp->prog[i].bytes == 0 &&
          g.info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED) {
         gp->main_empty = true;
         continue;
      }
      gp->ok = gp->ok && gp->prog_ok[i] && gp->prog[i].wls_size == 0;
      gp->max_regs = MAX3(gp->max_regs, gp->prog[i].work_regs, gp->prog[i].regs_var);
      gp->max_tls = MAX2(gp->max_tls, gp->prog[i].tls_size);
      gp->total_bytes += gp->prog[i].bytes;
      gp->sysvals_unknown += gp->prog[i].sysvals_unknown;
   }
   for (unsigned i = 0; i < GSP_COUNT_; i++)
      ralloc_free(parts[i]);
   if (gp->sysvals_unknown)
      gp->ok = false;
}

bool
gs_chain_compiles(nir_shader *nir, char *detail, size_t size)
{
   struct gs_result g;
   struct gs_pan_result gp;

   memset(&g, 0, sizeof g);
   scan_gs(nir, &g);
   if (!run_gs_pipeline(nir, &g)) {
      snprintf(detail, size,
               "generic lowering failed: emits=%u emits_left=%u emits_counter=%u "
               "set_counts=%u in_loads=%u per_vertex_loads=%u bad_stream=%u",
               g.emits, g.emits_left, g.emits_counter, g.set_counts, g.in_loads,
               g.per_vertex_loads, g.bad_stream);
      return false;
   }

   char progs[256];

   compile_gs_panfrost(nir, &gp);
   format_gs_programs(&gp, progs, sizeof progs);
   snprintf(detail, size, "shape=%s mode=%s%s pan_gs=%s%s%s",
            panfrost_gs_shape_name(gp.info.shape), u_prim_name(gp.info.mode), progs,
            gp.ok ? "ok" : "FAIL", gp.bad ? " unsupported intrinsic: " : "",
            gp.bad ? gp.bad : "");
   return gp.ok;
}

/* " main=32r/45i count=- pre_gs=32r/20i rast=32+32r/30+20i"（rast 是 IDVS：位置 + varying） */
void
format_gs_programs(const struct gs_pan_result *gp, char *buf, size_t size)
{
   size_t n = 0;
   buf[0] = '\0';
   for (unsigned i = 0; i < GSP_COUNT_ && n < size; i++) {
      const struct pan_result *pr = &gp->prog[i];
      int w;
      if (!gp->has[i])
         w = snprintf(buf + n, size - n, " %s=-", gsp_name[i]);
      else if (i == GSP_MAIN && gp->main_empty)
         w = snprintf(buf + n, size - n, " %s=empty", gsp_name[i]);
      else if (!gp->prog_ok[i])
         w = snprintf(buf + n, size - n, " %s=FAIL", gsp_name[i]);
      else if (i == GSP_RAST)
         w = snprintf(buf + n, size - n, " %s=%u+%ur/%u+%ui/%uB", gsp_name[i], pr->work_regs,
                      pr->regs_var, pr->instrs, pr->instrs_var, pr->bytes);
      else
         w = snprintf(buf + n, size - n, " %s=%ur/%ui/%uB", gsp_name[i], pr->work_regs,
                      pr->instrs, pr->bytes);
      if (w < 0)
         break;
      n += (size_t)w;
   }
}
/* ---- 外壳与域 ---- */

/* panfrost 的编译器只认 VS、GS、FS、CS：没有 TCS/TES 阶段（bifrost_compile.c
 * 对 TCS 的 load_invocation_id 直接断言）。两条程序先经 src/poly 改写：
 * 外壳按计算程序处理（一个工作组的线程就是展开的调用号，TESS_CTRL 的输入
 * 输出、补丁变量、屏障都换成对 tess 参数缓冲的全局读写），域按读缓冲的
 * 顶点程序处理（控制点、补丁常量与因子都从参数缓冲取，顶点编号还是硬件给的）。
 * 与 asahi 的做法相同（agx_state.c 的 agx_compile_variant：同一个改写之后
 * 按计算、顶点程序编译），本项目的驱动将来接曲面细分时也要走这两步。
 *
 * 改写之后只剩一类东西 panfrost 不认：poly 的缓冲指针。它们在本项目里没有
 * 系统值（asahi 在 agx_nir_lower_sysvals.c 里落成根表载入），而单测只需要
 * 编过，所以把地址换成常量。因子落点核的是地址里的常量偏移，与这些地址的
 * 取值无关。四个指针分别是 tess 参数（补丁缓冲、每补丁长度与补丁常量）、
 * 顶点参数（前一级顶点程序的输出布局）、前一级顶点程序的输出（外壳读控制
 * 点输入时用）与几何参数。 */
#define TEST_TESS_PARAM_ADDR  0x10000ull
#define TEST_VERTEX_PARAM_ADDR 0x20000ull
#define TEST_VS_OUTPUT_ADDR   0x30000ull
#define TEST_GEOM_PARAM_ADDR  0x40000ull

static bool
lower_poly_buffers(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   uint64_t addr;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_tess_param_buffer_poly:
      addr = TEST_TESS_PARAM_ADDR;
      break;
   case nir_intrinsic_load_vertex_param_buffer_poly:
      addr = TEST_VERTEX_PARAM_ADDR;
      break;
   case nir_intrinsic_load_vs_outputs_poly:
      addr = TEST_VS_OUTPUT_ADDR;
      break;
   case nir_intrinsic_load_geometry_param_buffer_poly:
      addr = TEST_GEOM_PARAM_ADDR;
      break;
   default:
      return false;
   }

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int64(b, addr));
   return true;
}

/* 地址里的常量部分。动态量（参数缓冲的载入、工作组与顶点编号）按 0 算，
 * 剩下的加数就是 poly 摆因子用的常量偏移。poly 的地址是
 * "参数缓冲 + (补丁号 × 每补丁长度 + 槽号) × 4"（poly/geometry.h 的
 * poly_tcs_out_offs_el），动态的两项乘、加 0 之后只剩槽号 × 4。 */
static int64_t
tess_addr_const_part(nir_def *def)
{
   nir_load_const_instr *lc = nir_def_as_load_const_or_null(def);

   if (lc)
      return def->bit_size == 64 ? (int64_t)lc->value[0].u64
                                 : (int64_t)lc->value[0].u32;

   nir_alu_instr *alu = nir_def_as_alu_or_null(def);
   if (!alu)
      return 0;

   int64_t a = tess_addr_const_part(alu->src[0].src.ssa);
   int64_t b = nir_op_infos[alu->op].num_inputs > 1
                  ? tess_addr_const_part(alu->src[1].src.ssa)
                  : 0;

   switch (alu->op) {
   case nir_op_mov:
   case nir_op_u2u64:
   case nir_op_i2i64:
      return a;
   case nir_op_iadd:
      return a + b;
   case nir_op_isub:
      return a - b;
   case nir_op_imul:
      return a * b;
   case nir_op_ishl:
      return (int64_t)((uint64_t)a << (b & 63));
   case nir_op_ishr:
      return a >> (b & 63);
   case nir_op_ushr:
      return (int64_t)((uint64_t)a >> (b & 63));
   case nir_op_iand:
      return a & b;
   default:
      return 0;
   }
}

/* poly 改写后地址里以 float 计的常量偏移。动态项（参数缓冲里的指针、补丁
 * 号、调用号）按 0 算，剩下的就是槽号：0～3 是 outer、4～5 是 inner，之后
 * 是补丁常量与逐顶点输出（src/poly/geometry.h 的 poly_tcs_out_offs_el）。 */
int64_t
tess_addr_const_el(nir_def *addr)
{
   return tess_addr_const_part(addr) / 4;
}

bool
tess_factor_slot(nir_def *addr, unsigned *slot)
{
   int64_t off = tess_addr_const_part(addr) / 4;

   /* 参数缓冲里每补丁的开头依次是 outer[4]、inner[2]，之后才是补丁常量与
    * 逐顶点输出。0～5 之外不是因子。 */
   if (off < 0 || off > 5)
      return false;

   *slot = (unsigned)off;
   return true;
}

void
tess_lower_tcs(nir_shader *tcs)
{
   /* 顺序照 asahi 的建时预处理：先 nir_lower_io（把输出变量上的 store
    * 变成 store_output / store_per_vertex_output），再 poly 的改写（它只看
    * intrinsic）。反过来的话 poly 看不到任何东西，屏障与补丁输出都留不下来。 */
   nir_lower_io(tcs, nir_var_shader_in | nir_var_shader_out, glsl_type_size, 0);
   poly_nir_lower_tcs(tcs);
   /* poly 的缓冲指针取数是改写时新生成的，所以替换要放在改写之后。 */
   nir_shader_intrinsics_pass(tcs, lower_poly_buffers,
                              nir_metadata_control_flow, NULL);
   /* poly 把 patch 缓冲的槽号内联成一串常量运算与选择（poly/geometry.h 的
    * poly_tcs_out_offs_el）。折叠一次与驱动进编译前的优化一致，也让用例能
    * 从地址里读出常量偏移。 */
   for (unsigned i = 0; i < 2; i++) {
      nir_opt_algebraic(tcs);
      nir_opt_constant_folding(tcs);
      nir_opt_dce(tcs);
   }
}

void
tess_lower_tes(nir_shader *tes)
{
   nir_lower_io(tes, nir_var_shader_in | nir_var_shader_out, glsl_type_size, 0);
   /* to_hw_vs：按顶点程序处理（info.stage 为 VERTEX、置 tes_poly），
    * 顶点编号由硬件给。计算程序那条路要自己读索引缓冲，本项目的驱动按
    * 顶点程序接。 */
   poly_nir_lower_tes(tes, true);
   nir_shader_intrinsics_pass(tes, lower_poly_buffers,
                              nir_metadata_control_flow, NULL);
   /* 与外壳相同：折叠 poly 内联进来的槽号计算，见 tess_lower_tcs。 */
   for (unsigned i = 0; i < 2; i++) {
      nir_opt_algebraic(tes);
      nir_opt_constant_folding(tes);
      nir_opt_dce(tes);
   }
}

bool
compile_tcs_panfrost(const nir_shader *tcs_in, struct tess_pan_result *r)
{
   memset(r, 0, sizeof *r);

   nir_shader *s = nir_shader_clone(NULL, tcs_in);
   tess_lower_tcs(s);
   nir_validate_shader(s, "D11-SM5.T6 test: TCS after poly_nir_lower_tcs");

   /* 改写后的外壳是一个计算程序：一个补丁一个工作组，线程数是展开的调用
    * 号个数（poly 的 tcs_unrolled_id 用工作组编号与组内线程号）。 */
   r->workgroup[0] = MAX2(s->info.tess.tcs_vertices_out, 1);
   r->workgroup[1] = 1;
   r->workgroup[2] = 1;
   s->info.stage = MESA_SHADER_COMPUTE;
   memset(&s->info.cs, 0, sizeof s->info.cs);
   s->info.workgroup_size[0] = r->workgroup[0];
   s->info.workgroup_size[1] = r->workgroup[1];
   s->info.workgroup_size[2] = r->workgroup[2];

   r->ok = compile_panfrost_variant(s, &r->prog);
   ralloc_free(s);
   return r->ok;
}

bool
compile_tes_panfrost(const nir_shader *tes_in, struct tess_pan_result *r)
{
   memset(r, 0, sizeof *r);

   nir_shader *s = nir_shader_clone(NULL, tes_in);
   tess_lower_tes(s);
   nir_validate_shader(s, "D11-SM5.T6 test: TES after poly_nir_lower_tes");

   /* 改写后是顶点程序：走 panfrost 的图形路径（编译前会再运行一次 I/O
    * 降级与后处理；此时已经没有变量形式的输入输出，重复这一步什么也不做）。 */
   r->ok = compile_panfrost(s, &r->prog, NULL, NULL);
   ralloc_free(s);
   return r->ok;
}

/* ---- 外壳与域的 DDI 三段签名 ---- */

/* 签名里找（寄存器, 系统值）相同的条目，有就并入掩码，没有就按声明的次序
 * 追加。次序保留下来，翻译层对同一分量两次落点的回错才能写出"先是什么、
 * 后是什么"。 */
static void
tess_sig_add(D3D11_1DDIARG_SIGNATURE_ENTRY2 *entries, UINT *num,
             const char *section, unsigned reg, unsigned mask,
             D3D10_SB_NAME name)
{
   for (UINT i = 0; i < *num; i++) {
      if (entries[i].Register == reg && entries[i].SystemValue == name) {
         entries[i].Mask = (BYTE)(entries[i].Mask | mask);
         return;
      }
   }
   if (*num == TEST_TESS_SIG_MAX_ENTRIES) {
      fprintf(stderr, "FAIL tess signature: the %s section has more than %u "
              "entries (register %u, system value %u)\n", section,
              TEST_TESS_SIG_MAX_ENTRIES, reg, (unsigned)name);
      ++g_failures;
      return;
   }
   memset(&entries[*num], 0, sizeof entries[*num]);
   entries[*num].SystemValue = name;
   entries[*num].Register = reg;
   entries[*num].Mask = (BYTE)mask;
   entries[*num].RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32;
   entries[*num].MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   ++*num;
}

void
test_tess_signatures_from_code(const unsigned *code,
                               struct test_tess_signatures *out)
{
   D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig = &out->sig;
   struct Shader_parser parser;
   struct Shader_opcode opcode;
   bool hull, patch_phase = false;

   memset(out, 0, sizeof *out);
   sig->pInputSignature = out->input;
   sig->pOutputSignature = out->output;
   sig->pPatchConstantSignature = out->patch;

   Shader_parse_init(&parser, code);
   hull = parser.header.type == D3D11_SB_HULL_SHADER;
   while (Shader_parse_opcode(&parser, &opcode)) {
      const struct Shader_operand *op = &opcode.dst[0].base;
      D3D10_SB_NAME name = D3D10_SB_NAME_UNDEFINED;
      unsigned mask, reg;

      switch (opcode.type) {
      case DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE:
         patch_phase = false;
         goto next;
      case DX11_SM5_OPCODE_HS_FORK_PHASE:
      case DX11_SM5_OPCODE_HS_JOIN_PHASE:
         patch_phase = true;
         goto next;
      case D3D10_SB_OPCODE_DCL_INPUT_SIV:
      case D3D10_SB_OPCODE_DCL_OUTPUT_SIV:
         name = opcode.dcl_siv_name;
         break;
      case D3D10_SB_OPCODE_DCL_INPUT:
      case D3D10_SB_OPCODE_DCL_OUTPUT:
         break;
      default:
         goto next;
      }

      if (opcode.unsupported || !opcode.num_dst || !op->index_dim ||
          op->index[op->index_dim - 1].index_rep !=
             D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
         goto next;
      reg = op->index[op->index_dim - 1].imm;
      /* 与翻译层的读法相同：没有分量掩码时普通寄存器按四个分量、带系统值的
       * 按 .x（细分因子是标量）。 */
      mask = (opcode.dst[0].mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT) & 0xf;
      if (!mask)
         mask = name == D3D10_SB_NAME_UNDEFINED ? 0xf : 0x1;

      switch (op->type) {
      case D3D10_SB_OPERAND_TYPE_INPUT:
      case D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT:
         tess_sig_add(out->input, &sig->NumInputSignatureEntries, "input",
                      reg, mask, name);
         break;
      case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT:
         tess_sig_add(out->output, &sig->NumOutputSignatureEntries, "output",
                      reg, mask, name);
         break;
      case D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT:
         tess_sig_add(out->patch, &sig->NumPatchConstantSignatureEntries,
                      "patch constant", reg, mask, name);
         break;
      case D3D10_SB_OPERAND_TYPE_OUTPUT:
         /* 外壳补丁阶段的 o# 是补丁常量，其余（控制点阶段与它之前的声明段、
          * 域的输出）是控制点输出。 */
         if (hull && patch_phase)
            tess_sig_add(out->patch, &sig->NumPatchConstantSignatureEntries,
                         "patch constant", reg, mask, name);
         else
            tess_sig_add(out->output, &sig->NumOutputSignatureEntries,
                         "output", reg, mask, name);
         break;
      default:
         break;
      }
   next:
      Shader_opcode_free(&opcode);
   }
}

const struct tgsi_token *
test_translate(const unsigned *code, unsigned *output_mapping,
               struct Shader_tgsi_info *info)
{
   unsigned type = DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(code[0]);

   if (type == D3D11_SB_HULL_SHADER || type == D3D11_SB_DOMAIN_SHADER) {
      static struct test_tess_signatures sigs;

      test_tess_signatures_from_code(code, &sigs);
      return Shader_tgsi_translate_tess(code, output_mapping, &sigs.sig, info);
   }
   return Shader_tgsi_translate_info(code, output_mapping, info);
}

/* ---- 一条链 ---- */

static const char *
stage_name(unsigned type)
{
   switch (type) {
   case D3D10_SB_PIXEL_SHADER: return "PS";
   case D3D10_SB_VERTEX_SHADER: return "VS";
   case D3D10_SB_GEOMETRY_SHADER: return "GS";
   case D3D11_SB_COMPUTE_SHADER: return "CS";
   case D3D11_SB_HULL_SHADER: return "HS";
   case D3D11_SB_DOMAIN_SHADER: return "DS";
   default: return "??";
   }
}

void
run_chain(const char *name, const unsigned *code, struct chain_result *r)
{
   unsigned output_mapping[PIPE_MAX_SHADER_OUTPUTS];
   const struct tgsi_token *tokens;
   unsigned type = DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(code[0]);

   memset(r, 0, sizeof *r);
   r->stage = stage_name(type);

   for (unsigned i = 0; i < 3; i++)
      r->out_input[i] = -1;

   tokens = type == D3D10_SB_PIXEL_SHADER || type == D3D10_SB_GEOMETRY_SHADER
               ? Shader_tgsi_translate_sig(code, output_mapping, g_ps_signatures,
                                          NULL)
               : test_translate(code, output_mapping, NULL);
   r->xlate_failure_lines = dx10_shader_failure_count();
   if (!tokens) {
      r->xlate_failed = true;
      r->fail_reason = dx10_shader_fatal_reason();
      fprintf(stdout, "%s: translate FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }
   if (r->xlate_failure_lines)
      fprintf(stdout, "%s: translation logged %u failure line(s) and still "
              "returned tokens\n", name, r->xlate_failure_lines);
   if (g_print_tgsi) {
      fprintf(stdout, "---- %s TGSI\n", name);
      tgsi_dump_to_file(tokens, 0, stdout);
   }
   scan_tgsi(tokens, &r->tgsi);
   fprintf(stdout, "%s: tgsi arrays=%u temp_ind r/w=%u/%u imm_ind=%u bad_temp_ind=%u\n",
           name, r->tgsi.arrays, r->tgsi.temp_ind_reads, r->tgsi.temp_ind_writes,
           r->tgsi.imm_ind_reads, r->tgsi.bad_temp_ind);

   /* bad_temp_ind：tgsi_to_nir 对 !indirect 的写法回 NULL，这里记回错。 */
   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   FREE((void *)tokens);
   if (!nir) {
      /* tgsi_to_nir 不支持的（GS 等）回 NULL，不 abort */
      r->nir_failed = true;
      r->fail_reason = tgsi_to_nir_last_error();
      fprintf(stdout, "%s: tgsi_to_nir FAILED (clean error): %s\n", name,
              r->fail_reason ? r->fail_reason : "?");
      return;
   }
   nir_validate_shader(nir, "S8-37 test: after tgsi_to_nir");
   r->nir_done = true;
   if (g_print_nir) {
      fprintf(stdout, "---- %s NIR\n", name);
      nir_print_shader(nir, stdout);
   }
   scan_nir(nir, &r->nir);
   if (type == D3D11_SB_COMPUTE_SHADER) {
      fprintf(stdout, "%s: cs group=%ux%ux%u%s barriers=%u exec=%u shared=%u "
                      "global=%u mem_scope=%u\n",
              name, r->nir.workgroup_size[0], r->nir.workgroup_size[1],
              r->nir.workgroup_size[2],
              r->nir.workgroup_size_variable ? " (variable)" : "",
              r->nir.barriers, r->nir.barrier_exec, r->nir.barrier_shared,
              r->nir.barrier_global, r->nir.barrier_mem_scope);
   } else {
      for (unsigned i = 0; i < 3; i++) {
         int loc = type == D3D10_SB_PIXEL_SHADER ? (int)(FRAG_RESULT_DATA0 + i) :
                   i == 0 ? (int)VARYING_SLOT_POS : (int)(VARYING_SLOT_VAR0 + i);
         r->out_const[i] = nir_output_value(nir, loc, r->out[i]);
         r->out_input[i] = nir_output_input(nir, loc);
      }
   }

   if (type == D3D10_SB_GEOMETRY_SHADER) {
      /* GS 先走通用处理核语义（见 run_gs_pipeline 上方说明），再经 poly 进 panfrost */
      struct gs_result *g = &r->gs;
      scan_gs(nir, g);
      r->gs_done = true;
      g->ok = run_gs_pipeline(nir, g);
      fprintf(stdout, "%s: gs in=%s/%u out=%s/%u inv=%u streams=0x%x end_prim=%d emits=%u ends=%u "
                      "primid=%u in_loads=%u (dyn vertex %u) -> emit/end/count=%u/%u/%u per_vertex_loads=%u "
                      "store_outputs=%u gs=%s\n",
              name, u_prim_name(g->input_primitive), g->vertices_in, u_prim_name(g->output_primitive),
              g->vertices_out, g->invocations, g->active_stream_mask, g->uses_end_primitive, g->emits,
              g->ends, g->prim_id_loads, g->in_loads, g->in_loads_dyn_vertex, g->emits_counter,
              g->ends_counter, g->set_counts, g->per_vertex_loads, g->store_outputs, g->ok ? "ok" : "FAIL");

      /* poly 拆出的程序进 panfrost */
      struct gs_pan_result *gp = &r->gsp;
      char progs[256];
      compile_gs_panfrost(nir, gp);
      format_gs_programs(gp, progs, sizeof progs);
      r->pan_done = true;
      r->pan_ok = gp->ok;
      r->pan.work_regs = gp->max_regs;
      r->pan.tls_size = gp->max_tls;
      r->pan.bytes = gp->total_bytes;
      r->pan.sysvals_unknown = gp->sysvals_unknown;
      fprintf(stdout, "%s: poly shape=%s mode=%s max_indices=%u count_words=%u prefix_sum=%d xfb=%d "
                      "rast_store_global=%u ->%s pan_gs=%s%s%s\n",
              name, panfrost_gs_shape_name(gp->info.shape), u_prim_name(gp->info.mode),
              gp->info.max_indices, gp->info.count_words, gp->info.prefix_sum, gp->info.xfb,
              gp->rast_store_global, progs, gp->ok ? "ok" : "FAIL",
              gp->bad ? " unsupported intrinsic: " : "", gp->bad ? gp->bad : "");
      CHECK(gp->ok, "%s: geometry shader programs did not all compile (%s)", name,
            gp->bad ? gp->bad : "see the line above");
      ralloc_free(nir);
      return;
   }

   if (type == D3D11_SB_HULL_SHADER || type == D3D11_SB_DOMAIN_SHADER) {
      /* 外壳按计算程序编、域按读缓冲的顶点程序编，
       * 再按各自的阶段进 panfrost（见 compile_tcs_panfrost 上方说明）。 */
      struct tess_pan_result *t = &r->tess;
      bool ok;

      if (type == D3D11_SB_HULL_SHADER)
         ok = compile_tcs_panfrost(nir, t);
      else
         ok = compile_tes_panfrost(nir, t);

      r->pan_done = true;
      r->pan_ok = ok && t->ok;
      r->pan = t->prog;
      fprintf(stdout, "%s: poly %s -> pan=%s bytes=%u tls=%u regs=%u instrs=%u\n",
              name, type == D3D11_SB_HULL_SHADER ? "cs" : "vs", r->pan_ok ? "ok" : "FAIL",
              r->pan.bytes, r->pan.tls_size, r->pan.work_regs, r->pan.instrs);
      CHECK(r->pan_ok, "%s: %s program did not compile through poly and panfrost", name,
            type == D3D11_SB_HULL_SHADER ? "hull" : "domain");
      ralloc_free(nir);
      return;
   }

   r->pan_done = true;
   r->vs_sw_done = g_vs_sw && type == D3D10_SB_VERTEX_SHADER;
   if (type == D3D11_SB_COMPUTE_SHADER) {
      /* 计算状态只收 NIR（panfrost/pan_shader.c）。
       * 预处理在 compile_panfrost_variant_ex 的计算分支里做，和
       * panfrost_shader_compile 一样只做一次；不走图形路径的
       * compile_panfrost（它会再运行一遍预处理与 nir_lower_io）。 */
      r->pan_ok = compile_panfrost_variant(nir, &r->pan);
   } else {
      r->pan_ok = compile_panfrost(nir, &r->pan, r->vs_sw_done ? &r->vs_sw : NULL, &r->vs_sw_ok);
   }
   nir_validate_shader(nir, "S8-37 test: after panfrost passes");
   fprintf(stdout, "%s: nir ind load/store=%u/%u out_stores=%u (in cf %u) pan=%s bytes=%u tls=%u regs=%u\n",
           name, r->nir.ind_loads, r->nir.ind_stores, r->nir.out_stores, r->nir.out_stores_in_cf,
           r->pan_ok ? "ok" : r->pan.bytes ? "FAIL" : "empty",
           r->pan.bytes, r->pan.tls_size, r->pan.work_regs);
   if (r->vs_sw_done) {
      /* VS 软件变体（GS 之前当计算程序运行，输出写全局顶点输出缓冲） */
      fprintf(stdout, "%s: vs_sw pan=%s regs=%u instrs=%u bytes=%u tls=%u sysvals=%u\n", name,
              r->vs_sw_ok ? "ok" : "FAIL", r->vs_sw.work_regs, r->vs_sw.instrs, r->vs_sw.bytes,
              r->vs_sw.tls_size, r->vs_sw.sysvals);
      CHECK(r->vs_sw_ok, "%s: VS software variant compile failed (unknown sysvals %u)", name,
            r->vs_sw.sysvals_unknown);
   }
   /* 所有用例（含文件模式）都核 */
   CHECK(r->pan.sysvals_unknown == 0, "%s: %u of %u sysval(s) unknown to panfrost_analyze_sysvals",
         name, r->pan.sysvals_unknown, r->pan.sysvals);
   ralloc_free(nir);
}
