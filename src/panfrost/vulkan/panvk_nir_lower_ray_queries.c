/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ、VK-CMD-SPV
 */

/* 光线查询（nir_intrinsic_rq_*）的降低：把六条 rq 指令换成光线查询状态结构体
 * （nir_var_shader_temp 变量）的读写与 panvk_build_ray_traversal 的调用，供
 * panvk_vX_shader.c 的 panvk_preprocess_nir 在变量降低之前调用（Vulkan 各阶段
 * 与 D3D12 前端编出的着色器都经该回调）。
 *
 * 参考（mesa:src/amd/vulkan/nir/radv_nir_lower_ray_queries.c，全文逐段对照）：
 *   - 状态结构的字段与射线命中结构的字段：第 23～131 行（本文件的
 *     panvk_ray_intersection_field 与 panvk_ray_query_field 与 RADV 的两个枚举
 *     逐项同序；primitive_addr 一项照留，供三角形顶点位置的读取）；
 *   - 栈放共享内存还是私有内存的判定与共享内存的记账：第 155～195 行
 *     init_ray_query_vars（调用方 panvk_preprocess_nir 里对计算着色器共享变量
 *     的提前降低，对应 radv_shader.c 第 684～691 行）；
 *   - 候选提交到最近命中：第 206～222 行 copy_candidate_to_closest；
 *   - 命中即停（ACCEPT_FIRST_HIT_AND_END_SEARCH）：第 224～241 行
 *     insert_terminate_on_first_hit；
 *   - confirm_intersection 与 generate_intersection：第 243～263 行；
 *   - initialize 的判空地址与 bvh_offset 的读取：第 267～347 行
 *     lower_rq_initialize（判空照第 297～301 行）；
 *   - 各字段读出（lower_rq_load 的逐值换算）：第 349～430 行；
 *   - proceed 的遍历参数与回调：第 432～603 行（栈的两种放法在本文件里只填
 *     panvk_rt_stack 的四个字段，读写由 panvk_build_ray_traversal 生成；
 *     T11/T12 的接口没有 RADV 的 stack_store_cb 与 stack_load_cb）；
 *   - terminate：第 605～609 行；
 *   - 遍历指令逐条替换与收尾三遍（split_struct_vars、global_vars_to_local、
 *     vars_to_ssa）：第 611～717 行。
 *
 * 与 RADV 不同处：
 *   - cull_mask 存 8 位原值不左移 24 位（RADV 在第 278 行左移）。panvk 的
 *     panvk_nir_rt_instance_cull 收原值、函数内左移，遍历参数也收原值；
 *   - bvh_base 存 BVH 起点地址右移 3 位（RADV 存 64 位地址，结点号加上地址）。
 *     panvk 遍历的结点号约定见 panvk_nir_rt.h；右移 3 位后与底层结构的 bvh_ptr
 *     同一单位，结点号相加即可取地址；
 *   - 没有 RADV 的 use_bvh_stack_rtn（AMD 的硬件栈指令 ds_bvh_stack_rtn，
 *     Mali 没有）：第 165～166 行按 32 对齐工作组大小、第 174～183 行的硬件栈
 *     地址上限判定都不做；共享栈的判定里另加"工作组大小已知"（LocalSizeId 的
 *     着色器 info.workgroup_size_variable 为真，每条光线的栈基址与一行的大小
 *     都不再是常量，照放会写错位置，只能放私有内存）；
 *   - 回调直接 nir_jump 跳出遍历循环（panvk_nir_rt.h 的回调约定）。RADV 在
 *     use_bvh_stack_rtn 时改存 break_flag（第 452～455、482～485 行）给硬件
 *     栈那一支用，本驱动没有硬件栈，两种情形都是跳出循环；
 *   - 实例字段取自 pan_bvh_instance_node：custom index 在第 8 字节、instance_id
 *     在第 64 字节、世界到物体矩阵在第 16 字节、物体到世界矩阵在第 80 字节
 *     （RADV 的三个 load_* 辅助在 radv_nir_rt_common.c，格式不同）。矩阵乘法
 *     的写法与 panvk_nir_rt.c 的 panvk_nir_rt_vec3_mat_mult 相同（该函数是
 *     文件内私有，这里复制一份，两边必须保持一致）；
 *   - 三角形顶点位置（OpRayQueryGetIntersectionTriangleVertexPositionsKHR）从
 *     命中的三角形结点读 coords（第 421～424 行 RADV 的
 *     radv_load_vertex_position 同一做法）。本驱动不报
 *     VK_KHR_ray_tracing_position_fetch，规范上应用不该用到；实现它而不走
 *     UNREACHABLE，是因为 spirv_to_nir 的能力表不拦这条指令
 *     （spv.capability.RayQueryPositionFetchKHR 缺省放行），
 *     不设特性硬用到这里时不能让带断言的构建崩掉进程。
 */

#include <string.h>

#include "nir/nir.h"
#include "nir/nir_builder.h"

#include "util/hash_table.h"
#include "util/u_math.h"

#include "compiler/spirv/spirv.h"

#include "bvh/pan_bvh.h"
#include "panvk_nir_rt.h"
#include "panvk_rt_tuning.h"

/* 私有栈的项数，照 RADV 的 MAX_SCRATCH_STACK_ENTRY_COUNT（第 18～21 行）：遍历
 * 支持按父链接回溯，超过这项数时从栈里丢掉的待访问结点经回溯找回，只是变慢。
 *
 * 数组形式的 rayQueryEXT[N] 每项都要在暂存区里存一份独立状态，而 Valhall 的
 * packed TLS 按 16 字节（vec4）排布标量数组：若沿用 76 个标量与数十个标量字段，
 * rayQueryEXT[48] 会占 73728 B（取 2 的幂 128 KiB -> 整块 TLS 4.75 GiB 超出 4 GiB
 * VA 窗口）。数组形式改用紧排的 uvec4 字段与 8 项（2 个 uvec4）短栈，单条状态
 * 压进 10～15 个 uvec4（rayQueryEXT[48] 落到 7680～11520 B，整块 TLS 304～608 MiB）。
 * 标量形式的 rayQueryEXT 保持原样，不改变单查询与 rqt_call/unnamed 的行为。 */
#define PANVK_RT_MAX_SCRATCH_STACK_ENTRIES 76
#define PANVK_RT_ARRAY_SCRATCH_STACK_ENTRIES 8

enum panvk_ray_intersection_field {
   panvk_ray_intersection_primitive_addr,
   panvk_ray_intersection_primitive_id,
   panvk_ray_intersection_geometry_id_and_flags,
   panvk_ray_intersection_instance_addr,
   panvk_ray_intersection_intersection_type,
   panvk_ray_intersection_opaque,
   panvk_ray_intersection_frontface,
   panvk_ray_intersection_sbt_offset_and_flags,
   panvk_ray_intersection_barycentrics,
   panvk_ray_intersection_t,
   panvk_ray_intersection_field_count,
};

static const glsl_type *
panvk_get_intersection_type(void)
{
   glsl_struct_field fields[panvk_ray_intersection_field_count];

#define FIELD(field_name, field_type)                                  \
   fields[panvk_ray_intersection_##field_name] = (glsl_struct_field){  \
      .type = field_type,                                              \
      .name = #field_name,                                             \
   }

   FIELD(primitive_addr, glsl_uint64_t_type());
   FIELD(primitive_id, glsl_uint_type());
   FIELD(geometry_id_and_flags, glsl_uint_type());
   FIELD(instance_addr, glsl_uint64_t_type());
   FIELD(intersection_type, glsl_uint_type());
   FIELD(opaque, glsl_bool_type());
   FIELD(frontface, glsl_bool_type());
   FIELD(sbt_offset_and_flags, glsl_uint_type());
   FIELD(barycentrics, glsl_vec2_type());
   FIELD(t, glsl_float_type());

#undef FIELD

   return glsl_struct_type(fields, panvk_ray_intersection_field_count,
                           "intersection", false);
}

enum panvk_ray_query_field {
   panvk_ray_query_root_bvh_base,
   panvk_ray_query_flags,
   panvk_ray_query_cull_mask,
   panvk_ray_query_origin,
   panvk_ray_query_tmin,
   panvk_ray_query_direction,
   panvk_ray_query_incomplete,
   panvk_ray_query_candidate,
   panvk_ray_query_closest,
   panvk_ray_query_trav_origin,
   panvk_ray_query_trav_direction,
   panvk_ray_query_trav_bvh_base,
   panvk_ray_query_trav_stack,
   panvk_ray_query_trav_top_stack,
   panvk_ray_query_trav_stack_low_watermark,
   panvk_ray_query_trav_current_node,
   panvk_ray_query_trav_previous_node,
   panvk_ray_query_trav_instance_top_node,
   panvk_ray_query_trav_instance_bottom_node,
   panvk_ray_query_stack,
   panvk_ray_query_field_count,
};

static const glsl_type *
panvk_get_ray_query_type(void)
{
   glsl_struct_field fields[panvk_ray_query_field_count];

   const glsl_type *intersection_type = panvk_get_intersection_type();

#define FIELD(field_name, field_type)                                  \
   fields[panvk_ray_query_##field_name] = (glsl_struct_field){         \
      .type = field_type,                                              \
      .name = #field_name,                                             \
   }

   FIELD(root_bvh_base, glsl_uint64_t_type());
   FIELD(flags, glsl_uint_type());
   /* 8 位原值（0～255），不左移：panvk_nir_rt_instance_cull 在函数内左移。 */
   FIELD(cull_mask, glsl_uint_type());
   FIELD(origin, glsl_vec_type(3));
   FIELD(tmin, glsl_float_type());
   FIELD(direction, glsl_vec_type(3));
   FIELD(incomplete, glsl_bool_type());
   FIELD(candidate, intersection_type);
   FIELD(closest, intersection_type);
   FIELD(trav_origin, glsl_vec_type(3));
   FIELD(trav_direction, glsl_vec_type(3));
   /* BVH 起点地址右移 3 位（panvk_nir_rt.h 的结点号约定）。 */
   FIELD(trav_bvh_base, glsl_uint64_t_type());
   FIELD(trav_stack, glsl_uint_type());
   FIELD(trav_top_stack, glsl_uint_type());
   FIELD(trav_stack_low_watermark, glsl_uint_type());
   FIELD(trav_current_node, glsl_uint_type());
   FIELD(trav_previous_node, glsl_uint_type());
   FIELD(trav_instance_top_node, glsl_uint_type());
   FIELD(trav_instance_bottom_node, glsl_uint_type());
   /* 私有栈的存储；共享栈的项数在 build 里定，不进状态结构体。 */
   FIELD(stack, glsl_array_type(glsl_uint_type(),
                                PANVK_RT_MAX_SCRATCH_STACK_ENTRIES, 0));

#undef FIELD

   return glsl_struct_type(fields, panvk_ray_query_field_count, "ray_query",
                           false);
}

#define isec_deref(b, deref, field)                                    \
   nir_build_deref_struct(b, deref, panvk_ray_intersection_##field)
#define isec_load(b, deref, field)                                     \
   nir_load_deref(b, isec_deref(b, deref, field))
#define isec_store(b, deref, field, value)                             \
   nir_store_deref(b, isec_deref(b, deref, field), value,              \
                   BITFIELD_MASK(value->num_components))
#define isec_copy(b, dst, src, field)                                  \
   nir_copy_deref(b, isec_deref(b, dst, field), isec_deref(b, src, field))

#define rq_deref(b, deref, field)                                      \
   nir_build_deref_struct(b, deref, panvk_ray_query_##field)
#define rq_load(b, deref, field)                                       \
   nir_load_deref(b, rq_deref(b, deref, field))
#define rq_store(b, deref, field, value)                               \
   nir_store_deref(b, rq_deref(b, deref, field), value,                \
                   BITFIELD_MASK(value->num_components))

enum panvk_packed_rq_field {
   /* origin.xyz, tmin */
   panvk_prq_w0,
   /* direction.xyz, flags */
   panvk_prq_w1,
   /* trav_origin.xyz, (cull_mask & 0xff) | (incomplete ? 0x100 : 0) */
   panvk_prq_w2,
   /* trav_direction.xyz, candidate.sbt_offset_and_flags */
   panvk_prq_w3,
   /* root_bvh_base (xy), trav_bvh_base (zw) */
   panvk_prq_w4,
   /* trav_stack, trav_top_stack, trav_stack_low_watermark, trav_current_node */
   panvk_prq_w5,
   /* trav_previous_node, trav_instance_top_node, trav_instance_bottom_node,
    * closest.t */
   panvk_prq_w6,
   /* candidate.instance_addr (xy), closest.instance_addr (zw) */
   panvk_prq_w7,
   /* candidate: primitive_id, geometry_id_and_flags, t, intersection_type */
   panvk_prq_w8,
   /* candidate: barycentrics (xy), opaque (z), frontface (w) */
   panvk_prq_w9,
   /* candidate.primitive_addr (xy), closest.primitive_addr (zw) */
   panvk_prq_w10,
   /* closest: sbt_offset_and_flags, primitive_id, geometry_id_and_flags,
    * intersection_type */
   panvk_prq_w11,
   /* closest: barycentrics (xy), opaque (z), frontface (w) */
   panvk_prq_w12,
   /* 8 项短栈，按 uvec4[2] 紧排（4 项占 16 字节） */
   panvk_prq_stack,
   panvk_prq_field_count,
};

static const glsl_type *
panvk_get_packed_ray_query_type(void)
{
   glsl_struct_field fields[panvk_prq_field_count];
   const glsl_type *uvec4_type = glsl_vector_type(GLSL_TYPE_UINT, 4);

#define PFIELD(field_name, field_type)                                         \
   fields[panvk_prq_##field_name] = (glsl_struct_field){                       \
      .type = field_type,                                                      \
      .name = #field_name,                                                     \
   }

   PFIELD(w0, uvec4_type);
   PFIELD(w1, uvec4_type);
   PFIELD(w2, uvec4_type);
   PFIELD(w3, uvec4_type);
   PFIELD(w4, uvec4_type);
   PFIELD(w5, uvec4_type);
   PFIELD(w6, uvec4_type);
   PFIELD(w7, uvec4_type);
   PFIELD(w8, uvec4_type);
   PFIELD(w9, uvec4_type);
   PFIELD(w10, uvec4_type);
   PFIELD(w11, uvec4_type);
   PFIELD(w12, uvec4_type);
   PFIELD(stack, glsl_array_type(uvec4_type,
                                 PANVK_RT_ARRAY_SCRATCH_STACK_ENTRIES / 4, 0));

#undef PFIELD

   return glsl_struct_type(fields, panvk_prq_field_count, "ray_query_packed",
                           false);
}

#define prq_deref(b, deref, field)                                             \
   nir_build_deref_struct(b, deref, panvk_prq_##field)
#define prq_load(b, deref, field)                                              \
   nir_load_deref(b, prq_deref(b, deref, field))
#define prq_store(b, deref, field, value, mask)                                \
   nir_store_deref(b, prq_deref(b, deref, field), value, mask)

/* 一条光线查询的降低状态，照 RADV 的 struct ray_query_vars（第 144～153 行），
 * 去掉 use_bvh_stack_rtn（没有硬件栈）。 */
struct panvk_ray_query_vars {
   nir_variable *var;

   bool shared_stack;
   bool packed;
   /* 共享栈：本查询的栈区在共享内存里的字节基址。 */
   uint32_t shared_base;
   uint32_t stack_entries;

   nir_intrinsic_instr *initialize;
};

/* 栈的放法，照 RADV 的 init_ray_query_vars（第 155～195 行）：计算着色器、
 * 工作组大小已知、私有数组形式的查询（数组里每条都要一份栈）排除后，共享内存
 * 放得下就放共享内存，否则放私有内存（76 项）。
 *
 * 共享栈每条光线的项数由 RK_VK_RT_STACK 的后一项定：为 0
 * （auto）时照起点的规则取 16 项，一个着色器里有多个光线查询时取 8 项；为 4～64
 * 时每条光线一律取这个项数，不再按光线查询的个数分档。放不下时照起点改放私有
 * 栈，不因旋钮把工作组的共享内存顶过上限。 */
static void
init_ray_query_vars(nir_shader *shader, const glsl_type *opaque_type,
                    struct panvk_ray_query_vars *dst, const char *base_name,
                    uint32_t max_shared_size)
{
   memset(dst, 0, sizeof(*dst));

   const struct panvk_rt_tuning *tuning = panvk_rt_tuning_get();

   uint32_t workgroup_size = (uint32_t)shader->info.workgroup_size[0] *
                             (uint32_t)shader->info.workgroup_size[1] *
                             (uint32_t)shader->info.workgroup_size[2];
   uint32_t shared_stack_entries =
      tuning->stack_ray_query != 0
         ? (uint32_t)tuning->stack_ray_query
         : (shader->info.ray_queries == 1 ? 16u : 8u);
   uint32_t shared_stack_size = workgroup_size * shared_stack_entries * 4;
   uint32_t shared_offset = align(shader->info.shared_size, 4);

   const bool is_array = glsl_type_is_array(opaque_type);

   if (is_array) {
      dst->packed = true;
      dst->stack_entries = PANVK_RT_ARRAY_SCRATCH_STACK_ENTRIES;
   } else if (shader->info.stage != MESA_SHADER_COMPUTE ||
              shader->info.workgroup_size_variable ||
              shared_offset + shared_stack_size > max_shared_size) {
      dst->stack_entries = PANVK_RT_MAX_SCRATCH_STACK_ENTRIES;
   } else {
      dst->shared_stack = true;
      dst->shared_base = shared_offset;
      dst->stack_entries = shared_stack_entries;

      shader->info.shared_size = shared_offset + shared_stack_size;
   }

   const glsl_type *elem_type = dst->packed ? panvk_get_packed_ray_query_type()
                                            : panvk_get_ray_query_type();
   const glsl_type *type = glsl_type_wrap_in_arrays(elem_type, opaque_type);
   dst->var = nir_variable_create(shader, nir_var_shader_temp, type, base_name);
}

static void
lower_ray_query(nir_shader *shader, nir_variable *ray_query,
                struct hash_table *ht, uint32_t max_shared_size)
{
   struct panvk_ray_query_vars *vars = ralloc(ht, struct panvk_ray_query_vars);

   init_ray_query_vars(shader, ray_query->type, vars,
                       ray_query->name == NULL ? "" : ray_query->name,
                       max_shared_size);

   _mesa_hash_table_insert(ht, ray_query, vars);
}

static void
copy_candidate_to_closest(nir_builder *b, nir_deref_instr *rq)
{
   nir_deref_instr *closest = rq_deref(b, rq, closest);
   nir_deref_instr *candidate = rq_deref(b, rq, candidate);

   isec_copy(b, closest, candidate, primitive_addr);
   isec_copy(b, closest, candidate, primitive_id);
   isec_copy(b, closest, candidate, geometry_id_and_flags);
   isec_copy(b, closest, candidate, instance_addr);
   isec_copy(b, closest, candidate, intersection_type);
   isec_copy(b, closest, candidate, opaque);
   isec_copy(b, closest, candidate, frontface);
   isec_copy(b, closest, candidate, sbt_offset_and_flags);
   isec_copy(b, closest, candidate, barycentrics);
   isec_copy(b, closest, candidate, t);
}

/* 命中即停：ACCEPT_FIRST_HIT_AND_END_SEARCH 位（或回调带来的同语义）置
 * incomplete 为假并跳出遍历循环，照 RADV 的 insert_terminate_on_first_hit
 * （第 224～241 行）。ray_flags 为 NULL 时读光线查询里的 flags（confirm 与
 * generate 两处没有遍历传来的编译期判定，照第 230～232 行）。 */
static void
insert_terminate_on_first_hit(nir_builder *b, nir_deref_instr *rq,
                              const struct panvk_rt_ray_flags *ray_flags,
                              bool break_on_terminate)
{
   nir_def *terminate_on_first_hit;
   if (ray_flags)
      terminate_on_first_hit = ray_flags->terminate_on_first_hit;
   else
      terminate_on_first_hit =
         nir_test_mask(b, rq_load(b, rq, flags),
                       SpvRayFlagsTerminateOnFirstHitKHRMask);

   nir_push_if(b, terminate_on_first_hit);
   {
      rq_store(b, rq, incomplete, nir_imm_false(b));
      if (break_on_terminate)
         nir_jump(b, nir_jump_break);
   }
   nir_pop_if(b, NULL);
}

static void
lower_rq_confirm_intersection(nir_builder *b, nir_deref_instr *rq)
{
   copy_candidate_to_closest(b, rq);
   insert_terminate_on_first_hit(b, rq, NULL, false);
}

static void
lower_rq_generate_intersection(nir_builder *b, nir_intrinsic_instr *instr,
                               nir_deref_instr *rq)
{
   nir_deref_instr *closest = rq_deref(b, rq, closest);

   nir_push_if(b,
               nir_iand(b, nir_fge(b, isec_load(b, closest, t), instr->src[1].ssa),
                        nir_fge(b, instr->src[1].ssa, rq_load(b, rq, tmin))));
   {
      copy_candidate_to_closest(b, rq);
      insert_terminate_on_first_hit(b, rq, NULL, false);
      isec_store(b, closest, t, instr->src[1].ssa);
   }
   nir_pop_if(b, NULL);
}

enum panvk_rq_intersection_type {
   intersection_type_none,
   intersection_type_triangle,
   intersection_type_aabb
};

static void
lower_rq_initialize(nir_builder *b, nir_intrinsic_instr *instr,
                    struct panvk_ray_query_vars *vars, nir_deref_instr *rq)
{
   nir_deref_instr *closest = rq_deref(b, rq, closest);
   nir_deref_instr *candidate = rq_deref(b, rq, candidate);

   /* cull_mask 存 8 位原值：与 RADV 第 278 行的左移不同，见文件头。 */
   rq_store(b, rq, flags, instr->src[2].ssa);
   rq_store(b, rq, cull_mask, instr->src[3].ssa);

   rq_store(b, rq, origin, instr->src[4].ssa);
   rq_store(b, rq, trav_origin, instr->src[4].ssa);

   rq_store(b, rq, tmin, instr->src[5].ssa);

   rq_store(b, rq, direction, instr->src[6].ssa);
   rq_store(b, rq, trav_direction, instr->src[6].ssa);

   isec_store(b, closest, t, instr->src[7].ssa);
   isec_store(b, closest, intersection_type,
              nir_imm_int(b, intersection_type_none));

   /* 描述符第 0～7 字节的 64 位地址（T10）：此处还是 load_vulkan_descriptor 的
    * 结果，地址在本降低之后的 panvk_per_arch(nir_lower_descriptors) 里从描述符
    * 读出；空描述符读回 0。radv_nir_lower_ray_queries.c 第 291～310 行在描述符
    * 降低之前做同一组运算，两边一致。 */
   nir_def *accel_struct = instr->src[1].ssa;

   /* 未命中时不进遍历，实例数据的读取用加速结构地址顶着，不落到空指针上
    * （照 RADV 第 293～295 行）。 */
   isec_store(b, closest, instance_addr, accel_struct);
   isec_store(b, candidate, instance_addr, accel_struct);

   nir_def *accel_struct_non_null = nir_ine_imm(b, accel_struct, 0);

   nir_def *zero = nir_imm_int(b, 0);
   nir_def *bvh_offset = NULL;
   nir_push_if(b, accel_struct_non_null);
   {
      /* 头部第 0 字节起是 bvh_offset（T8）。 */
      bvh_offset = nir_load_global(
         b, 1, 32, nir_iadd_imm(b, accel_struct,
                                offsetof(struct pan_accel_struct_header,
                                         bvh_offset)),
         .access = ACCESS_NON_WRITEABLE);
   }
   nir_pop_if(b, NULL);
   bvh_offset = nir_if_phi(b, bvh_offset, zero);

   /* 空地址不读：判空之后才取 bvh_offset，bvh_base 落成 0，incomplete 为假，
    * Proceed 直接返回未命中（设计第 4 条）。 */
   nir_def *bvh_base =
      nir_ushr_imm(b, nir_iadd(b, accel_struct, nir_u2u64(b, bvh_offset)), 3);
   rq_store(b, rq, root_bvh_base, bvh_base);
   rq_store(b, rq, trav_bvh_base, bvh_base);

   if (vars->shared_stack) {
      /* 每条光线的栈基址是本通道号乘 4 字节（"lane×4 起、wg×4 步进"，见
       * panvk_nir_rt.h 的 panvk_rt_stack），照 RADV 第 316～330 行去掉
       * use_bvh_stack_rtn 一支。 */
      nir_def *stack_idx = nir_load_local_invocation_index(b);
      nir_def *base_offset = nir_imul_imm(b, stack_idx, sizeof(uint32_t));
      rq_store(b, rq, trav_stack, base_offset);
      rq_store(b, rq, trav_stack_low_watermark, base_offset);
   } else {
      rq_store(b, rq, trav_stack, nir_imm_int(b, 0));
      rq_store(b, rq, trav_stack_low_watermark, nir_imm_int(b, 0));
   }

   rq_store(b, rq, trav_current_node, nir_imm_int(b, PAN_BVH_ROOT_NODE));
   rq_store(b, rq, trav_previous_node, nir_imm_int(b, PAN_BVH_INVALID_NODE));
   rq_store(b, rq, trav_instance_top_node, nir_imm_int(b, PAN_BVH_INVALID_NODE));
   rq_store(b, rq, trav_instance_bottom_node,
            nir_imm_int(b, PANVK_RT_NO_INSTANCE_ROOT));

   rq_store(b, rq, trav_top_stack, nir_imm_int(b, -1));

   rq_store(b, rq, incomplete, accel_struct_non_null);

   vars->initialize = instr;
}

/* 读实例结点里的矩阵：offset 是 wto_matrix 或 otw_matrix 的结点内偏移，三行
 * 行主序 3x4，每行一个 vec4（见 pan_bvh.h 的 pan_bvh_instance_node）。 */
static void
panvk_rq_load_matrix(nir_builder *b, nir_def *instance_addr, uint32_t offset,
                     nir_def *rows[3])
{
   for (unsigned i = 0; i < 3; i++) {
      rows[i] = nir_load_global(
         b, 4, 32, nir_iadd_imm(b, instance_addr, offset + i * 16),
         .align_mul = 16, .align_offset = 0);
   }
}

/* 三维向量与三行行主序 3x4 矩阵相乘，与 panvk_nir_rt.c 的
 * panvk_nir_rt_vec3_mat_mult 相同（那边是文件内私有，见文件头）。 */
static nir_def *
panvk_rq_vec3_mat_mult(nir_builder *b, nir_def *vec, nir_def *matrix[3],
                       bool translation)
{
   nir_def *result_components[3] = {
      nir_channel(b, matrix[0], 3),
      nir_channel(b, matrix[1], 3),
      nir_channel(b, matrix[2], 3),
   };

   for (unsigned i = 0; i < 3; ++i) {
      for (unsigned j = 0; j < 3; ++j) {
         nir_def *v = nir_fmul(b, nir_channels(b, vec, 1 << j),
                               nir_channels(b, matrix[i], 1 << j));
         result_components[i] =
            (translation || j) ? nir_fadd(b, result_components[i], v) : v;
      }
   }

   return nir_vec(b, result_components, 3);
}

static nir_def *
lower_rq_load(nir_builder *b, nir_intrinsic_instr *instr, nir_deref_instr *rq)
{
   bool committed = nir_intrinsic_committed(instr);

   nir_deref_instr *candidate = rq_deref(b, rq, candidate);
   nir_deref_instr *intersection =
      committed ? rq_deref(b, rq, closest) : candidate;

   uint32_t column = nir_intrinsic_column(instr);

   nir_ray_query_value value = nir_intrinsic_ray_query_value(instr);
   switch (value) {
   case nir_ray_query_value_flags:
      return rq_load(b, rq, flags);
   case nir_ray_query_value_intersection_barycentrics:
      return isec_load(b, intersection, barycentrics);
   case nir_ray_query_value_intersection_candidate_aabb_opaque:
      return nir_iand(
         b, isec_load(b, candidate, opaque),
         nir_ieq_imm(b, isec_load(b, candidate, intersection_type),
                     intersection_type_aabb));
   case nir_ray_query_value_intersection_front_face:
      return isec_load(b, intersection, frontface);
   case nir_ray_query_value_intersection_geometry_index:
      return nir_iand_imm(b, isec_load(b, intersection, geometry_id_and_flags),
                          0xFFFFFF);
   case nir_ray_query_value_intersection_instance_custom_index: {
      /* 实例结点第 8 字节起是 custom_instance_and_mask，低 24 位是应用给的
       * 实例号（见 pan_bvh.h）。 */
      nir_def *instance_addr = isec_load(b, intersection, instance_addr);
      nir_def *and_mask = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, instance_addr,
                      offsetof(struct pan_bvh_instance_node,
                               custom_instance_and_mask)),
         .align_mul = 8, .align_offset = 0);
      return nir_iand_imm(b, and_mask, 0xFFFFFF);
   }
   case nir_ray_query_value_intersection_instance_id: {
      /* 实例结点第 64 字节的 instance_id：编码时写的是 TLAS 构建里该实例的
       * 全局调用号（src/vulkan/runtime/bvh/leaf.h），即规范的 InstanceId。 */
      nir_def *instance_addr = isec_load(b, intersection, instance_addr);
      nir_def *id = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, instance_addr,
                      offsetof(struct pan_bvh_instance_node, instance_id)),
         .align_mul = 64, .align_offset = 0);
      return nir_iand_imm(b, id, 0xFFFFFF);
   }
   case nir_ray_query_value_intersection_instance_sbt_index:
      return nir_iand_imm(b, isec_load(b, intersection, sbt_offset_and_flags),
                          0xFFFFFF);
   case nir_ray_query_value_intersection_object_ray_direction: {
      nir_def *wto_matrix[3];
      panvk_rq_load_matrix(
         b, isec_load(b, intersection, instance_addr),
         offsetof(struct pan_bvh_instance_node, wto_matrix), wto_matrix);
      return panvk_rq_vec3_mat_mult(b, rq_load(b, rq, direction), wto_matrix,
                                    false);
   }
   case nir_ray_query_value_intersection_object_ray_origin: {
      nir_def *wto_matrix[3];
      panvk_rq_load_matrix(
         b, isec_load(b, intersection, instance_addr),
         offsetof(struct pan_bvh_instance_node, wto_matrix), wto_matrix);
      return panvk_rq_vec3_mat_mult(b, rq_load(b, rq, origin), wto_matrix,
                                    true);
   }
   case nir_ray_query_value_intersection_object_to_world: {
      nir_def *otw_matrix[3];
      panvk_rq_load_matrix(
         b, isec_load(b, intersection, instance_addr),
         offsetof(struct pan_bvh_instance_node, otw_matrix), otw_matrix);
      return nir_vec3(b, nir_channel(b, otw_matrix[0], column),
                      nir_channel(b, otw_matrix[1], column),
                      nir_channel(b, otw_matrix[2], column));
   }
   case nir_ray_query_value_intersection_primitive_index:
      return isec_load(b, intersection, primitive_id);
   case nir_ray_query_value_intersection_t:
      return isec_load(b, intersection, t);
   case nir_ray_query_value_intersection_type: {
      nir_def *intersection_type = isec_load(b, intersection, intersection_type);
      if (!committed)
         intersection_type = nir_iadd_imm(b, intersection_type, -1);

      return intersection_type;
   }
   case nir_ray_query_value_intersection_world_to_object: {
      nir_def *wto_matrix[3];
      panvk_rq_load_matrix(
         b, isec_load(b, intersection, instance_addr),
         offsetof(struct pan_bvh_instance_node, wto_matrix), wto_matrix);

      nir_def *vals[3];
      for (unsigned i = 0; i < 3; ++i)
         vals[i] = nir_channel(b, wto_matrix[i], column);

      return nir_vec(b, vals, 3);
   }
   case nir_ray_query_value_tmin:
      return rq_load(b, rq, tmin);
   case nir_ray_query_value_world_ray_direction:
      return rq_load(b, rq, direction);
   case nir_ray_query_value_world_ray_origin:
      return rq_load(b, rq, origin);
   case nir_ray_query_value_intersection_triangle_vertex_positions: {
      /* 三角形结点第 0 字节起是 coords[3][3]，第 column 个顶点的三个坐标。
       * 见文件头：不报 VK_KHR_ray_tracing_position_fetch 时规范上到不了这里。 */
      nir_def *primitive_addr = isec_load(b, intersection, primitive_addr);
      return nir_load_global(b, 3, 32,
                             nir_iadd_imm(b, primitive_addr, column * 12),
                             .align_mul = 4, .align_offset = 0);
   }
   default:
      UNREACHABLE("Invalid nir_ray_query_value!");
   }

   return NULL;
}

/* 回调的透传数据，照 RADV 的 struct traversal_data（第 432～436 行）。 */
struct panvk_rq_traversal_data {
   nir_deref_instr *rq;
};

/* AABB 命中的回调，照 RADV 的 handle_candidate_aabb（第 438～456 行）：命中
 * 交回候选后暂停遍历（直接跳出循环，见文件头），程序化图元一律交回着色器。 */
static void
handle_candidate_aabb(nir_builder *b,
                      struct panvk_rt_leaf_intersection *intersection,
                      const struct panvk_ray_traversal_args *args)
{
   struct panvk_rq_traversal_data *data = args->data;

   nir_deref_instr *candidate = rq_deref(b, data->rq, candidate);

   isec_store(b, candidate, primitive_addr, intersection->node_addr);
   isec_store(b, candidate, primitive_id, intersection->primitive_id);
   isec_store(b, candidate, geometry_id_and_flags,
              intersection->geometry_id_and_flags);
   isec_store(b, candidate, opaque, intersection->opaque);
   isec_store(b, candidate, intersection_type,
              nir_imm_int(b, intersection_type_aabb));

   nir_jump(b, nir_jump_break);
}

/* 三角形命中的回调，照 RADV 的 handle_candidate_triangle（第 458～488 行）：
 * 不透明的直接提交并按命中即停结束，非不透明的交回候选后暂停遍历。提交更新
 * tmax 是靠 closest.t 存进遍历的 tmax 变量（见 proceed），t < tmax 与 tmin 的
 * 区间判定由遍历的三角形一节做过才调到回调（设计第 4 条）。 */
static void
handle_candidate_triangle(
   nir_builder *b, struct panvk_rt_triangle_intersection *intersection,
   const struct panvk_ray_traversal_args *args,
   const struct panvk_rt_ray_flags *ray_flags)
{
   struct panvk_rq_traversal_data *data = args->data;

   nir_deref_instr *candidate = rq_deref(b, data->rq, candidate);

   isec_store(b, candidate, barycentrics, intersection->barycentrics);
   isec_store(b, candidate, primitive_addr, intersection->base.node_addr);
   isec_store(b, candidate, primitive_id, intersection->base.primitive_id);
   isec_store(b, candidate, geometry_id_and_flags,
              intersection->base.geometry_id_and_flags);
   isec_store(b, candidate, t, intersection->t);
   isec_store(b, candidate, opaque, intersection->base.opaque);
   isec_store(b, candidate, frontface, intersection->frontface);
   isec_store(b, candidate, intersection_type,
              nir_imm_int(b, intersection_type_triangle));

   nir_push_if(b, intersection->base.opaque);
   {
      copy_candidate_to_closest(b, data->rq);
      insert_terminate_on_first_hit(b, data->rq, ray_flags, true);
   }
   nir_push_else(b, NULL);
   {
      nir_jump(b, nir_jump_break);
   }
   nir_pop_if(b, NULL);
}

static nir_def *
lower_rq_proceed(nir_builder *b, nir_intrinsic_instr *instr,
                 struct panvk_ray_query_vars *vars, nir_deref_instr *rq)
{
   nir_deref_instr *closest = rq_deref(b, rq, closest);
   nir_deref_instr *candidate = rq_deref(b, rq, candidate);

   nir_metadata_require(nir_cf_node_get_function(&instr->instr.block->cf_node),
                        nir_metadata_dominance);

   /* 掩码恒为 0xff 时让遍历不生成实例掩码的比较，照 RADV 第 523～528 行。 */
   bool ignore_cull_mask = false;
   if (vars->initialize &&
       nir_block_dominates(vars->initialize->instr.block, instr->instr.block)) {
      nir_src cull_mask = vars->initialize->src[3];
      if (nir_src_is_const(cull_mask) && nir_src_as_uint(cull_mask) == 0xFF)
         ignore_cull_mask = true;
   }

   nir_variable *inv_dir =
      nir_local_variable_create(b->impl, glsl_vector_type(GLSL_TYPE_FLOAT, 3),
                                "inv_dir");
   nir_store_var(b, inv_dir, panvk_nir_rt_inv_dir(b, rq_load(b, rq, trav_direction)),
                 0x7);

   struct panvk_ray_traversal_vars trav_vars = {
      /* tmax 就是最初命中的 t：提交命中时 closest.t 更新，遍历按它剔除
       * （panvk_nir_rt.h 对 tmax 的说明）。 */
      .tmax = isec_deref(b, closest, t),
      .origin = rq_deref(b, rq, trav_origin),
      .dir = rq_deref(b, rq, trav_direction),
      .inv_dir = nir_build_deref_var(b, inv_dir),
      .bvh_base = rq_deref(b, rq, trav_bvh_base),
      .stack = rq_deref(b, rq, trav_stack),
      .top_stack = rq_deref(b, rq, trav_top_stack),
      .stack_low_watermark = rq_deref(b, rq, trav_stack_low_watermark),
      .current_node = rq_deref(b, rq, trav_current_node),
      .previous_node = rq_deref(b, rq, trav_previous_node),
      .instance_top_node = rq_deref(b, rq, trav_instance_top_node),
      .instance_bottom_node = rq_deref(b, rq, trav_instance_bottom_node),
      .instance_addr = isec_deref(b, candidate, instance_addr),
      .sbt_offset_and_flags = isec_deref(b, candidate, sbt_offset_and_flags),
   };

   struct panvk_rq_traversal_data data = {
      .rq = rq,
   };

   /* 光线标志与掩码在运行期改不了（flags 只在 initialize 写一次），两个
    * 编译期化简的位都为 0；栈的步长照 RADV 第 576～587 行去掉
    * use_bvh_stack_rtn 一支。 */
   uint32_t workgroup_size =
      (uint32_t)b->shader->info.workgroup_size[0] *
      (uint32_t)b->shader->info.workgroup_size[1] *
      (uint32_t)b->shader->info.workgroup_size[2];

   struct panvk_ray_traversal_args args = {
      .root_bvh_base = rq_load(b, rq, root_bvh_base),
      .flags = rq_load(b, rq, flags),
      .cull_mask = rq_load(b, rq, cull_mask),
      .origin = rq_load(b, rq, origin),
      .tmin = rq_load(b, rq, tmin),
      .dir = rq_load(b, rq, direction),
      .vars = trav_vars,
      .stack = {
         .kind = vars->shared_stack ? PANVK_RT_STACK_SHARED
                                    : PANVK_RT_STACK_PRIVATE,
         .storage = vars->shared_stack ? NULL : rq_deref(b, rq, stack),
         .base = vars->shared_base,
         .stride = vars->shared_stack ? workgroup_size * 4 : 1,
         .entries = vars->stack_entries,
      },
      .set_flags = 0,
      .unset_flags = 0,
      .ignore_cull_mask = ignore_cull_mask,
      .aabb_cb = handle_candidate_aabb,
      .triangle_cb = handle_candidate_triangle,
      .data = &data,
   };

   nir_push_if(b, rq_load(b, rq, incomplete));
   {
      nir_def *incomplete = panvk_build_ray_traversal(b, &args);
      rq_store(b, rq, incomplete,
               nir_iand(b, rq_load(b, rq, incomplete), incomplete));
   }
   nir_pop_if(b, NULL);

   return rq_load(b, rq, incomplete);
}

static void
lower_rq_terminate(nir_builder *b, nir_intrinsic_instr *instr, nir_deref_instr *rq)
{
   rq_store(b, rq, incomplete, nir_imm_false(b));
}

/* ===== 紧排 uvec4 路径（数组 rayQueryEXT[N] 专用） ===== */

static void
prq_clear_incomplete(nir_builder *b, nir_deref_instr *rq)
{
   nir_def *u = nir_undef(b, 1, 32);
   nir_def *w2 = prq_load(b, rq, w2);
   nir_def *cleared = nir_iand_imm(b, nir_channel(b, w2, 3), ~0x100u);

   prq_store(b, rq, w2, nir_vec4(b, u, u, u, cleared), 0x8);
}

static void
copy_candidate_to_closest_packed(nir_builder *b, nir_deref_instr *rq)
{
   nir_def *u = nir_undef(b, 1, 32);
   nir_def *w3 = prq_load(b, rq, w3);
   nir_def *w7 = prq_load(b, rq, w7);
   nir_def *w8 = prq_load(b, rq, w8);
   nir_def *w9 = prq_load(b, rq, w9);
   nir_def *w10 = prq_load(b, rq, w10);

   prq_store(b, rq, w6, nir_vec4(b, u, u, u, nir_channel(b, w8, 2)), 0x8);
   prq_store(b, rq, w7,
             nir_vec4(b, u, u, nir_channel(b, w7, 0), nir_channel(b, w7, 1)),
             0xc);
   prq_store(b, rq, w10,
             nir_vec4(b, u, u, nir_channel(b, w10, 0), nir_channel(b, w10, 1)),
             0xc);
   prq_store(b, rq, w11,
             nir_vec4(b, nir_channel(b, w3, 3), nir_channel(b, w8, 0),
                      nir_channel(b, w8, 1), nir_channel(b, w8, 3)),
             0xf);
   prq_store(b, rq, w12, w9, 0xf);
}

static void
insert_terminate_on_first_hit_packed(nir_builder *b, nir_deref_instr *rq)
{
   nir_def *flags = nir_channel(b, prq_load(b, rq, w1), 3);

   nir_push_if(b, nir_test_mask(b, flags, SpvRayFlagsTerminateOnFirstHitKHRMask));
   {
      prq_clear_incomplete(b, rq);
   }
   nir_pop_if(b, NULL);
}

static void
lower_rq_confirm_intersection_packed(nir_builder *b, nir_deref_instr *rq)
{
   copy_candidate_to_closest_packed(b, rq);
   insert_terminate_on_first_hit_packed(b, rq);
}

static void
lower_rq_generate_intersection_packed(nir_builder *b, nir_intrinsic_instr *instr,
                                      nir_deref_instr *rq)
{
   nir_def *u = nir_undef(b, 1, 32);
   nir_def *closest_t = nir_channel(b, prq_load(b, rq, w6), 3);
   nir_def *tmin = nir_channel(b, prq_load(b, rq, w0), 3);
   nir_def *hit_t = instr->src[1].ssa;

   nir_push_if(b, nir_iand(b, nir_fge(b, closest_t, hit_t),
                           nir_fge(b, hit_t, tmin)));
   {
      copy_candidate_to_closest_packed(b, rq);
      insert_terminate_on_first_hit_packed(b, rq);
      prq_store(b, rq, w6, nir_vec4(b, u, u, u, hit_t), 0x8);
   }
   nir_pop_if(b, NULL);
}

static void
lower_rq_initialize_packed(nir_builder *b, nir_intrinsic_instr *instr,
                           struct panvk_ray_query_vars *vars,
                           nir_deref_instr *rq)
{
   nir_def *u = nir_undef(b, 1, 32);
   nir_def *accel_struct = instr->src[1].ssa;
   nir_def *flags = instr->src[2].ssa;
   nir_def *cull_mask = nir_iand_imm(b, instr->src[3].ssa, 0xffu);
   nir_def *origin = instr->src[4].ssa;
   nir_def *tmin = instr->src[5].ssa;
   nir_def *dir = instr->src[6].ssa;
   nir_def *tmax = instr->src[7].ssa;

   nir_def *accel_struct_non_null = nir_ine_imm(b, accel_struct, 0);
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *bvh_offset = NULL;

   nir_push_if(b, accel_struct_non_null);
   {
      bvh_offset = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, accel_struct,
                      offsetof(struct pan_accel_struct_header, bvh_offset)),
         .access = ACCESS_NON_WRITEABLE);
   }
   nir_pop_if(b, NULL);
   bvh_offset = nir_if_phi(b, bvh_offset, zero);

   nir_def *bvh_base =
      nir_ushr_imm(b, nir_iadd(b, accel_struct, nir_u2u64(b, bvh_offset)), 3);
   nir_def *bvh_base_2x32 = nir_unpack_64_2x32(b, bvh_base);
   nir_def *accel_2x32 = nir_unpack_64_2x32(b, accel_struct);
   nir_def *cull_and_inc = nir_ior(
      b, cull_mask,
      nir_bcsel(b, accel_struct_non_null, nir_imm_int(b, 0x100), zero));

   prq_store(b, rq, w0,
             nir_vec4(b, nir_channel(b, origin, 0), nir_channel(b, origin, 1),
                      nir_channel(b, origin, 2), tmin),
             0xf);
   prq_store(b, rq, w1,
             nir_vec4(b, nir_channel(b, dir, 0), nir_channel(b, dir, 1),
                      nir_channel(b, dir, 2), flags),
             0xf);
   prq_store(b, rq, w2,
             nir_vec4(b, nir_channel(b, origin, 0), nir_channel(b, origin, 1),
                      nir_channel(b, origin, 2), cull_and_inc),
             0xf);
   prq_store(b, rq, w3,
             nir_vec4(b, nir_channel(b, dir, 0), nir_channel(b, dir, 1),
                      nir_channel(b, dir, 2), u),
             0x7);
   prq_store(b, rq, w4,
             nir_vec4(b, nir_channel(b, bvh_base_2x32, 0),
                      nir_channel(b, bvh_base_2x32, 1),
                      nir_channel(b, bvh_base_2x32, 0),
                      nir_channel(b, bvh_base_2x32, 1)),
             0xf);
   prq_store(b, rq, w5,
             nir_imm_ivec4(b, 0, -1, 0, PAN_BVH_ROOT_NODE), 0xf);
   prq_store(b, rq, w6,
             nir_vec4(b, nir_imm_int(b, PAN_BVH_INVALID_NODE),
                      nir_imm_int(b, PAN_BVH_INVALID_NODE),
                      nir_imm_int(b, PANVK_RT_NO_INSTANCE_ROOT), tmax),
             0xf);
   prq_store(b, rq, w7,
             nir_vec4(b, nir_channel(b, accel_2x32, 0),
                      nir_channel(b, accel_2x32, 1),
                      nir_channel(b, accel_2x32, 0),
                      nir_channel(b, accel_2x32, 1)),
             0xf);
   prq_store(b, rq, w11,
             nir_vec4(b, u, u, u, nir_imm_int(b, intersection_type_none)), 0x8);

   vars->initialize = instr;
}

static nir_def *
prq_load_instance_addr(nir_builder *b, nir_deref_instr *rq, bool committed)
{
   nir_def *w7 = prq_load(b, rq, w7);

   return nir_pack_64_2x32(b, committed ? nir_channels(b, w7, 0xc)
                                        : nir_channels(b, w7, 0x3));
}

static nir_def *
lower_rq_load_packed(nir_builder *b, nir_intrinsic_instr *instr,
                     nir_deref_instr *rq)
{
   bool committed = nir_intrinsic_committed(instr);
   uint32_t column = nir_intrinsic_column(instr);
   nir_ray_query_value value = nir_intrinsic_ray_query_value(instr);

   switch (value) {
   case nir_ray_query_value_flags:
      return nir_channel(b, prq_load(b, rq, w1), 3);
   case nir_ray_query_value_intersection_barycentrics:
      return nir_channels(b, committed ? prq_load(b, rq, w12)
                                       : prq_load(b, rq, w9),
                          0x3);
   case nir_ray_query_value_intersection_candidate_aabb_opaque: {
      nir_def *opaque = nir_ine_imm(b, nir_channel(b, prq_load(b, rq, w9), 2), 0);
      nir_def *is_aabb = nir_ieq_imm(b, nir_channel(b, prq_load(b, rq, w8), 3),
                                     intersection_type_aabb);
      return nir_iand(b, opaque, is_aabb);
   }
   case nir_ray_query_value_intersection_front_face:
      return nir_ine_imm(
         b, nir_channel(b, committed ? prq_load(b, rq, w12)
                                     : prq_load(b, rq, w9),
                        3),
         0);
   case nir_ray_query_value_intersection_geometry_index: {
      nir_def *gid = committed ? nir_channel(b, prq_load(b, rq, w11), 2)
                               : nir_channel(b, prq_load(b, rq, w8), 1);
      return nir_iand_imm(b, gid, 0xFFFFFF);
   }
   case nir_ray_query_value_intersection_instance_custom_index: {
      nir_def *instance_addr = prq_load_instance_addr(b, rq, committed);
      nir_def *and_mask = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, instance_addr,
                      offsetof(struct pan_bvh_instance_node,
                               custom_instance_and_mask)),
         .align_mul = 8, .align_offset = 0);
      return nir_iand_imm(b, and_mask, 0xFFFFFF);
   }
   case nir_ray_query_value_intersection_instance_id: {
      nir_def *instance_addr = prq_load_instance_addr(b, rq, committed);
      nir_def *id = nir_load_global(
         b, 1, 32,
         nir_iadd_imm(b, instance_addr,
                      offsetof(struct pan_bvh_instance_node, instance_id)),
         .align_mul = 64, .align_offset = 0);
      return nir_iand_imm(b, id, 0xFFFFFF);
   }
   case nir_ray_query_value_intersection_instance_sbt_index: {
      nir_def *sbt = committed ? nir_channel(b, prq_load(b, rq, w11), 0)
                               : nir_channel(b, prq_load(b, rq, w3), 3);
      return nir_iand_imm(b, sbt, 0xFFFFFF);
   }
   case nir_ray_query_value_intersection_object_ray_direction: {
      nir_def *wto_matrix[3];
      panvk_rq_load_matrix(b, prq_load_instance_addr(b, rq, committed),
                           offsetof(struct pan_bvh_instance_node, wto_matrix),
                           wto_matrix);
      return panvk_rq_vec3_mat_mult(
         b, nir_channels(b, prq_load(b, rq, w1), 0x7), wto_matrix, false);
   }
   case nir_ray_query_value_intersection_object_ray_origin: {
      nir_def *wto_matrix[3];
      panvk_rq_load_matrix(b, prq_load_instance_addr(b, rq, committed),
                           offsetof(struct pan_bvh_instance_node, wto_matrix),
                           wto_matrix);
      return panvk_rq_vec3_mat_mult(
         b, nir_channels(b, prq_load(b, rq, w0), 0x7), wto_matrix, true);
   }
   case nir_ray_query_value_intersection_object_to_world: {
      nir_def *otw_matrix[3];
      panvk_rq_load_matrix(b, prq_load_instance_addr(b, rq, committed),
                           offsetof(struct pan_bvh_instance_node, otw_matrix),
                           otw_matrix);
      return nir_vec3(b, nir_channel(b, otw_matrix[0], column),
                      nir_channel(b, otw_matrix[1], column),
                      nir_channel(b, otw_matrix[2], column));
   }
   case nir_ray_query_value_intersection_primitive_index:
      return committed ? nir_channel(b, prq_load(b, rq, w11), 1)
                       : nir_channel(b, prq_load(b, rq, w8), 0);
   case nir_ray_query_value_intersection_t:
      return committed ? nir_channel(b, prq_load(b, rq, w6), 3)
                       : nir_channel(b, prq_load(b, rq, w8), 2);
   case nir_ray_query_value_intersection_type: {
      nir_def *itype = committed ? nir_channel(b, prq_load(b, rq, w11), 3)
                                 : nir_channel(b, prq_load(b, rq, w8), 3);
      if (!committed)
         itype = nir_iadd_imm(b, itype, -1);
      return itype;
   }
   case nir_ray_query_value_intersection_world_to_object: {
      nir_def *wto_matrix[3];
      panvk_rq_load_matrix(b, prq_load_instance_addr(b, rq, committed),
                           offsetof(struct pan_bvh_instance_node, wto_matrix),
                           wto_matrix);
      nir_def *vals[3];
      for (unsigned i = 0; i < 3; ++i)
         vals[i] = nir_channel(b, wto_matrix[i], column);
      return nir_vec(b, vals, 3);
   }
   case nir_ray_query_value_tmin:
      return nir_channel(b, prq_load(b, rq, w0), 3);
   case nir_ray_query_value_world_ray_direction:
      return nir_channels(b, prq_load(b, rq, w1), 0x7);
   case nir_ray_query_value_world_ray_origin:
      return nir_channels(b, prq_load(b, rq, w0), 0x7);
   case nir_ray_query_value_intersection_triangle_vertex_positions: {
      nir_def *w10 = prq_load(b, rq, w10);
      nir_def *primitive_addr =
         nir_pack_64_2x32(b, committed ? nir_channels(b, w10, 0xc)
                                       : nir_channels(b, w10, 0x3));
      return nir_load_global(b, 3, 32,
                             nir_iadd_imm(b, primitive_addr, column * 12),
                             .align_mul = 4, .align_offset = 0);
   }
   default:
      UNREACHABLE("Invalid nir_ray_query_value!");
   }

   return NULL;
}

struct panvk_prq_traversal_data {
   nir_deref_instr *rq;
   nir_variable *incomplete;
};

static void
handle_candidate_aabb_packed(nir_builder *b,
                             struct panvk_rt_leaf_intersection *intersection,
                             const struct panvk_ray_traversal_args *args)
{
   struct panvk_prq_traversal_data *data = args->data;
   nir_def *u = nir_undef(b, 1, 32);
   nir_def *addr = nir_unpack_64_2x32(b, intersection->node_addr);

   prq_store(b, data->rq, w8,
             nir_vec4(b, intersection->primitive_id,
                      intersection->geometry_id_and_flags, u,
                      nir_imm_int(b, intersection_type_aabb)),
             0xb);
   prq_store(b, data->rq, w9,
             nir_vec4(b, u, u, nir_b2i32(b, intersection->opaque), u), 0x4);
   prq_store(b, data->rq, w10,
             nir_vec4(b, nir_channel(b, addr, 0), nir_channel(b, addr, 1), u,
                      u),
             0x3);

   nir_jump(b, nir_jump_break);
}

static void
handle_candidate_triangle_packed(
   nir_builder *b, struct panvk_rt_triangle_intersection *intersection,
   const struct panvk_ray_traversal_args *args,
   const struct panvk_rt_ray_flags *ray_flags)
{
   struct panvk_prq_traversal_data *data = args->data;
   nir_def *u = nir_undef(b, 1, 32);
   nir_def *addr = nir_unpack_64_2x32(b, intersection->base.node_addr);
   nir_def *opaque_i = nir_b2i32(b, intersection->base.opaque);
   nir_def *front_i = nir_b2i32(b, intersection->frontface);
   nir_def *bary_vec =
      nir_vec4(b, nir_channel(b, intersection->barycentrics, 0),
               nir_channel(b, intersection->barycentrics, 1), opaque_i, front_i);

   prq_store(b, data->rq, w8,
             nir_vec4(b, intersection->base.primitive_id,
                      intersection->base.geometry_id_and_flags, intersection->t,
                      nir_imm_int(b, intersection_type_triangle)),
             0xf);
   prq_store(b, data->rq, w9, bary_vec, 0xf);
   prq_store(b, data->rq, w10,
             nir_vec4(b, nir_channel(b, addr, 0), nir_channel(b, addr, 1), u,
                      u),
             0x3);

   nir_push_if(b, intersection->base.opaque);
   {
      nir_def *inst_addr =
         nir_unpack_64_2x32(b, nir_load_deref(b, args->vars.instance_addr));
      nir_def *sbt_off = nir_load_deref(b, args->vars.sbt_offset_and_flags);

      nir_store_deref(b, args->vars.tmax, intersection->t, 0x1);
      prq_store(b, data->rq, w7,
                nir_vec4(b, u, u, nir_channel(b, inst_addr, 0),
                         nir_channel(b, inst_addr, 1)),
                0xc);
      prq_store(b, data->rq, w10,
                nir_vec4(b, u, u, nir_channel(b, addr, 0),
                         nir_channel(b, addr, 1)),
                0xc);
      prq_store(b, data->rq, w11,
                nir_vec4(b, sbt_off, intersection->base.primitive_id,
                         intersection->base.geometry_id_and_flags,
                         nir_imm_int(b, intersection_type_triangle)),
                0xf);
      prq_store(b, data->rq, w12, bary_vec, 0xf);

      nir_push_if(b, ray_flags->terminate_on_first_hit);
      {
         nir_store_var(b, data->incomplete, nir_imm_false(b), 0x1);
         nir_jump(b, nir_jump_break);
      }
      nir_pop_if(b, NULL);
   }
   nir_push_else(b, NULL);
   {
      nir_jump(b, nir_jump_break);
   }
   nir_pop_if(b, NULL);
}

static nir_def *
lower_rq_proceed_packed(nir_builder *b, nir_intrinsic_instr *instr,
                        struct panvk_ray_query_vars *vars, nir_deref_instr *rq)
{
   nir_metadata_require(nir_cf_node_get_function(&instr->instr.block->cf_node),
                        nir_metadata_dominance);

   bool ignore_cull_mask = false;
   if (vars->initialize &&
       nir_block_dominates(vars->initialize->instr.block, instr->instr.block)) {
      nir_src cull_mask = vars->initialize->src[3];
      if (nir_src_is_const(cull_mask) && nir_src_as_uint(cull_mask) == 0xFF)
         ignore_cull_mask = true;
   }

   nir_def *w2_init = prq_load(b, rq, w2);
   nir_def *cull_and_inc = nir_channel(b, w2_init, 3);
   nir_def *inc_before = nir_ine_imm(b, nir_iand_imm(b, cull_and_inc, 0x100u), 0);
   nir_def *false_val = nir_imm_false(b);
   nir_def *inc_after = false_val;

   nir_push_if(b, inc_before);
   {
      nir_def *w0 = prq_load(b, rq, w0);
      nir_def *w1 = prq_load(b, rq, w1);
      nir_def *w3 = prq_load(b, rq, w3);
      nir_def *w4 = prq_load(b, rq, w4);
      nir_def *w5 = prq_load(b, rq, w5);
      nir_def *w6 = prq_load(b, rq, w6);
      nir_def *w7 = prq_load(b, rq, w7);

      /* 遍历变量解包到局部标量变量（在循环内进寄存器，结束时写回紧排槽） */
      nir_variable *v_tmax =
         nir_local_variable_create(b->impl, glsl_float_type(), "prq.tmax");
      nir_variable *v_origin =
         nir_local_variable_create(b->impl, glsl_vec_type(3), "prq.origin");
      nir_variable *v_dir =
         nir_local_variable_create(b->impl, glsl_vec_type(3), "prq.dir");
      nir_variable *v_inv_dir =
         nir_local_variable_create(b->impl, glsl_vec_type(3), "prq.inv_dir");
      nir_variable *v_bvh_base =
         nir_local_variable_create(b->impl, glsl_uint64_t_type(), "prq.bvh");
      nir_variable *v_stack =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.stack");
      nir_variable *v_top_stack =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.top");
      nir_variable *v_low_wm =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.low");
      nir_variable *v_cur =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.cur");
      nir_variable *v_prev =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.prev");
      nir_variable *v_inst_top =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.itop");
      nir_variable *v_inst_bot =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.ibot");
      nir_variable *v_inst_addr =
         nir_local_variable_create(b->impl, glsl_uint64_t_type(), "prq.iaddr");
      nir_variable *v_sbt =
         nir_local_variable_create(b->impl, glsl_uint_type(), "prq.sbt");
      nir_variable *v_inc =
         nir_local_variable_create(b->impl, glsl_bool_type(), "prq.inc");

      nir_def *tdir = nir_channels(b, w3, 0x7);

      nir_store_var(b, v_tmax, nir_channel(b, w6, 3), 0x1);
      nir_store_var(b, v_origin, nir_channels(b, w2_init, 0x7), 0x7);
      nir_store_var(b, v_dir, tdir, 0x7);
      nir_store_var(b, v_inv_dir, panvk_nir_rt_inv_dir(b, tdir), 0x7);
      nir_store_var(b, v_bvh_base, nir_pack_64_2x32(b, nir_channels(b, w4, 0xc)),
                    0x1);
      nir_store_var(b, v_stack, nir_channel(b, w5, 0), 0x1);
      nir_store_var(b, v_top_stack, nir_channel(b, w5, 1), 0x1);
      nir_store_var(b, v_low_wm, nir_channel(b, w5, 2), 0x1);
      nir_store_var(b, v_cur, nir_channel(b, w5, 3), 0x1);
      nir_store_var(b, v_prev, nir_channel(b, w6, 0), 0x1);
      nir_store_var(b, v_inst_top, nir_channel(b, w6, 1), 0x1);
      nir_store_var(b, v_inst_bot, nir_channel(b, w6, 2), 0x1);
      nir_store_var(b, v_inst_addr, nir_pack_64_2x32(b, nir_channels(b, w7, 0x3)),
                    0x1);
      nir_store_var(b, v_sbt, nir_channel(b, w3, 3), 0x1);
      nir_store_var(b, v_inc, nir_imm_true(b), 0x1);

      struct panvk_prq_traversal_data data = {
         .rq = rq,
         .incomplete = v_inc,
      };

      struct panvk_ray_traversal_args args = {
         .root_bvh_base = nir_pack_64_2x32(b, nir_channels(b, w4, 0x3)),
         .flags = nir_channel(b, w1, 3),
         .cull_mask = nir_iand_imm(b, cull_and_inc, 0xffu),
         .origin = nir_channels(b, w0, 0x7),
         .tmin = nir_channel(b, w0, 3),
         .dir = nir_channels(b, w1, 0x7),
         .vars = {
            .tmax = nir_build_deref_var(b, v_tmax),
            .origin = nir_build_deref_var(b, v_origin),
            .dir = nir_build_deref_var(b, v_dir),
            .inv_dir = nir_build_deref_var(b, v_inv_dir),
            .bvh_base = nir_build_deref_var(b, v_bvh_base),
            .stack = nir_build_deref_var(b, v_stack),
            .top_stack = nir_build_deref_var(b, v_top_stack),
            .stack_low_watermark = nir_build_deref_var(b, v_low_wm),
            .current_node = nir_build_deref_var(b, v_cur),
            .previous_node = nir_build_deref_var(b, v_prev),
            .instance_top_node = nir_build_deref_var(b, v_inst_top),
            .instance_bottom_node = nir_build_deref_var(b, v_inst_bot),
            .instance_addr = nir_build_deref_var(b, v_inst_addr),
            .sbt_offset_and_flags = nir_build_deref_var(b, v_sbt),
         },
         .stack = {
            .kind = PANVK_RT_STACK_PRIVATE,
            .storage = prq_deref(b, rq, stack),
            .base = 0,
            .stride = 1,
            .entries = vars->stack_entries,
         },
         .set_flags = 0,
         .unset_flags = 0,
         .ignore_cull_mask = ignore_cull_mask,
         .aabb_cb = handle_candidate_aabb_packed,
         .triangle_cb = handle_candidate_triangle_packed,
         .data = &data,
      };

      nir_def *trav_inc = panvk_build_ray_traversal(b, &args);
      inc_after = nir_iand(b, nir_load_var(b, v_inc), trav_inc);

      /* 写回遍历状态到紧排槽 */
      nir_def *u = nir_undef(b, 1, 32);
      nir_def *to = nir_load_var(b, v_origin);
      nir_def *td = nir_load_var(b, v_dir);
      nir_def *tbvh = nir_unpack_64_2x32(b, nir_load_var(b, v_bvh_base));
      nir_def *iaddr = nir_unpack_64_2x32(b, nir_load_var(b, v_inst_addr));
      nir_def *new_cull_inc =
         nir_ior(b, nir_iand_imm(b, cull_and_inc, 0xffu),
                 nir_bcsel(b, inc_after, nir_imm_int(b, 0x100),
                           nir_imm_int(b, 0)));

      prq_store(b, rq, w2,
                nir_vec4(b, nir_channel(b, to, 0), nir_channel(b, to, 1),
                         nir_channel(b, to, 2), new_cull_inc),
                0xf);
      prq_store(b, rq, w3,
                nir_vec4(b, nir_channel(b, td, 0), nir_channel(b, td, 1),
                         nir_channel(b, td, 2), nir_load_var(b, v_sbt)),
                0xf);
      prq_store(b, rq, w4,
                nir_vec4(b, u, u, nir_channel(b, tbvh, 0),
                         nir_channel(b, tbvh, 1)),
                0xc);
      prq_store(b, rq, w5,
                nir_vec4(b, nir_load_var(b, v_stack),
                         nir_load_var(b, v_top_stack),
                         nir_load_var(b, v_low_wm), nir_load_var(b, v_cur)),
                0xf);
      prq_store(b, rq, w6,
                nir_vec4(b, nir_load_var(b, v_prev),
                         nir_load_var(b, v_inst_top),
                         nir_load_var(b, v_inst_bot), nir_load_var(b, v_tmax)),
                0xf);
      prq_store(b, rq, w7,
                nir_vec4(b, nir_channel(b, iaddr, 0), nir_channel(b, iaddr, 1),
                         u, u),
                0x3);
   }
   nir_pop_if(b, NULL);

   return nir_if_phi(b, inc_after, false_val);
}

static void
lower_rq_terminate_packed(nir_builder *b, nir_deref_instr *rq)
{
   prq_clear_incomplete(b, rq);
}

/* 查询变量带数组维度时（数组里每条光线查询），数组的 SSA 下标落在 deref 链
 * 上：把变量 deref 之外的下标链照搬过来，照 RADV 的
 * radv_lower_opaque_ray_query_deref（第 611～619 行）。 */
static nir_deref_instr *
panvk_lower_opaque_ray_query_deref(nir_builder *b, nir_deref_instr *opaque_deref,
                                   nir_variable *var)
{
   if (opaque_deref->deref_type != nir_deref_type_array)
      return nir_build_deref_var(b, var);

   nir_deref_instr *outer_deref =
      panvk_lower_opaque_ray_query_deref(b, nir_deref_instr_parent(opaque_deref),
                                         var);
   return nir_build_deref_array(b, outer_deref, opaque_deref->arr.index.ssa);
}

/* 本文件对外的两个函数没有声明头，调用方在使用处各自声明（panvk_vX_shader.c、
 * panvk_vX_physical_device.c 与单测 panvk_rt_switch_test.c），写法同
 * panvk_nir_lower_unaligned_dispatch.c。定义之前先给原型，gcc 的
 * -Wmissing-prototypes 才不把定义报成错误；改签名时这里与各使用处一起改。 */
bool panvk_nir_lower_ray_queries(struct nir_shader *shader,
                                 uint32_t max_shared_size);
bool panvk_rt_switch_from_text(const char *text);

bool
panvk_nir_lower_ray_queries(struct nir_shader *shader, uint32_t max_shared_size)
{
   bool progress = false;
   struct hash_table *query_ht = _mesa_pointer_hash_table_create(NULL);

   nir_foreach_variable_in_list (var, &shader->variables) {
      if (!var->data.ray_query)
         continue;

      lower_ray_query(shader, var, query_ht, max_shared_size);

      progress = true;
   }

   nir_foreach_function_impl (impl, shader) {
      nir_builder builder = nir_builder_create(impl);

      nir_foreach_variable_in_list (var, &impl->locals) {
         if (!var->data.ray_query)
            continue;

         lower_ray_query(shader, var, query_ht, max_shared_size);

         progress = true;
      }

      nir_foreach_block (block, impl) {
         nir_foreach_instr_safe (instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intrinsic = nir_instr_as_intrinsic(instr);

            if (!nir_intrinsic_is_ray_query(intrinsic->intrinsic))
               continue;

            nir_deref_instr *ray_query_deref = nir_def_as_deref(intrinsic->src[0].ssa);

            struct panvk_ray_query_vars *vars = (struct panvk_ray_query_vars *)
               _mesa_hash_table_search(query_ht,
                                       nir_deref_instr_get_variable(ray_query_deref))
                  ->data;

            builder.cursor = nir_before_instr(instr);

            nir_deref_instr *rq =
               panvk_lower_opaque_ray_query_deref(&builder, ray_query_deref,
                                                  vars->var);

            nir_def *new_dest = NULL;

            switch (intrinsic->intrinsic) {
            case nir_intrinsic_rq_confirm_intersection:
               if (vars->packed)
                  lower_rq_confirm_intersection_packed(&builder, rq);
               else
                  lower_rq_confirm_intersection(&builder, rq);
               break;
            case nir_intrinsic_rq_generate_intersection:
               if (vars->packed)
                  lower_rq_generate_intersection_packed(&builder, intrinsic, rq);
               else
                  lower_rq_generate_intersection(&builder, intrinsic, rq);
               break;
            case nir_intrinsic_rq_initialize:
               if (vars->packed)
                  lower_rq_initialize_packed(&builder, intrinsic, vars, rq);
               else
                  lower_rq_initialize(&builder, intrinsic, vars, rq);
               break;
            case nir_intrinsic_rq_load:
               new_dest = vars->packed
                             ? lower_rq_load_packed(&builder, intrinsic, rq)
                             : lower_rq_load(&builder, intrinsic, rq);
               break;
            case nir_intrinsic_rq_proceed:
               new_dest = vars->packed
                             ? lower_rq_proceed_packed(&builder, intrinsic, vars,
                                                       rq)
                             : lower_rq_proceed(&builder, intrinsic, vars, rq);
               break;
            case nir_intrinsic_rq_terminate:
               if (vars->packed)
                  lower_rq_terminate_packed(&builder, rq);
               else
                  lower_rq_terminate(&builder, intrinsic, rq);
               break;
            default:
               UNREACHABLE("Unsupported ray query intrinsic!");
            }

            if (new_dest)
               nir_def_rewrite_uses(&intrinsic->def, new_dest);

            nir_instr_remove(instr);
            nir_instr_free(instr);

            progress = true;
         }
      }

      nir_progress(true, impl, nir_metadata_none);
   }

   ralloc_free(query_ht);

   if (progress) {
      NIR_PASS(_, shader, nir_split_struct_vars, nir_var_shader_temp);
      NIR_PASS(_, shader, nir_lower_global_vars_to_local);
      NIR_PASS(_, shader, nir_lower_vars_to_ssa);
   }

   return progress;
}

/* 测试开关 RK_VK_RT 的判定：空（不设）或不是 "0" 时打开。纯函数，不读环境、
 * 不记状态，供 panvk_vX_physical_device.c 与单测 panvk_rt_switch_test 调用；
 * 布尔结果的组合（架构、开关）由调用方完成。写法照 RK_VK_GS 的判定
 * （panvk_vX_physical_device.c 的 panvk_gs_enabled_init：env 非 NULL 且等于
 * "0" 时关闭），抽成纯函数便于逐输入核对。 */
bool
panvk_rt_switch_from_text(const char *text)
{
   return !(text != NULL && strcmp(text, "0") == 0);
}
