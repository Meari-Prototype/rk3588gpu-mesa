/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 单体路径整管线编译（panvk_nir_rt_pipeline.c 的 panvk_nir_rt_build_monolithic）与
 * 两条路径判定（panvk_rt_pipeline_can_be_monolithic）的主机单测。
 *
 * 四个阶段按降低之后的样子手写：
 *   - 光线生成：往两个存储缓冲写启动下标与着色器记录地址，再发一条光线；
 *   - 最近命中：写载荷（命中种类、几何号、图元号与实例号）；
 *   - 任意命中：调一次 ignore_ray_intersection；
 *   - 未命中：写载荷（启动尺寸与启动下标）。
 * 组表三组：光线生成一般组、三角形命中组（最近命中与任意命中）、未命中一般组。
 * 阶段里载荷与命中属性的访问是"固定名的 32 位基址变量 + 偏移"的 cast 解引用，与
 * panvk_rt_lower_payload_derefs 降出的形状相同；每个阶段另有一个
 * nir_var_shader_call_data 的载荷变量，只用于量载荷区的大小。
 *
 * 判：生成函数返回的着色器通过 nir_validate_shader；最终 NIR 里没有 trace_ray、
 * report_ray_intersection、load_ray_*、load_shader_record_ptr、execute_callable、
 * ignore_ray_intersection、terminate_ray；没有 ubfe、ibfe、bitfield_insert 与任何
 * *_amd 指令；工作组大小为 16×1×1。
 *
 * 另有一例回归：光线生成阶段的载荷操作数是 nir_build_deref_cast 建的 cast
 * 解引用，生成后同样通过校验且不留 trace_ray。
 *
 * 再一例回归：光线生成阶段里 halt 落在 if 的一支末尾，合并块以单来源的 phi 开头。
 * 内联阶段之前降返回要先去掉这种 phi（整份着色器的 nir_lower_returns 先运行
 * nir_opt_remove_phis），否则 nir_lower_returns.c 的 lower_returns_in_if 断言。
 *
 * 路径判定：最近命中里有 trace_ray、有可调用阶段、阶段数 50、库四例返回否，单层
 * 管线返回是。任意命中与相交阶段里的 trace_ray：判据是
 * panvk_rt_pipeline_has_traversal_trace_ray，这两类阶段里有 trace_ray 时为真（两条
 * 路径都不支持，建管线时拒绝），只有最近命中、未命中或光线生成里有的时候为假。
 *
 * 只编 PAN_ARCH=10 一份，只在 x64 host 运行。不建设备。
 */
// 文档：D12-ADV-RT

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "util/macros.h"
#include "util/u_dynarray.h"

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 测试无关），在包含处关掉。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "panvk_nir_rt_pipeline.h"
#include "panvk_rt_launch.h"
#include "panvk_rt_tuning.h"
#include "panvk_tls_layout.h"

/* 光线查询的降低没有独立头文件（与 panvk_vX_shader.c 的用法相同），本文件的
 * 光线查询共享栈一例直接调用它；实现由 meson 的测试目标单独链接进来。 */
bool panvk_nir_lower_ray_queries(struct nir_shader *shader,
                                 uint32_t max_shared_size);

/* 单测用的两处偏移：取值任意，只核对生成函数原样用它们 */
#define TEST_SYSVAL_BASE  256u
#define TEST_TABLE_OFFSET 84u

/* 编出着色器用的 GPU 号：与同一目录的其它主机单测一致（Mali-G610） */
#define TEST_GPU_ID 0xa8670005u

/* 单测用的旋钮取值。主机单测不读环境变量：取值由这个 static 结构给，测试用例在
 * 建着色器之前写它，缺省（全 0）等于起点的 private,auto，即光追管线用私有栈、
 * 光线查询按起点的 16 与 8 项。 */
static struct panvk_rt_tuning test_tuning;

const struct panvk_rt_tuning *
panvk_rt_tuning_get(void)
{
   return &test_tuning;
}

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* ===== 阶段与管线的搭法 ===== */

struct test_stage {
   nir_shader *nir;

   /* 入口处读到的两个基址值（与驱动入口的 prologue 相同） */
   nir_def *payload_base;
   nir_def *hit_attrib_base;
};

/* 阶段的公共开头：一个载荷变量（nir_var_shader_call_data，driver_location 为 0）
 * 与两个固定名的 32 位基址变量，基址在入口各读一次。 */
static void
test_stage_begin(mesa_shader_stage stage, const char *name,
                 const struct glsl_type *payload_type, nir_builder *b,
                 struct test_stage *out)
{
   *b = nir_builder_init_simple_shader(
      stage, pan_get_nir_shader_compiler_options(PAN_ARCH), "%s", name);

   nir_variable_create(b->shader, nir_var_shader_call_data, payload_type,
                       "payload");

   nir_builder prologue = nir_builder_at(
      nir_before_impl(nir_shader_get_entrypoint(b->shader)));

   nir_variable *payload_base = nir_variable_create(
      b->shader, nir_var_shader_temp, glsl_int_type(), PANVK_RT_PAYLOAD_BASE_VAR);
   nir_variable *hit_attrib_base = nir_variable_create(
      b->shader, nir_var_shader_temp, glsl_int_type(),
      PANVK_RT_HIT_ATTRIB_BASE_VAR);

   out->nir = b->shader;
   out->payload_base = nir_load_var(&prologue, payload_base);
   out->hit_attrib_base = nir_load_var(&prologue, hit_attrib_base);
}

/* 四个 32 位分量拼成 vec4（nir_builder 只给 nir_vec，没有按分量数命名的包装） */
static nir_def *
test_vec4(nir_builder *b, nir_def *x, nir_def *y, nir_def *z, nir_def *w)
{
   nir_def *components[4] = { x, y, z, w };

   return nir_vec(b, components, 4);
}

/* 载荷（或命中属性）的 cast 解引用，与 panvk_rt_lower_payload_derefs 相同：
 * 一个 32 位基址值加固定类型。 */
static nir_deref_instr *
test_cast_deref(nir_builder *b, nir_def *base, const struct glsl_type *type)
{
   return nir_build_deref_cast(b, base, nir_var_function_temp, type, 0);
}

/* 存储缓冲变量：描述符集 0，绑定 binding */
static nir_variable *
test_ssbo_create(nir_shader *shader, const char *name,
                 const struct glsl_type *type, unsigned binding)
{
   nir_variable *var = nir_variable_create(shader, nir_var_mem_ssbo, type, name);

   var->data.descriptor_set = 0;
   var->data.binding = binding;

   return var;
}

/* 一条 trace_ray：加速结构地址、光线标志、剔除掩码、三个下标、起点、tmin、方向、
 * tmax 与载荷。载荷是调用方给的 32 位地址值。 */
static void
test_emit_trace_ray(nir_builder *b, nir_def *payload)
{
   nir_intrinsic_instr *trace =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_trace_ray);

   trace->src[0] = nir_src_for_ssa(nir_imm_int64(b, 0x1000));
   trace->src[1] = nir_src_for_ssa(nir_imm_int(b, 0));
   trace->src[2] = nir_src_for_ssa(nir_imm_int(b, 0xff));
   trace->src[3] = nir_src_for_ssa(nir_imm_int(b, 0));
   trace->src[4] = nir_src_for_ssa(nir_imm_int(b, 1));
   trace->src[5] = nir_src_for_ssa(nir_imm_int(b, 0));
   trace->src[6] =
      nir_src_for_ssa(nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(b, 1.0f));
   trace->src[10] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(b, &trace->instr);
}

static nir_shader *
test_build_raygen(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_RAYGEN, "rtp.raygen",
                    glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &s);

   nir_variable *out_id =
      test_ssbo_create(b.shader, "rtp.launch_id",
                       glsl_vector_type(GLSL_TYPE_UINT, 3), 0);
   nir_variable *out_rec =
      test_ssbo_create(b.shader, "rtp.record", glsl_uint_type(), 1);

   nir_store_deref(&b, nir_build_deref_var(&b, out_id),
                   nir_load_ray_launch_id(&b), 0x7);
   nir_store_deref(&b, nir_build_deref_var(&b, out_rec),
                   nir_u2u32(&b, nir_load_shader_record_ptr(&b)), 0x1);

   test_emit_trace_ray(&b, &test_cast_deref(&b, s.payload_base,
                                            glsl_vector_type(GLSL_TYPE_UINT, 4))
                            ->def);

   return s.nir;
}

static nir_shader *
test_build_closest_hit(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtp.closest_hit",
                    glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &s);

   nir_def *payload = test_vec4(&b, nir_load_ray_hit_kind(&b),
                                nir_load_ray_geometry_index(&b),
                                nir_load_primitive_id(&b),
                                nir_load_instance_id(&b));

   nir_store_deref(&b,
                   test_cast_deref(&b, s.payload_base,
                                   glsl_vector_type(GLSL_TYPE_UINT, 4)),
                   payload, 0xf);

   return s.nir;
}

static nir_shader *
test_build_any_hit(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_ANY_HIT, "rtp.any_hit",
                    glsl_vector_type(GLSL_TYPE_UINT, 2), &b, &s);

   nir_intrinsic_instr *ignore = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_ignore_ray_intersection);

   nir_builder_instr_insert(&b, &ignore->instr);

   return s.nir;
}

static nir_shader *
test_build_miss(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_MISS, "rtp.miss",
                    glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &s);

   nir_def *launch_size = nir_load_ray_launch_size(&b);
   nir_def *launch_id = nir_load_ray_launch_id(&b);
   nir_def *payload =
      test_vec4(&b, nir_channel(&b, launch_size, 0),
                nir_channel(&b, launch_size, 1),
                nir_channel(&b, launch_size, 2),
                nir_channel(&b, launch_id, 0));

   nir_store_deref(&b,
                   test_cast_deref(&b, s.payload_base,
                                   glsl_vector_type(GLSL_TYPE_UINT, 4)),
                   payload, 0xf);

   return s.nir;
}

/* 回归例：光线生成阶段的载荷操作数是 nir_build_deref_cast 建的 cast 解引用（基址
 * 取立即数 0），不经阶段里的基址变量。 */
static nir_shader *
test_build_raygen_cast_payload(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_RAYGEN, "rtp.raygen.cast_payload",
                    glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &s);

   nir_deref_instr *payload =
      test_cast_deref(&b, nir_imm_int(&b, 0),
                      glsl_vector_type(GLSL_TYPE_UINT, 4));

   test_emit_trace_ray(&b, &payload->def);

   return s.nir;
}

/* 回归例：if 的一支以 halt 结束、另一支落到合并块，合并块以单来源的 phi 开头。
 *
 *   x = launch_id.x
 *   if (x == 0) { halt } else { y = x + 2 }
 *   phi(y)            -- 合并块只有 else 一个前驱，phi 只有一个来源
 *   写存储缓冲 phi(y)
 *
 * 预处理过的阶段 NIR 与切分后的段都会出现这种形状（halt 落在某一支末尾）。内联前
 * 直接调 nir_lower_returns_impl 时撞 nir_lower_returns.c 的 lower_returns_in_if 断言；
 * 先运行 nir_opt_remove_phis（整份着色器的 nir_lower_returns 就是这样）才对。 */
static nir_shader *
test_build_raygen_single_src_phi(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_RAYGEN, "rtp.raygen.single_src_phi",
                    glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &s);

   nir_variable *out =
      test_ssbo_create(b.shader, "rtp.record", glsl_uint_type(), 1);
   nir_def *x = nir_channel(&b, nir_load_ray_launch_id(&b), 0);

   nir_if *nif = nir_push_if(&b, nir_ieq_imm(&b, x, 0));
   {
      nir_jump(&b, nir_jump_halt);
   }
   nir_push_else(&b, nif);
   nir_def *y = nir_iadd_imm(&b, x, 2);
   nir_pop_if(&b, nif);

   nir_phi_instr *phi = nir_phi_instr_create(b.shader);

   nir_def_init(&phi->instr, &phi->def, 1, 32);
   nir_phi_instr_add_src(phi, nir_if_last_else_block(nif), y);
   nir_builder_instr_insert(&b, &phi->instr);

   nir_store_deref(&b, nir_build_deref_var(&b, out), &phi->def, 0x1);

   return s.nir;
}

/* 含一条 trace_ray 的最小阶段，用于路径判定与嵌套的情形。 */
static nir_shader *
test_build_trace_ray_stage(mesa_shader_stage stage, const char *name)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(stage, name, glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &s);

   test_emit_trace_ray(&b, nir_imm_int(&b, 0));

   return s.nir;
}

/* 管线表项的公共填法：句柄从 1 起，未用的下标填 VK_SHADER_UNUSED_KHR。 */
static struct panvk_rt_group
test_group(uint32_t handle, uint32_t general, uint32_t closest_hit,
           uint32_t any_hit)
{
   return (struct panvk_rt_group){
      .handle = handle,
      .general = general,
      .closest_hit = closest_hit,
      .any_hit = any_hit,
      .intersection = VK_SHADER_UNUSED_KHR,
   };
}

/* ===== 指令计数 ===== */

static unsigned
count_intrinsics(nir_shader *shader, nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            if (nir_instr_as_intrinsic(instr)->intrinsic == op)
               count++;
         }
      }
   }

   return count;
}

/* 名字以 prefix 开头的 intrinsic 条数（load_ray_* 一类）。 */
static unsigned
count_intrinsics_with_prefix(nir_shader *shader, const char *prefix)
{
   const size_t prefix_len = strlen(prefix);
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const char *name =
               nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic]
                  .name;

            if (strncmp(name, prefix, prefix_len) == 0)
               count++;
         }
      }
   }

   return count;
}

/* 名字以 suffix 结尾的 intrinsic 条数（*_amd 一类）。 */
static unsigned
count_intrinsics_with_suffix(nir_shader *shader, const char *suffix)
{
   const size_t suffix_len = strlen(suffix);
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const char *name =
               nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic]
                  .name;
            const size_t name_len = strlen(name);

            if (name_len > suffix_len &&
                strcmp(name + name_len - suffix_len, suffix) == 0)
               count++;
         }
      }
   }

   return count;
}

/* 位域一类的 ALU 指令条数。bifrost 不设 has_bfe，ubfe 一类的指令进后端即触发
 * UNREACHABLE，最终 NIR 里不能有。 */
static unsigned
count_bitfield_alu(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            switch (nir_instr_as_alu(instr)->op) {
            case nir_op_ubfe:
            case nir_op_ibfe:
            case nir_op_bitfield_insert:
               count++;
               break;
            default:
               break;
            }
         }
      }
   }

   return count;
}

/* 仍留在着色器里的某类指令的名字，逐条打印。判据不通过时给出是哪一条，不必再在
 * 开发板上查或改测试才能查明。 */
static void
print_intrinsics_with_prefix(nir_shader *shader, const char *prefix)
{
   const size_t prefix_len = strlen(prefix);

   printf("  left with prefix \"%s\":\n", prefix);

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const char *name =
               nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic]
                  .name;

            if (strncmp(name, prefix, prefix_len) == 0)
               printf("    %s\n", name);
         }
      }
   }
}

/* 整份着色器里不能出现的光追指令与降不掉的指令 */
static void
check_no_ray_tracing_left(nir_shader *shader, const char *what)
{
   CHECK(count_intrinsics(shader, nir_intrinsic_trace_ray) == 0,
         "%s: trace_ray left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_report_ray_intersection) == 0,
         "%s: report_ray_intersection left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_execute_callable) == 0,
         "%s: execute_callable left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_ignore_ray_intersection) == 0,
         "%s: ignore_ray_intersection left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_terminate_ray) == 0,
         "%s: terminate_ray left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_load_shader_record_ptr) == 0,
         "%s: load_shader_record_ptr left", what);
   if (count_intrinsics_with_prefix(shader, "load_ray_") != 0)
      print_intrinsics_with_prefix(shader, "load_ray_");

   CHECK(count_intrinsics_with_prefix(shader, "load_ray_") == 0,
         "%s: load_ray_* left (%u)", what,
         count_intrinsics_with_prefix(shader, "load_ray_"));
   CHECK(count_intrinsics_with_suffix(shader, "_amd") == 0,
         "%s: *_amd intrinsic left (%u)", what,
         count_intrinsics_with_suffix(shader, "_amd"));
   CHECK(count_bitfield_alu(shader) == 0, "%s: bitfield ALU op left (%u)", what,
         count_bitfield_alu(shader));
}

/* ===== 单测 ===== */

/* 四阶段三组：生成、校验、逐条核对最终的 NIR。 */
static void
test_monolithic_pipeline(void)
{
   struct panvk_rt_stage stages[4] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = test_build_raygen() },
      { .stage = MESA_SHADER_CLOSEST_HIT, .nir = test_build_closest_hit() },
      { .stage = MESA_SHADER_ANY_HIT, .nir = test_build_any_hit() },
      { .stage = MESA_SHADER_MISS, .nir = test_build_miss() },
   };
   struct panvk_rt_group groups[3] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      test_group(2, VK_SHADER_UNUSED_KHR, 1, 2),
      test_group(3, 3, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
   };
   struct panvk_rt_pipeline pipeline = {
      .group_count = 3,
      .groups = groups,
      .stage_count = 4,
      .stages = stages,
   };
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   uint32_t scratch_size = 0;
   nir_shader *shader = panvk_nir_rt_build_monolithic(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      &scratch_size);

   CHECK(shader != NULL, "monolithic pipeline: build returned NULL");

   if (shader == NULL)
      goto out;

   nir_validate_shader(shader, "after building the monolithic test pipeline");

   CHECK(shader->info.stage == MESA_SHADER_COMPUTE,
         "monolithic pipeline: stage %d, want compute",
         (int)shader->info.stage);
   CHECK(shader->info.workgroup_size[0] == 16 &&
            shader->info.workgroup_size[1] == 1 &&
            shader->info.workgroup_size[2] == 1,
         "monolithic pipeline: workgroup size %ux%ux%u, want 16x1x1",
         shader->info.workgroup_size[0], shader->info.workgroup_size[1],
         shader->info.workgroup_size[2]);

   /* 载荷区与命中属性区都在暂存区里，命中属性区至少 32 字节 */
   CHECK(scratch_size >= PANVK_RT_MAX_HIT_ATTRIB_SIZE,
         "monolithic pipeline: %u bytes of scratch, want at least %u",
         scratch_size, PANVK_RT_MAX_HIT_ATTRIB_SIZE);

   check_no_ray_tracing_left(shader, "monolithic pipeline");
   CHECK(count_intrinsics(shader, nir_intrinsic_load_base_workgroup_id) >= 1,
         "monolithic pipeline: missing load_base_workgroup_id");

out:
   for (unsigned i = 0; i < 4; i++)
      ralloc_free(stages[i].nir);
}

/* 回归例：载荷操作数是 cast 解引用。生成后校验通过、不留 trace_ray，不崩、不断言。 */
static void
test_payload_cast_deref_pipeline(void)
{
   struct panvk_rt_stage stages[1] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = test_build_raygen_cast_payload() },
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
   };
   struct panvk_rt_pipeline pipeline = {
      .group_count = 1,
      .groups = groups,
      .stage_count = 1,
      .stages = stages,
   };
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   uint32_t scratch_size = 0;
   nir_shader *shader = panvk_nir_rt_build_monolithic(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      &scratch_size);

   CHECK(shader != NULL, "cast deref payload: build returned NULL");

   if (shader == NULL)
      goto out;

   nir_validate_shader(shader, "after building the cast-deref payload pipeline");

   CHECK(count_intrinsics(shader, nir_intrinsic_trace_ray) == 0,
         "cast deref payload: trace_ray left");

out:
   ralloc_free(stages[0].nir);
}

/* 回归例：阶段里 halt 落在 if 的一支末尾、合并块以单来源的 phi 开头。内联前降返回
 * 不断言；生成后校验通过，合并处的值仍写进存储缓冲。 */
static void
test_single_src_phi_pipeline(void)
{
   nir_shader *raygen = test_build_raygen_single_src_phi();

   struct panvk_rt_stage stages[1] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = raygen },
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
   };
   struct panvk_rt_pipeline pipeline = {
      .group_count = 1,
      .groups = groups,
      .stage_count = 1,
      .stages = stages,
   };
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   uint32_t scratch_size = 0;
   nir_shader *shader = panvk_nir_rt_build_monolithic(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      &scratch_size);

   CHECK(shader != NULL, "single-source phi: build returned NULL");

   if (shader != NULL) {
      nir_validate_shader(shader, "after building the single-source phi pipeline");
      check_no_ray_tracing_left(shader, "single-source phi");
      CHECK(count_intrinsics(shader, nir_intrinsic_store_ssbo) +
                  count_intrinsics(shader, nir_intrinsic_store_deref) >= 1,
            "single-source phi: the store after the merge is gone");
   }

   ralloc_free(raygen);
}

/* 路径判定：四例返回否（指明原因），单层管线返回是。 */
static void
test_path_selection(void)
{
   nir_shader *chit_trace_ray =
      test_build_trace_ray_stage(MESA_SHADER_CLOSEST_HIT, "rtp.chit.trace_ray");
   struct panvk_rt_stage recursive_stages[1] = {
      { .stage = MESA_SHADER_CLOSEST_HIT, .nir = chit_trace_ray },
   };
   struct panvk_rt_pipeline recursive = {
      .group_count = 0,
      .groups = NULL,
      .stage_count = 1,
      .stages = recursive_stages,
   };

   CHECK(!panvk_rt_pipeline_can_be_monolithic(&recursive, 0),
         "path: closest hit with trace_ray must not be monolithic");
   CHECK(panvk_rt_pipeline_loop_path_reason(&recursive, 0) ==
            PANVK_RT_LOOP_PATH_RECURSIVE,
         "path: closest hit with trace_ray: want reason RECURSIVE");

   struct panvk_rt_stage callable_stages[1] = {
      { .stage = MESA_SHADER_CALLABLE, .nir = NULL },
   };
   struct panvk_rt_pipeline callable = {
      .group_count = 0,
      .groups = NULL,
      .stage_count = 1,
      .stages = callable_stages,
   };

   CHECK(!panvk_rt_pipeline_can_be_monolithic(&callable, 0),
         "path: callable stage must not be monolithic");
   CHECK(panvk_rt_pipeline_loop_path_reason(&callable, 0) ==
            PANVK_RT_LOOP_PATH_CALLABLE,
         "path: callable stage: want reason CALLABLE");

   struct panvk_rt_stage many_stages[50];

   memset(many_stages, 0, sizeof(many_stages));
   for (unsigned i = 0; i < 50; i++)
      many_stages[i].stage = MESA_SHADER_RAYGEN;

   struct panvk_rt_pipeline many = {
      .group_count = 0,
      .groups = NULL,
      .stage_count = 50,
      .stages = many_stages,
   };

   CHECK(!panvk_rt_pipeline_can_be_monolithic(&many, 0),
         "path: 50 stages must not be monolithic");
   CHECK(panvk_rt_pipeline_loop_path_reason(&many, 0) ==
            PANVK_RT_LOOP_PATH_STAGE_COUNT,
         "path: 50 stages: want reason STAGE_COUNT");

   struct panvk_rt_stage raygen_stages[1] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = NULL },
   };
   struct panvk_rt_pipeline single_level = {
      .group_count = 0,
      .groups = NULL,
      .stage_count = 1,
      .stages = raygen_stages,
   };

   CHECK(!panvk_rt_pipeline_can_be_monolithic(
            &single_level, VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR),
         "path: pipeline library must not be monolithic");
   CHECK(panvk_rt_pipeline_loop_path_reason(
            &single_level, VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR) ==
            PANVK_RT_LOOP_PATH_LIBRARY,
         "path: pipeline library: want reason LIBRARY");

   CHECK(panvk_rt_pipeline_can_be_monolithic(&single_level, 0),
         "path: a single-level pipeline must be monolithic");
   CHECK(panvk_rt_pipeline_loop_path_reason(&single_level, 0) ==
            PANVK_RT_LOOP_PATH_NONE,
         "path: a single-level pipeline: want reason NONE");

   ralloc_free(chit_trace_ray);
}

/* 任意命中与相交阶段里的 trace_ray：两条路径都不支持（单体路径会逐层重复内联同一个
 * 阶段，循环调度路径的遍历段不可挂起），建管线时拒绝。最近命中、未命中与光线生成里
 * 的 trace_ray 不算：最近命中与未命中属于循环调度路径能支持的递归，光线生成从入口
 * 进入。 */
static void
test_traversal_trace_ray(void)
{
   static const struct {
      mesa_shader_stage stage;
      const char *name;
      bool want;
   } cases[] = {
      { MESA_SHADER_ANY_HIT, "rtp.any_hit.trace_ray", true },
      { MESA_SHADER_INTERSECTION, "rtp.intersection.trace_ray", true },
      { MESA_SHADER_CLOSEST_HIT, "rtp.closest_hit.trace_ray", false },
      { MESA_SHADER_MISS, "rtp.miss.trace_ray", false },
      { MESA_SHADER_RAYGEN, "rtp.raygen.trace_ray", false },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_shader *nir = test_build_trace_ray_stage(cases[i].stage, cases[i].name);
      struct panvk_rt_stage stages[1] = {
         { .stage = cases[i].stage, .nir = nir },
      };
      uint32_t count = 0;
      const uint32_t found =
         panvk_rt_pipeline_traversal_trace_ray_stage(stages, 1, &count);

      CHECK(panvk_rt_pipeline_has_traversal_trace_ray(stages, 1) ==
               cases[i].want,
            "traversal trace ray: %s: want %s",
            mesa_shader_stage_name(cases[i].stage),
            cases[i].want ? "true" : "false");

      if (cases[i].want) {
         CHECK(found == 0, "traversal trace ray: %s: the stage index is %u, "
                           "want 0",
               mesa_shader_stage_name(cases[i].stage), found);
         CHECK(count == 1, "traversal trace ray: %s: %u trace_ray, want 1",
               mesa_shader_stage_name(cases[i].stage), count);
      } else {
         CHECK(found == 1, "traversal trace ray: %s: the stage index is %u, "
                           "want 1 (no such stage)",
               mesa_shader_stage_name(cases[i].stage), found);
         CHECK(count == 0, "traversal trace ray: %s: %u trace_ray, want 0",
               mesa_shader_stage_name(cases[i].stage), count);
      }

      ralloc_free(nir);
   }

   /* 任意命中阶段里没有 trace_ray：不算；阶段表为空：不算 */
   {
      nir_shader *nir = test_build_any_hit();
      struct panvk_rt_stage stages[1] = {
         { .stage = MESA_SHADER_ANY_HIT, .nir = nir },
      };

      CHECK(!panvk_rt_pipeline_has_traversal_trace_ray(stages, 1),
            "traversal trace ray: an any-hit without trace_ray must not count");
      CHECK(!panvk_rt_pipeline_has_traversal_trace_ray(stages, 0),
            "traversal trace ray: an empty stage list must not count");

      ralloc_free(nir);
   }

   /* 多个阶段：返回第一个含 trace_ray 的遍历阶段 */
   {
      nir_shader *raygen = test_build_trace_ray_stage(MESA_SHADER_RAYGEN,
                                                     "rtp.raygen.trace_ray");
      nir_shader *any_hit = test_build_trace_ray_stage(MESA_SHADER_ANY_HIT,
                                                      "rtp.any_hit.trace_ray");
      struct panvk_rt_stage stages[2] = {
         { .stage = MESA_SHADER_RAYGEN, .nir = raygen },
         { .stage = MESA_SHADER_ANY_HIT, .nir = any_hit },
      };
      uint32_t count = 0;
      const uint32_t found =
         panvk_rt_pipeline_traversal_trace_ray_stage(stages, 2, &count);

      CHECK(found == 1, "traversal trace ray: the stage index is %u, want 1",
            found);
      CHECK(count == 1, "traversal trace ray: %u trace_ray, want 1", count);

      ralloc_free(raygen);
      ralloc_free(any_hit);
   }
}

/* ===== 遍历栈与光线查询的共享栈 ===== */

/* 找一条第二操作数是给定立即数的 ALU 指令。共享栈的步长体现在遍历的两处算式：
 * 栈指针按 ring 回绕时对 entries × stride 取模（是 2 的幂时折成按位与），退出条件
 * 比较栈指针与 stride。缺省私有栈的两处是 umod(76) 与 ilt(1)，旋钮 16 时是
 * 1024 的环（iand 1023）与 ilt(64)。 */
static bool
alu_has_imm(nir_shader *shader, nir_op op, int64_t value)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op != op || !nir_src_is_const(alu->src[1].src))
               continue;

            if (nir_src_as_int(alu->src[1].src) == value)
               return true;
         }
      }
   }

   return false;
}

/* 单级光线生成管线（一条 trace_ray，含一次遍历），走单体路径。scratch_size_out
 * 给出编译前 NIR 的暂存区大小：后端把整段暂存区换成按字寻址的数组、再按 vec4
 * 对齐降回暂存区（panvk_rt_stack.h 的文件头；建管线时已经写了 scratch_size，
 * 后端因此沿用 vec4 口径，见 pan_scratch_layout.h），每个 4 字节的字占 16 字节
 * 线程栈，因此 tls_size = ceil(scratch_size / 4) × 16（寄存器溢出另加）。 */
static nir_shader *
test_build_raygen_pipeline(uint32_t *scratch_size_out)
{
   nir_shader *raygen = test_build_raygen();
   struct panvk_rt_stage stages[1] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = raygen },
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
   };
   struct panvk_rt_pipeline pipeline = {
      .group_count = 1,
      .groups = groups,
      .stage_count = 1,
      .stages = stages,
   };
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   uint32_t scratch_size = 0;
   nir_shader *shader = panvk_nir_rt_build_monolithic(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      &scratch_size);

   ralloc_free(raygen);

   *scratch_size_out = scratch_size;

   return shader;
}

/* 一个计算着色器里有一段按下标动态访问的局部数组，着色器自己不带暂存区（scratch_size
 * 为 0）：后端的 bifrost_preprocess_nir 把它降成暂存区时按类型自然大小排（见
 * pan_scratch_layout.h），每个 4 字节的字占 4 字节线程栈。本测试据此核实这样一个
 * 数组降到暂存区之后每项占几字节——llama.cpp 的查表数组就是这一种
 * （llama.cpp 的查表数组）。建管线时已经写了 scratch_size 的光追着色器是另一种，
 * 见 test_pipeline_private_stack。 */
static nir_shader *
test_build_scratch_shader(unsigned words)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "scratch %u words", words);

   b.shader->info.workgroup_size[0] = 16;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_variable *array = nir_local_variable_create(
      b.impl, glsl_array_type(glsl_uint_type(), words, 0), "scratch");

   /* 运行期下标：从固定地址读一个 32 位值，避免这条单测依赖驱动的 sysval 降低
    * （load_local_invocation_index 在驱动里由 panvk_lower_sysvals 换成推常量）。 */
   nir_def *index = nir_load_global(&b, 1, 32, nir_imm_int64(&b, 0x1000),
                                    .access = ACCESS_NON_WRITEABLE);
   nir_deref_instr *slot =
      nir_build_deref_array(&b, nir_build_deref_var(&b, array), index);

   nir_store_deref(&b, slot, index, 0x1);
   nir_store_deref(&b, nir_build_deref_array(&b, nir_build_deref_var(&b, array),
                                             nir_iadd_imm(&b, index, 1)),
                   nir_load_deref(&b, slot), 0x1);

   return b.shader;
}

/* 编一遍，取 pan_shader_info 的 tls_size。 */
static void
test_compile_shader(nir_shader *shader, struct pan_shader_info *info)
{
   pan_preprocess_nir(shader, TEST_GPU_ID);
   pan_postprocess_nir(shader, TEST_GPU_ID);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;

   pan_shader_compile(shader, &inputs, &binary, info);
   util_dynarray_fini(&binary);
}

/* 暂存区的每个 4 字节的字占 4 字节线程栈（元素步长取自然大小，见
 * pan_scratch_layout.h）：84 个字（命中属性区的 32 字节加 76 项的私有遍历栈，
 * 76 × 4 = 304 字节）编出 336 字节 tls_size；只放命中属性区的 8 个字编出 32 字节。
 * 遍历栈的私有数组因此是每项 4 字节。 */
static void
test_private_stack_tls_cost(void)
{
   nir_shader *shader = test_build_scratch_shader(84);
   struct pan_shader_info info;

   test_compile_shader(shader, &info);

   CHECK(info.tls_size == 84 * 4,
         "tls cost: 84 words: tls_size %u, want %u", info.tls_size, 84 * 4);
   CHECK(info.tls_size - 8 * 4 == 76 * 4,
         "tls cost: the 76-entry stack takes %u bytes, want %u",
         info.tls_size - 8 * 4, 76 * 4);

   printf("tls cost: 84 words -> tls_size=%u; 76-entry private stack = %u "
          "bytes\n",
          info.tls_size, 76 * 4);

   ralloc_free(shader);
}

/* 带暂存区的光追着色器（建管线时写了 scratch_size）沿用 vec4 口径：暂存区的每个
 * 4 字节的字占 16 字节线程栈（panvk_rt_stack.h 的文件头），这里由编译前的暂存区
 * 大小换算 tls_size 的下限。 */
static uint32_t
test_expected_tls_size(uint32_t scratch_size)
{
   return DIV_ROUND_UP(scratch_size, 4) * 16;
}

/* 同一份管线在两种栈放法下的暂存区大小（编译前），供私有栈一例核对增加的字节数 */
static uint32_t test_shared_stack_scratch;

/* 旋钮 16,auto：遍历栈放共享内存，每个工作组 16 × 16 × 4 = 1024 字节，步长是
 * 工作组大小 × 4 = 64 字节。 */
static void
test_pipeline_shared_stack(void)
{
   memset(&test_tuning, 0, sizeof(test_tuning));
   test_tuning.stack_pipeline = 16;

   uint32_t scratch_size = 0;
   nir_shader *shader = test_build_raygen_pipeline(&scratch_size);

   CHECK(shader != NULL, "shared stack: build returned NULL");

   if (shader == NULL)
      return;

   nir_validate_shader(shader, "after building the shared-stack pipeline");

   CHECK(shader->info.shared_size == 1024,
         "shared stack: shared_size %u, want 1024 (16 entries × 16 lanes × 4)",
         shader->info.shared_size);
   CHECK(count_intrinsics(shader, nir_intrinsic_store_shared) > 0,
         "shared stack: the traversal does not write the shared stack");
   CHECK(alu_has_imm(shader, nir_op_ilt, 64),
         "shared stack: no stack-empty check against the 64-byte stride");
   /* 16 × 64 是 2 的幂，nir_umod_imm 折成 x & 1023 */
   CHECK(alu_has_imm(shader, nir_op_iand, 1024 - 1),
         "shared stack: no ring wrap of 16 entries × 64-byte stride");

   test_shared_stack_scratch = scratch_size;

   printf("shared stack: shared_size=%u scratch_size=%u tls_size>=%u\n",
          shader->info.shared_size, scratch_size,
          test_expected_tls_size(scratch_size));

   ralloc_free(shader);
}

/* 旋钮 private,auto（缺省）：栈照起点放私有内存，shared_size 不因栈增加；编出的
 * 着色器与起点相同（现有用例全过是判据）。 */
static void
test_pipeline_private_stack(void)
{
   memset(&test_tuning, 0, sizeof(test_tuning));

   uint32_t scratch_size = 0;
   nir_shader *shader = test_build_raygen_pipeline(&scratch_size);

   CHECK(shader != NULL, "private stack: build returned NULL");

   if (shader == NULL)
      return;

   nir_validate_shader(shader, "after building the private-stack pipeline");

   CHECK(shader->info.shared_size == 0,
         "private stack: shared_size %u, want 0", shader->info.shared_size);
   CHECK(count_intrinsics(shader, nir_intrinsic_store_shared) == 0 &&
            count_intrinsics(shader, nir_intrinsic_load_shared) == 0,
         "private stack: the traversal uses shared memory");
   CHECK(alu_has_imm(shader, nir_op_umod, 76),
         "private stack: no ring modulo of the 76 private entries");
   CHECK(alu_has_imm(shader, nir_op_ilt, 1),
         "private stack: no stack-empty check against the 1-entry stride");

   /* 同一份管线在共享栈下是 test_shared_stack_scratch；私有栈多出 76 项 × 4 字节
    * 的暂存区，这份管线建好后带着 scratch_size，编成线程栈时每 4 字节占 16 字节，
    * 即多 76 × 16 = 1216 字节。 */
   CHECK(scratch_size == test_shared_stack_scratch + 76 * 4,
         "private stack: scratch_size %u, want %u (shared %u + 76 × 4 bytes)",
         scratch_size, test_shared_stack_scratch + 76 * 4,
         test_shared_stack_scratch);
   CHECK(test_expected_tls_size(scratch_size) ==
            test_expected_tls_size(test_shared_stack_scratch) + 76 * 16,
         "private stack: tls_size %u, want %u (shared %u + 76 × 16 bytes)",
         test_expected_tls_size(scratch_size),
         test_expected_tls_size(test_shared_stack_scratch) + 76 * 16,
         test_expected_tls_size(test_shared_stack_scratch));

   printf("private stack: shared_size=%u scratch_size=%u tls_size>=%u\n",
          shader->info.shared_size, scratch_size,
          test_expected_tls_size(scratch_size));

   ralloc_free(shader);
}

/* 一个计算着色器里放 count 个光线查询：每个查询一个状态变量，工作组 16×1×1。 */
static nir_shader *
test_build_ray_query_shader(unsigned count)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "ray queries %u", count);

   b.shader->info.workgroup_size[0] = 16;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = count;

   for (unsigned i = 0; i < count; i++) {
      nir_variable *var = nir_variable_create(b.shader, nir_var_shader_temp,
                                               glsl_uint64_t_type(), "ray.query");
      var->data.ray_query = true;
   }

   return b.shader;
}

/* 光线查询的共享栈项数：旋钮 auto 时照起点（一个查询每条光线 16 项、多个查询
 * 8 项）；旋钮给 8 时一个与两个查询都每条光线 8 项 = 工作组大小 16 × 8 × 4 =
 * 512 字节一个查询。 */
static void
test_ray_query_shared_stack(void)
{
   const uint32_t max_shared_size = 64 * 1024;

   /* 缺省 auto：照起点 */
   memset(&test_tuning, 0, sizeof(test_tuning));
   {
      nir_shader *one = test_build_ray_query_shader(1);
      CHECK(panvk_nir_lower_ray_queries(one, max_shared_size),
            "ray query auto: one query: lowering made no progress");
      CHECK(one->info.shared_size == 16 * 16 * 4,
            "ray query auto: one query: shared_size %u, want %u",
            one->info.shared_size, 16 * 16 * 4);
      ralloc_free(one);

      nir_shader *two = test_build_ray_query_shader(2);
      CHECK(panvk_nir_lower_ray_queries(two, max_shared_size),
            "ray query auto: two queries: lowering made no progress");
      CHECK(two->info.shared_size == 2 * 16 * 8 * 4,
            "ray query auto: two queries: shared_size %u, want %u",
            two->info.shared_size, 2 * 16 * 8 * 4);
      ralloc_free(two);
   }

   /* 旋钮 8：每条光线 8 项，不再按查询个数分档 */
   test_tuning.stack_ray_query = 8;
   {
      nir_shader *one = test_build_ray_query_shader(1);
      CHECK(panvk_nir_lower_ray_queries(one, max_shared_size),
            "ray query 8: one query: lowering made no progress");
      CHECK(one->info.shared_size == 16 * 8 * 4,
            "ray query 8: one query: shared_size %u, want %u (16 lanes × 8 "
            "entries × 4)",
            one->info.shared_size, 16 * 8 * 4);
      ralloc_free(one);

      nir_shader *two = test_build_ray_query_shader(2);
      CHECK(panvk_nir_lower_ray_queries(two, max_shared_size),
            "ray query 8: two queries: lowering made no progress");
      CHECK(two->info.shared_size == 2 * 16 * 8 * 4,
            "ray query 8: two queries: shared_size %u, want %u (two regions of "
            "16 lanes × 8 entries × 4)",
            two->info.shared_size, 2 * 16 * 8 * 4);
      ralloc_free(two);
   }

   memset(&test_tuning, 0, sizeof(test_tuning));
}

/* 启动下标的 NIR 版本与 C 版本（panvk_rt_launch.h）逐例一致：构建器打开常量折叠，
 * 传入常数线性下标与三个维度，NIR 版本的启动下标与越界判定折成常数，与 C 版本逐个
 * 比较。排布关闭与打开各一遍，每种尺寸枚举 panvk_rt_launch_groups 给的整个网格
 * （含越界的调用者）。尺寸取 panvk_rt_launch_test 一一对应一组里的小尺寸。 */
static void
test_launch_id_matches_c(void)
{
   static const struct {
      uint32_t w, h, d;
   } sizes[] = {
      {13, 7, 1}, {16, 16, 1}, {8, 8, 3}, {5, 4, 2}, {4, 4, 1},
      {4, 9, 3},  {17, 5, 1},  {3, 9, 2}, {9, 3, 1}, {1, 1, 1},
   };
   unsigned checked = 0;

   for (unsigned pass = 0; pass < 2; pass++) {
      const bool swizzle = pass == 1;

      memset(&test_tuning, 0, sizeof(test_tuning));
      test_tuning.swizzle = swizzle ? 1 : 0;

      for (unsigned s = 0; s < ARRAY_SIZE(sizes); s++) {
         const uint32_t w = sizes[s].w, h = sizes[s].h, d = sizes[s].d;
         uint32_t gx = 0, gy = 0, gz = 0;
         unsigned bad = 0;

         CHECK(panvk_rt_launch_groups(w, h, d, swizzle, &gx, &gy, &gz),
               "launch id nir: %ux%ux%u rejected", w, h, d);

         /* 每个下标的结果按下标次序写进一条 store_global（值是 x、y、z 与越界位），
          * 整份着色器过一遍常量折叠之后按同一次序读回各条的常数值。nir_channel
          * 产生的 mov 不经构建器的即时折叠，所以不在构建时读。 */
         nir_builder b = nir_builder_init_simple_shader(
            MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
            "launch id %ux%ux%u", w, h, d);

         nir_def *size = nir_imm_ivec3(&b, (int)w, (int)h, (int)d);
         const uint32_t indices = gx * gy * gz * PANVK_RT_LAUNCH_WORKGROUP_SIZE;

         for (uint32_t idx = 0; idx < indices; idx++) {
            nir_def *index = nir_imm_int(&b, (int)idx);
            nir_def *id = panvk_nir_rt_launch_id(&b, index, size);
            nir_def *oob = panvk_nir_rt_launch_out_of_bounds(&b, index, size);

            nir_store_global(&b,
                             nir_vec4(&b, nir_channel(&b, id, 0),
                                      nir_channel(&b, id, 1),
                                      nir_channel(&b, id, 2),
                                      nir_b2i32(&b, oob)),
                             nir_imm_int64(&b, 0x10000 + (int64_t)idx * 16));
         }

         nir_opt_constant_folding(b.shader);

         uint32_t idx = 0;

         nir_foreach_function_impl(impl, b.shader) {
            nir_foreach_block(block, impl) {
               nir_foreach_instr(instr, block) {
                  if (instr->type != nir_instr_type_intrinsic)
                     continue;

                  nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

                  if (intr->intrinsic != nir_intrinsic_store_global)
                     continue;

                  nir_load_const_instr *value =
                     nir_src_as_load_const(intr->src[0]);
                  uint32_t cx, cy, cz;

                  panvk_rt_launch_id(idx, w, h, swizzle, &cx, &cy, &cz);
                  const bool coob =
                     panvk_rt_launch_out_of_bounds(idx, w, h, d, swizzle);

                  if (value == NULL) {
                     if (bad++ == 0)
                        CHECK(false, "launch id nir: %ux%ux%u swizzle %d index "
                              "%u did not fold to constants",
                              w, h, d, swizzle, idx);
                     idx++;
                     continue;
                  }

                  const uint32_t nx = value->value[0].u32;
                  const uint32_t ny = value->value[1].u32;
                  const uint32_t nz = value->value[2].u32;
                  const bool noob = value->value[3].u32 != 0;

                  if ((nx != cx || ny != cy || nz != cz || noob != coob) &&
                      bad++ == 0)
                     CHECK(false,
                           "launch id nir: %ux%ux%u swizzle %d index %u: nir "
                           "(%u, %u, %u) oob %d, C (%u, %u, %u) oob %d",
                           w, h, d, swizzle, idx, nx, ny, nz, noob, cx, cy,
                           cz, coob);
                  idx++;
                  checked++;
               }
            }
         }

         CHECK(idx == indices, "launch id nir: %ux%ux%u swizzle %d: %u stores "
               "read back, want %u", w, h, d, swizzle, idx, indices);

         ralloc_free(b.shader);
      }
   }

   memset(&test_tuning, 0, sizeof(test_tuning));
   printf("launch id nir: %u invocations match the C version\n", checked);
}

/* 拆片派发时 panvk_nir_rt_linear_index 必须把 base_workgroup_id 加到硬件工作组号上：
 * Mali 硬件不把 JOB_OFFSET 加进 wg_id，长派发拆片通过 sysval base（load_base_workgroup_id）
 * 传入长方体偏移。用 huge_dispatch（1<<30 x 1 x 1、32768 x 32768 x 1）与 CTS 三组
 * 大尺寸（317x3331x1、128x128x128、2048x4096x1）的非零基工作组号核对线性下标、
 * 启动下标与越界判定。 */
static void
test_linear_index_base_workgroup_id(void)
{
   struct split_case {
      const char *name;
      uint32_t w, h, d;
      bool swizzle;
      uint32_t gx, gy;
      uint32_t base_x, base_y;
      uint32_t hw_x, hw_y;
      uint32_t lane;
      uint32_t want_linear;
      uint32_t want_x, want_y, want_z;
      bool want_oob;
   };

   static const struct split_case cases[] = {
      /* huge_dispatch: 1<<30 x 1 x 1, wg=65535x1025x1, piece 15 (base.y=960) */
      {"huge 2^30x1x1 last in-bounds", 1u << 30, 1, 1, false, 65535, 1025,
       0, 960, 1023, 64, 15, (1u << 30) - 1, (1u << 30) - 1, 0, 0, false},
      {"huge 2^30x1x1 first oob", 1u << 30, 1, 1, false, 65535, 1025,
       0, 960, 1024, 64, 0, 1u << 30, 0, 0, 1, true},
      {"huge 2^30x1x1 last padding", 1u << 30, 1, 1, false, 65535, 1025,
       1024, 1024, 64510, 0, 15, 1074773999u, 1032175u, 0, 1, true},
      /* huge_dispatch: 32768 x 32768 x 1, wg=65535x1025x1, piece 15 */
      {"huge 32768x32768x1 last in-bounds", 32768, 32768, 1, false, 65535, 1025,
       0, 960, 1023, 64, 15, (1u << 30) - 1, 32767, 32767, 0, false},
      {"huge 32768x32768x1 first oob", 32768, 32768, 1, false, 65535, 1025,
       0, 960, 1024, 64, 0, 1u << 30, 0, 0, 1, true},
      /* CTS launchidext/launchsizeext: 317 x 3331 x 1, wg=65535x2x1 */
      {"cts 317x3331x1 mid-row base.x", 317, 3331, 1, false, 65535, 2,
       16384, 0, 100, 0, 3, 263747u, 3, 832, 0, false},
      {"cts 317x3331x1 last in-bounds", 317, 3331, 1, false, 65535, 2,
       0, 1, 460, 0, 6, 1055926u, 316, 3330, 0, false},
      {"cts 317x3331x1 first oob", 317, 3331, 1, false, 65535, 2,
       0, 1, 460, 0, 7, 1055927u, 0, 0, 1, true},
      /* CTS launchidext/launchsizeext: 128 x 128 x 128, wg=65535x3x1 */
      {"cts 128x128x128 last in-bounds", 128, 128, 128, false, 65535, 3,
       0, 2, 1, 0, 15, 2097151u, 127, 127, 127, false},
      {"cts 128x128x128 first oob", 128, 128, 128, false, 65535, 3,
       0, 2, 2, 0, 0, 2097152u, 0, 0, 128, true},
      {"cts 128x128x128 swizzle last in-bounds", 128, 128, 128, true, 65535, 3,
       0, 2, 1, 0, 15, 2097151u, 127, 127, 127, false},
      {"cts 128x128x128 swizzle first oob", 128, 128, 128, true, 65535, 3,
       0, 2, 2, 0, 0, 2097152u, 0, 0, 128, true},
      /* CTS launchidext/launchsizeext: 2048 x 4096 x 1, wg=65535x9x1 */
      {"cts 2048x4096x1 last in-bounds", 2048, 4096, 1, false, 65535, 9,
       0, 8, 7, 0, 15, 8388607u, 2047, 4095, 0, false},
      {"cts 2048x4096x1 first oob", 2048, 4096, 1, false, 65535, 9,
       0, 8, 8, 0, 0, 8388608u, 0, 0, 1, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct split_case *c = &cases[i];

      memset(&test_tuning, 0, sizeof(test_tuning));
      test_tuning.swizzle = c->swizzle ? 1 : 0;

      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
         "linear index split %s", c->name);
      b.shader->info.workgroup_size[0] = PANVK_RT_LAUNCH_WORKGROUP_SIZE;
      b.shader->info.workgroup_size[1] = 1;
      b.shader->info.workgroup_size[2] = 1;

      nir_def *size = nir_imm_ivec3(&b, (int)c->w, (int)c->h, (int)c->d);
      nir_def *idx = panvk_nir_rt_linear_index(&b);
      nir_def *id = panvk_nir_rt_launch_id(&b, idx, size);
      nir_def *oob = panvk_nir_rt_launch_out_of_bounds(&b, idx, size);

      nir_store_global(&b, idx, nir_imm_int64(&b, 0x10000));
      nir_store_global(&b,
                       nir_vec4(&b, nir_channel(&b, id, 0),
                                nir_channel(&b, id, 1),
                                nir_channel(&b, id, 2), nir_b2i32(&b, oob)),
                       nir_imm_int64(&b, 0x10010));

      CHECK(count_intrinsics(b.shader, nir_intrinsic_load_base_workgroup_id) >= 1,
            "linear index split %s: missing load_base_workgroup_id", c->name);

      /* 替换拆片派发时的硬件工作组号、基工作组号与网格组数，折叠求值 */
      nir_foreach_function_impl(impl, b.shader) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr_safe(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               nir_builder sub = nir_builder_at(nir_before_instr(instr));
               nir_def *rep = NULL;

               switch (intr->intrinsic) {
               case nir_intrinsic_load_workgroup_id:
                  rep = nir_imm_ivec3(&sub, (int)c->hw_x, (int)c->hw_y, 0);
                  break;
               case nir_intrinsic_load_base_workgroup_id:
                  rep = nir_imm_ivec3(&sub, (int)c->base_x, (int)c->base_y, 0);
                  break;
               case nir_intrinsic_load_num_workgroups:
                  rep = nir_imm_ivec3(&sub, (int)c->gx, (int)c->gy, 1);
                  break;
               case nir_intrinsic_load_workgroup_size:
                  rep = nir_imm_ivec3(&sub, (int)PANVK_RT_LAUNCH_WORKGROUP_SIZE,
                                      1, 1);
                  break;
               case nir_intrinsic_load_local_invocation_id:
                  rep = nir_imm_ivec3(&sub, (int)c->lane, 0, 0);
                  break;
               default:
                  break;
               }

               if (rep != NULL)
                  nir_def_replace(&intr->def, rep);
            }
         }
      }

      while (nir_opt_constant_folding(b.shader))
         ;

      nir_load_const_instr *got_idx = NULL;
      nir_load_const_instr *got_vec = NULL;

      nir_foreach_function_impl(impl, b.shader) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (intr->intrinsic != nir_intrinsic_store_global)
                  continue;

               if (got_idx == NULL)
                  got_idx = nir_src_as_load_const(intr->src[0]);
               else
                  got_vec = nir_src_as_load_const(intr->src[0]);
            }
         }
      }

      CHECK(got_idx != NULL && got_vec != NULL,
            "linear index split %s: outputs did not fold to constants", c->name);
      if (got_idx != NULL && got_vec != NULL) {
         const uint32_t lin = got_idx->value[0].u32;
         const uint32_t x = got_vec->value[0].u32;
         const uint32_t y = got_vec->value[1].u32;
         const uint32_t z = got_vec->value[2].u32;
         const bool is_oob = got_vec->value[3].u32 != 0;

         CHECK(lin == c->want_linear,
               "linear index split %s: linear %u, want %u", c->name, lin,
               c->want_linear);
         CHECK(is_oob == c->want_oob,
               "linear index split %s: oob %d, want %d", c->name, is_oob,
               c->want_oob);
         if (!c->want_oob) {
            CHECK(x == c->want_x && y == c->want_y && z == c->want_z,
                  "linear index split %s: id (%u, %u, %u), want (%u, %u, %u)",
                  c->name, x, y, z, c->want_x, c->want_y, c->want_z);
         }
      }

      ralloc_free(b.shader);
   }

   memset(&test_tuning, 0, sizeof(test_tuning));
   printf("linear index split: %u case(s) checked\n",
          (unsigned)ARRAY_SIZE(cases));
}

/* 旋钮 RK_VK_RT_SWIZZLE：关闭时编出的光线生成管线与起点相同（现有用例全过、两遍关闭
 * 的 ALU 条数相同是判据），打开时多出小块排布的一支、暂存区不变，且不留光追指令与
 * 位域指令（bifrost 不设 has_bfe）。 */
static unsigned
count_alu(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu)
               count++;
         }
      }
   }

   return count;
}

static void
test_pipeline_swizzle(void)
{
   uint32_t scratch_off = 0, scratch_on = 0;

   memset(&test_tuning, 0, sizeof(test_tuning));
   nir_shader *off = test_build_raygen_pipeline(&scratch_off);

   test_tuning.swizzle = 1;
   nir_shader *on = test_build_raygen_pipeline(&scratch_on);

   memset(&test_tuning, 0, sizeof(test_tuning));
   nir_shader *off_again = test_build_raygen_pipeline(&scratch_off);

   CHECK(off != NULL && on != NULL && off_again != NULL,
         "swizzle: build returned NULL");

   if (off == NULL || on == NULL || off_again == NULL)
      goto out;

   nir_validate_shader(on, "after building the swizzled raygen pipeline");

   const unsigned alu_off = count_alu(off);
   const unsigned alu_on = count_alu(on);

   CHECK(count_alu(off_again) == alu_off,
         "swizzle: off builds %u then %u ALU instructions", alu_off,
         count_alu(off_again));
   CHECK(alu_on > alu_off,
         "swizzle: on builds %u ALU instructions, off %u (want more when on)",
         alu_on, alu_off);
   CHECK(scratch_on == scratch_off,
         "swizzle: scratch %u bytes on, %u off (want equal)", scratch_on,
         scratch_off);

   /* 小块排布只用移位、与、或和整数乘除，不写位域指令；后端选项打开
    * lower_bitfield_extract，代数化简也不会把"移位再与"合成 ubfe */
   check_no_ray_tracing_left(on, "swizzle on");

   printf("swizzle: raygen pipeline ALU %u off, %u on\n", alu_off, alu_on);

out:
   ralloc_free(off);
   ralloc_free(on);
   ralloc_free(off_again);
}

/* 统计着色器里的 if 控制流个数（递归计所有块与嵌套控制流） */
static unsigned
count_cf_ifs_list(struct exec_list *cf_list)
{
   unsigned count = 0;

   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         count++;
         count += count_cf_ifs_list(&nif->then_list);
         count += count_cf_ifs_list(&nif->else_list);
      } else if (node->type == nir_cf_node_loop) {
         nir_loop *loop = nir_cf_node_as_loop(node);
         count += count_cf_ifs_list(&loop->body);
         count += count_cf_ifs_list(&loop->continue_list);
      }
   }

   return count;
}

/* dEQP-VK.ray_query.misc.dynamic_indexing：计算着色器声明 rayQueryEXT[48] 并动态
 * 索引初始化与推进。按逐条查询分配私有栈、结构体拆成几十条标量数组时，Valhall
 * vec4 暂存区会膨胀到 73728 B（每线程 128 KiB，整块 TLS 4.75 GiB 超出 4 GiB VA
 * 窗口，vkEndCommandBuffer 回 VK_ERROR_OUT_OF_DEVICE_MEMORY），本用例据此核对
 * 新的分配。 */
static void
test_ray_query_array_tls_budget(void)
{
   memset(&test_tuning, 0, sizeof(test_tuning));

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "ray query dynamic indexing");
   b.shader->info.workgroup_size[0] = 48;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.ray_queries = 1;

   nir_variable *rqs = nir_variable_create(
      b.shader, nir_var_shader_temp,
      glsl_array_type(glsl_uint64_t_type(), 48, 0), "rayQueries");
   rqs->data.ray_query = true;

   nir_def *lane = nir_channel(&b, nir_load_local_invocation_id(&b), 0);
   nir_def *in_addr = nir_iadd(&b, nir_imm_int64(&b, 0x20000),
                               nir_u2u64(&b, nir_imul_imm(&b, lane, 8)));
   nir_def *good_idx = nir_load_global(&b, 1, 32, in_addr);
   nir_def *proc_idx =
      nir_load_global(&b, 1, 32, nir_iadd_imm(&b, in_addr, 4));
   nir_def *tlas = nir_load_global(&b, 1, 64, nir_imm_int64(&b, 0x10000));

   /* 动态下标循环初始化全部 48 条查询 */
   nir_variable *i_var = nir_local_variable_create(b.impl, glsl_uint_type(), "i");
   nir_store_var(&b, i_var, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *iv = nir_load_var(&b, i_var);
      nir_push_if(&b, nir_uge_imm(&b, iv, 48));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_def *origin = nir_bcsel(&b, nir_ieq(&b, iv, good_idx),
                                  nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f),
                                  nir_imm_vec3(&b, 5.0f, 5.0f, 0.0f));
      nir_deref_instr *rq_i =
         nir_build_deref_array(&b, nir_build_deref_var(&b, rqs), iv);
      nir_rq_initialize(&b, &rq_i->def, tlas, nir_imm_int(&b, 0),
                        nir_imm_int(&b, 0xff), origin, nir_imm_float(&b, 0.1f),
                        nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f),
                        nir_imm_float(&b, 10.0f));
      nir_store_var(&b, i_var, nir_iadd_imm(&b, iv, 1), 0x1);
   }
   nir_pop_loop(&b, NULL);

   /* 按动态下标推进并写出命中标志 */
   nir_deref_instr *rq_p =
      nir_build_deref_array(&b, nir_build_deref_var(&b, rqs), proc_idx);
   nir_push_loop(&b);
   {
      nir_def *inc = nir_rq_proceed(&b, 1, &rq_p->def);
      nir_push_if(&b, nir_inot(&b, inc));
      nir_jump(&b, nir_jump_break);
      nir_pop_if(&b, NULL);

      nir_def *out_addr = nir_iadd(&b, nir_imm_int64(&b, 0x30000),
                                   nir_u2u64(&b, nir_imul_imm(&b, lane, 4)));
      nir_store_global(&b, nir_imm_int(&b, 1), out_addr);
   }
   nir_pop_loop(&b, NULL);

   CHECK(panvk_nir_lower_ray_queries(b.shader, 32 * 1024),
         "rq array tls: lowering made no progress");
   nir_validate_shader(b.shader, "rq array after lowering");

   pan_preprocess_nir(b.shader, TEST_GPU_ID);
   nir_validate_shader(b.shader, "rq array after pan_preprocess_nir");

   const uint32_t stack_bytes = panvk_tls_stack_bytes(b.shader->scratch_size);
   const uint64_t total_tls = panvk_tls_total_size(stack_bytes, 2048u, 19u);

   printf("rq array[48]: scratch=%u B, stack_bytes=%u B, total_tls=%" PRIu64
          " B (%.1f MiB)\n",
          b.shader->scratch_size, stack_bytes, total_tls,
          (double)total_tls / (1024.0 * 1024.0));

   /* 整块共享 TLS 必须远低于 4 GiB 地址窗口（目标每线程 <= 16 KiB，整块 <= 608 MiB） */
   CHECK(b.shader->scratch_size <= 16384u,
         "rq array[48]: scratch_size %u B > 16384 B (would exceed safe TLS)",
         b.shader->scratch_size);
   CHECK(total_tls <= 640ull * 1024u * 1024u,
         "rq array[48]: total_tls %" PRIu64 " B > 640 MiB", total_tls);

   ralloc_free(b.shader);
}

/* 复用同一阶段的 256 个命中组与空任意命中阶段的去重：
 *   - 256 个连续句柄指向同一个非空任意命中阶段时，只内联 1 份主体（内联 256 份会
 *     导致 closedFan2.1024 编译超时）；
 *   - 16 个命中组指向空任意命中阶段（recursiveTraces_tri 的 ahit0..14）时，遍历里
 *     不生成冗余的任意命中分支。 */
static nir_shader *
test_build_marker_any_hit(void)
{
   nir_builder b;
   struct test_stage st;

   test_stage_begin(MESA_SHADER_ANY_HIT, "rtp.any_hit.marker",
                    glsl_uint_type(), &b, &st);
   nir_store_global(&b, nir_imm_int(&b, 0x42424242),
                    nir_imm_int64(&b, 0x42420000));
   nir_ignore_ray_intersection(&b);
   return b.shader;
}

static nir_shader *
test_build_empty_any_hit(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_ANY_HIT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "rtp.any_hit.empty");
   return b.shader;
}

static unsigned
count_marker_stores(nir_shader *shader, uint64_t marker_addr)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;
            if (nir_src_is_const(intr->src[1]) &&
                nir_src_as_uint(intr->src[1]) == marker_addr)
               count++;
         }
      }
   }

   return count;
}

static void
test_duplicate_stage_and_empty_ahit_dispatch(void)
{
   memset(&test_tuning, 0, sizeof(test_tuning));

   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };

   /* 1. 256 个命中组共用同一份非空任意命中阶段：只应内联 1 份 */
   {
      struct panvk_rt_stage stages[3] = {
         { .stage = MESA_SHADER_RAYGEN, .nir = test_build_raygen() },
         { .stage = MESA_SHADER_MISS, .nir = test_build_miss() },
         { .stage = MESA_SHADER_ANY_HIT, .nir = test_build_marker_any_hit() },
      };
      struct panvk_rt_group groups[258];
      groups[0] = test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR);
      groups[1] = test_group(2, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR);
      for (uint32_t i = 0; i < 256; i++)
         groups[2 + i] = test_group(3 + i, VK_SHADER_UNUSED_KHR,
                                    VK_SHADER_UNUSED_KHR, 2);

      struct panvk_rt_pipeline pipeline = {
         .group_count = ARRAY_SIZE(groups),
         .groups = groups,
         .stage_count = ARRAY_SIZE(stages),
         .stages = stages,
      };
      uint32_t scratch = 0;
      nir_shader *shader = panvk_nir_rt_build_monolithic(
         &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
         &scratch);

      CHECK(shader != NULL, "dup ahit: build returned NULL");
      if (shader != NULL) {
         nir_validate_shader(shader, "dup ahit monolithic");
         const unsigned copies = count_marker_stores(shader, 0x42420000ull);
         printf("dup ahit (256 groups): inlined copies=%u\n", copies);
         CHECK(copies == 1,
               "dup ahit (256 groups): inlined %u copies, want 1", copies);
         ralloc_free(shader);
      }

      for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
         ralloc_free(stages[i].nir);
   }

   /* 2. 16 个命中组指向空任意命中阶段：遍历内不比"无任意命中"多出分支 */
   {
      nir_shader *rgen = test_build_raygen();
      nir_shader *miss = test_build_miss();
      nir_shader *empty_ahit = test_build_empty_any_hit();

      struct panvk_rt_stage base_stages[2] = {
         { .stage = MESA_SHADER_RAYGEN, .nir = rgen },
         { .stage = MESA_SHADER_MISS, .nir = miss },
      };
      struct panvk_rt_group base_groups[2] = {
         test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
         test_group(2, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      };
      struct panvk_rt_pipeline base_pipe = {
         .group_count = 2,
         .groups = base_groups,
         .stage_count = 2,
         .stages = base_stages,
      };
      uint32_t base_scratch = 0;
      nir_shader *base_shader = panvk_nir_rt_build_monolithic(
         &base_pipe, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
         &base_scratch);

      struct panvk_rt_stage empty_stages[3] = {
         { .stage = MESA_SHADER_RAYGEN, .nir = rgen },
         { .stage = MESA_SHADER_MISS, .nir = miss },
         { .stage = MESA_SHADER_ANY_HIT, .nir = empty_ahit },
      };
      struct panvk_rt_group empty_groups[18];
      empty_groups[0] =
         test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR);
      empty_groups[1] =
         test_group(2, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR);
      for (uint32_t i = 0; i < 16; i++)
         empty_groups[2 + i] = test_group(3 + i, VK_SHADER_UNUSED_KHR,
                                          VK_SHADER_UNUSED_KHR, 2);
      struct panvk_rt_pipeline empty_pipe = {
         .group_count = ARRAY_SIZE(empty_groups),
         .groups = empty_groups,
         .stage_count = 3,
         .stages = empty_stages,
      };
      uint32_t empty_scratch = 0;
      nir_shader *empty_shader = panvk_nir_rt_build_monolithic(
         &empty_pipe, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
         &empty_scratch);

      CHECK(base_shader != NULL && empty_shader != NULL,
            "empty ahit: build returned NULL");
      if (base_shader != NULL && empty_shader != NULL) {
         nir_validate_shader(empty_shader, "empty ahit monolithic");
         const unsigned base_ifs =
            count_cf_ifs_list(&nir_shader_get_entrypoint(base_shader)->body);
         const unsigned empty_ifs =
            count_cf_ifs_list(&nir_shader_get_entrypoint(empty_shader)->body);
         printf("empty ahit (16 groups): ifs=%u, baseline=%u\n", empty_ifs,
                base_ifs);
         CHECK(empty_ifs == base_ifs,
               "empty ahit (16 groups): %u ifs vs baseline %u", empty_ifs,
               base_ifs);
      }

      if (base_shader != NULL)
         ralloc_free(base_shader);
      if (empty_shader != NULL)
         ralloc_free(empty_shader);
      ralloc_free(rgen);
      ralloc_free(miss);
      ralloc_free(empty_ahit);
   }
}

/* ===== trace_ray 两段与命中对象的降低 ===== */

/* 两个上板管线判据用的公共 part：一个小管线（未命中与最近命中各一组），供两段
 * 的着色分派内联。 */
struct split_fixture {
   struct panvk_rt_stage stages[2];
   struct panvk_rt_group groups[2];
   struct panvk_rt_pipeline pipeline;
   struct panvk_rt_compile_options compile;
};

static void
split_fixture_init(struct split_fixture *f)
{
   f->stages[0] = (struct panvk_rt_stage){ .stage = MESA_SHADER_MISS,
                                           .nir = test_build_miss() };
   f->stages[1] = (struct panvk_rt_stage){
      .stage = MESA_SHADER_CLOSEST_HIT, .nir = test_build_closest_hit() };
   f->groups[0] = test_group(2, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR);
   f->groups[1] = test_group(3, VK_SHADER_UNUSED_KHR, 1, VK_SHADER_UNUSED_KHR);
   f->pipeline = (struct panvk_rt_pipeline){
      .group_count = 2,
      .groups = f->groups,
      .stage_count = 2,
      .stages = f->stages,
   };
   f->compile = (struct panvk_rt_compile_options){
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
}

static void
split_fixture_fini(struct split_fixture *f)
{
   for (unsigned i = 0; i < 2; i++)
      ralloc_free(f->stages[i].nir);
}

/* 一条 trace_ray 的测试着色器：光线生成阶段，状态变量、调用方载荷变量与一条
 * trace_ray。返回那条指令与状态。 */
static nir_intrinsic_instr *
test_build_split_raygen(struct panvk_nir_rt_state *state)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_RAYGEN, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "rtp.split");

   panvk_nir_rt_state_init(b.shader, state);

   nir_variable *caller_payload = nir_variable_create(
      b.shader, nir_var_shader_temp, glsl_vector_type(GLSL_TYPE_UINT, 4),
      "caller_payload");
   nir_store_var(&b, caller_payload,
                 nir_vec(&b,
                         (nir_def *[]){ nir_imm_int(&b, 1), nir_imm_int(&b, 2),
                                        nir_imm_int(&b, 3),
                                        nir_imm_int(&b, 4) },
                         4),
                 0xf);

   nir_intrinsic_instr *trace =
      nir_intrinsic_instr_create(b.shader, nir_intrinsic_trace_ray);

   trace->src[0] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
   trace->src[1] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
   trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[4] = nir_src_for_ssa(nir_imm_int(&b, 1));
   trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
   trace->src[10] = nir_src_for_ssa(&nir_build_deref_var(&b, caller_payload)->def);

   nir_builder_instr_insert(&b, &trace->instr);

   return trace;
}

/* 两份相同的着色器：一份按 trace_ray 的单体路径内联（两段依次调用），一份手工
 * 依次调用两段，逐句比较打印出来的 NIR。 */
static void
test_trace_ray_split(void)
{
   struct split_fixture f;
   split_fixture_init(&f);

   char *text[2] = { NULL, NULL };

   for (unsigned variant = 0; variant < 2; variant++) {
      struct panvk_nir_rt_state state;
      nir_intrinsic_instr *trace = test_build_split_raygen(&state);
      struct panvk_nir_rt_trace_opts trace_opts = {
         .pipeline = &f.pipeline,
         .compile = &f.compile,
         .state = &state,
         .flags = 0,
      };
      nir_builder b = nir_builder_at(nir_before_instr(&trace->instr));

      if (variant == 0) {
         panvk_nir_rt_trace_ray_inline(&b, &trace_opts, trace);
      } else {
         nir_def *sbt = trace->src[4].ssa;
         const struct panvk_rt_trace_ray_args args = {
            .accel = trace->src[0].ssa,
            .flags = trace->src[1].ssa,
            .cull_mask = trace->src[2].ssa,
            .sbt_offset = nir_iand_imm(&b, trace->src[3].ssa, 0xfu),
            .sbt_stride = nir_iand_imm(&b, trace->src[4].ssa, 0xfu),
            .miss_index = nir_iand_imm(&b, trace->src[5].ssa, 0xffffu),
            .origin = trace->src[6].ssa,
            .tmin = trace->src[7].ssa,
            .dir = trace->src[8].ssa,
            .tmax = trace->src[9].ssa,
            .payload = trace->src[10].ssa,
         };

         panvk_nir_rt_trace_ray_set_args(&b, &state, &args);
         panvk_nir_rt_trace_ray_traverse_args(&b, &trace_opts, args.accel,
                                              args.flags, args.cull_mask,
                                              args.origin, args.tmin, args.dir);
         panvk_nir_rt_trace_ray_shade(&b, &trace_opts, args.flags);
         nir_instr_remove(&trace->instr);

         (void)sbt;
      }

      nir_remove_dead_variables(b.shader,
                                nir_var_shader_call_data | nir_var_ray_hit_attrib,
                                NULL);
      nir_index_ssa_defs(nir_shader_get_entrypoint(b.shader));
      nir_validate_shader(b.shader, "trace_ray split variant");

      FILE *file = tmpfile();
      size_t size = 256u * 1024u;
      char *buffer = malloc(size);

      CHECK(file != NULL && buffer != NULL, "split: temporary file failed");
      if (file == NULL || buffer == NULL) {
         free(buffer);
         continue;
      }

      nir_print_shader(b.shader, file);
      rewind(file);
      size_t used = fread(buffer, 1, size - 1, file);
      buffer[used] = '\0';
      fclose(file);
      text[variant] = buffer;

      ralloc_free(b.shader);
   }

   CHECK(text[0] != NULL && text[1] != NULL, "split: no NIR text");
   if (text[0] != NULL && text[1] != NULL) {
      CHECK(strcmp(text[0], text[1]) == 0,
            "split: the inlined trace_ray and the two segments print "
            "different NIR");
      printf("split: %u character(s) of NIR, %s\n", (unsigned)strlen(text[0]),
             strcmp(text[0], text[1]) == 0 ? "identical"
                                           : "different");
   }

   free(text[0]);
   free(text[1]);
   split_fixture_fini(&f);
}

/* 手写一条命中对象内建：dest_comp 为 0 的读取方法由调用方给分量数与列号。 */
static nir_intrinsic_instr *
test_hit_object_intrinsic(nir_shader *shader, nir_intrinsic_op op,
                          unsigned num_components, unsigned column)
{
   const nir_intrinsic_info *info = &nir_intrinsic_infos[op];
   nir_intrinsic_instr *intr = nir_intrinsic_instr_create(shader, op);

   if (info->dest_components != 0) {
      nir_def_init(&intr->instr, &intr->def, info->dest_components, 32);
   } else if (num_components != 0) {
      nir_def_init(&intr->instr, &intr->def, num_components, 32);
   }

   if (info->num_indices > 0)
      nir_intrinsic_set_column(intr, column);

   return intr;
}

/* 一个阶段里放全部记录、读取与改下标的内建；那个命中对象变量在降低后换成结构体
 * 变量。核对全部内建都消失、着色器通过校验。 */
static void
test_hit_object_intrinsics(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_RAYGEN, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "rtp.hit_object");

   nir_variable *ho = nir_variable_create(b.shader, nir_var_shader_temp,
                                          glsl_uint64_t_type(), "ho");
   nir_variable *ho_attr = nir_variable_create(b.shader, nir_var_shader_temp,
                                               glsl_vec_type(2), "ho_attr");
   nir_deref_instr *obj = nir_build_deref_var(&b, ho);

   /* 记录：空、未命中。 */
   {
      nir_intrinsic_instr *empty =
         test_hit_object_intrinsic(b.shader,
                                   nir_intrinsic_hit_object_record_empty, 0, 0);
      empty->src[0] = nir_src_for_ssa(&obj->def);
      nir_builder_instr_insert(&b, &empty->instr);

      nir_intrinsic_instr *miss =
         test_hit_object_intrinsic(b.shader,
                                   nir_intrinsic_hit_object_record_miss, 0, 0);
      miss->src[0] = nir_src_for_ssa(&obj->def);
      miss->src[1] = nir_src_for_ssa(nir_imm_int(&b, 0));
      miss->src[2] = nir_src_for_ssa(nir_imm_int(&b, 1));
      miss->src[3] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
      miss->src[4] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
      miss->src[5] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
      miss->src[6] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
      nir_builder_instr_insert(&b, &miss->instr);
   }

   /* 一条 trace_ray 与 execute_shader 留到整条管线那一遍。 */
   {
      nir_intrinsic_instr *trace =
         test_hit_object_intrinsic(b.shader, nir_intrinsic_hit_object_trace_ray,
                                   0, 0);
      nir_variable *caller_payload = nir_variable_create(
         b.shader, nir_var_shader_temp, glsl_vector_type(GLSL_TYPE_UINT, 4),
         "caller_payload");

      nir_store_var(&b, caller_payload,
                    nir_vec(&b,
                            (nir_def *[]){ nir_imm_int(&b, 1),
                                           nir_imm_int(&b, 2),
                                           nir_imm_int(&b, 3),
                                           nir_imm_int(&b, 4) },
                            4),
                    0xf);

      trace->src[0] = nir_src_for_ssa(&obj->def);
      trace->src[1] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
      trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0));
      trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
      trace->src[4] = nir_src_for_ssa(nir_vec(
         &b,
         (nir_def *[]){ nir_imm_int(&b, 0), nir_imm_int(&b, 1) }, 2));
      trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
      trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
      trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
      trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
      trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
      trace->src[10] =
         nir_src_for_ssa(&nir_build_deref_var(&b, caller_payload)->def);
      nir_builder_instr_insert(&b, &trace->instr);

      nir_intrinsic_instr *execute = test_hit_object_intrinsic(
         b.shader, nir_intrinsic_hit_object_execute_shader, 0, 0);
      execute->src[0] = nir_src_for_ssa(&obj->def);
      execute->src[1] =
         nir_src_for_ssa(&nir_build_deref_var(&b, caller_payload)->def);
      nir_builder_instr_insert(&b, &execute->instr);
   }

   /* 改着色器表下标与重排提示。 */
   {
      nir_intrinsic_instr *set = test_hit_object_intrinsic(
         b.shader, nir_intrinsic_hit_object_set_shader_binding_table_record_index,
         0, 0);
      set->src[0] = nir_src_for_ssa(&obj->def);
      set->src[1] = nir_src_for_ssa(nir_imm_int(&b, 1));
      nir_builder_instr_insert(&b, &set->instr);

      nir_intrinsic_instr *reorder = test_hit_object_intrinsic(
         b.shader, nir_intrinsic_hit_object_reorder, 0, 0);
      nir_builder_instr_insert(&b, &reorder->instr);
   }

   /* 全部读取方法。标量、向量与矩阵列各一条。 */
   static const struct {
      nir_intrinsic_op op;
      unsigned components, column;
   } getters[] = {
      { nir_intrinsic_hit_object_is_empty, 1, 0 },
      { nir_intrinsic_hit_object_is_hit, 1, 0 },
      { nir_intrinsic_hit_object_is_miss, 1, 0 },
      { nir_intrinsic_hit_object_get_ray_tmin, 1, 0 },
      { nir_intrinsic_hit_object_get_ray_tmax, 1, 0 },
      { nir_intrinsic_hit_object_get_current_time, 1, 0 },
      { nir_intrinsic_hit_object_get_ray_flags, 1, 0 },
      { nir_intrinsic_hit_object_get_object_ray_origin, 3, 0 },
      { nir_intrinsic_hit_object_get_object_ray_direction, 3, 0 },
      { nir_intrinsic_hit_object_get_world_ray_origin, 3, 0 },
      { nir_intrinsic_hit_object_get_world_ray_direction, 3, 0 },
      { nir_intrinsic_hit_object_get_object_to_world, 3, 0 },
      { nir_intrinsic_hit_object_get_world_to_object, 3, 0 },
      { nir_intrinsic_hit_object_get_intersection_triangle_vertex_positions, 3,
        0 },
      { nir_intrinsic_hit_object_get_instance_custom_index, 1, 0 },
      { nir_intrinsic_hit_object_get_instance_id, 1, 0 },
      { nir_intrinsic_hit_object_get_geometry_index, 1, 0 },
      { nir_intrinsic_hit_object_get_primitive_index, 1, 0 },
      { nir_intrinsic_hit_object_get_hit_kind, 1, 0 },
      { nir_intrinsic_hit_object_get_shader_binding_table_record_index, 1, 0 },
      { nir_intrinsic_hit_object_get_shader_record_buffer_handle, 2, 0 },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(getters); i++) {
      nir_intrinsic_instr *intr = test_hit_object_intrinsic(
         b.shader, getters[i].op, getters[i].components, getters[i].column);

      intr->src[0] = nir_src_for_ssa(&obj->def);
      nir_builder_instr_insert(&b, &intr->instr);
   }

   /* 读取属性：写到 ho_attr 变量。 */
   {
      nir_intrinsic_instr *attr = test_hit_object_intrinsic(
         b.shader, nir_intrinsic_hit_object_get_attributes, 0, 0);
      attr->src[0] = nir_src_for_ssa(&obj->def);
      attr->src[1] = nir_src_for_ssa(&nir_build_deref_var(&b, ho_attr)->def);
      nir_builder_instr_insert(&b, &attr->instr);
   }

   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };

   const unsigned before = count_intrinsics_with_prefix(b.shader, "hit_object_");

   CHECK(panvk_nir_lower_hit_objects(b.shader, &opts),
         "hit object: lowering made no progress");
   nir_validate_shader(b.shader, "hit object stage after lowering");

   CHECK(count_intrinsics_with_prefix(b.shader, "hit_object_") ==
            count_intrinsics(b.shader, nir_intrinsic_hit_object_trace_ray) +
               count_intrinsics(b.shader,
                                nir_intrinsic_hit_object_execute_shader),
         "hit object: %u intrinsic(s) left, want only trace_ray and "
         "execute_shader",
         count_intrinsics_with_prefix(b.shader, "hit_object_"));
   CHECK(count_intrinsics(b.shader, nir_intrinsic_hit_object_reorder) == 0,
         "hit object: reorder left");

   printf("hit object: %u intrinsic(s) lowered, %u left to the monolithic "
          "pass\n",
          before - count_intrinsics_with_prefix(b.shader, "hit_object_"),
          count_intrinsics_with_prefix(b.shader, "hit_object_"));

   ralloc_free(b.shader);
}

/* 整条管线那一遍：trace_ray 与 execute_shader 在单体路径的内联之后降低，
 * 生成后不留命中对象内建并通过校验。 */
static void
test_hit_object_monolithic(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_RAYGEN, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "rtp.hit_object.calls");

   nir_variable *ho = nir_variable_create(b.shader, nir_var_shader_temp,
                                          glsl_uint64_t_type(), "ho");
   nir_deref_instr *obj = nir_build_deref_var(&b, ho);
   nir_variable *caller_payload = nir_variable_create(
      b.shader, nir_var_shader_temp, glsl_vector_type(GLSL_TYPE_UINT, 4),
      "caller_payload");

   nir_store_var(&b, caller_payload,
                 nir_vec(&b,
                         (nir_def *[]){ nir_imm_int(&b, 1), nir_imm_int(&b, 2),
                                        nir_imm_int(&b, 3),
                                        nir_imm_int(&b, 4) },
                         4),
                 0xf);

   {
      nir_intrinsic_instr *trace = test_hit_object_intrinsic(
         b.shader, nir_intrinsic_hit_object_trace_ray, 0, 0);
      nir_def *sbt = nir_vec(
         &b, (nir_def *[]){ nir_imm_int(&b, 0), nir_imm_int(&b, 1) }, 2);

      trace->src[0] = nir_src_for_ssa(&obj->def);
      trace->src[1] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
      trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0));
      trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
      trace->src[4] = nir_src_for_ssa(sbt);
      trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
      trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
      trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
      trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
      trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
      trace->src[10] =
         nir_src_for_ssa(&nir_build_deref_var(&b, caller_payload)->def);
      nir_builder_instr_insert(&b, &trace->instr);
   }

   {
      nir_intrinsic_instr *execute = test_hit_object_intrinsic(
         b.shader, nir_intrinsic_hit_object_execute_shader, 0, 0);

      execute->src[0] = nir_src_for_ssa(&obj->def);
      execute->src[1] =
         nir_src_for_ssa(&nir_build_deref_var(&b, caller_payload)->def);
      nir_builder_instr_insert(&b, &execute->instr);
   }

   /* 与驱动的次序相同：阶段预处理之前先降命中对象变量与读写方法，整条管线
    * 内联之后再降 trace_ray 与 execute_shader。 */
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };

   CHECK(panvk_nir_lower_hit_objects(b.shader, &opts),
         "hit object calls: stage lowering made no progress");
   nir_validate_shader(b.shader, "hit object calls stage after lowering");

   struct split_fixture f;
   split_fixture_init(&f);

   /* 把光线生成阶段的 NIR 作为管线的一个阶段交给单体生成函数。 */
   nir_shader *raygen = b.shader;
   struct panvk_rt_stage stages[3] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = raygen },
      f.stages[0],
      f.stages[1],
   };
   struct panvk_rt_group groups[3] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      test_group(2, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      test_group(3, VK_SHADER_UNUSED_KHR, 2, VK_SHADER_UNUSED_KHR),
   };
   struct panvk_rt_pipeline pipeline = {
      .group_count = 3,
      .groups = groups,
      .stage_count = 3,
      .stages = stages,
   };
   uint32_t scratch_size = 0;
   nir_shader *shader = panvk_nir_rt_build_monolithic(
      &pipeline, &f.compile, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      &scratch_size);

   CHECK(shader != NULL, "hit object calls: build returned NULL");

   if (shader != NULL) {
      nir_validate_shader(shader, "hit object calls monolithic");
      CHECK(count_intrinsics_with_prefix(shader, "hit_object_") == 0,
            "hit object calls: %u intrinsic(s) left after generation",
            count_intrinsics_with_prefix(shader, "hit_object_"));
      printf("hit object calls: scratch=%u byte(s), hit object intrinsics left="
             "%u\n",
             scratch_size, count_intrinsics_with_prefix(shader, "hit_object_"));
      ralloc_free(shader);
   }

   split_fixture_fini(&f);
}

/* ===== 递归管线标志的逐形状判定 ===== */

static nir_shader *test_build_marker_stage(mesa_shader_stage stage,
                                           const char *name,
                                           uint64_t marker_addr,
                                           bool ignore_intersection);

/* panvk_rt_pipeline_is_recursive 的判据只看最近命中与未命中阶段里有没有 trace_ray：
 * 光线生成、任意命中与相交里的 trace_ray 都不改变这个标志（它们不跨层，深递归拆片
 * 与跨提交续跑不适用）。这里逐个形状直接核对返回值，删除函数体（恒假或恒真）两种
 * 变异都会打红。 */
static void
test_recursive_flag_shapes(void)
{
   struct {
      const char *name;
      mesa_shader_stage stage;
      bool trace_ray;
      bool want;
   } cases[] = {
      { "raygen", MESA_SHADER_RAYGEN, true, false },
      { "any-hit", MESA_SHADER_ANY_HIT, true, false },
      { "intersection", MESA_SHADER_INTERSECTION, true, false },
      { "closest-hit", MESA_SHADER_CLOSEST_HIT, true, true },
      { "miss", MESA_SHADER_MISS, true, true },
      { "closest-hit quiet", MESA_SHADER_CLOSEST_HIT, false, false },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_shader *nir =
         cases[i].trace_ray
            ? test_build_trace_ray_stage(cases[i].stage, cases[i].name)
            : test_build_marker_stage(cases[i].stage, cases[i].name,
                                      0x5a5a0000ull, false);
      struct panvk_rt_stage stages[1] = {
         { .stage = cases[i].stage, .nir = nir },
      };
      struct panvk_rt_pipeline pipeline = {
         .group_count = 0,
         .groups = NULL,
         .stage_count = 1,
         .stages = stages,
      };

      CHECK(panvk_rt_pipeline_is_recursive(&pipeline) == cases[i].want,
            "recursive flag (%s): %d, want %d", cases[i].name,
            panvk_rt_pipeline_is_recursive(&pipeline), cases[i].want);

      ralloc_free(nir);
   }

   /* 空阶段表也不是递归管线 */
   struct panvk_rt_pipeline empty = {
      .stage_count = 0,
      .stages = NULL,
      .group_count = 0,
      .groups = NULL,
   };

   CHECK(!panvk_rt_pipeline_is_recursive(&empty),
         "recursive flag (empty pipeline): reported recursive");
}

/* 是否存在"句柄 - lo <= span"的区间比较：uge(span, handle - lo)。连续句柄的合并是
 * panvk_rt_cmp_u32 排序之后的结果。判据用的是升序进表的三项（见下面的
 * test_dispatch_keys_and_handle_range）：比较器恒 0 时 msvcrt 的 qsort 对三项输入
 * 实测排成 8、9、7，先合并出"句柄 - 8 <= 1"，真正的"句柄 - 7 <= 2"因此消失——不能
 * 用两项 8、7 进表，那种输入在比较器恒 0 时恰好被排成 7、8，与排序完备同形。 */
static bool
alu_has_range_test(nir_shader *shader, int64_t span, int64_t lo)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op != nir_op_uge)
               continue;

            nir_def *other = NULL;

            for (unsigned s = 0; s < 2; s++) {
               if (nir_src_is_const(alu->src[s].src) &&
                   nir_src_as_int(alu->src[s].src) == span)
                  other = alu->src[!s].src.ssa;
            }

            if (other == NULL || nir_def_instr(other)->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *diff = nir_instr_as_alu(nir_def_instr(other));

            if (diff->op != nir_op_iadd)
               continue;

            for (unsigned s = 0; s < 2; s++) {
               if (nir_src_is_const(diff->src[s].src) &&
                   nir_src_as_int(diff->src[s].src) == -lo)
                  return true;
            }
         }
      }
   }

   return false;
}

/* ===== 组去重键与连续句柄区间 ===== */

static nir_shader *test_build_marker_stage(mesa_shader_stage stage,
                                           const char *name,
                                           uint64_t marker_addr,
                                           bool ignore_intersection);

/* 每个阶段的体内写一个固定地址与固定值的存储：内联几份就能数出几份。相交阶段没有
 * 报告点也合法——报告点由遍历回调按组补，内联主体照旧。 */
static nir_shader *
test_build_marker_stage(mesa_shader_stage stage, const char *name,
                        uint64_t marker_addr, bool ignore_intersection)
{
   nir_builder b;
   struct test_stage st;

   test_stage_begin(stage, name, glsl_vector_type(GLSL_TYPE_UINT, 4), &b, &st);
   nir_store_global(&b, nir_imm_int(&b, 0x6b6b6b6b),
                    nir_imm_int64(&b, marker_addr));

   if (ignore_intersection)
      nir_ignore_ray_intersection(&b);

   return b.shader;
}

/* 去重键与连续句柄区间的可观察结果：
 *   - 一般组：两个组共用同一份未命中 NIR，只内联 1 份（panvk_rt_key_general）；
 *   - 最近命中：每组各 1 份（panvk_rt_key_closest_hit），且同一阶段的三个组句柄按
 *     7、8、9 的次序进表，排序后合并成"句柄 - 7 <= 2"的区间比较（panvk_rt_cmp_u32）；
 *     同时断言没有出现部分合并的"句柄 - 8 <= 1"——比较器恒 0 时 qsort 对这项输入
 *     实测排成 8、9、7，会先合成 8 与 9，两条断言都打红；
 *   - 相交：两个程序化组共用同一份相交 NIR、任意命中不同，必须分成两类各内联 1 份；
 *     只按相交 NIR 归并（忽略任意命中这一半的键）会合成 1 份、并丢掉一组的分支。 */
static void
test_dispatch_keys_and_handle_range(void)
{
   const uint64_t miss_addr = 0x5a5a1000ull;
   const uint64_t chit_a_addr = 0x5a5a2000ull;
   const uint64_t chit_b_addr = 0x5a5a3000ull;
   const uint64_t ahit_a_addr = 0x5a5a4000ull;
   const uint64_t ahit_b_addr = 0x5a5a5000ull;
   const uint64_t isec_addr = 0x5a5a6000ull;

   struct panvk_rt_stage stages[7] = {
      { .stage = MESA_SHADER_RAYGEN, .nir = test_build_raygen() },
      { .stage = MESA_SHADER_MISS,
        .nir = test_build_marker_stage(MESA_SHADER_MISS, "rtp.miss.marker",
                                       miss_addr, false) },
      { .stage = MESA_SHADER_CLOSEST_HIT,
        .nir = test_build_marker_stage(MESA_SHADER_CLOSEST_HIT,
                                       "rtp.chit.a", chit_a_addr, false) },
      { .stage = MESA_SHADER_CLOSEST_HIT,
        .nir = test_build_marker_stage(MESA_SHADER_CLOSEST_HIT,
                                       "rtp.chit.b", chit_b_addr, false) },
      { .stage = MESA_SHADER_ANY_HIT,
        .nir = test_build_marker_stage(MESA_SHADER_ANY_HIT, "rtp.ahit.a",
                                       ahit_a_addr, true) },
      { .stage = MESA_SHADER_ANY_HIT,
        .nir = test_build_marker_stage(MESA_SHADER_ANY_HIT, "rtp.ahit.b",
                                       ahit_b_addr, true) },
      { .stage = MESA_SHADER_INTERSECTION,
        .nir = test_build_marker_stage(MESA_SHADER_INTERSECTION, "rtp.isec",
                                       isec_addr, false) },
   };
   struct panvk_rt_group groups[8] = {
      /* 一般组：同一份未命中 NIR 两个组，只应内联一份 */
      test_group(1, 0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      test_group(2, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      test_group(3, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR),
      /* 最近命中 A：句柄 7、8、9 依次进表，排序后应是连续区间 */
      test_group(7, VK_SHADER_UNUSED_KHR, 2, VK_SHADER_UNUSED_KHR),
      test_group(8, VK_SHADER_UNUSED_KHR, 2, VK_SHADER_UNUSED_KHR),
      test_group(9, VK_SHADER_UNUSED_KHR, 2, VK_SHADER_UNUSED_KHR),
      /* 两个程序化组：相交 NIR 相同、任意命中不同 */
      test_group(10, VK_SHADER_UNUSED_KHR, 3, 4),
      test_group(11, VK_SHADER_UNUSED_KHR, 3, 5),
   };

   groups[6].intersection = 6;
   groups[7].intersection = 6;

   struct panvk_rt_pipeline pipeline = {
      .group_count = ARRAY_SIZE(groups),
      .groups = groups,
      .stage_count = ARRAY_SIZE(stages),
      .stages = stages,
   };
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   uint32_t scratch_size = 0;
   nir_shader *shader = panvk_nir_rt_build_monolithic(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      &scratch_size);

   CHECK(shader != NULL, "dispatch keys: build returned NULL");

   if (shader != NULL) {
      nir_validate_shader(shader, "dispatch keys monolithic");

      const unsigned miss_copies = count_marker_stores(shader, miss_addr);
      const unsigned chit_a_copies = count_marker_stores(shader, chit_a_addr);
      const unsigned chit_b_copies = count_marker_stores(shader, chit_b_addr);
      const unsigned isec_copies = count_marker_stores(shader, isec_addr);
      const unsigned ahit_a_copies = count_marker_stores(shader, ahit_a_addr);
      const unsigned ahit_b_copies = count_marker_stores(shader, ahit_b_addr);
      /* 两个阶段各一组连续句柄：7/8/9 与 10/11 各应合成一条区间比较 */
      const bool range_a = alu_has_range_test(shader, 2, 7);
      const bool partial_a = alu_has_range_test(shader, 1, 8);
      const bool range_b = alu_has_range_test(shader, 1, 10);

      printf("dispatch keys: miss=%u chit_a=%u chit_b=%u isec=%u ahit_a=%u "
             "ahit_b=%u range_7_9=%d partial_8_9=%d range_10_11=%d\n",
             miss_copies, chit_a_copies, chit_b_copies, isec_copies,
             ahit_a_copies, ahit_b_copies, range_a, partial_a, range_b);

      CHECK(miss_copies == 1,
            "dispatch keys: miss body inlined %u time(s), want 1 "
            "(panvk_rt_key_general must group the shared miss stage)",
            miss_copies);
      CHECK(chit_a_copies == 1,
            "dispatch keys: closest-hit A inlined %u time(s), want 1 "
            "(panvk_rt_key_closest_hit must group the shared stage)",
            chit_a_copies);
      CHECK(chit_b_copies == 1,
            "dispatch keys: closest-hit B inlined %u time(s), want 1",
            chit_b_copies);
      CHECK(range_a,
            "dispatch keys: no \"handle - 7 <= 2\" range test; handles 7, 8 and "
            "9 were not sorted into one contiguous range (panvk_rt_cmp_u32)");
      CHECK(!partial_a,
            "dispatch keys: the dispatch has a partial \"handle - 8 <= 1\" range; "
            "the three handles were not sorted into one contiguous range "
            "(panvk_rt_cmp_u32)");
      CHECK(range_b,
            "dispatch keys: no \"handle - 10 <= 1\" range test for handles "
            "10 and 11");
      CHECK(isec_copies == 2,
            "dispatch keys: intersection body inlined %u time(s), want 2 "
            "(groups sharing the intersection NIR but not the any-hit NIR "
            "must not merge)",
            isec_copies);
      CHECK(ahit_a_copies == 1 && ahit_b_copies == 1,
            "dispatch keys: any-hit copies %u and %u, want 1 and 1",
            ahit_a_copies, ahit_b_copies);

      ralloc_free(shader);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   test_path_selection();
   test_traversal_trace_ray();
   test_payload_cast_deref_pipeline();
   test_single_src_phi_pipeline();
   test_monolithic_pipeline();
   test_pipeline_shared_stack();
   test_pipeline_private_stack();
   test_private_stack_tls_cost();
   test_ray_query_shared_stack();
   test_ray_query_array_tls_budget();
   test_duplicate_stage_and_empty_ahit_dispatch();
   test_launch_id_matches_c();
   test_linear_index_base_workgroup_id();
   test_pipeline_swizzle();
   test_trace_ray_split();
   test_hit_object_intrinsics();
   test_hit_object_monolithic();
   test_recursive_flag_shapes();
   test_dispatch_keys_and_handle_range();

   glsl_type_singleton_decref();

   if (failures) {
      printf("panvk_nir_rt_pipeline_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_nir_rt_pipeline_test: PASS (0 checks failed)\n");
   return 0;
}
