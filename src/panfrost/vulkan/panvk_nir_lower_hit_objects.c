/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/* 命中对象（SPV_EXT_shader_invocation_reorder 的 HitObjectEXT）的降低。
 *
 * 命中对象是一个不透明值，前端只把它的指针交给 hit_object_* 内建。本文件把这个
 * 变量换成一份结构体类型的功能局部变量，把各内建换成这份变量的读写：
 *
 *   - 记录（trace_ray、record_miss、record_empty、record_from_query）写种类（空、
 *     未命中、命中）、光线参数、命中信息、着色器表下标与命中属性；
 *   - 读取方法（is_empty、is_hit、is_miss、各 Get*）读这些字段；
 *   - 改着色器表下标写下标；重排提示删除。
 *
 * 光线查询记出的命中对象按规范在光线查询的已提交状态上取值：记录时先把各字段换
 * 成 rq_load（committed），由随后的光线查询降低换成状态变量的读写。本降低因此排在
 * 光线查询的降低之前（panvk_vX_rt_pipeline.c 的阶段预处理）。
 *
 * trace_ray 与 execute_shader 两类在整条管线内联之后才降（单体路径），因为
 * execute_shader 要按组句柄分派最近命中或未命中，需要管线与状态变量：
 * trace_ray 复用 trace_ray 降低的两段（写状态变量 + 遍历），随后把状态拷进命中
 * 对象；execute_shader 把命中对象拷回状态变量再调着色那一段，空对象不跑。
 *
 * 从光线查询记出的命中对象没有实例地址（rq_load 不提供）：它的实例号与自定义号
 * 按光线查询的已提交值记下，执行时由状态变量交给最近命中；物体空间的读取方法与
 * 最近命中里的物体空间系统值按无实例处理（单位变换）。
 *
 * 命中属性按规范的上限 32 字节（PANVK_RT_MAX_HIT_ATTRIB_SIZE）记在命中对象里。
 * 读取方法 copy 到 HitObjectAttributeEXT 变量，执行着色前写回命中属性区。
 *
 * 命中对象的大小（一份结构体变量）记进暂存区，与普通功能局部变量一起排布。
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "nir/nir.h"
#include "nir/nir_builder.h"
#include "util/macros.h"
#include "util/u_math.h"

#include "compiler/spirv/spirv.h"

#include "bvh/pan_bvh.h"
#include "panvk_nir_rt.h"
#include "panvk_nir_rt_calls.h"
#include "panvk_nir_rt_pipeline.h"

/* 命中对象结构体的字段。 */
enum panvk_hit_object_field {
   PANVK_HIT_OBJECT_KIND,
   PANVK_HIT_OBJECT_FLAGS,
   PANVK_HIT_OBJECT_TMIN,
   PANVK_HIT_OBJECT_TMAX,
   PANVK_HIT_OBJECT_ORIGIN,
   PANVK_HIT_OBJECT_DIR,
   PANVK_HIT_OBJECT_INSTANCE_ADDR,
   PANVK_HIT_OBJECT_INSTANCE_ID,
   PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX,
   PANVK_HIT_OBJECT_PRIMITIVE_ID,
   PANVK_HIT_OBJECT_GEOMETRY_INDEX,
   PANVK_HIT_OBJECT_HIT_KIND,
   PANVK_HIT_OBJECT_SBT_INDEX,
   PANVK_HIT_OBJECT_ATTRIBUTES,
   PANVK_HIT_OBJECT_FIELD_COUNT,
};

/* 命中属性区的字数（32 字节）。 */
#define PANVK_HIT_ATTRIB_WORDS (PANVK_RT_MAX_HIT_ATTRIB_SIZE / 4)

/* 三角形命中的命中种类，即 SpvHitKindFrontFacingTriangleKHR 与
 * SpvHitKindBackFacingTriangleKHR 的取值。 */
#define PANVK_HIT_OBJECT_HIT_KIND_FRONT_FACING 0xfeu
#define PANVK_HIT_OBJECT_HIT_KIND_BACK_FACING 0xffu

const struct glsl_type *
panvk_nir_rt_hit_object_type(void)
{
   glsl_struct_field fields[PANVK_HIT_OBJECT_FIELD_COUNT];

#define FIELD(field_name, field_type)                                          \
   fields[PANVK_HIT_OBJECT_##field_name] = (glsl_struct_field){                \
      .type = field_type,                                                      \
      .name = #field_name,                                                     \
   }

   FIELD(KIND, glsl_uint_type());
   FIELD(FLAGS, glsl_uint_type());
   FIELD(TMIN, glsl_float_type());
   FIELD(TMAX, glsl_float_type());
   FIELD(ORIGIN, glsl_vec_type(3));
   FIELD(DIR, glsl_vec_type(3));
   FIELD(INSTANCE_ADDR, glsl_uint64_t_type());
   FIELD(INSTANCE_ID, glsl_int_type());
   FIELD(INSTANCE_CUSTOM_INDEX, glsl_int_type());
   FIELD(PRIMITIVE_ID, glsl_uint_type());
   FIELD(GEOMETRY_INDEX, glsl_uint_type());
   FIELD(HIT_KIND, glsl_uint_type());
   FIELD(SBT_INDEX, glsl_uint_type());
   FIELD(ATTRIBUTES,
         glsl_array_type(glsl_uint_type(), PANVK_HIT_ATTRIB_WORDS, 0));

#undef FIELD

   return glsl_struct_type(fields, PANVK_HIT_OBJECT_FIELD_COUNT,
                           "panvk_hit_object", false);
}

/* 按暂存区地址取命中对象的解引用：循环调度路径按"栈指针 + 帧内偏移"取，单体路径的
 * 变量直接按 deref_var 取。两者之后都走同一套字段读写。 */
nir_deref_instr *
panvk_nir_rt_hit_object_deref(nir_builder *b, nir_def *addr)
{
   return nir_build_deref_cast(b, addr, nir_var_function_temp,
                               panvk_nir_rt_hit_object_type(), 0);
}

static nir_deref_instr *
panvk_hit_object_field_deref(nir_builder *b, nir_deref_instr *object,
                             enum panvk_hit_object_field field)
{
   return nir_build_deref_struct(b, object, field);
}

static nir_def *
panvk_hit_object_load(nir_builder *b, nir_deref_instr *object,
                      enum panvk_hit_object_field field)
{
   return nir_load_deref(b, panvk_hit_object_field_deref(b, object, field));
}

static void
panvk_hit_object_store(nir_builder *b, nir_deref_instr *object,
                       enum panvk_hit_object_field field, nir_def *value,
                       unsigned writemask)
{
   nir_store_deref(b, panvk_hit_object_field_deref(b, object, field), value,
                   writemask);
}

static nir_deref_instr *
panvk_hit_object_attribute_deref(nir_builder *b, nir_deref_instr *object,
                                 unsigned word)
{
   return nir_build_deref_array_imm(
      b, panvk_hit_object_field_deref(b, object, PANVK_HIT_OBJECT_ATTRIBUTES),
      word);
}

/* 命中属性区的整块（32 字节按字）。基址变量由单体路径在暂存区开头预置为 0，
 * 命中时三角形回调写下两个重心坐标；命中对象按整块记、整块写回，写回的地址与
 * 最近命中读的是同一块。 */
static nir_deref_instr *
panvk_hit_attrib_block(nir_builder *b, struct panvk_nir_rt_state *state)
{
   return nir_build_deref_cast(
      b, nir_load_var(b, state->hit_attrib_base), nir_var_function_temp,
      glsl_array_type(glsl_uint_type(), PANVK_HIT_ATTRIB_WORDS, 0), 0);
}

static void
panvk_hit_object_attributes_clear(nir_builder *b, nir_deref_instr *object)
{
   for (unsigned i = 0; i < PANVK_HIT_ATTRIB_WORDS; i++) {
      nir_store_deref(b, panvk_hit_object_attribute_deref(b, object, i),
                      nir_imm_int(b, 0), 0x1);
   }
}

/* 把命中属性区逐字拷进命中对象。两块都是 32 字节的 uint 数组；不整块拷贝，
 * 按字读写，聚合副本留给后续降低会多一步拆分。 */
static void
panvk_hit_object_attributes_copy_in(nir_builder *b, nir_deref_instr *object,
                                    struct panvk_nir_rt_state *state)
{
   nir_deref_instr *block = panvk_hit_attrib_block(b, state);

   for (unsigned i = 0; i < PANVK_HIT_ATTRIB_WORDS; i++) {
      nir_store_deref(b, panvk_hit_object_attribute_deref(b, object, i),
                      nir_load_deref(b, nir_build_deref_array_imm(b, block, i)),
                      0x1);
   }
}

/* 把命中对象里的属性逐字写回命中属性区（最近命中按这一块读命中属性）。 */
static void
panvk_hit_object_attributes_copy_out(nir_builder *b, nir_deref_instr *object,
                                     struct panvk_nir_rt_state *state)
{
   nir_deref_instr *block = panvk_hit_attrib_block(b, state);

   for (unsigned i = 0; i < PANVK_HIT_ATTRIB_WORDS; i++) {
      nir_store_deref(b, nir_build_deref_array_imm(b, block, i),
                      nir_load_deref(b, panvk_hit_object_attribute_deref(
                                           b, object, i)),
                      0x1);
   }
}

/* 命中对象的读写方法里用到的实例号、自定义号与矩阵。实例地址为 0（从光线查询
 * 记出，或未命中）时按无实例处理：三个值取 0、矩阵与物体空间光线取单位变换。 */

static nir_def *
panvk_hit_object_matrix_column(nir_builder *b, nir_deref_instr *object,
                               uint32_t matrix_offset, unsigned column)
{
   nir_def *instance_addr =
      panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR);

   nir_def *then_col;
   nir_def *else_col;

   nir_push_if(b, nir_ine_imm(b, instance_addr, 0));
   {
      then_col = panvk_nir_rt_load_matrix_column(b, instance_addr,
                                                 matrix_offset, column);
   }
   nir_push_else(b, NULL);
   {
      else_col = nir_imm_vec3(b, column == 0 ? 1.0f : 0.0f,
                              column == 1 ? 1.0f : 0.0f,
                              column == 2 ? 1.0f : 0.0f);
   }
   nir_pop_if(b, NULL);

   return nir_if_phi(b, then_col, else_col);
}

static nir_def *
panvk_hit_object_transform_vector(nir_builder *b, nir_deref_instr *object,
                                  nir_def *vec, uint32_t matrix_offset,
                                  bool translation)
{
   nir_def *instance_addr =
      panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR);

   nir_def *then_vec;
   nir_def *else_vec;

   nir_push_if(b, nir_ine_imm(b, instance_addr, 0));
   {
      nir_def *rows[3];

      panvk_nir_rt_load_matrix(b, instance_addr, matrix_offset, rows);
      then_vec = panvk_nir_rt_vec3_mat_mult(b, vec, rows, translation);
   }
   nir_push_else(b, NULL);
   {
      else_vec = vec;
   }
   nir_pop_if(b, NULL);

   return nir_if_phi(b, then_vec, else_vec);
}

/* 一条 trace_ray 或 record_from_query 的结果写进命中对象的公共部分。循环调度路径的
 * hit_object_trace_ray 在遍历段返回之后的恢复段里调它（那时状态变量正是这次遍历留下
 * 的值）。 */
void
panvk_nir_rt_hit_object_store_state(nir_builder *b, nir_deref_instr *object,
                                    struct panvk_nir_rt_state *state)
{
   nir_def *accel_instance = nir_load_var(b, state->instance_addr);
   nir_def *miss_index = nir_load_var(b, state->miss_index);
   nir_def *hit = nir_load_var(b, state->hit);

   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_KIND,
      nir_bcsel(b, hit, nir_imm_int(b, PANVK_HIT_OBJECT_HIT),
                nir_imm_int(b, PANVK_HIT_OBJECT_MISS)),
      0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_FLAGS,
                          nir_load_var(b, state->flags), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_TMIN,
                          nir_load_var(b, state->tmin), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_TMAX,
                          nir_load_var(b, state->tmax), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_ORIGIN,
                          nir_load_var(b, state->origin), 0x7);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_DIR,
                          nir_load_var(b, state->dir), 0x7);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR,
      nir_bcsel(b, hit, accel_instance, nir_imm_int64(b, 0)), 0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_SBT_INDEX,
      nir_bcsel(b, hit, nir_load_var(b, state->sbt_index), miss_index), 0x1);

   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_ID,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_HIT_KIND,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_attributes_clear(b, object);

   nir_push_if(b, hit);
   {
      panvk_hit_object_store(
         b, object, PANVK_HIT_OBJECT_INSTANCE_ID,
         nir_load_var(b, state->instance_id), 0x1);
      panvk_hit_object_store(
         b, object, PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX,
         nir_load_var(b, state->instance_custom_index), 0x1);
      panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID,
                             nir_load_var(b, state->primitive_id), 0x1);
      panvk_hit_object_store(
         b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX,
         nir_iand_imm(b, nir_load_var(b, state->geometry_id_and_flags),
                      0xfffffffu),
         0x1);
      panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_HIT_KIND,
                             nir_load_var(b, state->hit_kind), 0x1);
      panvk_hit_object_attributes_copy_in(b, object, state);
   }
   nir_pop_if(b, NULL);
}

/* 一个阶段的降低：把命中对象变量换成结构体变量，把不能留到整条管线的内建换成
 * 这份变量的读写。trace_ray 与 execute_shader 留在阶段 NIR 里，由整条管线那一遍
 * 降低，第一源指向结构体变量的解引用。 */

#define PANVK_HIT_OBJECT_MAX_VARS 8

struct panvk_hit_object_lower_ctx {
   const struct panvk_rt_compile_options *opts;

   struct {
      nir_variable *source;
      nir_variable *object;
   } vars[PANVK_HIT_OBJECT_MAX_VARS];
   unsigned var_count;
};

static nir_variable *
panvk_hit_object_var(struct panvk_hit_object_lower_ctx *ctx, nir_shader *shader,
                     nir_variable *source)
{
   for (unsigned i = 0; i < ctx->var_count; i++) {
      if (ctx->vars[i].source == source)
         return ctx->vars[i].object;
   }

   if (ctx->var_count == PANVK_HIT_OBJECT_MAX_VARS)
      return NULL;

   /* 功能局部变量，不是私有（shader_temp）变量：循环调度路径在切分之前把功能局部
    * 变量降到本层栈帧里的暂存区（panvk_nir_rt_calls.c 的
    * panvk_rt_calls_lower_stage_io），命中对象因此和载荷一样跨调用点存活、并按层
    * 各有一份。私有变量是整份着色器共享的一份静态存储，嵌套的一层会写坏外层。
    * 单体路径收尾时对两种模式做同一套显式布局，结果不变。
    *
    * 阶段 NIR 只有入口一个函数，局部变量建在它上面（nir_variable_create 不收
    * 功能局部变量）。 */
   nir_variable *object = nir_local_variable_create(
      nir_shader_get_entrypoint(shader), panvk_nir_rt_hit_object_type(),
      source->name != NULL ? source->name : "hit object");

   ctx->vars[ctx->var_count].source = source;
   ctx->vars[ctx->var_count].object = object;
   ctx->var_count++;

   return object;
}

/* 光线查询的已提交状态读进命中对象：记录来源是光线查询时用这里的值。 */
static void
panvk_hit_object_record_from_query(nir_builder *b, nir_intrinsic_instr *intr,
                                   nir_deref_instr *object)
{
   nir_deref_instr *query = nir_src_as_deref(intr->src[1]);

   assert(query != NULL);

   nir_def *intersection_type = nir_rq_load(
      b, 1, 32, &query->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_type);
   nir_def *is_triangle = nir_ieq_imm(b, intersection_type, 1);
   nir_def *is_hit = nir_ine_imm(b, intersection_type, 0);
   nir_def *front_face = nir_rq_load(
      b, 1, 1, &query->def, .committed = true,
      .ray_query_value = nir_ray_query_value_intersection_front_face);
   nir_def *custom_hit_kind =
      nir_src_is_undef(intr->src[4]) ? nir_imm_int(b, 0) : intr->src[4].ssa;

   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_KIND,
      nir_bcsel(b, is_hit, nir_imm_int(b, PANVK_HIT_OBJECT_HIT),
                nir_imm_int(b, PANVK_HIT_OBJECT_EMPTY)),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_FLAGS,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value = nir_ray_query_value_flags),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_TMIN,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value = nir_ray_query_value_tmin),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_TMAX,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value = nir_ray_query_value_intersection_t),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_ORIGIN,
      nir_rq_load(b, 3, 32, &query->def, .committed = true,
                  .ray_query_value = nir_ray_query_value_world_ray_origin),
      0x7);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_DIR,
      nir_rq_load(b, 3, 32, &query->def, .committed = true,
                  .ray_query_value = nir_ray_query_value_world_ray_direction),
      0x7);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR,
                          nir_imm_int64(b, 0), 0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value =
                     nir_ray_query_value_intersection_instance_custom_index),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_INSTANCE_ID,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value =
                     nir_ray_query_value_intersection_instance_id),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value =
                     nir_ray_query_value_intersection_primitive_index),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX,
      nir_rq_load(b, 1, 32, &query->def, .committed = true,
                  .ray_query_value =
                     nir_ray_query_value_intersection_geometry_index),
      0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_HIT_KIND,
      nir_bcsel(b, is_triangle,
                nir_bcsel(b, front_face,
                          nir_imm_int(
                             b, PANVK_HIT_OBJECT_HIT_KIND_FRONT_FACING),
                          nir_imm_int(
                             b, PANVK_HIT_OBJECT_HIT_KIND_BACK_FACING)),
                custom_hit_kind),
      0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_SBT_INDEX, intr->src[2].ssa,
                          0x1);

   panvk_hit_object_attributes_clear(b, object);

   nir_push_if(b, is_triangle);
   {
      nir_def *barycentrics = nir_rq_load(
         b, 2, 32, &query->def, .committed = true,
         .ray_query_value = nir_ray_query_value_intersection_barycentrics);
      nir_def *words = nir_bitcast_vector(b, barycentrics, 32);

      nir_store_deref(b, panvk_hit_object_attribute_deref(b, object, 0),
                      nir_channel(b, words, 0), 0x1);
      nir_store_deref(b, panvk_hit_object_attribute_deref(b, object, 1),
                      nir_channel(b, words, 1), 0x1);
   }
   nir_pop_if(b, NULL);
}

static void
panvk_hit_object_record_miss(nir_builder *b, nir_intrinsic_instr *intr,
                             nir_deref_instr *object)
{
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_KIND,
                          nir_imm_int(b, PANVK_HIT_OBJECT_MISS), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_FLAGS, intr->src[1].ssa,
                          0x1);
   panvk_hit_object_store(
      b, object, PANVK_HIT_OBJECT_SBT_INDEX,
      nir_iand_imm(b, intr->src[2].ssa, 0xffffu), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_ORIGIN, intr->src[3].ssa,
                          0x7);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_TMIN, intr->src[4].ssa,
                          0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_DIR, intr->src[5].ssa,
                          0x7);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_TMAX, intr->src[6].ssa,
                          0x1);

   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR,
                          nir_imm_int64(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_ID,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_HIT_KIND,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_attributes_clear(b, object);
}

static void
panvk_hit_object_record_empty(nir_builder *b, nir_deref_instr *object)
{
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_KIND,
                          nir_imm_int(b, PANVK_HIT_OBJECT_EMPTY), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_FLAGS, nir_imm_int(b, 0),
                          0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_TMIN, nir_imm_float(b, 0.0f),
                          0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_TMAX, nir_imm_float(b, 0.0f),
                          0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_ORIGIN,
                          nir_imm_vec3(b, 0.0f, 0.0f, 0.0f), 0x7);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_DIR,
                          nir_imm_vec3(b, 0.0f, 0.0f, 0.0f), 0x7);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR,
                          nir_imm_int64(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_ID,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX,
                          nir_imm_int(b, 0), 0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_HIT_KIND, nir_imm_int(b, 0),
                          0x1);
   panvk_hit_object_store(b, object, PANVK_HIT_OBJECT_SBT_INDEX, nir_imm_int(b, 0),
                          0x1);
   panvk_hit_object_attributes_clear(b, object);
}

/* 命中对象读出的各值。 */
static nir_def *
panvk_hit_object_get_value(nir_builder *b, nir_intrinsic_instr *intr,
                           nir_deref_instr *object,
                           const struct panvk_rt_compile_options *opts)
{
   nir_def *kind = panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_KIND);

   switch (intr->intrinsic) {
   case nir_intrinsic_hit_object_is_empty:
      return nir_ieq_imm(b, kind, PANVK_HIT_OBJECT_EMPTY);
   case nir_intrinsic_hit_object_is_hit:
      return nir_ieq_imm(b, kind, PANVK_HIT_OBJECT_HIT);
   case nir_intrinsic_hit_object_is_miss:
      return nir_ieq_imm(b, kind, PANVK_HIT_OBJECT_MISS);
   case nir_intrinsic_hit_object_get_ray_tmin:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_TMIN);
   case nir_intrinsic_hit_object_get_ray_tmax:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_TMAX);
   case nir_intrinsic_hit_object_get_current_time:
      /* 运动模糊不支持（前端拒绝全部运动变体），当前时刻一律 0。 */
      return nir_imm_float(b, 0.0f);
   case nir_intrinsic_hit_object_get_ray_flags:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_FLAGS);
   case nir_intrinsic_hit_object_get_world_ray_origin:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_ORIGIN);
   case nir_intrinsic_hit_object_get_world_ray_direction:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_DIR);
   case nir_intrinsic_hit_object_get_object_ray_origin:
      return panvk_hit_object_transform_vector(
         b, object, panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_ORIGIN),
         offsetof(struct pan_bvh_instance_node, wto_matrix), true);
   case nir_intrinsic_hit_object_get_object_ray_direction:
      return panvk_hit_object_transform_vector(
         b, object, panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_DIR),
         offsetof(struct pan_bvh_instance_node, wto_matrix), false);
   case nir_intrinsic_hit_object_get_object_to_world:
      return panvk_hit_object_matrix_column(
         b, object, offsetof(struct pan_bvh_instance_node, otw_matrix),
         nir_intrinsic_column(intr));
   case nir_intrinsic_hit_object_get_world_to_object:
      return panvk_hit_object_matrix_column(
         b, object, offsetof(struct pan_bvh_instance_node, wto_matrix),
         nir_intrinsic_column(intr));
   case nir_intrinsic_hit_object_get_intersection_triangle_vertex_positions:
      /* 本驱动不报 VK_KHR_ray_tracing_position_fetch。带这项能力硬用时给出零，
       * 与光线查询一侧同一做法。 */
      return nir_imm_vec3(b, 0.0f, 0.0f, 0.0f);
   case nir_intrinsic_hit_object_get_instance_custom_index:
      return panvk_hit_object_load(b, object,
                                   PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX);
   case nir_intrinsic_hit_object_get_instance_id:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_INSTANCE_ID);
   case nir_intrinsic_hit_object_get_geometry_index:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX);
   case nir_intrinsic_hit_object_get_primitive_index:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID);
   case nir_intrinsic_hit_object_get_hit_kind:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_HIT_KIND);
   case nir_intrinsic_hit_object_get_shader_binding_table_record_index:
      return panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_SBT_INDEX);
   case nir_intrinsic_hit_object_get_shader_record_buffer_handle: {
      /* 记录的地址：按命中对象的着色器表下标取命中表或未命表的表项，与 trace_ray
       * 命中时同一个算式。空对象与未命中取未命表的表项（空对象的值按规范不用）。 */
      nir_def *index = panvk_hit_object_load(b, object,
                                             PANVK_HIT_OBJECT_SBT_INDEX);
      nir_def *then_ptr;
      nir_def *else_ptr;

      nir_push_if(b, nir_ieq_imm(b, kind, PANVK_HIT_OBJECT_HIT));
      {
         struct panvk_rt_sbt_entry entry = panvk_nir_rt_load_sbt_entry(
            b, opts, PANVK_RT_SBT_HIT, index);
         then_ptr = entry.record_ptr;
      }
      nir_push_else(b, NULL);
      {
         struct panvk_rt_sbt_entry entry = panvk_nir_rt_load_sbt_entry(
            b, opts, PANVK_RT_SBT_MISS, index);
         else_ptr = entry.record_ptr;
      }
      nir_pop_if(b, NULL);

      nir_def *ptr = nir_if_phi(b, then_ptr, else_ptr);

      /* uvec2 的地址：低 32 位在 .x，高 32 位在 .y（EXT_buffer_reference_uvec2
       * 的表示），与 nir_unpack_64_2x32 的分量次序一致。 */
      return nir_unpack_64_2x32(b, ptr);
   }
   default:
      UNREACHABLE("Unhandled hit object intrinsic");
   }
}

static void
panvk_hit_object_get_attributes(nir_builder *b, nir_intrinsic_instr *intr,
                                nir_deref_instr *object)
{
   nir_deref_instr *dest = nir_src_as_deref(intr->src[1]);
   nir_variable *var = nir_deref_instr_get_variable(dest);
   unsigned size, alignment;

   assert(var != NULL);

   glsl_get_natural_size_align_bytes(var->type, &size, &alignment);
   assert(size % 4 == 0);
   assert(size <= PANVK_RT_MAX_HIT_ATTRIB_SIZE);

   const unsigned words = size / 4;
   nir_deref_instr *dest_words = nir_build_deref_cast(
      b, &nir_build_deref_var(b, var)->def, var->data.mode,
      glsl_array_type(glsl_uint_type(), words, 0), 0);

   for (unsigned i = 0; i < words; i++) {
      nir_store_deref(b, nir_build_deref_array_imm(b, dest_words, i),
                      nir_load_deref(b, panvk_hit_object_attribute_deref(
                                           b, object, i)),
                      0x1);
   }
}

/* 一个阶段的内建逐条降低。返回真表示这一条被处理。 */
static bool
panvk_hit_object_lower_instr(nir_builder *b, nir_intrinsic_instr *intr,
                             void *data)
{
   struct panvk_hit_object_lower_ctx *ctx = data;

   const nir_intrinsic_op op = intr->intrinsic;

   switch (op) {
   case nir_intrinsic_hit_object_trace_ray:
   case nir_intrinsic_hit_object_record_from_query:
   case nir_intrinsic_hit_object_record_miss:
   case nir_intrinsic_hit_object_record_empty:
   case nir_intrinsic_hit_object_execute_shader:
   case nir_intrinsic_hit_object_reorder:
   case nir_intrinsic_hit_object_get_attributes:
   case nir_intrinsic_hit_object_set_shader_binding_table_record_index:
   case nir_intrinsic_hit_object_is_empty:
   case nir_intrinsic_hit_object_is_hit:
   case nir_intrinsic_hit_object_is_miss:
   case nir_intrinsic_hit_object_get_ray_tmin:
   case nir_intrinsic_hit_object_get_ray_tmax:
   case nir_intrinsic_hit_object_get_current_time:
   case nir_intrinsic_hit_object_get_ray_flags:
   case nir_intrinsic_hit_object_get_object_ray_origin:
   case nir_intrinsic_hit_object_get_object_ray_direction:
   case nir_intrinsic_hit_object_get_world_ray_origin:
   case nir_intrinsic_hit_object_get_world_ray_direction:
   case nir_intrinsic_hit_object_get_object_to_world:
   case nir_intrinsic_hit_object_get_world_to_object:
   case nir_intrinsic_hit_object_get_intersection_triangle_vertex_positions:
   case nir_intrinsic_hit_object_get_instance_custom_index:
   case nir_intrinsic_hit_object_get_instance_id:
   case nir_intrinsic_hit_object_get_geometry_index:
   case nir_intrinsic_hit_object_get_primitive_index:
   case nir_intrinsic_hit_object_get_hit_kind:
   case nir_intrinsic_hit_object_get_shader_binding_table_record_index:
   case nir_intrinsic_hit_object_get_shader_record_buffer_handle:
      break;
   default:
      return false;
   }

   /* 重排是提示，本驱动不重排；这条内建没有源，先删除。 */
   if (op == nir_intrinsic_hit_object_reorder) {
      nir_instr_remove(&intr->instr);
      return true;
   }

   nir_deref_instr *source = nir_src_as_deref(intr->src[0]);
   assert(source != NULL);

   nir_variable *object = panvk_hit_object_var(
      ctx, b->shader, nir_deref_instr_get_variable(source));

   if (object == NULL)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_deref_instr *obj = nir_build_deref_var(b, object);

   switch (op) {
   case nir_intrinsic_hit_object_trace_ray:
   case nir_intrinsic_hit_object_execute_shader:
      /* 需要管线与状态变量：留给整条管线那一遍。 */
      nir_src_rewrite(&intr->src[0], &obj->def);
      return true;
   case nir_intrinsic_hit_object_record_from_query:
      panvk_hit_object_record_from_query(b, intr, obj);
      break;
   case nir_intrinsic_hit_object_record_miss:
      panvk_hit_object_record_miss(b, intr, obj);
      break;
   case nir_intrinsic_hit_object_record_empty:
      panvk_hit_object_record_empty(b, obj);
      break;
   case nir_intrinsic_hit_object_get_attributes:
      panvk_hit_object_get_attributes(b, intr, obj);
      break;
   case nir_intrinsic_hit_object_set_shader_binding_table_record_index:
      panvk_hit_object_store(b, obj, PANVK_HIT_OBJECT_SBT_INDEX,
                             intr->src[1].ssa, 0x1);
      break;
   default: {
      nir_def *def = panvk_hit_object_get_value(b, intr, obj, ctx->opts);
      nir_def_rewrite_uses(&intr->def, def);
      break;
   }
   }

   nir_instr_remove(&intr->instr);
   return true;
}

bool
panvk_nir_lower_hit_objects(nir_shader *shader,
                            const struct panvk_rt_compile_options *opts)
{
   struct panvk_hit_object_lower_ctx ctx = { .opts = opts };

   return nir_shader_intrinsics_pass(shader, panvk_hit_object_lower_instr,
                                    nir_metadata_control_flow, &ctx);
}

/* ===== 整条管线：trace_ray 与 execute_shader ===== */

static nir_intrinsic_instr *
panvk_hit_object_find_call(nir_function_impl *impl)
{
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic == nir_intrinsic_hit_object_trace_ray ||
             intr->intrinsic == nir_intrinsic_hit_object_execute_shader)
            return intr;
      }
   }

   return NULL;
}

/* hit_object_trace_ray 的操作数：对象、加速结构、标志、掩码、两个下标（打包在
 * uvec2）、未命中下标、起点、tmin、方向、tmax、载荷。两个下标按 trace_ray 的
 * 同一掩码截位。 */
static void
panvk_hit_object_trace_ray(nir_builder *b, nir_intrinsic_instr *intr,
                           const struct panvk_nir_rt_trace_opts *opts,
                           nir_deref_instr *object)
{
   struct panvk_nir_rt_state *state = opts->state;
   nir_def *sbt = intr->src[4].ssa;
   const struct panvk_rt_trace_ray_args args = {
      .accel = intr->src[1].ssa,
      .flags = intr->src[2].ssa,
      .cull_mask = intr->src[3].ssa,
      .sbt_offset = nir_iand_imm(b, nir_channel(b, sbt, 0), 0xfu),
      .sbt_stride = nir_iand_imm(b, nir_channel(b, sbt, 1), 0xfu),
      .miss_index = nir_iand_imm(b, intr->src[5].ssa, 0xffffu),
      .origin = intr->src[6].ssa,
      .tmin = intr->src[7].ssa,
      .dir = intr->src[8].ssa,
      .tmax = intr->src[9].ssa,
      .payload = intr->src[10].ssa,
   };

   panvk_nir_rt_trace_ray_set_args(b, state, &args);
   panvk_nir_rt_trace_ray_traverse(b, opts);

   panvk_nir_rt_hit_object_store_state(b, object, state);
}

/* 命中对象拷回状态变量：空对象取零值，读写它没有副作用。执行前把命中属性写回命中
 * 属性区（最近命中按那一块读命中属性）。载荷基址取调用方交来的值。返回命中对象的
 * 种类，调用方据此决定要不要跑着色、以及按哪一类表项跑。
 *
 * 循环调度路径的 hit_object_execute_shader 在调用点调它：那时栈指针已经越过调用方的
 * 帧与返回项，载荷基址是"相对被调一层帧底"的偏移，命中属性区是被调一层的帧底。 */
nir_def *
panvk_nir_rt_hit_object_load_state(nir_builder *b, nir_deref_instr *object,
                                   struct panvk_nir_rt_state *state,
                                   nir_def *payload)
{
   nir_def *kind = panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_KIND);

   nir_store_var(b, state->hit,
                 nir_ieq_imm(b, kind, PANVK_HIT_OBJECT_HIT), 0x1);
   nir_store_var(b, state->flags,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_FLAGS), 0x1);
   nir_store_var(b, state->tmin,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_TMIN), 0x1);
   nir_store_var(b, state->tmax,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_TMAX), 0x1);
   nir_store_var(b, state->origin,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_ORIGIN),
                 0x7);
   nir_store_var(b, state->dir,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_DIR), 0x7);
   nir_store_var(
      b, state->instance_addr,
      panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_INSTANCE_ADDR), 0x1);
   nir_store_var(b, state->instance_id,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_INSTANCE_ID),
                 0x1);
   nir_store_var(
      b, state->instance_custom_index,
      panvk_hit_object_load(b, object,
                            PANVK_HIT_OBJECT_INSTANCE_CUSTOM_INDEX),
      0x1);
   nir_store_var(
      b, state->primitive_id,
      panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_PRIMITIVE_ID), 0x1);
   nir_store_var(
      b, state->geometry_id_and_flags,
      panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_GEOMETRY_INDEX), 0x1);
   nir_store_var(b, state->hit_kind,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_HIT_KIND),
                 0x1);
   nir_store_var(b, state->sbt_index,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_SBT_INDEX),
                 0x1);
   nir_store_var(b, state->miss_index,
                 panvk_hit_object_load(b, object, PANVK_HIT_OBJECT_SBT_INDEX),
                 0x1);
   nir_store_var(b, state->payload_base, payload, 0x1);

   panvk_hit_object_attributes_copy_out(b, object, state);

   return kind;
}

/* hit_object_execute_shader（单体路径）：把命中对象拷回状态变量，再在非空时按状态
 * 变量分派最近命中或未命中。拷回不做条件分支：最近命中或未命中的内联代码写在条件
 * 里，状态变量与载荷基址在条件之外一次写定。 */
static void
panvk_hit_object_execute_shader(nir_builder *b, nir_intrinsic_instr *intr,
                                const struct panvk_nir_rt_trace_opts *opts,
                                nir_deref_instr *object)
{
   struct panvk_nir_rt_state *state = opts->state;
   nir_def *kind = panvk_nir_rt_hit_object_load_state(b, object, state,
                                                      intr->src[1].ssa);

   nir_push_if(b, nir_ine_imm(b, kind, PANVK_HIT_OBJECT_EMPTY));
   {
      panvk_nir_rt_trace_ray_shade(b, opts, nir_load_var(b, state->flags));
   }
   nir_pop_if(b, NULL);
}

void
panvk_nir_lower_hit_object_calls(nir_shader *shader,
                                 const struct panvk_nir_rt_trace_opts *opts)
{
   nir_intrinsic_instr *intr;

   /* execute_shader 会内联最近命中或未命中阶段，那些阶段里可能还有命中对象
    * （最近的命中里再发一条光线的写法）。每轮只降一条、从头再扫；轮数有界，
    * 上限按阶段数的常见量级给出，超过时留给后端报未处理的指令。 */
   for (unsigned round = 0; round < 64; round++) {
      intr = panvk_hit_object_find_call(nir_shader_get_entrypoint(shader));

      if (intr == NULL)
         return;

      nir_builder b = nir_builder_at(nir_before_instr(&intr->instr));

      nir_deref_instr *object = nir_src_as_deref(intr->src[0]);

      assert(object != NULL);

      if (intr->intrinsic == nir_intrinsic_hit_object_trace_ray)
         panvk_hit_object_trace_ray(&b, intr, opts, object);
      else
         panvk_hit_object_execute_shader(&b, intr, opts, object);

      nir_instr_remove(&intr->instr);
   }
}
