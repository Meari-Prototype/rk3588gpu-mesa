/*
 * Copyright 2023 Alyssa Rosenzweig
 * Copyright 2023 Valve Corporation
 * Copyright 2015 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

#include "poly/nir/poly_nir.h"
#include "compiler/nir/nir_builder.h"
#include "gallium/include/pipe/p_defines.h"
#include "poly/cl/libpoly.h"
#include "poly/geometry.h"
#include "util/bitscan.h"
#include "util/list.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "util/u_math.h"
#include "nir.h"
#include "nir_builder_opcodes.h"
#include "nir_intrinsics.h"
#include "nir_intrinsics_indices.h"
#include "nir_xfb_info.h"
#include "shader_enums.h"

struct state {
   nir_variable *vertices[NIR_MAX_XFB_STREAMS];
   nir_variable *first_vertex[NIR_MAX_XFB_STREAMS];
   nir_variable *xfb_count[NIR_MAX_XFB_STREAMS];
   nir_variable *indices;

   /* 见 poly_gs_debug 的 xfb_polygon_mode_triangles。 */
   bool xfb_polygon_mode_triangles;
};

static void
emit_primitive(nir_builder *b, struct state *state, unsigned stream)
{
   const bool pm_tris = state->xfb_polygon_mode_triangles;
   unsigned min_verts = nir_verts_in_output_prim(b->shader);
   bool restart = min_verts > 1;

   nir_def *indices = nir_load_var(b, state->indices);
   nir_def *first_vertex = nir_load_var(b, state->first_vertex[stream]);
   nir_def *total_vertices = nir_load_var(b, state->vertices[stream]);
   nir_def *xfb_count = nir_load_var(b, state->xfb_count[stream]);
   nir_def *length = nir_isub(b, total_vertices, first_vertex);

   nir_emit_primitive_poly(b, indices, first_vertex, length, xfb_count, stream);

   /* Allocate index buffer space */
   nir_def *degenerate = nir_ult_imm(b, length, min_verts);
   nir_def *added_indices = nir_iadd_imm(b, length, restart);
   added_indices = nir_bcsel(b, degenerate, nir_imm_int(b, 0), added_indices);
   nir_store_var(b, state->indices, nir_iadd(b, indices, added_indices), 0x1);

   /* We form a new primitive for every vertex emitted after the first
    * complete primitive (since we're outputting strips).
    */
   nir_def *xfb_prims = nir_iadd_imm(b, length, -(min_verts - 1));
   xfb_prims = nir_bcsel(b, degenerate, nir_imm_int(b, 0), xfb_prims);

   /* rk3588gpu-win：多边形模式换法的输出按换法之前的三角形记账（poly_gs_debug 的
    * xfb_polygon_mode_triangles）：每条线带的前 3 个顶点是一个三角形，点每 3 个
    * 一个三角形。 */
   if (pm_tris) {
      xfb_prims = min_verts == 1
                     ? nir_udiv_imm(b, length, 3)
                     : nir_b2i32(b, nir_uge_imm(b, length, 3));
   }
   nir_store_var(b, state->xfb_count[stream], nir_iadd(b, xfb_count, xfb_prims),
                 0x1);

   nir_store_var(b, state->first_vertex[stream], total_vertices, 0x1);
}

static bool
rewrite_intrinsics(nir_builder *b, nir_intrinsic_instr *intr, void *state_)
{
   b->cursor = nir_before_instr(&intr->instr);
   struct state *state = state_;

   if (intr->intrinsic == nir_intrinsic_emit_vertex) {
      unsigned stream = nir_intrinsic_stream_id(intr);

      nir_def *count = nir_load_var(b, state->vertices[stream]);
      nir_select_vertex_poly(b, count, stream);
      nir_store_var(b, state->vertices[stream], nir_iadd_imm(b, count, 1), 0x1);
   } else if (intr->intrinsic == nir_intrinsic_end_primitive) {
      /* Emit is deferred for points */
      if (b->shader->info.gs.output_primitive != MESA_PRIM_POINTS)
         emit_primitive(b, state, nir_intrinsic_stream_id(intr));
   } else {
      return false;
   }

   nir_instr_remove(&intr->instr);
   return true;
}

static bool
lower_gs_intrinsics(nir_shader *shader, bool xfb_polygon_mode_triangles)
{
   struct state state = {
      .xfb_polygon_mode_triangles = xfb_polygon_mode_triangles,
   };
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *zero = nir_imm_int(&b, 0);
   const glsl_type *T = glsl_uint_type();

   for (unsigned i = 0; i < NIR_MAX_XFB_STREAMS; ++i) {
      state.vertices[i] = nir_local_variable_create(impl, T, NULL);
      state.first_vertex[i] = nir_local_variable_create(impl, T, NULL);
      state.xfb_count[i] = nir_local_variable_create(impl, T, NULL);

      nir_store_var(&b, state.vertices[i], zero, 0x1);
      nir_store_var(&b, state.first_vertex[i], zero, 0x1);
      nir_store_var(&b, state.xfb_count[i], zero, 0x1);
   }

   state.indices = nir_local_variable_create(impl, T, NULL);
   nir_store_var(&b, state.indices, zero, 0x1);

   /* Make sure all the primitives are ended at the end of the shader. */
   b.cursor = nir_after_impl(impl);

   u_foreach_bit(stream, shader->info.gs.active_stream_mask) {
      nir_end_primitive(&b, stream);
   }

   nir_shader_intrinsics_pass(shader, rewrite_intrinsics,
                              nir_metadata_control_flow, &state);

   b.cursor = nir_after_impl(impl);

   if (shader->info.gs.output_primitive == MESA_PRIM_POINTS) {
      u_foreach_bit(stream, shader->info.gs.active_stream_mask) {
         emit_primitive(&b, &state, stream);
      }
   }

   /* 一个图元都没发出的调用不补 dummy 图元：应用的内存写在主 GS 里执行（见
    * strip_rast_app_writes），主 GS 对每次调用都执行一遍，与发出多少图元无关。 */

   /* Report the counts */
   for (unsigned stream = 0; stream < NIR_MAX_XFB_STREAMS; ++stream) {
      nir_set_vertex_and_primitive_count(
         &b, nir_imm_int(&b, 0), nir_load_var(&b, state.indices),
         nir_load_var(&b, state.xfb_count[stream]), stream);
   }

   return nir_progress(true, impl, nir_metadata_none);
}

struct lower_gs_state {
   int static_count[POLY_MAX_VERTEX_STREAMS];

   /* The index of each counter in the count buffer, or -1 if it's not in the
    * count buffer.
    *
    * Invariant: info->count_words == sum(count_index[i] >= 0).
    */
   int count_index[POLY_MAX_VERTEX_STREAMS];

   struct poly_gs_info *info;
};

/* Helpers for loading from the vertex state buffer */
static nir_def *
load_vertex_param_offset(nir_builder *b, uint32_t offset, uint8_t bytes)
{
   nir_def *base = nir_load_vertex_param_buffer_poly(b);
   nir_def *addr = nir_iadd_imm(b, base, offset);

   assert((offset % bytes) == 0 && "must be naturally aligned");

   return nir_load_global_constant(b, 1, bytes * 8, addr);
}

#define load_vertex_param(b, field)                                            \
   load_vertex_param_offset(                                                   \
      b, offsetof(struct poly_vertex_params, field),                           \
      sizeof(((struct poly_vertex_params *)0)->field))

/* Helpers for loading from the geometry state buffer */
static nir_def *
load_geometry_param_offset(nir_builder *b, uint32_t offset, uint8_t bytes)
{
   nir_def *base = nir_load_geometry_param_buffer_poly(b);
   nir_def *addr = nir_iadd_imm(b, base, offset);

   assert((offset % bytes) == 0 && "must be naturally aligned");

   return nir_load_global_constant(b, 1, bytes * 8, addr);
}

/* rk3588gpu-win：几何参数的 64 位字段（设备地址）。 */
static nir_def *
load_geometry_param64(nir_builder *b, uint32_t offset)
{
   nir_def *base = nir_load_geometry_param_buffer_poly(b);
   nir_def *addr = nir_iadd_imm(b, base, offset);

   assert((offset % 8) == 0 && "must be 8-byte aligned");

   return nir_load_global_constant(b, 1, 64, addr, .align_mul = 8);
}

#define load_geometry_param(b, field)                                          \
   load_geometry_param_offset(                                                 \
      b, offsetof(struct poly_geometry_params, field),                         \
      sizeof(((struct poly_geometry_params *)0)->field))

/* Helpers for lowering I/O to variables */
struct lower_output_to_var_state {
   nir_variable *outputs[NUM_TOTAL_VARYING_SLOTS];
};

static void
lower_store_to_var(nir_builder *b, nir_intrinsic_instr *intr,
                   struct lower_output_to_var_state *state)
{
   b->cursor = nir_instr_remove(&intr->instr);
   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   unsigned component = nir_intrinsic_component(intr);
   nir_def *value = intr->src[0].ssa;

   assert(nir_src_is_const(intr->src[1]) && "no indirect outputs");
   assert(nir_intrinsic_write_mask(intr) == nir_component_mask(1) &&
          "should be scalarized");

   nir_variable *var =
      state->outputs[sem.location + nir_src_as_uint(intr->src[1])];
   if (!var) {
      assert(sem.location == VARYING_SLOT_PSIZ &&
             "otherwise in outputs_written");
      return;
   }

   unsigned nr_components = glsl_get_components(glsl_without_array(var->type));
   assert(component < nr_components);

   /* Turn it into a vec4 write like NIR expects */
   value = nir_vector_insert_imm(b, nir_undef(b, nr_components, 32), value,
                                 component);

   nir_store_var(b, var, value, BITFIELD_BIT(component));
}

/*
 * Geometry shader invocations are compute-like:
 *
 * (primitive ID, instance ID, 1)
 */
static nir_def *
load_primitive_id(nir_builder *b)
{
   return nir_channel(b, nir_load_global_invocation_id(b, 32), 0);
}

/* 实例号。instances 是逻辑实例数（poly_geometry_params::grid[1]），由调用点给出：
 * 需要从几何参数缓冲取数的调用点传 load_geometry_param(b, grid[1])，实例号本身
 * 用不上的调用点传 0，避免在细分链这类没有几何参数缓冲的绘制里留下它的读取。
 *
 * 实例数超过派发网格的上限时，y、z 两维拼回实例号（poly_wg_unfold_y 的逆）；不超过
 * 上限时网格的 z 维是 1，实例号就是全局调用号的 y，与折法引入之前逐位相同，这时
 * 不读工作组号的 z。几何各段的工作组是 64×1×1，全局调用号的 y 就是工作组号的 y。
 */
static nir_def *
load_instance_id(nir_builder *b, nir_def *instances)
{
   nir_def *id = nir_channel(b, nir_load_global_invocation_id(b, 32), 1);
   nir_def *wg = nir_load_workgroup_id(b);
   nir_def *folded =
      nir_iadd(b, id,
               nir_imul_imm(b, nir_channel(b, wg, 2), POLY_WG_COUNT_MAX));

   return nir_bcsel(b, nir_ult(b, nir_imm_int(b, POLY_WG_COUNT_MAX), instances),
                    folded, id);
}

/* 挡掉派发网格折实例数上限时最后一层多出来的工作组：实例号不小于实例数时整段
 * 返回。计数段与主段都要挡，否则多出来的调用会多写一份计数或输出图元。
 */
static void
guard_gs_instances(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_cf_list body;

   nir_cf_extract(&body, nir_before_impl(impl), nir_after_impl(impl));

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *instances = load_geometry_param(&b, grid[1]);

   nir_push_if(&b, nir_ult(&b, load_instance_id(&b, instances), instances));
   b.cursor = nir_cf_reinsert(&body, b.cursor);
   nir_pop_if(&b, NULL);

   nir_progress(true, impl, nir_metadata_none);
}

/* Geometry shaders use software input assembly. The software vertex shader
 * is invoked for each index, and the geometry shader applies the topology. This
 * helper applies the topology.
 */
static nir_def *
vertex_id_for_topology_class(nir_builder *b, nir_def *vert, enum mesa_prim cls)
{
   nir_def *prim = nir_load_primitive_id(b);
   nir_def *flatshade_first = nir_ieq_imm(b, nir_load_provoking_last(b), 0);
   nir_def *nr = load_geometry_param(b, grid[0]);
   nir_def *topology = nir_load_input_topology_poly(b);

   switch (cls) {
   case MESA_PRIM_POINTS:
      return prim;

   case MESA_PRIM_LINES:
      return poly_vertex_id_for_line_class(b, topology, prim, vert, nr);

   case MESA_PRIM_TRIANGLES:
      return poly_vertex_id_for_tri_class(b, topology, prim, vert,
                                          flatshade_first);

   case MESA_PRIM_LINES_ADJACENCY:
      return poly_vertex_id_for_line_adj_class(b, topology, prim, vert);

   case MESA_PRIM_TRIANGLES_ADJACENCY:
      return poly_vertex_id_for_tri_adj_class(b, topology, prim, vert, nr,
                                              flatshade_first);

   case MESA_PRIM_PATCHES:
      /* rk3588gpu-win：未细分的补丁作几何段输入（D3D11.3 功能规范 11.8.1.1）。每个
       * 补丁是连续的 vertices_in 个控制点，与列表图元同一取法；控制点数在编译
       * 时已知（几何着色器声明的输入补丁大小），绘制的补丁控制点数由调用方保证
       * 相同。 */
      return nir_iadd(b, nir_imul_imm(b, prim, b->shader->info.gs.vertices_in),
                      vert);

   default:
      UNREACHABLE("invalid topology class");
   }
}

nir_def *
poly_load_per_vertex_input(nir_builder *b, nir_intrinsic_instr *intr,
                           nir_def *vertex)
{
   assert(intr->intrinsic == nir_intrinsic_load_per_vertex_input);
   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

   nir_def *location = nir_iadd_imm(b, intr->src[1].ssa, sem.location);
   nir_def *addr;

   nir_def *vp = nir_load_vertex_param_buffer_poly(b);

   nir_def *input_mask;
   if (b->shader->info.stage == MESA_SHADER_GEOMETRY) {
      /* GS may be preceded by VS or TES so specified as param */
      input_mask = poly_vertex_outputs(b, vp);
   } else {
      assert(b->shader->info.stage == MESA_SHADER_TESS_CTRL);

      /* TCS always preceded by VS so we use the VS state directly */
      input_mask = nir_load_vs_outputs_poly(b);
   }

   addr = poly_vertex_output_address(b, vp, input_mask, vertex, location);

   addr = nir_iadd_imm(b, addr, 4 * nir_intrinsic_component(intr));

   return nir_load_global_constant(b, intr->def.num_components,
                                   intr->def.bit_size, addr, .align_mul = 4);
}

/* 细分之后图元号是补丁号：前一段是域段时，域段把补丁号写在
 * VARYING_SLOT_PRIMITIVE_ID 这条输出里（poly_nir_lower_tes 的软件变体路径），把
 * 应用的 gl_PrimitiveIDIn（load_primitive_id）换成读这一个输入的首顶点，随后的
 * lower_gs_inputs 按输入图元的拓扑类算出首顶点在顶点输出缓冲里的位置。整段读同一
 * 个补丁号，与应用在细分管线的几何段里读 gl_PrimitiveIDIn 的语义一致。 */
static bool
load_tes_primitive_id(nir_builder *b, nir_intrinsic_instr *intr, void *_)
{
   if (intr->intrinsic != nir_intrinsic_load_primitive_id)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *id = nir_load_per_vertex_input(
      b, 1, 32, nir_imm_int(b, 0), nir_imm_int(b, 0),
      .dest_type = nir_type_uint32,
      .io_semantics.location = VARYING_SLOT_PRIMITIVE_ID,
      .io_semantics.num_slots = 1);
   nir_def_replace(&intr->def, id);
   return true;
}

static bool
lower_gs_inputs(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_per_vertex_input)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   /* Calculate the vertex ID we're pulling, based on the topology class */
   nir_def *vert_in_prim = intr->src[0].ssa;
   nir_def *vertex = vertex_id_for_topology_class(
      b, vert_in_prim, b->shader->info.gs.input_primitive);

   nir_def *verts = load_vertex_param(b, grid[0]);
   nir_def *unrolled =
      nir_iadd(b, nir_imul(b, nir_load_instance_id(b), verts), vertex);

   nir_def *val = poly_load_per_vertex_input(b, intr, unrolled);
   nir_def_replace(&intr->def, val);
   return true;
}

/*
 * Unrolled ID is the index of the primitive in the count buffer, given as
 * (instance ID * # vertices/instance) + vertex ID
 */
static nir_def *
calc_unrolled_id(nir_builder *b)
{
   return nir_iadd(
      b, nir_imul(b, load_instance_id(b, load_geometry_param(b, grid[1])),
                  load_geometry_param(b, grid[0])),
      load_primitive_id(b));
}

static unsigned
output_vertex_id_pot_stride(const nir_shader *gs)
{
   return util_next_power_of_two(gs->info.gs.vertices_out);
}

/* Variant of calc_unrolled_id that uses a power-of-two stride for indices. This
 * is sparser (acceptable for index buffer values, not for count buffer
 * indices). It has the nice property of being cheap to invert, unlike
 * calc_unrolled_id. So, we use calc_unrolled_id for count buffers and
 * calc_unrolled_index_id for index values.
 *
 * This also multiplies by the appropriate stride to calculate the final index
 * base value.
 */
static nir_def *
calc_unrolled_index_id(nir_builder *b)
{
   /* We know this is a dynamic topology and hence indexed */
   unsigned vertex_stride = output_vertex_id_pot_stride(b->shader);
   nir_def *primitives_log2 = load_geometry_param(b, primitives_log2);

   nir_def *instance = nir_ishl(
      b, load_instance_id(b, load_geometry_param(b, grid[1])), primitives_log2);
   nir_def *prim = nir_iadd(b, instance, load_primitive_id(b));

   return nir_imul_imm(b, prim, vertex_stride);
}

static void
write_xfb_counts(nir_builder *b, nir_intrinsic_instr *intr,
                 struct lower_gs_state *state)
{
   unsigned stream = nir_intrinsic_stream_id(intr);
   if (state->count_index[stream] < 0)
      return;

   /* Store each required counter */
   nir_def *id =
      state->info->prefix_sum ? calc_unrolled_id(b) : nir_imm_int(b, 0);

   nir_def *addr =
      poly_load_xfb_count_address(b, nir_load_geometry_param_buffer_poly(b),
                                  nir_imm_int(b, state->count_index[stream]),
                                  nir_imm_int(b, state->info->count_words), id);

   if (state->info->prefix_sum) {
      nir_store_global(b, intr->src[2].ssa, addr);
   } else {
      nir_global_atomic(b, 32, addr, intr->src[2].ssa,
                        .atomic_op = nir_atomic_op_iadd);
   }
}

static void strip_app_side_effects(nir_shader *shader);

/* count 段不用的指令：输出与发出图元是给主 GS 与 rast 段的。与数量写分成两遍做，
 * 中间去掉应用的内存写，见 create_geometry_count_shader。 */
static bool
strip_gs_count_outputs(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_store_output:
   case nir_intrinsic_select_vertex_poly:
   case nir_intrinsic_emit_primitive_poly:
      /* These are for the main shader, just remove them */
      nir_instr_remove(&intr->instr);
      return true;

   default:
      return false;
   }
}

static bool
lower_gs_count_instr(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_set_vertex_and_primitive_count)
      return false;

   b->cursor = nir_instr_remove(&intr->instr);
   write_xfb_counts(b, intr, data);
   return true;
}

static bool
lower_id(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   nir_def *id;
   if (intr->intrinsic == nir_intrinsic_load_primitive_id)
      id = load_primitive_id(b);
   else if (intr->intrinsic == nir_intrinsic_load_instance_id)
      id = load_instance_id(b, load_geometry_param(b, grid[1]));
   else if (intr->intrinsic == nir_intrinsic_load_flat_mask)
      id = load_geometry_param(b, flat_outputs);
   else if (intr->intrinsic == nir_intrinsic_load_input_topology_poly)
      id = load_geometry_param(b, input_topology);
   else
      return false;

   nir_def_replace(&intr->def, id);
   return true;
}

/*
 * Create a "Geometry count" shader. This is a stripped down geometry shader
 * that just write its number of emitted vertices / primitives / transform
 * feedback primitives to a count buffer. That count buffer will be prefix
 * summed prior to running the real geometry shader. This is skipped if the
 * counts are statically known.
 */
static nir_shader *
create_geometry_count_shader(nir_shader *gs, struct lower_gs_state *state)
{
   /* Don't muck up the original shader */
   nir_shader *shader = nir_shader_clone(NULL, gs);

   if (shader->info.name) {
      shader->info.name =
         ralloc_asprintf(shader, "%s_count", shader->info.name);
   } else {
      shader->info.name = "count";
   }

   NIR_PASS(_, shader, nir_shader_intrinsics_pass, strip_gs_count_outputs,
            nir_metadata_control_flow, NULL);

   /* count 段是几何着色器的又一遍执行，应用的内存写不能在这里再生效一次。要在生成
    * 数量写之前去掉：数量写是 store_global 与 global_atomic，与应用经缓冲设备地址
    * 写出的同名指令在生成之后分不开。先去掉输出，是为了让只被输出用到的原子结果也
    * 算没有使用者。 */
   strip_app_side_effects(shader);

   NIR_PASS(_, shader, nir_shader_intrinsics_pass, lower_gs_count_instr,
            nir_metadata_control_flow, state);

   NIR_PASS(_, shader, nir_shader_intrinsics_pass, lower_id,
            nir_metadata_control_flow, NULL);

   guard_gs_instances(shader);

   return shader;
}

struct lower_gs_rast_state {
   nir_def *raw_instance_id;
   nir_def *instance_id, *primitive_id, *output_id, *stream;
   struct lower_output_to_var_state outputs;
   struct lower_output_to_var_state selected;
   bool points;

   nir_variable *output_strip_length, *output_strip_base, *id_in_strip;

   /* 这个 output_id 是否落在本调用发出的某条条带里（点输出为点表里）。
    * 条带基 / 长度 / 条带内序号在没落进条带时是未定义值，不能拿来判断。 */
   nir_variable *in_emitted_prim;

   /* rk3588gpu-win：按图元展开时每个图元的 rast 顶点数，0 表示不展开（poly_gs_info 的
    * rast_expand_vertices）。展开时 output_id 是当前角的输出顶点号，selected 是
    * 当前角的值。 */
   unsigned expand_vertices;

   /* rk3588gpu-win：当前角号 k（rast 顶点号 v = 图元号 × n + k）。展开时用于选单位向量。 */
   nir_def *expand_corner;

   /* rk3588gpu-win：按顶点读的 varying 槽非空时，另存第 2、3 个角的输出值（槽 i 的第
    * 2、3 份）。三个角写同一组值，所以每个 rast 顶点写的三份都来自这里与
    * selected。 */
   bool has_copies;
   nir_def *copy_value[2], *copy_stream[2];
   struct lower_output_to_var_state copy1, copy2;

   /* rk3588gpu-win：本图元是否存在（动态形状的索引缓冲里可能没有这个图元）；当前角是
    * 否是它那个输出顶点的唯一一次（流输出写的去重：条带里相邻图元共用顶点，
    * 展开后每个顶点会被 2～3 个角写到，只写一次）。 */
   nir_def *expand_alive, *expand_unique;
};

/* 把一个输出集合里的值按"发出顶点号等于 value 且流号等于 stream"选进另一个集合。
 * 两者都是 output slot 的临时变量，逐条 store 的是选中的值。 */
static void
select_output_set(nir_builder *b, nir_intrinsic_instr *intr, nir_def *value,
                  nir_def *stream, struct lower_output_to_var_state *outputs,
                  struct lower_output_to_var_state *selected)
{
   nir_def *us = nir_ieq(b, intr->src[0].ssa, value);
   us = nir_iand(b, us,
                 nir_ieq(b, stream, nir_imm_int(b, nir_intrinsic_stream_id(intr))));

   u_foreach_bit64(slot, b->shader->info.outputs_written) {
      nir_def *orig = nir_load_var(b, selected->outputs[slot]);
      nir_def *data = nir_load_var(b, outputs->outputs[slot]);

      nir_def *sel = nir_bcsel(b, us, data, orig);

      nir_store_var(b, selected->outputs[slot], sel,
                    nir_component_mask(sel->num_components));
   }
}

static void
select_rast_output(nir_builder *b, nir_intrinsic_instr *intr,
                   struct lower_gs_rast_state *state)
{
   b->cursor = nir_instr_remove(&intr->instr);

   select_output_set(b, intr, state->output_id, state->stream, &state->outputs,
                     &state->selected);

   if (!state->has_copies)
      return;

   select_output_set(b, intr, state->copy_value[0], state->copy_stream[0],
                     &state->outputs, &state->copy1);
   select_output_set(b, intr, state->copy_value[1], state->copy_stream[1],
                     &state->outputs, &state->copy2);
}

static bool
lower_to_gs_rast(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct lower_gs_rast_state *state = data;

   switch (intr->intrinsic) {
   case nir_intrinsic_store_output:
      lower_store_to_var(b, intr, &state->outputs);
      return true;

   case nir_intrinsic_select_vertex_poly:
      select_rast_output(b, intr, state);
      return true;

   case nir_intrinsic_load_primitive_id:
      nir_def_replace(&intr->def, state->primitive_id);
      return true;

   case nir_intrinsic_load_instance_id:
      /* Don't lower recursively */
      if (state->raw_instance_id == &intr->def)
         return false;

      nir_def_replace(&intr->def, state->instance_id);
      return true;

   case nir_intrinsic_load_flat_mask:
   case nir_intrinsic_load_provoking_last:
   case nir_intrinsic_load_input_topology_poly: {
      /* Lowering the same in both GS variants */
      return lower_id(b, intr, NULL);
   }

   case nir_intrinsic_emit_primitive_poly: {
      b->cursor = nir_before_instr(&intr->instr);
      nir_def *id = state->output_id;

      nir_def *first_id = intr->src[1].ssa;
      nir_def *length = intr->src[2].ssa;
      nir_def *base = intr->src[3].ssa;
      nir_def *id_in_strip = nir_isub(b, id, first_id);

      nir_def *us = nir_ult(b, id, nir_iadd(b, first_id, length));
      us = nir_iand(b, us, nir_uge(b, id, first_id));
      us = nir_iand(
         b, us, nir_ieq_imm(b, state->stream, nir_intrinsic_stream_id(intr)));

      /* 记下这个 output_id 属于本调用发出的图元。rast 也会为索引缓冲之外的
       * 顶点跑（IDVS 的 fence 顶点），那些顶点在这里恒为 0。 */
      nir_def *orig = nir_load_var(b, state->in_emitted_prim);
      nir_def *marked = nir_bcsel(b, us, nir_imm_int(b, 1), orig);
      nir_store_var(b, state->in_emitted_prim, marked, nir_component_mask(1));

      orig = nir_load_var(b, state->output_strip_length);
      nir_def *value = nir_bcsel(b, us, length, orig);
      nir_store_var(b, state->output_strip_length, value,
                    nir_component_mask(1));

      orig = nir_load_var(b, state->output_strip_base);
      value = nir_bcsel(b, us, base, orig);
      nir_store_var(b, state->output_strip_base, value, nir_component_mask(1));

      orig = nir_load_var(b, state->id_in_strip);
      value = nir_bcsel(b, us, id_in_strip, orig);
      nir_store_var(b, state->id_in_strip, value, nir_component_mask(1));

      nir_instr_remove(&intr->instr);
      return true;
   }

   case nir_intrinsic_set_vertex_and_primitive_count:
      nir_instr_remove(&intr->instr);
      return true;

   default:
      return false;
   }
}

/* 原子操作。count 段里结果被用到的原子不能整条删掉：删了结果就没人算，见
 * strip_app_side_effect。
 *
 * 带 deref 的几种也要算：驱动一般先把描述符写降成 store_global / global_atomic 再
 * 交给 poly，但离线单测与直接调 poly 的地方给的是 deref 形式。
 */
static bool
is_atomic_op(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_deref_atomic:
   case nir_intrinsic_deref_atomic_swap:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
   case nir_intrinsic_global_atomic:
   case nir_intrinsic_global_atomic_swap:
   case nir_intrinsic_image_atomic:
   case nir_intrinsic_image_atomic_swap:
   case nir_intrinsic_image_deref_atomic:
   case nir_intrinsic_image_deref_atomic_swap:
   case nir_intrinsic_bindless_image_atomic:
   case nir_intrinsic_bindless_image_atomic_swap:
      return true;

   default:
      return false;
   }
}

/*
 * 去掉 count 段里的一条应用内存写。count 段是同一个几何着色器的又一遍执行，只用来数
 * 每次调用发出多少顶点与图元；应用的内存写在主 GS 里执行（见 strip_rast_app_writes），
 * count 段里的要去掉，否则派发 count 段的绘制里这些写多执行一遍。
 *
 * 判据是"写外部内存"（nir_intrinsic_writes_external_memory），与 rast 段去写
 * （strip_rast_app_writes）用的是同一个，不按指令逐个列：存储缓冲写在不同驱动里是
 * store_ssbo、store_global 或 store_deref，列漏一种，那一种写就留在段里多执行一遍，
 * 控制它的原子也因结果仍被用到而留下。
 *
 * - 有结果的（原子）：只在结果没有使用者时删。结果仍被用到的原子删不得，例如结果
 *   决定发出几个顶点：删了数量就算不出。它在 count 段里多执行一遍，是这种拆法的限制。
 * - 没有结果的（存储、图像写）：一律删。
 *
 * poly 自己的数量写（store_global 或 global_atomic）不靠指令种类区分，靠次序：应用的
 * 写在 poly 生成数量写之前去掉。
 */
static bool
strip_app_side_effect(nir_builder *b, nir_intrinsic_instr *intr,
                      UNUSED void *data)
{
   if (!nir_intrinsic_writes_external_memory(intr) &&
       !is_atomic_op(intr->intrinsic) &&
       intr->intrinsic != nir_intrinsic_fence_pbe_to_tex_agx)
      return false;

   if (nir_intrinsic_infos[intr->intrinsic].has_dest &&
       !list_is_empty(&intr->def.uses))
      return false;

   nir_instr_remove(&intr->instr);
   return true;
}

/* 反复去掉应用的内存写与随之没用的代码，直到不再变化。写删掉之后，它所在的分支可能
 * 只剩两边取值相同的 phi：nir_opt_dead_cf 不删带 phi 的空分支，所以先用
 * nir_opt_remove_phis 把这种 phi 换成它的取值。分支删掉之后，控制它的原子才成为结果
 * 没有使用者的原子，下一轮删掉。 */
static void
strip_app_side_effects(nir_shader *shader)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, shader, nir_shader_intrinsics_pass,
               strip_app_side_effect, nir_metadata_control_flow, NULL);

      NIR_PASS(progress, shader, nir_opt_dce);
      NIR_PASS(progress, shader, nir_opt_remove_phis);
      NIR_PASS(progress, shader, nir_opt_dead_cf);
   } while (progress);
}

/*
 * rk3588gpu-win: rast 段里不留应用的内存写（存储缓冲写、图像写、原子，含结果被用到的
 * 原子）。应用的这几类写只在主 GS 里执行：主 GS 是计算作业，每次调用恰好执行一遍，
 * 与发出多少图元无关。rast 段是 IDVS 的位置段，写放在这里会重复，原因有两条：
 *
 * - rast 为每个输出顶点重新执行一遍几何着色器；
 * - 更高优先级的组并发执行时，GPU 可能把正在执行的 IDVS 从第一个图元起整次重新
 *   执行，次数由 GPU 决定、没有上限，rast 里的任何写都可能因此多执行若干遍。
 *
 * 结果被用到的原子，调用方打开 poly_gs_debug::forward_atomic_results 时已经由
 * forward_results_rast 换成从转交区读回主 GS 那一遍的返回值，这里见不到。
 * 选项没有打开时（或者结果不是 32、64 位标量），把结果换成 0：
 *
 * - 结果只流进本调用自己的写时（例如 `int i = atomicAdd(count, 1); buf[i] = ...;`），
 *   那些写也已去掉，这个 0 没有读者。
 * - 结果流进输出或决定发出几个顶点时，rast 看到的是 0，与主 GS 里原子的真实返回值
 *   不同。
 *
 * 要在生成流输出写之前调用：流输出写由 poly 生成，同样是 store_global，生成之后与
 * 应用的写分不开。没有内存写的几何着色器在这里没有指令可改，rast 的 NIR 不变。
 */
static bool
strip_rast_app_write(nir_builder *b, nir_intrinsic_instr *intr,
                     UNUSED void *data)
{
   if (!nir_intrinsic_writes_external_memory(intr))
      return false;

   if (nir_intrinsic_infos[intr->intrinsic].has_dest) {
      b->cursor = nir_before_instr(&intr->instr);
      nir_def_replace(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                               intr->def.bit_size));
   } else {
      nir_instr_remove(&intr->instr);
   }

   return true;
}

static void
strip_rast_app_writes(nir_shader *shader)
{
   nir_shader_intrinsics_pass(shader, strip_rast_app_write,
                              nir_metadata_control_flow, NULL);
}

/*
 * rk3588gpu-win：原子返回值的转交。
 *
 * 应用的原子只在主 GS 里执行（见 strip_rast_app_writes）。结果被用到的原子，其返回
 * 值常常流进输出（例如 `out_v = atomicAdd(counter, 1);`）；rast 段为每个输出顶点
 * 重新执行几何着色器、算输出，却不能再执行这个原子。所以主 GS 在原子之后把返回值
 * 写进转交区，rast 段在同一位置把原子换成从转交区读回的值：输出与内存里的计数来自
 * 同一次原子，每次调用的原子仍然只执行一遍。rast 被 GPU 整次重新执行时只是多读几次，
 * 结果不变。
 *
 * 转交区按调用分段，第 unrolled 次调用（calc_unrolled_id，主 GS 与 rast 算法相同）
 * 占 atomic_result_words 个字。段内的位置由一个随执行递增的序号给出：每执行一条
 * 转交的原子，序号加上它占的字数（32 位结果 1 个字，64 位 2 个字）。主 GS 与 rast
 * 是同一份 NIR 的两个副本，读到同一组返回值之后走同一条控制流，所以第 k 次执行的原子
 * 在两边取得同一个序号；循环里的原子每转一次占一个新位置。控制流还取决于本调用读到
 * 的存储缓冲内容时，两边可能读到不同的内容（中间有别的调用写过），序号会错开，这是
 * 把几何着色器拆成两遍执行的限制。
 *
 * 地址不合法时不转交：主 GS 不写，rast 取 0。不合法指转交区放不下（heap 剩余空间
 * 不够，或 bottom 带了溢出位）、调用号不在网格内（IDVS 为条带多执行的 fence 顶点、
 * 动态形状索引缓冲里的填充槽），或序号超出每次调用的字数（循环转的次数超过
 * POLY_GS_ATOMIC_RESULT_LOOP_CALLS）。
 *
 * 结果取决于通道组成的子组运算（is_forwarded_lane_op）按同一方法转交：主 GS 是
 * 64×1×1 工作组的计算作业，rast 是 IDVS 的位置段，同一次调用在两边落在不同的子组、
 * 不同的通道上，rast 重算出的 ballot、reduce、通道号等与主 GS 不同。子组运算与原子
 * 按指令次序共用一个序号，字数相加；每条占 num_components × (64 位 ? 2 : 1) 个字，
 * 布尔与 8、16 位的结果按 32 位存。
 *
 * count 段不转交：count 段与主 GS 用同一个工作组形状（PanVK 与 gallium 两个驱动都
 * 把两段按同一个宽度降成计算，按同一个网格派发）、同一套调用号（全局调用号的 x 是
 * 图元号，y 与工作组号的 z 拼成实例号，calc_unrolled_id）、同一组越界挡板，count 段
 * 又是主 GS 去掉输出与内存写之后的副本，所以第 k 次调用在两段落在同一个子组的同一个
 * 通道上，子组运算的结果相同，count 段自己算出的数量与主 GS 一致。
 */

/* 循环里的一条原子按最多执行这么多次留位置。几何着色器实例化（invocations，最多
 * 32）在 poly 里是一个循环，没展开时每份实例各执行一遍。 */
#define POLY_GS_ATOMIC_RESULT_LOOP_CALLS 32

/* 每次调用占的字数上限（原子与子组运算合计），避免大循环把转交区撑得过大。超出
 * 部分的结果取 0。 */
#define POLY_GS_ATOMIC_RESULT_MAX_WORDS 1024

static bool
is_forwarded_atomic(nir_intrinsic_instr *intr)
{
   return nir_intrinsic_writes_external_memory(intr) &&
          nir_intrinsic_infos[intr->intrinsic].has_dest &&
          intr->def.num_components == 1 &&
          (intr->def.bit_size == 32 || intr->def.bit_size == 64) &&
          !list_is_empty(&intr->def.uses);
}

/* 结果取决于通道组成的子组运算：带 NIR_INTRINSIC_SUBGROUP 语义的指令（ballot、
 * read_invocation、read_first_invocation、elect、vote_*、shuffle*、reduce、
 * inclusive_scan、exclusive_scan、quad_* 等），以及读通道号、子组掩码、子组号与
 * 子组个数的系统值。load_subgroup_size 是常量，不算。
 *
 * 这个集合必须与 PanVK 的 panvk_intrinsic_is_lane_dependent
 * （src/panfrost/vulkan/panvk_vs_sidefx.h）相同：那边据此让顶点与域着色器的子组
 * 运算走计算，这边据此转交几何着色器的子组结果。poly 由 Vulkan 与 gallium 两个驱动
 * 共用，不能包含 PanVK 的头文件，所以两处各写一份；改一处时另一处同样改。
 * poly 拿到的几何着色器已经做过 nir_lower_system_values，系统值都是 intrinsic，
 * 不必再认系统值变量的 load_deref。 */
static bool
is_lane_dependent_op(const nir_intrinsic_instr *intr)
{
   if (nir_intrinsic_has_semantic(intr, NIR_INTRINSIC_SUBGROUP))
      return true;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_subgroup_invocation:
   case nir_intrinsic_load_subgroup_eq_mask:
   case nir_intrinsic_load_subgroup_ge_mask:
   case nir_intrinsic_load_subgroup_gt_mask:
   case nir_intrinsic_load_subgroup_le_mask:
   case nir_intrinsic_load_subgroup_lt_mask:
   case nir_intrinsic_load_subgroup_id:
   case nir_intrinsic_load_num_subgroups:
      return true;
   default:
      return false;
   }
}

static bool
is_forwarded_lane_op(nir_intrinsic_instr *intr)
{
   return is_lane_dependent_op(intr) &&
          nir_intrinsic_infos[intr->intrinsic].has_dest &&
          !list_is_empty(&intr->def.uses);
}

/* rk3588gpu-win：外部内存读的转交。
 *
 * rast 段重跑几何着色器时，应用的内存写已经去掉（strip_rast_app_writes），读却还在：
 * `counter += S_SSB.value++` 这类「读旧值再写」在 rast 里读到的是主 GS 写过的值（旧值
 * 加一），同一个表达式在 rast 算出的输出与主 GS 不一致。KHR-GL46.geometry_shader.api.
 * max_shader_storage_blocks 就是这样：32 个存储缓冲的旧值之和应为 528，rast 读到
 * 递增后的值算出 560，流输出的 gl_Position.x 错。
 *
 * 读由主 GS 把结果写进转交区、rast 换成从转交区读回，与原子结果走同一个区、同一个
 * 序号：主 GS 的读发生在它自己的写之前，值就是应用语义里的值；rast 不再读外部内存。
 * 只读的常量（UBO、推常量、load_global_constant）不转交：它们不会被应用的写改变。
 * 这是「只在主 GS 里执行外部内存访问」的同一原则的另一半，代价是每次调用的转交区
 * 字数加上每条被用到的读的位宽和。 */
static bool
is_forwarded_load(nir_intrinsic_instr *intr)
{
   if (!nir_intrinsic_infos[intr->intrinsic].has_dest ||
       intr->def.num_components == 0 ||
       list_is_empty(&intr->def.uses))
      return false;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_global:
   case nir_intrinsic_load_global_2x32:
   case nir_intrinsic_load_global_bounded:
   case nir_intrinsic_load_global_amd:
   case nir_intrinsic_load_global_etna:
   case nir_intrinsic_load_global_ir3:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_load_ssbo_ir3:
   case nir_intrinsic_load_buffer_amd:
   case nir_intrinsic_image_load:
   case nir_intrinsic_image_deref_load:
   case nir_intrinsic_bindless_image_load:
      return true;

   case nir_intrinsic_load_deref: {
      nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
      return deref != NULL &&
             nir_deref_mode_may_be(deref,
                                   nir_var_mem_ssbo | nir_var_mem_global);
   }

   default:
      return false;
   }
}

static bool
is_forwarded_result(nir_intrinsic_instr *intr)
{
   return is_forwarded_atomic(intr) || is_forwarded_lane_op(intr) ||
          is_forwarded_load(intr);
}

/* 转交区里存一个结果用的位宽：64 位按 64 位存，其余（布尔、8、16、32 位）按 32 位
 * 存。 */
static unsigned
forwarded_bit_size(const nir_def *def)
{
   return def->bit_size == 64 ? 64 : 32;
}

/* 一个结果在转交区里占的 32 位字数。 */
static unsigned
forwarded_words(const nir_def *def)
{
   return def->num_components * (forwarded_bit_size(def) / 32);
}

/* 主 GS：把结果换成存进转交区的位宽。32、64 位原样存，原子的写法因此与只转交原子
 * 时逐字相同。 */
static nir_def *
forwarded_widen(nir_builder *b, nir_def *def)
{
   if (def->bit_size == 1)
      return nir_b2i32(b, def);
   if (def->bit_size < 32)
      return nir_u2u32(b, def);
   return def;
}

/* rast：读回的值换回原来的位宽。 */
static nir_def *
forwarded_narrow(nir_builder *b, nir_def *value, unsigned bit_size)
{
   if (bit_size == 1)
      return nir_ine_imm(b, value, 0);
   if (bit_size < 32)
      return nir_u2uN(b, value, bit_size);
   return value;
}

static bool
instr_in_loop(nir_instr *instr)
{
   for (nir_cf_node *n = &instr->block->cf_node; n != NULL; n = n->parent) {
      if (n->type == nir_cf_node_loop)
         return true;
   }

   return false;
}

/* 按指令次序收集要转交的结果（原子与子组运算）。插指令会拆块，先收集再改。 */
static void
collect_forwarded_results(nir_shader *s, struct util_dynarray *out)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (is_forwarded_result(intr))
               util_dynarray_append(out, intr);
         }
      }
   }
}

/* 每次调用在转交区里占的字数。0 表示没有要转交的结果。 */
static uint32_t
count_forwarded_result_words(nir_shader *gs)
{
   struct util_dynarray results = UTIL_DYNARRAY_INIT;
   uint32_t words = 0;

   collect_forwarded_results(gs, &results);

   util_dynarray_foreach(&results, nir_intrinsic_instr *, pintr) {
      nir_intrinsic_instr *intr = *pintr;
      unsigned n = forwarded_words(&intr->def);

      if (instr_in_loop(&intr->instr))
         n *= POLY_GS_ATOMIC_RESULT_LOOP_CALLS;

      words += n;
   }

   util_dynarray_fini(&results);

   /* 超出上限时在这里截断：超出部分 rast 读到 0，与主 GS 的结果不一致。本函数每个
    * 着色器编译时只调用一次，警告随之每次编译只写一行，写出着色器名、散列、需要的
    * 字数与上限，便于从日志查出是哪个着色器的结果被截断。 */
   if (words > POLY_GS_ATOMIC_RESULT_MAX_WORDS) {
      mesa_logw("poly GS %s (source_blake3 0x%08x): forwarded atomic/subgroup "
                "results need %u words per invocation, limit is %u; results "
                "beyond the limit read as 0 in the rasterization stage",
                gs->info.name ? gs->info.name : "(unnamed)",
                gs->info.source_blake3[0], words,
                POLY_GS_ATOMIC_RESULT_MAX_WORDS);
   }

   return MIN2(words, POLY_GS_ATOMIC_RESULT_MAX_WORDS);
}

/* 第 unrolled 次调用、序号 seq、占 words 个字的返回值在转交区里的地址。返回地址
 * 是否合法，合法的条件见上面的说明。 */
static nir_def *
atomic_result_slot(nir_builder *b, uint32_t words_per_call, nir_def *unrolled,
                   nir_def *seq, unsigned words, nir_def **addr)
{
   nir_def *heap = load_geometry_param64(
      b, offsetof(struct poly_geometry_params, atomic_results_heap));
   nir_def *base = nir_load_global_constant(
      b, 1, 64, nir_iadd_imm(b, heap, offsetof(struct poly_heap, base)),
      .align_mul = 8);
   nir_def *bottom = nir_u2u64(
      b, nir_load_global_constant(
            b, 1, 32, nir_iadd_imm(b, heap, offsetof(struct poly_heap, bottom)),
            .align_mul = 4));
   nir_def *size = nir_u2u64(
      b, nir_load_global_constant(
            b, 1, 32, nir_iadd_imm(b, heap, offsetof(struct poly_heap, size)),
            .align_mul = 4));
   nir_def *calls = load_geometry_param(b, input_primitives);

   nir_def *need =
      nir_imul_imm(b, nir_u2u64(b, calls), (uint64_t)words_per_call * 4);
   nir_def *fits = nir_uge(b, size, nir_iadd(b, bottom, need));
   nir_def *call_ok = nir_ult(b, unrolled, calls);
   nir_def *seq_ok = nir_ule_imm(b, nir_iadd_imm(b, seq, words), words_per_call);

   nir_def *index =
      nir_iadd(b, nir_imul_imm(b, nir_u2u64(b, unrolled), words_per_call),
               nir_u2u64(b, seq));
   *addr = nir_iadd(b, nir_iadd(b, base, bottom), nir_imul_imm(b, index, 4));

   return nir_iand(b, fits, nir_iand(b, call_ok, seq_ok));
}

/* 主 GS：每条要转交的原子或子组运算之后，把结果写进转交区。要在 rast 从同一份 NIR
 * 克隆之后、主 GS 再做别的改动之前调用，两边收集到的结果才是同一组。 */
static void
forward_results_main(nir_shader *gs, uint32_t words_per_call)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(gs);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_variable *seq =
      nir_local_variable_create(impl, glsl_uint_type(), "atomic_result_seq");
   struct util_dynarray results = UTIL_DYNARRAY_INIT;

   nir_store_var(&b, seq, nir_imm_int(&b, 0), 0x1);
   collect_forwarded_results(gs, &results);

   util_dynarray_foreach(&results, nir_intrinsic_instr *, pintr) {
      nir_intrinsic_instr *intr = *pintr;
      const unsigned words = forwarded_words(&intr->def);

      b.cursor = nir_after_instr(&intr->instr);

      nir_def *n = nir_load_var(&b, seq);
      nir_def *addr;
      nir_def *ok = atomic_result_slot(&b, words_per_call, calc_unrolled_id(&b),
                                       n, words, &addr);

      nir_push_if(&b, ok);
      nir_store_global(&b, forwarded_widen(&b, &intr->def), addr,
                       .align_mul = 4);
      nir_pop_if(&b, NULL);

      nir_store_var(&b, seq, nir_iadd_imm(&b, n, words), 0x1);
   }

   util_dynarray_fini(&results);
   nir_progress(true, impl, nir_metadata_none);
}

/* rast：把每条要转交的原子或子组运算换成从转交区读回的值，地址不合法时取 0。
 * unrolled 与 ids_in_grid 由 rast 解出的图元号与实例号算出，b 的光标在入口块里、
 * 原来的指令之前。 */
static void
forward_results_rast(nir_shader *s, nir_builder *b, uint32_t words_per_call,
                     nir_def *unrolled, nir_def *ids_in_grid)
{
   nir_variable *seq = nir_local_variable_create(
      b->impl, glsl_uint_type(), "atomic_result_seq");
   struct util_dynarray results = UTIL_DYNARRAY_INIT;

   nir_store_var(b, seq, nir_imm_int(b, 0), 0x1);
   collect_forwarded_results(s, &results);

   util_dynarray_foreach(&results, nir_intrinsic_instr *, pintr) {
      nir_intrinsic_instr *intr = *pintr;
      const unsigned words = forwarded_words(&intr->def);
      const unsigned comps = intr->def.num_components;
      const unsigned bits = forwarded_bit_size(&intr->def);
      nir_builder ib = nir_builder_at(nir_before_instr(&intr->instr));

      nir_def *n = nir_load_var(&ib, seq);
      nir_def *addr;
      nir_def *ok = nir_iand(
         &ib, ids_in_grid,
         atomic_result_slot(&ib, words_per_call, unrolled, n, words, &addr));

      /* 条件外的 0 要在 push_if 之前生成：nir_if_phi 必须紧接在 pop_if 之后调。 */
      nir_def *zero = nir_imm_zero(&ib, comps, bits);

      nir_push_if(&ib, ok);
      nir_def *value = nir_load_global(&ib, comps, bits, addr, .align_mul = 4);
      nir_pop_if(&ib, NULL);
      nir_def *result = forwarded_narrow(&ib, nir_if_phi(&ib, value, zero),
                                         intr->def.bit_size);

      nir_store_var(&ib, seq, nir_iadd_imm(&ib, n, words), 0x1);
      nir_def_replace(&intr->def, result);
   }

   util_dynarray_fini(&results);
}

/*
 * The stream # is encoded into the lower bits of an index. The stream
 * multiplier is the factor to multiply vertex IDs before adding the stream #.
 */
static unsigned
stream_multiplier(const nir_shader *gs)
{
   unsigned nr_streams = util_last_bit(gs->info.gs.active_stream_mask);
   return util_next_power_of_two(nr_streams);
}

/* rk3588gpu-win：流输出写追踪（RK_GS_XFB_TRACE）。每次尝试写一个流输出顶点，在
 * poly_geometry_params::xfb_trace 指向的缓冲里记一条 20 字的记录。记录下标是
 *   ((rast 顶点号 * 3 + 槽) * 4 + 副本)
 * 槽 0 为位置，1 为颜色（COL0，或在 D3D 用户态驱动的语义映射之后为 VAR0），2 为其余
 * 输出。不同 rast 顶点、槽或副本的记录不会重叠。被拒的写（新的活顶点检查拒绝它）
 * 也记一条，第 19 字置 1。
 * 头部 4 字：magic、序号（绘制前由 CPU 写入）、记录数、0。
 *
 *   第 0 字  magic
 *   第 1 字  rast 着色器运行时的索引缓冲值
 *   第 2 字  条带内输出顶点序号（由第 1 字解出）
 *   第 3 字  副本
 *   第 4 字  发出的条带内的顶点序号
 *   第 5 字  条带长度
 *   第 6 字  条带基址（此前已发出的输出图元数）
 *   第 7 字  xfb 顶点下标（地址 = 基址 + 下标 × 行距 + 输出偏移；第 19 字为 1 时无意义）
 *   第 8 字  输出槽（NIR varying 位置）
 *   第 9 字  index < xfb_verts 时为 1（这次写未被截断）
 *   第 10 字 xfb 缓冲
 *   第 11 字 实例号
 *   第 12..15 字 被写入的值，按 4 个 u32 字
 *   第 16 字 图元号
 *   第 17 字 追踪序号（由 GPU 从头部复制）
 *   第 18 字 计数缓冲用的调用号（实例 × 每实例图元数 + 图元）
 *   第 19 字 活顶点检查挡住这次写时为 1
 */
static unsigned
xfb_trace_slot_no(unsigned location)
{
   if (location == VARYING_SLOT_POS)
      return 0;

   /* D3D 用户态驱动把 COLOR0 映射到第一个泛化槽（VARYING_SLOT_VAR0），
    * 见 ShaderTGSI.c 的 TGSI_SEMANTIC_GENERIC → tgsi_to_nir。 */
   if (location == VARYING_SLOT_COL0 || location == VARYING_SLOT_VAR0)
      return 1;

   return 2;
}

static void
write_xfb_trace(nir_builder *b, const struct lower_gs_rast_state *rs,
                nir_def *raw_index, nir_def *id_in_strip,
                nir_def *strip_length, nir_def *base, unsigned copy,
                nir_def *index, nir_def *accepted, nir_def *blocked,
                nir_def *call, unsigned slot_no, unsigned slot,
                unsigned buffer, nir_variable *var)
{
   nir_def *trace_base = load_geometry_param64(
      b, offsetof(struct poly_geometry_params, xfb_trace));
   nir_def *records = load_geometry_param(b, xfb_trace_records);
   nir_def *serial =
      nir_load_global_constant(b, 1, 32, nir_iadd_imm(b, trace_base, 4),
                               .align_mul = 4);

   /* 先限顶点号，避免 raw_index * 12 在 32 位里回绕到记录区内 */
   nir_push_if(b, nir_ult_imm(b, raw_index, POLY_XFB_TRACE_IDS));
   {
      nir_def *rec = nir_iadd_imm(
         b,
         nir_imul_imm(
            b,
            nir_iadd_imm(b, nir_imul_imm(b, raw_index, POLY_XFB_TRACE_SLOTS),
                         (int)slot_no),
            POLY_XFB_TRACE_COPIES),
         copy);

      nir_push_if(b, nir_ult(b, rec, records));
      {
         nir_def *addr = nir_iadd_imm(
            b,
            nir_iadd(b, trace_base,
                     nir_imul_imm(b, nir_u2u64(b, rec),
                                  POLY_XFB_TRACE_WORDS * 4)),
            16);

         nir_def *w0[4] = {nir_imm_int(b, POLY_XFB_TRACE_MAGIC), raw_index,
                           rs->output_id, nir_imm_int(b, copy)};
         nir_store_global(b, nir_vec(b, w0, 4), addr);

         nir_def *w1[4] = {id_in_strip, strip_length, base, index};
         nir_store_global(b, nir_vec(b, w1, 4), nir_iadd_imm(b, addr, 16));

         nir_def *w2[4] = {nir_imm_int(b, slot), nir_b2iN(b, accepted, 32),
                           nir_imm_int(b, buffer), rs->instance_id};
         nir_store_global(b, nir_vec(b, w2, 4), nir_iadd_imm(b, addr, 32));

         nir_def *value = var ? nir_load_var(b, var) : nir_undef(b, 4, 32);
         value = nir_pad_vector_imm_int(b, value, 0, 4);
         nir_store_global(b, value, nir_iadd_imm(b, addr, 48));

         nir_def *w4[4] = {rs->primitive_id, serial, call,
                           nir_b2iN(b, blocked, 32)};
         nir_store_global(b, nir_vec(b, w4, 4), nir_iadd_imm(b, addr, 64));
      }
      nir_pop_if(b, NULL);
   }
   nir_pop_if(b, NULL);
}

/* rk3588gpu-win：按图元展开（poly_gs_debug 的 barycentric 或 per_vertex_slots 不为缺省）
 * 时，rast 的每个顶点是某个输出图元的一个角。这里给出这个图元的三个角：
 *
 * - value[]：三个角的索引值，与索引缓冲里的一样（含流号编码）；取顶点号与流号时
 *   除以、模流号乘数，与不展开的路径相同。
 * - unique[]：这个角是不是它那个输出顶点在条带里的第一次出现。条带里相邻图元共用
 *   顶点，展开后同一个顶点会被 2～3 个角写到，流输出写只留第一次出现的那一个角
 *   （见 poly_rast_corner_is_first）。
 * - alive：本图元是否存在。动态形状按索引缓冲判定，其余形状恒为真。
 *
 * 角与顶点的对应按 Vulkan 的次序表（primsrast.adoc 的
 * primsrast-barycentric-order-table）：三角形带的偶数图元是 (i, i+1, i+2)、奇数图元
 * 是 (i, i+2, i+1)；线与点缺的角按同一节的缺角规则取有效顶点里下标最大的一个
 * （"Reads of per-vertex values for missing vertices ... will return values from the
 * valid vertex with the highest index"）。
 */
struct rast_corners {
   nir_def *value[3];
   nir_def *unique[3];
   nir_def *alive;
};

/* 静态索引缓冲（POLY_GS_SHAPE_STATIC_INDEXED）最多这么多个图元：拓扑表 64 个条目，
 * 每图元至少一个条目。 */
#define POLY_RAST_MAX_STATIC_PRIMS 64

/* 非索引形状（静态条带、静态列表）的三个角。两个形状的索引值与位置相同。 */
static struct rast_corners
expand_unindexed_corners(nir_builder *b, const struct poly_gs_info *info,
                         unsigned n, nir_def *p)
{
   const bool list = info->shape == POLY_GS_SHAPE_STATIC_PER_INSTANCE;
   nir_def *base = list ? nir_imul_imm(b, p, n) : p;
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *one = nir_imm_int(b, 1);
   nir_def *two = nir_imm_int(b, 2);
   nir_def *odd = nir_ieq_imm(b, nir_iand_imm(b, p, 1), 1);

   struct rast_corners r;

   for (unsigned k = 0; k < 3; k++) {
      /* 缺的角与有效顶点里下标最大的一个取同一个顶点：值共用同一个 def，流输出
       * 也不写（同一个顶点写两遍没有意义）。 */
      if (k >= n) {
         r.value[k] = r.value[n - 1];
         r.unique[k] = nir_imm_false(b);
         continue;
      }

      nir_def *off;

      if (k == 0)
         off = zero;
      else if (!list && n == 3)
         off = k == 1 ? nir_bcsel(b, odd, two, one)
                      : nir_bcsel(b, odd, one, two);
      else
         off = k == 1 ? one : two;

      r.value[k] = nir_iadd(b, base, off);

      /* 流输出写的去重：列表里每个角都是新顶点；条带里首图元的角都是新顶点、
       * 之后每个图元只新引入位置偏移 n-1 的那一个顶点（见
       * poly_rast_corner_is_first）。 */
      if (list)
         r.unique[k] = nir_imm_true(b);
      else
         r.unique[k] = nir_ior(b, nir_ieq_imm(b, p, 0),
                               nir_ieq(b, off, nir_imm_int(b, (int)n - 1)));
   }

   r.alive = nir_imm_true(b);
   return r;
}

/* 静态索引缓冲的形状：编译时把 poly 写的拓扑按重启值切开，逐条带算出每个图元的三个
 * 角值与"唯一一次写"的标记。拓扑表放不下时返回假（调用方按 0 个图元处理）。 */
static bool
decode_static_topology(const struct poly_gs_info *info, unsigned n,
                       uint32_t value[POLY_RAST_MAX_STATIC_PRIMS][3],
                       bool unique[POLY_RAST_MAX_STATIC_PRIMS][3],
                       unsigned *prims_out)
{
   unsigned count = 0, i = 0;
   const unsigned max = info->max_indices;

   while (i < max) {
      if (info->topology[i] == 0xFF) {
         i++;
         continue;
      }

      const unsigned strip = i;
      while (i < max && info->topology[i] != 0xFF)
         i++;

      const unsigned len = i - strip;
      if (len < n)
         continue;

      const unsigned prims = len - (n - 1);

      for (unsigned p = 0; p < prims; p++) {
         if (count == POLY_RAST_MAX_STATIC_PRIMS)
            return false;

         const bool odd = n == 3 && (p & 1);
         const unsigned off1 = n <= 1 ? 0 : (odd ? 2 : 1);
         const unsigned off2 = n <= 2 ? off1 : (odd ? 1 : 2);

         value[count][0] = info->topology[strip + p];
         value[count][1] = info->topology[strip + p + off1];
         value[count][2] = info->topology[strip + p + off2];

         /* 条带里位置 p + off 的角：是它那个顶点在本条带里的第一次出现才写流输出
          * （poly_rast_corner_is_first）。 */
         unique[count][0] = poly_rast_corner_is_first(n, false, p, 0);
         unique[count][1] = poly_rast_corner_is_first(n, false, p, 1);
         unique[count][2] = poly_rast_corner_is_first(n, false, p, 2);

         count++;
      }
   }

   *prims_out = count;
   return true;
}

/* 静态索引缓冲的运行时部分：图元号从常量表里选。表是按图元号的，图元数不超过
 * POLY_RAST_MAX_STATIC_PRIMS，逐个比一次即可。 */
static struct rast_corners
expand_static_indexed_corners(nir_builder *b, const struct poly_gs_info *info,
                              unsigned n, nir_def *p)
{
   uint32_t value[POLY_RAST_MAX_STATIC_PRIMS][3];
   bool unique[POLY_RAST_MAX_STATIC_PRIMS][3];
   unsigned prims = 0;
   struct rast_corners r;

   (void)decode_static_topology(info, n, value, unique, &prims);

   for (unsigned k = 0; k < 3; k++) {
      nir_def *sel = nir_imm_int(b, 0);
      nir_def *uniq = nir_imm_false(b);

      for (unsigned i = prims; i-- > 0;) {
         sel = nir_bcsel(b, nir_ieq_imm(b, p, (int)i),
                         nir_imm_int(b, (int)value[i][k]), sel);
         uniq = nir_bcsel(b, nir_ieq_imm(b, p, (int)i),
                          nir_imm_bool(b, unique[i][k]), uniq);
      }

      r.value[k] = sel;
      r.unique[k] = uniq;
   }

   r.alive = nir_ult_imm(b, p, (int)prims);
   return r;
}

/* 按形状算每个实例最多画的展开图元数，见 poly_gs_info::rast_expand_prims。 */
static unsigned
rast_expand_prims(const struct poly_gs_info *info, unsigned n)
{
   switch (info->shape) {
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return info->max_indices / n;

   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      return info->max_indices >= n - 1 ? info->max_indices - (n - 1) : 0;

   case POLY_GS_SHAPE_STATIC_INDEXED: {
      uint32_t value[POLY_RAST_MAX_STATIC_PRIMS][3];
      bool unique[POLY_RAST_MAX_STATIC_PRIMS][3];
      unsigned prims = 0;

      (void)decode_static_topology(info, n, value, unique, &prims);
      return prims;
   }

   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      /* 一个索引槽最坏情形是一条带：max_indices 个条目里最后一个放重启值。 */
      return info->max_indices >= n - 1 ? info->max_indices - (n - 1) : 0;
   }

   UNREACHABLE("invalid shape");
}

/* 动态形状：本次调用的索引槽是输出索引缓冲里的 max_indices 个条目，主 GS 按条带
 * 顺序写（每条带后跟一个重启值 -1，剩下的填 -1）。这里从头数每条带发了几个图元，
 * 把图元号换成条带里第一个角的位置，再按次序表取三个角。
 *
 * 条带长度 L 发的图元数是 L - (n - 1)：三角形带 L - 2、线带 L - 1、点 L。找不到时
 * alive 为假，调用方把这个顶点丢掉。
 */
static struct rast_corners
expand_dynamic_corners(nir_builder *b, const struct poly_gs_info *info,
                       unsigned n, nir_def *p, nir_def *unrolled)
{
   const unsigned max = info->max_indices;
   const glsl_type *I = glsl_int_type();

   nir_variable *i_var = nir_local_variable_create(b->impl, I, NULL);
   nir_variable *len_var = nir_local_variable_create(b->impl, I, NULL);
   nir_variable *start_var = nir_local_variable_create(b->impl, I, NULL);
   nir_variable *acc_var = nir_local_variable_create(b->impl, I, NULL);
   nir_variable *pos_var = nir_local_variable_create(b->impl, I, NULL);
   nir_variable *j_var = nir_local_variable_create(b->impl, I, NULL);

   nir_def *zero = nir_imm_int(b, 0);
   nir_def *one = nir_imm_int(b, 1);
   nir_def *two = nir_imm_int(b, 2);

   nir_store_var(b, i_var, zero, 0x1);
   nir_store_var(b, len_var, zero, 0x1);
   nir_store_var(b, start_var, zero, 0x1);
   nir_store_var(b, acc_var, zero, 0x1);
   nir_store_var(b, pos_var, nir_imm_int(b, -1), 0x1);
   nir_store_var(b, j_var, zero, 0x1);

   nir_def *ibuf = load_geometry_param64(
      b, offsetof(struct poly_geometry_params, output_index_buffer));
   nir_def *slot = nir_imul_imm(b, unrolled, (int)max);

   /* 目标图元落在本条带里时记下它在本条带里的序号与条带内第一个角的位置。 */
#define RECORD_PRIMITIVE()                                                     \
   do {                                                                        \
      nir_def *len_ = nir_load_var(b, len_var);                                \
      nir_def *prims_ =                                                        \
         nir_bcsel(b, nir_uge_imm(b, len_, (int)n),                            \
                   nir_iadd_imm(b, len_, -(int)(n - 1)), zero);                \
      nir_def *acc_ = nir_load_var(b, acc_var);                                \
      nir_def *hit_ = nir_iand(b, nir_uge(b, p, acc_),                         \
                               nir_ult(b, p, nir_iadd(b, acc_, prims_)));      \
      nir_def *j_ = nir_isub(b, p, acc_);                                      \
      nir_store_var(b, j_var, nir_bcsel(b, hit_, j_, nir_load_var(b, j_var)),   \
                    0x1);                                                      \
      nir_store_var(b, pos_var,                                                \
                    nir_bcsel(b, hit_,                                         \
                              nir_iadd(b, nir_load_var(b, start_var), j_),     \
                              nir_load_var(b, pos_var)),                        \
                    0x1);                                                      \
   } while (0)

   nir_loop *loop = nir_push_loop(b);
   {
      nir_def *i = nir_load_var(b, i_var);
      nir_break_if(b, nir_uge_imm(b, i, (int)max));

      nir_def *addr = nir_iadd(
         b, ibuf, nir_u2u64(b, nir_imul_imm(b, nir_iadd(b, slot, i), 4)));
      nir_def *v = nir_load_global(b, 1, 32, addr, .align_mul = 4);

      nir_push_if(b, nir_ieq_imm(b, v, -1));
      {
         RECORD_PRIMITIVE();
         nir_store_var(b, acc_var,
                       nir_iadd(b, nir_load_var(b, acc_var),
                                nir_bcsel(b, nir_uge_imm(b, nir_load_var(b, len_var),
                                                         (int)n),
                                          nir_iadd_imm(b, nir_load_var(b, len_var),
                                                       -(int)(n - 1)),
                                          zero)),
                       0x1);
         nir_store_var(b, len_var, zero, 0x1);
         nir_store_var(b, start_var, nir_iadd_imm(b, i, 1), 0x1);
      }
      nir_push_else(b, NULL);
      {
         nir_store_var(b, len_var,
                       nir_iadd_imm(b, nir_load_var(b, len_var), 1), 0x1);
      }
      nir_pop_if(b, NULL);

      nir_store_var(b, i_var, nir_iadd_imm(b, i, 1), 0x1);
   }
   nir_pop_loop(b, loop);

   /* 最后一个条带到索引槽末尾，没有重启值收尾。 */
   RECORD_PRIMITIVE();
#undef RECORD_PRIMITIVE

   nir_def *pos = nir_load_var(b, pos_var);
   nir_def *j = nir_load_var(b, j_var);
   nir_def *alive = nir_ine_imm(b, pos, -1);

   /* 角的位置：偶数图元是 (0,1,2)，奇数图元是 (0,2,1)；线只有两个角，第三个与
    * 第二个相同；点三个角都是 0。 */
   nir_def *off1 = one, *off2 = two;
   if (n <= 1) {
      off1 = off2 = zero;
   } else if (n == 2) {
      off2 = one;
   } else {
      nir_def *odd = nir_ieq_imm(b, nir_iand_imm(b, j, 1), 1);
      off1 = nir_bcsel(b, odd, two, one);
      off2 = nir_bcsel(b, odd, one, two);
   }

   /* 没有这个图元时位置取 0，避免读到索引槽之外。 */
   nir_def *pos_safe = nir_bcsel(b, alive, pos, zero);

   struct rast_corners r;

   for (unsigned k = 0; k < 3; k++) {
      /* 缺的角与有效顶点里下标最大的一个取同一个顶点：值与流输出都按那一个来。 */
      if (k >= n) {
         r.value[k] = r.value[n - 1];
         r.unique[k] = nir_imm_false(b);
         continue;
      }

      nir_def *off = k == 0 ? zero : (k == 1 ? off1 : off2);
      nir_def *addr = nir_iadd(
         b, ibuf,
         nir_u2u64(b, nir_imul_imm(
                        b, nir_iadd(b, nir_iadd(b, slot, pos_safe), off), 4)));

      r.value[k] = nir_load_global(b, 1, 32, addr, .align_mul = 4);

      /* 流输出写的去重，同 expand_unindexed_corners：首图元的角都是新顶点，之后
       * 只有位置偏移 n-1 的角是新顶点。 */
      r.unique[k] = nir_ior(b, nir_ieq_imm(b, j, 0),
                            nir_ieq(b, off, nir_imm_int(b, (int)n - 1)));
   }

   r.alive = alive;
   return r;
}

/* 按形状取本图元三个角的索引值。 */
static struct rast_corners
expand_rast_corners(nir_builder *b, const struct poly_gs_info *info, unsigned n,
                    nir_def *p, nir_def *unrolled)
{
   switch (info->shape) {
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return expand_unindexed_corners(b, info, n, p);
   case POLY_GS_SHAPE_STATIC_INDEXED:
      return expand_static_indexed_corners(b, info, n, p);
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      return expand_dynamic_corners(b, info, n, p, unrolled);
   }

   UNREACHABLE("invalid shape");
}

/*
 * Create a GS rasterization shader. This is a hardware vertex shader that
 * shades each rasterized output vertex in parallel.
 */
static nir_shader *
create_gs_rast_shader(const nir_shader *gs, const struct lower_gs_state *state,
                      const struct poly_gs_count_layout *layout,
                      const struct poly_gs_debug *debug)
{
   /* Don't muck up the original shader */
   nir_shader *shader = nir_shader_clone(NULL, gs);

   /* Turn into a vertex shader run only for rasterization. Transform feedback
    * was handled in the prepass.
    */
   shader->info.stage = MESA_SHADER_VERTEX;
   shader->info.has_transform_feedback_varyings = false;
   memset(&shader->info.vs, 0, sizeof(shader->info.vs));
   shader->xfb_info = NULL;

   if (shader->info.name) {
      shader->info.name = ralloc_asprintf(shader, "%s_rast", shader->info.name);
   } else {
      shader->info.name = "gs rast";
   }

   /* Optimize out pointless gl_PointSize outputs from application geometry
    * shaders. Bizarrely, these occur.  Internal geometry shaders use PSIZ as
    * an ordinary passthrough output (see panvk_polygon_mode_gs.c) so keep it
    * there.  Note that info.vs and info.gs alias in a union, so
    * output_primitive must be read from the original GS shader.
    *
    * Transform feedback can still capture gl_PointSize from an application
    * non-points GS.  Keep the selected PSIZ variable alive so the XFB stores
    * below write the real value, but exclude PSIZ from the rasterizer outputs.
    */
   const bool strip_rast_psiz =
      !gs->info.internal && gs->info.gs.output_primitive != MESA_PRIM_POINTS;
   const uint64_t rast_psiz_mask = strip_rast_psiz ? VARYING_BIT_PSIZ : 0;
   bool xfb_captures_psiz = false;

   if (strip_rast_psiz && gs->xfb_info != NULL) {
      for (unsigned i = 0; i < gs->xfb_info->output_count; i++) {
         if (gs->xfb_info->outputs[i].location == VARYING_SLOT_PSIZ) {
            xfb_captures_psiz = true;
            break;
         }
      }
   }

   if (strip_rast_psiz && !xfb_captures_psiz)
      shader->info.outputs_written &= ~VARYING_BIT_PSIZ;

   nir_builder b_ =
      nir_builder_at(nir_before_impl(nir_shader_get_entrypoint(shader)));
   nir_builder *b = &b_;

   const glsl_type *T = glsl_uint_type();
   const unsigned mult = stream_multiplier(gs);
   const unsigned expand_n = state->info->rast_expand_vertices;
   nir_def *raw_vertex_id = nir_load_vertex_id(b);

   struct lower_gs_rast_state rs = {
      .raw_instance_id = nir_load_instance_id(b),
      .points = gs->info.gs.output_primitive == MESA_PRIM_POINTS,
      .stream = nir_umod_imm(b, raw_vertex_id, mult),
      .output_strip_length = nir_local_variable_create(b->impl, T, NULL),
      .output_strip_base = nir_local_variable_create(b->impl, T, NULL),
      .id_in_strip = nir_local_variable_create(b->impl, T, NULL),
      .in_emitted_prim = nir_local_variable_create(b->impl, T, NULL),
      .expand_vertices = expand_n,
   };

   nir_store_var(b, rs.in_emitted_prim, nir_imm_int(b, 0), 0x1);

   /* rk3588gpu-win：解码之前的索引缓冲值，供写追踪使用。D3D 只用流 0，所以这就是原始索引。 */
   nir_def *raw_index = raw_vertex_id;

   raw_vertex_id = nir_udiv_imm(b, raw_vertex_id, mult);

   if (expand_n != 0) {
      /* rk3588gpu-win：按图元展开。rast 的顶点号是"图元号 × n + 角号"，三个角的输出顶点
       * 号按索引缓冲与 Vulkan 的次序表取（expand_rast_corners）。实例是几何着色器
       * 的一次调用，由实例号拆成实例号与图元号，与静态形状相同。 */
      nir_def *stride = load_geometry_param(b, grid[0]);
      nir_def *p = nir_udiv_imm(b, raw_index, (int)expand_n);
      nir_def *k = nir_umod_imm(b, raw_index, (int)expand_n);

      rs.instance_id = nir_udiv(b, rs.raw_instance_id, stride);
      rs.primitive_id = nir_umod(b, rs.raw_instance_id, stride);

      struct rast_corners corners =
         expand_rast_corners(b, state->info, expand_n, p, rs.raw_instance_id);

      nir_def *value = corners.value[0];
      nir_def *unique = corners.unique[0];

      for (unsigned j = 1; j < 3; j++) {
         nir_def *pick = nir_ieq_imm(b, k, (int)j);
         value = nir_bcsel(b, pick, corners.value[j], value);
         unique = nir_bcsel(b, pick, corners.unique[j], unique);
      }

      rs.stream = nir_umod_imm(b, value, mult);
      rs.output_id = nir_udiv_imm(b, value, mult);

      if (debug->per_vertex_slots != 0) {
         rs.has_copies = true;
         for (unsigned j = 0; j < 2; j++) {
            nir_def *v = corners.value[j + 1];
            rs.copy_stream[j] = nir_umod_imm(b, v, mult);
            rs.copy_value[j] = nir_udiv_imm(b, v, mult);
         }
      }

      rs.expand_alive = corners.alive;
      rs.expand_unique = unique;
      rs.expand_corner = k;
   } else {
      switch (state->info->shape) {
      case POLY_GS_SHAPE_DYNAMIC_INDEXED: {
         unsigned stride = output_vertex_id_pot_stride(gs);

         nir_def *unrolled = nir_udiv_imm(b, raw_vertex_id, stride);
         nir_def *primitives_log2 = load_geometry_param(b, primitives_log2);
         nir_def *bit = nir_ishl(b, nir_imm_int(b, 1), primitives_log2);

         rs.output_id = nir_umod_imm(b, raw_vertex_id, stride);
         rs.instance_id = nir_ushr(b, unrolled, primitives_log2);
         rs.primitive_id = nir_iand(b, unrolled, nir_iadd_imm(b, bit, -1));
         break;
      }

      case POLY_GS_SHAPE_STATIC_INDEXED:
      case POLY_GS_SHAPE_STATIC_PER_PRIM: {
         nir_def *stride = load_geometry_param(b, grid[0]);

         rs.output_id = raw_vertex_id;
         rs.instance_id = nir_udiv(b, rs.raw_instance_id, stride);
         rs.primitive_id = nir_umod(b, rs.raw_instance_id, stride);
         break;
      }

      case POLY_GS_SHAPE_STATIC_PER_INSTANCE: {
         unsigned stride = MAX2(state->info->max_indices, 1);

         rs.output_id = nir_umod_imm(b, raw_vertex_id, stride);
         rs.primitive_id = nir_udiv_imm(b, raw_vertex_id, stride);
         rs.instance_id = rs.raw_instance_id;
         break;
      }

      default:
         UNREACHABLE("invalid shape");
      }
   }

   /* 结果被用到的原子与子组运算换成读回主 GS 那一遍的结果。要在 lower_to_gs_rast
    * 改输出之前、刚克隆完时做：这时与主 GS 的 forward_results_main 看到的是同一份
    * NIR，收集到同一组结果。 */
   if (state->info->atomic_result_words) {
      nir_def *unrolled = nir_iadd(
         b, nir_imul(b, rs.instance_id, load_geometry_param(b, grid[0])),
         rs.primitive_id);
      nir_def *ids_in_grid = nir_iand(
         b, nir_ult(b, rs.primitive_id, load_geometry_param(b, grid[0])),
         nir_ult(b, rs.instance_id, load_geometry_param(b, grid[1])));

      forward_results_rast(shader, b, state->info->atomic_result_words,
                           unrolled, ids_in_grid);
   }

   u_foreach_bit64(slot, shader->info.outputs_written) {
      const char *slot_name =
         gl_varying_slot_name_for_stage(slot, MESA_SHADER_GEOMETRY);

      bool scalar = (slot == VARYING_SLOT_PSIZ) ||
                    (slot == VARYING_SLOT_LAYER) ||
                    (slot == VARYING_SLOT_VIEWPORT);
      unsigned comps = scalar ? 1 : 4;

      rs.outputs.outputs[slot] = nir_variable_create(
         shader, nir_var_shader_temp, glsl_vector_type(GLSL_TYPE_UINT, comps),
         ralloc_asprintf(shader, "%s-temp", slot_name));

      rs.selected.outputs[slot] = nir_variable_create(
         shader, nir_var_shader_temp, glsl_vector_type(GLSL_TYPE_UINT, comps),
         ralloc_asprintf(shader, "%s-selected", slot_name));

      /* rk3588gpu-win：按顶点读的槽另存第 2、3 个角的值，名字带角号。 */
      if (rs.has_copies) {
         rs.copy1.outputs[slot] = nir_variable_create(
            shader, nir_var_shader_temp,
            glsl_vector_type(GLSL_TYPE_UINT, comps),
            ralloc_asprintf(shader, "%s-copy1", slot_name));

         rs.copy2.outputs[slot] = nir_variable_create(
            shader, nir_var_shader_temp,
            glsl_vector_type(GLSL_TYPE_UINT, comps),
            ralloc_asprintf(shader, "%s-copy2", slot_name));
      }
   }

   nir_shader_intrinsics_pass(shader, lower_to_gs_rast,
                              nir_metadata_control_flow, &rs);

   /* 几何着色器自己的内存写在主 GS 里执行，rast 里全部去掉。要在生成流输出写之前
    * 做，理由见 strip_rast_app_writes。 */
   strip_rast_app_writes(shader);

   b->cursor = nir_after_impl(b->impl);
   if (gs->xfb_info) {
      unsigned n_ = mesa_vertices_per_prim(gs->info.gs.output_primitive);
      nir_def *zero = nir_imm_int(b, 0);
      nir_def *strip_length =
         rs.points ? zero : nir_load_var(b, rs.output_strip_length);
      nir_def *id_in_strip = rs.points ? zero : nir_load_var(b, rs.id_in_strip);
      nir_def *base =
         rs.points ? rs.output_id : nir_load_var(b, rs.output_strip_base);

      struct nir_xfb_info *xfb = gs->xfb_info;

      nir_def *unrolled = nir_iadd(
         b, nir_imul(b, rs.instance_id, load_geometry_param(b, grid[0])),
         rs.primitive_id);

      nir_def *n = nir_imm_int(b, n_);

      /* 只有这个顶点属于本调用发出的某个图元时才写流输出。IDVS 的位置段
       * 除了索引缓冲里的顶点，还会为条带多跑 fence 顶点；它们的
       * output_id 不在任何条带里，条带变量是未定义值。静态形状的 fence
       * 顶点还会落到下一个调用（primitive_id 越界）。 */
      nir_def *in_prim = nir_i2b(b, nir_load_var(b, rs.in_emitted_prim));
      nir_def *prim_in_range =
         nir_ult(b, rs.primitive_id, load_geometry_param(b, grid[0]));
      nir_def *inst_in_range =
         nir_ult(b, rs.instance_id, load_geometry_param(b, grid[1]));
      nir_def *live =
         nir_iand(b, nir_iand(b, prim_in_range, inst_in_range), in_prim);

      /* rk3588gpu-win：按图元展开时，同一个输出顶点会被相邻图元的 2～3 个角写到，
       * 流输出每个顶点只写一次：由它在条带里第一次出现的那个角写（expand_unique）。
       * 动态形状里不存在的图元也不写。 */
      if (rs.expand_vertices != 0)
         live = nir_iand(b, live, nir_iand(b, rs.expand_alive, rs.expand_unique));

      nir_def *blocked = nir_inot(b, live);

      /* rk3588gpu-win：多边形模式换法的输出按换法之前的三角形写（poly_gs_debug 的
       * xfb_polygon_mode_triangles）。线带每条的前 3 个顶点、点每 3 个是一个
       * 三角形，顶点已按流输出的次序发出，所以每个顶点只写一份：三角形号是条带
       * 基（点为点号 / 3），三角形内的序号是条带内序号（点为点号 % 3），线带的
       * 第 4 个顶点（回到第 1 个顶点）不写。 */
      const bool pm_tris = debug->xfb_polygon_mode_triangles;
      nir_def *pm_vert = NULL, *pm_prim = NULL, *pm_copy = NULL;

      if (pm_tris) {
         assert(n_ == 1 || n_ == 2);
         n_ = 3;
         n = nir_imm_int(b, n_);
         pm_vert = rs.points ? nir_umod_imm(b, rs.output_id, 3) : id_in_strip;
         pm_prim = rs.points ? nir_udiv_imm(b, rs.output_id, 3) : base;
         pm_copy = rs.points ? nir_imm_true(b) : nir_ult_imm(b, id_in_strip, 3);
      }

      for (unsigned p_ = 0; p_ < (pm_tris ? 1 : n_); ++p_) {
         nir_def *p = nir_imm_int(b, p_);
         nir_push_if(b, pm_tris ? pm_copy
                                : poly_xfb_vertex_copy_in_strip(
                                     b, n, id_in_strip, strip_length, p));

         /* Write XFB for each output */
         for (unsigned i = 0; i < xfb->output_count; ++i) {
            nir_xfb_output_info output = xfb->outputs[i];
            unsigned stream = xfb->buffer_to_stream[output.buffer];
            nir_push_if(b, nir_ieq_imm(b, rs.stream, stream));

            /* Get the index of this primitive in the XFB buffer. That is, the
             * base for this invocation for the stream plus the offset within
             * this invocation.
             */
            nir_def *invocation_base = poly_previous_xfb_primitives(
               b, nir_load_geometry_param_buffer_poly(b),
               nir_imm_int(b, layout->static_count[stream]),
               nir_imm_int(b, layout->count_index[stream]),
               nir_imm_int(b, layout->count_words),
               nir_imm_bool(b, layout->prefix_sum), unrolled);

            nir_def *index =
               pm_tris
                  ? nir_iadd(b,
                             nir_imul_imm(b, nir_iadd(b, invocation_base, pm_prim),
                                          n_),
                             pm_vert)
                  : poly_xfb_vertex_offset(
                       b, n, invocation_base, base, id_in_strip, p,
                       nir_inot(b, nir_i2b(b, nir_load_provoking_last(b))));

            nir_def *xfb_verts = load_geometry_param(b, xfb_verts[stream]);
            nir_def *accepted = nir_ult(b, index, xfb_verts);

            /* rk3588gpu-win：记下这次写尝试，不论是否被接受，以及活顶点检查是否挡住它。 */
            if (debug->xfb_trace) {
               write_xfb_trace(b, &rs, raw_index, id_in_strip, strip_length,
                               base, p_, index, accepted, blocked, unrolled,
                               xfb_trace_slot_no(output.location),
                               output.location, output.buffer,
                               rs.selected.outputs[output.location]);
            }

            nir_push_if(b, nir_iand(b, accepted, live));
            {
               unsigned buffer = output.buffer;
               unsigned stride = xfb->buffers[buffer].stride;

               nir_variable *var = rs.selected.outputs[output.location];
               nir_def *value =
                  var ? nir_load_var(b, var) : nir_undef(b, 4, 32);

               /* In case output.component_mask contains invalid components,
                * write out zeroes instead of blowing up validation.
                *
                * KHR-Single-GL44.enhanced_layouts.xfb_capture_inactive_output_component
                * hits this.
                */
               value = nir_pad_vector_imm_int(b, value, 0, 4);

               nir_def *addr = poly_xfb_vertex_address(
                  b, nir_load_geometry_param_buffer_poly(b), index,
                  nir_imm_int(b, buffer), nir_imm_int(b, stride),
                  nir_imm_int(b, output.offset));

               nir_store_global(
                  b, nir_channels(b, value, output.component_mask), addr);
            }
            nir_pop_if(b, NULL);
            nir_pop_if(b, NULL);
         }
         nir_pop_if(b, NULL);
      }
   }

   /* Forward each selected output to the rasterizer */
   u_foreach_bit64(slot, shader->info.outputs_written &
                            ~debug->xfb_only_outputs & ~rast_psiz_mask) {
      assert(rs.selected.outputs[slot] != NULL);
      nir_def *value = nir_load_var(b, rs.selected.outputs[slot]);

      /* We must only rasterize vertices from the rasterization stream. Since we
       * shade vertices across all streams, we do this by throwing away vertices
       * from non-rasterization streams (by setting a component to NaN).
       */
      if (slot == VARYING_SLOT_POS && state->info->multistream) {
         nir_def *rast_stream = nir_load_rasterization_stream(b);
         nir_def *nan = nir_imm_float(b, NAN);
         nir_def *killed = nir_vector_insert_imm(b, value, nan, 3);

         value =
            nir_bcsel(b, nir_ieq(b, rs.stream, rast_stream), value, killed);
      }

      /* rk3588gpu-win：按图元展开时，索引缓冲里不存在的图元（动态形状的最后一个实例
       * 可能画到上界之外）把位置写成 NaN，整片不产生片元。其余输出照写，不读。 */
      if (slot == VARYING_SLOT_POS && rs.expand_vertices != 0) {
         nir_def *nan = nir_imm_float(b, NAN);
         nir_def *killed = nir_vector_insert_imm(b, value, nan, 3);

         value = nir_bcsel(b, rs.expand_alive, value, killed);
      }

      nir_store_output(b, value, nir_imm_int(b, 0),
                       .io_semantics.location = slot);
   }

   /* rk3588gpu-win：角 0、1、2 各写单位向量 (1,0,0)、(0,1,0)、(0,0,1)。透视与线性两个槽
    * 写同一组值，片元段按插值方式读其中一个；线的第三个分量因此恒为 0，点恒为
    * (1,0,0)。 */
   if (debug->barycentric) {
      assert(debug->bary_slots != NULL);
      assert(rs.expand_corner != NULL);

      nir_def *one = nir_imm_float(b, 1.0f);
      nir_def *zerof = nir_imm_float(b, 0.0f);
      nir_def *bary =
         nir_bcsel(b, nir_ieq_imm(b, rs.expand_corner, 0),
                   nir_vec3(b, one, zerof, zerof),
                   nir_bcsel(b, nir_ieq_imm(b, rs.expand_corner, 1),
                             nir_vec3(b, zerof, one, zerof),
                             nir_vec3(b, zerof, zerof, one)));

      /* 第四分量补 0 按四分量写：varying 的写按 32 位四分量排布，与应用的输出写
       * 一致。 */
      bary = nir_pad_vector_imm_int(b, bary, 0, 4);

      nir_store_output(b, bary, nir_imm_int(b, 0),
                       .io_semantics.location = debug->bary_slots->bary_persp);
      nir_store_output(b, bary, nir_imm_int(b, 0),
                       .io_semantics.location = debug->bary_slots->bary_linear);   }

   /* rk3588gpu-win：按顶点读的槽再写两份副本：槽 L' 第 2 个角的值、槽 L'' 第 3 个角的
    * 值。三个 rast 顶点写同一组值，片元段按平直插值读，无论 provoking 顶点是哪一个
    * 读到的都是同一组原值。线与点缺的角在角值上已经取成有效顶点里下标最大的一个
    * （expand_rast_corners）。 */
   if (rs.has_copies) {
      assert(debug->bary_slots != NULL);

      u_foreach_bit64(slot, debug->per_vertex_slots &
                             shader->info.outputs_written & ~rast_psiz_mask) {
         const int copy1 = debug->bary_slots->copy1[slot];
         const int copy2 = debug->bary_slots->copy2[slot];

         if (copy1 >= 0)
            nir_store_output(b, nir_load_var(b, rs.copy1.outputs[slot]),
                             nir_imm_int(b, 0),
                             .io_semantics.location = copy1);

         if (copy2 >= 0)
            nir_store_output(b, nir_load_var(b, rs.copy2.outputs[slot]),
                             nir_imm_int(b, 0),
                             .io_semantics.location = copy2);
      }
   }

   /* The geometry shader might not write point size - ensure it does, if we're
    * rasterizing at all.
    */
   if (gs->info.gs.output_primitive == MESA_PRIM_POINTS &&
       (shader->info.outputs_written & VARYING_BIT_POS)) {

      nir_lower_default_point_size(shader);
   }

   /* rk3588gpu-win：只给流输出读的槽没有交给光栅化，不再算 rast 写的输出。
    * 应用非点几何着色器的 PSIZ 同上，只供流输出读取。 */
   shader->info.outputs_written &= ~debug->xfb_only_outputs & ~rast_psiz_mask;

   return shader;
}

static bool
lower_gs_instr(nir_builder *b, nir_intrinsic_instr *intr, void *state_)
{
   b->cursor = nir_before_instr(&intr->instr);
   struct lower_gs_state *state = state_;

   switch (intr->intrinsic) {
   case nir_intrinsic_set_vertex_and_primitive_count: {
      if (state->info->shape != POLY_GS_SHAPE_DYNAMIC_INDEXED)
         break;

      /* All streams are merged, just pick a single instruction */
      if (nir_intrinsic_stream_id(intr) == 0) {
         poly_pad_index_gs(
            b, load_geometry_param(b, output_index_buffer),
            nir_imul_imm(b, calc_unrolled_id(b), state->info->max_indices),
            intr->src[1].ssa, nir_imm_int(b, state->info->max_indices));
      }

      break;
   }

   case nir_intrinsic_emit_primitive_poly: {
      if (state->info->shape != POLY_GS_SHAPE_DYNAMIC_INDEXED)
         break;

      poly_write_strip(
         b, load_geometry_param(b, output_index_buffer),
         nir_imul_imm(b, calc_unrolled_id(b), state->info->max_indices),
         intr->src[0].ssa,
         nir_iadd(b, calc_unrolled_index_id(b), intr->src[1].ssa),
         intr->src[2].ssa,
         nir_imm_ivec3(b, nir_intrinsic_stream_id(intr),
                       stream_multiplier(b->shader),
                       nir_verts_in_output_prim(b->shader)));
      break;
   }

   case nir_intrinsic_store_output:
   case nir_intrinsic_select_vertex_poly:
      break;

   default:
      return false;
   }

   nir_instr_remove(&intr->instr);
   return true;
}

static bool
collect_components(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   uint8_t *counts = data;
   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   unsigned count = nir_intrinsic_component(intr) +
                    util_last_bit(nir_intrinsic_write_mask(intr));

   unsigned loc =
      nir_intrinsic_io_semantics(intr).location + nir_src_as_uint(intr->src[1]);

   uint8_t *total_count = &counts[loc];

   *total_count = MAX2(*total_count, count);
   return true;
}

struct poly_xfb_key {
   uint8_t streams;
   uint8_t buffers_written;
   uint8_t buffer_to_stream[NIR_MAX_XFB_BUFFERS];
   int8_t count_index[4];
   uint16_t stride[NIR_MAX_XFB_BUFFERS];
   uint16_t output_end[NIR_MAX_XFB_BUFFERS];
   int16_t static_count[POLY_MAX_VERTEX_STREAMS];
   uint16_t invocations;
   uint16_t vertices_per_prim;
};

/*
 * rk3588gpu-win：未细分的补丁直送流输出时流输出按整补丁记账，返回每块补丁的控制点数；
 * 其余情形返回 0，pre-GS 照输出图元记账，生成的程序与没有这一项时相同。
 *
 * D3D11.3 功能规范 11.8.1.2："When un-tessellated patches arrive at Stream Output,
 * each Control Point in the patch appears as a single vertex for Stream Output.
 * ... As with other primitive types, only complete patches get written out; if
 * there is not enough room to store a complete patch, it is discarded."
 * 没有几何着色器时，驱动绑内部直通几何着色器（nir_builder 建的程序，
 * info.internal 为真），它把补丁的 N 个控制点按点依次发出，每次调用 N 个点。
 * 流输出的图元却是整块补丁，因此 pre-GS 按每图元 N 个顶点、每次调用 N 个点合成
 * static_count / N 块补丁记账：缓冲放不下一整块补丁时这块不写、写入计数不加，
 * 两个图元计数按补丁计。rast 写的位置不变（第 k 次调用的第 j 个点仍写在
 * k × N + j），只是可写的顶点数 xfb_verts 是 N 的倍数。
 *
 * 应用的几何着色器以补丁为输入（info.internal 为假）时，流输出的图元是它的
 * 输出图元，仍然记账。每次调用发出的点数要在编译时已知且是 N 的倍数；不是时
 * 照点记账（内部直通几何着色器总是每次调用恰好 N 个点）。
 */
static unsigned
xfb_patch_passthrough_vertices(const nir_shader *gs, const int *static_count)
{
   const unsigned n = gs->info.gs.vertices_in;

   if (!gs->info.internal ||
       gs->info.gs.input_primitive != MESA_PRIM_PATCHES ||
       gs->info.gs.output_primitive != MESA_PRIM_POINTS || n == 0)
      return 0;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; ++i) {
      if (static_count[i] < 0 || static_count[i] % (int)n != 0)
         return 0;
   }

   return n;
}

/*
 * Create the pre-GS shader. This is a small compute 1x1x1 kernel that produces
 * an indirect draw to rasterize the produced geometry, as well as updates
 * transform feedback offsets and counters as applicable.
 */
static nir_shader *
create_pre_gs(struct poly_xfb_key *key,
              const nir_shader_compiler_options *options)
{
   nir_builder b_ = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options,
                                                   "Pre-GS patch up");
   nir_builder *b = &b_;

   poly_pre_gs(
      b, nir_load_geometry_param_buffer_poly(b), nir_imm_int(b, key->streams),
      nir_imm_int(b, key->buffers_written),
      nir_imm_ivec4(b, key->buffer_to_stream[0], key->buffer_to_stream[1],
                    key->buffer_to_stream[2], key->buffer_to_stream[3]),
      nir_imm_ivec4(b, key->count_index[0], key->count_index[1],
                    key->count_index[2], key->count_index[3]),
      nir_imm_ivec4(b, key->stride[0], key->stride[1], key->stride[2],
                    key->stride[3]),
      nir_imm_ivec4(b, key->output_end[0], key->output_end[1],
                    key->output_end[2], key->output_end[3]),
      nir_imm_ivec4(b, key->static_count[0], key->static_count[1],
                    key->static_count[2], key->static_count[3]),
      nir_imm_int(b, key->invocations), nir_imm_int(b, key->vertices_per_prim),
      nir_load_stat_query_address_poly(b,
                                       .base = PIPE_STAT_QUERY_GS_INVOCATIONS),
      nir_load_stat_query_address_poly(b,
                                       .base = PIPE_STAT_QUERY_GS_PRIMITIVES),
      nir_load_stat_query_address_poly(b, .base = PIPE_STAT_QUERY_C_PRIMITIVES),
      nir_load_stat_query_address_poly(b,
                                       .base = PIPE_STAT_QUERY_C_INVOCATIONS));
   return b->shader;
}

static bool
rewrite_invocation_id(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_invocation_id)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_u2uN(b, data, intr->def.bit_size));
   return true;
}

/*
 * Geometry shader instancing allows a GS to run multiple times. The number of
 * times is statically known and small. It's easiest to turn this into a loop
 * inside the GS, to avoid the feature "leaking" outside and affecting e.g. the
 * counts.
 */
static void
lower_gs_instancing(nir_shader *gs)
{
   unsigned nr_invocations = gs->info.gs.invocations;
   nir_function_impl *impl = nir_shader_get_entrypoint(gs);

   /* Each invocation can produce up to the shader-declared max_vertices, so
    * multiply it up for proper bounds check. Emitting more than the declared
    * max_vertices per invocation results in undefined behaviour, so erroneously
    * emitting more as asked on early invocations is a perfectly cromulent
    * behvaiour.
    */
   gs->info.gs.vertices_out *= gs->info.gs.invocations;

   /* Get the original function */
   nir_cf_list list;
   nir_cf_extract(&list, nir_before_impl(impl), nir_after_impl(impl));

   /* Create a builder for the wrapped function */
   nir_builder b = nir_builder_at(nir_after_block(nir_start_block(impl)));

   nir_variable *i =
      nir_local_variable_create(impl, glsl_uintN_t_type(16), NULL);
   nir_store_var(&b, i, nir_imm_intN_t(&b, 0, 16), ~0);
   nir_def *index = NULL;

   /* Create a loop in the wrapped function */
   nir_loop *loop = nir_push_loop(&b);
   {
      index = nir_load_var(&b, i);
      nir_break_if(&b, nir_uge_imm(&b, index, nr_invocations));

      b.cursor = nir_cf_reinsert(&list, b.cursor);
      nir_store_var(&b, i, nir_iadd_imm(&b, index, 1), ~0);

      /* Make sure we end the primitive between invocations. If the geometry
       * shader already ended the primitive, this will get optimized out.
       */
      nir_end_primitive(&b);
   }
   nir_pop_loop(&b, loop);

   /* We've mucked about with control flow */
   nir_progress(true, impl, nir_metadata_none);

   /* Use the loop counter as the invocation ID each iteration */
   nir_shader_intrinsics_pass(gs, rewrite_invocation_id,
                              nir_metadata_control_flow, index);
}

static unsigned
calculate_max_indices(enum mesa_prim prim, unsigned verts,
                      unsigned min_strip_vertices)
{
   /* Points do not need primitive count added. Other topologies do. If we have
    * a static primitive count, we use that. Otherwise, we use a worst case
    * estimate that primitives are emitted one-by-one.
    *
    * rk3588gpu-win：调用方保证每条带不少于 min_strip_vertices 个顶点时，最坏情形是
    * 每条带恰好这么多个顶点，重启数按它算（见 poly_gs_debug）。
    */
   if (prim == MESA_PRIM_POINTS)
      return verts;

   const unsigned min_verts =
      MAX2(mesa_vertices_per_prim(prim), min_strip_vertices);

   return verts + (verts / min_verts);
}

struct topology_ctx {
   struct poly_gs_info *info;
   uint32_t topology[384];
};

static bool
evaluate_topology(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct topology_ctx *ctx = data;
   struct poly_gs_info *info = ctx->info;
   if (intr->intrinsic != nir_intrinsic_emit_primitive_poly)
      return false;

   /* All emit-primitives must execute exactly once. That happens if everything
    * is in the start block. Strictly we could relax this (to handle
    * if-statements interleaved with other stuff).
    */
   if (intr->instr.block != nir_start_block(b->impl)) {
      info->shape = POLY_GS_SHAPE_DYNAMIC_INDEXED;
      return false;
   }

   /* The topology must be static */
   if (!nir_src_is_const(intr->src[0]) || !nir_src_is_const(intr->src[1]) ||
       !nir_src_is_const(intr->src[2])) {

      info->shape = POLY_GS_SHAPE_DYNAMIC_INDEXED;
      return false;
   }

   _poly_write_strip(
      ctx->topology, nir_src_as_uint(intr->src[0]),
      nir_src_as_uint(intr->src[1]), nir_src_as_uint(intr->src[2]),
      nir_intrinsic_stream_id(intr), stream_multiplier(b->shader),
      nir_verts_in_output_prim(b->shader));
   return false;
}

/*
 * Pattern match the index buffer with restart against a list topology:
 *
 *    0, 1, 2, -1, 3, 4, 5, ...
 */
static bool
match_list_topology(struct poly_gs_info *info, uint32_t count,
                    uint32_t *topology, bool has_restart)
{
   unsigned count_with_restart = count + has_restart;

   /* Must be an integer number of primitives. Last restart is dropped. */
   if ((info->max_indices + has_restart) % count_with_restart)
      return false;

   /* Must match the list topology */
   for (unsigned i = 0; i < info->max_indices; ++i) {
      bool restart = (i % count_with_restart) == count;
      uint32_t expected = restart ? -1 : (i - (i / count_with_restart));

      if (topology[i] != expected)
         return false;
   }

   /* If we match, rewrite the topology and drop indexing */
   info->shape = POLY_GS_SHAPE_STATIC_PER_INSTANCE;
   info->mode = u_decomposed_prim(info->mode);
   info->max_indices =
      ((info->max_indices + has_restart) / count_with_restart) * count;
   return true;
}

static bool
is_strip_topology(uint32_t *indices, uint32_t index_count)
{
   for (unsigned i = 0; i < index_count; ++i) {
      if (indices[i] != i)
         return false;
   }

   return true;
}

/*
 * To handle the general case of geometry shaders generating dynamic topologies,
 * we translate geometry shaders into compute shaders that write an index
 * buffer. In practice, many geometry shaders have static topologies that can be
 * determined at compile-time. By identifying these, we can avoid the dynamic
 * index buffer allocation and writes. optimize_static_topology tries to
 * statically determine the topology, then translating it to one of:
 *
 * 1. Non-indexed line/triangle lists without instancing.
 * 2. Non-indexed line/triangle strips, instanced per input primitive.
 * 3. Static index buffer, instanced per input primitive.
 *
 * If the geometry shader has no side effect, the only job of the compute shader
 * is writing this index buffer, so this optimization effectively eliminates the
 * compute dispatch entirely. That means simple VS+GS pipelines turn into simple
 * VS(compute) + GS(vertex) sequences without auxiliary programs.
 */
static void
optimize_static_topology(struct poly_gs_info *info, nir_shader *gs)
{
   struct topology_ctx ctx = {.info = info};
   bool has_restart = info->mode != MESA_PRIM_POINTS;
   nir_shader_intrinsics_pass(gs, evaluate_topology, nir_metadata_all, &ctx);
   if (info->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED)
      return;

   /* We can always drop the trailing restart index */
   if (has_restart && info->max_indices)
      info->max_indices--;

   /* Try to pattern match a list topology */
   unsigned count = nir_verts_in_output_prim(gs);
   if (match_list_topology(info, count, ctx.topology, has_restart))
      return;

   /* Try to pattern match a strip topology */
   if (is_strip_topology(ctx.topology, info->max_indices)) {
      info->shape = POLY_GS_SHAPE_STATIC_PER_PRIM;
      return;
   }

   /* Otherwise, use a small static index buffer. There's no theoretical reason
    * to bound this, but we want small serialized shader info structs. We assume
    * that large static index buffers are rare and hence fall back to dynamic.
    *
    * XXX: check if this holds with streams.
    */
   if (info->max_indices >= ARRAY_SIZE(info->topology)) {
      info->shape = POLY_GS_SHAPE_DYNAMIC_INDEXED;
      return;
   }

   for (unsigned i = 0; i < info->max_indices; ++i) {
      assert((ctx.topology[i] < 0xFF || ctx.topology[i] == ~0) && "small");
      info->topology[i] = ctx.topology[i];
   }

   info->shape = POLY_GS_SHAPE_STATIC_INDEXED;
}

bool
poly_nir_lower_gs(nir_shader *gs, nir_shader **gs_count, nir_shader **gs_copy,
                  nir_shader **pre_gs, struct poly_gs_info *info,
                  const struct poly_gs_debug *debug)
{
   /* Lower I/O as assumed by the rest of GS lowering */
   if (gs->xfb_info != NULL) {
      /* Fold constant offset srcs for IO. */
      NIR_PASS(_, gs, nir_opt_constant_folding);
      NIR_PASS(_, gs, nir_io_add_intrinsic_xfb_info);
   }

   NIR_PASS(_, gs, nir_lower_io_to_scalar, nir_var_shader_out, NULL, NULL);

   /* Collect output component counts so we can size the geometry output buffer
    * appropriately, instead of assuming everything is vec4.
    */
   uint8_t component_counts[NUM_TOTAL_VARYING_SLOTS] = {0};
   nir_shader_intrinsics_pass(gs, collect_components, nir_metadata_all,
                              component_counts);

   /* If geometry shader instancing is used, lower it away before linking
    * anything. Otherwise, smash the invocation ID to zero.
    */
   if (gs->info.gs.invocations != 1) {
      lower_gs_instancing(gs);
   } else {
      nir_function_impl *impl = nir_shader_get_entrypoint(gs);
      nir_builder b = nir_builder_at(nir_before_impl(impl));

      nir_shader_intrinsics_pass(gs, rewrite_invocation_id,
                                 nir_metadata_control_flow, nir_imm_int(&b, 0));
   }

   /* 前一段是域段时先换成读补丁号输入，再降逐顶点输入：lower_gs_inputs 只认
    * load_per_vertex_input，换晚了它读不到。不接细分的几何段 prev_stage 是
    * NONE，这一趟不动它，生成的 NIR 与改前逐字相同。 */
   if (gs->info.prev_stage == MESA_SHADER_TESS_EVAL) {
      NIR_PASS(_, gs, nir_shader_intrinsics_pass, load_tes_primitive_id,
               nir_metadata_control_flow, NULL);
   }

   NIR_PASS(_, gs, nir_shader_intrinsics_pass, lower_gs_inputs,
            nir_metadata_control_flow, NULL);

   /* Lower geometry shader writes to contain all of the required counts, so we
    * know where in the various buffers we should write vertices.
    */
   NIR_PASS(_, gs, lower_gs_intrinsics, debug->xfb_polygon_mode_triangles);

   /* Clean up after all that lowering we did */
   bool progress = false;
   do {
      progress = false;
      NIR_PASS(progress, gs, nir_lower_var_copies);
      NIR_PASS(progress, gs, nir_lower_variable_initializers,
               nir_var_shader_temp);
      NIR_PASS(progress, gs, nir_lower_vars_to_ssa);
      NIR_PASS(progress, gs, nir_opt_copy_prop);
      NIR_PASS(progress, gs, nir_opt_constant_folding);
      NIR_PASS(progress, gs, nir_opt_algebraic);
      NIR_PASS(progress, gs, nir_opt_cse);
      NIR_PASS(progress, gs, nir_opt_dead_cf);
      NIR_PASS(progress, gs, nir_opt_dce);

      /* Unrolling lets us statically determine counts more often, which
       * otherwise would not be possible with multiple invocations even in the
       * simplest of cases.
       */
      NIR_PASS(progress, gs, nir_opt_loop_unroll);
   } while (progress);

   /* If we know counts at compile-time we can simplify, so try to figure out
    * the counts statically.
    */
   struct lower_gs_state gs_state = {.info = info};

   *info = (struct poly_gs_info){
      .mode = gs->info.gs.output_primitive,
      .xfb = gs->xfb_info != NULL,
      .shape = -1,
      .multistream = gs->info.gs.active_stream_mask & ~1,
   };

   int static_indices[4] = {0};
   nir_gs_count_vertices_and_primitives(gs, NULL, static_indices,
                                        gs_state.static_count, 4);

   STATIC_ASSERT(ARRAY_SIZE(gs_state.count_index) ==
                 ARRAY_SIZE(gs_state.static_count));

   /* Anything we don't know statically will be tracked by the count buffer.
    * Determine the layout for it.
    */
   for (unsigned i = 0; i < ARRAY_SIZE(gs_state.count_index); ++i) {
      gs_state.count_index[i] =
         (gs_state.static_count[i] < 0) ? info->count_words++ : -1;
   }

   /* Using the gathered static counts, choose the index buffer stride. */
   info->max_indices = static_indices[0];
   if (static_indices[0] < 0) {
      info->max_indices = calculate_max_indices(gs->info.gs.output_primitive,
                                                gs->info.gs.vertices_out,
                                                debug->min_strip_vertices);
   }

   info->prefix_sum = info->count_words > 0 && gs->xfb_info != NULL;
   info->patch_vertices = gs->info.gs.input_primitive == MESA_PRIM_PATCHES
                             ? gs->info.gs.vertices_in
                             : 0;

   if (static_indices[0] >= 0) {
      optimize_static_topology(info, gs);
   } else {
      info->shape = POLY_GS_SHAPE_DYNAMIC_INDEXED;
   }

   /* rk3588gpu-win：索引值的跨度，与 calc_unrolled_index_id、poly_write_strip 的算式相同，
    * 说明见 poly_gs_info。 */
   info->index_value_stride =
      info->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED
         ? output_vertex_id_pot_stride(gs) * stream_multiplier(gs)
         : 0;

   /* rk3588gpu-win：重心坐标或按顶点读的输入不为缺省时，rast 按图元展开，绘制形状见
    * poly_gs_info 的 rast_expand_vertices、rast_expand_prims。 */
   if (debug->barycentric || debug->per_vertex_slots != 0) {
      const unsigned n = mesa_vertices_per_prim(info->mode);

      info->rast_expand_vertices = n;
      info->rast_expand_prims = rast_expand_prims(info, n);
   }

   /* 转交原子返回值与子组运算的结果：rast 在克隆时、主 GS 紧接着各改一遍，见
    * forward_results_main 前的说明。两类结果共用 poly_gs_debug 的
    * forward_atomic_results 一项与 atomic_result_words 的字数：调用方打开这一项时
    * 已经按字数填转交区，子组结果不需要调用方另做什么。 */
   info->atomic_result_words =
      debug->forward_atomic_results ? count_forwarded_result_words(gs) : 0;

   /* rk3588gpu-win：本着色器数出的计数布局交给调用方；调用方另给布局时 rast 按那一份
    * 读计数缓冲（见 poly_gs_debug 的 count_layout）。 */
   struct poly_gs_count_layout own_layout = {
      .count_words = info->count_words,
      .prefix_sum = info->prefix_sum,
   };

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; ++i) {
      own_layout.static_count[i] = gs_state.static_count[i];
      own_layout.count_index[i] = gs_state.count_index[i];
   }

   if (debug->count_layout_out != NULL)
      *debug->count_layout_out = own_layout;

   *gs_copy = create_gs_rast_shader(
      gs, &gs_state,
      debug->count_layout != NULL ? debug->count_layout : &own_layout, debug);

   if (info->atomic_result_words)
      forward_results_main(gs, info->atomic_result_words);

   NIR_PASS(_, gs, nir_shader_intrinsics_pass, lower_id,
            nir_metadata_control_flow, NULL);

   NIR_PASS(_, gs, nir_lower_idiv,
            &(const nir_lower_idiv_options){.allow_fp16 = true});

   /* All those variables we created should've gone away by now */
   NIR_PASS(_, gs, nir_remove_dead_variables, nir_var_function_temp, NULL);

   /* If there is any unknown count, we need a geometry count shader */
   if (info->count_words > 0)
      *gs_count = create_geometry_count_shader(gs, &gs_state);
   else
      *gs_count = NULL;

   /* rk3588gpu-win: 应用的内存写（存储缓冲写、图像写、原子）留在主 GS 里，不去掉。主 GS
    * 是计算作业，每次调用恰好执行一遍；count 段与 rast 段里的同一批写已经去掉（见
    * create_geometry_count_shader 与 strip_rast_app_writes），三段合起来每次调用执行
    * 一遍。静态形状的主 GS 因此不再是空程序，驱动按二进制非空仍然派发。 */

   NIR_PASS(_, gs, nir_shader_intrinsics_pass, lower_gs_instr,
            nir_metadata_none, &gs_state);

   /* Clean up after all that lowering we did */
   nir_lower_global_vars_to_local(gs);
   do {
      progress = false;
      NIR_PASS(progress, gs, nir_lower_var_copies);
      NIR_PASS(progress, gs, nir_lower_variable_initializers,
               nir_var_shader_temp);
      NIR_PASS(progress, gs, nir_lower_vars_to_ssa);
      NIR_PASS(progress, gs, nir_opt_copy_prop);
      NIR_PASS(progress, gs, nir_opt_constant_folding);
      NIR_PASS(progress, gs, nir_opt_algebraic);
      NIR_PASS(progress, gs, nir_opt_cse);
      NIR_PASS(progress, gs, nir_opt_dead_cf);
      NIR_PASS(progress, gs, nir_opt_dce);
      NIR_PASS(progress, gs, nir_opt_loop_unroll);

   } while (progress);

   /* All those variables we created should've gone away by now */
   NIR_PASS(_, gs, nir_remove_dead_variables, nir_var_function_temp, NULL);

   NIR_PASS(_, gs, nir_shader_intrinsics_pass, lower_id,
            nir_metadata_control_flow, NULL);

   /* Gather information required for transform feedback / query programs */
   struct nir_xfb_info *xfb = gs->xfb_info;

   const unsigned xfb_patch_vertices =
      xfb_patch_passthrough_vertices(gs, gs_state.static_count);

   /* 多边形模式换法的输出按三角形记账（poly_gs_debug 的
    * xfb_polygon_mode_triangles），每图元 3 个顶点。 */
   struct poly_xfb_key key = {
      .streams = gs->info.gs.active_stream_mask,
      .invocations = gs->info.gs.invocations,
      .vertices_per_prim = xfb_patch_vertices ? xfb_patch_vertices
                           : debug->xfb_polygon_mode_triangles
                              ? 3
                              : nir_verts_in_output_prim(gs),
   };

   STATIC_ASSERT(ARRAY_SIZE(key.buffer_to_stream) == ARRAY_SIZE(key.stride));

   for (unsigned i = 0; i < ARRAY_SIZE(gs_state.count_index); ++i) {
      key.count_index[i] = gs_state.count_index[i];
      /* 补丁直送流输出：每次调用发出的点数换成整补丁数 */
      key.static_count[i] =
         xfb_patch_vertices ? gs_state.static_count[i] / (int)xfb_patch_vertices
                            : gs_state.static_count[i];
   }

   if (xfb) {
      key.buffers_written = xfb->buffers_written;
      for (unsigned i = 0; i < ARRAY_SIZE(key.buffer_to_stream); ++i) {
         key.buffer_to_stream[i] = xfb->buffer_to_stream[i];
         key.stride[i] = xfb->buffers[i].stride;
      }

      /* Any buffer that is written is treated as writing at least 1 byte. If
       * nothing is actually written, this ensures correctness with XFB queries.
       * See dEQP-VK.transform_feedback.simple.multiquery_omit_write_3.
       */
      u_foreach_bit(b, xfb->buffers_written) {
         key.output_end[b] = 1;
      }

      for (unsigned i = 0; i < xfb->output_count; ++i) {
         nir_xfb_output_info output = xfb->outputs[i];
         unsigned buffer = xfb->outputs[i].buffer;

         unsigned words_written = util_bitcount(output.component_mask);
         unsigned bytes_written = words_written * 4;
         unsigned output_end = output.offset + bytes_written;
         key.output_end[buffer] = MAX2(key.output_end[buffer], output_end);
      }
   }

   /* Create auxiliary programs */
   *pre_gs = create_pre_gs(&key, gs->options);

   /* 主段也要挡掉折实例数上限时多出来的工作组 */
   guard_gs_instances(gs);

   return true;
}

/*
 * Vertex shaders (tessellation evaluation shaders) before a geometry shader run
 * as a dedicated compute prepass. They are invoked as (count, instances, 1).
 * Their linear ID is therefore (instances * num vertices) + vertex ID.
 *
 * This function lowers their vertex shader I/O to compute.
 *
 * Vertex ID becomes an index buffer pull (without applying the topology). Store
 * output becomes a store into the global vertex output buffer.
 */
static bool
lower_vs_before_gs(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   b->cursor = nir_instr_remove(&intr->instr);
   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   nir_def *location = nir_iadd_imm(b, intr->src[1].ssa, sem.location);

   nir_def *vp = nir_load_vertex_param_buffer_poly(b);

   /* Instancing is unrolled during tessellation so nr_verts is ignored. */
   nir_def *nr_verts = b->shader->info.stage == MESA_SHADER_VERTEX ?
                       poly_input_vertices(b, vp) : nir_imm_int(b, 0);

   nir_def *instance_id, *primitive_id;
   if (b->shader->info.stage == MESA_SHADER_VERTEX &&
       !b->shader->info.vs.tes_poly) {
      primitive_id = nir_load_vertex_id_zero_base(b);
      instance_id = nir_load_instance_id(b);
   } else {
      /* 域阶段的每实例顶点数是 0（见 nr_verts），实例号不参与行号：取 0，不从
       * 几何参数缓冲读，细分链的绘制没有这份缓冲。 */
      primitive_id = load_primitive_id(b);
      instance_id = nir_imm_int(b, 0);
   }

   nir_def *linear_id =
      nir_iadd(b, nir_imul(b, instance_id, nr_verts), primitive_id);

   nir_def *addr = poly_vertex_output_address(
      b, vp, nir_imm_int64(b, b->shader->info.outputs_written), linear_id,
      location);

   assert(nir_src_bit_size(intr->src[0]) == 32);
   addr = nir_iadd_imm(b, addr, nir_intrinsic_component(intr) * 4);

   nir_store_global(b, intr->src[0].ssa, addr,
                    .write_mask = nir_intrinsic_write_mask(intr));
   return true;
}

bool
poly_nir_lower_vs_before_gs(struct nir_shader *vs)
{
   /* Lower vertex stores to memory stores */
   return nir_shader_intrinsics_pass(vs, lower_vs_before_gs,
                                     nir_metadata_control_flow, NULL);
}
