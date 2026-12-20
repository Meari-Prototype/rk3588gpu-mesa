/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 任务着色器主段的 NIR 降低：把应用的任务着色器降成计算着色器，payload 与派生的
 * 组数写进 GPU 队列 poly heap 上的任务记录。
 *
 * 降低前后的对应关系：
 *    - payload 变量 → 全局内存：heap 起点 + task_off + 批内任务组号 × task_stride
 *      + 记录头 16 字节 + 载荷内偏移。读、写与原子操作都换，原子操作落成全局内存
 *      的原子。理由：放进共享内存时 nir_lower_task_shader 把 payload 按 16 字节
 *      对齐接在应用的共享内存之后，应用用满规范允许的 32768 字节时会超过硬件的
 *      32768 字节；全局内存的 32 位原子与 8、16 位读写硬件都支持。
 *    - EmitMeshTasksEXT → 工作组屏障之后由 0 号调用按组数规则算派生的组数，写本组
 *      的记录头并把组数原子加到 mesh_total；task_inv_addr 不为 0 时再原子加本
 *      工作组的调用数。组数规则与 panvk_mesh_emit_count 同一判定。
 *    - gl_WorkGroupID → 线性号 task_first + 派发的工作组号 .x，按控制块的 grid
 *      还原成应用的三轴组号，与网格主段的 app_workgroup_id 同一算式；
 *      gl_GlobalInvocationID 随之按应用的组号重算；gl_NumWorkGroups → 控制块的
 *      grid。
 *    - gl_DrawID、gl_ViewIndex → 控制块的 draw_id、view_index。
 *
 * 合成的 NIR 不依赖 PAN_ARCH，也不碰 Vulkan 对象。sysval 只有 heap 描述符单元的
 * 地址，取自调用方给的回调：驱动传图形 sysval，离线单测传常数。其余参数都从 heap
 * 起点的控制块 struct panvk_mesh_ctrl 读，条文与偏移只在 panvk_mesh_plan.h 有
 * 一份。地址里的控制块偏移与记录头的 16 字节都留在 iadd 的立即数里，单测按它
 * 核对地址落在记录的哪个字。
 */
// 文档：VK-GTS-MESH

#include "panvk_nir_lower_task.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "panvk_mesh_plan.h"
#include "panvk_nir_mesh_plan.h"
#include "poly/geometry.h"
#include "util/log.h"
#include "util/ralloc.h"
#include "util/u_math.h"

/* 一个任务工作组的调用数上限，与报出的 maxTaskWorkGroupInvocations 相同（见
 * panvk_mesh_caps.h）：任务段是普通计算作业，受 maxComputeWorkGroupInvocations
 * 限制，Mali 的子组宽 16，128 个调用正好是 8 个子组。 */
#define PANVK_TASK_MAX_INVOCATIONS 128

/* payload 的字节数上限，与报出的 maxTaskPayloadSize 相同（见 panvk_mesh_caps.h）。 */
#define PANVK_TASK_MAX_PAYLOAD_B 16384

/* 载荷一次访存的字节数上限：bifrost 一次访存最多 16 字节。记录地址也只保证 16
 * 字节对齐（记录起点按 16 字节对齐，载荷从记录头之后的 16 字节起）。 */
#define PANVK_TASK_MAX_ACCESS_B 16

struct lower_task_state {
   const struct panvk_mesh_sysval_loader *loader;

   /* heap 本体起点：poly_heap 描述符单元的 base 字段。 */
   nir_def *heap_base;

   /* 派发的工作组号与它的 .x（批内任务组号）。这一条指令留着不换：应用的三轴
    * 组号由它还原，记录地址取它的 .x。 */
   nir_def *dispatched;
   nir_def *group;

   /* 一个工作组的调用数：任务调用数查询的增量。 */
   uint32_t invocations;
};

static bool
reject_reason_set(nir_shader *nir, const char **reject_reason, const char *fmt, ...)
{
   va_list args;

   va_start(args, fmt);
   *reject_reason = ralloc_vasprintf(nir, fmt, args);
   va_end(args);

   /* 原因串用英文：程序输出经 ssh 传回时中文会乱码。 */
   return false;
}

/* 控制块一个字段的地址。heap 起点是 64 位的 GPU 地址，控制块的偏移留在立即数里。 */
static nir_def *
ctrl_address(nir_builder *b, const struct lower_task_state *st, size_t off)
{
   return nir_iadd_imm(b, st->heap_base, off);
}

static nir_def *
ctrl_load_u32(nir_builder *b, const struct lower_task_state *st, size_t off)
{
   return nir_load_global(b, 1, 32, ctrl_address(b, st, off), .align_mul = 4);
}

static nir_def *
ctrl_load_u64(nir_builder *b, const struct lower_task_state *st, size_t off)
{
   return nir_load_global(b, 1, 64, ctrl_address(b, st, off), .align_mul = 8);
}

/* 任务记录头的字节数，payload 从它之后起。步长的算式只在 panvk_mesh_plan.h 有一
 * 份：载荷为 0 时 panvk_mesh_task_stride 的返回值就是记录头的 16 字节。 */
static uint32_t
task_record_header_B(void)
{
   return panvk_mesh_task_stride(0);
}

/* 任务记录里一个字节的地址：
 *
 *   heap 起点 + task_off + 批内任务组号 × task_stride + 常量偏移 [+ 载荷内偏移]
 *
 * 常量偏移是记录头、载荷变量的显式偏移与常量载荷偏移之和，总放在最外层 iadd 的
 * 立即数里；单测按它核对地址落在记录的哪个字。 */
static nir_def *
record_address(struct lower_task_state *st, nir_builder *b, uint32_t const_off,
               nir_def *extra_off)
{
   nir_def *off =
      ctrl_load_u32(b, st, offsetof(struct panvk_mesh_ctrl, task_off));
   nir_def *stride =
      ctrl_load_u32(b, st, offsetof(struct panvk_mesh_ctrl, task_stride));

   off = nir_iadd(b, off, nir_imul(b, st->group, stride));

   if (extra_off != NULL)
      off = nir_iadd(b, off, extra_off);

   off = nir_iadd_imm(b, off, const_off);

   return nir_iadd(b, st->heap_base, nir_u2u64(b, off));
}

/* 降低前的检查：payload 上限、工作组大小、读写自己的输出。
 *
 * payload 的字节数用显式化之后的取值：变量形式的 payload 大小由
 * nir_lower_vars_to_explicit_types 算出来，之前是 0。 */
static bool
check_shader(nir_shader *nir, uint32_t payload_B, const char **reject_reason)
{
   if (payload_B > PANVK_TASK_MAX_PAYLOAD_B) {
      return reject_reason_set(
         nir, reject_reason,
         "the task payload is %u bytes, the driver supports at most %u",
         payload_B, PANVK_TASK_MAX_PAYLOAD_B);
   }

   const unsigned wg_threads = nir->info.workgroup_size[0] *
                               nir->info.workgroup_size[1] *
                               nir->info.workgroup_size[2];

   if (wg_threads > PANVK_TASK_MAX_INVOCATIONS) {
      return reject_reason_set(
         nir, reject_reason,
         "workgroup size %u x %u x %u is %u invocations, at most %u",
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2], wg_threads,
         PANVK_TASK_MAX_INVOCATIONS);
   }

   /* EXT 网格的任务段没有输出变量。读写输出的指令来自 NV 网格的 gl_TaskCount，
    * 只支持 EXT 接口。 */
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_load_output &&
                intr->intrinsic != nir_intrinsic_store_output)
               continue;

            return reject_reason_set(
               nir, reject_reason,
               "the task shader uses %s at location %u, only the EXT mesh "
               "interface is supported",
               nir_intrinsic_infos[intr->intrinsic].name,
               nir_intrinsic_io_semantics(intr).location);
         }
      }
   }

   return true;
}

/* 本调用是不是工作组里的第 0 个。 */
static nir_def *
local_invocation_zero(nir_builder *b)
{
   /* 本地调用号 (0,0,0) 就是本地线性调用号 0，不用先算线性号。 */
   return nir_ball_iequal(b, nir_load_local_invocation_id(b),
                          nir_imm_zero(b, 3, 32));
}

/* 返回记录头的四个字：三轴组数与组数。组数按组数规则算，算式由
 * panvk_nir_mesh_plan.h 的 panvk_nir_mesh_emit_count 生成，判定与
 * panvk_mesh_emit_count 相同；组数为 0 时三轴也写 0。 */
static nir_def *
header_value(nir_builder *b, nir_def *dimensions)
{
   nir_def *x = nir_channel(b, dimensions, 0);
   nir_def *y = nir_channel(b, dimensions, 1);
   nir_def *z = nir_channel(b, dimensions, 2);
   nir_def *zero = nir_imm_int(b, 0);

   nir_def *n = panvk_nir_mesh_emit_count(b, x, y, z);

   /* 组数为 0 时三轴组数也写 0：网格段的前缀和不会读到上一批留下的组数。 */
   nir_def *none = nir_ieq_imm(b, n, 0);

   x = nir_bcsel(b, none, zero, x);
   y = nir_bcsel(b, none, zero, y);
   z = nir_bcsel(b, none, zero, z);

   return nir_vec4(b, x, y, z, n);
}

/* EmitMeshTasksEXT 的降低，次序照 RADV：
 *   1. 工作组屏障：payload 在全局内存里，模式含全局内存，等本组所有调用写完；
 *   2. 0 号调用按组数规则算派生的组数 n，写记录头，mesh_total 原子加 n；
 *   3. 0 号调用在 task_inv_addr 不为 0 时把本工作组的调用数原子加到该地址；
 *   4. 返回：nir_lower_task_shader 已经把这之后的代码删去并补了 jump_return，这里
 *      只删掉自己这条指令。 */
static void
emit_launch(nir_builder *b, struct lower_task_state *st, nir_def *dimensions)
{
   nir_barrier(b, .execution_scope = SCOPE_WORKGROUP,
               .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL,
               .memory_modes = nir_var_mem_global);

   nir_push_if(b, local_invocation_zero(b));
   {
      nir_def *header = header_value(b, dimensions);

      /* 记录头 16 字节一次写完：派生的三轴组数与组数。 */
      nir_store_global(b, header, record_address(st, b, 0, NULL),
                       .write_mask = 0xf, .align_mul = 4);

      /* 本任务批派生的网格组数之和，准备内核（AFTER_TASK）按它分批。 */
      nir_global_atomic(
         b, 32, ctrl_address(b, st, offsetof(struct panvk_mesh_ctrl, mesh_total)),
         nir_channel(b, header, 3), .atomic_op = nir_atomic_op_iadd);

      /* 任务调用数查询：地址为 0 表示不计。计数是 64 位的。 */
      nir_def *inv_addr =
         ctrl_load_u64(b, st, offsetof(struct panvk_mesh_ctrl, task_inv_addr));
      nir_if *if_inv = nir_push_if(b, nir_ine_imm(b, inv_addr, 0));
      {
         nir_global_atomic(b, 64, inv_addr,
                           nir_imm_int64(b, st->invocations),
                           .atomic_op = nir_atomic_op_iadd);
      }
      nir_pop_if(b, if_inv);
   }
   nir_pop_if(b, NULL);
}

/* 线性任务组号还原成应用的三轴组号：x 最快、其次 y、最后 z。线性号 = task_first
 * + 派发的工作组号 .x，后者是每批的一维派发里的组号。与网格主段的
 * app_workgroup_id 同一算式，参数改从控制块读。 */
static nir_def *
app_workgroup_id(nir_builder *b, struct lower_task_state *st, nir_def *dispatched)
{
   const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);

   nir_def *gx = ctrl_load_u32(b, st, grid_off);
   nir_def *gy = ctrl_load_u32(b, st, grid_off + sizeof(uint32_t));
   nir_def *first =
      ctrl_load_u32(b, st, offsetof(struct panvk_mesh_ctrl, task_first));

   nir_def *lin = nir_iadd(b, first, nir_channel(b, dispatched, 0));
   nir_def *qx = nir_udiv(b, lin, gx);
   nir_def *x = nir_umod(b, lin, gx);
   nir_def *y = nir_umod(b, qx, gy);
   nir_def *z = nir_udiv(b, lin, nir_imul(b, gx, gy));

   return nir_vec3(b, x, y, z);
}

/* 应用的三轴组数：控制块 grid 的三个 32 位字。 */
static nir_def *
load_ctrl_grid(nir_builder *b, struct lower_task_state *st)
{
   const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);

   return nir_vec3(
      b, ctrl_load_u32(b, st, grid_off),
      ctrl_load_u32(b, st, grid_off + sizeof(uint32_t)),
      ctrl_load_u32(b, st, grid_off + 2 * sizeof(uint32_t)));
}

static void
lower_workgroup_ids(nir_shader *nir, struct lower_task_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_load_num_workgroups) {
               nir_builder b = nir_builder_at(nir_before_instr(instr));
               nir_def *grid = load_ctrl_grid(&b, st);

               nir_def_replace(&intr->def,
                               nir_u2uN(&b, grid, intr->def.bit_size));
            } else if (intr->intrinsic == nir_intrinsic_load_workgroup_id &&
                       &intr->def != st->dispatched) {
               /* 换出的算式从开头那条派发组号算：算式自己的读取与新指令都是自己
                * 的，改写这一条的使用时不会碰到它们。这一条随后删掉。 */
               nir_builder b = nir_builder_at(nir_before_instr(instr));
               nir_def *remap = app_workgroup_id(&b, st, st->dispatched);

               nir_def_replace(&intr->def, remap);
            }
         }
      }
   }
}

/* 全局调用号 = 工作组号 × 工作组大小 + 本地调用号，按分量算（Vulkan 的定义）。
 * 这里用的是派发的工作组号；随后工作组号换成应用的组号，全局调用号因此跟着换成
 * 按应用的组号算出来的值。
 *
 * panfrost 的编译器选项 has_cs_global_id 为真，驱动的预处理已经给全局调用号加过
 * 一项 base_workgroup_id × 工作组大小；本条只换里层的 load_global_invocation_id，
 * 外加的那一项不动。 */
static void
lower_global_invocation_id(nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_global_invocation_id)
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));

            const unsigned bit_size = intr->def.bit_size;
            nir_def *group_id =
               nir_u2uN(&b, nir_load_workgroup_id(&b), bit_size);
            nir_def *group_size =
               nir_u2uN(&b, nir_load_workgroup_size(&b), bit_size);
            nir_def *local_id =
               nir_u2uN(&b, nir_load_local_invocation_id(&b), bit_size);

            nir_def *global = nir_iadd(&b, nir_imul(&b, group_id, group_size),
                                       local_id);

            nir_def_replace(&intr->def, global);
         }
      }
   }
}

/* payload 里一个字节的地址：记录头之后是本条记录的载荷。载荷变量的显式偏移在
 * intrinsic 的 base 里，动态下标在第一个源里。 */
static nir_def *
payload_address(struct lower_task_state *st, nir_builder *b, uint32_t base,
                nir_def *offset)
{
   return record_address(st, b, task_record_header_B() + base, offset);
}

/* 载荷访问的对齐：nir_lower_explicit_io 给变量直接访问填的是变量的"无限对齐"
 * （task_basic 为 256），而记录地址只保证 16 字节对齐。先按 nir_combined_align
 * 合成本次访问的对齐，再收敛到单次访存的上限；合并后的值是地址的对齐，偏移为 0。 */
static unsigned
payload_align(const nir_intrinsic_instr *intr)
{
   const unsigned align =
      nir_combined_align(nir_intrinsic_align_mul(intr),
                         nir_intrinsic_align_offset(intr));

   return MIN2(align, PANVK_TASK_MAX_ACCESS_B);
}

static void
lower_payload_intrinsics(nir_shader *nir, struct lower_task_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            nir_builder b = nir_builder_at(nir_before_instr(instr));

            switch (intr->intrinsic) {
            case nir_intrinsic_load_task_payload: {
               nir_def *addr = payload_address(
                  st, &b, nir_intrinsic_base(intr), intr->src[0].ssa);
               nir_def *load = nir_load_global(
                  &b, intr->def.num_components, intr->def.bit_size, addr,
                  .align_mul = payload_align(intr));

               nir_def_replace(&intr->def, load);
               break;
            }

            case nir_intrinsic_store_task_payload: {
               nir_def *addr = payload_address(
                  st, &b, nir_intrinsic_base(intr), intr->src[1].ssa);

               nir_store_global(&b, intr->src[0].ssa, addr,
                                .write_mask = nir_intrinsic_write_mask(intr),
                                .align_mul = payload_align(intr));
               nir_instr_remove(instr);
               break;
            }

            case nir_intrinsic_task_payload_atomic:
            case nir_intrinsic_task_payload_atomic_swap: {
               nir_def *addr = payload_address(
                  st, &b, nir_intrinsic_base(intr), intr->src[0].ssa);
               const nir_atomic_op op = nir_intrinsic_atomic_op(intr);
               nir_def *result;

               /* 源与全局原子的次序相同：偏移（换成地址）、数据、比较值。 */
               if (intr->intrinsic == nir_intrinsic_task_payload_atomic_swap) {
                  result = nir_global_atomic_swap(&b, intr->def.bit_size, addr,
                                                  intr->src[1].ssa,
                                                  intr->src[2].ssa,
                                                  .atomic_op = op);
               } else {
                  result = nir_global_atomic(&b, intr->def.bit_size, addr,
                                             intr->src[1].ssa, .atomic_op = op);
               }

               nir_def_replace(&intr->def, result);
               break;
            }

            default:
               break;
            }
         }
      }
   }
}

static void
lower_launch_mesh_workgroups(nir_shader *nir, struct lower_task_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_launch_mesh_workgroups)
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));

            emit_launch(&b, st, intr->src[0].ssa);

            /* 后面那条 jump_return 由 nir_lower_task_shader 补上，就是返回。 */
            nir_instr_remove(instr);
         }
      }
   }
}

/* gl_DrawID 与 gl_ViewIndex 换成控制块的值。 */
static void
lower_draw_and_view_ids(nir_shader *nir, struct lower_task_state *st)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            size_t off;

            if (intr->intrinsic == nir_intrinsic_load_draw_id)
               off = offsetof(struct panvk_mesh_ctrl, draw_id);
            else if (intr->intrinsic == nir_intrinsic_load_view_index)
               off = offsetof(struct panvk_mesh_ctrl, view_index);
            else
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));
            nir_def *value = ctrl_load_u32(&b, st, off);

            nir_def_replace(&intr->def, nir_u2uN(&b, value,
                                                 intr->def.bit_size));
         }
      }
   }
}

/* 改成计算阶段：工作组大小取应用任务段的，其余输入与输出信息清零，去掉已经降完
 * 的 payload 变量，按计算阶段重新收集一次。 */
static void
finish_shader(nir_shader *nir)
{
   const unsigned workgroup_size[3] = {
      nir->info.workgroup_size[0],
      nir->info.workgroup_size[1],
      nir->info.workgroup_size[2],
   };

   nir->info.stage = MESA_SHADER_COMPUTE;
   nir->info.next_stage = MESA_SHADER_NONE;
   memset(&nir->info.cs, 0, sizeof(nir->info.cs));
   nir->info.workgroup_size[0] = workgroup_size[0];
   nir->info.workgroup_size[1] = workgroup_size[1];
   nir->info.workgroup_size[2] = workgroup_size[2];
   nir->info.workgroup_size_variable = false;
   nir->info.inputs_read = 0;
   nir->info.outputs_written = 0;
   nir->info.outputs_read = 0;
   nir->info.has_transform_feedback_varyings = false;
   nir->xfb_info = NULL;

   /* payload 的访问已经全部换成全局内存：计算阶段不能再有这种模式的变量，删掉
    * 不再使用的 payload 变量后按计算阶段重新收集一次。 */
   nir_opt_dce(nir);
   nir_remove_dead_variables(nir, nir_var_mem_task_payload, NULL);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
}

/* 降低之后调试构建的断言：任务段的指令与 payload 的访问都不再留下，仍有一条
 * 派发组号的读取（只许取它的 .x）。 */
static void
check_lowered(nir_shader *nir)
{
#ifndef NDEBUG
   unsigned workgroup_ids = 0;
   bool bad_use = false;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            switch (intr->intrinsic) {
            case nir_intrinsic_launch_mesh_workgroups:
            case nir_intrinsic_load_task_payload:
            case nir_intrinsic_store_task_payload:
            case nir_intrinsic_task_payload_atomic:
            case nir_intrinsic_task_payload_atomic_swap:
            case nir_intrinsic_load_num_workgroups:
            case nir_intrinsic_load_draw_id:
            case nir_intrinsic_load_view_index:
               assert(!"task intrinsic left after lowering");
               break;

            case nir_intrinsic_load_workgroup_id: {
               workgroup_ids++;

               /* 只许取 .x：三轴组号的读法必须换掉，留 .x 的是批内组号。 */
               nir_foreach_use(use_src, &intr->def) {
                  if (nir_src_is_if(use_src)) {
                     bad_use = true;
                     continue;
                  }

                  const nir_instr *use = nir_src_parent_instr(use_src);

                  if (use->type != nir_instr_type_alu ||
                      nir_instr_as_alu(use)->op != nir_op_mov ||
                      nir_instr_as_alu(use)->def.num_components != 1)
                     bad_use = true;
               }
               break;
            }

            default:
               break;
            }
         }
      }
   }

   assert(workgroup_ids == 1 && !bad_use);
   nir_validate_shader(nir, "after the task main lowering");
#else
   (void)nir;
#endif
}

bool
panvk_nir_lower_task_main(nir_shader *nir,
                          const struct panvk_mesh_sysval_loader *loader,
                          uint32_t *payload_B_out,
                          const char **reject_reason)
{
   assert(nir->info.stage == MESA_SHADER_TASK);
   assert(loader != NULL && loader->load != NULL);

   /* payload 显式化要在检查之前：变量形式的 payload 大小在这一步才算出来。 */
   panvk_nir_lower_task_payload_to_explicit(nir);

   const uint32_t payload_B = nir->info.task_payload_size;

   if (!check_shader(nir, payload_B, reject_reason))
      return false;

   /* 补齐缺失的 launch_mesh_workgroups 并删去它之后的代码；三个选项都取 0，
    * payload 留给下面换成全局内存。 */
   const nir_lower_task_shader_options options = {0};

   if (!nir_lower_task_shader(nir, options)) {
      return reject_reason_set(nir, reject_reason,
                               "nir_lower_task_shader did not lower the %s stage",
                               mesa_shader_stage_name(nir->info.stage));
   }

   struct lower_task_state st = {
      .loader = loader,
      .invocations = nir->info.workgroup_size[0] * nir->info.workgroup_size[1] *
                     nir->info.workgroup_size[2],
   };

   /* 程序开头：读 heap 本体起点与派发的工作组号。之后所有地址都从这两条算。 */
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_impl(impl));

   nir_def *cell =
      loader->load(&b, PANVK_MESH_SYSVAL_HEAP_CELL, 64, loader->data);

   /* 堆描述符单元的 base 字段保存 heap 本体的起点，清零命令流在执行时补写。 */
   st.heap_base = nir_load_global(
      &b, 1, 64, nir_iadd_imm(&b, cell, offsetof(struct poly_heap, base)),
      .align_mul = 8);

   st.dispatched = nir_load_workgroup_id(&b);
   st.group = nir_channel(&b, st.dispatched, 0);

   lower_global_invocation_id(nir);
   lower_workgroup_ids(nir, &st);
   lower_payload_intrinsics(nir, &st);
   lower_launch_mesh_workgroups(nir, &st);
   lower_draw_and_view_ids(nir, &st);

   /* 上面几步在指令中间插了控制流（屏障与 0 号调用的分支），前一个遍留下的支配树
    * 与块号不再成立；全部丢掉，由下面按需重算。 */
   nir_metadata_invalidate(nir);

   finish_shader(nir);
   check_lowered(nir);

   *payload_B_out = payload_B;

   return true;
}
