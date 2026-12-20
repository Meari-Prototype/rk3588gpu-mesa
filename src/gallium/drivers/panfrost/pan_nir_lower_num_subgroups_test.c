/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 子组数降级的 PC 单测（meson test，仅 x64 host）。
 *
 * 被测的是 pan_nir_lower_num_subgroups.h 的 pan_nir_lower_num_subgroups，驱动
 * （pan_shader.c 的 panfrost_shader_compile）对计算程序在进 Mali 编译器之前调它。
 *
 * 内核的形态取自 OpenCL 一致性测试的 sub_group_dispatch 用例：把
 * get_num_sub_groups() 的返回值写进一个缓冲，不带 reqd_work_group_size，所以工作组
 * 大小可变。开发板上这种内核在编译器里断言中止（开发板实测：
 * "Assertion failed: !b->shader->info.workgroup_size_variable"）。
 *
 * 三组用例：
 *   1. 工作组大小可变：降级后不再有 load_num_subgroups，改读一次
 *      load_workgroup_size；把这条读换成常数再折叠，写进缓冲的值等于线程数向上
 *      取整除以子组宽。
 *   2. 工作组大小固定：降级后不再有 load_num_subgroups，也不读
 *      load_workgroup_size，写进缓冲的值直接是常数。
 *   3. 整链：可变内核（另读子组号）照驱动的次序走降级、编译器的前后处理与系统值
 *      降级，不中止；工作组大小落在系统值 PAN_SYSVAL_LOCAL_GROUP_SIZE 上，最后
 *      编出非空二进制。
 *
 * 工作组大小的取值：子组宽 16、每组最多 1024 个线程即 64 个子组（开发板实测，
 * Mali-G610）；一致性测试按子组数 64 到 1 逐个取一维的工作组大小，再把同样的线程数
 * 摊到二维、三维。另加不满一个子组与不是子组宽整数倍的大小。
 * 文档：CMP-RCL-PCAPS
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_nir.h"
#include "pan_nir_lower_num_subgroups.h"

/* 开发板的设备：Mali-G610，Valhall v10，子组宽 16。 */
#define TEST_ARCH   10
#define TEST_GPU_ID 0xa8670000u

static int failures;

/* 失败时立刻刷出去：后面的用例如果中止，缓冲里的失败消息会丢 */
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

/* 一致性测试那种内核：子组数写进缓冲 0 的开头。with_subgroup_id 时把子组号也加
 * 进去，让整链用例同时经过编译器里子组号的降级。 */
static nir_shader *
build_kernel(const nir_shader_compiler_options *options, bool variable,
             const uint16_t size[3], bool with_subgroup_id)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options,
                                                  "num-subgroups-kernel");
   b.shader->info.workgroup_size_variable = variable;
   if (!variable)
      memcpy(b.shader->info.workgroup_size, size, 3 * sizeof(size[0]));

   nir_def *val = nir_load_num_subgroups(&b);
   if (with_subgroup_id)
      val = nir_iadd(&b, val, nir_load_subgroup_id(&b));

   nir_store_ssbo(&b, val, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
                  .write_mask = 1, .align_mul = 4);
   return b.shader;
}

struct find_state {
   nir_intrinsic_op op;
   unsigned count;
   nir_intrinsic_instr *last;
};

static bool
find_instr(UNUSED nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct find_state *st = data;

   if (intr->intrinsic == st->op) {
      st->count++;
      st->last = intr;
   }
   return false;
}

static struct find_state
find(nir_shader *s, nir_intrinsic_op op)
{
   struct find_state st = {.op = op};

   nir_shader_intrinsics_pass(s, find_instr, nir_metadata_all, &st);
   return st;
}

/* 扮演系统值上传：把读工作组大小换成当次派发的大小 */
static bool
set_workgroup_size(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const uint16_t *size = data;

   if (intr->intrinsic != nir_intrinsic_load_workgroup_size)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_ivec3(b, size[0], size[1], size[2]));
   return true;
}

/* 写进缓冲的值；不是常数时回 false */
static bool
stored_value(nir_shader *s, uint32_t *value)
{
   struct find_state store = find(s, nir_intrinsic_store_ssbo);

   if (store.count != 1 || !nir_src_is_const(store.last->src[0]))
      return false;

   *value = nir_src_as_uint(store.last->src[0]);
   return true;
}

static void
run_lower_case(const nir_shader_compiler_options *options, bool variable,
               unsigned subgroup_size, const uint16_t size[3])
{
   const char *kind = variable ? "variable" : "fixed";
   const uint32_t threads = (uint32_t)size[0] * size[1] * size[2];
   const uint32_t want = DIV_ROUND_UP(threads, subgroup_size);
   nir_shader *s = build_kernel(options, variable, size, false);

   CHECK(find(s, nir_intrinsic_load_num_subgroups).count == 1,
         "%s %ux%ux%u: kernel was built without load_num_subgroups", kind,
         size[0], size[1], size[2]);

   const bool progress = pan_nir_lower_num_subgroups(s, subgroup_size);
   nir_validate_shader(s, "after pan_nir_lower_num_subgroups");

   const unsigned left = find(s, nir_intrinsic_load_num_subgroups).count;
   const unsigned size_reads = find(s, nir_intrinsic_load_workgroup_size).count;

   CHECK(progress && left == 0,
         "%s %ux%ux%u subgroup size %u: load_num_subgroups left %u (want 0), "
         "progress %d (want 1)",
         kind, size[0], size[1], size[2], subgroup_size, left, progress);
   CHECK(size_reads == (variable ? 1u : 0u),
         "%s %ux%ux%u subgroup size %u: load_workgroup_size count %u (want %u)",
         kind, size[0], size[1], size[2], subgroup_size, size_reads,
         variable ? 1u : 0u);

   if (variable)
      nir_shader_intrinsics_pass(s, set_workgroup_size,
                                 nir_metadata_control_flow, (void *)size);
   nir_opt_constant_folding(s);

   uint32_t got = 0;
   const bool is_const = stored_value(s, &got);

   CHECK(is_const && got == want,
         "%s %ux%ux%u subgroup size %u: stored num_subgroups const %d value "
         "%" PRIu32 " (want %" PRIu32 ")",
         kind, size[0], size[1], size[2], subgroup_size, is_const, got, want);

   ralloc_free(s);
}

/* 照 panfrost_shader_compile 对计算程序的次序走一遍。前两组用例失败时不走：没有
 * 降级时编译器在这里断言中止，后面用例的输出会丢。 */
static void
run_chain_case(const nir_shader_compiler_options *options)
{
   static const uint16_t unused_size[3] = {0, 0, 0};
   nir_shader *s = build_kernel(options, true, unused_size, true);

   pan_nir_lower_num_subgroups(s, pan_subgroup_size(TEST_ARCH));
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_early(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);

   /* 编译器的子组降级只改用点不删原指令，死指令由编译前的优化循环清
    *（bi_optimize_nir）；这里显式清一遍再核 */
   nir_opt_dce(s);
   CHECK(find(s, nir_intrinsic_load_num_subgroups).count == 0 &&
            find(s, nir_intrinsic_load_subgroup_id).count == 0,
         "chain: subgroup system values left after the compiler lowering "
         "(num_subgroups %u, subgroup_id %u)",
         find(s, nir_intrinsic_load_num_subgroups).count,
         find(s, nir_intrinsic_load_subgroup_id).count);

   struct panfrost_sysvals sysvals;
   memset(&sysvals, 0, sizeof(sysvals));
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   bool have_size = false;
   for (unsigned i = 0; i < sysvals.sysval_count; i++)
      have_size |= sysvals.sysvals[i] == PAN_SYSVAL_LOCAL_GROUP_SIZE;
   CHECK(have_size,
         "chain: PAN_SYSVAL_LOCAL_GROUP_SIZE missing from %u sysval(s); the "
         "run-time workgroup size would not reach the kernel",
         sysvals.sysval_count);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "chain: empty panfrost binary for the kernel");

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

int
main(void)
{
   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(TEST_ARCH);

   CHECK(options != NULL, "panfrost returned no compiler options");

   /* 工作组大小。前三行是一致性测试在开发板上取到的一维、二维、三维的最大值
    * （64 个子组）。 */
   static const uint16_t sizes[][3] = {
      {1024, 1, 1}, {32, 32, 1}, {8, 8, 16}, /* 64 个子组 */
      {1008, 1, 1},                          /* 63 个，整数倍 */
      {16, 1, 1},   {4, 4, 1},               /* 正好 1 个 */
      {17, 1, 1},                            /* 多 1 个线程，2 个 */
      {1, 1, 1},    {15, 1, 1},              /* 不满 1 个，仍是 1 个 */
      {3, 5, 7},                             /* 105 个线程，7 个 */
      {1023, 1, 1},                          /* 64 个，最后一个不满 */
   };
   /* 子组宽：16 是开发板的设备；8、4 是较早的架构（pan_subgroup_size） */
   static const unsigned subgroup_sizes[] = {16, 8, 4};

   for (unsigned w = 0; w < ARRAY_SIZE(subgroup_sizes); w++) {
      for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
         run_lower_case(options, true, subgroup_sizes[w], sizes[i]);
         run_lower_case(options, false, subgroup_sizes[w], sizes[i]);
      }
   }

   if (!failures)
      run_chain_case(options);

   if (failures) {
      fprintf(stderr, "pan_nir_lower_num_subgroups_test: %d check(s) failed\n",
              failures);
      return 1;
   }

   return 0;
}
