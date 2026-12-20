/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* 光追管线循环调度路径的切分：段号表，调用、恢复与段末返回的降低。
 *
 * 参考：
 *   - 切分：mesa:src/compiler/nir/nir_lower_shader_calls.c 第 1923～2058 行（输入
 *     要求、恢复段的生成、两个索引 call_idx 与 stack_size）；哪些指令算调用在第
 *     63～73 行（trace_ray、report_ray_intersection、execute_callable，其中
 *     report_ray_intersection 要求内联，切分对它未实现）；溢出值排在
 *     shader->scratch_size 之后（第 564 行）；
 *   - 切分前把阶段的局部变量与载荷访问降到暂存区：RADV 的 radv_nir_lower_rt_io_cps
 *     （nir/radv_nir_rt_stage_cps.c 第 498～507 行，在切分之前调用：
 *     radv_pipeline_rt.c 第 392 行降 IO、第 432 行切分）；命中阶段的命中属性放在帧的开头：lavapipe
 *     的 lvp_compile_ray_tracing_stages（lvp_ray_tracing_pipeline.c 第 169～180 行，
 *     命中属性的基址取 0 在第 126 行）；
 *   - 选项：RADV 的 radv_pipeline_rt.c 第 416～433 行（32 位偏移的暂存区地址、
 *     对齐、局部化读；向量化回调是 AMD 的，本驱动不给；对齐本驱动取
 *     PANVK_RT_STACK_ALIGNMENT = 4，RADV 用 16）；
 *   - 调用与恢复的降法：RADV 的 nir/radv_nir_rt_stage_cps.c 第 192～258 行
 *     （压栈、返回项、被调者的载荷基址 src - 帧大小 - 16、rt_resume 弹帧、全部暂存区
 *     读写按 stack_ptr 平移；halt 换成 return 在第 172～177 行）；halt 换成 return
 *     另见 lavapipe 的 lvp_ray_tracing_pipeline.c 第 868～874 行；
 *   - 栈放在编译期声明的暂存区里：lavapipe 第 1060、1100～1110 行（栈从静态变量
 *     之后起算，容量在编译期加进 scratch_size，见 panvk_rt_stack.h 的文件头）。
 *     本驱动把栈放在暂存区开头、静态变量排在它之后，栈指针因此从 0 起算，不必像
 *     lavapipe 那样在显式布局之后把栈基址作为常量填回。
 *
 * 与参考不同处：
 *   - 返回项是 32 位段号，不是 64 位的恢复着色器地址：Mali 没有着色器之间的间接
 *     跳转，段的续接由调度循环按段号分派（见 panvk_nir_rt_calls.h 的栈约定）；
 *   - 组句柄到段号的换算按"逐项比较加选择"生成，不查内存里的表：可调用阶段的组
 *     句柄在运行时才知道，表在编译期已知（表项数等于组数）；
 *   - 恢复段开头弹帧、调用点压栈的顺序照 RADV，但开头段里紧跟调用点的 rt_resume
 *     删掉：开头段在调用点结束，不再回到同一条着色器的后面，那个"恢复点"由单独的
 *     恢复段承担；若照降成弹帧执行，栈指针会在进入被调者之前少掉一个帧大小，返回
 *     项就找不到了；
 *   - 载荷与命中属性的基址是两个状态变量（建管线时的降法，见
 *     panvk_vX_rt_pipeline.c 的 panvk_rt_lower_payload_derefs），不是 RADV 的
 *     load_rt_arg_scratch_offset_amd 指令；切分前命中属性的基址换成常数 0，与
 *     lavapipe 相同；
 *   - 任意命中与相交阶段不切段，内联在遍历段里，局部变量是整份着色器的静态变量，
 *     不按栈指针寻址；遍历段因此在遍历期间把载荷基址换成绝对偏移、把命中属性的
 *     基址置成被调一层的帧底（panvk_rt_calls_emit_traversal）；
 *   - 不用 nir_ubfe、nir_ibfe 与任何 *_amd 指令：调用点的两个下标用
 *     nir_intrinsic_call_idx 与 nir_intrinsic_stack_size 取（编译期常量）；
 *   - 一趟里可以连着跑任意多段（"同趟续跑相"，panvk_rt_calls_build_loop 与
 *     panvk_rt_calls_emit_same_trip）：段号若落在最近命中/未命中的开头段或任意一段的
 *     恢复段上，就地接着跑它，跑完再判。于是参考实现的三趟（遍历段、最近命中或未命中
 *     的开头段、调用方的恢复段）在这里只有第一趟：一次 trace_ray 的下降（遍历段加它
 *     选出的进入段）与随后的展开（一层层恢复段）折进同一趟的一串。一棵深度 d 的递归
 *     遍历有 trav = 2^(d+1)-2 个遍历节点，每个遍历节点占一趟，加上最外层光线生成段与
 *     最后那次返回，模型上的趟数是 trav+2（上一轮的两相分派 2×trav+2，再上一轮
 *     3×trav+2；d=15 时 196604 → 131070 → 65536）。注意这是按"每个遍历节点占几趟"推
 *     出来的估计，不是读数：主机解释器实测深度 15 的一条光线 17 趟、漏失光线 3 趟
 *     （tests/panvk_rt_spv_test.c 的 trips_max）；两相分派在同一个夹具上读到 18 趟，
 *     模型里那条 2×trav+2 的曲线因此只用来比形状，不用来算数；
 *   - 恢复段一律进同趟续跑相，不看调用点之后还有没有代码：调用之后那段着色本来就要
 *     跑，只是不再独占一趟。弹帧照旧由这一段的代码做（段首 rt_resume 降成栈指针减帧
 *     大小）、返回项照旧由段末处置弹，栈的约定与栈容量都不变。一趟不会因此变长：发出
 *     trace_ray 的段把段号排成遍历段、发出 execute_callable 的排成可调用阶段的开头段，
 *     两者都不在续跑相的表里，所以这两类调用之后这一趟就结束。
 *
 * 命中对象（SPV_EXT_shader_invocation_reorder）的遍历与执行也是调用点：切分之前把
 * hit_object_trace_ray 换成 trace_ray、hit_object_execute_shader 换成
 * execute_callable（panvk_rt_calls_lower_hit_object_calls），调用点表记下换掉的
 * 原样与命中对象在帧里的偏移。遍历不配色（rt.dispatch 置假），结果在恢复段写回
 * 调用方的命中对象；执行在调用点把对象拷回状态变量，再按命中组句柄排到最近命中或
 * 未命中的开头段。命中对象变量与载荷一样是帧里的功能局部变量。
 */

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "util/hash_table.h"
#include "util/macros.h"
#include "util/u_math.h"

#include "compiler/spirv/spirv.h"

#include "panvk_nir_rt_calls.h"
#include "panvk_rt_launch.h"
#include "panvk_rt_stack.h"

void
panvk_nir_rt_call_state_init(nir_shader *shader,
                             struct panvk_nir_rt_call_state *state)
{
   *state = (struct panvk_nir_rt_call_state){
      .next = nir_variable_create(shader, nir_var_shader_temp, glsl_uint_type(),
                                  PANVK_RT_NEXT_VAR),
      .stack_ptr = nir_variable_create(shader, nir_var_shader_temp,
                                       glsl_uint_type(),
                                       PANVK_RT_STACK_PTR_VAR),
      .dispatch = nir_variable_create(shader, nir_var_shader_temp,
                                      glsl_bool_type(),
                                      PANVK_RT_DISPATCH_VAR),
   };
}

/* ===== 切分前的准备 ===== */

/* 移到入口的系统值：恢复段还要读的那些值必须在入口读一次、由切分存进栈，否则恢复
 * 段里再读时读到的是嵌套的 trace_ray 改写过的那一份。清单与建管线时的
 * panvk_rt_move_sysval_to_entry 相同（panvk_vX_rt_pipeline.c），那里已经做过，这里
 * 再做一遍是幂等的：指令已在入口时移动不改变次序。照 RADV 的
 * should_move_rt_instruction 与 move_rt_instructions（radv_pipeline_rt.c 第 327～
 * 369 行）。 */
static bool
panvk_rt_calls_move_sysval_instr(nir_builder *b, nir_intrinsic_instr *intr,
                                 UNUSED void *data)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_load_shader_record_ptr:
   case nir_intrinsic_load_ray_flags:
   case nir_intrinsic_load_ray_object_origin:
   case nir_intrinsic_load_ray_world_origin:
   case nir_intrinsic_load_ray_t_min:
   case nir_intrinsic_load_ray_object_direction:
   case nir_intrinsic_load_ray_world_direction:
   case nir_intrinsic_load_ray_t_max:
   case nir_intrinsic_load_primitive_id:
   case nir_intrinsic_load_instance_id:
   case nir_intrinsic_load_ray_instance_custom_index:
   case nir_intrinsic_load_ray_geometry_index:
   case nir_intrinsic_load_ray_hit_kind:
   case nir_intrinsic_load_ray_world_to_object:
   case nir_intrinsic_load_ray_object_to_world:
   case nir_intrinsic_load_cull_mask:
      nir_instr_move(nir_before_impl(b->impl), &intr->instr);
      return true;
   default:
      return false;
   }
}

/* 命中属性的基址换成常数 0：命中阶段把命中属性放在自己帧的开头（见
 * panvk_rt_calls_lower_stage_io），与 lavapipe 的 lvp_lower_ray_tracing_derefs 给命中
 * 属性取立即数 0 相同（lvp_ray_tracing_pipeline.c 第 126 行）。建管线时的降法只在
 * 阶段入口读一次这个固定名变量（panvk_vX_rt_pipeline.c 的
 * panvk_rt_lower_payload_derefs），这里换掉那一次读。 */
static bool
panvk_rt_calls_zero_hit_attrib_base(nir_builder *b, nir_intrinsic_instr *intr,
                                    UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_deref)
      return false;

   nir_variable *var = nir_intrinsic_get_var(intr, 0);

   if (var == NULL || var->name == NULL ||
       strcmp(var->name, PANVK_RT_HIT_ATTRIB_BASE_VAR) != 0)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_intN_t(b, 0, intr->def.bit_size));

   return true;
}

/* ===== 命中对象的调用点 ===== */

/* 切分认识的调用：trace_ray、execute_callable，以及换成它们之前的命中对象两条。 */
static bool
panvk_rt_calls_is_call(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_trace_ray:
   case nir_intrinsic_execute_callable:
   case nir_intrinsic_hit_object_trace_ray:
   case nir_intrinsic_hit_object_execute_shader:
      return true;
   default:
      return false;
   }
}

/* 命中对象在调用方帧里的偏移：显式布局给的值（nir_lower_vars_to_explicit_types 把
 * 功能局部变量的帧内偏移写在 driver_location，与载荷变量的偏移同一处）。切分之前
 * 命中对象变量已整体降到帧里（见 panvk_rt_calls_lower_stage_io），只剩这条调用还
 * 引用它。 */
static uint32_t
panvk_rt_calls_object_offset(nir_intrinsic_instr *intr)
{
   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   nir_variable *var =
      deref != NULL ? nir_deref_instr_get_variable(deref) : NULL;

   assert(var != NULL && var->data.mode == nir_var_function_temp);

   return var->data.driver_location;
}

/* hit_object_trace_ray 换成 trace_ray：操作数一一对应，两个打包成 uvec2 的下标
 * （sbtRecordOffset、sbtRecordStride）拆开。截位与内联时的做法相同，由
 * panvk_rt_calls_lower_trace_ray 做。 */
static void
panvk_rt_calls_rewrite_hit_object_trace(nir_builder *b,
                                        nir_intrinsic_instr *intr)
{
   nir_def *sbt = intr->src[4].ssa;
   nir_intrinsic_instr *trace =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_trace_ray);

   trace->src[0] = nir_src_for_ssa(intr->src[1].ssa); /* 加速结构 */
   trace->src[1] = nir_src_for_ssa(intr->src[2].ssa); /* 光线标志 */
   trace->src[2] = nir_src_for_ssa(intr->src[3].ssa); /* 剔除掩码 */
   trace->src[3] = nir_src_for_ssa(nir_channel(b, sbt, 0));
   trace->src[4] = nir_src_for_ssa(nir_channel(b, sbt, 1));
   trace->src[5] = nir_src_for_ssa(intr->src[5].ssa); /* 未命中下标 */
   trace->src[6] = nir_src_for_ssa(intr->src[6].ssa); /* 起点 */
   trace->src[7] = nir_src_for_ssa(intr->src[7].ssa); /* tmin */
   trace->src[8] = nir_src_for_ssa(intr->src[8].ssa); /* 方向 */
   trace->src[9] = nir_src_for_ssa(intr->src[9].ssa); /* tmax */
   trace->src[10] = nir_src_for_ssa(intr->src[10].ssa); /* 载荷 */

   nir_builder_instr_insert(b, &trace->instr);
   nir_instr_remove(&intr->instr);
}

/* hit_object_execute_shader 换成 execute_callable：载荷原样，下标不用（命中对象执行
 * 按对象里记下的命中组句柄分派，与可调用表的寻址无关）。 */
static void
panvk_rt_calls_rewrite_hit_object_execute(nir_builder *b,
                                          nir_intrinsic_instr *intr)
{
   nir_intrinsic_instr *call =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_execute_callable);

   call->src[0] = nir_src_for_ssa(nir_imm_int(b, 0));
   call->src[1] = nir_src_for_ssa(intr->src[1].ssa);

   nir_builder_instr_insert(b, &call->instr);
   nir_instr_remove(&intr->instr);
}

/* 命中对象要一路跨到 execute 的调用才需要留在帧里。命中对象的两条调用紧邻、对象
 * 只被它们引用时，两者合起来就是一条普通 trace_ray：遍历之后照样按命中组进最近
 * 命中或未命中、着色、再回到调用方的恢复段，与 execute 那一路逐条相同（execute 也
 * 按同一个命中组句柄选段、空对象不跑，而 hit_object_trace_ray 记出的对象只可能是
 * 命中或未命中）。融合之后对象不再跨调用点存活，它的帧空间也就不会被显式布局算进
 * 阶段的栈大小（见 panvk_rt_calls_lower_stage_io）。
 *
 * 融合的四个条件，缺一不可：
 *   - execute 紧跟 trace（同一个基本块里的下一条指令，中间没有重排）；
 *   - 两条调用的第一源是同一个命中对象变量；
 *   - 两条调用的载荷是同一个值（execute 交回最命中的载荷就是 trace 交下去的那一份）；
 *   - 对象除这两条调用之外没有任何读写（is_empty、Get*、SetShaderBindingTableRecordIndex
 *     一类的读取与写入都会留下从对象变量出发的解引用）。
 * 任何一条不成立就保留两条调用（对象留在帧里，见 struct panvk_rt_call_site）。
 */

/* deref 链的根变量（穿过 cast/struct/array 解引用）。 */
static nir_variable *
panvk_rt_calls_deref_root_variable(nir_deref_instr *deref)
{
   while (deref != NULL && deref->deref_type != nir_deref_type_var)
      deref = nir_src_as_deref(deref->parent);

   return deref != NULL ? deref->var : NULL;
}

static bool
panvk_rt_calls_object_used_elsewhere(nir_function_impl *impl,
                                     nir_variable *var,
                                     nir_intrinsic_instr *trace,
                                     nir_intrinsic_instr *execute)
{
   nir_deref_instr *trace_object = nir_src_as_deref(trace->src[0]);
   nir_deref_instr *execute_object = nir_src_as_deref(execute->src[0]);

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_deref)
            continue;

         nir_deref_instr *deref = nir_instr_as_deref(instr);

         if (panvk_rt_calls_deref_root_variable(deref) != var)
            continue;

         /* 两条调用自己的对象操作数（src[0]）是允许的；再由它们往下的 cast/struct 链
          * 会算作"别处用了对象"，融合因此不成立。 */
         if (deref == trace_object || deref == execute_object)
            continue;

         return true;
      }
   }

   return false;
}

/* trace 后面紧跟的那条 execute（同一个对象、同一个载荷、对象别处不用时），没有
 * 时返回 NULL。
 *
 * 两条之间允许夹着解引用指令：解引用本身不产生读写，对象的两条调用之间夹的往往
 * 正是 execute 自己的对象操作数那条（替每个人建一条 deref_var，见
 * panvk_hit_object_lower_instr），以及载荷、存储缓冲一类的解引用。若中间夹着
 * 对象字段的解引用（读了 is_empty、Get* 一类），panvk_rt_calls_object_used_elsewhere
 * 会把它算作"别处用了对象"而拒绝融合。 */
static nir_intrinsic_instr *
panvk_rt_calls_fusable_execute(nir_function_impl *impl,
                               nir_intrinsic_instr *trace)
{
   nir_instr *next = nir_instr_next(&trace->instr);

   while (next != NULL && next->type == nir_instr_type_deref)
      next = nir_instr_next(next);

   if (next == NULL || next->type != nir_instr_type_intrinsic)
      return NULL;

   nir_intrinsic_instr *execute = nir_instr_as_intrinsic(next);

   if (execute->intrinsic != nir_intrinsic_hit_object_execute_shader)
      return NULL;

   /* 载荷：execute 交回命中着色的载荷必须就是 trace 交下去的那一份 */
   if (trace->src[10].ssa != execute->src[1].ssa)
      return NULL;

   nir_variable *trace_var =
      panvk_rt_calls_deref_root_variable(nir_src_as_deref(trace->src[0]));
   nir_variable *execute_var =
      panvk_rt_calls_deref_root_variable(nir_src_as_deref(execute->src[0]));

   if (trace_var == NULL || trace_var != execute_var)
      return NULL;

   if (panvk_rt_calls_object_used_elsewhere(impl, trace_var, trace, execute))
      return NULL;

   return execute;
}

/* 把紧邻、对象别处不用的命中对象 trace 与 execute 融合成一条普通 trace_ray：
 * trace 换成 trace_ray 指令，execute 删掉。融合之后对象变量不再被引用，一并删除。
 * 判据见上面的条件；上界按调用的条数给，融合只会让它变少。 */
static void
panvk_rt_calls_fuse_hit_object_calls(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   uint32_t instr_count = 0;
   uint32_t fused_count = 0;

   if (impl == NULL)
      return;

   nir_foreach_block(block, impl)
      instr_count += (uint32_t)exec_list_length(&block->instr_list);

   nir_intrinsic_instr **traces =
      ralloc_array(impl, nir_intrinsic_instr *, MAX2(instr_count, 1));
   nir_intrinsic_instr **executes =
      ralloc_array(impl, nir_intrinsic_instr *, MAX2(instr_count, 1));

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != nir_intrinsic_hit_object_trace_ray)
            continue;

         nir_intrinsic_instr *execute =
            panvk_rt_calls_fusable_execute(impl, intr);

         if (execute == NULL)
            continue;

         traces[fused_count] = intr;
         executes[fused_count] = execute;
         fused_count++;
      }
   }

   for (uint32_t i = 0; i < fused_count; i++) {
      nir_builder b = nir_builder_at(nir_before_instr(&traces[i]->instr));

      panvk_rt_calls_rewrite_hit_object_trace(&b, traces[i]);
   }

   for (uint32_t i = 0; i < fused_count; i++)
      nir_instr_remove(&executes[i]->instr);

   ralloc_free(traces);
   ralloc_free(executes);

   /* 融合之后对象变量不再被引用：立即删掉，显式布局才不会给它留帧空间。切分之前的
    * 局部变量都在这里，删的只是没有引用的一条。 */
   if (fused_count > 0)
      nir_remove_dead_variables(nir, nir_var_function_temp, NULL);
}

/* 切分之前的调用点改写：把命中对象的两条调用换成切分认识的通用调用，并按调用点的
 * 次序把原样与对象偏移记进 out->call_sites（下标就是切分给的 call_idx）。
 *
 * 必须排在显式布局之后（读对象在帧里的偏移）、降到暂存区读写之前（载荷的 deref
 * 还要由那一步换成偏移）。换掉之后命中对象变量不再被引用，随后的
 * nir_remove_dead_variables 把它删掉：它已经整体降到帧里，只剩这份偏移。
 *
 * 次序与 nir_lower_shader_calls 的 call_idx 相同：两者都按块与块内指令的次序数。 */
static void
panvk_rt_calls_lower_hit_object_calls(nir_shader *nir,
                                      struct panvk_rt_stage_segments *out,
                                      void *mem_ctx)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   uint32_t count = 0;

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_intrinsic &&
             panvk_rt_calls_is_call(nir_instr_as_intrinsic(instr)->intrinsic))
            count++;
      }
   }

   out->call_count = count;
   out->call_sites =
      rzalloc_array(mem_ctx, struct panvk_rt_call_site, MAX2(count, 1));

   uint32_t index = 0;

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (!panvk_rt_calls_is_call(intr->intrinsic))
            continue;

         struct panvk_rt_call_site *site = &out->call_sites[index++];

         if (intr->intrinsic == nir_intrinsic_hit_object_trace_ray) {
            site->hit_object_trace = true;
            site->object_offset = panvk_rt_calls_object_offset(intr);
         } else if (intr->intrinsic ==
                    nir_intrinsic_hit_object_execute_shader) {
            site->hit_object_execute = true;
            site->object_offset = panvk_rt_calls_object_offset(intr);
         } else {
            continue;
         }

         nir_builder b = nir_builder_at(nir_before_instr(&intr->instr));

         if (site->hit_object_trace)
            panvk_rt_calls_rewrite_hit_object_trace(&b, intr);
         else
            panvk_rt_calls_rewrite_hit_object_execute(&b, intr);
      }
   }

   assert(index == count);
}

/* 切分前把阶段的局部变量、载荷与命中属性的访问降成暂存区读写，照 RADV 的
 * radv_nir_lower_rt_io_cps（radv_nir_rt_stage_cps.c 第 498～507 行，在
 * nir_lower_shader_calls 之前调用）。
 *
 * 必须在切分之前做：切分把调用点之后的代码复制成恢复段，跨过调用点的值只有 SSA 值
 * 会被存进栈并在恢复段取回；函数局部变量不在其中，每一段各自得到一份互不相干的
 * 副本，开头段写进局部变量的值（例如光线生成交给 trace_ray 的载荷）在恢复段里
 * 读不到。降成暂存区读写之后，这些变量住在本层的帧里（帧底由
 * panvk_rt_calls_add_stack_base 接上栈指针），跨过调用点仍在原处；切分自己的溢出值
 * 排在 scratch_size 之后，不与它们重叠。
 *
 * 最近命中阶段的帧开头留 hit_attrib_reserve 字节给命中属性（该管线各阶段声明的
 * 命中属性块大小，见 panvk_nir_rt_calls_hit_attrib_reserve），局部变量从它之后排起，
 * 与 lavapipe 给任意命中、最近命中与相交阶段预置 LVP_RAY_HIT_ATTRIBS_SIZE 相同
 * （lvp_ray_tracing_pipeline.c 第 169～177 行）；遍历段把命中属性写在被调一层的
 * 帧底，最近命中段因此在偏移 0 处读到它。
 *
 * 载荷的访问降成"rt_payload_base + 偏移"的暂存区读写，rt_payload_base 是调用方交来
 * 的相对本层帧底的偏移（panvk_rt_calls_callee_payload）；trace_ray 与
 * execute_callable 的载荷操作数是调用方载荷变量的 deref，这一步把它换成该变量在
 * 本层帧里的偏移。 */
static void
panvk_rt_calls_lower_stage_io(nir_shader *nir, mesa_shader_stage kind,
                              struct panvk_rt_stage_segments *out,
                              uint32_t hit_attrib_reserve, void *mem_ctx)
{
   nir->scratch_size =
      kind == MESA_SHADER_CLOSEST_HIT ? hit_attrib_reserve : 0;

   /* 紧邻的命中对象 trace 与 execute 先融合成一条普通 trace_ray：对象因此不再跨调用点
    * 存活，下面重排偏移时它的帧空间不进 scratch_size（见
    * panvk_rt_calls_fuse_hit_object_calls）。 */
   panvk_rt_calls_fuse_hit_object_calls(nir);

   /* 建管线时的显式布局从 0 起排过一次（panvk_rt_pipeline_prepare_stage），这里按
    * 上面定的起点重排；变量的类型已是显式的，只有偏移会变。 */
   NIR_PASS(_, nir, nir_lower_vars_to_explicit_types, nir_var_function_temp,
            glsl_get_natural_size_align_bytes);

   /* 命中对象的两条调用换成切分认识的通用调用，对象在帧里的偏移记进调用点表。
    * 排在显式布局之后（读偏移）与降到暂存区读写之前（载荷的 deref 还要换）。 */
   panvk_rt_calls_lower_hit_object_calls(nir, out, mem_ctx);

   NIR_PASS(_, nir, nir_shader_intrinsics_pass,
            panvk_rt_calls_zero_hit_attrib_base, nir_metadata_control_flow,
            NULL);
   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_function_temp,
            nir_address_format_32bit_offset);
   NIR_PASS(_, nir, nir_remove_dead_derefs);

   /* 所有函数局部变量的读写均已降成帧内暂存区偏移，变量本身不再被引用（命中对象
    * 变量在调用点改写之后也没有引用了）；立即删除，避免切分把它们复制到每个恢复
    * 段、再被建循环在栈容量之后重复分配暂存区。 */
   NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_function_temp, NULL);
}

/* 四类可切的阶段。相交与任意命中不切（见 panvk_nir_rt_calls.h），其余的阶段种类
 * （库管线里不该有的种类）也不切。 */
static bool
panvk_rt_stage_is_split(mesa_shader_stage stage)
{
   switch (stage) {
   case MESA_SHADER_RAYGEN:
   case MESA_SHADER_CLOSEST_HIT:
   case MESA_SHADER_MISS:
   case MESA_SHADER_CALLABLE:
      return true;
   default:
      return false;
   }
}

/* ===== 栈与调用 ===== */

struct panvk_rt_calls_lower_ctx {
   const struct panvk_rt_segments *segments;
   struct panvk_nir_rt_state *state;
   struct panvk_nir_rt_call_state *calls;

   /* 本段所在阶段的调用点表，按 call_idx 排（见 struct panvk_rt_call_site） */
   const struct panvk_rt_call_site *call_sites;

   /* 本段所在阶段的开头段号 */
   uint32_t first_segment;

   /* 本段是不是开头段。开头段在调用点结束，里面紧跟调用点的 rt_resume 是切分留下
    * 的"恢复点"标记，删掉而不是降成弹帧（见文件头）。 */
   bool opening;

   /* 可调用阶段的着色器表项地址 */
   const struct panvk_rt_compile_options *opts;

   /* 本段所在阶段的栈大小，降调用点时按"帧 + 返回项"取最大值（见
    * panvk_rt_calls_note_call） */
   uint32_t *stack_size;
};

/* 一个调用点的栈帧字节数：切分量的栈大小，按 PANVK_RT_STACK_ALIGNMENT 对齐。切分
 * 本身已按对齐排过偏移，这里再对齐一次与 RADV 的写法相同。 */
static uint32_t
panvk_rt_call_frame_size(nir_intrinsic_instr *intr)
{
   return align(nir_intrinsic_stack_size(intr), PANVK_RT_STACK_ALIGNMENT);
}

/* 压栈：让过本调用点的栈帧，在 PANVK_RT_STACK_ALIGNMENT 对齐处存返回项（恢复段号），
 * 再让过返回项。
 *
 * 返回项是"调用点的恢复段"的段号：段号从开头段号起按调用点的次序排，第 i 个调用
 * 点的恢复段是 first_segment + 1 + i（切分按调用点在着色器里的次序给 call_idx，
 * 恢复段与它一一对应）。 */
static void
panvk_rt_calls_push_frame(nir_builder *b,
                          const struct panvk_rt_calls_lower_ctx *ctx,
                          nir_intrinsic_instr *intr)
{
   const uint32_t size = panvk_rt_call_frame_size(intr);
   nir_def *stack_ptr = nir_load_var(b, ctx->calls->stack_ptr);
   nir_def *frame = nir_iadd_imm(b, stack_ptr, (int)size);

   nir_store_var(b, ctx->calls->stack_ptr, frame, 0x1);
   nir_store_scratch(b,
                     nir_imm_int(b, (int)(ctx->first_segment + 1 +
                                          nir_intrinsic_call_idx(intr))),
                     frame, .align_mul = PANVK_RT_STACK_ALIGNMENT,
                     .write_mask = 0x1);
   nir_store_var(b, ctx->calls->stack_ptr,
                 nir_iadd_imm(b, frame, (int)PANVK_RT_STACK_ALIGNMENT), 0x1);
}

/* 记下一个调用点占的栈：帧加 PANVK_RT_STACK_ALIGNMENT 字节返回项。阶段的栈大小取
 * 它与阶段自身局部变量（切分前的 scratch_size）的最大值，见 panvk_nir_rt_calls.h
 * 的栈约定。与 RADV 的 vars->stack_size = MAX2(vars->stack_size, size + 16) 相同
 * （radv_nir_rt_stage_cps.c 第 207、222 行；RADV 的 16 是 64 位地址的返回项，
 * 这里是 4 字节段号）。 */
static void
panvk_rt_calls_note_call(const struct panvk_rt_calls_lower_ctx *ctx,
                         nir_intrinsic_instr *intr)
{
   *ctx->stack_size =
      MAX2(*ctx->stack_size,
           panvk_rt_call_frame_size(intr) + PANVK_RT_STACK_ALIGNMENT);
}

/* 被调一层的载荷基址：操作数是调用方载荷变量在调用方帧里的偏移（切分前
 * nir_lower_explicit_io 把这个 deref 换成了偏移），减去本调用点压下的帧与返回项，
 * 得到相对被调一层帧底的偏移。被调段的暂存区读写按它自己的栈指针平移
 * （panvk_rt_calls_add_stack_base），两者相加正好落回调用方的载荷变量。与 RADV 的
 * vars->arg = src - size - 16 相同（radv_nir_rt_stage_cps.c 第 205、220 行；16 是
 * RADV 的返回项，这里换成 PANVK_RT_STACK_ALIGNMENT）。 */
static nir_def *
panvk_rt_calls_callee_payload(nir_builder *b, nir_intrinsic_instr *intr,
                              nir_def *payload)
{
   return nir_iadd_imm(b, payload,
                       -(int)(panvk_rt_call_frame_size(intr) +
                              PANVK_RT_STACK_ALIGNMENT));
}

/* 命中对象在本层帧里的地址：栈指针加对象在帧里的偏移。调用方帧里取（压栈之前），
 * 或弹帧之后取（恢复段），两者栈指针都正好是那个帧底。 */
static nir_def *
panvk_rt_calls_object_addr(nir_builder *b,
                           const struct panvk_rt_calls_lower_ctx *ctx,
                           uint32_t offset)
{
   return nir_iadd_imm(b, nir_load_var(b, ctx->calls->stack_ptr), (int)offset);
}

/* 一条 trace_ray 换成：压栈、被调者的载荷基址、本次光线的参数、段号改成遍历段。
 * 操作数的截位与单体路径相同（sbtRecordOffset 与 sbtRecordStride 只取低 4 位、
 * missIndex 只取低 16 位）。实例地址先用加速结构的地址顶着，命中之前读它时不会落
 * 到空指针上（与 trace_ray 内联时的做法相同）。
 *
 * 命中对象的 hit_object_trace_ray 也走这一条（切分之前已换成 trace_ray）：区别只在
 * 遍历之后不配色，rt.dispatch 置假，遍历段跑完直接回到本调用点的恢复段。 */
static void
panvk_rt_calls_lower_trace_ray(nir_builder *b, nir_intrinsic_instr *intr,
                               const struct panvk_rt_calls_lower_ctx *ctx)
{
   struct panvk_nir_rt_state *state = ctx->state;
   const struct panvk_rt_call_site *site =
      &ctx->call_sites[nir_intrinsic_call_idx(intr)];

   nir_def *accel_struct = intr->src[0].ssa;
   nir_def *payload =
      panvk_rt_calls_callee_payload(b, intr, intr->src[10].ssa);

   panvk_rt_calls_note_call(ctx, intr);
   panvk_rt_calls_push_frame(b, ctx, intr);

   nir_store_var(b, state->payload_base, payload, 0x1);
   nir_store_var(b, state->flags, intr->src[1].ssa, 0x1);
   nir_store_var(b, state->cull_mask, intr->src[2].ssa, 0x1);
   nir_store_var(b, state->sbt_offset,
                 nir_iand_imm(b, intr->src[3].ssa, 0xfu), 0x1);
   nir_store_var(b, state->sbt_stride,
                 nir_iand_imm(b, intr->src[4].ssa, 0xfu), 0x1);
   nir_store_var(b, state->miss_index,
                 nir_iand_imm(b, intr->src[5].ssa, 0xffffu), 0x1);
   nir_store_var(b, state->origin, intr->src[6].ssa, 0x7);
   nir_store_var(b, state->tmin, intr->src[7].ssa, 0x1);
   nir_store_var(b, state->dir, intr->src[8].ssa, 0x7);
   nir_store_var(b, state->tmax, intr->src[9].ssa, 0x1);
   nir_store_var(b, state->hit, nir_imm_false(b), 0x1);
   nir_store_var(b, state->instance_addr, accel_struct, 0x1);
   nir_store_var(b, ctx->calls->dispatch,
                 site->hit_object_trace ? nir_imm_false(b) : nir_imm_true(b),
                 0x1);

   /* 段号改成遍历段：遍历段跑完再按命中组或未命中排到最近命中或未命中的开头段 */
   nir_store_var(b, ctx->calls->next,
                 nir_imm_int(b, (int)PANVK_RT_SEGMENT_TRAVERSAL), 0x1);
}

/* 一条 hit_object_execute_shader 换成：取命中对象在调用方帧里的地址、压栈、把对象
 * 拷回状态变量（含把命中属性写回被调一层的帧底）、按种类与着色器表下标选下一段。
 *
 * 对象在压栈之前读：那时栈指针是调用方的帧底。命中属性区与最近命中段同一处
 * （被调一层的帧底），空对象不跑、SkipClosestHitShader 置位时也不跑，两种情况都
 * 留下返回标记，段在这里结束、循环弹掉返回项回到调用方的恢复段。
 *
 * 段号按命中记录里的组句柄取（与遍历段的着色分派同一个算式）：命中对象里记着命中时
 * 的着色器表下标，从这里查命中表的表项。 */
static void
panvk_rt_calls_lower_hit_object_execute(
   nir_builder *b, nir_intrinsic_instr *intr,
   const struct panvk_rt_calls_lower_ctx *ctx)
{
   struct panvk_nir_rt_state *state = ctx->state;
   const struct panvk_rt_call_site *site =
      &ctx->call_sites[nir_intrinsic_call_idx(intr)];

   nir_def *object_addr =
      panvk_rt_calls_object_addr(b, ctx, site->object_offset);
   nir_def *payload =
      panvk_rt_calls_callee_payload(b, intr, intr->src[1].ssa);

   panvk_rt_calls_note_call(ctx, intr);
   panvk_rt_calls_push_frame(b, ctx, intr);

   /* 被调一层的帧底：命中属性写在这里，最近命中段在它自己帧的偏移 0 处读到 */
   nir_store_var(b, state->hit_attrib_base,
                 nir_load_var(b, ctx->calls->stack_ptr), 0x1);

   nir_deref_instr *object = panvk_nir_rt_hit_object_deref(b, object_addr);
   nir_def *kind =
      panvk_nir_rt_hit_object_load_state(b, object, state, payload);

   nir_push_if(b, nir_load_var(b, state->hit));
   {
      nir_def *skip_chit =
         nir_test_mask(b, nir_load_var(b, state->flags),
                       SpvRayFlagsSkipClosestHitShaderKHRMask);

      nir_push_if(b, nir_inot(b, skip_chit));
      {
         struct panvk_rt_sbt_entry chit = panvk_nir_rt_load_sbt_entry(
            b, ctx->opts, PANVK_RT_SBT_HIT,
            nir_load_var(b, state->sbt_index));

         nir_store_var(b, state->shader_record_ptr, chit.record_ptr, 0x1);
         nir_store_var(b, ctx->calls->next,
                       panvk_nir_rt_calls_segment_for_handle(
                          b, ctx->segments, chit.handle,
                          MESA_SHADER_CLOSEST_HIT),
                       0x1);
      }
      nir_pop_if(b, NULL);
   }
   nir_push_else(b, NULL);
   {
      nir_push_if(b, nir_ieq_imm(b, kind, PANVK_HIT_OBJECT_MISS));
      {
         struct panvk_rt_sbt_entry miss = panvk_nir_rt_load_sbt_entry(
            b, ctx->opts, PANVK_RT_SBT_MISS,
            nir_load_var(b, state->miss_index));

         nir_store_var(b, state->shader_record_ptr, miss.record_ptr, 0x1);
         nir_store_var(b, ctx->calls->next,
                       panvk_nir_rt_calls_segment_for_handle(
                          b, ctx->segments, miss.handle, MESA_SHADER_MISS),
                       0x1);
      }
      nir_pop_if(b, NULL);
   }
   nir_pop_if(b, NULL);
}

/* 一条 execute_callable 换成：压栈、可调用表项给出的记录指针、被调者的载荷基址、
 * 段号改成可调用阶段的开头段。段号按组句柄从表里取：句柄在运行时来自着色器表，
 * 表项在编译期已知。载荷基址的算法与 trace_ray 相同。 */
static void
panvk_rt_calls_lower_execute_callable(
   nir_builder *b, nir_intrinsic_instr *intr,
   const struct panvk_rt_calls_lower_ctx *ctx)
{
   nir_def *payload =
      panvk_rt_calls_callee_payload(b, intr, intr->src[1].ssa);

   panvk_rt_calls_note_call(ctx, intr);
   panvk_rt_calls_push_frame(b, ctx, intr);

   struct panvk_rt_sbt_entry entry = panvk_nir_rt_load_sbt_entry(
      b, ctx->opts, PANVK_RT_SBT_CALLABLE, intr->src[0].ssa);

   nir_store_var(b, ctx->state->shader_record_ptr, entry.record_ptr, 0x1);
   nir_store_var(b, ctx->state->payload_base, payload, 0x1);
   nir_store_var(b, ctx->calls->next,
                 panvk_nir_rt_calls_segment_for_handle(
                    b, ctx->segments, entry.handle, MESA_SHADER_CALLABLE),
                 0x1);
}

/* 逐条降低：段末的 halt 换成 return，三个调用与恢复的指令换成栈操作。 */
static bool
panvk_rt_calls_lower_instr(nir_builder *b, nir_instr *instr, void *data)
{
   struct panvk_rt_calls_lower_ctx *ctx = data;

   if (instr->type == nir_instr_type_jump) {
      nir_jump_instr *jump = nir_instr_as_jump(instr);

      if (jump->type != nir_jump_halt)
         return false;

      /* 段在这里结束，回到调度循环。剩下的判断（弹栈或退出）由循环按 rt.next 做 */
      jump->type = nir_jump_return;

      return true;
   }

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_rt_trace_ray:
      panvk_rt_calls_lower_trace_ray(b, intr, ctx);
      nir_instr_remove(&intr->instr);
      return true;
   case nir_intrinsic_rt_execute_callable:
      /* 命中对象的 hit_object_execute_shader 也走这一条（切分之前已换成
       * execute_callable），按调用点表分到对象执行那一路 */
      if (ctx->call_sites[nir_intrinsic_call_idx(intr)].hit_object_execute)
         panvk_rt_calls_lower_hit_object_execute(b, intr, ctx);
      else
         panvk_rt_calls_lower_execute_callable(b, intr, ctx);

      nir_instr_remove(&intr->instr);
      return true;
   case nir_intrinsic_rt_resume: {
      if (ctx->opening) {
         /* 开头段紧跟调用点的恢复点：段在调用点结束，这里不再继续（见文件头） */
         nir_instr_remove(&intr->instr);
         return true;
      }

      const uint32_t size = panvk_rt_call_frame_size(intr);
      nir_def *stack_ptr = nir_load_var(b, ctx->calls->stack_ptr);

      nir_store_var(b, ctx->calls->stack_ptr,
                    nir_iadd_imm(b, stack_ptr, -(int)size), 0x1);

      /* 命中对象的遍历在调用点结束：恢复段开头把这次遍历的结果写进调用方的命中
       * 对象。弹帧之后栈指针正好是调用方的帧底，对象在它里面。 */
      const struct panvk_rt_call_site *site =
         &ctx->call_sites[nir_intrinsic_call_idx(intr)];

      if (site->hit_object_trace) {
         nir_deref_instr *object = panvk_nir_rt_hit_object_deref(
            b, panvk_rt_calls_object_addr(b, ctx, site->object_offset));

         panvk_nir_rt_hit_object_store_state(b, object, ctx->state);
      }

      nir_instr_remove(&intr->instr);
      return true;
   }
   default:
      return false;
   }
}

/* 给段里的暂存区读写接上运行时的栈指针。段里的暂存区读写全部是相对本层帧底的
 * 偏移：阶段的局部变量（切分前降到暂存区，命中阶段从命中属性区之后排起）、命中
 * 属性（基址 0）、载荷（基址是调用方交来的相对偏移）与切分存下的溢出值；运行时的
 * 位置是 rt.stack_ptr 加上这个偏移。与 RADV 的 radv_lower_rt_instruction 里
 * load_scratch/store_scratch 一支相同（radv_nir_rt_stage_cps.c 第 250～258 行）。
 *
 * 本文件生成的返回项读写用绝对偏移，在下一趟生成，不受本趟影响。 */
static bool
panvk_rt_calls_add_stack_base(nir_builder *b, nir_intrinsic_instr *intr,
                              void *data)
{
   nir_variable *stack_ptr = data;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_scratch:
      b->cursor = nir_before_instr(&intr->instr);
      nir_src_rewrite(&intr->src[0],
                      nir_iadd(b, nir_load_var(b, stack_ptr),
                               intr->src[0].ssa));
      return true;
   case nir_intrinsic_store_scratch:
      b->cursor = nir_before_instr(&intr->instr);
      nir_src_rewrite(&intr->src[1],
                      nir_iadd(b, nir_load_var(b, stack_ptr),
                               intr->src[1].ssa));
      return true;
   default:
      return false;
   }
}

/* 一个段的整套降低：接栈指针、降调用与恢复与段末返回、进入处置返回标记。 */
static void
panvk_rt_calls_lower_segment(struct panvk_rt_segment *segment,
                             struct panvk_rt_calls_lower_ctx *ctx)
{
   nir_shader *nir = segment->nir;

   nir_shader_intrinsics_pass(nir, panvk_rt_calls_add_stack_base,
                              nir_metadata_control_flow, ctx->calls->stack_ptr);

   nir_shader_instructions_pass(nir, panvk_rt_calls_lower_instr,
                                nir_metadata_control_flow, ctx);

   /* 命中对象的恢复段会新加 if（按命中标记写命中信息、按种类选下一段），控制流因此
    * 变了：上面两遍按"只加直线指令"保留了控制流元数据，这里作废，交给下一次校验与
    * 建循环重新算。 */
   nir_progress(true, nir_shader_get_entrypoint(nir), nir_metadata_none);

   /* 段进入时先置返回标记：这一段没有发出调用时，循环据此弹栈并回到外层 */
   nir_builder b =
      nir_builder_at(nir_before_impl(nir_shader_get_entrypoint(nir)));

   nir_store_var(&b, ctx->calls->next,
                 nir_imm_int(&b, (int)PANVK_RT_SEGMENT_RETURN), 0x1);
}

/* ===== 段号表 ===== */

struct panvk_rt_handle_seg {
   uint32_t enter_segment;
   uint32_t handle;
};

static int
panvk_rt_cmp_handle_seg(const void *a, const void *b)
{
   const struct panvk_rt_handle_seg *ea = a;
   const struct panvk_rt_handle_seg *eb = b;

   if (ea->enter_segment != eb->enter_segment)
      return ea->enter_segment < eb->enter_segment ? -1 : 1;

   return ea->handle < eb->handle ? -1 : (ea->handle > eb->handle ? 1 : 0);
}

nir_def *
panvk_nir_rt_calls_segment_for_handle(
   nir_builder *b, const struct panvk_rt_segments *segments, nir_def *handle,
   mesa_shader_stage kind)
{
   nir_def *segment = nir_imm_int(b, (int)PANVK_RT_SEGMENT_RETURN);

   if (segments->entry_count == 0)
      return segment;

   struct panvk_rt_handle_seg *items =
      malloc(segments->entry_count * sizeof(*items));
   uint32_t count = 0;

   assert(items != NULL);

   for (uint32_t i = 0; i < segments->entry_count; i++) {
      const struct panvk_rt_segment_entry *entry = &segments->entries[i];

      if (entry->stage != (uint32_t)kind)
         continue;

      items[count++] = (struct panvk_rt_handle_seg){
         .enter_segment = entry->enter_segment,
         .handle = entry->handle,
      };
   }

   if (count > 1)
      qsort(items, count, sizeof(*items), panvk_rt_cmp_handle_seg);

   uint32_t i = 0;

   while (i < count) {
      const uint32_t target = items[i].enter_segment;
      const uint32_t lo = items[i].handle;
      uint32_t hi = lo;

      while (i + 1 < count && items[i + 1].enter_segment == target &&
             (items[i + 1].handle == hi || items[i + 1].handle == hi + 1)) {
         hi = items[i + 1].handle;
         i++;
      }

      nir_def *match;
      if (lo == hi) {
         match = nir_ieq_imm(b, handle, (int)lo);
      } else {
         nir_def *diff = nir_iadd_imm(b, handle, -(int32_t)lo);
         match = nir_uge(b, nir_imm_int(b, (int)(hi - lo)), diff);
      }

      segment = nir_bcsel(b, match, nir_imm_int(b, (int)target), segment);
      i++;
   }

   free(items);
   return segment;
}

/* 一个阶段的开头段号，没有这个阶段时给 0。建句柄表时用；别名阶段共享原阶段的
 * first_segment。 */
static uint32_t
panvk_rt_enter_segment(const struct panvk_rt_segments *segments,
                       uint32_t stage_index)
{
   return segments->stages[stage_index].first_segment;
}

static void
panvk_rt_calls_add_entry(struct panvk_rt_segments *segments, uint32_t handle,
                         mesa_shader_stage kind, uint32_t stage_index)
{
   const uint32_t enter_segment = panvk_rt_enter_segment(segments, stage_index);

   /* 这一类阶段不切：不从段进入，没有表项 */
   if (enter_segment == 0)
      return;

   segments->entries[segments->entry_count++] = (struct panvk_rt_segment_entry){
      .handle = handle,
      .stage = (uint32_t)kind,
      .enter_segment = enter_segment,
   };
}

/* 按组表建句柄到段号的表：每组最多两项（一般阶段一项、最近命中一项）。 */
static void
panvk_rt_calls_build_entries(const struct panvk_rt_pipeline *pipeline,
                             struct panvk_rt_segments *segments)
{
   for (uint32_t i = 0; i < pipeline->group_count; i++) {
      const struct panvk_rt_group *group = &pipeline->groups[i];

      /* 零组（句柄 0）：记录里全 0 时不调用任何着色器 */
      if (group->handle == 0)
         continue;

      if (group->general != VK_SHADER_UNUSED_KHR) {
         const uint32_t stage_index = group->general;

         panvk_rt_calls_add_entry(
            segments, group->handle,
            pipeline->stages[stage_index].stage, stage_index);
      }

      if (group->closest_hit != VK_SHADER_UNUSED_KHR) {
         const uint32_t stage_index = group->closest_hit;

         panvk_rt_calls_add_entry(segments, group->handle, MESA_SHADER_CLOSEST_HIT,
                                  stage_index);
      }
   }
}

bool
panvk_nir_rt_calls_split(const struct panvk_rt_pipeline *pipeline,
                         const struct panvk_rt_compile_options *opts,
                         void *mem_ctx, struct panvk_rt_segments *segments)
{
   static const nir_lower_shader_calls_options lower_options = {
      .address_format = nir_address_format_32bit_offset,
      .stack_alignment = PANVK_RT_STACK_ALIGNMENT,
      .localized_loads = true,
   };

   *segments = (struct panvk_rt_segments){
      .stage_count = pipeline->stage_count,
      /* 阶段数为 0 时也给一块非空的表，避免零长的分配 */
      .stages = rzalloc_array(mem_ctx, struct panvk_rt_stage_segments,
                              MAX2(pipeline->stage_count, 1)),
   };

   uint32_t *alias_of =
      ralloc_array(mem_ctx, uint32_t, MAX2(pipeline->stage_count, 1));

   for (uint32_t i = 0; i < pipeline->stage_count; i++)
      alias_of[i] = UINT32_MAX;

   /* 第一遍：逐阶段切分。相同 (stage, nir) 指针只切一次，其余记为别名。 */
   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      struct panvk_rt_stage_segments *out = &segments->stages[i];
      const struct panvk_rt_stage *stage = &pipeline->stages[i];

      out->stage_index = i;
      out->kind = stage->stage;

      if (stage->nir == NULL || !panvk_rt_stage_is_split(stage->stage))
         continue;

      uint32_t canonical = UINT32_MAX;
      for (uint32_t prev = 0; prev < i; prev++) {
         if (alias_of[prev] == UINT32_MAX &&
             segments->stages[prev].segment_count != 0 &&
             pipeline->stages[prev].stage == stage->stage &&
             pipeline->stages[prev].nir == stage->nir) {
            canonical = prev;
            break;
         }
      }

      if (canonical != UINT32_MAX) {
         alias_of[i] = canonical;
         continue;
      }

      /* 管线对象里的 NIR 留着：单体路径与管线库还要读它 */
      nir_shader *nir = nir_shader_clone(mem_ctx, stage->nir);

      /* 阶段声明的载荷与命中属性变量在载荷与命中属性的降法之后没有引用：访问都换成
       * 了"基址变量加偏移"。它们不属于光线生成等阶段的合法变量模式（校验按阶段核对
       * 变量模式），切分自身也会在校验里撞上，去掉；与整条管线编译时的同一处做法
       * 相同。 */
      nir_remove_dead_variables(nir,
                                nir_var_shader_call_data | nir_var_ray_hit_attrib,
                                NULL);

      NIR_PASS(_, nir, nir_shader_intrinsics_pass,
               panvk_rt_calls_move_sysval_instr, nir_metadata_control_flow,
               NULL);

      panvk_rt_calls_lower_stage_io(nir, stage->stage, out,
                                    panvk_nir_rt_calls_hit_attrib_reserve(
                                       pipeline),
                                    mem_ctx);

      /* 阶段的栈大小先取本层帧里的局部变量（含命中属性区），降调用点时再按
       * "帧 + 返回项"取最大值（panvk_rt_calls_note_call）。切分会改写
       * scratch_size，因此在切分之前取。 */
      out->stack_size = align(nir->scratch_size, PANVK_RT_STACK_ALIGNMENT);

      nir_shader **resume_shaders = NULL;
      uint32_t resume_count = 0;

      nir_lower_shader_calls(nir, &lower_options, &resume_shaders,
                             &resume_count, mem_ctx);

      out->segment_count = 1 + resume_count;
      out->segments = rzalloc_array(mem_ctx, struct panvk_rt_segment,
                                    out->segment_count);
      out->segments[0].nir = nir;

      /* 恢复段原样进段表，判据与副本都不再需要：所有恢复段都由调度循环的同趟续跑相
       * 在被调者返回的同一趟里接着跑（见 panvk_nir_rt_calls_build_loop 的注释）。调用
       * 方在调用点之后有没有代码都不影响这一步——那一段着色本来就要跑，只是不再各自
       * 独占一趟。 */
      for (uint32_t j = 0; j < resume_count; j++)
         out->segments[j + 1].nir = resume_shaders[j];
   }

   /* 第二遍：段号。0 退出、1 遍历，从 2 起按阶段在管线里的次序、每个阶段
    * (1 + 恢复段数) 个连续分配 */
   uint32_t next_segment = PANVK_RT_SEGMENT_FIRST;

   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      struct panvk_rt_stage_segments *out = &segments->stages[i];

      if (out->segment_count == 0)
         continue;

      out->first_segment = next_segment;

      for (uint32_t j = 0; j < out->segment_count; j++) {
         out->segments[j].number = next_segment;
         next_segment++;
      }
   }

   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      if (alias_of[i] != UINT32_MAX)
         segments->stages[i].first_segment =
            segments->stages[alias_of[i]].first_segment;
   }

   segments->next_segment = next_segment;

   /* 第三遍：组句柄到段号的表 */
   segments->entries = rzalloc_array(mem_ctx, struct panvk_rt_segment_entry,
                                     MAX2(pipeline->group_count * 2, 1));

   panvk_rt_calls_build_entries(pipeline, segments);

   /* 第四遍：逐段建变量并降低 */
   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      struct panvk_rt_stage_segments *out = &segments->stages[i];

      for (uint32_t j = 0; j < out->segment_count; j++) {
         struct panvk_rt_segment *segment = &out->segments[j];
         struct panvk_rt_calls_lower_ctx ctx = {
            .segments = segments,
            .state = &segment->state,
            .calls = &segment->calls,
            .call_sites = out->call_sites,
            .first_segment = out->first_segment,
            .opening = j == 0,
            .opts = opts,
            .stack_size = &out->stack_size,
         };

         panvk_nir_rt_state_init(segment->nir, &segment->state);
         panvk_nir_rt_call_state_init(segment->nir, &segment->calls);

         panvk_rt_calls_lower_segment(segment, &ctx);
      }
   }

   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      if (alias_of[i] != UINT32_MAX)
         segments->stages[i].stack_size =
            segments->stages[alias_of[i]].stack_size;
   }

   return segments->next_segment != PANVK_RT_SEGMENT_FIRST;
}

/* ===== 栈大小 ===== */

uint32_t
panvk_nir_rt_calls_stage_stack_size(const struct panvk_rt_pipeline *pipeline,
                                    uint32_t stage_index)
{
   if (pipeline->segments.stage_count == 0 ||
       stage_index >= pipeline->segments.stage_count)
      return 0;

   return pipeline->segments.stages[stage_index].stack_size;
}

struct panvk_rt_kind_stack_sizes
panvk_nir_rt_calls_kind_stack_sizes(const struct panvk_rt_pipeline *pipeline)
{
   struct panvk_rt_kind_stack_sizes sizes = {0};

   for (uint32_t i = 0; i < pipeline->stage_count; i++) {
      const uint32_t size = panvk_nir_rt_calls_stage_stack_size(pipeline, i);

      switch (pipeline->stages[i].stage) {
      case MESA_SHADER_RAYGEN:
         sizes.raygen = MAX2(sizes.raygen, size);
         break;
      case MESA_SHADER_CLOSEST_HIT:
         sizes.closest_hit = MAX2(sizes.closest_hit, size);
         break;
      case MESA_SHADER_MISS:
         sizes.miss = MAX2(sizes.miss, size);
         break;
      case MESA_SHADER_INTERSECTION:
         sizes.intersection = MAX2(sizes.intersection, size);
         break;
      case MESA_SHADER_ANY_HIT:
         sizes.any_hit = MAX2(sizes.any_hit, size);
         break;
      case MESA_SHADER_CALLABLE:
         sizes.callable = MAX2(sizes.callable, size);
         break;
      default:
         break;
      }
   }

   return sizes;
}

uint32_t
panvk_nir_rt_calls_stack_capacity(const struct panvk_rt_pipeline *pipeline,
                                  uint32_t depth, bool dynamic)
{
   const struct panvk_rt_kind_stack_sizes sizes =
      panvk_nir_rt_calls_kind_stack_sizes(pipeline);

   return panvk_rt_stack_capacity(sizes.raygen, sizes.closest_hit, sizes.miss,
                                  sizes.intersection, sizes.any_hit,
                                  sizes.callable, depth, dynamic,
                                  panvk_nir_rt_calls_hit_attrib_reserve(
                                     pipeline));
}

/* ===== 调度循环 ===== */

/* 按名字找外层着色器里的同名变量；无名或空名变量不按名字共享，直接按 src 的模式与
 * 类型在外层新建一份。内联时每一个段变量都要有外层的那一个：状态变量带固定名字，
 * 同名落到外层同一个变量上；无名变量（例如 SPIR-V 未带 OpName 时残留的未用私有或
 * 载荷 nir_var_shader_temp）不会被两段共享，且调度循环里同一段只内联一次，每次新建
 * 一份互不干扰。比较时同时核对模式、类型与两边非 NULL。 */
static nir_variable *
panvk_rt_calls_ensure_var(nir_shader *shader, const nir_variable *src)
{
   if (src->name != NULL && src->name[0] != '\0') {
      nir_foreach_variable_in_shader(var, shader) {
         if (var->data.mode == src->data.mode && var->type == src->type &&
             var->name != NULL && strcmp(var->name, src->name) == 0)
            return var;
      }
   }

   return nir_variable_create(shader, src->data.mode, src->type, src->name);
}

/* 段里结束这一段的指令：终止与忽略。降法与 T26 的内联相同（lavapipe 第 893～909
 * 行）：忽略把接受标记置假，终止把接受与终止标记都置真，随后段在这里结束。
 *
 * 报告点（report_ray_intersection）不在这里：相交与任意命中阶段不切段，它们的报告
 * 点在遍历的回调里内联。
 */
struct panvk_rt_calls_end_data {
   /* 段的状态变量里的两项（按名字在内联的副本里找到的那一个） */
   nir_variable *accept;
   nir_variable *terminate;
};

static bool
panvk_rt_calls_lower_end_instr(nir_builder *b, nir_instr *instr, void *data)
{
   struct panvk_rt_calls_end_data *end = data;

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

   b->cursor = nir_after_instr(instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_ignore_ray_intersection:
      nir_store_var(b, end->accept, nir_imm_false(b), 0x1);
      break;
   case nir_intrinsic_terminate_ray:
      nir_store_var(b, end->accept, nir_imm_true(b), 0x1);
      nir_store_var(b, end->terminate, nir_imm_true(b), 0x1);
      break;
   default:
      return false;
   }

   /* 外面套一个 if 是 T26 的写法：生成的返回由降返回那一步并进控制流，不必手工
    * 修补。 */
   nir_push_if(b, nir_imm_true(b));
   nir_jump(b, nir_jump_return);
   nir_pop_if(b, NULL);
   nir_instr_remove(instr);

   return true;
}

/* 把一段内联进 b 的当前位置。
 *
 * 先把段克隆一份（管线对象里的段留着，写栈大小与查段号的代码还要读它），在副本上
 * 降 terminate_ray 与 ignore_ray_intersection，再降返回：段末的 halt 在切分时已经
 * 换成 return，降返回把它并进控制流，内联之后代码接着往下走，由调度循环按段号处置
 * 返回标记。
 *
 * 段的变量按名字映射到外层着色器的同名变量，段里所有同名的变量都映射到外层的那
 * 一个：切分时在每一段上又建了一份状态变量，而段内阶段代码读的是建管线时 T24 建的
 * 同名变量，两份必须落到同一个外层变量上，否则调用方存下的载荷偏移与被调段读到的
 * 不是同一个变量。 */
static void
panvk_rt_calls_inline_segment(nir_builder *b,
                              const struct panvk_rt_segment *segment,
                              void *mem_ctx)
{
   nir_shader *clone = nir_shader_clone(mem_ctx, segment->nir);
   nir_function_impl *impl = nir_shader_get_entrypoint(clone);

   assert(segment->state.accept != NULL && segment->state.terminate != NULL);

   struct panvk_rt_calls_end_data end = {
      .accept = panvk_rt_calls_ensure_var(clone, segment->state.accept),
      .terminate = panvk_rt_calls_ensure_var(clone, segment->state.terminate),
   };

   nir_function_instructions_pass(impl, panvk_rt_calls_lower_end_instr,
                                  nir_metadata_control_flow, &end);

   /* 降返回用整份着色器的 nir_lower_returns，它先跑 nir_opt_remove_phis 去掉只剩一个
    * 来源的 phi，再逐个函数降返回。不能直接调 nir_lower_returns_impl：if 的一支返回、
    * 另一支落到后面时，它把 if 之后的代码移进不返回的那一支，要求 if 之后的块开头没有
    * phi（mesa:src/compiler/nir/nir_lower_returns.c 的 lower_returns_in_if，断言的注释
    * 写明这些 phi 应先由 opt_remove_phis 去掉）。
    *
    * 切分会留下这种 phi：nir_lower_shader_calls 在开头段的调用点之后插入 halt
    * （replace_resume_with_halt），调用点所在的那一支不再落到合并块，合并块里跨过调用
    * 点的值的 phi 只剩另一支的来源；切分对恢复段跑了 nir_opt_remove_phis，对开头段
    * 没有跑。例如最近命中里 "if (depth == 0) { trace_ray …; 改记录 }" 之后写记录，
    * 开头段的合并块开头是一串单来源的 phi。
    *
    * RADV 与 lavapipe 降返回都用整份着色器的这一遍（radv_nir_rt_stage_cps.c 降切出的
    * 每一段、radv_nir_rt_stage_monolithic.c 内联最近命中与未命中之前、
    * lvp_ray_tracing_pipeline.c 的整管线收尾）。段只有入口一个函数，两者降的范围
    * 相同。 */
   nir_lower_returns(clone);

   struct hash_table *remap = _mesa_pointer_hash_table_create(mem_ctx);

   nir_foreach_variable_with_modes(var, clone, nir_var_shader_temp) {
      _mesa_hash_table_insert(remap, var,
                              panvk_rt_calls_ensure_var(b->shader, var));
   }

   nir_inline_function_impl(b, impl, NULL, remap);

   _mesa_hash_table_destroy(remap, NULL);
}

/* 弹掉栈里的返回项：栈指针减 PANVK_RT_STACK_ALIGNMENT（一个暂存区字），读出恢复段号
 * 置成下一段。与 RADV 的
 * insert_rt_return 相同（mesa:src/amd/vulkan/nir/radv_nir_rt_stage_cps.c 第
 * 151～157 行），只把返回项从 64 位的恢复着色器地址换成 32 位段号。 */
static void
panvk_rt_calls_pop_return(nir_builder *b,
                          const struct panvk_nir_rt_call_state *calls)
{
   nir_def *stack = nir_iadd_imm(b, nir_load_var(b, calls->stack_ptr),
                                 -(int)PANVK_RT_STACK_ALIGNMENT);

   nir_store_var(b, calls->stack_ptr, stack, 0x1);
   nir_store_var(b, calls->next,
                 nir_load_scratch(b, 1, 32, stack,
                                  .align_mul = PANVK_RT_STACK_ALIGNMENT),
                 0x1);
}

/* 段末处置返回标记：段号仍是返回标记（这一段没有发出调用）时——
 *   - 光线生成的段：它是最外层的帧，段结束即整条路径结束，段号置 0；
 *   - 其余段与遍历段：弹掉栈里的返回项，回到调用方的恢复段。
 *
 * 遍历段的返回标记（零组、组里没有最近命中或未命中、命中但跳过最近命中）一律弹栈：
 * 遍历总是在某次 trace_ray 的帧里。
 *
 * 一趟里有多处调用它（遍历段一处、第一相每一段一处、同趟续跑相每一轮一处），数量随
 * 段数定而不是常数；连续几处不会多弹一次栈：弹栈之后段号是被弹出的恢复段号，它不等于
 * 返回标记，下一处因此不再动手。 */
static void
panvk_rt_calls_emit_return(nir_builder *b,
                           const struct panvk_nir_rt_call_state *calls,
                           bool outermost)
{
   nir_push_if(b, nir_ieq_imm(b, nir_load_var(b, calls->next),
                             (int)PANVK_RT_SEGMENT_RETURN));
   {
      if (outermost) {
         nir_store_var(b, calls->next,
                       nir_imm_int(b, (int)PANVK_RT_SEGMENT_EXIT), 0x1);
      } else {
         panvk_rt_calls_pop_return(b, calls);
      }
   }
   nir_pop_if(b, NULL);
}

/* 开头段由遍历段（或命中对象的 execute）在同一趟里接手的阶段：最近命中与未命中。
 *
 * 这两类阶段的开头段只能从两个地方进入，两处都是"遍历之后马上要跑"的位置：
 *   - 遍历段按命中记录的组句柄（panvk_nir_rt_calls_segment_for_handle）；
 *   - 命中对象的 hit_object_execute_shader 调用点按对象里的组句柄（只做遍历的
 *     hit_object_trace_ray 之后才用它，panvk_rt_calls_lower_hit_object_execute）。
 * 因此它们的开头段不必占调度循环的第一相，而由同趟续跑相分派，与遍历段同处一趟。
 * 其余可切的阶段（光线生成、可调用）的开头段从入口与 execute_callable 调用点直接
 * 进来，留在第一相；它们的恢复段（若有）同样在同趟续跑相。 */
static bool
panvk_rt_calls_stage_same_trip(mesa_shader_stage kind)
{
   return kind == MESA_SHADER_CLOSEST_HIT || kind == MESA_SHADER_MISS;
}

/* 遍历段：用 trace_ray 存下的光线参数跑一遍遍历，按结果选出下一段的段号。
 *
 *   - 命中且没设 SkipClosestHitShader：按命中记录里的组句柄取最近命中的开头段，
 *     零组与组里没有最近命中都是返回标记（panvk_nir_rt_calls_segment_for_handle
 *     的约定），随后按返回处理；
 *   - 未命中：按 trace_ray 的 missIndex 取未命中的开头段，零组同样按返回处理；
 *   - 命中但设了 SkipClosestHitShader：没有要跑的段，段号置返回标记。
 *
 * 遍历段跑在被调一层的位置上：栈指针已越过调用方的帧与返回项，指向被调一层的
 * 帧底，随后的最近命中或未命中段也从这里起帧。遍历里内联的任意命中与相交阶段不
 * 切段，它们的局部变量是整份着色器的静态变量，暂存区读写不按栈指针平移，因此遍历
 * 期间两个基址都要是绝对偏移：
 *   - 载荷基址：trace_ray 降低时存下的是相对被调一层帧底的偏移，遍历之前加上栈
 *     指针，遍历之后换回相对值，交给最近命中或未命中段（它们的读写按栈指针平移）；
 *   - 命中属性的基址：被调一层的帧底。三角形回调把重心坐标写在这里，相交阶段的
 *     命中属性也写在这里；最近命中段在自己帧的偏移 0 处读到同一块
 *     （panvk_rt_calls_lower_stage_io）。栈顶按
 *     panvk_nir_rt_calls_hit_attrib_reserve 的字节数另行预留
 *     （panvk_rt_stack.h 的 panvk_rt_stack_capacity）。
 *
 * 这里只把下一段的段号写进 calls->next，不内联那一段：最近命中与未命中的开头段由
 * 调度循环的同一趟接着分派（见 panvk_rt_calls_stage_same_trip 与
 * panvk_nir_rt_calls_build_loop 的循环体）。载荷基址换回相对值这一步排在写段号与
 * 分派进入段之前，因此进入段读到的载荷基址是它自己那一层（被调一层帧底）的相对值；
 * 命中属性基址仍是被调一层的帧底，正好是最近命中段自己帧的偏移 0。
 *
 * 最近命中与未命中段读的着色器记录指针在这里写下。 */
static void
panvk_rt_calls_emit_traversal(nir_builder *b,
                              const struct panvk_nir_rt_trace_opts *trace_opts,
                              const struct panvk_rt_segments *segments,
                              const struct panvk_nir_rt_call_state *calls)
{
   struct panvk_nir_rt_state *state = trace_opts->state;

   nir_def *frame = nir_load_var(b, calls->stack_ptr);
   nir_def *payload = nir_load_var(b, state->payload_base);

   nir_store_var(b, state->payload_base, nir_iadd(b, frame, payload), 0x1);
   nir_store_var(b, state->hit_attrib_base, frame, 0x1);

   panvk_nir_rt_trace_ray_traverse(b, trace_opts);

   nir_store_var(b, state->payload_base, payload, 0x1);

   nir_def *hit = nir_load_var(b, state->hit);
   nir_def *skip_chit = nir_test_mask(b, nir_load_var(b, state->flags),
                                      SpvRayFlagsSkipClosestHitShaderKHRMask);

   /* 命中对象的遍历（hit_object_trace_ray）只做遍历：调用点把 rt.dispatch 置假，
    * 这里留下返回标记，循环弹掉返回项回到调用方的恢复段，着色由随后的一条
    * hit_object_execute_shader 发起。 */
   nir_push_if(b, nir_load_var(b, calls->dispatch));
   {
      nir_push_if(b, nir_iand(b, hit, nir_inot(b, skip_chit)));
      {
         struct panvk_rt_sbt_entry chit = panvk_nir_rt_load_sbt_entry(
            b, trace_opts->compile, PANVK_RT_SBT_HIT,
            nir_load_var(b, state->sbt_index));

         nir_store_var(b, state->shader_record_ptr, chit.record_ptr, 0x1);
         nir_store_var(b, calls->next,
                       panvk_nir_rt_calls_segment_for_handle(
                          b, segments, chit.handle, MESA_SHADER_CLOSEST_HIT),
                       0x1);
      }
      nir_push_else(b, NULL);
      {
         nir_push_if(b, nir_inot(b, hit));
         {
            struct panvk_rt_sbt_entry miss = panvk_nir_rt_load_sbt_entry(
               b, trace_opts->compile, PANVK_RT_SBT_MISS,
               nir_load_var(b, state->miss_index));

            nir_store_var(b, state->shader_record_ptr, miss.record_ptr, 0x1);
            nir_store_var(b, calls->next,
                          panvk_nir_rt_calls_segment_for_handle(
                             b, segments, miss.handle, MESA_SHADER_MISS),
                          0x1);
         }
         nir_push_else(b, NULL);
         {
            nir_store_var(b, calls->next,
                          nir_imm_int(b, (int)PANVK_RT_SEGMENT_RETURN), 0x1);
         }
         nir_pop_if(b, NULL);
      }
      nir_pop_if(b, NULL);
   }
   nir_push_else(b, NULL);
   {
      nir_store_var(b, calls->next,
                    nir_imm_int(b, (int)PANVK_RT_SEGMENT_RETURN), 0x1);
   }
   nir_pop_if(b, NULL);
}

struct panvk_rt_dispatch_seg {
   const struct panvk_rt_segment *segment;
   bool outermost;
};

/* 按段号递增表二分分派到各段：递归用 next < mid 划分，叶节点保留
 * if (next == segment->number)，因此越界段号不会命中任何叶（calls.next 保持 0
 * 退出），每段仍恰有一条相等比较，而每次迭代的比较次数从 O(N) 降为 O(log N)。 */
static void
panvk_rt_calls_emit_segment_dispatch(nir_builder *b,
                                     const struct panvk_rt_dispatch_seg *list,
                                     uint32_t lo, uint32_t hi, nir_def *next,
                                     const struct panvk_nir_rt_call_state *calls,
                                     void *mem_ctx)
{
   if (lo >= hi)
      return;

   if (hi - lo == 1) {
      nir_push_if(b, nir_ieq_imm(b, next, (int)list[lo].segment->number));
      {
         panvk_rt_calls_inline_segment(b, list[lo].segment, mem_ctx);
         panvk_rt_calls_emit_return(b, calls, list[lo].outermost);
      }
      nir_pop_if(b, NULL);
      return;
   }

   const uint32_t mid = lo + (hi - lo) / 2;

   nir_push_if(b, nir_ult_imm(b, next, (int)list[mid].segment->number));
   {
      panvk_rt_calls_emit_segment_dispatch(b, list, lo, mid, next, calls,
                                           mem_ctx);
   }
   nir_push_else(b, NULL);
   {
      panvk_rt_calls_emit_segment_dispatch(b, list, mid, hi, next, calls,
                                           mem_ctx);
   }
   nir_pop_if(b, NULL);
}

/* 两张分派表都按段号严格递增（二分的前提）。 */
static bool
panvk_rt_calls_list_is_sorted(const struct panvk_rt_dispatch_seg *list,
                              uint32_t count)
{
   for (uint32_t i = 1; i < count; i++) {
      if (list[i].segment->number <= list[i - 1].segment->number)
         return false;
   }

   return true;
}

/* 段号在表里出现的次数。 */
static uint32_t
panvk_rt_calls_list_find(const struct panvk_rt_dispatch_seg *list, uint32_t count,
                         uint32_t number)
{
   uint32_t found = 0;

   for (uint32_t i = 0; i < count; i++)
      found += list[i].segment->number == number;

   return found;
}

/* 两张分派表的分区断言：每个段号恰好落进一张表，两张表都按段号严格递增。
 *
 * 这一条同时守住"段号不会在趟边界上残留"：一趟结束时段号只可能是 0（退出）或 1（遍历），
 * 两者都不在表里；任何落在两张表之外的段号都会在下一个趟的第一相里被先归 0、那一段的着色
 * 就静默跳过了。漏段是主机编译期就能判的错，不该靠"合法着色器"来守——所以这里断言而不是
 * 注释。 */
static void
panvk_rt_calls_check_partition(const struct panvk_rt_segments *segments,
                               const struct panvk_rt_dispatch_seg *first,
                               uint32_t first_count,
                               const struct panvk_rt_dispatch_seg *same_trip,
                               uint32_t same_trip_count)
{
   assert(panvk_rt_calls_list_is_sorted(first, first_count));
   assert(panvk_rt_calls_list_is_sorted(same_trip, same_trip_count));

   for (uint32_t i = 0; i < segments->stage_count; i++) {
      const struct panvk_rt_stage_segments *stage = &segments->stages[i];

      for (uint32_t j = 0; j < stage->segment_count; j++) {
         const uint32_t number = stage->segments[j].number;

         assert(panvk_rt_calls_list_find(first, first_count, number) +
                   panvk_rt_calls_list_find(same_trip, same_trip_count, number) ==
                1);
      }
   }
}

/* 同趟续跑相：段号是"可以接着跑"的那一批里的一段时就地跑它，跑完再判。
 *
 * 树按段号升序二分（内部节点是 next < 中点的段号），叶节点是 next == 段号：命中就把这
 * 一段内联、段末处置，然后 continue 回循环顶重判；不命中就 break——这一趟到此为止，段号
 * 留给下一个趟的第 1、2 步（那时只剩 0 与 1 两种可能，见调用处的注释）。每段仍只有一条
 * 相等比较，二分的前提（两张表都按段号严格递增）由 panvk_rt_calls_check_partition 断言。
 *
 * 同一段在一趟里可以跑多次（展开链上相邻几层往往是同一个恢复段），每次都由一轮独立的
 * continue 进来、各自对应先前的一次压栈，因此不影响"弹栈次数不多于压栈次数"。 */
static void
panvk_rt_calls_emit_same_trip(nir_builder *b,
                              const struct panvk_rt_dispatch_seg *list,
                              uint32_t lo, uint32_t hi, nir_def *next,
                              const struct panvk_nir_rt_call_state *calls,
                              void *mem_ctx)
{
   if (lo >= hi) {
      nir_jump(b, nir_jump_break);
      return;
   }

   if (hi - lo == 1) {
      nir_push_if(b, nir_ieq_imm(b, next, (int)list[lo].segment->number));
      {
         panvk_rt_calls_inline_segment(b, list[lo].segment, mem_ctx);
         panvk_rt_calls_emit_return(b, calls, list[lo].outermost);
         nir_jump(b, nir_jump_continue);
      }
      nir_pop_if(b, NULL);

      nir_jump(b, nir_jump_break);
      return;
   }

   const uint32_t mid = lo + (hi - lo) / 2;

   nir_push_if(b, nir_ult_imm(b, next, (int)list[mid].segment->number));
   {
      panvk_rt_calls_emit_same_trip(b, list, lo, mid, next, calls, mem_ctx);
   }
   nir_push_else(b, NULL);
   {
      panvk_rt_calls_emit_same_trip(b, list, mid, hi, next, calls, mem_ctx);
   }
   nir_pop_if(b, NULL);
}

/* ===== 深递归跨提交续跑 ===== */

/* 续跑状态缓冲里每条记录的头部字段偏移（字节）。头部固定 144 字节，活栈 [0, stack_ptr)
 * 紧跟在后面；所有字段按 4 字节对齐，64 位字段在 8 字节边界。 */
enum {
   CONT_OFF_STATUS = 0,
   CONT_OFF_NEXT = 4,
   CONT_OFF_STACK_PTR = 8,
   CONT_OFF_ROUND = 12,
   CONT_OFF_SHADER_RECORD_PTR = 16,
   CONT_OFF_TMIN = 24,
   CONT_OFF_TMAX = 28,
   CONT_OFF_ORIGIN = 32,
   CONT_OFF_DIR = 44,
   CONT_OFF_INSTANCE_ADDR = 56,
   CONT_OFF_INSTANCE_ID = 64,
   CONT_OFF_INSTANCE_CUSTOM_INDEX = 68,
   CONT_OFF_PRIMITIVE_ID = 72,
   CONT_OFF_GEOMETRY_ID_AND_FLAGS = 76,
   CONT_OFF_FLAGS = 80,
   CONT_OFF_HIT_KIND = 84,
   CONT_OFF_CULL_MASK = 88,
   CONT_OFF_SBT_OFFSET = 92,
   CONT_OFF_SBT_STRIDE = 96,
   CONT_OFF_MISS_INDEX = 100,
   CONT_OFF_SBT_INDEX = 104,
   CONT_OFF_ACCEPT = 108,
   CONT_OFF_TERMINATE = 112,
   CONT_OFF_OPAQUE = 116,
   CONT_OFF_HIT = 120,
   CONT_OFF_PAYLOAD_BASE = 124,
   CONT_OFF_HIT_ATTRIB_BASE = 128,
   CONT_OFF_DISPATCH = 132,
};

static_assert(CONT_OFF_DISPATCH + 4 <= PANVK_RT_CONTINUATION_HEADER_SIZE,
              "the continuation header does not fit its declared size");
static_assert(CONT_OFF_SHADER_RECORD_PTR % 8 == 0 &&
                 CONT_OFF_INSTANCE_ADDR % 8 == 0,
              "64-bit continuation fields must be 8-byte aligned");

static nir_def *
panvk_rt_calls_cont_record_addr(nir_builder *b, nir_def *linear_index,
                                nir_def *state_addr, uint32_t stride)
{
   nir_def *offset = nir_imul(b, nir_u2u64(b, linear_index),
                              nir_imm_int64(b, (int64_t)stride));

   return nir_iadd(b, state_addr, offset);
}

static nir_def *
panvk_rt_calls_cont_load_u32(nir_builder *b, nir_def *record, uint32_t offset)
{
   return nir_load_global(b, 1, 32, nir_iadd_imm(b, record, (int)offset),
                          .align_mul = 4, .align_offset = offset % 4);
}

static void
panvk_rt_calls_cont_store_u32(nir_builder *b, nir_def *record, uint32_t offset,
                              nir_def *value)
{
   nir_store_global(b, value, nir_iadd_imm(b, record, (int)offset),
                    .align_mul = 4, .align_offset = offset % 4);
}

static nir_def *
panvk_rt_calls_cont_load_u64(nir_builder *b, nir_def *record, uint32_t offset)
{
   nir_def *words =
      nir_load_global(b, 2, 32, nir_iadd_imm(b, record, (int)offset),
                      .align_mul = 8, .align_offset = offset % 8);

   return nir_pack_64_2x32(b, words);
}

static void
panvk_rt_calls_cont_store_u64(nir_builder *b, nir_def *record, uint32_t offset,
                              nir_def *value)
{
   nir_store_global(b, nir_unpack_64_2x32(b, value),
                    nir_iadd_imm(b, record, (int)offset), .align_mul = 8,
                    .align_offset = offset % 8);
}

static nir_def *
panvk_rt_calls_cont_load_vec3(nir_builder *b, nir_def *record, uint32_t offset)
{
   return nir_load_global(b, 3, 32, nir_iadd_imm(b, record, (int)offset),
                          .align_mul = 4, .align_offset = offset % 4);
}

static void
panvk_rt_calls_cont_store_vec3(nir_builder *b, nir_def *record, uint32_t offset,
                               nir_def *value)
{
   nir_store_global(b, value, nir_iadd_imm(b, record, (int)offset),
                    .align_mul = 4, .align_offset = offset % 4);
}

static void
panvk_rt_calls_cont_save_state(nir_builder *b, nir_def *record,
                               const struct panvk_nir_rt_state *state,
                               const struct panvk_nir_rt_call_state *calls)
{
   panvk_rt_calls_cont_store_u64(b, record, CONT_OFF_SHADER_RECORD_PTR,
                                 nir_load_var(b, state->shader_record_ptr));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_TMIN,
                                 nir_load_var(b, state->tmin));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_TMAX,
                                 nir_load_var(b, state->tmax));
   panvk_rt_calls_cont_store_vec3(b, record, CONT_OFF_ORIGIN,
                                  nir_load_var(b, state->origin));
   panvk_rt_calls_cont_store_vec3(b, record, CONT_OFF_DIR,
                                  nir_load_var(b, state->dir));
   panvk_rt_calls_cont_store_u64(b, record, CONT_OFF_INSTANCE_ADDR,
                                 nir_load_var(b, state->instance_addr));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_INSTANCE_ID,
                                 nir_load_var(b, state->instance_id));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_INSTANCE_CUSTOM_INDEX,
                                 nir_load_var(b, state->instance_custom_index));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_PRIMITIVE_ID,
                                 nir_load_var(b, state->primitive_id));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_GEOMETRY_ID_AND_FLAGS,
                                 nir_load_var(b, state->geometry_id_and_flags));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_FLAGS,
                                 nir_load_var(b, state->flags));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_HIT_KIND,
                                 nir_load_var(b, state->hit_kind));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_CULL_MASK,
                                 nir_load_var(b, state->cull_mask));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_SBT_OFFSET,
                                 nir_load_var(b, state->sbt_offset));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_SBT_STRIDE,
                                 nir_load_var(b, state->sbt_stride));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_MISS_INDEX,
                                 nir_load_var(b, state->miss_index));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_SBT_INDEX,
                                 nir_load_var(b, state->sbt_index));
   panvk_rt_calls_cont_store_u32(
      b, record, CONT_OFF_ACCEPT,
      nir_b2iN(b, nir_load_var(b, state->accept), 32));
   panvk_rt_calls_cont_store_u32(
      b, record, CONT_OFF_TERMINATE,
      nir_b2iN(b, nir_load_var(b, state->terminate), 32));
   panvk_rt_calls_cont_store_u32(
      b, record, CONT_OFF_OPAQUE,
      nir_b2iN(b, nir_load_var(b, state->opaque), 32));
   panvk_rt_calls_cont_store_u32(
      b, record, CONT_OFF_HIT, nir_b2iN(b, nir_load_var(b, state->hit), 32));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_PAYLOAD_BASE,
                                 nir_load_var(b, state->payload_base));
   panvk_rt_calls_cont_store_u32(b, record, CONT_OFF_HIT_ATTRIB_BASE,
                                 nir_load_var(b, state->hit_attrib_base));
   panvk_rt_calls_cont_store_u32(
      b, record, CONT_OFF_DISPATCH,
      nir_b2iN(b, nir_load_var(b, calls->dispatch), 32));
}

static void
panvk_rt_calls_cont_restore_state(nir_builder *b, nir_def *record,
                                  struct panvk_nir_rt_state *state,
                                  struct panvk_nir_rt_call_state *calls)
{
   nir_store_var(b, state->shader_record_ptr,
                 panvk_rt_calls_cont_load_u64(b, record,
                                              CONT_OFF_SHADER_RECORD_PTR),
                 0x1);
   nir_store_var(b, state->tmin,
                 panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_TMIN), 0x1);
   nir_store_var(b, state->tmax,
                 panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_TMAX), 0x1);
   nir_store_var(b, state->origin,
                 panvk_rt_calls_cont_load_vec3(b, record, CONT_OFF_ORIGIN),
                 0x7);
   nir_store_var(b, state->dir,
                 panvk_rt_calls_cont_load_vec3(b, record, CONT_OFF_DIR), 0x7);
   nir_store_var(b, state->instance_addr,
                 panvk_rt_calls_cont_load_u64(b, record,
                                              CONT_OFF_INSTANCE_ADDR),
                 0x1);
   nir_store_var(
      b, state->instance_id,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_INSTANCE_ID), 0x1);
   nir_store_var(
      b, state->instance_custom_index,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_INSTANCE_CUSTOM_INDEX),
      0x1);
   nir_store_var(
      b, state->primitive_id,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_PRIMITIVE_ID), 0x1);
   nir_store_var(
      b, state->geometry_id_and_flags,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_GEOMETRY_ID_AND_FLAGS),
      0x1);
   nir_store_var(b, state->flags,
                 panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_FLAGS), 0x1);
   nir_store_var(
      b, state->hit_kind,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_HIT_KIND), 0x1);
   nir_store_var(
      b, state->cull_mask,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_CULL_MASK), 0x1);
   nir_store_var(
      b, state->sbt_offset,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_SBT_OFFSET), 0x1);
   nir_store_var(
      b, state->sbt_stride,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_SBT_STRIDE), 0x1);
   nir_store_var(
      b, state->miss_index,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_MISS_INDEX), 0x1);
   nir_store_var(
      b, state->sbt_index,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_SBT_INDEX), 0x1);
   nir_store_var(
      b, state->accept,
      nir_ine_imm(b,
                  panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_ACCEPT), 0),
      0x1);
   nir_store_var(
      b, state->terminate,
      nir_ine_imm(b,
                  panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_TERMINATE),
                  0),
      0x1);
   nir_store_var(
      b, state->opaque,
      nir_ine_imm(b,
                  panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_OPAQUE), 0),
      0x1);
   nir_store_var(
      b, state->hit,
      nir_ine_imm(b, panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_HIT), 0),
      0x1);
   nir_store_var(
      b, state->payload_base,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_PAYLOAD_BASE), 0x1);
   nir_store_var(
      b, state->hit_attrib_base,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_HIT_ATTRIB_BASE), 0x1);
   nir_store_var(
      b, calls->next,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_NEXT), 0x1);
   nir_store_var(
      b, calls->stack_ptr,
      panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_STACK_PTR), 0x1);
   nir_store_var(
      b, calls->dispatch,
      nir_ine_imm(b,
                  panvk_rt_calls_cont_load_u32(b, record, CONT_OFF_DISPATCH),
                  0),
      0x1);
}

/* 活栈 [0, stack_ptr) 按 4 字节字在暂存区与全局记录之间搬运。保存到全局（to_global
 * 为真）或从全局恢复。 */
static void
panvk_rt_calls_cont_copy_stack(nir_builder *b, nir_def *record,
                               nir_def *stack_ptr, bool to_global)
{
   nir_variable *idx = nir_local_variable_create(
      b->impl, glsl_uint_type(), "rt.cont.copy");
   nir_store_var(b, idx, nir_imm_int(b, 0), 0x1);

   nir_push_loop(b);
   {
      nir_def *i = nir_load_var(b, idx);
      nir_push_if(b, nir_uge(b, i, stack_ptr));
      nir_jump(b, nir_jump_break);
      nir_pop_if(b, NULL);

      nir_def *addr = nir_iadd_imm(
         b, nir_iadd(b, record, nir_u2u64(b, i)),
         PANVK_RT_CONTINUATION_HEADER_SIZE);

      if (to_global) {
         nir_def *word = nir_load_scratch(b, 1, 32, i, .align_mul = 4);
         nir_store_global(b, word, addr, .align_mul = 4, .align_offset = 0);
      } else {
         nir_def *word =
            nir_load_global(b, 1, 32, addr, .align_mul = 4, .align_offset = 0);
         nir_store_scratch(b, word, i, .align_mul = 4, .align_offset = 0);
      }

      nir_store_var(b, idx, nir_iadd_imm(b, i, 4), 0x1);
      nir_jump(b, nir_jump_continue);
   }
   nir_pop_loop(b, NULL);
}

/* 入口初始化：栈指针与两个基址置初值，查光线生成记录并把第一段排上。 */
static void
panvk_rt_calls_emit_entry_init(nir_builder *b,
                               const struct panvk_rt_compile_options *opts,
                               const struct panvk_rt_segments *segments,
                               struct panvk_nir_rt_state *state,
                               struct panvk_nir_rt_call_state *calls)
{
   nir_store_var(b, calls->stack_ptr, nir_imm_int(b, 0), 0x1);
   nir_store_var(b, state->payload_base, nir_imm_int(b, 0), 0x1);
   nir_store_var(b, state->hit_attrib_base, nir_imm_int(b, 0), 0x1);
   nir_store_var(b, calls->dispatch, nir_imm_true(b), 0x1);

   struct panvk_rt_sbt_entry raygen_entry =
      panvk_nir_rt_load_sbt_entry(b, opts, PANVK_RT_SBT_RAYGEN, NULL);
   nir_def *raygen_segment = panvk_nir_rt_calls_segment_for_handle(
      b, segments, raygen_entry.handle, MESA_SHADER_RAYGEN);
   nir_def *raygen_in_range = nir_iand(
      b, nir_uge_imm(b, raygen_segment, (int)PANVK_RT_SEGMENT_FIRST),
      nir_ult_imm(b, raygen_segment, (int)segments->next_segment));

   nir_store_var(b, state->shader_record_ptr, raygen_entry.record_ptr, 0x1);
   nir_store_var(b, calls->next,
                 nir_bcsel(b, raygen_in_range, raygen_segment,
                           nir_imm_int(b, (int)PANVK_RT_SEGMENT_EXIT)),
                 0x1);
}

uint64_t
panvk_rt_continuation_state_bytes(uint32_t width, uint32_t height,
                                  uint32_t depth, bool swizzle,
                                  uint32_t stack_capacity)
{
   uint32_t groups_x, groups_y, groups_z;

   if (!panvk_rt_launch_groups(width, height, depth, swizzle, &groups_x,
                               &groups_y, &groups_z))
      return 0;

   if (groups_x == 0 || groups_y == 0 || groups_z == 0)
      return 0;

   const uint64_t launched = (uint64_t)groups_x * groups_y * groups_z *
                             PANVK_RT_LAUNCH_WORKGROUP_SIZE;
   const uint64_t bytes =
      panvk_rt_continuation_buffer_bytes(launched, stack_capacity);

   if (bytes == 0 || bytes > PANVK_RT_CONTINUATION_MAX_BYTES)
      return 0;

   return bytes;
}

nir_shader *
panvk_nir_rt_calls_build_loop(
   const struct panvk_rt_pipeline *pipeline,
   const struct panvk_rt_compile_options *opts, VkPipelineCreateFlags2KHR flags,
   const struct nir_shader_compiler_options *nir_options,
   uint32_t stack_capacity, uint32_t *scratch_size_out)
{
   const struct panvk_rt_segments *segments = &pipeline->segments;

   assert(scratch_size_out != NULL);
   *scratch_size_out = 0;

   if (segments->next_segment == PANVK_RT_SEGMENT_FIRST)
      return NULL;

   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,
                                                 nir_options,
                                                 "ray tracing pipeline "
                                                 "dispatch loop");

   /* 工作组 16×1×1（设计第 4 条） */
   b.shader->info.workgroup_size[0] = PANVK_RT_MONOLITHIC_LOCAL_SIZE;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   struct panvk_nir_rt_state state;
   struct panvk_nir_rt_call_state calls;

   panvk_nir_rt_state_init(b.shader, &state);
   panvk_nir_rt_call_state_init(b.shader, &calls);

   const struct panvk_nir_rt_trace_opts trace_opts = {
      .pipeline = pipeline,
      .compile = opts,
      .state = &state,
      .flags = flags,
   };

   /* 段的内联每段克隆一份着色器，它们只活到内联完：内联把指令与变量都复制到本
    * 着色器里。 */
   void *mem_ctx = ralloc_context(NULL);

   /* 入口：线性下标不小于三个维度的乘积时直接返回（设计第 4 条） */
   nir_def *launch_size = panvk_nir_rt_load_table(
      &b, opts, offsetof(VkTraceRaysIndirectCommand2KHR, width), 3, 32);
   nir_def *linear_index = panvk_nir_rt_linear_index(&b);

   nir_push_if(&b, panvk_nir_rt_launch_out_of_bounds(&b, linear_index,
                                                    launch_size));
   {
      nir_jump(&b, nir_jump_return);
   }
   nir_pop_if(&b, NULL);

   /* 深递归（is_recursive && max_depth >= 8）编进跨提交续跑：入口按记录状态决定
    * 从零开始还是恢复断点，循环末在单提交趟数预算用完时把 next / stack_ptr、
    * 循环携带状态与活栈存回全局记录并暂停，等下一个连续计算包续跑。其他管线
    * 不生成这些代码，保持原样。 */
   const bool continuation =
      pipeline->is_recursive &&
      pipeline->max_ray_recursion_depth >= PANVK_RT_CONTINUATION_MIN_DEPTH;
   nir_variable *cont_trips = NULL;
   nir_def *cont_state_addr = NULL;
   nir_def *cont_record = NULL;
   nir_def *cont_round = NULL;
   nir_def *cont_can_pause = NULL;

   if (continuation) {
      const uint32_t cont_stride =
         panvk_rt_continuation_stride(stack_capacity);

      cont_trips = nir_local_variable_create(b.impl, glsl_uint_type(),
                                             "rt.cont.trips");
      nir_store_var(&b, cont_trips, nir_imm_int(&b, 0), 0x1);

      nir_variable *cont_fresh = nir_local_variable_create(
         b.impl, glsl_bool_type(), "rt.cont.fresh");
      nir_store_var(&b, cont_fresh, nir_imm_true(&b), 0x1);

      nir_variable *cont_round_var = nir_local_variable_create(
         b.impl, glsl_uint_type(), "rt.cont.round");
      nir_store_var(&b, cont_round_var, nir_imm_int(&b, 0), 0x1);

      /* 状态地址、本包记录指针与本轮轮次只读一次并缓存到循环外：轮次不达
       * LIMITED_ROUNDS 的包（前 3 包）才限制趟数并暂停，最后一包（round ==
       * LIMITED_ROUNDS）的热循环体内因此不再做任何 state_addr / 轮次的全局读。 */
      cont_state_addr = panvk_nir_rt_load_table(
         &b, opts, PANVK_RT_CONTINUATION_TABLE_STATE_OFFSET, 1, 64);
      cont_record = panvk_rt_calls_cont_record_addr(
         &b, linear_index, cont_state_addr, cont_stride);

      nir_push_if(&b, nir_ine_imm(&b, cont_state_addr, 0));
      {
         nir_def *status = panvk_rt_calls_cont_load_u32(
            &b, cont_record, CONT_OFF_STATUS);

         nir_push_if(&b, nir_ieq_imm(&b, status,
                                     (int)PANVK_RT_CONTINUATION_STATUS_DONE));
         {
            nir_jump(&b, nir_jump_return);
         }
         nir_pop_if(&b, NULL);

         nir_push_if(&b, nir_ieq_imm(
                            &b, status,
                            (int)PANVK_RT_CONTINUATION_STATUS_PAUSED));
         {
            nir_store_var(&b, cont_fresh, nir_imm_false(&b), 0x1);
            panvk_rt_calls_cont_restore_state(&b, cont_record, &state, &calls);
            panvk_rt_calls_cont_copy_stack(
               &b, cont_record, nir_load_var(&b, calls.stack_ptr), false);
         }
         nir_pop_if(&b, NULL);

         nir_store_var(&b, cont_round_var,
                       panvk_rt_calls_cont_load_u32(
                          &b, cont_record, CONT_OFF_ROUND),
                       0x1);
      }
      nir_pop_if(&b, NULL);

      cont_round = nir_load_var(&b, cont_round_var);
      cont_can_pause = nir_iand(
         &b, nir_ine_imm(&b, cont_state_addr, 0),
         nir_ult_imm(&b, cont_round,
                     (int)PANVK_RT_CONTINUATION_LIMITED_ROUNDS));

      nir_push_if(&b, nir_load_var(&b, cont_fresh));
      {
         /* 栈与两个基址的初值。栈占暂存区开头的 stack_capacity 字节，栈指针从 0
          * 起算；光线生成是最外层的帧，两个基址置 0 只是为了让它们在每条路径上都
          * 有定义。 */
         panvk_rt_calls_emit_entry_init(&b, opts, segments, &state, &calls);
      }
      nir_pop_if(&b, NULL);
   } else {
      /* 光线生成只有一条记录、没有下标：记录指针写一次，第一段的段号按组句柄算。
       *
       * 查表的结果不在已分配的段号里时把段号置 0，循环第一趟就退出：零组（记录里的
       * 句柄为 0）、记录里的句柄不属于本管线的光线生成阶段、表里出现越界值都属于这
       * 一类。规范规定零组什么都不执行，因此不能让它带着返回标记进循环——返回标记
       * 与任何段号都不相等，循环会一趟也退不出来。 */
      panvk_rt_calls_emit_entry_init(&b, opts, segments, &state, &calls);
   }

   /* 调度循环。栈指针的初值是 0，在入口处写入（见上面）。
    *
    * 循环的一趟是"一串段的执行"，按段号分三步走：
    *   1. 段号 0 是退出，也是唯一的出口；
    *   2. 段号 1 是遍历段：跑一遍遍历，段末处置按命中结果把段号排到某个最近命中或
    *      未命中的开头段；
    *   3. 否则在第一相的分派表里找一段跑。这张表里只有不从调用点回来的开头段，即光线
    *      生成与可调用阶段的开头段（它们由入口与 execute_callable 直接进来）；
    *   4. 同趟续跑相（panvk_rt_calls_emit_same_trip）：段号落在"可以接着跑"的那一批段
    *      上就地接着跑，跑完再判，直到段号不在那一批里——这一批是最近命中与未命中的
    *      开头段，加上**所有**恢复段。
    *
    * 第 4 步是一趟里跑完整条调用链的来由：被调者结束时，段末处置把栈里的返回项弹成
    * 调用方的恢复段号，而恢复段就在同一趟里接着跑（弹帧、跑段内代码），它的段末处置
    * 再弹返回项，接着往下。于是"下降"与"展开"折进同一趟的一串：一次 trace_ray 的下降
    * （遍历段加它选出的进入段）与随后的展开（一层层恢复段）都在这串里，整条光线只占
    * trav+2 趟（模型数；主机解释器实测深度 15 的一条光线 17 趟，判红实验 18 趟）。
    * 两相分派是 2×trav+2，三相分派是 3×trav+2。判据是"任何恢复段都接着跑"，不看
    * 调用点之后还有没有代码：真形状（CTS 的 chitN/missN 在 trace 之后还要写载荷）因此
    * 也省下那趟。
    *
    * 第 4 步的判据为什么可以放到"所有恢复段"上、而不必看调用点之后还有没有代码：
    *   - 恢复段跑的是调用点之后的那段着色，它的第一条 rt_resume 由
    *     panvk_rt_calls_lower_instr 降成"栈指针减去帧大小"，即弹掉调用点压下的帧
    *     （panvk_nir_rt_calls.h 的栈约定）；排进表里既不跳过这一步，也不改变段内代码
    *     的语义——段号、栈指针、载荷基址、命中属性基址都由同一批降法算出，与它独占
    *     一趟时逐条相同；
    *   - 恢复段内的跨调用点值从栈帧里读（spill），弹帧发生在段首、读发生在段内，次序
    *     不变；写载荷与写记录用的载荷基址在调用点就存成了相对被调一层帧底的偏移，
    *     rt_resume 降法把它加回到弹帧之后的栈指针（panvk_rt_calls_lower_instr），因此
    *     与走下一趟时同值；
    *   - rt.dispatch=假 的命中对象遍历（只做遍历、段号留返回标记）与
    *     hit_object_execute_shader 都不受影响：前者走的是遍历段的段末处置，后者是
    *     调用点压帧 + 段号排到进入段，进入段本来就在这一批里（改动前在第二相）；
    *   - execute_callable 的调用点排的是可调用阶段的开头段，开头段在第一相的表里、
    *     不在这一批里，因此这一趟到此结束，可调用阶段在下一趟的第一相进入——不会把
    *     它误当"接着跑"；
    *   - 一趟里段号可能在第一相之后又被改写：第一相的分派链在进入时先把段号置 0
    *     （"没有段命中就退出"的安全网），所以第 4 步读到的是"这一段跑完之后的段号"，
    *     不是第一相读到的那个。
    *
    * 两张表必须恰好分区：任何落在两张表之外的段号都会在下一趟的第一相里被先归 0，那
    * 一段的着色就被静默跳过。panvk_rt_calls_check_partition 在主机编译期断言"每个段号
    * 恰好落进一张表、两张表都按段号严格递增"，不是靠"合法着色器"守着——这一条也就是
    * "进入段号与恢复段号不会在趟边界上残留"的断言：一趟结束时段号只可能是 0（退出）或
    * 1（遍历），两者都不在表里；能从段里留下的非零段号必是某个段号，必在某张表里。
    * 两张表的二分前提（升序）同样由它断言。
    *
    * 一张表里各段只出现一次，代码不复制；段数与段号都不变。
    *
    * 一趟里段末处置有几处：第 2 步一处、第 3 步每一段一处、第 4 步每一轮一处。同一处
    * 不会重复弹栈：段末处置只在段号仍等于返回标记时动手，弹过一次之后段号是恢复段号，
    * 不等于返回标记，下一处因此不再动手。
    *
    * 一趟能跑多少段？第 4 步的循环只在两种情况下继续：上一段正常结束（段末处置弹掉
    * PANVK_RT_STACK_ALIGNMENT 字节的返回项，栈指针减同样多），或者上一段发出的是
    * hit_object_execute_shader（压进一帧，栈指针至少加一个返回项加帧，段号排到最近命中
    * 或未命中的开头段）。前者以调用深度为界，后者以栈容量为界，两者都有限，因此一趟
    * 不会变成无界循环。发出 trace_ray 的段把段号
    * 排成遍历段（遍历段不在这一批里），发出 execute_callable 的段排成可调用阶段的开头
    * 段（也不在这一批里），两种调用之后这一趟就结束、回到下一趟：递归的"下降"仍是一
    * 层一趟。这就是"一次 trace_ray 只占一趟"的边界。
    *
    * 循环的出口只有一个：段号为 0。任何一段正常结束（没有发出调用）时只把段号留在
    * 返回标记上，由段末处置决定弹栈或结束；光线生成的段是最外层的帧，段末处置把它置
    * 0。因此循环的次数由调用深度与段数决定，不会无界。
    *
    * 入口与第一相各有一处归 0：入口查表的结果不在已分配的段号里时直接置 0（见上面）；
    * 第一相的分派链在进入时先置 0，只有段号与某一个段相等时才由那一段改写。因此任何
    * 不在 {0, 1, 2 到最后一段的段号} 里的值都在本趟结束时归 0，循环必然终止。
    *
    * 栈指针不会小于初值：只有段末处置弹栈，而每一次压栈都在某个调用点，调用返回时必
    * 经过一次段末处置，因此返回项的读取次数不多于压栈次数；栈指针等于初值时只剩光线
    * 生成的段在跑，它们把段号置 0 而不是弹栈。同一段在一趟里跑多次（展开链上相邻几层
    * 常是同一个恢复段）不破坏这一条：每一轮 continue 都对应先前一次压栈。 */
   const uint32_t total_segs = segments->next_segment - PANVK_RT_SEGMENT_FIRST;
   struct panvk_rt_dispatch_seg *seg_list =
      ralloc_array(mem_ctx, struct panvk_rt_dispatch_seg, MAX2(total_segs, 1));
   struct panvk_rt_dispatch_seg *same_trip_list =
      ralloc_array(mem_ctx, struct panvk_rt_dispatch_seg, MAX2(total_segs, 1));
   uint32_t seg_count = 0;
   uint32_t same_trip_count = 0;

   for (uint32_t i = 0; i < segments->stage_count; i++) {
      const struct panvk_rt_stage_segments *stage = &segments->stages[i];

      for (uint32_t j = 0; j < stage->segment_count; j++) {
         const struct panvk_rt_dispatch_seg item = {
            .segment = &stage->segments[j],
            .outermost = stage->kind == MESA_SHADER_RAYGEN,
         };

         /* 同一个阶段的段号连续，两张表因此都按段号递增排：分派的二分要求如此。
          * 判据：开头段只有在由遍历段/命中对象的 execute 接手时才进同趟续跑相
          * （panvk_rt_calls_stage_same_trip），恢复段一律进（j != 0）。同一段只落进
          * 一张表，代码只出现一次。 */
         if (panvk_rt_calls_stage_same_trip(stage->kind) || j != 0)
            same_trip_list[same_trip_count++] = item;
         else
            seg_list[seg_count++] = item;
      }
   }

   panvk_rt_calls_check_partition(segments, seg_list, seg_count, same_trip_list,
                                  same_trip_count);

   nir_loop *loop = nir_push_loop(&b);
   {
      nir_def *next = nir_load_var(&b, calls.next);

      nir_push_if(&b, nir_ieq_imm(&b, next, (int)PANVK_RT_SEGMENT_EXIT));
      {
         nir_jump(&b, nir_jump_break);
      }
      nir_pop_if(&b, NULL);

      nir_push_if(&b, nir_ieq_imm(&b, next, (int)PANVK_RT_SEGMENT_TRAVERSAL));
      {
         panvk_rt_calls_emit_traversal(&b, &trace_opts, segments, &calls);
         panvk_rt_calls_emit_return(&b, &calls, false);
      }
      nir_push_else(&b, NULL);
      {
         /* 先按"没有任何段命中"置 0：命中的段在进入时把段号改成返回标记，随后按段内
          * 的调用与段末处置改写。分派链比较的是循环顶上读出的那一个值，必须在写 0
          * 之前取出。 */
         nir_store_var(&b, calls.next,
                       nir_imm_int(&b, (int)PANVK_RT_SEGMENT_EXIT), 0x1);

         panvk_rt_calls_emit_segment_dispatch(&b, seg_list, 0, seg_count, next,
                                              &calls, mem_ctx);
      }
      nir_pop_if(&b, NULL);

      /* 同趟续跑相：段号在这里重新读一次——遍历段与第一相的分派链都改过它。一段都没
       * 命中就退出循环（emit_same_trip 在 lo >= hi 时直接 break），所以 same_trip_count
       * 为 0 时整段不生成。 */
      if (same_trip_count != 0) {
         nir_loop *same = nir_push_loop(&b);
         {
            panvk_rt_calls_emit_same_trip(&b, same_trip_list, 0,
                                          same_trip_count,
                                          nir_load_var(&b, calls.next), &calls,
                                          mem_ctx);
         }
         nir_pop_loop(&b, same);
      }

      if (continuation) {
         const uint32_t limit = panvk_rt_continuation_step_limit(
            pipeline->max_ray_recursion_depth);
         nir_def *trips = nir_iadd_imm(&b, nir_load_var(&b, cont_trips), 1);
         nir_store_var(&b, cont_trips, trips, 0x1);

         /* 前 3 包限制趟数、存盘暂停；第 4 包（cont_can_pause 为假）不限趟数，
          * 一直跑到结束。循环外算好的 can_pause、round 与 record 直接复用。 */
         nir_push_if(&b, nir_iand(
                             &b, cont_can_pause,
                             nir_ige_imm(&b, trips, (int)limit)));
         {
            nir_push_if(&b, nir_ine_imm(
                                &b, nir_load_var(&b, calls.next),
                                (int)PANVK_RT_SEGMENT_EXIT));
            {
               nir_def *next = nir_load_var(&b, calls.next);
               nir_def *stack_ptr = nir_load_var(&b, calls.stack_ptr);

               panvk_rt_calls_cont_store_u32(&b, cont_record, CONT_OFF_NEXT,
                                             next);
               panvk_rt_calls_cont_store_u32(&b, cont_record,
                                             CONT_OFF_STACK_PTR, stack_ptr);
               panvk_rt_calls_cont_store_u32(
                  &b, cont_record, CONT_OFF_ROUND,
                  nir_iadd_imm(&b, cont_round, 1));
               panvk_rt_calls_cont_save_state(&b, cont_record, &state,
                                              &calls);
               panvk_rt_calls_cont_copy_stack(&b, cont_record, stack_ptr,
                                              true);
               panvk_rt_calls_cont_store_u32(
                  &b, cont_record, CONT_OFF_STATUS,
                  nir_imm_int(
                     &b, (int)PANVK_RT_CONTINUATION_STATUS_PAUSED));
               /* 本包预算用完：跳出调度循环返回，由下一个连续计算包续跑。 */
               nir_jump(&b, nir_jump_break);
            }
            nir_pop_if(&b, NULL);
         }
         nir_pop_if(&b, NULL);
      }
   }
   nir_pop_loop(&b, loop);

   if (continuation) {
      nir_push_if(&b, nir_iand(
                          &b, nir_ine_imm(&b, cont_state_addr, 0),
                          nir_ieq_imm(&b, nir_load_var(&b, calls.next),
                                      (int)PANVK_RT_SEGMENT_EXIT)));
      {
         panvk_rt_calls_cont_store_u32(
            &b, cont_record, CONT_OFF_STATUS,
            nir_imm_int(&b, (int)PANVK_RT_CONTINUATION_STATUS_DONE));
      }
      nir_pop_if(&b, NULL);
   }

   /* 段里的系统值换成读状态变量或读表（与单体路径同一遍，T25 的降低） */
   panvk_nir_rt_lower_sysvals(b.shader, &state, opts);

   /* 内联进来的指令带着各自着色器的 SSA 号，同一份着色器里会重号，整份重新编号
    * （与单体路径同一理由） */
   nir_index_ssa_defs(nir_shader_get_entrypoint(b.shader));

   /* 计算阶段的着色器不接受载荷与命中属性两种模式的变量，去掉（与单体路径同） */
   nir_remove_dead_variables(b.shader,
                             nir_var_shader_call_data | nir_var_ray_hit_attrib,
                             NULL);

   /* 收尾的几遍，与单体路径同一套 */
   NIR_PASS(_, b.shader, nir_lower_returns);
   NIR_PASS(_, b.shader, nir_inline_functions);
   NIR_PASS(_, b.shader, nir_lower_global_vars_to_local);

   /* 暂存区的布局：开头 stack_capacity 字节是栈，本着色器自己的变量（遍历的栈、
    * 内联进遍历段的任意命中与相交阶段的局部变量等）从它之后排起
    * （nir_lower_vars_to_explicit_types 对暂存区两种模式从 shader->scratch_size 起
    * 排）。栈必须落在这里声明的范围之内：PanVK 的预处理按 scratch_size 把整段暂存区
    * 换成数组再重新降低（panvk_rt_stack.h 的文件头），范围之外的访问没有存储。
    * 段里的暂存区读写已按栈指针平移，不再经过这一步。 */
   b.shader->scratch_size = stack_capacity;

   NIR_PASS(_, b.shader, nir_lower_vars_to_explicit_types,
            nir_var_shader_temp | nir_var_function_temp,
            glsl_get_natural_size_align_bytes);
   NIR_PASS(_, b.shader, nir_lower_vars_to_ssa);
   NIR_PASS(_, b.shader, nir_lower_explicit_io,
            nir_var_shader_temp | nir_var_function_temp,
            nir_address_format_32bit_offset);

   ralloc_free(mem_ctx);

   /* 暂存区总量（栈容量加本着色器自己的变量），只用于写原因与日志 */
   *scratch_size_out = b.shader->scratch_size;

   return b.shader;
}
