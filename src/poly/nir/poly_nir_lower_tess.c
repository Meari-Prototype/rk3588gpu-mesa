/*
 * Copyright 2023 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#include "poly/cl/libpoly.h"
#include "poly/geometry.h"
#include "poly/nir/poly_nir.h"
#include "poly/tessellator.h"
#include "util/bitscan.h"
#include "util/macros.h"
#include "nir.h"
#include "nir_builder.h"
#include "nir_builder_opcodes.h"
#include "nir_intrinsics.h"
#include "nir_intrinsics_indices.h"
#include "shader_enums.h"

/* 读 poly_tess_params 的一个 32 位字段。 */
static nir_def *
load_tess_param_offset(nir_builder *b, uint32_t offset)
{
   nir_def *base = nir_load_tess_param_buffer_poly(b);

   return nir_load_global_constant(b, 1, 32, nir_iadd_imm(b, base, offset),
                                   .align_mul = 4);
}

#define load_tess_param(b, field)                                              \
   load_tess_param_offset(b, offsetof(struct poly_tess_params, field))

/* 派发网格的实例维折过（实例数超过上限）时为真：这时 nr_patches 大于
 * 65535 × 每实例补丁数。用 64 位比较：32 位乘在每实例补丁数 ≥ 65538 时回绕，
 * 判据会反号。后端在公共后处理里做 nir_lower_int64，外壳着色器可以用 64 位比较
 * （见 panfrost 的 nir_lower_int64 那一趟）。 */
static nir_def *
tcs_wg_folded(nir_builder *b)
{
   nir_def *patches = nir_u2u64(b, load_tess_param(b, patches_per_instance));
   nir_def *nr = nir_u2u64(b, load_tess_param(b, nr_patches));

   return nir_ult(b, nir_imul(b, patches, nir_imm_int64(b, POLY_WG_COUNT_MAX)),
                  nr);
}

/* 实例号：派发网格的实例维折过时，y、z 两维拼回来（poly_wg_unfold_y 的逆）；
 * 不折时网格的 z 维是 1，实例号就是工作组号的 y，与折法引入之前逐位相同，不读
 * 工作组号的 z。
 */
static nir_def *
tcs_instance_id(nir_builder *b)
{
   nir_def *wg = nir_load_workgroup_id(b);
   nir_def *id = nir_channel(b, wg, 1);
   nir_def *folded =
      nir_iadd(b, id,
               nir_imul_imm(b, nir_channel(b, wg, 2), POLY_WG_COUNT_MAX));

   return nir_bcsel(b, tcs_wg_folded(b), folded, id);
}

/* 补丁号 = 实例号 × 每实例补丁数 + 组内补丁号。实例号按派发网格还原（折过时才拼上
 * 工作组号的 z，见 tcs_instance_id）。
 */
static nir_def *
tcs_unrolled_id(nir_builder *b)
{
   return nir_iadd(
      b,
      nir_imul(b, tcs_instance_id(b),
               load_tess_param(b, patches_per_instance)),
      nir_channel(b, nir_load_workgroup_id(b), 0));
}

uint64_t
poly_tcs_per_vertex_outputs(const nir_shader *nir)
{
   return nir->info.outputs_written &
          ~(VARYING_BIT_TESS_LEVEL_INNER | VARYING_BIT_TESS_LEVEL_OUTER |
            VARYING_BIT_BOUNDING_BOX0 | VARYING_BIT_BOUNDING_BOX1);
}

unsigned
poly_tcs_output_stride(const nir_shader *nir)
{
   return poly_tcs_out_stride(util_last_bit(nir->info.patch_outputs_written),
                              nir->info.tess.tcs_vertices_out,
                              poly_tcs_per_vertex_outputs(nir));
}

static nir_def *
tcs_out_addr(nir_builder *b, nir_intrinsic_instr *intr, nir_def *vertex_id)
{
   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

   nir_def *offset = nir_get_io_offset_src(intr)->ssa;
   nir_def *addr = poly_tcs_out_address(
      b, nir_load_tess_param_buffer_poly(b), tcs_unrolled_id(b), vertex_id,
      nir_iadd_imm(b, offset, sem.location),
      nir_imm_int(b, util_last_bit(b->shader->info.patch_outputs_written)),
      nir_imm_int(b, b->shader->info.tess.tcs_vertices_out),
      nir_imm_int64(b, poly_tcs_per_vertex_outputs(b->shader)));

   addr = nir_iadd_imm(b, addr, nir_intrinsic_component(intr) * 4);

   return addr;
}

static nir_def *
lower_tes_load(nir_builder *b, nir_intrinsic_instr *intr)
{
   gl_varying_slot location = nir_intrinsic_io_semantics(intr).location;
   nir_src *offset_src = nir_get_io_offset_src(intr);

   nir_def *vertex = nir_imm_int(b, 0);
   nir_def *offset = offset_src ? offset_src->ssa : nir_imm_int(b, 0);

   if (intr->intrinsic == nir_intrinsic_load_per_vertex_input)
      vertex = intr->src[0].ssa;

   nir_def *addr = poly_tes_in_address(b, nir_load_tess_param_buffer_poly(b),
                                       nir_load_vertex_id(b), vertex,
                                       nir_iadd_imm(b, offset, location));

   if (nir_intrinsic_has_component(intr))
      addr = nir_iadd_imm(b, addr, nir_intrinsic_component(intr) * 4);

   return nir_load_global_constant(b, intr->def.num_components,
                                   intr->def.bit_size, addr, .align_mul = 4);
}

static nir_def *
tcs_load_input(nir_builder *b, nir_intrinsic_instr *intr)
{
   nir_def *base = nir_imul(
      b, tcs_unrolled_id(b),
      poly_tcs_patch_vertices_in(b, nir_load_tess_param_buffer_poly(b)));
   nir_def *vertex = nir_iadd(b, base, intr->src[0].ssa);

   return poly_load_per_vertex_input(b, intr, vertex);
}

static nir_def *
lower_tcs_impl(nir_builder *b, nir_intrinsic_instr *intr)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_barrier:
      /* 外壳着色器的 barrier() 要求同一补丁的全部调用都执行到这里之后才继续，
       * 之后的读能看到其它调用在它之前写的逐顶点输出与补丁输出。外壳着色器编成
       * 计算程序后一个补丁是一个工作组，调用是组内的线程，因此这条屏障改成
       * 工作组范围的屏障留给后端（Mali 上是 BARRIER 指令）。
       *
       * 不能按"一个补丁装得进一个子组"把它去掉：Mali 的子组最多 16 个线程
       * （pan_subgroup_size），输出补丁最多 32 个控制点；去掉之后各线程读到的
       * 是否是其它线程写过的值只取决于硬件的调度次序，结果偶尔出错。
       *
       * 只有一个调用时没有别的线程可等，去掉。 */
      if (b->shader->info.tess.tcs_vertices_out <= 1)
         return NIR_LOWER_INSTR_PROGRESS_REPLACE;

      nir_intrinsic_set_execution_scope(intr, SCOPE_WORKGROUP);
      nir_intrinsic_set_memory_scope(intr, SCOPE_WORKGROUP);
      nir_intrinsic_set_memory_semantics(intr, NIR_MEMORY_ACQ_REL);
      /* 输出已经改成按地址读写外壳输出缓冲 */
      nir_intrinsic_set_memory_modes(intr, nir_var_mem_global);
      return NULL;

   case nir_intrinsic_load_primitive_id:
      return nir_channel(b, nir_load_workgroup_id(b), 0);

   case nir_intrinsic_load_instance_id:
      return tcs_instance_id(b);

   case nir_intrinsic_load_invocation_id:
      if (b->shader->info.tess.tcs_vertices_out == 1)
         return nir_imm_int(b, 0);
      else
         return nir_channel(b, nir_load_local_invocation_id(b), 0);

   case nir_intrinsic_load_per_vertex_input:
      return tcs_load_input(b, intr);

   case nir_intrinsic_load_patch_vertices_in:
      return poly_tcs_patch_vertices_in(b, nir_load_tess_param_buffer_poly(b));

   case nir_intrinsic_load_tess_level_outer_default:
      return poly_tess_level_outer_default(b,
                                           nir_load_tess_param_buffer_poly(b));

   case nir_intrinsic_load_tess_level_inner_default:
      return poly_tess_level_inner_default(b,
                                           nir_load_tess_param_buffer_poly(b));

   case nir_intrinsic_load_output: {
      nir_def *addr = tcs_out_addr(b, intr, nir_undef(b, 1, 32));
      return nir_load_global(b, intr->def.num_components, intr->def.bit_size,
                             addr, .align_mul = 4);
   }

   case nir_intrinsic_load_per_vertex_output: {
      nir_def *addr = tcs_out_addr(b, intr, intr->src[0].ssa);
      return nir_load_global(b, intr->def.num_components, intr->def.bit_size,
                             addr, .align_mul = 4);
   }

   case nir_intrinsic_store_output: {
      /* Only vec2, make sure we can't overwrite */
      assert(intr->src[0].ssa->num_components <= 2 ||
             nir_intrinsic_io_semantics(intr).location !=
                VARYING_SLOT_TESS_LEVEL_INNER);

      nir_store_global(b, intr->src[0].ssa,
                       tcs_out_addr(b, intr, nir_undef(b, 1, 32)),
                       .write_mask = nir_intrinsic_write_mask(intr));
      return NIR_LOWER_INSTR_PROGRESS_REPLACE;
   }

   case nir_intrinsic_store_per_vertex_output: {
      nir_store_global(b, intr->src[0].ssa,
                       tcs_out_addr(b, intr, intr->src[1].ssa),
                       .write_mask = nir_intrinsic_write_mask(intr));
      return NIR_LOWER_INSTR_PROGRESS_REPLACE;
   }

   default:
      return NULL;
   }
}

static bool
lower_tcs(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   nir_def *repl = lower_tcs_impl(b, intr);
   if (!repl)
      return false;

   if (repl != NIR_LOWER_INSTR_PROGRESS_REPLACE)
      nir_def_rewrite_uses(&intr->def, repl);

   nir_instr_remove(&intr->instr);
   return true;
}

bool
poly_nir_lower_tcs(nir_shader *tcs)
{
   return nir_shader_intrinsics_pass(tcs, lower_tcs, nir_metadata_control_flow,
                                     NULL);
}

/* 挡掉派发网格折实例数上限时最后一层多出来的工作组：补丁号不小于补丁数时整段
 * 返回。补丁号与写外壳输出缓冲用的是同一个算式，越界的补丁不会写进缓冲。实例数
 * 不超过上限时网格的 z 维是 1、没有多出来的工作组，这条比较恒成立。
 *
 * 单独一个函数而不是并进 poly_nir_lower_tcs：这一趟要读 poly_tess_params，留下
 * 一条 *_poly 内部指令，由调用方之后降掉；并进去会让"降低后不再有 *_poly 指令"
 * 的调用方看到一条剩下的。
 */
void
poly_nir_guard_tcs_patches(nir_shader *tcs)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(tcs);
   nir_cf_list body;

   nir_cf_extract(&body, nir_before_impl(impl), nir_after_impl(impl));

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *nr_patches = load_tess_param(&b, nr_patches);

   nir_push_if(&b, nir_ult(&b, tcs_unrolled_id(&b), nr_patches));
   b.cursor = nir_cf_reinsert(&body, b.cursor);
   nir_pop_if(&b, NULL);

   nir_progress(true, impl, nir_metadata_none);
}

static nir_def *
lower_tes_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_load_tess_coord_xy:
      /* 域原点不改域坐标：Vulkan 规范说 VkTessellationDomainOrigin 只影响
       * VertexOrderCw/VertexOrderCcw 的解释（"affects how the VertexOrderCw and
       * VertexOrderCcw tessellation execution modes are interpreted, since the
       * winding is defined relative to the orientation of the domain"），两种原点
       * 下 gl_TessCoord 的取值与细分级别到边的分配都相同。因此这里原样读细分器
       * 写的域点；绕向由绘制期按 poly_tess_params::ccw 处理（细分接几何链换索引，
       * 光栅路径翻正面判法），三角形域与四边形域一视同仁。 */
      return poly_load_tess_coord(b, nir_load_tess_param_buffer_poly(b),
                                  nir_load_vertex_id(b));

   case nir_intrinsic_load_primitive_id:
      return poly_tes_patch_id(b, nir_load_tess_param_buffer_poly(b),
                               nir_load_vertex_id(b));

   case nir_intrinsic_load_input:
   case nir_intrinsic_load_per_vertex_input:
   case nir_intrinsic_load_tess_level_inner:
   case nir_intrinsic_load_tess_level_outer:
      return lower_tes_load(b, intr);

   case nir_intrinsic_load_patch_vertices_in:
      return poly_tes_patch_vertices_in(b, nir_load_tess_param_buffer_poly(b));

   default:
      return NULL;
   }
}

static bool
lower_tes(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   b->cursor = nir_before_instr(&intr->instr);
   nir_def *repl = lower_tes_impl(b, intr, data);

   if (repl) {
      nir_def_replace(&intr->def, repl);
      return true;
   } else {
      return false;
   }
}

static bool
lower_tes_indexing(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_vertex_id)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *p = nir_load_tess_param_buffer_poly(b);
   nir_def *id = nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
   nir_def_replace(&intr->def, poly_load_tes_index(b, p, id));
   return true;
}

bool
poly_nir_lower_tes(nir_shader *tes, bool to_hw_vs)
{
   nir_lower_tess_coord_z(
      tes, tes->info.tess._primitive_mode == TESS_PRIMITIVE_TRIANGLES);

   /* 细分之后，几何段读到的图元号是补丁号，由域段写给它读：软件变体的输出经
    * 顶点输出缓冲交给几何链，每个域点写同一个补丁号（lower_tes 把这里的
    * load_primitive_id 落成按顶点号算的 poly_tes_patch_id），几何段在读这条
    * 输入的首顶点时拿到本补丁的号（poly_nir_lower_gs 的 load_tes_primitive_id）。
    * 硬件变体直接画细分点、后面没有几何段接收它的输出，这一条不写；像素段要
    * 补丁号时由调用方在改写之前补同样的输出（panvk 的 compile_shaders）。
    */
   if (!to_hw_vs && tes->info.next_stage == MESA_SHADER_GEOMETRY) {
      nir_builder b =
         nir_builder_at(nir_after_impl(nir_shader_get_entrypoint(tes)));
      nir_store_output(&b, nir_load_primitive_id(&b), nir_imm_int(&b, 0),
                       .src_type = nir_type_uint32,
                       .io_semantics.location = VARYING_SLOT_PRIMITIVE_ID,
                       .io_semantics.num_slots = 1);
      tes->info.outputs_written |= VARYING_BIT_PRIMITIVE_ID;
   }

   nir_shader_intrinsics_pass(tes, lower_tes, nir_metadata_control_flow, NULL);

   /* Points mode renders as points, make sure we write point size for the HW */
   if (tes->info.tess.point_mode && to_hw_vs) {
      nir_lower_default_point_size(tes);
   }

   if (to_hw_vs) {
      /* We lower to a HW VS, so update the shader info so the compiler does the
       * right thing.
       */
      tes->info.stage = MESA_SHADER_VERTEX;
      memset(&tes->info.vs, 0, sizeof(tes->info.vs));
      tes->info.vs.tes_poly = true;
   } else {
      /* If we're running as a compute shader, we need to load from the index
       * buffer manually. Fortunately, this doesn't require a shader key:
       * tess-as-compute always use U32 index buffers.
       */
      nir_shader_intrinsics_pass(tes, lower_tes_indexing,
                                 nir_metadata_control_flow, NULL);
   }

   nir_lower_idiv(tes, &(nir_lower_idiv_options){.allow_fp16 = true});
   return nir_progress(true, nir_shader_get_entrypoint(tes), nir_metadata_none);
}
