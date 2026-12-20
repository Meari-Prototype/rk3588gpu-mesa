/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 循环调度路径的切分与调用降低（panvk_nir_rt_calls.c 的 panvk_nir_rt_calls_split
 * 与 panvk_nir_rt_calls_segment_for_handle）的主机单测。
 *
 * 阶段按建管线之后、切分之前的样子手写：
 *   - 光线生成：发一条光线，调用后写存储缓冲；
 *   - 最近命中：发一条光线，调用后读载荷写存储缓冲；
 *   - 未命中：不发光线，写启动尺寸；
 *   - 可调用：调一次 execute_callable，调用后读载荷写存储缓冲。
 * 载荷的访问是"固定名的 32 位基址变量 + 偏移"的 cast 解引用，基址在入口读一次；
 * 调用之后仍要用这个值，切分因此有跨调用点的值要存进栈（帧大小不为 0）。
 *
 * 判：
 *   - 段号表：段号从 2 起按阶段在管线里的次序连续分配，四类阶段在"光线生成 1 次
 *     调用、最近命中 1 次、未命中 0 次、可调用 0 次"时的段号逐个核对（2、3、4、5、
 *     6、7）；组句柄表逐项核对；句柄与目标阶段种类的每个取值与表外值都查一遍；
 *   - 最近命中：恢复段数为 1；开头段里恰有一次存返回项，值等于恢复段的段号；开头
 *     段里 rt.next 先置返回标记、再置遍历段；恢复段开头弹掉一个帧大小；两段都通过
 *     nir_validate_shader；没有残留的 trace_ray、execute_callable、rt_trace_ray、
 *     rt_resume 与 halt；
 *   - 可调用：同样的判据，另核对 rt.next 的选择链里含本阶段开头段的段号；
 *   - 载荷基址：被调段写进 rt_payload_base 的是调用点的载荷操作数减去帧与返回项
 *     （即阶段栈大小，trace_ray 与 execute_callable 各一例用立即数核对，另用真实
 *     形状的 cast 解引用核对"操作数减阶段栈大小"的形状）；
 *   - 命中对象：最近命中里先用 hit_object_trace_ray 再发一条光线、随后
 *     hit_object_execute_shader 执行。开头段压栈并把 rt.dispatch 置 0（遍历不配色）、
 *     rt.next 置遍历段；恢复段弹帧之后按"栈指针 + 对象帧内偏移"把遍历结果写进对象
 *     （逐字段核对偏移落在对象的帧内范围里）；执行那一段按种类选最近命中或未命中的
 *     开头段、把命中属性区指到被调一层的帧底；两段都通过 nir_validate_shader，
 *     没有残留的命中对象内建；
 *   - 零组：光线生成组的句柄为 0 时入口把 rt.next 置 0，循环第一趟退出；
 *   - 调度循环：四阶段七段生成整份着色器，核对校验、无残留光追指令、无位域与
 *     *_amd、不在别的循环里的循环恰好 1 个、每个段号各一条分派比较、返回项读取次数、
 *     两张分派表的分区（第一相只有光线生成与可调用的开头段，最近命中与未命中的开头段
 *     以及所有恢复段在同趟续跑相）、五个固定名各只剩一个变量，分派区先置 0 且这个 0
 *     进到分派链的合并，暂存区声明的大小大于栈容量，以及给暂存区地址作平移量的 phi
 *     （栈指针与两个基址）进循环时都是 0；
 *   - 同趟续跑相：所有恢复段都在被调者返回的同一趟里接着跑，不看调用点之后还有没有
 *     代码（调用之后有代码/没有代码两种夹具对照）。弹帧仍在段里、栈容量与阶段栈大小
 *     不变、段号与返回项读取次数不变；两表分区与升序由 check_dispatch_tables 判；
 *   - 多阶段：1 个光线生成 + 4 个最近命中 + 4 个未命中 + 1 个可调用（16 段）时两张表
 *     仍是 2 + 14 段、各自严格递增、合起来不漏不重，同趟续跑相是二分树而不是长链。
 *
 * 只编 PAN_ARCH=10 一份，只在 x64 host 运行。不建设备。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#include "panfrost/compiler/pan_compiler.h"
#include "util/macros.h"

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 测试无关），在包含处关掉。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "panvk_nir_rt_calls.h"
#include "panvk_rt_launch.h"
#include "panvk_rt_tuning.h"

/* 本测试把 panvk_nir_rt_pipeline.c 编进来，该文件的
 * panvk_rt_build_traversal 读旋钮 panvk_rt_tuning_get。主机单测不读环境变量，取值
 * 固定为缺省：build=auto,auto、光追管线 private、光线查询 auto、swizzle=0、
 * box16=0，与起点的行为一致（见 panvk_rt_tuning.h 的缺省值）。 */
static const struct panvk_rt_tuning test_default_tuning;

const struct panvk_rt_tuning *
panvk_rt_tuning_get(void)
{
   return &test_default_tuning;
}

/* 单测用的两处偏移：取值任意，只核对生成函数原样用它们 */
#define TEST_SYSVAL_BASE  256u
#define TEST_TABLE_OFFSET 84u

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

/* 三个 32 位基址/载荷字段，供定向用例断言切分后的降法使用 */
struct test_stage {
   nir_shader *nir;

   /* 入口处读到的载荷基址（与建管线时的 prologue 相同） */
   nir_def *payload_base;

   /* 入口处读到、但没有被访问用的命中属性基址（切分时应当换成常数 0） */
   nir_def *hit_attrib_base;
};

/* 阶段的公共开头：一个载荷变量（nir_var_shader_call_data）与两个固定名的 32 位
 * 基址变量，载荷的基址在入口读一次。 */
static void
test_stage_begin(mesa_shader_stage stage, const char *name, nir_builder *b,
                 struct test_stage *out)
{
   *b = nir_builder_init_simple_shader(
      stage, pan_get_nir_shader_compiler_options(PAN_ARCH), "%s", name);

   nir_variable_create(b->shader, nir_var_shader_call_data,
                       glsl_vector_type(GLSL_TYPE_UINT, 4), "payload");

   nir_builder prologue =
      nir_builder_at(nir_before_impl(nir_shader_get_entrypoint(b->shader)));

   nir_variable *payload_base = nir_variable_create(
      b->shader, nir_var_shader_temp, glsl_int_type(),
      PANVK_RT_PAYLOAD_BASE_VAR);
   nir_variable *hit_attrib_base = nir_variable_create(
      b->shader, nir_var_shader_temp, glsl_int_type(),
      PANVK_RT_HIT_ATTRIB_BASE_VAR);

   /* 命中属性的基址本测试不用，读一次只为与建管线之后的阶段同形 */
   out->hit_attrib_base = nir_load_var(&prologue, hit_attrib_base);

   out->nir = b->shader;
   out->payload_base = nir_load_var(&prologue, payload_base);
}

/* 载荷的 cast 解引用，与建管线时的降法相同：一个 32 位基址值加固定类型。 */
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
 * tmax 与载荷。载荷是调用方给的 32 位偏移值。 */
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
   trace->src[6] = nir_src_for_ssa(nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(b, 1.0f));
   trace->src[10] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(b, &trace->instr);
}

/* 一条 execute_callable：着色器表的下标与载荷的 32 位偏移。 */
static void
test_emit_execute_callable(nir_builder *b, nir_def *sbt_index, nir_def *payload)
{
   nir_intrinsic_instr *call =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_execute_callable);

   call->src[0] = nir_src_for_ssa(sbt_index);
   call->src[1] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(b, &call->instr);
}

/* 调用之后仍要用载荷基址的那一段：读载荷、写存储缓冲。基址是入口读的那个值，
 * 跨过调用点，切分时存进栈。 */
static void
test_store_payload_after_call(nir_builder *b, const struct test_stage *s)
{
   const struct glsl_type *payload_type =
      glsl_vector_type(GLSL_TYPE_UINT, 4);
   nir_variable *out =
      test_ssbo_create(b->shader, "rtc.payload", payload_type, 0);
   nir_def *payload =
      nir_load_deref(b, test_cast_deref(b, s->payload_base, payload_type));

   nir_store_deref(b, nir_build_deref_var(b, out), payload, 0xf);
}

/* 载荷作 trace_ray 的操作数：调用之后的载荷块由被调者写 */
static nir_def *
test_payload_operand(nir_builder *b, const struct test_stage *s)
{
   return &test_cast_deref(b, s->payload_base,
                           glsl_vector_type(GLSL_TYPE_UINT, 4))
               ->def;
}

static nir_shader *
test_build_raygen(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_RAYGEN, "rtc.raygen", &b, &s);
   test_emit_trace_ray(&b, test_payload_operand(&b, &s));
   test_store_payload_after_call(&b, &s);

   return s.nir;
}

static nir_shader *
test_build_closest_hit(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit", &b, &s);

   /* 记录指针在发光线之前读（建管线时由 load_shader_record_ptr 降到读状态变量）：
    * 循环调度路径里它应当读到遍历段按命中组写下的那一个。 */
   nir_variable *out = test_ssbo_create(b.shader, "rtc.record_ptr",
                                        glsl_uint_type(), 1);

   nir_store_deref(&b, nir_build_deref_var(&b, out),
                   nir_u2u32(&b, nir_load_shader_record_ptr(&b)), 0x1);

   test_emit_trace_ray(&b, test_payload_operand(&b, &s));
   test_store_payload_after_call(&b, &s);

   return s.nir;
}

/* 调用之后没有代码的最近命中：trace_ray 之后到着色器结束没有别的指令。切分给这一段的
 * 恢复段因此只剩 rt_resume 与随后的终止（"只弹帧"的形状）。改动之前只有这种形状的
 * 恢复段进抽干相，改动之后它与其余恢复段一样进同趟续跑相（见 test_same_trip_resume）。 */
static nir_shader *
test_build_closest_hit_short(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit.short", &b, &s);
   test_emit_trace_ray(&b, test_payload_operand(&b, &s));

   return s.nir;
}

/* 段末结束指令的两路：if 的两个分支各一条，两条都能执行。任意命中里合法；最近
 * 命中里写它们只为覆盖段内联时的 panvk_rt_calls_lower_end_instr（规范上最近命中
 * 不调用这两条，测试不解释执行这个阶段，只核对降法留下的可观察结果）。 */
static void
test_emit_end_instr_branches(nir_builder *b, nir_def *cond)
{
   nir_push_if(b, cond);
   {
      nir_terminate_ray(b);
   }
   nir_push_else(b, NULL);
   {
      nir_ignore_ray_intersection(b);
   }
   nir_pop_if(b, NULL);
}

static nir_shader *
test_build_end_instr_closest_hit(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.chit.end", &b, &s);
   test_emit_end_instr_branches(&b, nir_ilt_imm(&b, s.payload_base, 1));

   return s.nir;
}

static nir_shader *
test_build_end_instr_any_hit(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_ANY_HIT, "rtc.ahit.end", &b, &s);
   test_emit_end_instr_branches(&b, nir_ilt_imm(&b, s.payload_base, 1));

   return s.nir;
}

static nir_shader *
test_build_miss(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_MISS, "rtc.miss", &b, &s);

   nir_variable *out =
      test_ssbo_create(b.shader, "rtc.launch_size",
                       glsl_vector_type(GLSL_TYPE_UINT, 3), 0);

   nir_store_deref(&b, nir_build_deref_var(&b, out),
                   nir_load_ray_launch_size(&b), 0x7);

   return s.nir;
}

static nir_shader *
test_build_callable(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CALLABLE, "rtc.callable", &b, &s);
   test_emit_execute_callable(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 0));
   test_store_payload_after_call(&b, &s);

   return s.nir;
}

/* 不发调用的可调用阶段：段号表一例要用它（可调用 0 次调用，仍占一个开头段） */
static nir_shader *
test_build_callable_no_call(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CALLABLE, "rtc.callable.no_call", &b, &s);
   test_store_payload_after_call(&b, &s);

   return s.nir;
}

/* 最近命中里的命中对象：先用 hit_object_trace_ray 再发一条光线，随后用
 * hit_object_execute_shader 执行。命中对象变量是建管线时降低留下的功能局部变量
 * （结构体类型，panvk_nir_rt_hit_object_type），两条调用的第一源是它的解引用。
 *
 * 两条调用交的载荷操作数各自建了一份（同一条光线的两个 cast 解引用是不同的 def），
 * 融合因此不成立（见 panvk_nir_rt_calls.c 的融合条件），对象留在帧里——这一例与
 * ..._fused 一例正好是融合的边界。 */
static nir_shader *
test_build_closest_hit_hit_object(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit.ho", &b, &s);

   nir_variable *object = nir_local_variable_create(
      b.impl, panvk_nir_rt_hit_object_type(), "rtc.ho");

   nir_intrinsic_instr *trace = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_trace_ray);

   trace->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   trace->src[1] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
   trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
   trace->src[4] = nir_src_for_ssa(
      nir_vec2(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 1)));
   trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
   trace->src[10] = nir_src_for_ssa(test_payload_operand(&b, &s));

   nir_builder_instr_insert(&b, &trace->instr);

   nir_intrinsic_instr *execute = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_execute_shader);

   execute->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   execute->src[1] = nir_src_for_ssa(test_payload_operand(&b, &s));

   nir_builder_instr_insert(&b, &execute->instr);

   return s.nir;
}

/* 融合的命中对象：同一条 trace 与紧随其后的 execute，两条调用交同一个载荷操作数、
 * 对象除它们之外没有读写。两条调用在切分之前合成一条普通 trace_ray，对象不再跨调用
 * 点存活（见 panvk_nir_rt_calls.c 的 panvk_rt_calls_fuse_hit_object_calls）。 */
static nir_shader *
test_build_closest_hit_hit_object_fused(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit.ho_fused", &b, &s);

   nir_variable *object = nir_local_variable_create(
      b.impl, panvk_nir_rt_hit_object_type(), "rtc.ho_fused");

   nir_def *payload = test_payload_operand(&b, &s);

   nir_intrinsic_instr *trace = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_trace_ray);

   trace->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   trace->src[1] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
   trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
   trace->src[4] = nir_src_for_ssa(
      nir_vec2(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 1)));
   trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
   trace->src[10] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(&b, &trace->instr);

   nir_intrinsic_instr *execute = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_execute_shader);

   execute->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   execute->src[1] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(&b, &execute->instr);

   return s.nir;
}

/* 中间读了对象的命中对象：同一条 trace 与 execute，载荷也同一个，但两条之间读了
 * is_empty（结果写进存储缓冲，留得下来）。对象因此不能融合，必须留在帧里。 */
static nir_shader *
test_build_closest_hit_hit_object_read_between(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit.ho_read", &b, &s);

   nir_variable *object = nir_local_variable_create(
      b.impl, panvk_nir_rt_hit_object_type(), "rtc.ho_read");
   nir_variable *out =
      test_ssbo_create(b.shader, "rtc.ho_empty", glsl_uint_type(), 1);

   nir_def *payload = test_payload_operand(&b, &s);

   nir_intrinsic_instr *trace = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_trace_ray);

   trace->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   trace->src[1] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
   trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
   trace->src[4] = nir_src_for_ssa(
      nir_vec2(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 1)));
   trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
   trace->src[10] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(&b, &trace->instr);

   nir_intrinsic_instr *is_empty =
      nir_intrinsic_instr_create(b.shader, nir_intrinsic_hit_object_is_empty);

   is_empty->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   nir_def_init(&is_empty->instr, &is_empty->def, 1, 1);
   nir_builder_instr_insert(&b, &is_empty->instr);

   nir_store_deref(&b, nir_build_deref_var(&b, out),
                   nir_bcsel(&b, &is_empty->def, nir_imm_int(&b, 1),
                             nir_imm_int(&b, 0)),
                   0x1);

   nir_intrinsic_instr *execute = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_execute_shader);

   execute->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   execute->src[1] = nir_src_for_ssa(payload);

   nir_builder_instr_insert(&b, &execute->instr);

   return s.nir;
}

/* 用命中属性基址的载入值写存储缓冲：切分把这次载入换成常数 0（命中阶段把命中属性
 * 放在自己帧的开头），存下去的值也必须是 0；没换掉的是一条载入指令，值不是常数。 */
static nir_shader *
test_build_closest_hit_hit_attrib_base(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit.hattr", &b, &s);

   nir_variable *out =
      test_ssbo_create(b.shader, "rtc.hattr", glsl_uint_type(), 1);

   nir_store_deref(&b, nir_build_deref_var(&b, out), s.hit_attrib_base, 0x1);

   return s.nir;
}

/* 系统值的载入放在 if 里、trace_ray 之后：切分前的准备把它移到入口，切分之后开头段
 * 有这条载入、恢复段没有。不移时它留在恢复段的嵌套块里。 */
static nir_shader *
test_build_raygen_sysval_after_call(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_RAYGEN, "rtc.raygen.sysval", &b, &s);

   nir_push_if(&b, nir_imm_true(&b));
   {
      test_emit_trace_ray(&b, test_payload_operand(&b, &s));

      nir_variable *out =
         test_ssbo_create(b.shader, "rtc.tmin", glsl_float_type(), 2);
      nir_store_deref(&b, nir_build_deref_var(&b, out),
                      nir_load_ray_t_min(&b), 0x1);
   }
   nir_pop_if(&b, NULL);

   test_store_payload_after_call(&b, &s);

   return s.nir;
}

/* 两条命中对象调用紧邻、对象在 trace 之前被读（is_empty 的结果写进存储缓冲）：
 * 对象在它们之外还有解引用，融合不成立。与 read_between 一例的区别在于中间的读不
 * 在两条调用之间，fusable_execute 的"下一条就是 execute"成立，是否融合完全由
 * panvk_rt_calls_object_used_elsewhere 判定。 */
static nir_shader *
test_build_closest_hit_hit_object_read_before(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CLOSEST_HIT, "rtc.closest_hit.ho_before", &b,
                    &s);

   nir_variable *object = nir_local_variable_create(
      b.impl, panvk_nir_rt_hit_object_type(), "rtc.ho_before");
   nir_variable *out =
      test_ssbo_create(b.shader, "rtc.ho_before_empty", glsl_uint_type(), 1);

   nir_intrinsic_instr *is_empty =
      nir_intrinsic_instr_create(b.shader, nir_intrinsic_hit_object_is_empty);
   is_empty->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   nir_def_init(&is_empty->instr, &is_empty->def, 1, 1);
   nir_builder_instr_insert(&b, &is_empty->instr);

   nir_store_deref(&b, nir_build_deref_var(&b, out),
                   nir_bcsel(&b, &is_empty->def, nir_imm_int(&b, 1),
                             nir_imm_int(&b, 0)),
                   0x1);

   nir_def *payload = test_payload_operand(&b, &s);

   nir_intrinsic_instr *trace = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_trace_ray);
   trace->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   trace->src[1] = nir_src_for_ssa(nir_imm_int64(&b, 0x1000));
   trace->src[2] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[3] = nir_src_for_ssa(nir_imm_int(&b, 0xff));
   trace->src[4] = nir_src_for_ssa(
      nir_vec2(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 1)));
   trace->src[5] = nir_src_for_ssa(nir_imm_int(&b, 0));
   trace->src[6] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f));
   trace->src[7] = nir_src_for_ssa(nir_imm_float(&b, 0.0f));
   trace->src[8] = nir_src_for_ssa(nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));
   trace->src[9] = nir_src_for_ssa(nir_imm_float(&b, 1.0f));
   trace->src[10] = nir_src_for_ssa(payload);
   nir_builder_instr_insert(&b, &trace->instr);

   nir_intrinsic_instr *execute = nir_intrinsic_instr_create(
      b.shader, nir_intrinsic_hit_object_execute_shader);
   execute->src[0] = nir_src_for_ssa(&nir_build_deref_var(&b, object)->def);
   execute->src[1] = nir_src_for_ssa(payload);
   nir_builder_instr_insert(&b, &execute->instr);

   return s.nir;
}

/* 管线表项的公共填法：句柄从 1 起，未用的下标填 VK_SHADER_UNUSED_KHR。 */
static struct panvk_rt_group
test_group(uint32_t handle, uint32_t general, uint32_t closest_hit)
{
   return (struct panvk_rt_group){
      .handle = handle,
      .general = general,
      .closest_hit = closest_hit,
      .any_hit = VK_SHADER_UNUSED_KHR,
      .intersection = VK_SHADER_UNUSED_KHR,
   };
}

/* 阶段表的表项；另外两项大小在切分里不用 */
static struct panvk_rt_stage
test_stage(nir_shader *nir, mesa_shader_stage stage)
{
   return (struct panvk_rt_stage){ .nir = nir, .stage = stage };
}

/* 四阶段四组的表：光线生成与最近命中各一次调用、未命中与可调用不发调用 */
struct test_pipeline {
   struct panvk_rt_stage stages[4];
   struct panvk_rt_group groups[4];
   struct panvk_rt_pipeline pipeline;
};

static void
test_pipeline_init(struct test_pipeline *p, bool callable_with_call)
{
   p->stages[0] = test_stage(test_build_raygen(), MESA_SHADER_RAYGEN);
   p->stages[1] = test_stage(test_build_closest_hit(), MESA_SHADER_CLOSEST_HIT);
   p->stages[2] = test_stage(test_build_miss(), MESA_SHADER_MISS);

   /* 可调用阶段要不要发调用由用例决定：段号表一例码为 0 次，切分一例码为 1 次 */
   p->stages[3] = test_stage(callable_with_call ? test_build_callable() :
                                                 test_build_callable_no_call(),
                            MESA_SHADER_CALLABLE);

   p->groups[0] = test_group(1, 0, VK_SHADER_UNUSED_KHR);
   p->groups[1] = test_group(2, VK_SHADER_UNUSED_KHR, 1);
   p->groups[2] = test_group(3, 2, VK_SHADER_UNUSED_KHR);
   p->groups[3] = test_group(4, 3, VK_SHADER_UNUSED_KHR);

   p->pipeline = (struct panvk_rt_pipeline){
      .group_count = 4,
      .groups = p->groups,
      .stage_count = 4,
      .stages = p->stages,
   };
}

static void
test_pipeline_fini(struct test_pipeline *p)
{
   for (unsigned i = 0; i < 4; i++)
      ralloc_free(p->stages[i].nir);
}

/* 同一份管线，最近命中换成"trace_ray 之后没有代码"的那一份：光线生成与可调用两个阶段
 * 仍在调用之后写载荷。阶段数、组数与段的分配因此与 test_pipeline_init 完全相同，只有
 * 最近命中那一层的恢复段变短，用来对照"调用之后有代码"与"没有代码"两种恢复段。 */
static void
test_pipeline_init_short(struct test_pipeline *p)
{
   test_pipeline_init(p, true);

   ralloc_free(p->stages[1].nir);
   p->stages[1] =
      test_stage(test_build_closest_hit_short(), MESA_SHADER_CLOSEST_HIT);
}

/* ===== NIR 的核对 ===== */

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

/* 名字以 suffix 结尾的 intrinsic 条数（*_amd 一类） */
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

/* 前缀为 prefix 的内建条数 */
static unsigned
count_intrinsics_with_prefix(nir_shader *shader, const char *prefix)
{
   unsigned count = 0;
   const size_t prefix_len = strlen(prefix);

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

/* 段末的 halt 条数 */
static unsigned
count_halts(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_jump &&
                nir_instr_as_jump(instr)->type == nir_jump_halt)
               count++;
         }
      }
   }

   return count;
}

/* 位域一类的 ALU 指令条数：bifrost 不设 has_bfe，ubfe 一类的指令进后端即触发
 * UNREACHABLE，切分之后的 NIR 里不能有。 */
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
            case nir_op_ubitfield_extract:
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

/* 对变量 name 的 store_deref 条数；最后一次的值写进 *last_value。 */
static unsigned
count_stores_to_var(nir_shader *shader, const char *name, nir_def **last_value)
{
   unsigned count = 0;

   if (last_value != NULL)
      *last_value = NULL;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);

            if (deref == NULL || deref->deref_type != nir_deref_type_var ||
                deref->var->name == NULL || strcmp(deref->var->name, name) != 0)
               continue;

            count++;
            if (last_value != NULL)
               *last_value = intr->src[1].ssa;
         }
      }
   }

   return count;
}

/* 值的立即数取值；不是立即数时返回假。 */
static bool
def_const_u32(nir_def *def, uint32_t *value)
{
   if (def == NULL || nir_def_instr(def)->type != nir_instr_type_load_const)
      return false;

   *value = nir_instr_as_load_const(nir_def_instr(def))->value[0].u32;

   return true;
}

/* 对变量 name 的、值是立即数 value（布尔写 0/1）的 store_deref 条数。 */
static unsigned
count_var_stores_const(nir_shader *shader, const char *name, bool value)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);

            if (deref == NULL || deref->deref_type != nir_deref_type_var ||
                deref->var->name == NULL || strcmp(deref->var->name, name) != 0)
               continue;

            uint32_t got = 0;

            if (def_const_u32(intr->src[1].ssa, &got) && (got != 0) == value)
               count++;
         }
      }
   }

   return count;
}

/* 值 def 是"某个值加一个常量"时返回真，常量写进 *addend。 */
static bool
def_is_add_const(nir_def *def, int32_t *addend)
{
   if (def == NULL || nir_def_instr(def)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));

   if (alu->op != nir_op_iadd)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      uint32_t value;

      if (def_const_u32(alu->src[i].src.ssa, &value)) {
         *addend = (int32_t)value;
         return true;
      }
   }

   return false;
}

/* 句柄选择链按句柄求值：链的形状是 bcsel(ieq(句柄, h), 段号, 其余)，从最外层往
 * 里走，走到链末端的返回标记。handle_def 是生成时传入的句柄值，用来认出比较的哪
 * 一侧是表项句柄。链不是这个形状时返回假。 */
static bool
eval_segment_chain(nir_def *def, nir_def *handle_def, uint32_t handle,
                   uint32_t *segment)
{
   for (;;) {
      if (def_const_u32(def, segment))
         return true;

      if (def == NULL || nir_def_instr(def)->type != nir_instr_type_alu)
         return false;

      nir_alu_instr *select = nir_instr_as_alu(nir_def_instr(def));

      if (select->op != nir_op_bcsel)
         return false;

      nir_def *cond = select->src[0].src.ssa;

      if (cond == NULL || nir_def_instr(cond)->type != nir_instr_type_alu)
         return false;

      nir_alu_instr *compare = nir_instr_as_alu(nir_def_instr(cond));

      if (compare->op != nir_op_ieq)
         return false;

      /* 表项句柄在比较的另一侧 */
      nir_def *other = compare->src[0].src.ssa == handle_def ?
                          compare->src[1].src.ssa :
                          compare->src[0].src.ssa;
      uint32_t entry_handle;

      if (!def_const_u32(other, &entry_handle))
         return false;

      /* 命中的一项在 select->src[1]，其余在 select->src[2] */
      def = entry_handle == handle ? select->src[1].src.ssa
                                   : select->src[2].src.ssa;
   }
}

/* 选择链里的两个立即数：命中项给出的段号与链末端的返回标记。链必须是
 * bcsel(ieq(句柄, 句柄值), 段号, 尾巴) 的形状。 */
static bool
chain_consts(nir_def *def, uint32_t *entry_segment, uint32_t *tail)
{
   bool got_entry = false;

   *entry_segment = 0;
   *tail = 0;

   for (;;) {
      if (def_const_u32(def, tail))
         return got_entry;

      if (def == NULL || nir_def_instr(def)->type != nir_instr_type_alu)
         return false;

      nir_alu_instr *select = nir_instr_as_alu(nir_def_instr(def));

      if (select->op != nir_op_bcsel)
         return false;

      if (!def_const_u32(select->src[1].src.ssa, entry_segment))
         return false;

      got_entry = true;
      def = select->src[2].src.ssa;
   }
}

/* 切分之后的段里不能有的东西 */
static void
check_segment_lowered(nir_shader *shader, const char *what)
{
   CHECK(count_intrinsics(shader, nir_intrinsic_trace_ray) == 0,
         "%s: trace_ray left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_execute_callable) == 0,
         "%s: execute_callable left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_rt_trace_ray) == 0,
         "%s: rt_trace_ray left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_rt_execute_callable) == 0,
         "%s: rt_execute_callable left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_rt_resume) == 0,
         "%s: rt_resume left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_load_stack) == 0,
         "%s: load_stack left", what);
   CHECK(count_intrinsics(shader, nir_intrinsic_store_stack) == 0,
         "%s: store_stack left", what);
   CHECK(count_halts(shader) == 0, "%s: halt left (%u)", what,
         count_halts(shader));
   CHECK(count_bitfield_alu(shader) == 0, "%s: bitfield ALU op left (%u)", what,
         count_bitfield_alu(shader));
   CHECK(count_intrinsics_with_suffix(shader, "_amd") == 0,
         "%s: *_amd intrinsic left (%u)", what,
         count_intrinsics_with_suffix(shader, "_amd"));
   CHECK(count_intrinsics_with_prefix(shader, "hit_object_") == 0,
         "%s: hit object intrinsic left (%u)", what,
         count_intrinsics_with_prefix(shader, "hit_object_"));
}

/* 压栈的返回项：切开之后只有一次存立即数的暂存区写，值是恢复段的段号，偏移是栈
 * 指针加一个不小于一个返回项的、按 PANVK_RT_STACK_ALIGNMENT 对齐的值（返回项紧贴
 * 栈帧之上）。存非立即数的一类是切分留下的跨调用点的值，它们的偏移同样接了栈基址，
 * 另核对一条。expect_spills 表示这一段的调用点有跨过它的值（融合的命中对象那一例
 * 没有：一切都在遍历趟里用完）。 */
static void
check_return_item(nir_shader *shader, uint32_t resume_segment, bool expect_spills,
                  const char *what)
{
   unsigned const_stores = 0;
   unsigned spills = 0;
   nir_intrinsic_instr *store = NULL;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            uint32_t value;
            int32_t addend = 0;

            if (intr->intrinsic != nir_intrinsic_store_scratch)
               continue;

            if (def_const_u32(intr->src[0].ssa, &value)) {
               const_stores++;
               store = intr;
            } else {
               spills++;

               CHECK(def_is_add_const(intr->src[1].ssa, &addend),
                     "%s: a spilled value is not placed on the stack pointer",
                     what);
            }
         }
      }
   }

   CHECK(const_stores == 1, "%s: %u constant scratch stores, want 1", what,
         const_stores);
   if (expect_spills)
      CHECK(spills >= 1, "%s: no spilled value, the test stage is not exercising "
                         "the call frame",
            what);

   if (const_stores != 1)
      return;

   uint32_t value = 0;

   CHECK(def_const_u32(store->src[0].ssa, &value) && value == resume_segment,
         "%s: the return item is segment %u, want the resume segment %u", what,
         value, resume_segment);

   int32_t addend = 0;

   CHECK(def_is_add_const(store->src[1].ssa, &addend),
         "%s: the return item is not placed right above the call frame", what);
   CHECK(addend > 0 && addend % (int32_t)PANVK_RT_STACK_ALIGNMENT == 0,
         "%s: the return item offset adds %d, want a positive multiple of %u",
         what, addend, PANVK_RT_STACK_ALIGNMENT);
}

/* 恢复段开头弹掉一个帧大小 */
static void
check_frame_pop(nir_shader *shader, const char *what)
{
   nir_def *value = NULL;
   const unsigned stores =
      count_stores_to_var(shader, PANVK_RT_STACK_PTR_VAR, &value);

   CHECK(stores == 1, "%s: %u stores to %s, want 1", what, stores,
         PANVK_RT_STACK_PTR_VAR);

   if (value == NULL)
      return;

   int32_t addend = 0;

   CHECK(def_is_add_const(value, &addend),
         "%s: the stack pointer store is not an addition", what);
   CHECK(addend < 0 && (-addend) % (int32_t)PANVK_RT_STACK_ALIGNMENT == 0,
         "%s: the frame pop subtracts %d, want a positive multiple of %u", what,
         addend, PANVK_RT_STACK_ALIGNMENT);
}

/* 值 def 是"读栈指针加一个常量"时返回真，常量写进 *addend。命中对象的恢复段按这个
 * 形状取对象在本层帧里的地址（栈指针加对象在帧里的偏移）。 */
static bool
def_is_stack_ptr_add(nir_def *def, int32_t *addend)
{
   if (def == NULL || nir_def_instr(def)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));

   if (alu->op != nir_op_iadd)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      nir_def *other = alu->src[1 - i].src.ssa;
      uint32_t value;

      if (!def_const_u32(alu->src[i].src.ssa, &value))
         continue;

      if (other == NULL ||
          nir_def_instr(other)->type != nir_instr_type_intrinsic)
         continue;

      nir_intrinsic_instr *load = nir_instr_as_intrinsic(nir_def_instr(other));

      if (load->intrinsic != nir_intrinsic_load_deref)
         continue;

      nir_deref_instr *deref = nir_src_as_deref(load->src[0]);

      if (deref != NULL && deref->deref_type == nir_deref_type_var &&
          deref->var->name != NULL &&
          strcmp(deref->var->name, PANVK_RT_STACK_PTR_VAR) == 0) {
         *addend = (int32_t)value;
         return true;
      }
   }

   return false;
}

/* 按"栈指针加偏移"写的字段：命中对象的恢复段把遍历结果写进对象，每写一个字段都是
 * 一条穿过 cast 解引用的 store_deref，解引用的地址是栈指针加对象在帧里的偏移。
 * 返回找到的偏移（0 表示没有这样的写），*stores 给它找到的条数。 */
static uint32_t
find_stack_object_store(nir_shader *shader, unsigned *stores)
{
   uint32_t offset = 0;

   *stores = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);

            while (deref != NULL && deref->deref_type != nir_deref_type_cast)
               deref = nir_deref_instr_parent(deref);

            if (deref == NULL)
               continue;

            int32_t addend = 0;

            if (!def_is_stack_ptr_add(deref->parent.ssa, &addend))
               continue;

            (*stores)++;
            offset = (uint32_t)addend;
         }
      }
   }

   return offset;
}

/* 名字相同的变量个数。降全局变量那一步把状态变量搬进入口的局部表，因此着色器的
 * 变量表与各函数的局部表都要数：内联时漏映射的同名变量会作为单独的一份留在其中
 * 一处。 */
static unsigned
count_vars_named(nir_shader *shader, const char *name)
{
   unsigned count = 0;

   nir_foreach_variable_in_shader(var, shader) {
      if (var->name != NULL && strcmp(var->name, name) == 0)
         count++;
   }

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_variable_in_list(var, &impl->locals) {
         if (var->name != NULL && strcmp(var->name, name) == 0)
            count++;
      }
   }

   return count;
}

/* 无名变量（var->name == NULL）的个数：分别数着色器全局变量表与各函数局部表。
 * 段里无名的 nir_var_shader_temp 在外层各建一份；有读写的变量会被
 * nir_lower_global_vars_to_local 搬进局部表，未被引用的留在全局变量表。 */
static unsigned
count_unnamed_vars(nir_shader *shader, bool locals_only)
{
   unsigned count = 0;

   if (!locals_only) {
      nir_foreach_variable_in_shader(var, shader) {
         if (var->name == NULL)
            count++;
      }
      return count;
   }

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_variable_in_list(var, &impl->locals) {
         if (var->name == NULL)
            count++;
      }
   }

   return count;
}

/* 段里对载荷基址变量的写：返回写进去的值，条数写进 *count。被调段用它得到调用方
 * 载荷的暂存区偏移。 */
static nir_def *
payload_base_store(nir_shader *shader, unsigned *count)
{
   nir_def *value = NULL;

   *count = count_stores_to_var(shader, PANVK_RT_PAYLOAD_BASE_VAR, &value);

   return value;
}

/* cf_list 里全部循环的个数，含嵌套的循环。 */
static unsigned
count_loops_in_cf_list(struct exec_list *cf_list)
{
   unsigned count = 0;

   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      switch (node->type) {
      case nir_cf_node_loop: {
         nir_loop *loop = nir_cf_node_as_loop(node);

         count += 1 + count_loops_in_cf_list(&loop->body) +
                  count_loops_in_cf_list(&loop->continue_list);
         break;
      }
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);

         count += count_loops_in_cf_list(&nif->then_list) +
                  count_loops_in_cf_list(&nif->else_list);
         break;
      }
      default:
         break;
      }
   }

   return count;
}

/* 不含嵌套在别的循环里的循环个数：调度循环是其中唯一的一个，遍历自身的循环嵌在它
 * 里面，按嵌套计，不按这一项计。入口越界返回那一条降返回之后整份代码落在它的 else
 * 里，因此按 if 往里找。 */
static unsigned
count_outer_loops_in_cf_list(struct exec_list *cf_list)
{
   unsigned count = 0;

   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      switch (node->type) {
      case nir_cf_node_loop:
         count++;
         break;
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);

         count += count_outer_loops_in_cf_list(&nif->then_list) +
                  count_outer_loops_in_cf_list(&nif->else_list);
         break;
      }
      default:
         break;
      }
   }

   return count;
}

static unsigned
count_outer_loops(nir_shader *shader)
{
   return count_outer_loops_in_cf_list(&nir_shader_get_entrypoint(shader)->body);
}

static unsigned
count_loops(nir_shader *shader)
{
   return count_loops_in_cf_list(&nir_shader_get_entrypoint(shader)->body);
}

/* 值的来源是不是从全局内存读进来的量：遍历段按组句柄分派，比的是着色器表里的组
 * 句柄（load_global 的值）；段号的分派比的是调度变量。两者的立即数可能相同，数段号
 * 的分派时要把前者排除。 */
static bool
def_from_global_load(nir_def *def)
{
   for (;;) {
      nir_instr *instr = nir_def_instr(def);

      if (instr->type == nir_instr_type_intrinsic) {
         const nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;

         return op == nir_intrinsic_load_global ||
                op == nir_intrinsic_load_global_constant;
      }

      if (instr->type != nir_instr_type_alu ||
          nir_instr_as_alu(instr)->op != nir_op_mov)
         return false;

      def = nir_instr_as_alu(instr)->src[0].src.ssa;
   }
}

/* 一条指令是不是"与立即数 segment 比较"的段号分派比较：另一侧不是组句柄的全局
 * 读。 */
static bool
instr_is_dispatch_compare(nir_instr *instr, uint32_t segment)
{
   if (instr->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(instr);

   if (alu->op != nir_op_ieq)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      uint32_t imm = 0;

      if (!def_const_u32(alu->src[i].src.ssa, &imm) || imm != segment)
         continue;

      return !def_from_global_load(alu->src[1 - i].src.ssa);
   }

   return false;
}

/* 一个控制流子树里与立即数 segment 比较的条数。按子树取数是"这一段的比较在哪一相
 * 里"的判据：在遍历段 if 的 else 支就是循环的段分派表（第一相），在循环体里却在
 * 那个 if 之外就是紧接遍历段的第二相。 */
static unsigned
count_dispatch_compares_in(struct exec_list *cf_list, uint32_t segment)
{
   unsigned count = 0;

   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      switch (node->type) {
      case nir_cf_node_block: {
         nir_block *block = nir_cf_node_as_block(node);

         nir_foreach_instr(instr, block) {
            if (instr_is_dispatch_compare(instr, segment))
               count++;
         }
         break;
      }
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);

         count += count_dispatch_compares_in(&nif->then_list, segment);
         count += count_dispatch_compares_in(&nif->else_list, segment);
         break;
      }
      case nir_cf_node_loop: {
         nir_loop *loop = nir_cf_node_as_loop(node);

         count += count_dispatch_compares_in(&loop->body, segment);
         break;
      }
      default:
         break;
      }
   }

   return count;
}

/* 与立即数 segment 比较（ieq）且另一侧不是组句柄的条数：段号分派的每一项一个。 */
static unsigned
count_dispatch_compares(nir_shader *shader, uint32_t segment)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      count += count_dispatch_compares_in(&impl->body, segment);
   }

   return count;
}

/* 从栈里读返回项的条数：地址是栈指针减 16（panvk_rt_calls_pop_return 的写法）。 */
static unsigned
count_return_reads(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            int32_t addend = 0;

            if (intr->intrinsic != nir_intrinsic_load_scratch)
               continue;

            if (def_is_add_const(intr->src[0].ssa, &addend) &&
                addend == -(int32_t)PANVK_RT_STACK_ALIGNMENT)
               count++;
         }
      }
   }

   return count;
}

/* 调度循环里第一个循环（遍历自身的循环嵌在它里面，不在入口的 if 里）。 */
static nir_loop *
find_dispatch_loop(struct exec_list *cf_list)
{
   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      switch (node->type) {
      case nir_cf_node_loop:
         return nir_cf_node_as_loop(node);
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);
         nir_loop *found = find_dispatch_loop(&nif->then_list);

         if (found == NULL)
            found = find_dispatch_loop(&nif->else_list);

         if (found != NULL)
            return found;
         break;
      }
      default:
         break;
      }
   }

   return NULL;
}

/* 块是否在 loop 的体内。phi 的来源据此分成两类：体内的是回边，体外的入口那一个。 */
static bool
block_within_loop(nir_block *block, nir_loop *loop)
{
   for (nir_cf_node *node = &block->cf_node; node != NULL; node = node->parent) {
      if (node == &loop->cf_node)
         return true;
   }

   return false;
}

/* 越过 mov 链取真正的来源。lower_vars_to_ssa 之后，读同一个变量的两处各留一个
 * mov。 */
static nir_def *
def_skip_mov(nir_def *def)
{
   while (def != NULL && nir_def_instr(def)->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));

      if (alu->op != nir_op_mov)
         break;

      def = alu->src[0].src.ssa;
   }

   return def;
}

/* 只由常量与几种整数运算构成的值的求值。入口的"查表结果加范围判定"在零组时全由
 * 常量组成（表里没有光线生成的表项，查表给出常数返回标记），生成后没有运行常量折叠，
 * 因此这里按表达式的形状算一遍。遇到运行时的值返回假。 */
static bool
def_const_eval_u32(nir_def *def, uint32_t *value)
{
   def = def_skip_mov(def);

   if (def == NULL)
      return false;

   if (nir_def_instr(def)->type == nir_instr_type_load_const)
      return def_const_u32(def, value);

   if (nir_def_instr(def)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));
   uint32_t a = 0;
   uint32_t b = 0;

   switch (alu->op) {
   case nir_op_inot:
      if (!def_const_eval_u32(alu->src[0].src.ssa, &a))
         return false;

      *value = ~a;
      return true;
   case nir_op_bcsel: {
      if (!def_const_eval_u32(alu->src[0].src.ssa, &a))
         return false;

      return def_const_eval_u32(alu->src[a != 0 ? 1 : 2].src.ssa, value);
   }
   default:
      break;
   }

   if (!def_const_eval_u32(alu->src[0].src.ssa, &a) ||
       !def_const_eval_u32(alu->src[1].src.ssa, &b))
      return false;

   switch (alu->op) {
   case nir_op_iadd:
      *value = a + b;
      return true;
   case nir_op_ieq:
      *value = a == b;
      return true;
   case nir_op_ine:
      *value = a != b;
      return true;
   case nir_op_ult:
      *value = a < b;
      return true;
   case nir_op_uge:
      *value = a >= b;
      return true;
   case nir_op_iand:
      *value = a & b;
      return true;
   default:
      return false;
   }
}

/* 调度循环顶上读 rt.next 的那一个 phi。循环体的第一个 if 是退出判断
 * （段号与 0 比较），比较的另一侧就是它：降到 SSA 之后变量变成了这个 phi。找不到
 * 时返回 NULL。 */
static nir_phi_instr *
find_next_phi(nir_loop *loop)
{
   foreach_list_typed(nir_cf_node, node, node, &loop->body) {
      if (node->type != nir_cf_node_if)
         continue;

      nir_if *nif = nir_cf_node_as_if(node);
      nir_def *cond = nif->condition.ssa;

      if (nir_def_instr(cond)->type != nir_instr_type_alu)
         return NULL;

      nir_alu_instr *compare = nir_instr_as_alu(nir_def_instr(cond));

      if (compare->op != nir_op_ieq)
         return NULL;

      for (unsigned i = 0; i < 2; i++) {
         uint32_t imm = 0;

         if (!def_const_u32(compare->src[i].src.ssa, &imm) ||
             imm != PANVK_RT_SEGMENT_EXIT)
            continue;

         nir_def *other = def_skip_mov(compare->src[1 - i].src.ssa);

         return other != NULL &&
                        nir_def_instr(other)->type == nir_instr_type_phi
                   ? nir_instr_as_phi(nir_def_instr(other))
                   : NULL;
      }

      return NULL;
   }

   return NULL;
}

/* 循环体里条件为"段号是遍历段"的那个 if：遍历段走 then 支，循环的段分派表（第一相）
 * 在 else 支，第二相（同趟进入段）跟在它后面、与它是兄弟。 */
static nir_if *
find_traversal_if(nir_loop *loop)
{
   foreach_list_typed(nir_cf_node, node, node, &loop->body) {
      if (node->type != nir_cf_node_if)
         continue;

      nir_if *nif = nir_cf_node_as_if(node);
      nir_def *cond = nif->condition.ssa;

      if (nir_def_instr(cond)->type != nir_instr_type_alu)
         continue;

      nir_alu_instr *compare = nir_instr_as_alu(nir_def_instr(cond));

      if (compare->op != nir_op_ieq)
         continue;

      uint32_t imm = 0;

      if (!def_const_u32(compare->src[1].src.ssa, &imm) &&
          !def_const_u32(compare->src[0].src.ssa, &imm))
         continue;

      if (imm == PANVK_RT_SEGMENT_TRAVERSAL)
         return nif;
   }

   return NULL;
}

/* 调度循环里"按段号分派"那一段的入口块：循环体里条件为"段号是遍历段"的那个 if
 * 的 else 区的第一个块。分派链在这里先按"没有任何段命中"把段号置 0。 */
/* 调度循环体里直接嵌套的那个循环：同趟续跑相。遍历自身的循环在遍历段那个 if 里面，
 * 不算直接嵌套。 */
static nir_loop *
find_same_trip_loop(nir_loop *loop)
{
   foreach_list_typed(nir_cf_node, node, node, &loop->body) {
      if (node->type == nir_cf_node_loop)
         return nir_cf_node_as_loop(node);
   }

   return NULL;
}

/* 按 NIR 的次序读出一张分派表的段号：内部节点是 if (段号 < 中点)，叶节点是
 * if (段号 == 这一段)；中序遍历就是表里的次序，二分要求它严格递增。叶节点不再往里
 * 走——段内的代码里有别的比较，不是分派。 */
static void
collect_dispatch_table_in(struct exec_list *cf_list, uint32_t *out,
                          unsigned *count, unsigned max)
{
   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      if (node->type != nir_cf_node_if)
         continue;

      nir_if *nif = nir_cf_node_as_if(node);
      nir_def *cond = def_skip_mov(nif->condition.ssa);
      uint32_t imm = 0;

      if (cond == NULL || nir_def_instr(cond)->type != nir_instr_type_alu)
         continue;

      nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(cond));

      if (alu->op == nir_op_ieq &&
          (def_const_u32(alu->src[0].src.ssa, &imm) ||
           def_const_u32(alu->src[1].src.ssa, &imm))) {
         if (*count < max)
            out[(*count)++] = imm;
         continue;
      }

      bool lower_first;

      if (alu->op == nir_op_ult && def_const_u32(alu->src[1].src.ssa, &imm))
         lower_first = true;
      else if (alu->op == nir_op_ilt &&
               def_const_u32(alu->src[0].src.ssa, &imm))
         lower_first = false;
      else
         continue;

      if (lower_first) {
         collect_dispatch_table_in(&nif->then_list, out, count, max);
         collect_dispatch_table_in(&nif->else_list, out, count, max);
      } else {
         collect_dispatch_table_in(&nif->else_list, out, count, max);
         collect_dispatch_table_in(&nif->then_list, out, count, max);
      }
   }
}

/* 统计一张分派表里的 ult 划分（内部节点）条数：二分树有 N 段就有 N-1 条，长链是 0 条。 */
static unsigned
count_dispatch_splits_in(struct exec_list *cf_list)
{
   unsigned count = 0;

   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      if (node->type != nir_cf_node_if)
         continue;

      nir_if *nif = nir_cf_node_as_if(node);
      nir_def *cond = def_skip_mov(nif->condition.ssa);
      uint32_t imm = 0;

      if (cond == NULL || nir_def_instr(cond)->type != nir_instr_type_alu)
         continue;

      nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(cond));

      if (alu->op == nir_op_ult && def_const_u32(alu->src[1].src.ssa, &imm)) {
         count++;
         count += count_dispatch_splits_in(&nif->then_list);
         count += count_dispatch_splits_in(&nif->else_list);
      } else if (alu->op == nir_op_ieq) {
         continue;
      }
   }

   return count;
}

/* 两张分派表：段号严格递增（二分的排序前提）、各段号恰好落进一张表（分区）。
 *
 * 分区就是"进入段号与恢复段号不会在趟边界上残留"的判据：一趟结束时段号只可能是 0
 * （退出）或 1（遍历），两者都不在表里；而落在两张表之外的段号会在下一趟的第一相里被
 * 先归 0，那一段的着色就静默跳过了——落进两张表则代码被复制两遍、趟数也不会降。生
 * 成函数里 panvk_rt_calls_check_partition 在主机编译期断言同一件事；这里再从生成出来
 * 的 NIR 读一遍，守住"表里的次序与内容真的按那个断言建出来"。 */
static void
check_dispatch_tables(nir_shader *loop, const struct panvk_rt_segments *segments,
                      const char *what)
{
   uint32_t first[128];
   uint32_t same[128];
   unsigned first_count = 0;
   unsigned same_count = 0;

   nir_loop *dispatch =
      find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
   nir_if *trav = dispatch != NULL ? find_traversal_if(dispatch) : NULL;
   nir_loop *same_loop = dispatch != NULL ? find_same_trip_loop(dispatch) : NULL;

   CHECK(trav != NULL, "%s: no traversal-segment if in the loop body", what);

   if (trav != NULL)
      collect_dispatch_table_in(&trav->else_list, first, &first_count,
                                ARRAY_SIZE(first));
   if (same_loop != NULL)
      collect_dispatch_table_in(&same_loop->body, same, &same_count,
                                ARRAY_SIZE(same));

   for (unsigned i = 1; i < first_count; i++)
      CHECK(first[i] > first[i - 1],
            "%s: the first-phase dispatch table is not sorted by segment number "
            "(%u right after %u); the bisection needs a strictly ascending table",
            what, first[i], first[i - 1]);

   for (unsigned i = 1; i < same_count; i++)
      CHECK(same[i] > same[i - 1],
            "%s: the same-trip dispatch table is not sorted by segment number "
            "(%u right after %u); the bisection needs a strictly ascending table",
            what, same[i], same[i - 1]);

   const unsigned total = segments->next_segment - PANVK_RT_SEGMENT_FIRST;

   CHECK(first_count + same_count == total,
         "%s: the two dispatch tables hold %u + %u = %u segment(s), want %u",
         what, first_count, same_count, first_count + same_count, total);

   for (uint32_t number = PANVK_RT_SEGMENT_FIRST;
        number < segments->next_segment; number++) {
      unsigned found = 0;

      for (unsigned i = 0; i < first_count; i++)
         found += first[i] == number;

      for (unsigned i = 0; i < same_count; i++)
         found += same[i] == number;

      CHECK(found == 1,
            "%s: segment %u appears %u time(s) in the two dispatch tables, want "
            "1 (a segment outside both tables is cleared to 0 and skipped "
            "silently; one inside both is duplicated)",
            what, number, found);
   }

   printf("%s: dispatch tables %u + %u = %u segment(s)\n", what, first_count,
          same_count, first_count + same_count);
}

static nir_block *
find_dispatch_region(nir_loop *loop)
{
   nir_if *nif = find_traversal_if(loop);

   if (nif == NULL || exec_list_is_empty(&nif->else_list))
      return NULL;

   return nir_cf_node_as_block(
      exec_node_data(nir_cf_node, exec_list_get_head(&nif->else_list), node));
}

/* 值 def 是不是某一个 phi 的来源。 */
static bool
def_feeds_phi(nir_shader *shader, nir_def *def)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_phi)
               continue;

            nir_foreach_phi_src(src, nir_instr_as_phi(instr)) {
               if (def_skip_mov(src->src.ssa) == def)
                  return true;
            }
         }
      }
   }

   return false;
}

/* 值 def 经 iadd 链（至多 depth 层，越过 mov）用到 phi 时返回真。 */
static bool
def_uses_phi(nir_def *def, nir_phi_instr *phi, unsigned depth)
{
   def = def_skip_mov(def);

   if (def == NULL)
      return false;

   if (nir_def_instr(def) == &phi->instr)
      return true;

   if (depth == 0 || nir_def_instr(def)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));

   if (alu->op != nir_op_iadd)
      return false;

   return def_uses_phi(alu->src[0].src.ssa, phi, depth - 1) ||
          def_uses_phi(alu->src[1].src.ssa, phi, depth - 1);
}

/* phi 经 iadd 链成为某条暂存区读写的地址时返回真：栈指针与两个基址降到 SSA 之后
 * 都是这样的 phi，段里的暂存区读写按它们平移。 */
static bool
phi_feeds_scratch_address(nir_shader *shader, nir_phi_instr *phi)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            nir_def *addr;

            if (intr->intrinsic == nir_intrinsic_load_scratch)
               addr = intr->src[0].ssa;
            else if (intr->intrinsic == nir_intrinsic_store_scratch)
               addr = intr->src[1].ssa;
            else
               continue;

            if (def_uses_phi(addr, phi, 4))
               return true;
         }
      }
   }

   return false;
}

/* 调度循环顶上、给暂存区地址作平移量的 phi：个数写进 *count，其中体外来源不是
 * 立即数 0 的个数写进 *non_zero。栈指针、载荷基址与命中属性基址在入口都置 0（栈
 * 在暂存区开头，见 panvk_nir_rt_calls.h 的栈约定），因此 *non_zero 应为 0。 */
static void
count_scratch_base_phis(nir_shader *shader, nir_loop *loop, unsigned *count,
                        unsigned *non_zero)
{
   *count = 0;
   *non_zero = 0;

   nir_block *head = nir_loop_first_block(loop);

   nir_foreach_phi(phi, head) {
      if (!phi_feeds_scratch_address(shader, phi))
         continue;

      (*count)++;

      nir_foreach_phi_src(src, phi) {
         uint32_t value = 0;

         if (block_within_loop(src->pred, loop))
            continue;

         if (!def_const_eval_u32(src->src.ssa, &value) || value != 0)
            (*non_zero)++;
      }
   }
}

/* ===== 单测 ===== */

/* 段号表：光线生成 1 次调用、最近命中 1 次、未命中 0 次、可调用 0 次 */
static void
test_segment_table(void)
{
   struct test_pipeline p;
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   test_pipeline_init(&p, false);

   CHECK(panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments),
         "segment table: split reported no segment");

   CHECK(segments.stage_count == 4, "segment table: stage_count %u, want 4",
         segments.stage_count);

   /* 2、3 是光线生成的开头与恢复段，4、5 是最近命中，6 是未命中，可调用从 7 起 */
   static const struct {
      uint32_t first_segment;
      uint32_t segment_count;
   } want[4] = {
      { 2, 2 }, { 4, 2 }, { 6, 1 }, { 7, 1 },
   };

   for (unsigned i = 0; i < 4 && i < segments.stage_count; i++) {
      CHECK(segments.stages[i].first_segment == want[i].first_segment,
            "segment table: stage %u first segment %u, want %u", i,
            segments.stages[i].first_segment, want[i].first_segment);
      CHECK(segments.stages[i].segment_count == want[i].segment_count,
            "segment table: stage %u has %u segments, want %u", i,
            segments.stages[i].segment_count, want[i].segment_count);

      for (unsigned j = 0; j < segments.stages[i].segment_count; j++)
         CHECK(segments.stages[i].segments[j].number ==
                  want[i].first_segment + j,
               "segment table: stage %u segment %u numbered %u, want %u", i, j,
               segments.stages[i].segments[j].number,
               want[i].first_segment + j);
   }

   CHECK(segments.next_segment == 8, "segment table: next segment %u, want 8",
         segments.next_segment);

   /* 组句柄表：一般组一项、命中组一项 */
   static const struct {
      uint32_t handle;
      uint32_t stage;
      uint32_t enter_segment;
   } want_entries[4] = {
      { 1, MESA_SHADER_RAYGEN, 2 },
      { 2, MESA_SHADER_CLOSEST_HIT, 4 },
      { 3, MESA_SHADER_MISS, 6 },
      { 4, MESA_SHADER_CALLABLE, 7 },
   };

   CHECK(segments.entry_count == ARRAY_SIZE(want_entries),
         "segment table: %u entries, want %u", segments.entry_count,
         (unsigned)ARRAY_SIZE(want_entries));

   for (unsigned i = 0; i < segments.entry_count &&
                        i < ARRAY_SIZE(want_entries);
        i++) {
      CHECK(segments.entries[i].handle == want_entries[i].handle,
            "segment table: entry %u handle %u, want %u", i,
            segments.entries[i].handle, want_entries[i].handle);
      CHECK(segments.entries[i].stage == want_entries[i].stage,
            "segment table: entry %u stage %u, want %u", i,
            segments.entries[i].stage, want_entries[i].stage);
      CHECK(segments.entries[i].enter_segment == want_entries[i].enter_segment,
            "segment table: entry %u enters segment %u, want %u", i,
            segments.entries[i].enter_segment,
            want_entries[i].enter_segment);
   }

   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* 句柄查段号：四个句柄配四类目标阶段（表里没有的组合给返回标记），另查零组、表外
 * 句柄与不作为目标的两类阶段。 */
static void
test_segment_lookup(void)
{
   struct test_pipeline p;
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;
   bool ok;

   test_pipeline_init(&p, false);
   ok = panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments);

   CHECK(ok, "segment lookup: split reported no segment");
   if (!ok)
      goto out;

   static const struct {
      uint32_t handle;
      mesa_shader_stage kind;
      uint32_t segment;
   } cases[] = {
      /* 表里登记的四个句柄与四类目标阶段 */
      { 1, MESA_SHADER_RAYGEN, 2 },
      { 1, MESA_SHADER_CLOSEST_HIT, PANVK_RT_SEGMENT_RETURN },
      { 1, MESA_SHADER_MISS, PANVK_RT_SEGMENT_RETURN },
      { 1, MESA_SHADER_CALLABLE, PANVK_RT_SEGMENT_RETURN },
      { 2, MESA_SHADER_RAYGEN, PANVK_RT_SEGMENT_RETURN },
      { 2, MESA_SHADER_CLOSEST_HIT, 4 },
      { 2, MESA_SHADER_MISS, PANVK_RT_SEGMENT_RETURN },
      { 2, MESA_SHADER_CALLABLE, PANVK_RT_SEGMENT_RETURN },
      { 3, MESA_SHADER_RAYGEN, PANVK_RT_SEGMENT_RETURN },
      { 3, MESA_SHADER_CLOSEST_HIT, PANVK_RT_SEGMENT_RETURN },
      { 3, MESA_SHADER_MISS, 6 },
      { 3, MESA_SHADER_CALLABLE, PANVK_RT_SEGMENT_RETURN },
      { 4, MESA_SHADER_RAYGEN, PANVK_RT_SEGMENT_RETURN },
      { 4, MESA_SHADER_CLOSEST_HIT, PANVK_RT_SEGMENT_RETURN },
      { 4, MESA_SHADER_MISS, PANVK_RT_SEGMENT_RETURN },
      { 4, MESA_SHADER_CALLABLE, 7 },
      /* 零组、表外句柄 */
      { 0, MESA_SHADER_RAYGEN, PANVK_RT_SEGMENT_RETURN },
      { 0, MESA_SHADER_CALLABLE, PANVK_RT_SEGMENT_RETURN },
      { 5, MESA_SHADER_RAYGEN, PANVK_RT_SEGMENT_RETURN },
      { 5, MESA_SHADER_CLOSEST_HIT, PANVK_RT_SEGMENT_RETURN },
      { 0xffffffffu, MESA_SHADER_MISS, PANVK_RT_SEGMENT_RETURN },
      /* 不作为目标的两类阶段与表外的阶段种类 */
      { 2, MESA_SHADER_ANY_HIT, PANVK_RT_SEGMENT_RETURN },
      { 2, MESA_SHADER_INTERSECTION, PANVK_RT_SEGMENT_RETURN },
      { 1, MESA_SHADER_COMPUTE, PANVK_RT_SEGMENT_RETURN },
      { 1, MESA_SHADER_FRAGMENT, PANVK_RT_SEGMENT_RETURN },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
         "rtc.lookup");
      nir_def *handle = nir_imm_int(&b, (int)cases[i].handle);
      nir_def *chain = panvk_nir_rt_calls_segment_for_handle(
         &b, &segments, handle, cases[i].kind);
      uint32_t got = 0xff;

      CHECK(eval_segment_chain(chain, handle, cases[i].handle, &got),
            "segment lookup: handle %u kind %u: the select chain is not the "
            "expected shape",
            cases[i].handle, (unsigned)cases[i].kind);
      CHECK(got == cases[i].segment,
            "segment lookup: handle %u kind %u gives %u, want %u",
            cases[i].handle, (unsigned)cases[i].kind, got, cases[i].segment);

      ralloc_free(b.shader);
   }

   /* 运行时才知道的句柄：结果不是立即数，但选择链里含表项与返回标记 */
   {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
         "rtc.lookup.dynamic");
      nir_def *local_id = nir_load_local_invocation_id(&b);
      nir_def *handle = nir_channel(&b, local_id, 0);
      nir_def *chain = panvk_nir_rt_calls_segment_for_handle(
         &b, &segments, handle, MESA_SHADER_CLOSEST_HIT);
      uint32_t got = 0;

      uint32_t entry_segment = 0;
      uint32_t tail = 0;

      CHECK(!def_const_u32(chain, &got),
            "segment lookup: a dynamic handle folded to a constant");
      CHECK(chain_consts(chain, &entry_segment, &tail),
            "segment lookup: the select chain is not the expected shape");
      CHECK(entry_segment == 4,
            "segment lookup: the closest-hit entry gives segment %u, want 4",
            entry_segment);
      CHECK(tail == PANVK_RT_SEGMENT_RETURN,
            "segment lookup: the chain ends with %u, want the return marker %u",
            tail, PANVK_RT_SEGMENT_RETURN);

      ralloc_free(b.shader);
   }

out:
   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* 最近命中：一次 trace_ray。开头段存返回项与置遍历段，恢复段弹帧；两段都通过
 * 校验。 */
static void
test_closest_hit_split(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_closest_hit(), MESA_SHADER_CLOSEST_HIT),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, VK_SHADER_UNUSED_KHR, 0),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "closest hit: split reported no segment");

   CHECK(segments.stages[0].segment_count == 2,
         "closest hit: %u segments, want 2 (the opening and one resume)",
         segments.stages[0].segment_count);

   if (segments.stages[0].segment_count != 2)
      goto out;

   struct panvk_rt_segment *opening = &segments.stages[0].segments[0];
   struct panvk_rt_segment *resume = &segments.stages[0].segments[1];

   CHECK(opening->number == 2 && resume->number == 3,
         "closest hit: segment numbers %u and %u, want 2 and 3",
         opening->number, resume->number);

   /* 开头段：一次存返回项（恢复段的段号），rt.next 先置返回标记再置遍历段 */
   nir_validate_shader(opening->nir, "closest hit opening segment");
   check_segment_lowered(opening->nir, "closest hit opening");
   check_return_item(opening->nir, resume->number, true, "closest hit opening");

   nir_def *next_value = NULL;
   uint32_t next_segment = 0;

   CHECK(count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, &next_value) == 2,
         "closest hit opening: %u stores to %s, want 2",
         count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, NULL),
         PANVK_RT_NEXT_VAR);
   CHECK(def_const_u32(next_value, &next_segment) &&
            next_segment == PANVK_RT_SEGMENT_TRAVERSAL,
         "closest hit opening: the last %s is %u, want the traversal segment "
         "%u",
         PANVK_RT_NEXT_VAR, next_segment, PANVK_RT_SEGMENT_TRAVERSAL);

   /* 恢复段：弹掉一个帧大小 */
   nir_validate_shader(resume->nir, "closest hit resume segment");
   check_segment_lowered(resume->nir, "closest hit resume");
   check_frame_pop(resume->nir, "closest hit resume");

out:
   ralloc_free(mem_ctx);

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

/* 可调用：一次 execute_callable。段号按句柄查表，是选择链里的一项。 */
static void
test_callable_split(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_callable(), MESA_SHADER_CALLABLE),
   };
   struct panvk_rt_group groups[1] = {
      test_group(5, 0, VK_SHADER_UNUSED_KHR),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "callable: split reported no segment");

   CHECK(segments.stages[0].segment_count == 2,
         "callable: %u segments, want 2 (the opening and one resume)",
         segments.stages[0].segment_count);

   if (segments.stages[0].segment_count != 2)
      goto out;

   struct panvk_rt_segment *opening = &segments.stages[0].segments[0];
   struct panvk_rt_segment *resume = &segments.stages[0].segments[1];

   CHECK(opening->number == 2 && resume->number == 3,
         "callable: segment numbers %u and %u, want 2 and 3", opening->number,
         resume->number);
   CHECK(segments.entry_count == 1 && segments.entries[0].handle == 5 &&
            segments.entries[0].stage == MESA_SHADER_CALLABLE &&
            segments.entries[0].enter_segment == opening->number,
         "callable: the handle table does not point at segment %u",
         opening->number);

   nir_validate_shader(opening->nir, "callable opening segment");
   check_segment_lowered(opening->nir, "callable opening");
   check_return_item(opening->nir, resume->number, true, "callable opening");

   /* 可调用阶段的段号在运行时才知道：rt.next 的最后一次是选择链，链里有表项的
    * 段号与返回标记 */
   nir_def *next_value = NULL;

   CHECK(count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, &next_value) == 2,
         "callable opening: %u stores to %s, want 2",
         count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, NULL),
         PANVK_RT_NEXT_VAR);

   uint32_t folded = 0;
   uint32_t entry_segment = 0;
   uint32_t tail = 0;

   CHECK(!def_const_u32(next_value, &folded),
         "callable opening: the last %s is a constant, want the handle select "
         "chain",
         PANVK_RT_NEXT_VAR);
   CHECK(chain_consts(next_value, &entry_segment, &tail),
         "callable opening: the select chain is not the expected shape");
   CHECK(entry_segment == opening->number,
         "callable opening: the select chain gives segment %u, want %u",
         entry_segment, opening->number);
   CHECK(tail == PANVK_RT_SEGMENT_RETURN,
         "callable opening: the chain ends with %u, want the return marker %u",
         tail, PANVK_RT_SEGMENT_RETURN);

   nir_validate_shader(resume->nir, "callable resume segment");
   check_segment_lowered(resume->nir, "callable resume");
   check_frame_pop(resume->nir, "callable resume");

out:
   ralloc_free(mem_ctx);

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

/* 某个段里有没有一条 rt.next 的选择链给出 segment：命中对象执行的调用点按命中组
 * 句柄选最近命中的开头段，形状与 execute_callable 那一处相同。 */
static void
check_next_chain_has_segment(nir_shader *shader, uint32_t segment,
                             const char *what)
{
   bool found = false;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);

            if (deref == NULL || deref->deref_type != nir_deref_type_var ||
                deref->var->name == NULL ||
                strcmp(deref->var->name, PANVK_RT_NEXT_VAR) != 0)
               continue;

            uint32_t entry = 0;
            uint32_t tail = 0;

            if (chain_consts(intr->src[1].ssa, &entry, &tail) &&
                entry == segment)
               found = true;
         }
      }
   }

   CHECK(found, "%s: no %s select chain gives segment %u", what,
         PANVK_RT_NEXT_VAR, segment);
}

/* 最近命中里的命中对象：两条调用（先遍历、后执行），段数 3。
 *
 * 判：
 *   - 调用点表两条都认出来，对象在帧里的偏移大于命中属性区（最近命中的帧开头是
 *     32 字节的命中属性）、小于阶段栈大小；
 *   - 开头段：一次存返回项（第 1 个恢复段的段号），rt.dispatch 置 0（遍历不配色）、
 *     rt.next 先置返回标记再置遍历段；
 *   - 第 1 个恢复段（遍历之后、执行这条调用所在的一段）：弹帧之后按"栈指针 + 对象
 *     偏移"把遍历结果写进对象；执行这条调用把命中属性区指到被调一层的帧底（栈指针，
 *     不是立即数），并按命中组句柄选最近命中的开头段；
 *   - 第 2 个恢复段（执行之后）：弹掉一个帧大小；
 *   - 三段都通过 nir_validate_shader，没有残留的命中对象内建。 */
static void
test_closest_hit_hit_object_split(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_closest_hit_hit_object(), MESA_SHADER_CLOSEST_HIT),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, VK_SHADER_UNUSED_KHR, 0),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;
   const uint32_t hit_attrib_reserve =
      panvk_nir_rt_calls_hit_attrib_reserve(&pipeline);

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "hit object: split reported no segment");

   CHECK(segments.stages[0].segment_count == 3,
         "hit object: %u segments, want 3 (the opening and two resumes)",
         segments.stages[0].segment_count);

   if (segments.stages[0].segment_count != 3)
      goto out;

   struct panvk_rt_segment *opening = &segments.stages[0].segments[0];
   struct panvk_rt_segment *after_trace = &segments.stages[0].segments[1];
   struct panvk_rt_segment *after_execute = &segments.stages[0].segments[2];

   CHECK(opening->number == 2 && after_trace->number == 3 &&
            after_execute->number == 4,
         "hit object: segment numbers %u, %u and %u, want 2, 3 and 4",
         opening->number, after_trace->number, after_execute->number);

   /* 调用点表：两条命中对象调用按次序，对象偏移在命中属性区之后、阶段栈之内 */
   CHECK(segments.stages[0].call_count == 2,
         "hit object: %u call site(s), want 2",
         segments.stages[0].call_count);

   if (segments.stages[0].call_count == 2) {
      const struct panvk_rt_call_site *trace_site =
         &segments.stages[0].call_sites[0];
      const struct panvk_rt_call_site *exec_site =
         &segments.stages[0].call_sites[1];

      CHECK(trace_site->hit_object_trace && !trace_site->hit_object_execute,
            "hit object: the first call site is not a hit object trace");
      CHECK(exec_site->hit_object_execute && !exec_site->hit_object_trace,
            "hit object: the second call site is not a hit object execute");
      CHECK(trace_site->object_offset == exec_site->object_offset,
            "hit object: the two call sites see offsets %u and %u, want the "
            "same object",
            trace_site->object_offset, exec_site->object_offset);
      CHECK(trace_site->object_offset >= hit_attrib_reserve &&
               trace_site->object_offset < segments.stages[0].stack_size,
            "hit object: the object sits at %u, want it inside the frame "
            "(%u..%u)",
            trace_site->object_offset, hit_attrib_reserve,
            segments.stages[0].stack_size);
   }

   nir_validate_shader(opening->nir, "hit object opening segment");
   check_segment_lowered(opening->nir, "hit object opening");
   check_return_item(opening->nir, after_trace->number, true, "hit object opening");

   /* 开头段：rt.dispatch 置 0，rt.next 的最后一次是遍历段 */
   nir_def *dispatch_value = NULL;

   CHECK(count_stores_to_var(opening->nir, PANVK_RT_DISPATCH_VAR,
                             &dispatch_value) == 1,
         "hit object opening: %u stores to %s, want 1",
         count_stores_to_var(opening->nir, PANVK_RT_DISPATCH_VAR, NULL),
         PANVK_RT_DISPATCH_VAR);

   uint32_t dispatch = 1;

   CHECK(def_const_u32(dispatch_value, &dispatch) && dispatch == 0,
         "hit object opening: %s is %u, want 0 (the traversal does not run a "
         "hit shader)",
         PANVK_RT_DISPATCH_VAR, dispatch);

   nir_def *next_value = NULL;
   uint32_t next_segment = 0;

   CHECK(count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, &next_value) == 2,
         "hit object opening: %u stores to %s, want 2",
         count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, NULL),
         PANVK_RT_NEXT_VAR);
   CHECK(def_const_u32(next_value, &next_segment) &&
            next_segment == PANVK_RT_SEGMENT_TRAVERSAL,
         "hit object opening: the last %s is %u, want the traversal segment %u",
         PANVK_RT_NEXT_VAR, next_segment, PANVK_RT_SEGMENT_TRAVERSAL);

   /* 第 1 个恢复段：弹帧之后按栈指针加对象偏移写回对象，随后是执行那条调用 */
   nir_validate_shader(after_trace->nir, "hit object trace resume segment");
   check_segment_lowered(after_trace->nir, "hit object trace resume");

   unsigned object_stores = 0;
   const uint32_t object_offset =
      find_stack_object_store(after_trace->nir, &object_stores);

   CHECK(object_stores > 0,
         "hit object trace resume: no store through the stack pointer, the "
         "traversal result is not written into the hit object");
   CHECK(object_offset >= hit_attrib_reserve &&
            object_offset < segments.stages[0].stack_size,
         "hit object trace resume: the object is written at %u, want it inside "
         "the frame (from %u)",
         object_offset, hit_attrib_reserve);

   /* 执行那条调用：命中属性区指到被调一层的帧底，并按命中组句柄选段 */
   nir_def *hit_attrib_base = NULL;

   CHECK(count_stores_to_var(after_trace->nir, PANVK_RT_HIT_ATTRIB_BASE_VAR,
                             &hit_attrib_base) == 1,
         "hit object execute: %u stores to %s, want 1",
         count_stores_to_var(after_trace->nir,
                             PANVK_RT_HIT_ATTRIB_BASE_VAR, NULL),
         PANVK_RT_HIT_ATTRIB_BASE_VAR);

   uint32_t folded = 0;

   CHECK(!def_const_u32(hit_attrib_base, &folded),
         "hit object execute: %s is a constant, want the frame base",
         PANVK_RT_HIT_ATTRIB_BASE_VAR);
   check_next_chain_has_segment(after_trace->nir, opening->number,
                                "hit object execute");

   /* 第 2 个恢复段：弹掉一个帧大小 */
   nir_validate_shader(after_execute->nir, "hit object execute resume segment");
   check_segment_lowered(after_execute->nir, "hit object execute resume");
   check_frame_pop(after_execute->nir, "hit object execute resume");

   printf("hit object: %u segment(s), object at %u of %u byte(s) of stage "
          "stack\n",
          segments.stages[0].segment_count, object_offset,
          segments.stages[0].stack_size);

out:
   ralloc_free(mem_ctx);

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

/* 融合的命中对象：两条调用合成一条普通 trace_ray 之后，切分只看见一个调用点，
 * 对象不再跨调用点存活。恢复段因此只弹帧、不写对象，阶段的栈大小里没有对象那一块
 * （见 panvk_nir_rt_calls.c 的 panvk_rt_calls_fuse_hit_object_calls）。 */
static void
test_closest_hit_hit_object_fused_split(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_closest_hit_hit_object_fused(),
                 MESA_SHADER_CLOSEST_HIT),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, VK_SHADER_UNUSED_KHR, 0),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "hit object fused: split reported no segment");

   CHECK(segments.stages[0].segment_count == 2,
         "hit object fused: %u segments, want 2 (the opening and one resume)",
         segments.stages[0].segment_count);

   if (segments.stages[0].segment_count != 2)
      goto out;

   struct panvk_rt_segment *opening = &segments.stages[0].segments[0];
   struct panvk_rt_segment *after = &segments.stages[0].segments[1];

   CHECK(opening->number == 2 && after->number == 3,
         "hit object fused: segment numbers %u and %u, want 2 and 3",
         opening->number, after->number);

   /* 一个调用点，既不是命中对象的 trace 也不是 execute：它就是一条普通 trace_ray */
   CHECK(segments.stages[0].call_count == 1,
         "hit object fused: %u call site(s), want 1",
         segments.stages[0].call_count);

   if (segments.stages[0].call_count == 1) {
      const struct panvk_rt_call_site *site = &segments.stages[0].call_sites[0];

      CHECK(!site->hit_object_trace && !site->hit_object_execute,
            "hit object fused: the call site is still a hit object call (trace %d, "
            "execute %d)",
            site->hit_object_trace, site->hit_object_execute);
      CHECK(site->object_offset == 0,
            "hit object fused: the call site still names an object at %u",
            site->object_offset);
   }

   nir_validate_shader(opening->nir, "hit object fused opening segment");
   check_segment_lowered(opening->nir, "hit object fused opening");
   check_return_item(opening->nir, after->number, false, "hit object fused opening");

   /* 融合的 trace 在遍历趟里就着色（rt.dispatch 置真，与普通 trace_ray 相同） */
   nir_def *dispatch_value = NULL;
   uint32_t dispatch = 0;

   CHECK(count_stores_to_var(opening->nir, PANVK_RT_DISPATCH_VAR,
                             &dispatch_value) == 1,
         "hit object fused opening: %u stores to %s, want 1",
         count_stores_to_var(opening->nir, PANVK_RT_DISPATCH_VAR, NULL),
         PANVK_RT_DISPATCH_VAR);
   CHECK(def_const_u32(dispatch_value, &dispatch) && dispatch == 1,
         "hit object fused opening: %s is %u, want 1 (the traversal runs the hit "
         "shader)",
         PANVK_RT_DISPATCH_VAR, dispatch);

   nir_def *next_value = NULL;
   uint32_t next_segment = 0;

   CHECK(count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, &next_value) == 2,
         "hit object fused opening: %u stores to %s, want 2",
         count_stores_to_var(opening->nir, PANVK_RT_NEXT_VAR, NULL),
         PANVK_RT_NEXT_VAR);
   CHECK(def_const_u32(next_value, &next_segment) &&
            next_segment == PANVK_RT_SEGMENT_TRAVERSAL,
         "hit object fused opening: the last %s is %u, want the traversal segment %u",
         PANVK_RT_NEXT_VAR, next_segment, PANVK_RT_SEGMENT_TRAVERSAL);

   /* 恢复段只弹帧：没有按栈指针写对象的字段，也没有把命中属性区指到被调一层 */
   nir_validate_shader(after->nir, "hit object fused resume segment");
   check_segment_lowered(after->nir, "hit object fused resume");
   check_frame_pop(after->nir, "hit object fused resume");

   unsigned object_stores = 0;
   const uint32_t object_offset = find_stack_object_store(after->nir, &object_stores);

   CHECK(object_stores == 0,
         "hit object fused resume: %u store(s) through the stack pointer at %u, "
         "want none (the fused object does not live in the frame)",
         object_stores, object_offset);
   CHECK(count_stores_to_var(after->nir, PANVK_RT_HIT_ATTRIB_BASE_VAR, NULL) == 0,
         "hit object fused resume: %u stores to %s, want none (the traversal "
         "writes the attributes itself)",
         count_stores_to_var(after->nir, PANVK_RT_HIT_ATTRIB_BASE_VAR, NULL),
         PANVK_RT_HIT_ATTRIB_BASE_VAR);

   printf("hit object fused: %u segment(s), stage stack %u byte(s)\n",
          segments.stages[0].segment_count, segments.stages[0].stack_size);

out:
   ralloc_free(mem_ctx);

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

/* 两条调用之间读了对象：对象不能融合，仍按两条调用切，恢复段照旧把遍历结果写进
 * 对象、execute 照旧把属性区指到被调一层。 */
static void
test_closest_hit_hit_object_read_between_split(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_closest_hit_hit_object_read_between(),
                 MESA_SHADER_CLOSEST_HIT),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, VK_SHADER_UNUSED_KHR, 0),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "hit object read: split reported no segment");

   CHECK(segments.stages[0].segment_count == 3,
         "hit object read: %u segments, want 3 (the opening and two resumes)",
         segments.stages[0].segment_count);
   CHECK(segments.stages[0].call_count == 2,
         "hit object read: %u call site(s), want 2 (the object is read in between)",
         segments.stages[0].call_count);

   if (segments.stages[0].call_count == 2 &&
       segments.stages[0].segment_count == 3) {
      const struct panvk_rt_call_site *trace_site =
         &segments.stages[0].call_sites[0];

      CHECK(trace_site->hit_object_trace && !trace_site->hit_object_execute,
            "hit object read: the first call site is not a hit object trace");
      CHECK(trace_site->object_offset != 0,
            "hit object read: the trace call site names no object");

      unsigned object_stores = 0;
      const uint32_t object_offset = find_stack_object_store(
         segments.stages[0].segments[1].nir, &object_stores);

      CHECK(object_stores > 0 && object_offset == trace_site->object_offset,
            "hit object read: the resume writes the object at %u (%u store(s)), "
            "want the call site's object at %u",
            object_offset, object_stores, trace_site->object_offset);
   }

   printf("hit object read: %u segment(s), stage stack %u byte(s)\n",
          segments.stages[0].segment_count, segments.stages[0].stack_size);

   ralloc_free(mem_ctx);

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

/* 被调者的载荷基址：被调段写进 rt_payload_base 的是调用点的载荷操作数减去本调用点
 * 压下的帧与返回项，即相对被调一层帧底的偏移（与 RADV 的 vars->arg = src - size -
 * 16 相同，见 panvk_nir_rt_calls.h 的栈约定）。三例的阶段都只有一个调用点，阶段的
 * 栈大小因此就是"帧大小 + 16"。两例的载荷操作数是立即数（存下的值必须恰好是它减
 * 阶段栈大小），一例是真实形状的 cast 解引用（存下的值是"某个值减阶段栈大小"）。 */
static void
test_payload_base_callee_offset(void)
{
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);

   /* trace_ray：载荷操作数是立即数 0x1234 */
   {
      nir_builder b;
      struct test_stage s;

      test_stage_begin(MESA_SHADER_RAYGEN, "rtc.raygen.payload_imm", &b, &s);
      test_emit_trace_ray(&b, nir_imm_int(&b, 0x1234));
      test_store_payload_after_call(&b, &s);

      struct panvk_rt_stage stages[1] = {
         test_stage(s.nir, MESA_SHADER_RAYGEN),
      };
      struct panvk_rt_group groups[1] = {
         test_group(1, 0, VK_SHADER_UNUSED_KHR),
      };
      struct panvk_rt_pipeline pipeline = {
         .group_count = 1,
         .groups = groups,
         .stage_count = 1,
         .stages = stages,
      };
      struct panvk_rt_segments segments;

      CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
            "payload trace_ray: split reported no segment");

      if (segments.stages[0].segment_count >= 1) {
         unsigned stores = 0;
         nir_def *value =
            payload_base_store(segments.stages[0].segments[0].nir, &stores);
         uint32_t got = 0;

         CHECK(stores == 1, "payload trace_ray: %u stores to %s, want 1", stores,
               PANVK_RT_PAYLOAD_BASE_VAR);
         const uint32_t stack = segments.stages[0].stack_size;

         CHECK(stack >= 2 * PANVK_RT_STACK_ALIGNMENT &&
                  stack % PANVK_RT_STACK_ALIGNMENT == 0,
               "payload trace_ray: stage stack size %u, want a multiple of %u "
               "of at least one frame slot and the return item",
               stack, PANVK_RT_STACK_ALIGNMENT);
         CHECK(def_const_eval_u32(value, &got) && got == 0x1234u - stack,
               "payload trace_ray: the callee's payload base is 0x%x, want the "
               "call operand 0x1234 minus the frame and the return item "
               "(0x%x)",
               got, 0x1234u - stack);
      } else {
         CHECK(false, "payload trace_ray: no opening segment");
      }

      ralloc_free(s.nir);
   }

   /* execute_callable：载荷操作数是立即数 0x5678 */
   {
      nir_builder b;
      struct test_stage s;

      test_stage_begin(MESA_SHADER_CALLABLE, "rtc.callable.payload_imm", &b, &s);
      test_emit_execute_callable(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 0x5678));
      test_store_payload_after_call(&b, &s);

      struct panvk_rt_stage stages[1] = {
         test_stage(s.nir, MESA_SHADER_CALLABLE),
      };
      struct panvk_rt_group groups[1] = {
         test_group(1, 0, VK_SHADER_UNUSED_KHR),
      };
      struct panvk_rt_pipeline pipeline = {
         .group_count = 1,
         .groups = groups,
         .stage_count = 1,
         .stages = stages,
      };
      struct panvk_rt_segments segments;

      CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
            "payload callable: split reported no segment");

      if (segments.stages[0].segment_count >= 1) {
         unsigned stores = 0;
         nir_def *value =
            payload_base_store(segments.stages[0].segments[0].nir, &stores);
         uint32_t got = 0;

         CHECK(stores == 1, "payload callable: %u stores to %s, want 1", stores,
               PANVK_RT_PAYLOAD_BASE_VAR);
         const uint32_t stack = segments.stages[0].stack_size;

         CHECK(stack >= 2 * PANVK_RT_STACK_ALIGNMENT &&
                  stack % PANVK_RT_STACK_ALIGNMENT == 0,
               "payload callable: stage stack size %u, want a multiple of %u "
               "of at least one frame slot and the return item",
               stack, PANVK_RT_STACK_ALIGNMENT);
         CHECK(def_const_eval_u32(value, &got) && got == 0x5678u - stack,
               "payload callable: the callee's payload base is 0x%x, want the "
               "call operand 0x5678 minus the frame and the return item "
               "(0x%x)",
               got, 0x5678u - stack);
      } else {
         CHECK(false, "payload callable: no opening segment");
      }

      ralloc_free(s.nir);
   }

   /* 真实形状：载荷操作数是 cast 解引用（基址变量加偏移），降成偏移之后减去帧与
    * 返回项。 */
   {
      struct panvk_rt_stage stages[1] = {
         test_stage(test_build_closest_hit(), MESA_SHADER_CLOSEST_HIT),
      };
      struct panvk_rt_group groups[1] = {
         test_group(2, VK_SHADER_UNUSED_KHR, 0),
      };
      struct panvk_rt_pipeline pipeline = {
         .group_count = 1,
         .groups = groups,
         .stage_count = 1,
         .stages = stages,
      };
      struct panvk_rt_segments segments;

      CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
            "payload deref: split reported no segment");

      if (segments.stages[0].segment_count >= 1) {
         unsigned stores = 0;
         nir_def *value =
            payload_base_store(segments.stages[0].segments[0].nir, &stores);
         int32_t addend = 0;

         CHECK(stores == 1, "payload deref: %u stores to %s, want 1", stores,
               PANVK_RT_PAYLOAD_BASE_VAR);
         const uint32_t stack = segments.stages[0].stack_size;

         CHECK(value != NULL && def_is_add_const(value, &addend) &&
                  addend == -(int32_t)stack,
               "payload deref: the callee's payload base is not the call "
               "operand minus the stage stack size %u (addend %d)",
               stack, addend);
      } else {
         CHECK(false, "payload deref: no opening segment");
      }

      ralloc_free(stages[0].nir);
   }

   ralloc_free(mem_ctx);
}

/* 零组：光线生成组的句柄为 0 时查表得到返回标记，入口把它归 0，循环第一趟就退出。
 * 判入口交给循环顶上 rt.next 的那个 phi 的来源：入口那一条（不在循环体内的来源）
 * 必须是立即数 0。 */
static void
test_zero_group_entry(void)
{
   struct test_pipeline p;
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   test_pipeline_init(&p, false);

   /* 光线生成组的句柄置 0：组句柄表里不登记它，入口按句柄查不到开头段 */
   p.groups[0].handle = 0;

   CHECK(panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments),
         "zero group: split reported no segment");

   p.pipeline.segments = segments;

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&p.pipeline, 2, false);
   uint32_t scratch_size = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(
      &p.pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      capacity, &scratch_size);

   CHECK(loop != NULL, "zero group: no shader was generated");

   if (loop != NULL) {
      nir_validate_shader(loop, "zero group dispatch loop");

      nir_loop *dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
      nir_phi_instr *phi = dispatch != NULL ? find_next_phi(dispatch) : NULL;
      nir_def *entry = NULL;

      CHECK(dispatch != NULL, "zero group: no dispatch loop");
      CHECK(phi != NULL, "zero group: no phi for %s at the loop head",
            PANVK_RT_NEXT_VAR);

      if (phi != NULL) {
         nir_foreach_phi_src(src, phi) {
            if (!block_within_loop(src->pred, dispatch))
               entry = src->src.ssa;
         }

         uint32_t value = 0;

         CHECK(entry != NULL, "zero group: no phi source entering the loop");
         CHECK(entry != NULL && def_const_eval_u32(entry, &value) &&
                  value == PANVK_RT_SEGMENT_EXIT,
               "zero group: the entry %s is not 0; a zero group must exit the "
               "dispatch loop on the first pass (a segment lookup that misses "
               "gives the return marker %u, which matches no segment)",
               PANVK_RT_NEXT_VAR, PANVK_RT_SEGMENT_RETURN);
      }

      ralloc_free(loop);
   }

   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* 调度循环：四个阶段共七段（光线生成与最近命中各一次调用、未命中一次、可调用一次
 * 调用）的整份着色器。
 *
 * 判：
 *   - 通过 nir_validate_shader；没有残留的光追指令（trace_ray、execute_callable、
 *     rt_trace_ray、rt_execute_callable、rt_resume、terminate_ray、
 *     ignore_ray_intersection、report_ray_intersection、load_stack、store_stack 与
 *     halt），没有位域 ALU（含 nir_op_ubitfield_extract）与 *_amd 指令；
 *   - 循环：不在别的循环里的恰好 1 个（调度循环），全部循环多于它——遍历自身的循环
 *     嵌在调度循环里，按嵌套计，不按这一项计；
 *   - 段的分派：每一个段号（2 起到最后一段）各有一条与立即数比较；
 *   - 返回项的读取：遍历段 1 次，其余每个不是光线生成的段各 1 次；
 *   - 同名变量：rt_payload_base 与 rt_hit_attrib_base 各只有 1 个变量。段里有两份
 *     同名变量（阶段自己的与切分时又建的一份），按名字全部映射到外层的同一份之后
 *     才会只剩 1 个；漏映射一份就会多出来，调用方与被调段读的就不是同一个变量。 */
static void
test_dispatch_loop(void)
{
   struct test_pipeline p;
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   /* 可调用阶段发一次调用，好让它的段末也走返回处置 */
   test_pipeline_init(&p, true);

   CHECK(panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments),
         "dispatch loop: split reported no segment");

   p.pipeline.segments = segments;

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&p.pipeline, 2, false);
   uint32_t scratch_size = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(
      &p.pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      capacity, &scratch_size);

   CHECK(loop != NULL, "dispatch loop: no shader was generated");
   if (loop == NULL)
      goto out;

   nir_validate_shader(loop, "dispatch loop");

   static const struct {
      nir_intrinsic_op op;
      const char *name;
   } gone[] = {
      { nir_intrinsic_trace_ray, "trace_ray" },
      { nir_intrinsic_execute_callable, "execute_callable" },
      { nir_intrinsic_rt_trace_ray, "rt_trace_ray" },
      { nir_intrinsic_rt_execute_callable, "rt_execute_callable" },
      { nir_intrinsic_rt_resume, "rt_resume" },
      { nir_intrinsic_terminate_ray, "terminate_ray" },
      { nir_intrinsic_ignore_ray_intersection, "ignore_ray_intersection" },
      { nir_intrinsic_report_ray_intersection, "report_ray_intersection" },
      { nir_intrinsic_load_stack, "load_stack" },
      { nir_intrinsic_store_stack, "store_stack" },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(gone); i++)
      CHECK(count_intrinsics(loop, gone[i].op) == 0,
            "dispatch loop: %s left (%u)", gone[i].name,
            count_intrinsics(loop, gone[i].op));

   CHECK(count_halts(loop) == 0, "dispatch loop: halt left (%u)",
         count_halts(loop));
   CHECK(count_bitfield_alu(loop) == 0,
         "dispatch loop: bitfield ALU op left (%u)", count_bitfield_alu(loop));
   CHECK(count_intrinsics_with_suffix(loop, "_amd") == 0,
         "dispatch loop: *_amd intrinsic left (%u)",
         count_intrinsics_with_suffix(loop, "_amd"));

   /* 循环：调度循环只有一个（不在别的循环里），遍历的循环嵌在它里面 */
   CHECK(count_outer_loops(loop) == 1,
         "dispatch loop: %u loops outside other loops, want 1",
         count_outer_loops(loop));
   CHECK(count_loops(loop) > count_outer_loops(loop),
         "dispatch loop: %u loops in total; the traversal loop is missing",
         count_loops(loop));

   /* 分派链在进入时先按"没有任何段命中"置 0：分派区的第一个块的第一条指令是常量
    * 0，且它被某个 phi 收下（下一趟的段号）。任何不在 {0, 1, 2 到最后一段} 里的值
    * 因此都在本趟结束时归 0，循环必然退出。 */
   {
      nir_loop *dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
      nir_block *region =
         dispatch != NULL ? find_dispatch_region(dispatch) : NULL;
      nir_instr *first = region != NULL ? nir_block_first_instr(region) : NULL;
      nir_def *value = NULL;
      uint32_t zero = 0xffffffff;

      CHECK(region != NULL, "dispatch loop: no dispatch region");
      CHECK(first != NULL, "dispatch loop: the dispatch region is empty");

      if (first != NULL && first->type == nir_instr_type_load_const)
         value = &nir_instr_as_load_const(first)->def;

      CHECK(value != NULL && def_const_u32(value, &zero) &&
               zero == PANVK_RT_SEGMENT_EXIT,
            "dispatch loop: the dispatch region does not start by clearing "
            "%s to 0, so a segment number outside the stage table would not "
            "leave the loop",
            PANVK_RT_NEXT_VAR);
      CHECK(value != NULL && def_feeds_phi(loop, value),
            "dispatch loop: the 0 written before the segment dispatch does "
            "not reach the merge of the dispatch chain");
   }

   /* 段号的分派：2 起到最后一段各一条比较 */
   for (uint32_t number = PANVK_RT_SEGMENT_FIRST;
        number < segments.next_segment; number++)
      CHECK(count_dispatch_compares(loop, number) == 1,
            "dispatch loop: segment %u has %u dispatch comparisons, want 1",
            number, count_dispatch_compares(loop, number));

   /* 两张分派表：第一相的表（遍历段那个 if 的 else 支）里只有不从调用点回来的开头段，
    * 即光线生成与可调用的开头段；最近命中与未命中的开头段以及**所有**恢复段都在同趟续
    * 跑相（循环体里直接嵌套的循环）里。
    *
    * 这一条是"一次 trace_ray 的趟数从 2 降到 1"的判据：遍历段与它选出的进入段、以及随
    * 后展开链上每一层的恢复段都在同一趟里跑完。若恢复段落回第一相的表，它就又独占一趟，
    * 趟数回到 2×trav+2；若进入段落回第一相的表，回到 3×trav+2。 */
   {
      nir_loop *dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
      nir_if *trav = dispatch != NULL ? find_traversal_if(dispatch) : NULL;
      nir_loop *same =
         dispatch != NULL ? find_same_trip_loop(dispatch) : NULL;
      unsigned same_trip_segments = 0;
      unsigned table_segments = 0;

      CHECK(trav != NULL,
            "dispatch loop: no traversal-segment if in the loop body");
      CHECK(same != NULL,
            "dispatch loop: the loop body has no directly nested loop, so there "
            "is no same-trip phase and every resume segment (plus every "
            "closest-hit/miss entry segment) takes a trip of its own");

      for (unsigned i = 0; trav != NULL && i < segments.stage_count; i++) {
         const struct panvk_rt_stage_segments *stage = &segments.stages[i];

         for (unsigned j = 0; j < stage->segment_count; j++) {
            const uint32_t number = stage->segments[j].number;
            const unsigned in_table =
               count_dispatch_compares_in(&trav->else_list, number);
            const unsigned in_same =
               same != NULL ? count_dispatch_compares_in(&same->body, number)
                            : 0;
            const unsigned in_body =
               count_dispatch_compares_in(&dispatch->body, number);

            /* 恢复段（j != 0）一律在同趟续跑相里；开头段只有最近命中与未命中的在
             * 那里（它们由遍历段或命中对象的 execute 在同一趟里跳进），光线生成与
             * 可调用的开头段仍走第一相。 */
            const bool resume = j != 0;
            const bool entering = !resume &&
                                  (stage->kind == MESA_SHADER_CLOSEST_HIT ||
                                   stage->kind == MESA_SHADER_MISS);

            CHECK(in_body == 1,
                  "dispatch loop: segment %u has %u comparisons in the loop "
                  "body, want 1 (each segment is inlined once)",
                  number, in_body);

            if (resume || entering) {
               same_trip_segments++;
               CHECK(in_table == 0,
                     "dispatch loop: segment %u (stage %u, kind %u, %s) is still "
                     "in the first-phase dispatch table, so it gets a trip of "
                     "its own",
                     number, i, (unsigned)stage->kind,
                     resume ? "a resume segment" : "an entry segment");
               CHECK(in_same == 1,
                     "dispatch loop: segment %u (stage %u) has %u comparisons in "
                     "the same-trip loop, want 1",
                     number, i, in_same);
            } else {
               table_segments++;
               CHECK(in_table == 1,
                     "dispatch loop: segment %u (stage %u) has %u comparisons "
                     "in the first-phase dispatch table, want 1",
                     number, i, in_table);
               CHECK(in_same == 0,
                     "dispatch loop: segment %u (stage %u) is dispatched inside "
                     "the same-trip loop, but it is entered from the entry "
                     "point, not from a call site",
                     number, i);
            }
         }
      }

      CHECK(same_trip_segments > 0,
            "dispatch loop: the pipeline has no closest-hit or miss entry "
            "segment, so the same-trip dispatch was not exercised");
      CHECK(table_segments > 0,
            "dispatch loop: the first-phase dispatch table is empty");
   }

   /* 两张表的次序与分区（含"段号不会在趟边界上残留"） */
   check_dispatch_tables(loop, &segments, "dispatch loop");

   /* 返回项：遍历段 1 次，其余每个不是光线生成的段 1 次 */
   unsigned want_reads = 1;

   for (unsigned i = 0; i < segments.stage_count; i++) {
      if (segments.stages[i].kind != MESA_SHADER_RAYGEN)
         want_reads += segments.stages[i].segment_count;
   }

   CHECK(count_return_reads(loop) == want_reads,
         "dispatch loop: %u return item reads, want %u",
         count_return_reads(loop), want_reads);

   /* 同名变量各一份 */
   CHECK(count_vars_named(loop, PANVK_RT_PAYLOAD_BASE_VAR) == 1,
         "dispatch loop: %u variables named %s, want 1",
         count_vars_named(loop, PANVK_RT_PAYLOAD_BASE_VAR),
         PANVK_RT_PAYLOAD_BASE_VAR);
   CHECK(count_vars_named(loop, PANVK_RT_HIT_ATTRIB_BASE_VAR) == 1,
         "dispatch loop: %u variables named %s, want 1",
         count_vars_named(loop, PANVK_RT_HIT_ATTRIB_BASE_VAR),
         PANVK_RT_HIT_ATTRIB_BASE_VAR);
   CHECK(count_vars_named(loop, PANVK_RT_NEXT_VAR) == 1,
         "dispatch loop: %u variables named %s, want 1",
         count_vars_named(loop, PANVK_RT_NEXT_VAR), PANVK_RT_NEXT_VAR);
   CHECK(count_vars_named(loop, PANVK_RT_STACK_PTR_VAR) == 1,
         "dispatch loop: %u variables named %s, want 1",
         count_vars_named(loop, PANVK_RT_STACK_PTR_VAR),
         PANVK_RT_STACK_PTR_VAR);
   CHECK(count_vars_named(loop, PANVK_RT_DISPATCH_VAR) == 1,
         "dispatch loop: %u variables named %s, want 1",
         count_vars_named(loop, PANVK_RT_DISPATCH_VAR),
         PANVK_RT_DISPATCH_VAR);

   /* 暂存区：开头是栈（容量 capacity），着色器自己的静态变量排在其后；生成函数
    * 交回的总量就是着色器声明的暂存区大小。 */
   CHECK(capacity >= 2 * PANVK_RT_STACK_ALIGNMENT,
         "dispatch loop: stack capacity %u, want at least a frame slot and a "
         "return item",
         capacity);
   CHECK(scratch_size > capacity && loop->scratch_size == scratch_size,
         "dispatch loop: scratch size %u (shader declares %u), want more than "
         "the %u-byte stack and the same in both",
         scratch_size, loop->scratch_size, capacity);

   /* 栈指针与两个基址的初值：都是立即数 0。栈在着色器声明的暂存区开头，预处理只给
    * 声明的范围分配存储（panvk_rt_stack.h 的文件头），栈的起点因此不能是运行时的
    * 值。 */
   {
      nir_loop *dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
      unsigned bases = 0;
      unsigned non_zero = 0;

      if (dispatch != NULL)
         count_scratch_base_phis(loop, dispatch, &bases, &non_zero);

      CHECK(dispatch != NULL && bases >= 1 && non_zero == 0,
            "dispatch loop: %u phi(s) at the loop head offset scratch "
            "accesses, %u of them enter the loop with a value other than 0; "
            "want at least 1 (the stack pointer) and all starting at 0",
            bases, non_zero);
   }

   ralloc_free(loop);

out:
   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* 只含遍历回调的着色器（不做 build_loop 收尾的变量降 SSA），用来观察任意命中
 * 段内联时写进 rt.accept / rt.terminate 的那几处。 */
static nir_shader *
test_build_traversal_shader(const struct panvk_rt_pipeline *pipeline,
                            const struct panvk_rt_compile_options *opts,
                            const char *name)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH), "%s",
      name);

   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   struct panvk_nir_rt_state state;
   panvk_nir_rt_state_init(b.shader, &state);

   const struct panvk_nir_rt_trace_opts trace_opts = {
      .pipeline = pipeline,
      .compile = opts,
      .state = &state,
      .flags = 0,
   };

   panvk_nir_rt_trace_ray_traverse_args(
      &b, &trace_opts, nir_imm_int64(&b, 0x1000), nir_imm_int(&b, 0),
      nir_imm_int(&b, 0xff), nir_imm_vec3(&b, 0.0f, 0.0f, 0.0f),
      nir_imm_float(&b, 0.0f), nir_imm_vec3(&b, 0.0f, 0.0f, 1.0f));

   return b.shader;
}

/* 段末结束指令的循环路径覆盖：任意命中与最近命中各含一处 terminate_ray 与
 * ignore_ray_intersection（if 的两个分支，两条都可执行）。任意命中不切段，内联进
 * 遍历回调时由 panvk_nir_rt_pipeline.c 的 panvk_rt_lower_stage_instr 降；最近命中
 * 被切段，段里的那两条由 panvk_rt_calls_inline_segment 调
 * panvk_rt_calls_lower_end_instr 降。两者都变成对固定名状态变量的写：
 *   - ignore_ray_intersection → rt.accept = 假，随后从本阶段返回；
 *   - terminate_ray          → rt.accept = 真、rt.terminate = 真，随后返回。
 *
 * 判据分两层：
 *   - 调度循环：最近命中段切分之后确实含这两条指令（各 1）、它的段号也确实在循环
 *     的分派表里，然后整份着色器里不再有 terminate_ray 与 ignore_ray_intersection。
 *     build_loop 收尾把状态变量降成 SSA，那几处写不再以 store 形式存在，所以这一层
 *     只看指令消失；
 *   - 只含遍历回调的着色器（不做变量降 SSA）：带任意命中组与不带的两份做差，带组的
 *     多出一次 rt.accept = 假（ignore）、一次 rt.accept = 真与一次 rt.terminate = 真
 *     （terminate）。遍历自身的回调也写 accept 与 terminate，因此必须用差。
 *
 * 打红条件：把 panvk_rt_calls_lower_end_instr 改成直接返回假（不替换）时，最近命中
 * 段里的两条指令原样留在调度循环里，两条"消失"断言失败。任意命中那一份由遍历回调
 * 内联降，不受这个变异影响，因此红的是段内联这一路。 */
static void
test_loop_end_instr_lowered(void)
{
   struct panvk_rt_stage stages[4] = {
      test_stage(test_build_raygen(), MESA_SHADER_RAYGEN),
      test_stage(test_build_end_instr_closest_hit(), MESA_SHADER_CLOSEST_HIT),
      test_stage(test_build_miss(), MESA_SHADER_MISS),
      test_stage(test_build_end_instr_any_hit(), MESA_SHADER_ANY_HIT),
   };
   struct panvk_rt_group groups[2] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR),
      test_group(2, 2, 1),
   };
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   /* 组 2 带任意命中阶段 3：命中该组时遍历回调内联任意命中，另一条路把它降掉 */
   groups[1].any_hit = 3;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "end instr: split reported no segment");

   pipeline.segments = segments;

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&pipeline, 2, false);
   uint32_t scratch_size = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      capacity, &scratch_size);

   CHECK(loop != NULL, "end instr: no shader was generated");
   if (loop == NULL)
      goto out;

   nir_validate_shader(loop, "end instr dispatch loop");

   /* 最近命中段里原来确实有两条结束指令（各 1），它也确实在调度循环的分派表里：
    * 下面的"消失"断言因此不是"这一段没被内联"造成的空集。 */
   CHECK(segments.stages[1].segment_count == 1,
         "end instr: the closest-hit stage has %u segments, want 1",
         segments.stages[1].segment_count);

   unsigned segment_end_before = 0;

   if (segments.stages[1].segment_count >= 1) {
      nir_shader *segment = segments.stages[1].segments[0].nir;

      segment_end_before =
         count_intrinsics(segment, nir_intrinsic_terminate_ray) +
         count_intrinsics(segment, nir_intrinsic_ignore_ray_intersection);
   }

   CHECK(segment_end_before == 2,
         "end instr: the closest-hit segment has %u end instructions before "
         "inlining, want 2 (terminate_ray and ignore_ray_intersection)",
         segment_end_before);
   CHECK(count_dispatch_compares(loop, segments.stages[1].first_segment) == 1,
         "end instr: the closest-hit segment %u has %u dispatch comparisons, "
         "want 1 (its body must be inlined into the loop)",
         segments.stages[1].first_segment,
         count_dispatch_compares(loop, segments.stages[1].first_segment));

   const unsigned terminate_left =
      count_intrinsics(loop, nir_intrinsic_terminate_ray);
   const unsigned ignore_left =
      count_intrinsics(loop, nir_intrinsic_ignore_ray_intersection);

   printf("end instr: terminate_ray=%u ignore_ray_intersection=%u "
          "segment_end_before=%u\n",
          terminate_left, ignore_left, segment_end_before);

   CHECK(terminate_left == 0,
         "end instr: %u terminate_ray left; panvk_rt_calls_lower_end_instr must "
         "replace the closest-hit segment's copy (the any-hit copy is lowered "
         "when the traversal callback inlines it)",
         terminate_left);
   CHECK(ignore_left == 0,
         "end instr: %u ignore_ray_intersection left; "
         "panvk_rt_calls_lower_end_instr must replace the closest-hit segment's "
         "copy (the any-hit copy is lowered when the traversal callback inlines "
         "it)",
         ignore_left);

   /* 结束指令降成的 rt.accept / rt.terminate 写在 build_loop 收尾的
    * nir_lower_vars_to_ssa 之后不再以 store 形式存在。另建一份只含遍历回调的着色器
    * （它不做这一步收尾），以"带任意命中组"与"不带任意命中组"两份的差核对任意命中
    * 那两路写：ignore 多写一次 rt.accept = 假，terminate 多写一次 rt.accept = 真与
    * rt.terminate = 真。遍历自身的回调也会写 accept（命中候选置真、拒绝置假）与
    * terminate，因此必须用差而不是绝对值。 */
   {
      groups[1].any_hit = VK_SHADER_UNUSED_KHR;

      nir_shader *base = test_build_traversal_shader(
         &pipeline, &opts, "rtc.ahit.end.without_any_hit");
      const unsigned base_false =
         count_var_stores_const(base, "rt.accept", false);
      const unsigned base_true =
         count_var_stores_const(base, "rt.accept", true);
      const unsigned base_term =
         count_var_stores_const(base, "rt.terminate", true);

      groups[1].any_hit = 3;

      nir_shader *ahit = test_build_traversal_shader(
         &pipeline, &opts, "rtc.ahit.end.with_any_hit");
      const unsigned ahit_terminate =
         count_intrinsics(ahit, nir_intrinsic_terminate_ray);
      const unsigned ahit_ignore =
         count_intrinsics(ahit, nir_intrinsic_ignore_ray_intersection);
      const unsigned ahit_false =
         count_var_stores_const(ahit, "rt.accept", false);
      const unsigned ahit_true =
         count_var_stores_const(ahit, "rt.accept", true);
      const unsigned ahit_term =
         count_var_stores_const(ahit, "rt.terminate", true);

      printf("end instr traversal: terminate_ray=%u ignore=%u "
             "accept_false=%u/%u accept_true=%u/%u terminate_true=%u/%u\n",
             ahit_terminate, ahit_ignore, ahit_false, base_false, ahit_true,
             base_true, ahit_term, base_term);

      CHECK(ahit_terminate == 0 && ahit_ignore == 0,
            "end instr traversal: terminate_ray=%u ignore_ray_intersection=%u "
            "left, want 0 (the any-hit stage must be lowered when it is inlined)",
            ahit_terminate, ahit_ignore);
      CHECK(ahit_false == base_false + 1,
            "end instr traversal: %u rt.accept = false writes with the any-hit "
            "group and %u without it, want one more (ignore_ray_intersection "
            "must set the accept flag to false)",
            ahit_false, base_false);
      CHECK(ahit_true == base_true + 1,
            "end instr traversal: %u rt.accept = true writes with the any-hit "
            "group and %u without it, want one more (terminate_ray must set the "
            "accept flag to true)",
            ahit_true, base_true);
      CHECK(ahit_term == base_term + 1,
            "end instr traversal: %u rt.terminate = true writes with the any-hit "
            "group and %u without it, want one more (terminate_ray must set the "
            "terminate flag to true)",
            ahit_term, base_term);

      ralloc_free(base);
      ralloc_free(ahit);
   }

   ralloc_free(loop);

out:
   ralloc_free(mem_ctx);
   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++)
      ralloc_free(stages[i].nir);
}

/* 调用点压下的帧大小：开头段里存返回项（立即数等于恢复段号）那一条暂存区写的偏移
 * 加数，见 panvk_rt_calls_push_frame。 */
static int32_t
call_frame_push(nir_shader *opening, uint32_t resume_segment, const char *what)
{
   int32_t addend = 0;
   unsigned found = 0;

   nir_foreach_function_impl(impl, opening) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            uint32_t value = 0;

            if (intr->intrinsic != nir_intrinsic_store_scratch)
               continue;

            if (!def_const_u32(intr->src[0].ssa, &value) ||
                value != resume_segment)
               continue;

            found++;

            if (!def_is_add_const(intr->src[1].ssa, &addend))
               addend = 0;
         }
      }
   }

   CHECK(found == 1, "%s: %u stores of the return item, want 1", what, found);

   return addend;
}

/* 恢复段弹掉的帧大小：那一段里唯一一次栈指针写（panvk_rt_calls_lower_instr 把
 * rt_resume 降成 stack_ptr -= 帧大小）。 */
static int32_t
resume_frame_pop(nir_shader *resume, const char *what)
{
   nir_def *value = NULL;
   int32_t addend = 0;

   CHECK(count_stores_to_var(resume, PANVK_RT_STACK_PTR_VAR, &value) == 1,
         "%s: the segment does not pop exactly one frame", what);

   if (value == NULL || !def_is_add_const(value, &addend))
      return 0;

   return addend;
}

/* 同趟续跑相：所有恢复段都在被调者返回的同一趟里接着跑，不看调用点之后还有没有代码。
 *
 * 两个夹具：base 的每个调用点之后都有代码（写载荷），short 的最近命中在 trace_ray 之后
 * 到着色器结束没有别的指令。改动之前只有后者那一类恢复段进抽干相（判据
 * 是"恢复段除弹帧外没有指令"），base 一条都没有；改动之后两者一样，所有恢复段都进
 * 同趟续跑相——这正是真形状（CTS 的 chitN/missN 在 trace 之后写载荷）能省下那趟的
 * 原因，也是本轮改动的主体。
 *
 * 这一条是"叶子层的调用方恢复段不再独占一趟"的判据：
 *   - 恢复段的弹帧没有被省掉：两段恢复段自己的 NIR 里仍有一次栈指针减去帧大小的写，
 *     且减的数与调用点压帧的数相等。跳过弹帧会让栈指针逐层偏大、直到越出栈容量——这
 *     是"接着跑"与"跳过"的区别，也是本改动最要紧的回归判据；
 *   - 恢复段的段号比较不在遍历段那个 if 的 else 支（第一相的表）里，而在循环体里直接
 *     嵌套的同趟续跑循环里，且整份着色器里这一段的比较仍只有一条（代码不复制）；
 *   - 两张表的分区与次序由 check_dispatch_tables 判：每个段号恰好出现在一张表里、都按
 *     段号严格递增；
 *   - 其余读数与改动之前完全一致：段号、栈容量、阶段栈大小、返回项读取次数。
 *
 * 回退后它会红：把恢复段放回第一相的表（即 018bf7471/9f988aa09 的走法）时，"恢复段不
 * 在第一相表里""循环体里有同趟续跑循环"与 check_dispatch_tables 的分区断言都会失败；
 * 把弹帧省掉（判成"跳过"而不是"接着跑"）时，push == -pop 那一条失败。 */
static void
test_same_trip_resume(void)
{
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   struct test_pipeline base, short_pipe;
   void *base_ctx = ralloc_context(NULL);
   void *short_ctx = ralloc_context(NULL);
   struct panvk_rt_segments base_segments, short_segments;

   /* 基线：调用之后还有代码（写载荷） */
   test_pipeline_init(&base, true);
   /* 对照：最近命中换成 trace_ray 之后没有代码的那一份，其余相同 */
   test_pipeline_init_short(&short_pipe);

   CHECK(panvk_nir_rt_calls_split(&base.pipeline, &opts, base_ctx,
                                  &base_segments),
         "same trip: baseline split reported no segment");
   CHECK(panvk_nir_rt_calls_split(&short_pipe.pipeline, &opts, short_ctx,
                                  &short_segments),
         "same trip: split reported no segment");

   base.pipeline.segments = base_segments;
   short_pipe.pipeline.segments = short_segments;

   /* 段号与栈：判据（调用之后有没有代码）已经不存在，两种形状的段数与段号本来相同，
    * 因此 panvk_rt_stack.h 的栈容量算式、panvk_nir_rt_calls_stage_stack_size 与
    * vkGetRayTracingShaderGroupStackSizeKHR 的回答都不跟着变——本改动只决定段在哪一相
    * 分派，帧与返回项的字节数一个也没动。 */
   CHECK(short_segments.next_segment == base_segments.next_segment,
         "same trip: %u segment(s) against the baseline's %u",
         short_segments.next_segment, base_segments.next_segment);

   /* 每一层恢复段仍弹掉自己那一层的帧，且弹的数与调用点压的数相等 */
   {
      const struct panvk_rt_segments *both[2] = { &base_segments,
                                                  &short_segments };
      const struct panvk_rt_pipeline *pipes[2] = { &base.pipeline,
                                                   &short_pipe.pipeline };
      const char *names[2] = { "same trip (code after the call)",
                               "same trip (nothing after the call)" };

      for (unsigned k = 0; k < 2; k++) {
         const struct panvk_rt_stage_segments *chit = &both[k]->stages[1];
         const uint32_t resume_number = chit->segments[1].number;
         const int32_t push =
            call_frame_push(chit->segments[0].nir, resume_number, names[k]);
         const int32_t pop =
            resume_frame_pop(chit->segments[1].nir, names[k]);

         CHECK(push > 0 && pop == -push,
               "%s: the call site pushes a %d-byte frame, the resume segment "
               "pops %d; running a resume segment in the same trip must still "
               "pop its own frame",
               names[k], push, pop);

         CHECK(push > 0 &&
                  chit->stack_size >= (uint32_t)push + PANVK_RT_STACK_ALIGNMENT,
               "%s: closest-hit stack size %u does not cover the %d-byte frame "
               "and its return item",
               names[k], chit->stack_size, push);
         CHECK(panvk_nir_rt_calls_stage_stack_size(pipes[k], 1) ==
                  chit->stack_size,
               "%s: stage stack size %u, want %u", names[k],
               panvk_nir_rt_calls_stage_stack_size(pipes[k], 1),
               chit->stack_size);
      }
   }

   /* 恢复段自己的 NIR：两种形状都仍从栈里读回跨调用点的值（有代码的那一段），因此
    * "只弹帧"不再是可以拿来分派的判据——分派不靠它。 */
   {
      nir_shader *base_resume = base_segments.stages[1].segments[1].nir;

      check_frame_pop(base_resume, "baseline resume");
      CHECK(count_intrinsics(base_resume, nir_intrinsic_load_scratch) > 0,
            "same trip: the baseline resume segment has nothing to do after the "
            "call, so the two fixtures do not differ");
   }

   const struct nir_shader_compiler_options *nir_opts =
      pan_get_nir_shader_compiler_options(PAN_ARCH);

   const uint32_t base_capacity =
      panvk_nir_rt_calls_stack_capacity(&base.pipeline, 2, false);
   const uint32_t short_capacity =
      panvk_nir_rt_calls_stack_capacity(&short_pipe.pipeline, 2, false);
   uint32_t base_scratch = 0;
   uint32_t short_scratch = 0;
   nir_shader *base_loop = panvk_nir_rt_calls_build_loop(
      &base.pipeline, &opts, 0, nir_opts, base_capacity, &base_scratch);
   nir_shader *short_loop = panvk_nir_rt_calls_build_loop(
      &short_pipe.pipeline, &opts, 0, nir_opts, short_capacity, &short_scratch);

   CHECK(base_loop != NULL && short_loop != NULL,
         "same trip: build_loop returned NULL");
   if (base_loop == NULL || short_loop == NULL)
      goto out;

   nir_validate_shader(base_loop, "baseline dispatch loop");
   nir_validate_shader(short_loop, "same trip dispatch loop");

   /* 恢复段在同趟续跑相里跑：段号比较在循环体里直接嵌套的循环里，不在第一相的表里 */
   {
      nir_loop *base_dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(base_loop)->body);
      nir_loop *short_dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(short_loop)->body);
      nir_if *base_trav =
         base_dispatch != NULL ? find_traversal_if(base_dispatch) : NULL;
      nir_if *short_trav =
         short_dispatch != NULL ? find_traversal_if(short_dispatch) : NULL;
      nir_loop *base_same =
         base_dispatch != NULL ? find_same_trip_loop(base_dispatch) : NULL;
      nir_loop *short_same =
         short_dispatch != NULL ? find_same_trip_loop(short_dispatch) : NULL;

      CHECK(base_trav != NULL && short_trav != NULL,
            "same trip: no traversal-segment if in the loop body");
      CHECK(base_same != NULL && short_same != NULL,
            "same trip: the loop body has no directly nested same-trip loop");

      const uint32_t resume_number = base_segments.stages[1].segments[1].number;

      if (base_trav != NULL && base_same != NULL) {
         CHECK(count_dispatch_compares_in(&base_trav->else_list,
                                          resume_number) == 0,
               "same trip: the resume segment %u with code after the call is "
               "still in the first-phase dispatch table, so it keeps a trip of "
               "its own and one trace_ray takes two trips instead of one",
               resume_number);
         CHECK(count_dispatch_compares_in(&base_same->body, resume_number) == 1,
               "same trip: the resume segment %u with code after the call is not "
               "dispatched inside the same-trip loop",
               resume_number);
      }

      if (short_trav != NULL && short_same != NULL) {
         CHECK(count_dispatch_compares_in(&short_trav->else_list,
                                          resume_number) == 0,
               "same trip: the resume segment %u is in the first-phase dispatch "
               "table",
               resume_number);
         CHECK(count_dispatch_compares_in(&short_same->body, resume_number) == 1,
               "same trip: the resume segment %u is not dispatched inside the "
               "same-trip loop",
               resume_number);
      }

      /* 整份着色器里这一段仍只有一条比较（代码只出现一次） */
      CHECK(count_dispatch_compares(base_loop, resume_number) == 1,
            "same trip: the resume segment %u has %u comparisons in the "
            "baseline shader, want 1",
            resume_number,
            count_dispatch_compares(base_loop, resume_number));
      CHECK(count_dispatch_compares(short_loop, resume_number) == 1,
            "same trip: the resume segment %u has %u comparisons in the short "
            "shader, want 1",
            resume_number,
            count_dispatch_compares(short_loop, resume_number));

      /* 两张表的次序与分区 */
      check_dispatch_tables(base_loop, &base_segments, "same trip baseline");
      check_dispatch_tables(short_loop, &short_segments,
                            "same trip (no code after the call)");
   }

   /* 返回项读取与循环结构：与基线一致（弹帧没有省掉，栈的约定不变） */
   CHECK(count_return_reads(short_loop) == count_return_reads(base_loop),
         "same trip: %u return item reads, want the baseline's %u",
         count_return_reads(short_loop), count_return_reads(base_loop));
   CHECK(count_outer_loops(short_loop) == 1,
         "same trip: %u loops outside other loops, want 1",
         count_outer_loops(short_loop));
   CHECK(count_loops(short_loop) == count_loops(base_loop),
         "same trip: %u loops, want the baseline's %u",
         count_loops(short_loop), count_loops(base_loop));

   printf("same trip: capacity=%u/%u scratch=%u/%u return reads=%u\n",
          short_capacity, base_capacity, short_scratch, base_scratch,
          count_return_reads(short_loop));

   ralloc_free(base_loop);
   ralloc_free(short_loop);

out:
   ralloc_free(base_ctx);
   ralloc_free(short_ctx);
   test_pipeline_fini(&base);
   test_pipeline_fini(&short_pipe);
}

/* 段里带无名 nir_var_shader_temp 变量：
 *
 * 未命中的段里放两个无名 nir_var_shader_temp 变量（u1、u2），分别写入不同常量再
 * 读出到两条 SSBO。另放一个未引用的无名变量模拟 SPIR-V 无 OpName 时残留的死变量。
 * 判：
 *   - panvk_nir_rt_calls_build_loop 不崩（panvk_rt_calls_ensure_var 里的 strcmp
 *     读 NULL 会访问违例）且通过 nir_validate_shader；
 *   - 外层多出对应的无名变量：两个有读写的被 nir_lower_global_vars_to_local 搬进
 *     局部表，未引用的留在全局变量表；
 *   - 两处 SSBO 写回的值分别等于 u1、u2 写入的常量，说明各自读写落到外层独立新建
 *     的变量上、不互相覆盖；五个固定名状态变量仍各只剩 1 份。 */
static void
test_unnamed_shader_temp(void)
{
   struct test_pipeline p;
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   test_pipeline_init(&p, false);

   /* 往未命中阶段（stages[2]）里加无名 nir_var_shader_temp 变量 */
   nir_shader *miss = p.stages[2].nir;
   nir_function_impl *impl = nir_shader_get_entrypoint(miss);
   nir_builder b = nir_builder_at(nir_after_impl(impl));

   nir_variable *u1 =
      nir_variable_create(miss, nir_var_shader_temp, glsl_uint_type(), NULL);
   nir_variable *u2 =
      nir_variable_create(miss, nir_var_shader_temp, glsl_uint_type(), NULL);
   nir_variable_create(miss, nir_var_shader_temp,
                       glsl_vector_type(GLSL_TYPE_UINT, 2), NULL);

   nir_store_var(&b, u1, nir_imm_int(&b, 0x13572468), 0x1);
   nir_store_var(&b, u2, nir_imm_int(&b, 0x24681357), 0x1);

   nir_variable *out_a =
      test_ssbo_create(miss, "rtc.unnamed_a", glsl_uint_type(), 2);
   nir_variable *out_b =
      test_ssbo_create(miss, "rtc.unnamed_b", glsl_uint_type(), 3);

   nir_store_deref(&b, nir_build_deref_var(&b, out_a), nir_load_var(&b, u1),
                   0x1);
   nir_store_deref(&b, nir_build_deref_var(&b, out_b), nir_load_var(&b, u2),
                   0x1);

   CHECK(panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments),
         "unnamed shader_temp: split reported no segment");

   p.pipeline.segments = segments;

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&p.pipeline, 2, false);
   uint32_t scratch_size = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(
      &p.pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      capacity, &scratch_size);

   CHECK(loop != NULL, "unnamed shader_temp: no shader was generated");

   if (loop != NULL) {
      nir_validate_shader(loop, "unnamed shader_temp dispatch loop");

      CHECK(count_unnamed_vars(loop, true) == 2,
            "unnamed shader_temp: %u unnamed local var(s), want 2",
            count_unnamed_vars(loop, true));
      CHECK(count_unnamed_vars(loop, false) == 1,
            "unnamed shader_temp: %u unnamed global var(s), want 1",
            count_unnamed_vars(loop, false));

      nir_def *val_a = NULL;
      nir_def *val_b = NULL;
      uint32_t got_a = 0;
      uint32_t got_b = 0;

      CHECK(count_stores_to_var(loop, "rtc.unnamed_a", &val_a) == 1,
            "unnamed shader_temp: %u store(s) to rtc.unnamed_a, want 1",
            count_stores_to_var(loop, "rtc.unnamed_a", NULL));
      CHECK(count_stores_to_var(loop, "rtc.unnamed_b", &val_b) == 1,
            "unnamed shader_temp: %u store(s) to rtc.unnamed_b, want 1",
            count_stores_to_var(loop, "rtc.unnamed_b", NULL));
      CHECK(def_const_eval_u32(val_a, &got_a) && got_a == 0x13572468u,
            "unnamed shader_temp: rtc.unnamed_a got 0x%x, want 0x13572468",
            got_a);
      CHECK(def_const_eval_u32(val_b, &got_b) && got_b == 0x24681357u,
            "unnamed shader_temp: rtc.unnamed_b got 0x%x, want 0x24681357",
            got_b);

      CHECK(count_vars_named(loop, PANVK_RT_PAYLOAD_BASE_VAR) == 1,
            "unnamed shader_temp: %u variables named %s, want 1",
            count_vars_named(loop, PANVK_RT_PAYLOAD_BASE_VAR),
            PANVK_RT_PAYLOAD_BASE_VAR);
      CHECK(count_vars_named(loop, PANVK_RT_HIT_ATTRIB_BASE_VAR) == 1,
            "unnamed shader_temp: %u variables named %s, want 1",
            count_vars_named(loop, PANVK_RT_HIT_ATTRIB_BASE_VAR),
            PANVK_RT_HIT_ATTRIB_BASE_VAR);
      CHECK(count_vars_named(loop, PANVK_RT_NEXT_VAR) == 1,
            "unnamed shader_temp: %u variables named %s, want 1",
            count_vars_named(loop, PANVK_RT_NEXT_VAR), PANVK_RT_NEXT_VAR);
      CHECK(count_vars_named(loop, PANVK_RT_STACK_PTR_VAR) == 1,
            "unnamed shader_temp: %u variables named %s, want 1",
            count_vars_named(loop, PANVK_RT_STACK_PTR_VAR),
            PANVK_RT_STACK_PTR_VAR);
      CHECK(count_vars_named(loop, PANVK_RT_DISPATCH_VAR) == 1,
            "unnamed shader_temp: %u variables named %s, want 1",
            count_vars_named(loop, PANVK_RT_DISPATCH_VAR),
            PANVK_RT_DISPATCH_VAR);

      ralloc_free(loop);
   }

   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* 阶段里的 nir_var_function_temp 局部变量在切分前已降成按帧底寻址的暂存区读写，
 * 降完后必须删除这些已无引用的局部变量：否则切分把它们复制到每一段、建循环又把
 * 它们合进外层着色器并在栈容量之后重新分配暂存区。
 *
 * 在最近命中与可调用两阶段（各拆成 2 段）各放一个 256 字（1024 B）的局部数组并做
 * 读写，判：
 *   - 切分出的所有段里不再残留 nir_var_function_temp 局部变量；
 *   - 建循环后整份着色器通过 nir_validate_shader，且栈容量之外的暂存区增量
 *     （scratch_size - capacity）与不加这两个局部数组的基线完全一致。 */
static void
test_add_local_array_access(nir_shader *stage, const char *var_name,
                            unsigned binding)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(stage);
   nir_builder b = nir_builder_at(nir_after_impl(impl));

   nir_variable *buf = nir_local_variable_create(
      impl, glsl_array_type(glsl_uint_type(), 256, 0), var_name);
   nir_def *idx = nir_channel(&b, nir_load_ray_launch_id(&b), 0);
   nir_deref_instr *elem =
      nir_build_deref_array(&b, nir_build_deref_var(&b, buf), idx);

   nir_store_deref(&b, elem, nir_imm_int(&b, 0x5a5a1234), 0x1);

   nir_variable *out =
      test_ssbo_create(stage, var_name, glsl_uint_type(), binding);
   nir_store_deref(&b, nir_build_deref_var(&b, out), nir_load_deref(&b, elem),
                   0x1);
}

static void
test_stage_locals_not_reallocated_after_stack(void)
{
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   const struct nir_shader_compiler_options *nir_opts =
      pan_get_nir_shader_compiler_options(PAN_ARCH);

   /* 基线：不加阶段局部数组时栈容量之外的暂存区大小 */
   uint32_t base_extra = 0;
   {
      struct test_pipeline base;
      void *mem_ctx = ralloc_context(NULL);
      struct panvk_rt_segments segments;

      test_pipeline_init(&base, true);
      CHECK(panvk_nir_rt_calls_split(&base.pipeline, &opts, mem_ctx, &segments),
            "stage locals baseline: split reported no segment");
      base.pipeline.segments = segments;

      const uint32_t cap =
         panvk_nir_rt_calls_stack_capacity(&base.pipeline, 2, false);
      uint32_t scratch = 0;
      nir_shader *loop = panvk_nir_rt_calls_build_loop(
         &base.pipeline, &opts, 0, nir_opts, cap, &scratch);

      CHECK(loop != NULL && scratch >= cap,
            "stage locals baseline: build_loop failed");
      if (loop != NULL) {
         base_extra = scratch - cap;
         ralloc_free(loop);
      }

      ralloc_free(mem_ctx);
      test_pipeline_fini(&base);
   }

   /* 对照：最近命中与可调用两阶段各加 1024 B 局部数组 */
   struct test_pipeline p;
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   test_pipeline_init(&p, true);
   test_add_local_array_access(p.stages[1].nir, "rtc.chit_local_buf", 4);
   test_add_local_array_access(p.stages[3].nir, "rtc.call_local_buf", 5);

   CHECK(panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments),
         "stage locals: split reported no segment");

   unsigned leftover_locals = 0;
   for (unsigned i = 0; i < segments.stage_count; i++) {
      const struct panvk_rt_stage_segments *st = &segments.stages[i];
      for (unsigned j = 0; j < st->segment_count; j++) {
         nir_function_impl *impl =
            nir_shader_get_entrypoint(st->segments[j].nir);
         nir_foreach_function_temp_variable(var, impl) {
            (void)var;
            leftover_locals++;
         }
      }
   }

   CHECK(leftover_locals == 0,
         "stage locals: %u dead nir_var_function_temp var(s) survived split, "
         "want 0",
         leftover_locals);

   p.pipeline.segments = segments;

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&p.pipeline, 2, false);
   uint32_t scratch_size = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(&p.pipeline, &opts, 0,
                                                    nir_opts, capacity,
                                                    &scratch_size);

   CHECK(loop != NULL, "stage locals: no shader was generated");

   if (loop != NULL) {
      nir_validate_shader(loop, "stage locals dispatch loop");

      const uint32_t extra = scratch_size - capacity;
      CHECK(capacity >= 1024u,
            "stage locals: stack capacity %u, want >= 1024 (stage local array "
            "must live inside the stack)",
            capacity);
      CHECK(extra == base_extra,
            "stage locals: scratch beyond stack is %u B (total %u, cap %u), "
            "want %u B (stage locals re-allocated after stack)",
            extra, scratch_size, capacity, base_extra);

      ralloc_free(loop);
   }

   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* 统计着色器里指定 ALU 操作码的条数 */
static unsigned
count_alu_op(nir_shader *shader, nir_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               count++;
         }
      }
   }

   return count;
}

/* 64 个命中组共用同一份最近命中 NIR（如 shaderRecordEXT 或重复模块）时的循环调度：
 *   - panvk_nir_rt_calls_split 只切 1 份，不产生 64 份重复段；所有别名阶段的栈大小
 *     仍与原阶段一致；
 *   - panvk_nir_rt_calls_segment_for_handle 把连续句柄 [10, 73] 合并为区间比较，
 *     不再展开成 64 次 ieq；
 *   - panvk_nir_rt_calls_build_loop 的段号分派采用二分（带 ult 划分），避免长链
 *     顺序判断。 */
static void
test_calls_dedup_and_binary_dispatch(void)
{
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);

   nir_shader *rgen = test_build_raygen();
   nir_shader *miss = test_build_miss();
   nir_shader *chit = test_build_closest_hit();
   nir_shader *call = test_build_callable();

   struct panvk_rt_stage stages[67];
   memset(stages, 0, sizeof(stages));
   stages[0] = (struct panvk_rt_stage){ .stage = MESA_SHADER_RAYGEN, .nir = rgen };
   stages[1] = (struct panvk_rt_stage){ .stage = MESA_SHADER_MISS, .nir = miss };
   stages[2] = (struct panvk_rt_stage){ .stage = MESA_SHADER_CALLABLE, .nir = call };
   for (uint32_t i = 0; i < 64; i++)
      stages[3 + i] =
         (struct panvk_rt_stage){ .stage = MESA_SHADER_CLOSEST_HIT, .nir = chit };

   struct panvk_rt_group groups[67];
   groups[0] = test_group(1, 0, VK_SHADER_UNUSED_KHR);
   groups[1] = test_group(2, 1, VK_SHADER_UNUSED_KHR);
   groups[2] = test_group(3, 2, VK_SHADER_UNUSED_KHR);
   for (uint32_t i = 0; i < 64; i++)
      groups[3 + i] = test_group(10 + i, VK_SHADER_UNUSED_KHR, 3 + i);

   struct panvk_rt_pipeline pipeline = {
      .group_count = ARRAY_SIZE(groups),
      .groups = groups,
      .stage_count = ARRAY_SIZE(stages),
      .stages = stages,
   };

   struct panvk_rt_segments segments;
   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "dedup calls: split reported no segment");
   pipeline.segments = segments;

   /* rgen(2) + miss(1) + call(2) + chit(2) = 7 段 -> next_segment == 9 */
   printf("dedup calls (64 dup chit): next_segment=%u (want %u)\n",
          segments.next_segment, PANVK_RT_SEGMENT_FIRST + 7u);
   CHECK(segments.next_segment == PANVK_RT_SEGMENT_FIRST + 7u,
         "dedup calls: next_segment %u, want %u (duplicate chit stages were "
         "split repeatedly)",
         segments.next_segment, PANVK_RT_SEGMENT_FIRST + 7u);

   const uint32_t chit_stack = panvk_nir_rt_calls_stage_stack_size(&pipeline, 3);
   CHECK(chit_stack > 0, "dedup calls: canonical chit stack_size is 0");
   CHECK(panvk_nir_rt_calls_stage_stack_size(&pipeline, 66) == chit_stack,
         "dedup calls: aliased chit stack_size %u != canonical %u",
         panvk_nir_rt_calls_stage_stack_size(&pipeline, 66), chit_stack);

   /* 句柄查表：连续 64 个句柄 [10, 73] 应合并为至多 2 条比较 */
   {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
         "dedup handle lookup");
      nir_def *h = nir_load_global(&b, 1, 32, nir_imm_int64(&b, 0x10000));
      nir_def *seg = panvk_nir_rt_calls_segment_for_handle(
         &b, &segments, h, MESA_SHADER_CLOSEST_HIT);
      nir_store_global(&b, seg, nir_imm_int64(&b, 0x10010));
      nir_validate_shader(b.shader, "dedup handle lookup");

      const unsigned cmp_count =
         count_alu_op(b.shader, nir_op_ieq) + count_alu_op(b.shader, nir_op_uge) +
         count_alu_op(b.shader, nir_op_ult);
      printf("dedup handle lookup (64 contiguous): %u compare(s)\n", cmp_count);
      CHECK(cmp_count <= 2,
            "dedup handle lookup: %u compare(s) for 64 contiguous handles, "
            "want <= 2",
            cmp_count);
      ralloc_free(b.shader);
   }

   /* 调度循环应生成二分分派（ult 划分），且语义与校验通过 */
   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&pipeline, 2, false);
   uint32_t scratch = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      capacity, &scratch);
   CHECK(loop != NULL, "dedup calls: build_loop returned NULL");
   if (loop != NULL) {
      nir_validate_shader(loop, "dedup calls dispatch loop");

      /* 统计循环体内按段号二分的 ult（比较常量段号） */
      unsigned ult_dispatch = 0;
      nir_loop *dispatch_loop =
         find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
      if (dispatch_loop != NULL) {
         nir_foreach_block_in_cf_node(block, &dispatch_loop->cf_node) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_alu)
                  continue;
               nir_alu_instr *alu = nir_instr_as_alu(instr);
               if (alu->op != nir_op_ult)
                  continue;
               uint32_t imm = 0;
               if (def_const_u32(alu->src[1].src.ssa, &imm) &&
                   imm >= PANVK_RT_SEGMENT_FIRST &&
                   imm < segments.next_segment)
                  ult_dispatch++;
            }
         }
      }
      printf("dedup calls dispatch loop: ult binary splits=%u\n", ult_dispatch);
      CHECK(ult_dispatch >= 3,
            "dedup calls dispatch loop: %u ult binary splits, want >= 3",
            ult_dispatch);
      ralloc_free(loop);
   }

   ralloc_free(mem_ctx);
   ralloc_free(rgen);
   ralloc_free(miss);
   ralloc_free(chit);
   ralloc_free(call);
}

/* 多阶段：1 个光线生成、4 个最近命中、4 个未命中、1 个可调用，各是自己的着色器
 * （不触发 64 组共用一份 NIR 的去重）⇒ 16 段，两张分派表分别是 2 段与 14 段。
 *
 * 判：
 *   - 两张表的段号严格递增、合起来恰好覆盖每个段号一次（check_dispatch_tables）。
 *     14 段的那张表是二分树而不是长链：树里至少 4 条 ult 划分；段号有序是二分的前提，
 *     判例守的是"夹具里最近命中与未命中的阶段多于 2 个"时这张表仍然有序（只有 2 个阶段
 *     时表很短，排序错了也看不出来）；
 *   - 第一相的表里只有光线生成与可调用的开头段（2 段），其余 14 段（8 个进入段、4 个
 *     未命中开头段之外的 6 段恢复段与可调用的恢复段……）都在同趟续跑相里；
 *   - 每个段号在整份着色器里仍只有一条比较（代码不复制）；
 *   - 返回项读取次数 = 遍历段 1 次 + 每个不是光线生成的段 1 次（同趟续跑没有省掉弹
 *     返回项）。
 *
 * 回退后它会红：把恢复段放回第一相的表，两张表的段数与 ult 划分条数都变，"同趟续跑相
 * 里有 14 段"与"第一相 2 段"两条失败；把表排错（按阶段名、按指针等）时严格递增那一条
 * 失败。 */
static void
test_same_trip_many_stages(void)
{
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);

   nir_shader *rgen = test_build_raygen();
   nir_shader *chit[4];
   nir_shader *miss[4];
   nir_shader *call = test_build_callable();

   for (unsigned i = 0; i < 4; i++) {
      chit[i] = test_build_closest_hit();
      miss[i] = test_build_miss();
   }

   struct panvk_rt_stage stages[10];
   struct panvk_rt_group groups[10];
   memset(stages, 0, sizeof(stages));
   memset(groups, 0, sizeof(groups));

   stages[0] = (struct panvk_rt_stage){ .stage = MESA_SHADER_RAYGEN, .nir = rgen };
   for (unsigned i = 0; i < 4; i++) {
      stages[1 + i] =
         (struct panvk_rt_stage){ .stage = MESA_SHADER_CLOSEST_HIT, .nir = chit[i] };
      stages[5 + i] =
         (struct panvk_rt_stage){ .stage = MESA_SHADER_MISS, .nir = miss[i] };
   }
   stages[9] =
      (struct panvk_rt_stage){ .stage = MESA_SHADER_CALLABLE, .nir = call };

   groups[0] = test_group(1, 0, VK_SHADER_UNUSED_KHR);
   for (unsigned i = 0; i < 4; i++) {
      groups[1 + i] = test_group(2 + i, VK_SHADER_UNUSED_KHR, 1 + i);
      groups[5 + i] = test_group(6 + i, 5 + i, VK_SHADER_UNUSED_KHR);
   }
   groups[9] = test_group(10, 9, VK_SHADER_UNUSED_KHR);

   struct panvk_rt_pipeline pipeline = {
      .group_count = ARRAY_SIZE(groups),
      .groups = groups,
      .stage_count = ARRAY_SIZE(stages),
      .stages = stages,
   };

   struct panvk_rt_segments segments;
   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "many stages: split reported no segment");
   pipeline.segments = segments;

   /* 16 段：光线生成 2、每个最近命中 2（一次调用）、每个未命中 1、可调用 2 */
   const uint32_t want_segments = 2 + 4 * 2 + 4 * 1 + 2;
   printf("many stages: next_segment=%u (want %u)\n", segments.next_segment,
          PANVK_RT_SEGMENT_FIRST + want_segments);
   CHECK(segments.next_segment == PANVK_RT_SEGMENT_FIRST + want_segments,
         "many stages: next_segment %u, want %u",
         segments.next_segment, PANVK_RT_SEGMENT_FIRST + want_segments);

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&pipeline, 2, false);
   uint32_t scratch_size = 0;
   nir_shader *loop = panvk_nir_rt_calls_build_loop(
      &pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
      capacity, &scratch_size);

   CHECK(loop != NULL, "many stages: no shader was generated");
   if (loop != NULL) {
      nir_validate_shader(loop, "many stages dispatch loop");

      /* 两张表的次序与分区 */
      check_dispatch_tables(loop, &segments, "many stages");

      nir_loop *dispatch =
         find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
      nir_if *trav = dispatch != NULL ? find_traversal_if(dispatch) : NULL;
      nir_loop *same = dispatch != NULL ? find_same_trip_loop(dispatch) : NULL;

      CHECK(trav != NULL, "many stages: no traversal-segment if");
      CHECK(same != NULL,
            "many stages: the loop body has no directly nested same-trip loop");

      if (trav != NULL && same != NULL) {
         uint32_t first[128];
         unsigned first_count = 0;
         uint32_t in_same[128];
         unsigned same_count = 0;

         collect_dispatch_table_in(&trav->else_list, first, &first_count,
                                   ARRAY_SIZE(first));
         collect_dispatch_table_in(&same->body, in_same, &same_count,
                                   ARRAY_SIZE(in_same));

         /* 第一相只有两段：光线生成与可调用的开头段 */
         CHECK(first_count == 2,
               "many stages: the first-phase dispatch table has %u segment(s), "
               "want 2 (raygen and callable opening segments only)",
               first_count);
         CHECK(same_count == want_segments - 2,
               "many stages: the same-trip dispatch table has %u segment(s), "
               "want %u",
               same_count, want_segments - 2);

         /* 二分树而不是长链：N 段的表有 N-1 条 ult 划分，至少要有 4 条 */
         const unsigned splits = count_dispatch_splits_in(&same->body);
         printf("many stages: same-trip splits=%u for %u segment(s)\n", splits,
                same_count);
         CHECK(splits >= 4,
               "many stages: %u bisection split(s) in the same-trip table, want "
               "at least 4 (a linear chain of comparisons is not a bisection)",
               splits);

         /* 每个段号在整份着色器里仍只有一条比较 */
         for (uint32_t number = PANVK_RT_SEGMENT_FIRST;
              number < segments.next_segment; number++)
            CHECK(count_dispatch_compares(loop, number) == 1,
                  "many stages: segment %u has %u comparisons in the shader, "
                  "want 1",
                  number, count_dispatch_compares(loop, number));
      }

      /* 返回项：遍历段 1 次，其余每个不是光线生成的段 1 次 */
      unsigned want_reads = 1;
      for (unsigned i = 0; i < segments.stage_count; i++) {
         if (segments.stages[i].kind != MESA_SHADER_RAYGEN)
            want_reads += segments.stages[i].segment_count;
      }

      CHECK(count_return_reads(loop) == want_reads,
            "many stages: %u return item reads, want %u",
            count_return_reads(loop), want_reads);

      ralloc_free(loop);
   }

   ralloc_free(mem_ctx);

   for (unsigned i = 0; i < 4; i++) {
      ralloc_free(chit[i]);
      ralloc_free(miss[i]);
   }
   ralloc_free(rgen);
   ralloc_free(call);
}

static unsigned
count_shader_instrs(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            (void)instr;
            count++;
         }
      }
   }

   return count;
}

static unsigned
count_shader_global_mem_ops(nir_shader *shader)
{
   return count_intrinsics(shader, nir_intrinsic_load_global) +
          count_intrinsics(shader, nir_intrinsic_load_global_2x32) +
          count_intrinsics(shader, nir_intrinsic_store_global);
}

/* 地址是否由表基址推常量（base=sysval_base、offset=table_addr_offset）加字段偏移
 * field_offset 构成。 */
static bool
def_is_table_field_addr(nir_def *def, const struct panvk_rt_compile_options *opts,
                        uint32_t field_offset)
{
   def = def_skip_mov(def);

   if (def == NULL || nir_def_instr(def)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));

   if (alu->op != nir_op_iadd)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      uint32_t imm = 0;

      if (!def_const_u32(def_skip_mov(alu->src[i].src.ssa), &imm) ||
          imm != field_offset)
         continue;

      nir_def *base = def_skip_mov(alu->src[1 - i].src.ssa);

      if (base == NULL || nir_def_instr(base)->type != nir_instr_type_intrinsic)
         return false;

      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(nir_def_instr(base));
      uint32_t offset = 0;

      return intr->intrinsic == nir_intrinsic_load_push_constant &&
             nir_intrinsic_base(intr) == (int)opts->sysval_base &&
             def_const_u32(intr->src[0].ssa, &offset) &&
             offset == opts->table_addr_offset;
   }

   return false;
}

/* 64 位的全局读是不是从续跑表读 state_addr（字段偏移固定）。 */
static bool
def_is_state_table_load(nir_def *def, const struct panvk_rt_compile_options *opts)
{
   if (def == NULL || def->bit_size != 64 || def->num_components != 1)
      return false;

   nir_instr *instr = nir_def_instr(def);

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

   return intr->intrinsic == nir_intrinsic_load_global &&
          def_is_table_field_addr(intr->src[0].ssa, opts,
                                  PANVK_RT_CONTINUATION_TABLE_STATE_OFFSET);
}

/* 值 def 的地址链是否依赖从续跑表读出的 state_addr（轮次读就挂在它上面）。
 * 只看循环外进来的 SSA 算术链，不穿过 phi（循环携带值不可能是这条地址链）。 */
static bool
def_uses_state_table_load(nir_def *def,
                          const struct panvk_rt_compile_options *opts,
                          unsigned depth)
{
   if (def == NULL || depth > 16)
      return false;

   def = def_skip_mov(def);

   if (def_is_state_table_load(def, opts))
      return true;

   nir_instr *instr = nir_def_instr(def);

   if (instr->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(instr);

   for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
      if (def_uses_state_table_load(alu->src[i].src.ssa, opts, depth + 1))
         return true;
   }

   return false;
}

/* 收集 cfg 列表里块数最多的循环：续跑入口的枚举/拷贝栈小循环在调度循环之前，
 * 调度循环体（整段内联）总是最大的那个。 */
static void
find_largest_loop_in(struct exec_list *cf_list, nir_loop **best,
                     unsigned *best_blocks)
{
   foreach_list_typed(nir_cf_node, node, node, cf_list) {
      if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);

         find_largest_loop_in(&nif->then_list, best, best_blocks);
         find_largest_loop_in(&nif->else_list, best, best_blocks);
      } else if (node->type == nir_cf_node_loop) {
         nir_loop *loop = nir_cf_node_as_loop(node);
         unsigned blocks = 0;

         nir_foreach_block_in_cf_node(block, &loop->cf_node) {
            (void)block;
            blocks++;
         }

         if (blocks > *best_blocks) {
            *best = loop;
            *best_blocks = blocks;
         }

         find_largest_loop_in(&loop->body, best, best_blocks);
      }
   }
}

/* 调度循环体内读 state_addr 或读轮次（地址依赖 state_addr）的全局读条数；
 * found_loop 回填是否找到了调度循环。 */
static unsigned
count_loop_continuation_state_loads(
   nir_shader *shader, const struct panvk_rt_compile_options *opts,
   bool *found_loop)
{
   nir_loop *loop = NULL;
   unsigned blocks = 0;

   find_largest_loop_in(&nir_shader_get_entrypoint(shader)->body, &loop,
                        &blocks);

   if (found_loop != NULL)
      *found_loop = loop != NULL;

   if (loop == NULL)
      return 0;

   unsigned count = 0;

   nir_foreach_block_in_cf_node(block, &loop->cf_node) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != nir_intrinsic_load_global)
            continue;

         if (def_is_state_table_load(&intr->def, opts) ||
             def_uses_state_table_load(intr->src[0].ssa, opts, 0))
            count++;
      }
   }

   return count;
}

/* 续跑每包趟数上限：满二叉树总趟数 2^(max_depth+1) 的 1/4，带上界防移位溢出。 */
static void
test_continuation_step_limit(void)
{
   static const struct {
      uint32_t depth, want;
   } cases[] = {
      {0, 1},     {1, 1},      {2, 2},
      {8, 128},   {15, 16384}, {31, 16384},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const uint32_t got =
         panvk_rt_continuation_step_limit(cases[i].depth);

      CHECK(got == cases[i].want,
            "continuation step limit: depth %u gave %u, want %u",
            cases[i].depth, got, cases[i].want);
   }

   printf("continuation step limit: depth 0/1->1, 2->2, 8->128, "
          "15->16384, 31->16384 checked\n");
}

/* 深递归跨提交续跑的编译门限：只在 is_recursive && max_depth >= 8 时编进续跑的
 * 入口恢复/循环末存盘代码；非递归管线、浅递归（深度 7）的生成结果必须逐项与原样
 * 相同（指令数、全局访存条数都不增），深度 8 起才多出续跑代码。循环外预读
 * state_addr / round 之后，调度循环体内不得再有这两者的全局读。 */
static void
test_continuation_threshold(void)
{
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   struct test_pipeline p;
   struct panvk_rt_segments segments;

   test_pipeline_init(&p, true);
   CHECK(panvk_nir_rt_calls_split(&p.pipeline, &opts, mem_ctx, &segments),
         "continuation threshold: split reported no segment");
   p.pipeline.segments = segments;

   const uint32_t capacity =
      panvk_nir_rt_calls_stack_capacity(&p.pipeline, 2, false);

   const struct {
      bool recursive;
      uint32_t depth;
      bool expect_continuation;
   } cases[] = {
      {false, 15, false},
      {true, 7, false},
      {true, 8, true},
      {true, 15, true},
   };
   unsigned instrs[ARRAY_SIZE(cases)];
   unsigned global_ops[ARRAY_SIZE(cases)];
   unsigned loop_state_loads[ARRAY_SIZE(cases)];
   uint32_t scratch[ARRAY_SIZE(cases)];

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      p.pipeline.is_recursive = cases[i].recursive;
      p.pipeline.max_ray_recursion_depth = cases[i].depth;

      uint32_t scratch_size = 0;
      nir_shader *loop = panvk_nir_rt_calls_build_loop(
         &p.pipeline, &opts, 0, pan_get_nir_shader_compiler_options(PAN_ARCH),
         capacity, &scratch_size);

      CHECK(loop != NULL, "continuation threshold: case %u build_loop failed",
            i);
      instrs[i] = 0;
      global_ops[i] = 0;
      loop_state_loads[i] = 0;
      scratch[i] = scratch_size;

      if (loop != NULL) {
         bool found_loop = false;

         nir_validate_shader(loop, "continuation threshold dispatch loop");
         instrs[i] = count_shader_instrs(loop);
         global_ops[i] = count_shader_global_mem_ops(loop);
         loop_state_loads[i] =
            count_loop_continuation_state_loads(loop, &opts, &found_loop);
         CHECK(found_loop,
               "continuation threshold: case %u has no dispatch loop", i);
         ralloc_free(loop);
      }

      printf("continuation threshold: recursive=%d depth=%u instrs=%u "
             "global_ops=%u loop_state_loads=%u scratch=%u -> %s\n",
             cases[i].recursive, cases[i].depth, instrs[i], global_ops[i],
             loop_state_loads[i], scratch[i],
             cases[i].expect_continuation ? "continuation code" : "unchanged");
   }

   /* 非递归与浅递归零影响：两者完全一致。 */
   CHECK(instrs[0] == instrs[1],
         "continuation threshold: shallow recursive depth 7 changed the "
         "shader (%u instrs vs non-recursive %u)",
         instrs[1], instrs[0]);
   CHECK(global_ops[0] == global_ops[1],
         "continuation threshold: shallow recursive depth 7 changed global "
         "memory ops (%u vs non-recursive %u)",
         global_ops[1], global_ops[0]);
   CHECK(scratch[0] == scratch[1],
         "continuation threshold: shallow recursive depth 7 changed scratch "
         "(%u vs non-recursive %u)",
         scratch[1], scratch[0]);

   /* 深度 8 起续跑入口/存盘代码出现（状态恢复与保存带来大量全局访存与指令）。 */
   CHECK(instrs[2] > instrs[1] + 100,
         "continuation threshold: depth 8 added only %u instruction(s)",
         instrs[2] - instrs[1]);
   CHECK(global_ops[2] > global_ops[1] + 20,
         "continuation threshold: depth 8 added only %u global memory op(s)",
         global_ops[2] - global_ops[1]);
   CHECK(scratch[2] >= scratch[1],
         "continuation threshold: depth 8 scratch %u < depth 7 %u", scratch[2],
         scratch[1]);
   CHECK(instrs[3] > instrs[1] + 100,
         "continuation threshold: depth 15 added only %u instruction(s)",
         instrs[3] - instrs[1]);

   /* 循环外读完 state_addr 与轮次之后，深度 8 与 15 的调度循环体内不得再出现
    * 读 state_addr 或读 CONT_OFF_ROUND 的全局读（反向变异搬回循环内即红）。 */
   CHECK(loop_state_loads[2] == 0,
         "continuation threshold: depth 8 dispatch loop still has %u global "
         "load(s) of state_addr / round",
         loop_state_loads[2]);
   CHECK(loop_state_loads[3] == 0,
         "continuation threshold: depth 15 dispatch loop still has %u global "
         "load(s) of state_addr / round",
         loop_state_loads[3]);

   ralloc_free(mem_ctx);
   test_pipeline_fini(&p);
}

/* swizzle=0/1 各种宽高（尤其 5x4、6x5、7x3 这类非 4 倍数）下续跑状态缓冲的记录条数
 * 必须等于实际启动的调用者数（group 数 × 16），且每个合法调用者的 linear_index 都落在
 * 分配范围内。旧公式 width*height*depth 在 swizzle=1 的 5x4 只分配 20 条，而合法活跃
 * 调用者下标可到 24、26；这里按分配字节数与逐个合法下标双向量。 */
static void
test_continuation_swizzle_coverage(void)
{
   static const struct {
      uint32_t w, h, d;
   } dims[] = {
      {5, 4, 1},  {7, 3, 2},  {6, 5, 1},  {3, 9, 1},
      {4, 4, 1},  {16, 16, 1}, {1, 1, 1}, {5, 1, 1},
   };
   const uint32_t capacity = 700u;
   const uint32_t stride = panvk_rt_continuation_stride(capacity);

   for (unsigned sw = 0; sw <= 1; sw++) {
      const bool swizzle = sw != 0;

      for (unsigned i = 0; i < ARRAY_SIZE(dims); i++) {
         const uint32_t w = dims[i].w, h = dims[i].h, d = dims[i].d;
         uint32_t gx = 0, gy = 0, gz = 0;
         const bool ok =
            panvk_rt_launch_groups(w, h, d, swizzle, &gx, &gy, &gz);
         const uint64_t launched =
            ok ? (uint64_t)gx * gy * gz * PANVK_RT_LAUNCH_WORKGROUP_SIZE : 0;
         const uint64_t bytes =
            panvk_rt_continuation_state_bytes(w, h, d, swizzle, capacity);

         if (!ok || launched == 0) {
            CHECK(bytes == 0, "swizzle coverage %ux%ux%u sw=%d: bytes %" PRIu64
                  ", want 0", w, h, d, (int)swizzle, bytes);
            continue;
         }

         CHECK(bytes == launched * stride,
               "swizzle coverage %ux%ux%u sw=%d: %" PRIu64
               " byte(s) for %" PRIu64 " launched invocations x %u, want %" PRIu64,
               w, h, d, (int)swizzle, bytes, launched, stride,
               launched * stride);

         uint64_t active = 0, max_index = 0;
         for (uint64_t idx = 0; idx < launched; idx++) {
            if (panvk_rt_launch_out_of_bounds((uint32_t)idx, w, h, d,
                                              swizzle))
               continue;
            active++;
            max_index = idx;
            CHECK((idx + 1) * stride <= bytes,
                  "swizzle coverage %ux%ux%u sw=%d: legal linear index %" PRIu64
                  " reaches byte %" PRIu64 " beyond the %" PRIu64
                  "-byte state buffer",
                  w, h, d, (int)swizzle, idx, (idx + 1) * stride, bytes);
         }
         CHECK(active == (uint64_t)w * h * d,
               "swizzle coverage %ux%ux%u sw=%d: %" PRIu64
               " active invocation(s), want %" PRIu64,
               w, h, d, (int)swizzle, active, (uint64_t)w * h * d);
         if ((w == 5 && h == 4) || (w == 6 && h == 5))
            printf("swizzle coverage %ux%ux%u sw=%d: launched=%" PRIu64
                   " active=%" PRIu64 " max_index=%" PRIu64 " bytes=%" PRIu64
                   "\n",
                   w, h, d, (int)swizzle, launched, active, max_index, bytes);
      }
   }
   printf("swizzle coverage: %zu dimensions x {0,1} swizzle checked\n",
          ARRAY_SIZE(dims));
}

/* 多 callable 经 miss 调用（miss 里有递归 trace_ray 与多次 execute_callable）：
 * CTS callable_shader_invoked_via_miss_multiple_invocations 超时的一侧线索。在主机上
 * 建管线、切分、生成调度循环并真的走 Bifrost 编一遍，量：
 *   - 切分与生成循环的耗时、指令数、全局访存条数、段数；
 *   - 暂存区/栈与编译出的 tls_size、二进制大小；
 *   - 后端的 spill 统计（SSA/LCRA 溢出与取回、LCRA 轮数）。
 * 判据：在几秒内编完、指令数有限、调度循环存在且通过 nir_validate_shader、没有
 * 异常的 LCRA 轮数/溢出量。 */
/* 只写全局内存（不建 SSBO 描述符变量）：离线 Bifrost 编译没有 panvk 描述符降低，
 * 生成的循环里不能留下 ssbo 解引用指令。 */
static void
test_store_payload_global(nir_builder *b, const struct test_stage *s)
{
   const struct glsl_type *payload_type =
      glsl_vector_type(GLSL_TYPE_UINT, 4);
   nir_def *payload =
      nir_load_deref(b, test_cast_deref(b, s->payload_base, payload_type));

   nir_store_global(b, payload, nir_imm_int64(b, 0x10000));
}

static nir_shader *
test_build_raygen_global(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_RAYGEN, "rtc.raygen.global", &b, &s);
   test_emit_trace_ray(&b, test_payload_operand(&b, &s));
   test_store_payload_global(&b, &s);

   return s.nir;
}

static nir_shader *
test_build_callable_global(void)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_CALLABLE, "rtc.callable.global", &b, &s);
   test_store_payload_global(&b, &s);

   return s.nir;
}

static nir_shader *
test_build_miss_multi_callable(unsigned call_count, bool recursive)
{
   nir_builder b;
   struct test_stage s;

   test_stage_begin(MESA_SHADER_MISS, "rtc.miss.multi", &b, &s);

   for (unsigned i = 0; i < call_count; i++) {
      test_emit_execute_callable(&b, nir_imm_int(&b, (int)(i & 7u)),
                                 test_payload_operand(&b, &s));
   }
   if (recursive)
      test_emit_trace_ray(&b, test_payload_operand(&b, &s));
   test_store_payload_global(&b, &s);

   return s.nir;
}

static void
test_multi_callable_via_miss(void)
{
   enum { CALLABLES = 8u, CALLS = 16u, STAGES = 2u + CALLABLES,
          GROUPS = 2u + CALLABLES };
   const unsigned gpu_id = 0xa8670005u; /* Valhall v10 */
   const struct panvk_rt_compile_options opts = {
      .sysval_base = TEST_SYSVAL_BASE,
      .table_addr_offset = TEST_TABLE_OFFSET,
   };
   void *mem_ctx = ralloc_context(NULL);
   const struct nir_shader_compiler_options *nir_opts =
      pan_get_nir_shader_compiler_options(PAN_ARCH);

   nir_shader *rgen = test_build_raygen_global();
   nir_shader *miss = test_build_miss_multi_callable(CALLS, true);
   nir_shader *callables[CALLABLES];

   for (unsigned i = 0; i < CALLABLES; i++)
      callables[i] = test_build_callable_global();

   struct panvk_rt_stage stages[STAGES];
   struct panvk_rt_group groups[GROUPS];

   stages[0] = test_stage(rgen, MESA_SHADER_RAYGEN);
   stages[1] = test_stage(miss, MESA_SHADER_MISS);
   for (unsigned i = 0; i < CALLABLES; i++)
      stages[2 + i] = test_stage(callables[i], MESA_SHADER_CALLABLE);

   groups[0] = test_group(1, 0, VK_SHADER_UNUSED_KHR);
   groups[1] = test_group(2, 1, VK_SHADER_UNUSED_KHR);
   for (unsigned i = 0; i < CALLABLES; i++)
      groups[2 + i] = test_group(3 + i, 2 + i, VK_SHADER_UNUSED_KHR);

   struct panvk_rt_pipeline pipeline = {
      .group_count = GROUPS,
      .groups = groups,
      .stage_count = STAGES,
      .stages = stages,
      .is_recursive = true,
      .max_ray_recursion_depth = 2,
   };

   struct panvk_rt_segments segments;
   const clock_t nir_begin = clock();
   const bool split = panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx,
                                               &segments);
   nir_shader *loop = NULL;
   uint32_t scratch_size = 0;

   if (split) {
      pipeline.segments = segments;
      const uint32_t capacity =
         panvk_nir_rt_calls_stack_capacity(&pipeline, 2, false);
      pipeline.stack_capacity = capacity;
      loop = panvk_nir_rt_calls_build_loop(&pipeline, &opts, 0, nir_opts,
                                           capacity, &scratch_size);
   }
   const clock_t nir_end = clock();
   const double nir_ms = 1000.0 * (double)(nir_end - nir_begin) / CLOCKS_PER_SEC;

   CHECK(split, "multi callable via miss: split reported no segment");
   CHECK(loop != NULL, "multi callable via miss: build_loop returned NULL");
   if (loop == NULL) {
      ralloc_free(mem_ctx);
      ralloc_free(rgen);
      ralloc_free(miss);
      for (unsigned i = 0; i < CALLABLES; i++)
         ralloc_free(callables[i]);
      return;
   }

   nir_validate_shader(loop, "multi callable via miss dispatch loop");
   nir_loop *dispatch =
      find_dispatch_loop(&nir_shader_get_entrypoint(loop)->body);
   CHECK(dispatch != NULL,
         "multi callable via miss: the dispatch loop is missing");

   const unsigned loop_instrs = count_shader_instrs(loop);
   const unsigned global_ops = count_shader_global_mem_ops(loop);
   const unsigned scratch_ld =
      count_intrinsics(loop, nir_intrinsic_load_scratch);
   const unsigned scratch_st =
      count_intrinsics(loop, nir_intrinsic_store_scratch);
   CHECK(loop_instrs < 200000u,
         "multi callable via miss: %u instruction(s) in the dispatch loop "
         "(compile blow-up)",
         loop_instrs);
   CHECK(nir_ms < 5000.0,
         "multi callable via miss: NIR split/build took %.1f ms", nir_ms);

   /* 真走一遍 Bifrost（Valhall v10）后端：量编译耗时、二进制、tls 与 spill。
    * 驱动在编译前会做 sysval 降低（panvk_vX_shader.c）并把推常量的 base 折进 offset
    * （lower_load_push_consts）；离线单测没有 panvk 的 sysval 重映射，把三类系统值
    * 改成常量、推常量 base→offset 归零即可让后端断言成立。 */
   nir_shader *bifrost_nir = nir_shader_clone(NULL, loop);
   nir_foreach_function_impl(bimpl, bifrost_nir) {
      nir_foreach_block(block, bimpl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            nir_def *repl = NULL;
            nir_builder pb = nir_builder_at(nir_before_instr(instr));

            switch (intr->intrinsic) {
            case nir_intrinsic_load_base_workgroup_id:
               repl = nir_vec3(&pb, nir_imm_int(&pb, 0), nir_imm_int(&pb, 0),
                               nir_imm_int(&pb, 0));
               break;
            case nir_intrinsic_load_num_workgroups:
               repl = nir_vec3(&pb, nir_imm_int(&pb, 1), nir_imm_int(&pb, 1),
                               nir_imm_int(&pb, 1));
               break;
            case nir_intrinsic_load_workgroup_size:
               repl = nir_vec3(&pb, nir_imm_int(&pb, 16),
                               nir_imm_int(&pb, 1), nir_imm_int(&pb, 1));
               break;
            default:
               break;
            }
            if (repl != NULL) {
               nir_def_rewrite_uses(&intr->def, repl);
               nir_instr_remove(instr);
            }
         }
      }
   }
   nir_foreach_function_impl(bimpl, bifrost_nir) {
      nir_foreach_block(block, bimpl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_push_constant ||
                (nir_intrinsic_base(intr) == 0 &&
                 nir_intrinsic_range(intr) == 0))
               continue;
            if (!nir_src_is_const(intr->src[0]))
               continue;
            nir_builder pb = nir_builder_at(nir_before_instr(instr));
            const unsigned offset =
               nir_intrinsic_base(intr) + nir_src_as_uint(intr->src[0]);
            nir_src_rewrite(&intr->src[0], nir_imm_int(&pb, (int)offset));
            nir_intrinsic_set_base(intr, 0);
            nir_intrinsic_set_range(intr, 0);
         }
      }
   }
   struct pan_spill_stats spills[2] = {{0}, {0}};
   struct pan_compile_inputs inputs = {
      .gpu_id = gpu_id,
      .gpu_variant = 0,
      .spill_stats = spills,
   };
   struct pan_shader_info info = {0};
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   const clock_t comp_begin = clock();
   pan_preprocess_nir(bifrost_nir, gpu_id);
   pan_postprocess_nir(bifrost_nir, gpu_id);
   pan_shader_compile(bifrost_nir, &inputs, &binary, &info);
   const clock_t comp_end = clock();
   const double comp_ms =
      1000.0 * (double)(comp_end - comp_begin) / CLOCKS_PER_SEC;

   printf("multi callable via miss: stages=%u groups=%u segments=%u "
          "loop_instrs=%u global_ops=%u scratch=%u stack=%u scratch_ld=%u "
          "scratch_st=%u nir_ms=%.1f compile_ms=%.1f bin=%u tls=%u regs=%u "
          "spill(ssa=%u/%u lcra=%u/%u rounds=%u fills=%u)\n",
          STAGES, GROUPS, segments.next_segment, loop_instrs, global_ops,
          scratch_size, pipeline.stack_capacity, scratch_ld, scratch_st,
          nir_ms, comp_ms, (unsigned)binary.size, info.tls_size,
          info.work_reg_count, spills[0].ssa_spills, spills[0].ssa_fills,
          spills[0].lcra_spills, spills[0].lcra_fills, spills[0].lcra_rounds,
          spills[0].fills_d0);

   CHECK(binary.size > 0 && info.tls_size > 0,
         "multi callable via miss: empty Bifrost binary (size=%u tls=%u)",
         (unsigned)binary.size, info.tls_size);
   CHECK(comp_ms < 5000.0,
         "multi callable via miss: Bifrost compile took %.1f ms", comp_ms);
   CHECK(spills[0].lcra_rounds < 64u && spills[0].passes < 64u,
         "multi callable via miss: abnormal spill search (lcra_rounds=%u "
         "passes=%u)",
         spills[0].lcra_rounds, spills[0].passes);
   CHECK(info.tls_size < 128u * 1024u,
         "multi callable via miss: excessive tls_size %u", info.tls_size);

   util_dynarray_fini(&binary);
   ralloc_free(bifrost_nir);
   ralloc_free(loop);
   ralloc_free(mem_ctx);
   ralloc_free(rgen);
   ralloc_free(miss);
   for (unsigned i = 0; i < CALLABLES; i++)
      ralloc_free(callables[i]);
}

/* ===== 切分前的定向降法与段号表排序 ===== */

/* 某条内建指令是否落在入口块。入口块即 nir_before_impl 插入的那一块。 */
static bool
intrinsic_in_entry_block(nir_shader *shader, nir_intrinsic_op op)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);
   nir_block *entry = nir_start_block(impl);

   nir_foreach_instr(instr, entry) {
      if (instr->type == nir_instr_type_intrinsic &&
          nir_instr_as_intrinsic(instr)->intrinsic == op)
         return true;
   }

   return false;
}

/* handle 的选择链里有没有 "handle - lo <= span" 的区间比较。 */
static bool
def_has_range(nir_def *def, int64_t span, int64_t lo)
{
   if (def == NULL || nir_def_instr(def)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(def));

   if (alu->op == nir_op_bcsel) {
      if (def_has_range(alu->src[0].src.ssa, span, lo))
         return true;

      return def_has_range(alu->src[1].src.ssa, span, lo) ||
             def_has_range(alu->src[2].src.ssa, span, lo);
   }

   if (alu->op != nir_op_uge)
      return false;

   nir_def *other = NULL;

   for (unsigned s = 0; s < 2; s++) {
      if (nir_src_is_const(alu->src[s].src) &&
          nir_src_as_int(alu->src[s].src) == span)
         other = alu->src[!s].src.ssa;
   }

   if (other == NULL || nir_def_instr(other)->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *diff = nir_instr_as_alu(nir_def_instr(other));

   if (diff->op != nir_op_iadd)
      return false;

   for (unsigned s = 0; s < 2; s++) {
      if (nir_src_is_const(diff->src[s].src) &&
          nir_src_as_int(diff->src[s].src) == -lo)
         return true;
   }

   return false;
}

/* 系统值移到入口：trace_ray 之后、if 里的一条 load_ray_t_min 在切分之前被移到入口，
 * 切分之后开头段有它（在入口块里）、恢复段没有。没移时它随调用之后的代码进恢复段的
 * 嵌套块，两条断言都打红。 */
static void
test_move_sysval_to_entry_position(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_raygen_sysval_after_call(), MESA_SHADER_RAYGEN),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, 0, VK_SHADER_UNUSED_KHR),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "sysval move: split reported no segment");

   CHECK(segments.stages[0].segment_count == 2,
         "sysval move: %u segments, want the opening and one resume",
         segments.stages[0].segment_count);

   if (segments.stages[0].segment_count == 2) {
      nir_shader *opening = segments.stages[0].segments[0].nir;
      nir_shader *resume = segments.stages[0].segments[1].nir;

      nir_validate_shader(opening, "sysval move opening segment");
      nir_validate_shader(resume, "sysval move resume segment");

      CHECK(count_intrinsics(opening, nir_intrinsic_load_ray_t_min) == 1,
            "sysval move: opening segment has %u load_ray_t_min, want 1",
            count_intrinsics(opening, nir_intrinsic_load_ray_t_min));
      CHECK(intrinsic_in_entry_block(opening, nir_intrinsic_load_ray_t_min),
            "sysval move: load_ray_t_min is not in the entry block");
      CHECK(count_intrinsics(resume, nir_intrinsic_load_ray_t_min) == 0,
            "sysval move: resume segment has %u load_ray_t_min, want 0",
            count_intrinsics(resume, nir_intrinsic_load_ray_t_min));
   }

   ralloc_free(mem_ctx);
   ralloc_free(stages[0].nir);
}

/* 命中属性基址换成常数 0：阶段入口那次载入被换成立即数 0，写进存储缓冲的值因此
 * 是常数 0。没换时写下去的是载入指令的结果，不是常数。 */
static void
test_zero_hit_attrib_base_constant(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_closest_hit_hit_attrib_base(),
                 MESA_SHADER_CLOSEST_HIT),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, VK_SHADER_UNUSED_KHR, 0),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "hit attrib base: split reported no segment");

   CHECK(segments.stages[0].segment_count >= 1,
         "hit attrib base: %u segments, want at least the opening segment",
         segments.stages[0].segment_count);

   if (segments.stages[0].segment_count >= 1) {
      nir_shader *opening = segments.stages[0].segments[0].nir;
      nir_def *value = NULL;
      unsigned stores = count_stores_to_var(opening, "rtc.hattr", &value);
      uint32_t got = 0;

      nir_validate_shader(opening, "hit attrib base opening segment");

      CHECK(stores == 1,
            "hit attrib base: %u stores to rtc.hattr, want 1", stores);
      CHECK(def_const_u32(value, &got) && got == 0,
            "hit attrib base: the stored value is not the constant 0 "
            "(panvk_rt_calls_zero_hit_attrib_base must replace the load)");
   }

   ralloc_free(mem_ctx);
   ralloc_free(stages[0].nir);
}

/* 对象在两条调用之外被读：即使 trace 与 execute 紧邻、载荷相同，融合也必须拒绝
 * （panvk_rt_calls_object_used_elsewhere）。融合发生时两条调用合成一条，段数从 3
 * 降到 2、调用点从 2 降到 1。 */
static void
test_hit_object_used_before_refuses_fusion(void)
{
   struct panvk_rt_stage stages[1] = {
      test_stage(test_build_closest_hit_hit_object_read_before(),
                 MESA_SHADER_CLOSEST_HIT),
   };
   struct panvk_rt_group groups[1] = {
      test_group(1, VK_SHADER_UNUSED_KHR, 0),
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
   void *mem_ctx = ralloc_context(NULL);
   struct panvk_rt_segments segments;

   CHECK(panvk_nir_rt_calls_split(&pipeline, &opts, mem_ctx, &segments),
         "hit object read before: split reported no segment");

   CHECK(segments.stages[0].segment_count == 3,
         "hit object read before: %u segments, want 3 (the object is read "
         "outside the two calls, so the calls must not fuse)",
         segments.stages[0].segment_count);
   CHECK(segments.stages[0].call_count == 2,
         "hit object read before: %u call site(s), want 2",
         segments.stages[0].call_count);

   if (segments.stages[0].call_count == 2) {
      CHECK(segments.stages[0].call_sites[0].hit_object_trace &&
               !segments.stages[0].call_sites[0].hit_object_execute,
            "hit object read before: the first call site is not a hit object "
            "trace");
      CHECK(segments.stages[0].call_sites[1].hit_object_execute,
            "hit object read before: the second call site is not a hit "
            "object execute");
   }

   ralloc_free(mem_ctx);
   ralloc_free(stages[0].nir);
}

/* 段号表的排序（panvk_rt_cmp_handle_seg）：同一阶段的三个组句柄按 7、8、9 的次序
 * 进表，排序之后合并成一条"句柄 - 7 <= 2"的区间比较。
 *
 * 判别数据不能依赖 qsort 的不稳定性：这里用**升序**进表的三项，并同时断言没有出现
 * "handle - 8 <= 1"。msvcrt 的 qsort 在相等键（比较器恒 0）时对三项输入实测排成
 * 8、9、7，于是 8 与 9 先合成"handle - 8 <= 1"、7 单独，两条断言因此都打红；真正
 * 的升序排序只生成"handle - 7 <= 2"，没有那条部分合并。若用两项 8、7 进表，比较器
 * 恒 0 时 qsort 实测恰好输出 7、8（与排序完备同形），区间断言被掩盖——这正是返修前
 * 的漏洞。 */
static void
test_segment_handle_range_sort(void)
{
   struct panvk_rt_segment_entry entries[3] = {
      { .handle = 7, .stage = MESA_SHADER_CLOSEST_HIT, .enter_segment = 5 },
      { .handle = 8, .stage = MESA_SHADER_CLOSEST_HIT, .enter_segment = 5 },
      { .handle = 9, .stage = MESA_SHADER_CLOSEST_HIT, .enter_segment = 5 },
   };
   struct panvk_rt_segments segments = {
      .entry_count = 3,
      .entries = entries,
   };
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "rtc.lookup.unsorted");
   nir_def *chain = panvk_nir_rt_calls_segment_for_handle(
      &b, &segments, nir_imm_int(&b, 0), MESA_SHADER_CLOSEST_HIT);

   CHECK(def_has_range(chain, 2, 7),
         "segment lookup: handles 7, 8 and 9 did not sort into one \"handle - 7 "
         "<= 2\" range (panvk_rt_cmp_handle_seg)");
   CHECK(!def_has_range(chain, 1, 8),
         "segment lookup: the lookup has a partial \"handle - 8 <= 1\" range; "
         "the three handles were not sorted into one contiguous range "
         "(panvk_rt_cmp_handle_seg)");

   ralloc_free(b.shader);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   test_segment_table();
   test_segment_lookup();
   test_closest_hit_split();
   test_callable_split();
   test_closest_hit_hit_object_split();
   test_closest_hit_hit_object_fused_split();
   test_closest_hit_hit_object_read_between_split();
   test_move_sysval_to_entry_position();
   test_zero_hit_attrib_base_constant();
   test_hit_object_used_before_refuses_fusion();
   test_segment_handle_range_sort();
   test_payload_base_callee_offset();
   test_zero_group_entry();
   test_dispatch_loop();
   test_loop_end_instr_lowered();
   test_same_trip_resume();
   test_same_trip_many_stages();
   test_unnamed_shader_temp();
   test_stage_locals_not_reallocated_after_stack();
   test_calls_dedup_and_binary_dispatch();
   test_continuation_step_limit();
   test_continuation_threshold();
   test_continuation_swizzle_coverage();
   test_multi_callable_via_miss();

   glsl_type_singleton_decref();

   if (failures) {
      printf("panvk_nir_rt_calls_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_nir_rt_calls_test: PASS (0 checks failed)\n");
   return 0;
}
