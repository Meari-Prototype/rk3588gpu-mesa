/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 外壳着色器邻接控制点、屏障与补丁常量地址核对的离线编译单测用例。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly_test.h"

#include "poly_shaders/tess_patch_consts_spv.h"
#include "poly_shaders/tess_tesc_barrier_spv.h"
#include "poly_shaders/tess_tesc_neighbors_spv.h"
#include "poly_shaders/tess_tesc_patch_consts_spv.h"

/* 外壳着色器读写相邻调用的控制点。tess_tesc_neighbors.tesc 写 gl_out[gl_InvocationID]，
 * 读 gl_out[(id+1)%3]（相邻调用的输出）与 gl_in[(id+2)%3]（相邻调用的输入）。三种
 * 访问都降到控制点缓冲与顶点输出缓冲上的全局访问；这里把参数缓冲字段、调用号与
 * 工作组号代成常数，逐调用核对落到的行：写在自己那一行，读在相邻那一行。
 */
void
test_tess_control_neighbors(void)
{
   const uint64_t mask = TCS_PER_VERTEX_OUT;

   for (unsigned inv = 0; inv < 3; inv++) {
      nir_shader *nir = tess_prepare(tess_tesc_neighbors_spv,
                                     TESS_TESC_NEIGHBORS_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      if (nir == NULL)
         return;

      /* 读其它调用的输出要被记下来：驱动与链接要按它决定外壳的编法 */
      CHECK(nir->info.tess.tcs_cross_invocation_outputs_read != 0,
            "tesc neighbors: reading another invocation's output is not "
            "recorded in the shader info");

      struct panvk_tess_info info;
      struct panvk_tess_layout layout;
      panvk_tess_info_fill(&info, &layout, nir);
      CHECK(layout.output_patch_size == 3 && layout.nr_patch_outputs == 0,
            "tesc neighbors: patch size %u, patch outputs %u",
            layout.output_patch_size, layout.nr_patch_outputs);

      tess_lower_io(nir);
      nir_opt_constant_folding(nir);

      /* 六个级别互不相同：按值逐字核对时，写到别的字或交换分量都看得出来 */
      const struct tess_pc pc = {
         .outer = {1.0f, 2.0f, 3.0f, 4.0f},
         .inner = {5.0f, 6.0f},
      };
      substitute_tess_pc(nir, &pc);
      nir_opt_constant_folding(nir);

      (void)poly_nir_lower_tcs(nir);
      panvk_nir_lower_poly_intrinsics(nir);

      /* 调用之间的屏障留着，范围是工作组：读相邻调用的输出要等它写完 */
      CHECK(count_workgroup_barriers(nir) == 1 &&
               count_intrinsic(nir, nir_intrinsic_barrier) == 1,
            "tesc neighbors: %u barrier(s) after the TCS lowering, %u of them "
            "workgroup-scoped, want 1 and 1",
            count_intrinsic(nir, nir_intrinsic_barrier),
            count_workgroup_barriers(nir));

      nir_inline_sysval(nir, nir_intrinsic_load_tess_param_buffer_poly,
                        TESS_PARAM_TEST_ADDR);
      nir_inline_sysval(nir, nir_intrinsic_load_vertex_param_buffer_poly,
                        VERTEX_PARAM_TEST_ADDR);

      /* 参数缓冲的地址折进读字段的地址里，下面才认得出是哪个字段 */
      fold_constants_to_fixpoint(nir);

      /* poly_tess_params：外壳输出缓冲的地址、每实例补丁数与两个补丁大小。逐顶点
       * 输出的位图由着色器信息给成立即数，不从参数缓冲读。
       */
      CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
            "tesc neighbors: no read of poly_tess_params::tcs_buffer");
      SUBSTITUTE_TESS_FIELD(patches_per_instance, 1, 32);
      SUBSTITUTE_TESS_FIELD(nr_patches, 1, 32);
      SUBSTITUTE_TESS_FIELD(input_patch_size, 3, 32);
      SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32);

      /* poly_vertex_params：硬件顶点着色器写的顶点输出缓冲与输出位图 */
      CHECK(SUBSTITUTE_VP_FIELD(output_buffer, VERTEX_OUT_TEST_ADDR, 64) > 0,
            "tesc neighbors: no read of poly_vertex_params::output_buffer");
      CHECK(SUBSTITUTE_VP_FIELD(outputs, mask, 64) > 0,
            "tesc neighbors: no read of poly_vertex_params::outputs");

      /* 调用号是工作组内的线程号，补丁号是（每实例补丁数为 1 时的）工作组号 */
      CHECK(substitute_sysval_imm(nir, nir_intrinsic_load_local_invocation_id,
                                  inv, 0, 0) > 0,
            "tesc neighbors: no read of the local invocation id");
      substitute_sysval_imm(nir, nir_intrinsic_load_workgroup_id, 0, 0, 0);

      substitute_undef_with_zero(nir);
      fold_constants_to_fixpoint(nir);

      char where[64];
      snprintf(where, sizeof(where), "tesc neighbors inv %u", inv);

      /* 断言三件事的第一条：降完之后不留 *_poly 内部指令 */
      check_leftover_intrinsics(nir, false, where);

      struct global_addrs addrs;
      collect_global_addrs(nir, &addrs);

      const unsigned next = (inv + 1) % 3;
      const unsigned prev = (inv + 2) % 3;

      /* 写落在自己那一行 */
      CHECK(addrs_has_store(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_POS, 0, 3, mask)),
            "%s: no write of gl_out[%u].gl_Position", where, inv);
      CHECK(addrs_has_store(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_VAR0, 0, 3, mask)),
            "%s: no write of tc_col[%u]", where, inv);

      /* 读相邻调用的输出：落在下一个调用的那一行 */
      CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                      0, next, VARYING_SLOT_POS, 0, 3, mask)),
            "%s: gl_out[%u].gl_Position is not read from row %u", where, next,
            next);
      CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                      0, next, VARYING_SLOT_VAR0, 0, 3, mask)),
            "%s: tc_col[%u] is not read from row %u", where, next, next);

      /* 自己那一行没有被读：读的确实是相邻调用的输出 */
      CHECK(!addrs_has_load(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_POS, 0, 3, mask)),
            "%s: gl_out[%u].gl_Position is read back from its own row", where,
            inv);
      CHECK(!addrs_has_load(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_VAR0, 0, 3, mask)),
            "%s: tc_col[%u] is read back from its own row", where, inv);

      /* 读相邻调用的输入：落在上一个调用的那一行（顶点输出缓冲每个输出 16 字节） */
      CHECK(addrs_has_load(&addrs, VERTEX_OUT_TEST_ADDR +
                                       poly_tcs_in_offs_el(inv, VARYING_SLOT_POS,
                                                           mask) *
                                          16),
            "%s: gl_in[%u].gl_Position is not read", where, inv);
      CHECK(addrs_has_load(&addrs, VERTEX_OUT_TEST_ADDR +
                                       poly_tcs_in_offs_el(prev, VARYING_SLOT_POS,
                                                           mask) *
                                          16),
            "%s: gl_in[%u].gl_Position is not read from row %u", where, prev,
            prev);
      CHECK(addrs_has_load(&addrs, VERTEX_OUT_TEST_ADDR +
                                       poly_tcs_in_offs_el(prev, VARYING_SLOT_VAR0,
                                                           mask) *
                                          16),
            "%s: v_col[%u] is not read from row %u", where, prev, prev);

      /* 细分级别写在每补丁那一段的开头，与调用号无关；六份级别互不相同，逐字
       * 核对取值。
       */
      for (unsigned i = 0; i < 4; i++) {
         CHECK(global_store_channel_is(nir, TCS_OUT_TEST_ADDR + 4 * i, 0,
                                       pc.outer[i]),
               "%s: gl_TessLevelOuter[%u] is not %g at word %u", where, i,
               pc.outer[i], i);
      }
      CHECK(global_store_channel_is(nir, TCS_OUT_TEST_ADDR + 16, 0, pc.inner[0]),
            "%s: gl_TessLevelInner[0] is not %g at word 4", where, pc.inner[0]);
      CHECK(global_store_channel_is(nir, TCS_OUT_TEST_ADDR + 20, 0, pc.inner[1]),
            "%s: gl_TessLevelInner[1] is not %g at word 5", where, pc.inner[1]);

      ralloc_free(nir);
   }
}

/* 外壳着色器的 barrier()。输入是一致性测试
 * dEQP-VK.tessellation.shader_input_output.barrier() 的外壳着色器（输出补丁 32 个
 * 控制点、六条屏障；开发板实测：这条用例单独运行通过，在同一进程里排在一千多条
 * 细分用例之后运行时出过一次 Image comparison failed: difference = 7227.23）。
 * 六条屏障把各调用对补丁输出与逐顶点输出的读写分成七段，少一条，后一段的读就可能
 * 先于其它调用在前一段的写。Mali 的子组最多 16 个线程，32 个调用不在一个子组里，
 * 因此按驱动的次序降成计算程序后六条都要留着、范围是工作组，编出的程序里要有六条
 * BARRIER 指令。
 */
void
test_tess_control_barrier(void)
{
   const char *where = "tesc barrier";
   nir_shader *nir = tess_prepare(tess_tesc_barrier_spv,
                                  TESS_TESC_BARRIER_SPV_WORDS,
                                  MESA_SHADER_TESS_CTRL);
   if (nir == NULL)
      return;

   CHECK(nir->info.tess.tcs_vertices_out == 32,
         "%s: output patch size %u, want 32", where,
         (unsigned)nir->info.tess.tcs_vertices_out);
   CHECK(nir->info.tess.tcs_vertices_out > pan_subgroup_size(GPU_ARCH),
         "%s: the patch (%u invocations) fits in one subgroup (%u threads)",
         where, (unsigned)nir->info.tess.tcs_vertices_out,
         pan_subgroup_size(GPU_ARCH));
   CHECK(count_intrinsic(nir, nir_intrinsic_barrier) == 6,
         "%s: %u barrier(s) in the input, want 6", where,
         count_intrinsic(nir, nir_intrinsic_barrier));

   /* 驱动的次序：I/O 降低、poly 的外壳降低、挡多出来的工作组、改计算程序、降
    * 内部指令 */
   tess_lower_io(nir);
   nir_opt_constant_folding(nir);
   (void)poly_nir_lower_tcs(nir);
   poly_nir_guard_tcs_patches(nir);

   CHECK(count_intrinsic(nir, nir_intrinsic_barrier) == 6 &&
            count_workgroup_barriers(nir) == 6,
         "%s: %u barrier(s) after the TCS lowering, %u of them "
         "workgroup-scoped, want 6 and 6",
         where, count_intrinsic(nir, nir_intrinsic_barrier),
         count_workgroup_barriers(nir));

   panvk_nir_lower_poly_to_compute(nir, 32);
   panvk_nir_lower_poly_intrinsics(nir);
   substitute_sysvals_for_test(nir);
   check_leftover_intrinsics(nir, false, where);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_postprocess_nir(nir, BOARD_GPU_ID);
   substitute_sysvals_for_test(nir);
   pan_shader_compile(nir, &inputs, &binary, &info);

   CHECK(count_v10_barrier_instrs(&binary) == 6,
         "%s: %u BARRIER instruction(s) in the v10 binary, want 6", where,
         count_v10_barrier_instrs(&binary));
   /* 有屏障的计算程序不许硬件合并工作组；驱动派发外壳着色器时固定不合并，
    * 这里核对编译器给出的信息与之一致 */
   CHECK(info.contains_barrier && !info.cs.allow_merging_workgroups,
         "%s: contains_barrier %d, allow_merging_workgroups %d, want 1 and 0",
         where, info.contains_barrier, info.cs.allow_merging_workgroups);

   if (getenv("PANVK_TEST_DUMP_ASM") != NULL) {
      printf("=== asm %s ===\n", where);
      pan_disassemble(stdout, binary.data,
                      util_dynarray_num_elements(&binary, uint8_t),
                      BOARD_GPU_ID, false);
      printf("=== end asm %s ===\n", where);
      fflush(stdout);
   }

   util_dynarray_fini(&binary);
   ralloc_free(nir);
}

/* 外壳着色器的补丁常量。tess_tesc_patch_consts.tesc 把 gl_PatchVerticesIn（管线状态
 * 的补丁控制点数）与 gl_PrimitiveID（补丁号）写成补丁常量。补丁控制点数按真实用例
 * 的四个取值各代一遍：这个值是动态状态，poly 降成读 poly_tess_params 的字段。
 * 补丁号取工作组号；补丁在命令流里的位置是"每实例补丁数 × 实例号 + 工作组号"。
 */
void
test_tess_control_patch_constants(void)
{
   static const unsigned sizes[] = {1, 3, 4, 32};
   /* tess_tesc_patch_consts.tesc 写死的六个级别：外层 1、2、3、4，内层 5、6 */
   static const float outer[] = {1.0f, 2.0f, 3.0f, 4.0f};
   static const float inner[] = {5.0f, 6.0f};
   const uint64_t mask = TCS_PER_VERTEX_OUT;

   for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
      nir_shader *nir = tess_prepare(tess_tesc_patch_consts_spv,
                                     TESS_TESC_PATCH_CONSTS_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      if (nir == NULL)
         return;

      struct panvk_tess_info info;
      struct panvk_tess_layout layout;
      panvk_tess_info_fill(&info, &layout, nir);
      /* 补丁常量的 location 1：位图两位，逐顶点输出三个 */
      CHECK(layout.output_patch_size == 3 && layout.nr_patch_outputs == 2 &&
               layout.per_vertex_outputs == mask,
            "tesc patch consts: patch size %u, patch outputs %u, per-vertex "
            "outputs 0x%" PRIx64,
            layout.output_patch_size, layout.nr_patch_outputs,
            layout.per_vertex_outputs);

      tess_lower_io(nir);
      (void)poly_nir_lower_tcs(nir);
      panvk_nir_lower_poly_intrinsics(nir);

      nir_inline_sysval(nir, nir_intrinsic_load_tess_param_buffer_poly,
                        TESS_PARAM_TEST_ADDR);
      nir_inline_sysval(nir, nir_intrinsic_load_vertex_param_buffer_poly,
                        VERTEX_PARAM_TEST_ADDR);

      /* 参数缓冲的地址折进读字段的地址里，下面才认得出是哪个字段 */
      nir_opt_constant_folding(nir);

      CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
            "tesc patch consts: no read of poly_tess_params::tcs_buffer");
      CHECK(SUBSTITUTE_TESS_FIELD(input_patch_size, sizes[i], 32) > 0,
            "tesc patch consts %u: no read of "
            "poly_tess_params::input_patch_size",
            sizes[i]);
      SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32);
      SUBSTITUTE_TESS_FIELD(tcs_per_vertex_outputs, mask, 64);

      /* 每实例 4 个补丁，这个补丁是实例 1 的 2 号：补丁号 2，位置 1 × 4 + 2 = 6 */
      SUBSTITUTE_TESS_FIELD(patches_per_instance, 4, 32);
      /* 两个实例：补丁总数 4 × 2，没有折网格 */
      SUBSTITUTE_TESS_FIELD(nr_patches, 8, 32);
      substitute_sysval_imm(nir, nir_intrinsic_load_workgroup_id, 2, 1, 0);
      substitute_sysval_imm(nir, nir_intrinsic_load_local_invocation_id, 0, 0,
                            0);

      substitute_undef_with_zero(nir);
      fold_constants_to_fixpoint(nir);

      char where[64];
      snprintf(where, sizeof(where), "tesc patch consts %u", sizes[i]);

      /* 断言三件事的第一条：降完之后不留 *_poly 内部指令 */
      check_leftover_intrinsics(nir, false, where);

      struct global_addrs addrs;
      collect_global_addrs(nir, &addrs);

      const unsigned patch = 1 * 4 + 2;
      const uint64_t patch_out = tcs_out_test_addr(
         patch, 0, VARYING_SLOT_PATCH0 + 1, 2, 3, mask);

      /* 补丁常量：x 是补丁控制点数（动态状态），y 是补丁号（工作组号） */
      CHECK(global_store_channel_is(nir, patch_out, 0, (float)sizes[i]),
            "%s: gl_PatchVerticesIn is not written to the patch constants",
            where);
      CHECK(global_store_channel_is(nir, patch_out, 1, 2.0f),
            "%s: gl_PrimitiveID is not the workgroup id", where);

      /* 级别写在每补丁那一段的开头：外层 4 个字，紧接内层 2 个字。六个值互不
       * 相同，逐字核对，写到别的字或交换分量都看得出来。
       */
      const uint64_t outer_base = tcs_out_test_addr(
         patch, 0, VARYING_SLOT_TESS_LEVEL_OUTER, 2, 3, mask);
      const uint64_t inner_base = tcs_out_test_addr(
         patch, 0, VARYING_SLOT_TESS_LEVEL_INNER, 2, 3, mask);

      for (unsigned j = 0; j < 4; j++) {
         CHECK(global_store_channel_is(nir, outer_base + 4 * j, 0, outer[j]),
               "%s: gl_TessLevelOuter[%u] is not %g", where, j, outer[j]);
      }
      for (unsigned j = 0; j < 2; j++) {
         CHECK(global_store_channel_is(nir, inner_base + 4 * j, 0, inner[j]),
               "%s: gl_TessLevelInner[%u] is not %g", where, j, inner[j]);
      }

      ralloc_free(nir);
   }
}

/* 域着色器读补丁常量。tess_patch_consts.tese 读 gl_TessLevelOuter/Inner、补丁常量
 * 块、gl_PrimitiveID 与 gl_PatchVerticesIn。四条都从控制点缓冲或参数缓冲取：级别与
 * 补丁常量块在每补丁那一段里，补丁号由域点的顶点号算，控制点数读参数缓冲的字段。
 * 顶点号按细分器写的原始号代：高 13 位是补丁号、低 13 位是补丁内的顶点号
 * （POLY_TES_PATCH_ID_STRIDE）。
 */
void
test_tess_eval_patch_constants(void)
{
   const uint64_t mask = TCS_PER_VERTEX_OUT;

   nir_shader *nir = tess_prepare(tess_patch_consts_spv,
                                  TESS_PATCH_CONSTS_SPV_WORDS,
                                  MESA_SHADER_TESS_EVAL);
   if (nir == NULL)
      return;

   CHECK(nir->info.tess._primitive_mode == TESS_PRIMITIVE_TRIANGLES &&
            nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_EVEN &&
            nir->info.tess.ccw && !nir->info.tess.point_mode,
         "tes patch consts: domain %u, spacing %u, winding %d, point mode %d",
         nir->info.tess._primitive_mode, nir->info.tess.spacing,
         nir->info.tess.ccw, nir->info.tess.point_mode);

   tess_lower_io(nir);
   (void)poly_nir_lower_tes(nir, true);
   pan_nir_move_point_size_after_outputs(nir);
   panvk_nir_lower_poly_intrinsics(nir);

   nir_inline_sysval(nir, nir_intrinsic_load_tess_param_buffer_poly,
                     TESS_PARAM_TEST_ADDR);

   /* 参数缓冲的地址折进读字段的地址里，下面才认得出是哪个字段 */
   nir_opt_constant_folding(nir);

   /* 外壳着色器建的这一份：3 个控制点、2 个补丁常量槽、自己的逐顶点输出位图 */
   CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
         "tes patch consts: no read of poly_tess_params::tcs_buffer");
   CHECK(SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32) > 0,
         "tes patch consts: no read of poly_tess_params::output_patch_size");
   CHECK(SUBSTITUTE_TESS_FIELD(tcs_patch_constants, 2, 32) > 0,
         "tes patch consts: no read of poly_tess_params::tcs_patch_constants");
   CHECK(SUBSTITUTE_TESS_FIELD(tcs_per_vertex_outputs, mask, 64) > 0,
         "tes patch consts: no read of "
         "poly_tess_params::tcs_per_vertex_outputs");
   SUBSTITUTE_TESS_FIELD(patches_per_instance, 4, 32);

   /* 原始顶点号 8192 × 2 + 5：补丁号 2，补丁内的顶点号 5 */
   CHECK(substitute_sysval_imm(nir, nir_intrinsic_load_vertex_id,
                               POLY_TES_PATCH_ID_STRIDE * 2 + 5, 0, 0) > 0,
         "tes patch consts: no read of the vertex id");

   substitute_undef_with_zero(nir);
   fold_constants_to_fixpoint(nir);

   struct global_addrs addrs;
   collect_global_addrs(nir, &addrs);

   const unsigned patch = 2;

   /* 级别与补丁常量块都在补丁 2 的那一段里：外层级别在第 0 个字，内层在第 4 个
    * 字，补丁常量 location 1 在第 10 个字 */
   const uint64_t outer_base = tcs_out_test_addr(
      patch, 0, VARYING_SLOT_TESS_LEVEL_OUTER, 2, 3, mask);
   CHECK(addrs_has_load(&addrs, outer_base + 4) &&
            addrs_has_load(&addrs, outer_base + 12),
         "tes patch consts: gl_TessLevelOuter[1] and [3] are not read from the "
         "patch");
   CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                    patch, 0, VARYING_SLOT_TESS_LEVEL_INNER, 2, 3,
                                    mask)),
         "tes patch consts: gl_TessLevelInner is not read from the patch");
   CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                    patch, 0, VARYING_SLOT_PATCH0 + 1, 2, 3, mask)),
         "tes patch consts: the patch constant input is not read from the "
         "patch");

   /* 控制点数与控制点号折叠成常数落到输出：3 是参数缓冲里的补丁大小，2 是补丁号 */
   CHECK(has_constant_output_component(nir, 3.0f),
         "tes patch consts: gl_PatchVerticesIn did not reach an output");
   CHECK(has_constant_output_component(nir, 2.0f),
         "tes patch consts: gl_PrimitiveID did not reach an output");

   ralloc_free(nir);
}

