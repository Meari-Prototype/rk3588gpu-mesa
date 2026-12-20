/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 任务着色器主段降低的离线编译单测。
 *
 * 输入是 GLSL 编好的 SPIR-V（mesh_shaders/ 下的 .task，命令写在文件头），经
 * spirv_to_nir 与驱动同序的预处理（panvk_preprocess_nir、panvk_lower_nir_io 的
 * 那几步）之后交给 panvk_nir_lower_task_main，最后按 v10 编一遍。断言六件事：
 *   1. 降低前的形状与背景一致：spirv_to_nir 之后 payload 是
 *      nir_var_mem_task_payload 变量、EmitMeshTasksEXT 是
 *      launch_mesh_workgroups_with_payload_deref；payload 显式化之后是
 *      store_task_payload 与 launch_mesh_workgroups。这一步把两级的 NIR 各打印
 *      一次；
 *   2. 四份着色器的 payload 字节数、工作组大小与阶段，payload 的变量与指令一条
 *      不剩，launch_mesh_workgroups 不剩，共享内存的大小不变，nir_validate_shader
 *      通过；
 *   3. 记录头：16 字节的写落在 heap 起点 + task_off + 批内组号 × task_stride，四个
 *      字是派发的三轴组数与组数（按组数规则算，与 panvk_mesh_emit_count 同一判
 *      定）；载荷的访问在记录头之后 16 字节；
 *   4. 计数：对 mesh_total 有一条 32 位原子加（增量是派生的组数），任务调用数的
 *      查询是 task_inv_addr 不为 0 时的一条 64 位原子加（增量是工作组的调用数）；
 *   5. task_atomic 的 payload 原子落成全局内存的原子，没有共享内存的原子；
 *   6. payload 改成 16388 字节时降低返回假、原因串含 payload，再降一遍字节数不
 *      翻倍（仍为 16388）；四份都能按 v10 编出非空二进制。
 *
 * 期望值取自工作流给出的网格期望值表（组数规则、任务映射各一节），本测试不另算：
 * 派生的组数用 panvk_mesh_emit_count 算，任务线性号按第 7 节的算式还原。
 *
 * 另测网格的准备内核（panvk_nir_mesh_setup.h）：生成之后按 v10 编一遍；mode 取两个
 * 取值各代入一次、折叠之后，DRAW 一支剩组数规则的 64 位乘与 2^22 的比较常数，
 * AFTER_TASK 一支两者都没有；把控制块参数代成常数之后，两支写出的 total、plan_n 与
 * plan_last 与 panvk_mesh_emit_count、panvk_mesh_batch_plan 相同。
 */
// 文档：VK-GTS-MESH

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "util/u_dynarray.h"

#include "panvk_mesh_layout.h"
#include "panvk_mesh_plan.h"
#include "panvk_nir_lower_mesh.h"
#include "panvk_nir_lower_task.h"
#include "panvk_nir_mesh_setup.h"

#include "mesh_shaders/task_atomic_spv.h"
#include "mesh_shaders/task_basic_spv.h"
#include "mesh_shaders/task_big_spv.h"
#include "mesh_shaders/task_noemit_spv.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700），编 v10 的架构分支与型号表都用
 * 它。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

/* 单测给 sysval 的常数：heap 描述符单元的地址。它是唯一一个由回调给的 sysval，
 * 其余参数都从 heap 起点的控制块读。 */
#define TEST_HEAP_CELL 0x100000ull

/* 模拟的 heap 本体起点（描述符单元 base 字段读出的值）。 */
#define TEST_HEAP_BASE 0x40000000ull

/* 模拟的控制块取值：任务区从控制区之后起（4096）、任务记录步长 32（payload 4 字节，
 * 16 + 16）、本批从任务线性号 10 起、应用的任务网格 (4,2,3)。派发的工作组号与本地
 * 调用号各取一个值，核对地址与写出的值。 */
#define TEST_TASK_OFF    (PANVK_MESH_CTRL_B)
#define TEST_TASK_STRIDE 32u
#define TEST_TASK_FIRST  10u
#define TEST_GRID_X      4u
#define TEST_GRID_Y      2u
#define TEST_GRID_Z      3u
#define TEST_DISPATCHED  1u
#define TEST_LOCAL       0u

/* 一份着色器的期望。 */
struct task_case {
   const char *name;
   const uint32_t *spv;
   unsigned words;

   /* 应用的 payload 字节数。 */
   uint32_t payload_B;

   /* 一个工作组的调用数：任务调用数查询的增量。 */
   uint32_t invocations;

   /* EmitMeshTasksEXT 的三个数。不调它的着色器由 nir_lower_task_shader 补一条
    * (0,0,0)。 */
   uint32_t emit[3];

   /* 着色器读 gl_WorkGroupID 或 gl_NumWorkGroups：只有它们要还原任务组号，因此只有
    * 它们读控制块的 grid 与 task_first。 */
   bool reads_group_ids;

   /* 载荷在偏移 0 处的访问：写（带值）或原子加（带增量）。 */
   bool payload_atomic;
   uint32_t payload_value;
};

static const struct task_case task_cases[] = {
   {"task_basic", task_basic_spv, TASK_BASIC_SPV_WORDS, 4, 32, {2, 1, 1}, true,
    false, 11},
   {"task_atomic", task_atomic_spv, TASK_ATOMIC_SPV_WORDS, 4, 32, {1, 1, 1},
    false, true, 1},
   {"task_big", task_big_spv, TASK_BIG_SPV_WORDS, 16384, 128, {1, 1, 1}, false,
    false, 0},
   {"task_noemit", task_noemit_spv, TASK_NOEMIT_SPV_WORDS, 4, 32, {0, 0, 0},
    true, false, 3},
};

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 与 vk_nir.c 同序：内联、去私有变量初值、去掉非入口函数。 */
static void
vk_nir_cleanup_for_test(nir_shader *nir)
{
   nir_lower_variable_initializers(nir, nir_var_function_temp);
   nir_lower_returns(nir);
   nir_inline_functions(nir);
   nir_opt_copy_prop(nir);
   nir_opt_constant_folding(nir);
   nir_opt_deref(nir);
   nir_remove_non_entrypoints(nir);
   nir_lower_variable_initializers(nir, ~0);
   nir_split_var_copies(nir);
   nir_split_per_member_structs(nir);
   nir_remove_dead_variables(nir,
                             nir_var_shader_in | nir_var_shader_out |
                                nir_var_system_value,
                             NULL);
}

/* 共享内存变量的元素大小与对齐，取自 panvk_vX_shader.c 的 shared_type_info：每个
 * 元素是标量或向量，3 个分量的按 4 个算对齐。 */
static void
shared_type_size(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   assert(glsl_type_is_vector_or_scalar(type));

   const uint32_t comp_size =
      glsl_type_is_boolean(type) ? 4 : glsl_get_bit_size(type) / 8;
   const unsigned length = glsl_get_vector_elements(type);

   *size = comp_size * length;
   *align = comp_size * (length == 3 ? 4 : length);
}

/* 一份任务着色器按驱动同序的前处理。
 *
 * panvk_preprocess_nir 是每个架构文件里的静态函数，它另有一段要设备的描述符降低；
 * 这里照它的次序做能离线做的那几步：系统值降成 intrinsic、panfrost 的预处理；
 * 再加上 panvk_lower_nir_io 的变量拷贝与间接下标降低、I/O 降低，最后收集一次
 * 信息。payload 的显式化留给被测的降低函数：驱动在 panvk_lower_nir 里也只降共享
 * 内存。 */
static nir_shader *
task_shader_for_test(const uint32_t *spv, unsigned words, const char *name)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };

   nir_shader *nir = spirv_to_nir(spv, words, NULL, 0, MESA_SHADER_TASK, "main",
                                  &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "%s: spirv_to_nir returned NULL", name);
   if (nir == NULL)
      return NULL;

   vk_nir_cleanup_for_test(nir);

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);

   /* 与 panvk_preprocess_nir 同一组选项：有基础工作组号；四边形导数分组的重排只
    * 对 DERIVATIVE_GROUP_QUADS 的着色器生效。 */
   const nir_lower_compute_system_values_options sysval_opts = {
      .has_base_workgroup_id = true,
      .shuffle_local_ids_for_quad_derivatives = true,
   };

   nir_lower_compute_system_values(nir, &sysval_opts);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   /* panvk_lower_nir 对使用工作组内存的阶段做的两步：应用自己的共享数组。 */
   nir_lower_vars_to_explicit_types(nir, nir_var_mem_shared, shared_type_size);
   nir_lower_explicit_io(nir, nir_var_mem_shared,
                         nir_address_format_32bit_offset);

   nir_lower_var_copies(nir);
   nir_lower_indirect_derefs_to_if_else_trees(
      nir, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* sysval 回调：heap 描述符单元的地址给常数。驱动按图形 sysval 取值，取值不影响
 * 降低的形状。 */
static nir_def *
test_sysval_load(nir_builder *b, enum panvk_mesh_sysval sysval, unsigned bit_size,
                 UNUSED void *data)
{
   if (sysval == PANVK_MESH_SYSVAL_HEAP_CELL)
      return nir_imm_intN_t(b, TEST_HEAP_CELL, bit_size);

   UNREACHABLE("the task lowering must only ask for the heap descriptor cell");
   return NULL;
}

static const struct panvk_mesh_sysval_loader test_loader = {
   .load = test_sysval_load,
};

static unsigned
count_intrinsics(nir_shader *s, nir_intrinsic_op op)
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

static unsigned
count_payload_variables(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_variable_with_modes(var, s, nir_var_mem_task_payload)
      n++;

   return n;
}

/* 降低一份用例；*payload_B_out 是降低函数给出的 payload 字节数。 */
static nir_shader *
lower_case(const struct task_case *c, uint32_t *payload_B_out)
{
   const char *reason = NULL;
   uint32_t payload_B = 0;

   nir_shader *nir = task_shader_for_test(c->spv, c->words, c->name);
   if (nir == NULL)
      return NULL;

   CHECK(panvk_nir_lower_task_main(nir, &test_loader, &payload_B, &reason),
         "%s: the task lowering refused the shader (%s)", c->name,
         reason ? reason : "no reason");

   *payload_B_out = payload_B;

   return nir;
}

/* ---- 降低前的形状 ----
 *
 * 背景：spirv_to_nir 之后 payload 是 nir_var_mem_task_payload 变量，EmitMeshTasksEXT
 * 是 launch_mesh_workgroups_with_payload_deref；经 nir_lower_vars_to_explicit_types
 * 与 nir_lower_explicit_io 之后是 load_task_payload、store_task_payload、
 * task_payload_atomic* 与 launch_mesh_workgroups(x, y, z)。
 *
 * 本测试在 task_basic 上把两级的 NIR 各打印一次，逐条核对这两级形状。 */
static void
test_shape(void)
{
   nir_shader *nir =
      task_shader_for_test(task_basic_spv, TASK_BASIC_SPV_WORDS, "task_basic");

   if (nir == NULL)
      return;

   printf("---- task_basic after spirv_to_nir and the driver preprocessing ----\n");
   nir_print_shader(nir, stdout);
   fflush(stdout);

   CHECK(count_payload_variables(nir) == 1,
         "before the payload explicitization: %u payload variables, want 1",
         count_payload_variables(nir));
   CHECK(count_intrinsics(
            nir, nir_intrinsic_launch_mesh_workgroups_with_payload_deref) == 1,
         "before the payload explicitization: %u "
         "launch_mesh_workgroups_with_payload_deref, want 1",
         count_intrinsics(
            nir, nir_intrinsic_launch_mesh_workgroups_with_payload_deref));
   CHECK(count_intrinsics(nir, nir_intrinsic_launch_mesh_workgroups) == 0,
         "before the payload explicitization: launch_mesh_workgroups is already "
         "present");
   CHECK(count_intrinsics(nir, nir_intrinsic_store_task_payload) == 0,
         "before the payload explicitization: store_task_payload is already "
         "present");

   /* payload 显式化与降低函数里的那两步相同。 */
   nir_lower_vars_to_explicit_types(nir, nir_var_mem_task_payload,
                                    shared_type_size);
   nir_lower_explicit_io(nir, nir_var_mem_task_payload,
                         nir_address_format_32bit_offset);

   printf("---- task_basic after the payload explicitization ----\n");
   nir_print_shader(nir, stdout);
   fflush(stdout);

   /* 变量本身由 nir_lower_explicit_io 留在变量表里、不再有访问；降低函数在末尾
    * 用 nir_remove_dead_variables 删掉它（见 check_no_residue）。 */
   CHECK(count_payload_variables(nir) == 1,
         "after the payload explicitization: %u payload variables, want 1 left "
         "by the explicit I/O lowering",
         count_payload_variables(nir));
   CHECK(nir->info.task_payload_size == 4,
         "after the payload explicitization: task_payload_size %u, want 4",
         nir->info.task_payload_size);
   CHECK(count_intrinsics(nir, nir_intrinsic_store_task_payload) == 1,
         "after the payload explicitization: %u store_task_payload, want 1",
         count_intrinsics(nir, nir_intrinsic_store_task_payload));
   CHECK(count_intrinsics(nir, nir_intrinsic_launch_mesh_workgroups) == 1,
         "after the payload explicitization: %u launch_mesh_workgroups, want 1",
         count_intrinsics(nir, nir_intrinsic_launch_mesh_workgroups));
   CHECK(count_intrinsics(
            nir, nir_intrinsic_launch_mesh_workgroups_with_payload_deref) == 0,
         "after the payload explicitization: the payload deref launch is left");

   ralloc_free(nir);
}

/* 降低之后没有任务段的指令与 payload 的访问，也没有 payload 变量。 */
static void
check_no_residue(nir_shader *s, const char *name)
{
   CHECK(count_intrinsics(s, nir_intrinsic_launch_mesh_workgroups) == 0,
         "%s: launch_mesh_workgroups left", name);
   CHECK(count_intrinsics(
            s, nir_intrinsic_launch_mesh_workgroups_with_payload_deref) == 0,
         "%s: launch_mesh_workgroups_with_payload_deref left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_task_payload) == 0,
         "%s: load_task_payload left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_store_task_payload) == 0,
         "%s: store_task_payload left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_task_payload_atomic) == 0,
         "%s: task_payload_atomic left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_task_payload_atomic_swap) == 0,
         "%s: task_payload_atomic_swap left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_num_workgroups) == 0,
         "%s: load_num_workgroups left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_draw_id) == 0,
         "%s: load_draw_id left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_view_index) == 0,
         "%s: load_view_index left", name);
   CHECK(count_payload_variables(s) == 0, "%s: %u payload variables left", name,
         count_payload_variables(s));
}

/* 一条 64 位地址里的 iadd 立即数：地址形如 iadd(<基>, 常数)。控制块每一处读的
 * 地址都是"heap 起点 + offsetof"，记录内的偏移也是 iadd 的立即数。 */
static bool
addr_add_const(nir_def *addr, nir_def **base_out, uint64_t *imm_out)
{
   nir_alu_instr *alu = nir_def_as_alu_or_null(addr);

   if (alu == NULL || alu->op != nir_op_iadd || alu->def.num_components != 1)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      if (!nir_src_is_const(alu->src[i].src))
         continue;

      *imm_out = nir_src_as_uint(alu->src[i].src);
      *base_out = alu->src[1 - i].src.ssa;
      return true;
   }

   return false;
}

/* 一个 64 位常数 def 的值。 */
static bool
def_const_u64(nir_def *def, uint64_t *out)
{
   nir_load_const_instr *load = nir_def_as_load_const_or_null(def);

   if (load == NULL || def->num_components != 1)
      return false;

   *out = nir_const_value_as_uint(load->value[0], def->bit_size);
   return true;
}

/* 降低之后的控制块读：划分与本次绘制的字段各读一次，地址里的立即数必须是
 * offsetof(struct panvk_mesh_ctrl, 字段)。这一段核对"控制块里 task_off 的偏移
 * 常数"；记录内的 16 字节由下面的折叠核对。 */
struct ctrl_reads {
   bool task_off, task_stride, task_first, grid;
   bool mesh_total, task_inv_addr;
};

static void
record_ctrl_read(struct ctrl_reads *reads, uint64_t imm)
{
   const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);

   if (imm == offsetof(struct panvk_mesh_ctrl, task_off))
      reads->task_off = true;
   else if (imm == offsetof(struct panvk_mesh_ctrl, task_stride))
      reads->task_stride = true;
   else if (imm == offsetof(struct panvk_mesh_ctrl, task_first))
      reads->task_first = true;
   else if (imm == grid_off || imm == grid_off + sizeof(uint32_t) ||
            imm == grid_off + 2 * sizeof(uint32_t))
      reads->grid = true;
   else if (imm == offsetof(struct panvk_mesh_ctrl, mesh_total))
      reads->mesh_total = true;
   else if (imm == offsetof(struct panvk_mesh_ctrl, task_inv_addr))
      reads->task_inv_addr = true;
}

static struct ctrl_reads
collect_ctrl_reads(nir_shader *s)
{
   struct ctrl_reads reads = {0};

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            /* 控制块的读与 mesh_total 的原子加都是"heap 起点 + 字段偏移"。 */
            if (intr->intrinsic != nir_intrinsic_load_global &&
                intr->intrinsic != nir_intrinsic_global_atomic)
               continue;

            nir_def *base = NULL;
            uint64_t imm = 0;

            if (!addr_add_const(intr->src[0].ssa, &base, &imm))
               continue;

            /* 记录地址是 iadd(heap 起点, u2u64(…))，没有立即数，不会走到这里；
             * 走到这里的立即数就是控制块的字段偏移。 */
            record_ctrl_read(&reads, imm);
         }
      }
   }

   return reads;
}

static void
check_ctrl_reads(nir_shader *s, const struct task_case *c)
{
   const struct ctrl_reads reads = collect_ctrl_reads(s);

   CHECK(reads.task_off && reads.task_stride,
         "%s: the record address does not read task_off (%d) and task_stride (%d) "
         "from the control block",
         c->name, (int)reads.task_off, (int)reads.task_stride);
   CHECK(!c->reads_group_ids || (reads.task_first && reads.grid),
         "%s: the workgroup id does not read task_first (%d) and grid (%d) from "
         "the control block",
         c->name, (int)reads.task_first, (int)reads.grid);
   CHECK(reads.mesh_total,
         "%s: no atomic add to the mesh_total field of the control block",
         c->name);
   CHECK(reads.task_inv_addr,
         "%s: no control block read of task_inv_addr", c->name);
}

/* ---- 模拟执行：把读代成常数、折叠，核对记录头、载荷访问与两个原子 ----
 *
 * 常数替换分两步，中间做一次常数折叠：
 *   - 第一步按结构找：派发的工作组号、本地调用号，以及 heap 本体起点的读（地址以
 *     sysval 回调给的常数 TEST_HEAP_CELL 为基，四份着色器里只有这一条）；
 *   - 折叠之后控制块每一处读的地址都成为常数，第二步按"地址 − heap 起点"的偏移把
 *     32 位字段换成 TEST_ 常数。
 * 两头都折叠，记录头与载荷的地址、写出的值都成为常数。 */

/* heap 本体起点的读：地址是 TEST_HEAP_CELL 本身，或 iadd(TEST_HEAP_CELL, 常数)
 * （poly_heap 的 base 字段在结构体开头，偏移是 0）。 */
static bool
is_heap_base_read(nir_def *addr)
{
   uint64_t cell = 0;

   if (def_const_u64(addr, &cell))
      return cell == TEST_HEAP_CELL;

   nir_def *base = NULL;
   uint64_t imm = 0;

   return addr_add_const(addr, &base, &imm) && def_const_u64(base, &cell) &&
          cell == TEST_HEAP_CELL;
}

static bool
substitute_ids(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   const unsigned bit_size = intr->def.bit_size;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_workgroup_id:
      nir_def_replace(&intr->def,
                      nir_imm_uvec3_intN(b, TEST_DISPATCHED, 0, 0, bit_size));
      return true;

   case nir_intrinsic_load_local_invocation_id:
      nir_def_replace(&intr->def,
                      nir_imm_uvec3_intN(b, TEST_LOCAL, 0, 0, bit_size));
      return true;

   case nir_intrinsic_load_local_invocation_index:
      nir_def_replace(&intr->def, nir_imm_intN_t(b, TEST_LOCAL, bit_size));
      return true;

      /* 驱动的预处理把 gl_WorkGroupID 写成"工作组号 + 基础工作组号"，命令流把基础
       * 工作组号固定写 0。 */
   case nir_intrinsic_load_base_workgroup_id:
      nir_def_replace(&intr->def, nir_imm_zero(b, 3, bit_size));
      return true;

   case nir_intrinsic_load_global:
      if (intr->def.bit_size == 64 && intr->def.num_components == 1 &&
          is_heap_base_read(intr->src[0].ssa)) {
         nir_def_replace(&intr->def, nir_imm_int64(b, TEST_HEAP_BASE));
         return true;
      }
      return false;

   default:
      return false;
   }
}

/* 控制块的 32 位字段：地址（已经是常数）减去 heap 起点，是一个已知字段的偏移时，
 * 返回真并给出模拟取值。 */
static bool
ctrl_field_value(uint64_t off, uint32_t *value)
{
   const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);

   if (off == offsetof(struct panvk_mesh_ctrl, task_off))
      *value = TEST_TASK_OFF;
   else if (off == offsetof(struct panvk_mesh_ctrl, task_stride))
      *value = TEST_TASK_STRIDE;
   else if (off == offsetof(struct panvk_mesh_ctrl, task_first))
      *value = TEST_TASK_FIRST;
   else if (off == grid_off)
      *value = TEST_GRID_X;
   else if (off == grid_off + sizeof(uint32_t))
      *value = TEST_GRID_Y;
   else if (off == grid_off + 2 * sizeof(uint32_t))
      *value = TEST_GRID_Z;
   else
      return false;

   return true;
}

static bool
substitute_ctrl_fields(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_global ||
       intr->def.bit_size != 32 || intr->def.num_components != 1 ||
       !nir_src_is_const(intr->src[0]))
      return false;

   const uint64_t addr = nir_src_as_uint(intr->src[0]);
   uint32_t value;

   if (addr < TEST_HEAP_BASE || !ctrl_field_value(addr - TEST_HEAP_BASE, &value))
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, value));
   return true;
}

static void
fold_to_constants(nir_shader *s)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, s, nir_opt_copy_prop);
      NIR_PASS(progress, s, nir_opt_constant_folding);
      NIR_PASS(progress, s, nir_opt_algebraic);
      NIR_PASS(progress, s, nir_opt_dead_cf);
      NIR_PASS(progress, s, nir_opt_remove_phis);
      NIR_PASS(progress, s, nir_opt_cse);
      NIR_PASS(progress, s, nir_opt_dce);
   } while (progress);
}

/* 一次模拟执行里的一处全局写。 */
struct written_store {
   bool const_addr;
   uint64_t addr;
   unsigned components;
   unsigned write_mask;
   bool const_value;
   uint32_t word[4];
};

struct written_atomic {
   unsigned bit_size;
   nir_atomic_op op;
   bool const_addr;
   uint64_t addr;
   bool const_value;
   uint64_t value;
};

#define MAX_WRITES 16

struct writes {
   struct written_store stores[MAX_WRITES];
   unsigned store_count;
   struct written_atomic atomics[MAX_WRITES];
   unsigned atomic_count;
};

static void
collect_writes(nir_shader *s, struct writes *out)
{
   out->store_count = 0;
   out->atomic_count = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_store_global) {
               if (out->store_count >= MAX_WRITES)
                  continue;

               struct written_store *w = &out->stores[out->store_count++];

               w->const_addr = nir_src_is_const(intr->src[1]);
               w->addr = w->const_addr ? nir_src_as_uint(intr->src[1]) : 0;
               w->components = nir_src_num_components(intr->src[0]);
               w->write_mask = nir_intrinsic_write_mask(intr);
               w->const_value = nir_src_is_const(intr->src[0]);

               for (unsigned i = 0; i < w->components && i < 4; i++)
                  w->word[i] = w->const_value
                                  ? nir_src_comp_as_uint(intr->src[0], i)
                                  : 0;
            } else if (intr->intrinsic == nir_intrinsic_global_atomic) {
               if (out->atomic_count >= MAX_WRITES)
                  continue;

               struct written_atomic *w = &out->atomics[out->atomic_count++];

               w->bit_size = intr->def.bit_size;
               w->op = nir_intrinsic_atomic_op(intr);
               w->const_addr = nir_src_is_const(intr->src[0]);
               w->addr = w->const_addr ? nir_src_as_uint(intr->src[0]) : 0;
               w->const_value = nir_src_is_const(intr->src[1]);
               w->value = w->const_value ? nir_src_as_uint(intr->src[1]) : 0;
            }
         }
      }
   }
}

/* 表里的载荷值由下面这段核对：任务线性号 10 + 1 = 11 还原成 (3,0,1)（网格
 * (4,2,3)）；task_basic 写回线性号 11，task_noemit 写组号 x 3，task_big 的 0 号
 * 调用写 0，task_atomic 的原子加增量是 1。 */
static void
check_payload_expectations(void)
{
   uint32_t x, y, z;

   panvk_mesh_lin_to_xyz(TEST_TASK_FIRST + TEST_DISPATCHED, TEST_GRID_X,
                         TEST_GRID_Y, &x, &y, &z);

   CHECK(task_cases[0].payload_value ==
            x + TEST_GRID_X * (y + TEST_GRID_Y * z),
         "task_basic writes %u, the task linear number is %u",
         task_cases[0].payload_value, x + TEST_GRID_X * (y + TEST_GRID_Y * z));
   CHECK(task_cases[3].payload_value == x, "task_noemit writes %u, x is %u",
         task_cases[3].payload_value, x);
}

/* 常数折叠之后核对：记录头、载荷的访问与两个原子。 */
static void
check_record_writes(nir_shader *lowered, const struct task_case *c)
{
   nir_shader *s = nir_shader_clone(NULL, lowered);

   /* 先换组号、调用号与 heap 起点，折叠出控制块每一处读的常数地址；再按地址换控制
    * 块的字段，折叠出记录地址与写出的值。 */
   nir_shader_intrinsics_pass(s, substitute_ids, nir_metadata_control_flow, NULL);
   fold_to_constants(s);
   nir_shader_intrinsics_pass(s, substitute_ctrl_fields,
                              nir_metadata_control_flow, NULL);
   fold_to_constants(s);

   struct writes writes;

   collect_writes(s, &writes);

   /* 派生的组数按组数规则算，与 panvk_mesh_emit_count 同一判定。 */
   const uint32_t count =
      panvk_mesh_emit_count(c->emit[0], c->emit[1], c->emit[2]);

   const uint64_t header =
      TEST_HEAP_BASE + TEST_TASK_OFF +
      (uint64_t)TEST_DISPATCHED * TEST_TASK_STRIDE;

   /* 记录头：四个字是组数规则算出的三轴组数与组数，组数为 0 时三轴也是 0。 */
   const uint32_t want[4] = {
      count == 0 ? 0 : c->emit[0],
      count == 0 ? 0 : c->emit[1],
      count == 0 ? 0 : c->emit[2],
      count,
   };
   bool header_ok = false;

   for (unsigned i = 0; i < writes.store_count; i++) {
      const struct written_store *w = &writes.stores[i];

      if (!w->const_addr || w->addr != header)
         continue;

      header_ok = w->const_value && w->write_mask == 0xf &&
                  w->components == 4 && w->word[0] == want[0] &&
                  w->word[1] == want[1] && w->word[2] == want[2] &&
                  w->word[3] == want[3];
   }

   CHECK(header_ok,
         "%s: no 16-byte store of (%u,%u,%u,%u) at the record header (heap + "
         "%" PRIu64 ")",
         c->name, want[0], want[1], want[2], want[3], header);

   /* 载荷在记录头之后 16 字节：写一条，或原子加一条。 */
   const uint64_t payload = header + (uint64_t)panvk_mesh_task_stride(0);
   bool payload_ok = false;

   if (c->payload_atomic) {
      for (unsigned i = 0; i < writes.atomic_count; i++) {
         const struct written_atomic *w = &writes.atomics[i];

         if (!w->const_addr || w->addr != payload)
            continue;

         payload_ok = w->op == nir_atomic_op_iadd && w->bit_size == 32 &&
                      w->const_value && w->value == c->payload_value;
      }
   } else {
      for (unsigned i = 0; i < writes.store_count; i++) {
         const struct written_store *w = &writes.stores[i];

         if (!w->const_addr || w->addr != payload)
            continue;

         payload_ok = w->const_value && w->write_mask == 0x1 &&
                      w->word[0] == c->payload_value;
      }
   }

   CHECK(payload_ok,
         "%s: no %s of %u 16 bytes after the record header (heap + %" PRIu64
         ")",
         c->name, c->payload_atomic ? "global atomic add" : "store",
         c->payload_value, payload);

   /* mesh_total：32 位原子加，增量是派生的组数。 */
   const uint64_t mesh_total =
      TEST_HEAP_BASE + offsetof(struct panvk_mesh_ctrl, mesh_total);
   unsigned total_adds = 0;

   for (unsigned i = 0; i < writes.atomic_count; i++) {
      const struct written_atomic *w = &writes.atomics[i];

      if (w->bit_size != 32 || w->op != nir_atomic_op_iadd ||
          !w->const_addr || w->addr != mesh_total)
         continue;

      total_adds++;
      CHECK(w->const_value && w->value == count,
            "%s: mesh_total is added by %" PRIu64
            ", want the emitted count %u",
            c->name, w->value, count);
   }

   CHECK(total_adds == 1, "%s: %u atomic adds to mesh_total, want 1", c->name,
         total_adds);

   /* 任务调用数的查询：64 位原子加，地址取自控制块的 task_inv_addr（不是常数），
    * 增量是一个工作组的调用数。 */
   unsigned inv_adds = 0;

   for (unsigned i = 0; i < writes.atomic_count; i++) {
      const struct written_atomic *w = &writes.atomics[i];

      if (w->bit_size != 64 || w->op != nir_atomic_op_iadd || w->const_addr)
         continue;

      inv_adds++;
      CHECK(w->const_value && w->value == c->invocations,
            "%s: the task invocation counter is added by %" PRIu64 ", want %u",
            c->name, w->value, c->invocations);
   }

   CHECK(inv_adds == 1,
         "%s: %u atomic adds to the task invocation counter, want 1", c->name,
         inv_adds);

   ralloc_free(s);
}

/* 编译前把驱动取值的剩下几条 sysval 代成常数：基础工作组号 0、工作组大小取应用
 * 任务段的。其余的系统值 bifrost 自己取。 */
static bool
substitute_sysvals(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_base_workgroup_id:
      nir_def_replace(&intr->def, nir_imm_zero(b, 3, intr->def.bit_size));
      return true;

   case nir_intrinsic_load_workgroup_size: {
      const nir_shader *s = b->shader;
      nir_def *sizes = nir_vec3(b, nir_imm_int(b, s->info.workgroup_size[0]),
                                nir_imm_int(b, s->info.workgroup_size[1]),
                                nir_imm_int(b, s->info.workgroup_size[2]));

      nir_def_replace(&intr->def, sizes);
      return true;
   }

   default:
      return false;
   }
}

/* 按 v10 编一遍任务段，核对编出非空二进制。 */
static void
compile_v10(nir_shader *s, const char *name)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   nir_shader_intrinsics_pass(s, substitute_sysvals, nir_metadata_control_flow,
                              NULL);
   pan_postprocess_nir(s, BOARD_GPU_ID);

   /* 后处理可能新生成取 sysval 的指令，再代一次 */
   nir_shader_intrinsics_pass(s, substitute_sysvals, nir_metadata_control_flow,
                              NULL);

   pan_shader_compile(s, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);

   CHECK(size > 0, "%s: the lowered compute shader compiled to 0 bytes", name);

   util_dynarray_fini(&binary);
}

static void
test_case(const struct task_case *c)
{
   uint32_t payload_B = 0;
   nir_shader *nir = lower_case(c, &payload_B);

   if (nir == NULL)
      return;

   CHECK(payload_B == c->payload_B, "%s: payload_B_out %u, want %u", c->name,
         payload_B, c->payload_B);

   CHECK(nir->info.stage == MESA_SHADER_COMPUTE,
         "%s: the lowered shader is stage %s", c->name,
         mesa_shader_stage_name(nir->info.stage));
   CHECK(nir->info.workgroup_size[0] == c->invocations &&
            nir->info.workgroup_size[1] == 1 &&
            nir->info.workgroup_size[2] == 1,
         "%s: workgroup size %ux%ux%u, want %ux1x1", c->name,
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2], c->invocations);

   /* payload 不放共享内存：应用的共享内存大小不变。 */
   CHECK(nir->info.shared_size == 0,
         "%s: the lowered shader uses %u bytes of shared memory, want 0",
         c->name, nir->info.shared_size);

   check_no_residue(nir, c->name);

   /* 降低函数在调试构建里已经断言过；这里再显式校验一次，覆盖非调试构建。 */
   nir_validate_shader(nir, "after the task main lowering");

   check_ctrl_reads(nir, c);
   check_record_writes(nir, c);
   compile_v10(nir, c->name);

   ralloc_free(nir);
}

/* task_atomic：payload 的原子落成全局内存的原子，没有共享内存的原子。 */
static void
test_payload_atomic(void)
{
   uint32_t payload_B = 0;
   const struct task_case *c = &task_cases[1];
   nir_shader *nir = lower_case(c, &payload_B);

   if (nir == NULL)
      return;

   CHECK(count_intrinsics(nir, nir_intrinsic_shared_atomic) == 0,
         "%s: %u shared memory atomics left", c->name,
         count_intrinsics(nir, nir_intrinsic_shared_atomic));
   CHECK(count_intrinsics(nir, nir_intrinsic_shared_atomic_swap) == 0,
         "%s: %u shared memory atomic swaps left", c->name,
         count_intrinsics(nir, nir_intrinsic_shared_atomic_swap));
   /* 两处原子加：载荷与 mesh_total；任务调用数的查询地址本测试不计。 */
   CHECK(count_intrinsics(nir, nir_intrinsic_global_atomic) >= 2,
         "%s: %u global atomics, want at least 2", c->name,
         count_intrinsics(nir, nir_intrinsic_global_atomic));

   ralloc_free(nir);
}

/* 拒绝：payload 超过 16384 字节。显式化之后把 payload 的字节数改成 16388（记录
 * 头之外多出 4 字节），降低要返回假，原因串含 payload；再降一遍字节数不变。 */
static void
test_payload_reject(void)
{
   const char *reason = NULL;
   uint32_t payload_B = 0;

   nir_shader *nir = task_shader_for_test(task_big_spv, TASK_BIG_SPV_WORDS,
                                          "task_big");

   if (nir == NULL)
      return;

   nir_lower_vars_to_explicit_types(nir, nir_var_mem_task_payload,
                                    shared_type_size);
   nir_lower_explicit_io(nir, nir_var_mem_task_payload,
                         nir_address_format_32bit_offset);

   CHECK(nir->info.task_payload_size == 16384,
         "task_big: task_payload_size %u before the change, want 16384",
         nir->info.task_payload_size);

   nir->info.task_payload_size = 16388;

   const bool lowered =
      panvk_nir_lower_task_main(nir, &test_loader, &payload_B, &reason);

   CHECK(!lowered, "a 16388 byte payload was accepted");
   CHECK(reason != NULL && strstr(reason, "payload") != NULL,
         "the reject reason does not name the payload: %s",
         reason ? reason : "(no reason)");

   /* 再降一遍不翻倍：降低函数先删掉不再有访问的 payload 变量，已经显式化过的
    * 载荷不再排一次位置。 */
   CHECK(nir->info.task_payload_size == 16388,
         "task_big: task_payload_size %u after the lowering, want 16388",
         nir->info.task_payload_size);

   if (reason != NULL) {
      printf("task_big with a 16388 byte payload: %s\n", reason);
      fflush(stdout);
   }

   ralloc_free(nir);
}

/* ---- 准备内核 ----
 *
 * 生成之后核对四件事：
 *   1. 阶段是计算、工作组 1×1×1，nir_validate_shader 通过；
 *   2. 按 v10 计算着色器编出非空二进制；
 *   3. mode 代入常数折叠之后，DRAW 一支剩组数规则的 64 位乘与 2^22 的比较常数，
 *      AFTER_TASK 一支两者都没有；
 *   4. 两支读的控制块字段与写出的 total、plan_n、plan_last 与 panvk_mesh_emit_count、
 *      panvk_mesh_batch_plan 相同。
 *
 * 只有 mode 的第一遍折叠不代 grid 与 plan_B：代了之后整支都会折成常数，组数规则的
 * 算式就看不到了。
 */

/* 一批的组数取期望值表第 3 节的两个取值：网格批用用例 B 的 1816，任务批用 1023。 */
#define TEST_SETUP_PLAN_B      1816u
#define TEST_SETUP_PLAN_B_TASK 1023u

struct setup_case {
   const char *name;
   enum panvk_mesh_setup_mode mode;

   /* DRAW 一支读的三轴组数。 */
   uint32_t grid[3];

   /* AFTER_TASK 一支读的 mesh_total（任务批派生的网格组数之和）。 */
   uint32_t mesh_total;

   /* 命令流写进控制块的一批组数。 */
   uint32_t plan_B;
};

static const struct setup_case setup_cases[] = {
   /* 4 × 2 × 3 = 24 组，一批 1816 放得下。 */
   {"setup-draw", PANVK_MESH_SETUP_DRAW, {4, 2, 3}, 0, TEST_SETUP_PLAN_B},
   /* 4096 组按 1023 分批：5 批，末批 4 组（第 3 节的 (4096, 1023)）。 */
   {"setup-draw-many", PANVK_MESH_SETUP_DRAW, {4096, 1, 1}, 0,
    TEST_SETUP_PLAN_B_TASK},
   /* 一维超过 65535：组数为 0，批计划的两个字段都是 0。 */
   {"setup-draw-wide", PANVK_MESH_SETUP_DRAW, {65536, 1, 1}, 0,
    TEST_SETUP_PLAN_B},
   /* 任务批派生 2^22 组按 1816 分批：2310 批，末批 1160 组（第 3 节的
    * (4194304, 1816)）。 */
   {"setup-after-task", PANVK_MESH_SETUP_AFTER_TASK, {0, 0, 0}, 4194304u,
    TEST_SETUP_PLAN_B},
};

/* sysval 回调：与任务段的一样只给 heap 描述符单元的地址。 */
static nir_def *
setup_sysval_load(nir_builder *b, enum panvk_mesh_sysval sysval,
                  unsigned bit_size, UNUSED void *data)
{
   CHECK(sysval == PANVK_MESH_SYSVAL_HEAP_CELL,
         "the setup kernel asked for sysval %d, want the heap descriptor cell",
         (int)sysval);

   return nir_imm_intN_t(b, TEST_HEAP_CELL, bit_size);
}

static const struct panvk_mesh_sysval_loader setup_loader = {
   .load = setup_sysval_load,
};

/* 一个 32 位 load_global 落在控制块的哪个偏移。地址要已经是常数（heap 本体起点的读
 * 由 substitute_ids 先换成常数）。 */
static bool
setup_ctrl_field(const nir_intrinsic_instr *intr, uint64_t *off)
{
   if (intr->intrinsic != nir_intrinsic_load_global ||
       intr->def.bit_size != 32 || intr->def.num_components != 1 ||
       !nir_src_is_const(intr->src[0]))
      return false;

   const uint64_t addr = nir_src_as_uint(intr->src[0]);

   if (addr < TEST_HEAP_BASE)
      return false;

   *off = addr - TEST_HEAP_BASE;
   return true;
}

/* mode 代成常数；data 是 uint32_t 的取值。 */
static bool
substitute_setup_mode(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const uint32_t mode = *(const uint32_t *)data;
   uint64_t off;

   if (!setup_ctrl_field(intr, &off) ||
       off != offsetof(struct panvk_mesh_ctrl, mode))
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, mode));
   return true;
}

/* 控制块其余的参数代成常数；data 是 struct setup_case。 */
static bool
substitute_setup_params(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct setup_case *c = data;
   const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);
   uint64_t off;
   uint32_t value;

   if (!setup_ctrl_field(intr, &off))
      return false;

   if (off == offsetof(struct panvk_mesh_ctrl, plan_B))
      value = c->plan_B;
   else if (off == grid_off)
      value = c->grid[0];
   else if (off == grid_off + sizeof(uint32_t))
      value = c->grid[1];
   else if (off == grid_off + 2 * sizeof(uint32_t))
      value = c->grid[2];
   else if (off == offsetof(struct panvk_mesh_ctrl, mesh_total))
      value = c->mesh_total;
   else
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, value));
   return true;
}

/* 折叠之后还剩哪些控制块字段的读。 */
struct setup_ctrl_reads {
   bool grid;
   bool mesh_total;
   bool plan_B;
};

static struct setup_ctrl_reads
collect_setup_ctrl_reads(nir_shader *s)
{
   struct setup_ctrl_reads reads = {0};
   const size_t grid_off = offsetof(struct panvk_mesh_ctrl, grid);

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            uint64_t off;

            if (!setup_ctrl_field(nir_instr_as_intrinsic(instr), &off))
               continue;

            if (off == grid_off || off == grid_off + sizeof(uint32_t) ||
                off == grid_off + 2 * sizeof(uint32_t))
               reads.grid = true;
            else if (off == offsetof(struct panvk_mesh_ctrl, mesh_total))
               reads.mesh_total = true;
            else if (off == offsetof(struct panvk_mesh_ctrl, plan_B))
               reads.plan_B = true;
         }
      }
   }

   return reads;
}

/* 折叠之后有没有 64 位乘。组数规则把三个 32 位组数换成 64 位再相乘。 */
static bool
has_wide_mul(nir_shader *s)
{
   bool found = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op == nir_op_imul && alu->def.bit_size == 64)
               found = true;
         }
      }
   }

   return found;
}

static bool
is_compare_op(nir_op op)
{
   switch (op) {
   case nir_op_ieq:
   case nir_op_ine:
   case nir_op_ilt:
   case nir_op_ige:
   case nir_op_ult:
   case nir_op_uge:
      return true;
   default:
      return false;
   }
}

/* 折叠之后的比较里有没有 2^22（组数规则的总数上限）。 */
static bool
has_max_total_compare(nir_shader *s)
{
   bool found = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (!is_compare_op(alu->op))
               continue;

            for (unsigned i = 0; i < 2; i++) {
               const nir_src src = alu->src[i].src;

               if (nir_src_is_const(src) && src.ssa->bit_size == 64 &&
                   nir_src_as_uint(src) == PANVK_MESH_MAX_TOTAL)
                  found = true;
            }
         }
      }
   }

   return found;
}

/* 折叠之后有没有落在某个地址上的一条 32 位写。 */
static bool
has_store_at(const struct writes *w, uint64_t addr, uint32_t value, bool value_matters)
{
   for (unsigned i = 0; i < w->store_count; i++) {
      const struct written_store *st = &w->stores[i];

      if (!st->const_addr || st->addr != addr)
         continue;

      if (!value_matters || (st->const_value && st->write_mask == 0x1 &&
                             st->word[0] == value))
         return true;
   }

   return false;
}

/* 一支：先只代 mode 核对算式与读的字段，再代全部参数核对写出的三个值。 */
static void
check_setup_branch(const nir_shader *generated, const struct setup_case *c)
{
   struct setup_case params = *c;
   uint32_t mode = c->mode;

   nir_shader *shape = nir_shader_clone(NULL, generated);

   nir_shader_intrinsics_pass(shape, substitute_ids, nir_metadata_control_flow,
                              NULL);
   fold_to_constants(shape);
   nir_shader_intrinsics_pass(shape, substitute_setup_mode,
                              nir_metadata_control_flow, &mode);
   fold_to_constants(shape);

   /* 读的字段：DRAW 读 grid 与 plan_B，AFTER_TASK 读 mesh_total 与 plan_B。 */
   const struct setup_ctrl_reads reads = collect_setup_ctrl_reads(shape);
   const bool draw = c->mode == PANVK_MESH_SETUP_DRAW;

   CHECK(reads.plan_B, "%s: the kernel does not read plan_B from the control "
                       "block",
         c->name);

   if (draw) {
      CHECK(reads.grid && !reads.mesh_total,
            "%s: the DRAW branch reads grid %d and mesh_total %d, want grid only",
            c->name, (int)reads.grid, (int)reads.mesh_total);
      CHECK(has_wide_mul(shape),
            "%s: the DRAW branch has no 64-bit multiply", c->name);
      CHECK(has_max_total_compare(shape),
            "%s: the DRAW branch has no comparison against the 2^22 total limit",
            c->name);
   } else {
      CHECK(reads.mesh_total && !reads.grid,
            "%s: the AFTER_TASK branch reads mesh_total %d and grid %d, want "
            "mesh_total only",
            c->name, (int)reads.mesh_total, (int)reads.grid);
      CHECK(!has_wide_mul(shape),
            "%s: the AFTER_TASK branch has a 64-bit multiply", c->name);
      CHECK(!has_max_total_compare(shape),
            "%s: the AFTER_TASK branch compares against the 2^22 total limit",
            c->name);
   }

   /* 组数与批计划由 panvk_mesh_plan.h 的纯函数算：着色器与命令录制共用一份算式。 */
   const uint32_t total =
      draw ? panvk_mesh_emit_count(c->grid[0], c->grid[1], c->grid[2])
           : c->mesh_total;
   uint32_t plan_n = 0;
   uint32_t plan_last = 0;

   panvk_mesh_batch_plan(total, c->plan_B, &plan_n, &plan_last);

   nir_shader *values = nir_shader_clone(NULL, shape);

   nir_shader_intrinsics_pass(values, substitute_setup_params,
                              nir_metadata_control_flow, &params);
   fold_to_constants(values);

   struct writes writes;

   collect_writes(values, &writes);

   const uint64_t total_addr =
      TEST_HEAP_BASE + offsetof(struct panvk_mesh_ctrl, total);
   const uint64_t plan_n_addr =
      TEST_HEAP_BASE + offsetof(struct panvk_mesh_ctrl, plan_n);
   const uint64_t plan_last_addr =
      TEST_HEAP_BASE + offsetof(struct panvk_mesh_ctrl, plan_last);

   if (draw) {
      CHECK(has_store_at(&writes, total_addr, total, true),
            "%s: no store of total %u at the control block", c->name, total);
   } else {
      CHECK(!has_store_at(&writes, total_addr, 0, false),
            "%s: the AFTER_TASK branch writes total", c->name);
   }

   CHECK(has_store_at(&writes, plan_n_addr, plan_n, true),
         "%s: no store of plan_n %u (total %u, batch %u)", c->name, plan_n,
         total, c->plan_B);
   CHECK(has_store_at(&writes, plan_last_addr, plan_last, true),
         "%s: no store of plan_last %u (total %u, batch %u)", c->name, plan_last,
         total, c->plan_B);

   ralloc_free(values);
   ralloc_free(shape);
}

static void
test_mesh_setup(void)
{
   nir_shader *nir = panvk_nir_build_mesh_setup(
      pan_get_nir_shader_compiler_options(GPU_ARCH), &setup_loader);

   CHECK(nir != NULL, "the mesh setup kernel NIR could not be built");
   if (nir == NULL)
      return;

   CHECK(nir->info.stage == MESA_SHADER_COMPUTE,
         "the mesh setup kernel is stage %s",
         mesa_shader_stage_name(nir->info.stage));
   CHECK(nir->info.workgroup_size[0] == 1 && nir->info.workgroup_size[1] == 1 &&
            nir->info.workgroup_size[2] == 1,
         "the mesh setup kernel workgroup is %ux%ux%u, want 1x1x1",
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2]);

   nir_validate_shader(nir, "the generated mesh setup kernel");

   printf("---- the generated mesh setup kernel ----\n");
   nir_print_shader(nir, stdout);
   fflush(stdout);

   for (unsigned i = 0; i < ARRAY_SIZE(setup_cases); i++) {
      check_setup_branch(nir, &setup_cases[i]);
      fflush(stdout);
   }

   /* 与驱动的设备级编译同序：先 panfrost 的预处理，再按 v10 编一遍。 */
   pan_preprocess_nir(nir, BOARD_GPU_ID);
   compile_v10(nir, "mesh setup");

   ralloc_free(nir);
}

int
main(void)
{
   /* SPIR-V 的解析要用 glsl 类型表，与设备无关；整个进程只初始化一次。 */
   glsl_type_singleton_init_or_ref();

   test_shape();
   fflush(stdout);

   check_payload_expectations();
   fflush(stdout);

   for (unsigned i = 0; i < ARRAY_SIZE(task_cases); i++) {
      test_case(&task_cases[i]);
      fflush(stdout);
   }

   test_payload_atomic();
   fflush(stdout);

   test_payload_reject();
   fflush(stdout);

   test_mesh_setup();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);

   glsl_type_singleton_decref();
   return failures ? 1 : 0;
}
