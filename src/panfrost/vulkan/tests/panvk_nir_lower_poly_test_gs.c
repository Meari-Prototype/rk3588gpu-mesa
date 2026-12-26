/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器、统计查询、空计算着色器与 ro_to_rw 的离线编译单测用例。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly_test.h"

#include "poly_shaders/gs_atomic_index_spv.h"
#include "poly_shaders/gs_dynamic_spv.h"
#include "poly_shaders/gs_invocations_spv.h"
#include "poly_shaders/gs_primid_spv.h"
#include "poly_shaders/gs_multistream_spv.h"
#include "poly_shaders/gs_mutable_ssbo_spv.h"
#include "poly_shaders/gs_static_lines_spv.h"
#include "poly_shaders/gs_static_points_spv.h"
#include "poly_shaders/gs_xfb_dynamic_spv.h"
#include "poly_shaders/gs_xfb_static_spv.h"
#include "poly_shaders/gs_sidefx_spv.h"
#include "poly_shaders/gs_sidefx_vkgeom_spv.h"
#include "poly_shaders/fs_stats_spv.h"
#include "poly_shaders/stats_cs_spv.h"

/* 带副作用的用例该有几条哪一类写。分类见 count_rast_writes。 */
struct write_want {
   unsigned store, atomic_unused, atomic_used;
};

/* 一个几何着色器用例：按驱动的次序预处理，交给 panvk_nir_lower_gs 拆四段，
 * 逐段检查、替身、编译。want_shape 是 poly 应选出的形状，want_mode 是拆段后的
 * 输出图元：驱动按它选 TILER_FLAGS 的 draw_mode 与线宽。
 * 静态拓扑优化把带拆成列表时，线带会分解成 LINES。want_writes 非空表示这个着色器写
 * 内存：这些写全部留在主 GS 里、套在主 GS 的越界线程条件里，rast 里一条都不剩。
 *
 * 主 GS、count、pre-GS 是计算程序，rast 是 IDVS 的硬件 VS。不写内存的静态形状，
 * 主 GS 允许编出空二进制（见 compile_v10）。
 */
static void
test_gs_case(const uint32_t *spv, unsigned words, const char *name,
             enum poly_gs_shape want_shape, enum mesa_prim want_mode,
             bool want_xfb, bool want_multistream,
             const struct write_want *want_writes)
{
   nir_shader *gs = spirv_to_nir_for_test(spv, words, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   /* 与 vk_nir.c 同序：Vulkan 运行库收顶点/几何/细分读的流输出信息 */
   nir_shader_gather_xfb_info(gs);

   /* 与 panvk_preprocess_nir / panfrost_gs_prepare_nir 同序。系统值先降成
    * intrinsic（gl_PrimitiveIDIn → load_primitive_id），poly 认这些；
    * I/O 降低在 panvk_nir_lower_gs 里做（nir_lower_gs_io）。
    */
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered) {
      ralloc_free(gs);
      return;
   }

   CHECK(segs.info.shape == want_shape, "%s: shape %u, want %u", name,
         segs.info.shape, want_shape);
   CHECK(segs.info.mode == want_mode, "%s: output mode %u, want %u", name,
         segs.info.mode, want_mode);
   CHECK(segs.rast != NULL && segs.pre != NULL,
         "%s: poly did not create the rast and pre-GS programs", name);
   CHECK(segs.info.xfb == want_xfb, "%s: xfb %d, want %d", name, segs.info.xfb,
         want_xfb);
   CHECK(segs.info.multistream == want_multistream,
         "%s: multistream %d, want %d", name, segs.info.multistream,
         want_multistream);

   /* 数量不固定时才有 count 段；带流输出且有 count 段时要前缀和 */
   CHECK((segs.count != NULL) == (segs.info.count_words > 0),
         "%s: count segment %p with count_words %u", name, (void *)segs.count,
         segs.info.count_words);
   CHECK(segs.info.prefix_sum == (want_xfb && segs.info.count_words > 0),
         "%s: prefix_sum %d with xfb %d and count_words %u", name,
         segs.info.prefix_sum, want_xfb, segs.info.count_words);

   if (segs.rast == NULL || segs.pre == NULL) {
      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(gs);
      return;
   }

   check_rast_outputs(segs.rast);

   /* 核对"没有副作用（或没有子组运算）的几何着色器生成的 NIR 逐字不变"时打开
    * PANVK_TEST_DUMP_NIR，比较两次导出。三段都导出。 */
   char where[96];

   dump_nir(segs.rast, name);
   snprintf(where, sizeof(where), "%s main", name);
   dump_nir(gs, where);
   snprintf(where, sizeof(where), "%s count", name);
   dump_nir(segs.count, where);

   /* 带流输出时 rast 的每个 store_global 都只在位置段运行；没有流输出时 rast 不写 */
   unsigned stores, unguarded;
   count_global_stores(segs.rast, &stores, &unguarded);
   if (want_xfb) {
      CHECK(stores > 0 && unguarded == 0,
            "%s: %u of %u rast global stores are not wrapped in the "
            "position stage test",
            name, unguarded, stores);
   } else {
      CHECK(stores == 0,
            "%s: rast has %u global stores without transform feedback", name,
            stores);
   }

   /* 几何着色器自己的内存写只在主 GS 里执行：rast 段会按输出顶点重新执行，IDVS 还
    * 可能被 GPU 整次重新执行，写放在那里会重复。主 GS 里每条写都套在越界线程条件
    * 里，结果被用到的原子原样保留。逐条核对，不抽样。
    */
   struct write_stats w;
   if (want_writes != NULL) {
      count_app_writes(gs, if_tests_thread_grid, &w);
      CHECK(w.store == want_writes->store &&
               w.atomic_unused == want_writes->atomic_unused &&
               w.atomic_used == want_writes->atomic_used,
            "%s: the main GS has %u stores, %u unused and %u used atomics, "
            "want %u, %u and %u",
            name, w.store, w.atomic_unused, w.atomic_used, want_writes->store,
            want_writes->atomic_unused, want_writes->atomic_used);
      CHECK(w.store_guarded == w.store &&
               w.atomic_unused_guarded == w.atomic_unused &&
               w.atomic_used_guarded == w.atomic_used,
            "%s: main GS writes outside the thread grid test: %u of %u stores, "
            "%u of %u unused atomics, %u of %u used atomics",
            name, w.store - w.store_guarded, w.store,
            w.atomic_unused - w.atomic_unused_guarded, w.atomic_unused,
            w.atomic_used - w.atomic_used_guarded, w.atomic_used);
   }

   /* rast：应用的写一条都不剩，有没有副作用都一样。流输出写是 poly 自己的，地址
    * 不是常数，不算。 */
   count_app_writes(segs.rast, NULL, &w);
   CHECK(w.store == 0 && w.atomic_unused == 0 && w.atomic_used == 0,
         "%s: rast keeps %u stores, %u unused and %u used atomics of the "
         "application",
         name, w.store, w.atomic_unused, w.atomic_used);
   if (!want_xfb) {
      CHECK(count_external_writes(segs.rast) == 0,
            "%s: rast writes memory without transform feedback", name);
   }

   /* 各段剩下的应当只是参数与统计缓冲的地址，以及两个动态状态 */
   const bool static_shape = segs.info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED;

   /* 带副作用的用例走 SPIR-V 的描述符写（store_deref 这类），离线编译要先运行驱动的
    * 描述符降低，而它要设备。这类用例只核对 NIR 的形态；同样几类写在驱动里降到
    * store_global 之后的样子由 test_gs_sidefx_global 编一遍。
    */
   const bool compilable = want_writes == NULL;

   check_leftover_intrinsics(gs, true, name);
   substitute_sysvals_for_test(gs);
   check_leftover_intrinsics(gs, false, name);
   if (compilable)
      compile_v10(gs, false, static_shape, name);

   if (segs.count != NULL) {
      check_leftover_intrinsics(segs.count, true, "gs count");
      substitute_sysvals_for_test(segs.count);
      check_leftover_intrinsics(segs.count, false, "gs count after sysvals");
      if (compilable)
         compile_v10(segs.count, false, false, "gs count");
   }

   check_leftover_intrinsics(segs.pre, true, "pre-gs");
   substitute_sysvals_for_test(segs.pre);
   check_leftover_intrinsics(segs.pre, false, "pre-gs after sysvals");
   if (compilable)
      compile_v10(segs.pre, false, false, "pre-gs");

   /* rast 是 poly 新建的，编译前再预处理一遍（与驱动同序） */
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);

   check_leftover_intrinsics(segs.rast, true, "gs rast");
   substitute_sysvals_for_test(segs.rast);
   check_leftover_intrinsics(segs.rast, false, "gs rast after sysvals");
   if (compilable)
      compile_v10(segs.rast, false, false, "gs rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 人为插存储与原子，核对位置段判断包住了该包的、没包用到结果的原子。 */
static void
test_rast_write_guard(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   CHECK(panvk_nir_lower_gs(gs, &segs), "guard: panvk_nir_lower_gs failed");

   if (segs.rast != NULL) {
      unsigned stores, unguarded;
      struct write_stats w;

      count_global_stores(segs.rast, &stores, &unguarded);
      CHECK(stores == 0,
            "guard: rast has %u global stores before one is injected", stores);

      inject_global_store(segs.rast);
      inject_global_atomic(segs.rast, false /* result unused */);
      inject_global_atomic(segs.rast, true /* result used */);

      panvk_nir_guard_rast_writes(segs.rast);

      count_global_stores(segs.rast, &stores, &unguarded);
      CHECK(stores == 2 && unguarded == 0,
            "guard: %u of %u global stores are not wrapped in the stage test",
            unguarded, stores);

      /* 注入的两条原子都写同一个地址，用到结果的那条同时传入了另一条写，两条都在
       * 同一次注入里。这里只核对位置段判断覆盖了哪几条。 */
      count_rast_writes(segs.rast, if_tests_position_stage, &w);
      CHECK(w.atomic_unused == 1 && w.atomic_unused_guarded == 1,
            "guard: %u of %u unused atomics are not wrapped in the stage test",
            w.atomic_unused - w.atomic_unused_guarded, w.atomic_unused);
      CHECK(w.atomic_used == 1 && w.atomic_used_guarded == 0,
            "guard: the atomic whose result is used is wrapped in the stage "
            "test (%u of %u)",
            w.atomic_used_guarded, w.atomic_used);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 驱动把描述符写降成 store_global / global_atomic 之后才交给 poly（panvk_lower_nir
 * 的 nir_lower_explicit_io）。这里直接往 SPIR-V 的几何着色器里插这几类写，走同一套
 * 降低与编译：核对写都在主 GS 里、rast 里没有，并确认各段编得出码。
 */
static void
test_gs_sidefx_global(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   inject_global_store(gs);
   inject_global_atomic(gs, false /* result unused */);
   inject_global_atomic(gs, true /* result used */);

   struct panvk_gs_nir segs;
   CHECK(panvk_nir_lower_gs(gs, &segs),
         "sidefx global: panvk_nir_lower_gs failed");

   if (segs.rast == NULL) {
      CHECK(false, "sidefx global: poly did not create the rast program");
      return;
   }

   struct write_stats w;

   /* 主 GS：插的存储一条、结果没用到的原子一条、结果被用到的原子一条连同它传入的
    * 存储一条，都在越界线程条件里。 */
   count_app_writes(gs, if_tests_thread_grid, &w);
   CHECK(w.store == 2 && w.store_guarded == 2 && w.atomic_unused == 1 &&
            w.atomic_unused_guarded == 1 && w.atomic_used == 1 &&
            w.atomic_used_guarded == 1,
         "sidefx global: main GS writes %u/%u stores, %u/%u unused and %u/%u "
         "used atomics inside the thread grid test, want 2/2, 1/1 and 1/1",
         w.store_guarded, w.store, w.atomic_unused_guarded, w.atomic_unused,
         w.atomic_used_guarded, w.atomic_used);

   /* rast：没有流输出，一条写都不剩。 */
   CHECK(count_external_writes(segs.rast) == 0,
         "sidefx global: rast keeps %u memory writes",
         count_external_writes(segs.rast));

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "sidefx global main");

   substitute_sysvals_for_test(segs.pre);
   compile_v10(segs.pre, false, false, "sidefx global pre");

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "sidefx global rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 一段程序里有没有地址为常数 addr 的写（store_global 取源 1，global_atomic 取源 0）。
 * 用来认出 inject_global_* 插的那几条。 */
static unsigned
count_writes_at(nir_shader *s, nir_intrinsic_op op, uint64_t addr)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != op)
               continue;

            nir_src *a =
               &intr->src[op == nir_intrinsic_store_global ? 1 : 0];
            if (nir_src_is_const(*a) && nir_src_as_uint(*a) == addr)
               n++;
         }
      }
   }

   return n;
}

/* 几何着色器的写每次调用只执行一遍，与 IDVS 被 GPU 重新执行几遍无关：写全部留在
 * 主 GS（计算作业，每次调用恰好一遍），rast 里一条都不剩。四种形状各一份：
 *
 * - 动态形状：主 GS 本来就派发，写与输出索引缓冲的写在同一段。
 * - 三种静态形状：主 GS 原来被 poly 折成空程序、驱动不派发。写留下以后主 GS 不再为空，
 *   驱动按二进制非空派发（csf/panvk_vX_cmd_gs.c 的 cmd_gs_launch_compute），所以这里
 *   要求编出的二进制非空。
 *
 * 间接绘制与直接绘制用同一份程序，区别只在网格由谁填：主 GS 的越界线程条件读几何参数
 * 缓冲里的网格（if_tests_thread_grid），间接绘制时由 setup 内核在 GPU 上填，写照样
 * 每次调用一遍。
 *
 * 每个用例插一条存储（地址 0x1000）与一条结果被用到的原子（地址 0x2000，结果写到
 * 0x3000）。几何着色器实例化（invocations）由 poly 改成循环，循环展开后每份调用各有
 * 一组写，三条的条数按份数成倍、彼此相等。
 */
static void
test_gs_writes_in_main_only(void)
{
   static const struct {
      const uint32_t *spv;
      unsigned words;
      const char *name;
      enum poly_gs_shape want_shape;
   } cases[] = {
      {gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS, "writes in main dynamic",
       POLY_GS_SHAPE_DYNAMIC_INDEXED},
      {gs_static_lines_spv, GS_STATIC_LINES_SPV_WORDS,
       "writes in main static lines", POLY_GS_SHAPE_STATIC_PER_INSTANCE},
      {gs_invocations_spv, GS_INVOCATIONS_SPV_WORDS,
       "writes in main invocations", POLY_GS_SHAPE_STATIC_PER_PRIM},
      {gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS,
       "writes in main multistream", POLY_GS_SHAPE_STATIC_INDEXED},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const char *name = cases[c].name;
      nir_shader *gs = spirv_to_nir_for_test(cases[c].spv, cases[c].words,
                                             MESA_SHADER_GEOMETRY);
      if (gs == NULL)
         continue;

      nir_lower_system_values(gs);
      pan_preprocess_nir(gs, BOARD_GPU_ID);
      pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
      inject_global_store(gs);
      inject_global_atomic(gs, true /* result used */);

      struct panvk_gs_nir segs;
      bool lowered = panvk_nir_lower_gs(gs, &segs);
      CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed",
            name);
      if (!lowered || segs.rast == NULL) {
         ralloc_free(gs);
         continue;
      }

      CHECK(segs.info.shape == cases[c].want_shape, "%s: shape %u, want %u",
            name, segs.info.shape, cases[c].want_shape);

      /* 主 GS：三条写都在，且都在越界线程条件里。 */
      const unsigned st1 =
         count_writes_at(gs, nir_intrinsic_store_global, 0x1000);
      const unsigned at2 =
         count_writes_at(gs, nir_intrinsic_global_atomic, 0x2000);
      const unsigned st3 =
         count_writes_at(gs, nir_intrinsic_store_global, 0x3000);
      CHECK(at2 > 0 && st1 == at2 && st3 == at2,
            "%s: the main GS has %u, %u and %u of the injected store, atomic "
            "and result store, want the same non-zero count",
            name, st1, at2, st3);

      struct write_stats w;
      count_app_writes(gs, if_tests_thread_grid, &w);
      CHECK(w.store == 2 * at2 && w.store_guarded == w.store &&
               w.atomic_used == at2 && w.atomic_used_guarded == at2,
            "%s: main GS writes outside the thread grid test: %u of %u "
            "stores, %u of %u used atomics",
            name, w.store - w.store_guarded, w.store,
            w.atomic_used - w.atomic_used_guarded, w.atomic_used);

      /* rast：一条写都不剩（这几份着色器都不带流输出）。 */
      const unsigned rast_writes = count_external_writes(segs.rast);
      CHECK(rast_writes == 0, "%s: rast keeps %u memory writes", name,
            rast_writes);

      /* 各段按 v10 编一遍；主 GS 不许为空，静态形状也一样。 */
      substitute_sysvals_for_test(gs);
      compile_v10(gs, false, false, name);

      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(segs.rast);
      compile_v10(segs.rast, false, false, name);

      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(gs);
   }
}

/* 下面三个函数是驱动描述符降低的镜像（panvk_lower_nir）：v10 上存储缓冲与 uniform
 * 缓冲的地址格式是 vec2_index_32bit_offset，访问降成 load_ubo、load_ssbo、store_ssbo、
 * ssbo_atomic 与 ssbo_atomic_swap，不是 store_global。驱动的描述符降低要设备对象，这里把资源句柄
 * 换成常数：指令的形态与驱动相同，运行时的句柄取值不影响拆段。 */
static nir_shader *
spirv_to_nir_v10_buffers_for_test(const uint32_t *words, unsigned word_count,
                                  mesa_shader_stage stage)
{
   const struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
      .ubo_addr_format = nir_address_format_vec2_index_32bit_offset,
      .ssbo_addr_format = nir_address_format_vec2_index_32bit_offset,
      .phys_ssbo_addr_format = nir_address_format_64bit_global,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, NULL, 0, stage, "main",
                                  &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "spirv_to_nir returned NULL for %s",
         mesa_shader_stage_name(stage));
   if (nir == NULL)
      return NULL;

   vk_nir_cleanup_for_test(nir);
   return nir;
}

static bool
lower_buffer_descriptor_for_test(nir_builder *b, nir_intrinsic_instr *intr,
                                 UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_vulkan_resource_index: {
      /* 驱动的 build_res_index：（资源句柄，数组下标，数组上限）。资源句柄的高 8 位
       * 是资源表号，集合 n 在第 n + 1 张表，第 0 张是驱动集。 */
      const uint32_t handle = ((nir_intrinsic_desc_set(intr) + 1) << 24) |
                              nir_intrinsic_binding(intr);

      nir_def_replace(&intr->def,
                      nir_vec3(b, nir_imm_int(b, handle), intr->src[0].ssa,
                               nir_imm_int(b, 0)));
      return true;
   }

   case nir_intrinsic_load_vulkan_descriptor: {
      /* 驱动的 build_buffer_addr_for_res_index：（资源句柄，数组下标，偏移 0）。 */
      nir_def *res = intr->src[0].ssa;

      nir_def_replace(&intr->def,
                      nir_vec3(b, nir_channel(b, res, 0), nir_channel(b, res, 1),
                               nir_imm_int(b, 0)));
      return true;
   }

   default:
      return false;
   }
}

/* 驱动的 valhall_pack_buf_idx：后端要的缓冲下标是一个标量。 */
static bool
pack_buffer_index_for_test(nir_builder *b, nir_intrinsic_instr *intr,
                           UNUSED void *data)
{
   unsigned index_src;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
      index_src = 0;
      break;

   case nir_intrinsic_store_ssbo:
      index_src = 1;
      break;

   default:
      return false;
   }

   nir_def *index = intr->src[index_src].ssa;
   if (index->num_components == 1)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_src_rewrite(&intr->src[index_src],
                   nir_iadd(b, nir_channel(b, index, 0),
                            nir_channel(b, index, 1)));
   return true;
}

static void
lower_buffer_access_for_test(nir_shader *s)
{
   nir_shader_intrinsics_pass(s, lower_buffer_descriptor_for_test,
                              nir_metadata_control_flow, NULL);
   nir_lower_explicit_io(s, nir_var_mem_ssbo | nir_var_mem_ubo,
                         nir_address_format_vec2_index_32bit_offset);
   nir_shader_intrinsics_pass(s, pack_buffer_index_for_test,
                              nir_metadata_control_flow, NULL);
}

/* 一段程序里写应用存储缓冲的指令条数：存储缓冲写、原子比较交换、其余原子。 */
struct ssbo_write_counts {
   unsigned stores, swaps, atomics;
};

static struct ssbo_write_counts
count_ssbo_writes(nir_shader *s)
{
   struct ssbo_write_counts n = {0, 0, 0};

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_store_ssbo:
               n.stores++;
               break;

            case nir_intrinsic_ssbo_atomic_swap:
               n.swaps++;
               break;

            case nir_intrinsic_ssbo_atomic:
               n.atomics++;
               break;

            default:
               break;
            }
         }
      }
   }

   return n;
}

/* 几何着色器的内存写只能执行一遍，执行的是主 GS；rast 段与 count 段是另几遍执行，
 * 里面不能留应用的写。
 *
 * 输入是 CTS dEQP-VK.binding_model.mutable_descriptor.single.storage_buffer.*.geom 的
 * 几何着色器（开发板实测：30 条都是 "expected 2 and found 1"）。它先用原子比较交换把
 * 输出缓冲从 0 换成 1，换成功的那一次调用读存储缓冲、把读到的值写回、核对通过再给
 * 输出缓冲加 1。两段里都留着这几条写时，先执行的一段把输出缓冲换成 1，后执行的
 * 一段每次调用都换不成功，加 1 没有执行，输出缓冲停在 1。三条写只留在主 GS 里时，
 * 比较交换、写回与加 1 在同一遍里执行，输出缓冲为 2。
 */
static void
test_gs_mutable_ssbo(void)
{
   const char *name = "gs mutable ssbo";
   nir_shader *gs = spirv_to_nir_v10_buffers_for_test(
      gs_mutable_ssbo_spv, GS_MUTABLE_SSBO_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   lower_buffer_access_for_test(gs);

   /* 拆段之前：存储缓冲写、比较交换、加 1 各一条。这一条核对的是用例的前提：访问
    * 确实降成了 v10 驱动里的 store_ssbo、ssbo_atomic_swap 与 ssbo_atomic 形态。 */
   struct ssbo_write_counts n = count_ssbo_writes(gs);
   CHECK(n.stores == 1 && n.swaps == 1 && n.atomics == 1,
         "%s: %u store_ssbo, %u ssbo_atomic_swap and %u ssbo_atomic before the "
         "split, want 1 of each",
         name, n.stores, n.swaps, n.atomics);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL || segs.pre == NULL) {
      CHECK(!lowered, "%s: poly did not create the rast and pre-GS programs",
            name);
      ralloc_free(gs);
      return;
   }

   dump_nir(gs, "gs mutable ssbo main");
   dump_nir(segs.rast, "gs mutable ssbo rast");

   /* 主 GS：三条写都在，且都在越界线程条件里。 */
   n = count_ssbo_writes(gs);
   CHECK(n.stores == 1 && n.swaps == 1 && n.atomics == 1,
         "%s: the main GS has %u store_ssbo, %u ssbo_atomic_swap and %u "
         "ssbo_atomic, want 1 of each",
         name, n.stores, n.swaps, n.atomics);

   struct write_stats w;

   count_app_writes(gs, if_tests_thread_grid, &w);
   CHECK(w.store == 1 && w.store_guarded == 1 && w.atomic_unused == 1 &&
            w.atomic_unused_guarded == 1 && w.atomic_used == 1 &&
            w.atomic_used_guarded == 1,
         "%s: main GS writes outside the thread grid test: %u of %u stores, "
         "%u of %u unused atomics, %u of %u used atomics",
         name, w.store - w.store_guarded, w.store,
         w.atomic_unused - w.atomic_unused_guarded, w.atomic_unused,
         w.atomic_used - w.atomic_used_guarded, w.atomic_used);

   /* rast 段：应用的写一条都不剩。 */
   n = count_ssbo_writes(segs.rast);
   CHECK(n.stores == 0 && n.swaps == 0 && n.atomics == 0,
         "%s: the rast program keeps %u store_ssbo, %u ssbo_atomic_swap and "
         "%u ssbo_atomic; IDVS may run them again",
         name, n.stores, n.swaps, n.atomics);
   CHECK(count_external_writes(segs.rast) == 0,
         "%s: rast keeps %u memory writes", name,
         count_external_writes(segs.rast));

   /* 形状仍是动态：发出顶点在比较交换的分支之后，poly 判形状时分支汇合处还留着
    * 两边取值相同的 phi（主 GS 的 NIR 里可以看到），数不出常数个索引。主 GS 既写
    * 输出索引缓冲、又执行应用的写。 */
   CHECK(segs.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED,
         "%s: shape %u, want the dynamic shape", name, segs.info.shape);

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs mutable ssbo main");

   /* 这个着色器每次调用发出的数量固定，没有 count 段。count 段的去写由
    * test_gs_count_segment_writes 核对。 */
   CHECK(segs.count == NULL && segs.info.count_words == 0,
         "%s: count program %p with count_words %u, want none", name,
         (void *)segs.count, segs.info.count_words);

   substitute_sysvals_for_test(segs.pre);
   compile_v10(segs.pre, false, false, "gs mutable ssbo pre");

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs mutable ssbo rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 往几何着色器开头插一段与 test_gs_mutable_ssbo 的着色器同形态的存储缓冲访问：原子
 * 比较交换把一个字从 0 换成 1，换成功的调用写存储缓冲，再给那个字原子加 1（结果没有
 * 使用者）。三条指令都不影响发出的顶点数。 */
static void
inject_guarded_ssbo_write(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *out_buf = nir_imm_int(&b, 2 << 24);
   nir_def *data_buf = nir_imm_int(&b, 1 << 24);
   nir_def *zero = nir_imm_int(&b, 0);
   nir_def *one = nir_imm_int(&b, 1);

   nir_def *flag = nir_ssbo_atomic_swap(&b, 32, out_buf, zero, zero, one,
                                        .atomic_op = nir_atomic_op_cmpxchg);

   nir_push_if(&b, nir_ieq_imm(&b, flag, 0));
   nir_store_ssbo(&b, nir_imm_int(&b, 0x5a), data_buf, zero, .write_mask = 0x1,
                  .align_mul = 4);
   nir_pop_if(&b, NULL);

   nir_ssbo_atomic(&b, 32, out_buf, zero, one, .atomic_op = nir_atomic_op_iadd);
}

/* count 段是同一个几何着色器的又一遍执行，只用来数每个输入图元发出多少顶点与图元；
 * 带流输出或打开几何、裁剪统计的绘制才派发它。里面留着应用的内存写时，这种绘制里
 * 应用的写多执行一遍；写由原子比较交换保护时，count 段先换成功，主 GS 的每次调用都
 * 换不成功。
 *
 * count 段只在发出的数量不是常数时存在。test_gs_mutable_ssbo 的着色器每次调用发出
 * 的数量固定，没有 count 段，所以这里取发出数量随输入变的两份着色器（不带与带流输出
 * 各一份），往里插与那份着色器同形态的三条存储缓冲访问。带流输出的一份有前缀和，
 * poly 自己的数量写是 store_global；不带的一份是 global_atomic。
 */
static void
test_gs_count_strips_writes(const uint32_t *spv, unsigned words,
                            const char *name, bool want_prefix_sum)
{
   nir_shader *gs = spirv_to_nir_for_test(spv, words, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_shader_gather_xfb_info(gs);
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   inject_guarded_ssbo_write(gs);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered, "%s: panvk_nir_lower_gs failed", name);
   CHECK(!lowered || (segs.count != NULL && segs.rast != NULL),
         "%s: poly did not create the count and rast programs (count_words %u)",
         name, segs.info.count_words);
   if (!lowered || segs.count == NULL || segs.rast == NULL) {
      ralloc_free(gs);
      return;
   }

   dump_nir(segs.count, name);

   /* count 段与 rast 段：应用的写一条都不剩。主 GS：三条都在。 */
   struct ssbo_write_counts n = count_ssbo_writes(segs.count);
   CHECK(n.stores == 0 && n.swaps == 0 && n.atomics == 0,
         "%s: the count program keeps %u store_ssbo, %u ssbo_atomic_swap and "
         "%u ssbo_atomic; draws that dispatch it run them once more",
         name, n.stores, n.swaps, n.atomics);

   n = count_ssbo_writes(gs);
   CHECK(n.stores == 1 && n.swaps == 1 && n.atomics == 1,
         "%s: the main GS has %u store_ssbo, %u ssbo_atomic_swap and %u "
         "ssbo_atomic, want 1 of each",
         name, n.stores, n.swaps, n.atomics);

   n = count_ssbo_writes(segs.rast);
   CHECK(n.stores == 0 && n.swaps == 0 && n.atomics == 0,
         "%s: the rast program keeps %u store_ssbo, %u ssbo_atomic_swap and "
         "%u ssbo_atomic",
         name, n.stores, n.swaps, n.atomics);

   /* poly 自己的数量写还在：每个 count 字一条。 */
   const nir_intrinsic_op count_op = want_prefix_sum
                                        ? nir_intrinsic_store_global
                                        : nir_intrinsic_global_atomic;
   unsigned count_writes = 0;

   nir_foreach_function_impl(impl, segs.count) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == count_op)
               count_writes++;
         }
      }
   }

   CHECK(segs.info.prefix_sum == want_prefix_sum &&
            segs.info.count_words > 0 &&
            count_writes == segs.info.count_words,
         "%s: %u %s for %u count words (prefix_sum %d, want %d), want one per "
         "count word",
         name, count_writes, nir_intrinsic_infos[count_op].name,
         segs.info.count_words, segs.info.prefix_sum, want_prefix_sum);

   substitute_sysvals_for_test(segs.count);
   compile_v10(segs.count, false, false, name);

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* rast 里 location 那个输出的 x 分量：*found 为是否写了这个输出，返回值为 x 分量
 * 是否是编译时常量。 */
static bool
rast_output_x_is_const(nir_shader *s, gl_varying_slot location, bool *found)
{
   bool is_const = false;

   *found = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != location)
               continue;

            *found = true;
            is_const = nir_scalar_is_const(
               nir_scalar_resolved(intr->src[0].ssa, 0));
         }
      }
   }

   return is_const;
}

/* 主 GS 里把结果写进转交区的 store_global：写的值是一条 op 指令的结果。返回这种写
 * 的条数；每条结果只该写一次，addrs 收各条写的地址，核对互不相同。 */
static unsigned
count_result_stores(nir_shader *s, nir_intrinsic_op op, nir_def **addrs,
                    unsigned max)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            nir_instr *value = nir_def_instr(intr->src[0].ssa);
            if (value->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(value)->intrinsic != op)
               continue;

            if (n < max)
               addrs[n] = intr->src[1].ssa;
            n++;
         }
      }
   }

   return n;
}

static unsigned
count_atomic_result_stores(nir_shader *s, nir_def **addrs, unsigned max)
{
   return count_result_stores(s, nir_intrinsic_ssbo_atomic, addrs, max);
}

/* 几何着色器把原子的返回值经输出交给片元着色器时，rast 段的输出要是主 GS 那一遍
 * 原子的返回值，不能是常量。
 *
 * 输入是开发板单条重新运行 dEQP-VK.glsl.opaque_type_indexing.atomic_counter.
 * uniform_geometry 的 qpa 日志里的几何着色器原文（poly_shaders/gs_atomic_index.spvasm）：
 * 对 counter[index0..3] 各做一次 atomicAdd(…, 1)，返回值写到 location 0～3 的 flat
 * 输出。开发板实测：rast 把四个原子都换成 0 时，64 次调用的返回值全是 0
 * （"Duplicate result value from counter 0. Value 0 found 64 times."）。
 *
 * 核对：
 *   1. poly 给出每次调用 4 个字的转交区（四条 32 位原子，都不在循环里）。
 *   2. 主 GS：四条原子都在，每条的返回值各写进转交区一次，四个地址互不相同。
 *   3. rast：一条原子、一条内存写都不剩，换成四条读转交区的 load_global；四个输出
 *      的 x 分量不是常量。
 *   4. 不打开转交（gallium 驱动的调用方式）时 poly 的行为不变：没有转交区，rast 的
 *      四个输出是常量 0。
 */
static void
test_gs_atomic_result(void)
{
   const char *name = "gs atomic result";
   static const gl_varying_slot outputs[] = {
      VARYING_SLOT_VAR0, VARYING_SLOT_VAR1, VARYING_SLOT_VAR2,
      VARYING_SLOT_VAR3,
   };
   nir_shader *gs = spirv_to_nir_v10_buffers_for_test(
      gs_atomic_index_spv, GS_ATOMIC_INDEX_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   lower_buffer_access_for_test(gs);

   CHECK(count_intrinsics(gs, nir_intrinsic_ssbo_atomic) == 4,
         "%s: %u ssbo_atomic before the split, want 4", name,
         count_intrinsics(gs, nir_intrinsic_ssbo_atomic));

   /* 不打开转交的一份：从同一份输入克隆，直接交给 poly。 */
   nir_shader *gs_off = nir_shader_clone(NULL, gs);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL) {
      ralloc_free(gs_off);
      ralloc_free(gs);
      return;
   }

   dump_nir(gs, "gs atomic result main");
   dump_nir(segs.rast, "gs atomic result rast");

   CHECK(segs.info.atomic_result_words == 4,
         "%s: %u atomic result words per call, want 4", name,
         segs.info.atomic_result_words);

   /* 主 GS */
   nir_def *addrs[8] = {NULL};
   const unsigned stores = count_atomic_result_stores(gs, addrs, 8);
   CHECK(count_intrinsics(gs, nir_intrinsic_ssbo_atomic) == 4 && stores == 4,
         "%s: the main GS has %u ssbo_atomic and %u result stores, want 4 "
         "and 4",
         name, count_intrinsics(gs, nir_intrinsic_ssbo_atomic), stores);
   for (unsigned i = 0; i < MIN2(stores, 8); i++) {
      for (unsigned j = i + 1; j < MIN2(stores, 8); j++) {
         CHECK(addrs[i] != addrs[j],
               "%s: result stores %u and %u share one address", name, i, j);
      }
   }

   /* rast */
   CHECK(count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic) == 0 &&
            count_external_writes(segs.rast) == 0,
         "%s: rast keeps %u ssbo_atomic and %u memory writes", name,
         count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic),
         count_external_writes(segs.rast));

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   dump_nir(segs.rast, "gs atomic result rast preprocessed");

   CHECK(count_intrinsics(segs.rast, nir_intrinsic_load_global) == 4,
         "%s: rast has %u load_global, want 4 (one per atomic result)", name,
         count_intrinsics(segs.rast, nir_intrinsic_load_global));

   for (unsigned i = 0; i < ARRAY_SIZE(outputs); i++) {
      bool found;
      const bool is_const = rast_output_x_is_const(segs.rast, outputs[i], &found);

      CHECK(found && !is_const,
            "%s: rast output %s found %d, constant %d; want the atomic result "
            "read back",
            name, gl_varying_slot_name_for_stage(outputs[i],
                                                 MESA_SHADER_GEOMETRY),
            found, is_const);
   }

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs atomic result main");

   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs atomic result rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);

   /* 不打开转交 */
   const struct poly_gs_debug off = {0};
   nir_shader *count_off = NULL, *rast_off = NULL, *pre_off = NULL;
   struct poly_gs_info info_off;

   panvk_nir_lower_gs_io(gs_off);
   lowered = poly_nir_lower_gs(gs_off, &count_off, &rast_off, &pre_off,
                               &info_off, &off);
   CHECK(lowered && rast_off != NULL, "%s: poly_nir_lower_gs (off) failed",
         name);

   if (lowered && rast_off != NULL) {
      CHECK(info_off.atomic_result_words == 0,
            "%s: %u atomic result words with forwarding off, want 0", name,
            info_off.atomic_result_words);

      pan_preprocess_nir(rast_off, BOARD_GPU_ID);
      CHECK(count_intrinsics(rast_off, nir_intrinsic_load_global) == 0,
            "%s: rast reads %u words with forwarding off, want 0", name,
            count_intrinsics(rast_off, nir_intrinsic_load_global));

      for (unsigned i = 0; i < ARRAY_SIZE(outputs); i++) {
         bool found;
         const bool is_const =
            rast_output_x_is_const(rast_off, outputs[i], &found);

         CHECK(found && is_const,
               "%s: forwarding off: rast output %u found %d, constant %d; want "
               "the constant 0",
               name, i, found, is_const);
      }
   }

   ralloc_free(count_off);
   ralloc_free(rast_off);
   ralloc_free(pre_off);
   ralloc_free(gs_off);
}

/*
 * 几何着色器里子组运算结果的转交。
 *
 * 主 GS 是 64×1×1 工作组的计算作业，rast 是 IDVS 的位置段，同一次调用在两边落在
 * 不同的子组与通道上：rast 重算的 ballot、reduce 与主 GS 不同。poly 照原子返回值的
 * 做法，主 GS 在子组运算之后把结果写进转交区，rast 换成读回的值；原子与子组运算共用
 * 一个序号，字数相加，合计不超过 POLY_GS_ATOMIC_RESULT_MAX_WORDS（poly_nir_lower_gs.c
 * 里是 1024，这里照抄）。count 段与主 GS 的调用到通道的映射相同，不转交。
 */
#define LANE_TEST_LOOP_CALLS 32
#define LANE_TEST_MAX_WORDS  1024

/* 有没有一个 phi 的某个来源是"这个 phi + step"：主 GS 的转交序号是循环头的 phi，
 * 回边上的值是它加上每转一次转交的字数。 */
static bool
has_phi_step(nir_shader *s, uint64_t step)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_phi(phi, block) {
            nir_foreach_phi_src(src, phi) {
               nir_instr *instr = nir_def_instr(src->src.ssa);
               if (instr->type != nir_instr_type_alu)
                  continue;

               nir_alu_instr *alu = nir_instr_as_alu(instr);
               if (alu->op != nir_op_iadd)
                  continue;

               for (unsigned i = 0; i < 2; i++) {
                  if (alu->src[i].src.ssa == &phi->def &&
                      nir_src_is_const(alu->src[1 - i].src) &&
                      nir_src_as_uint(alu->src[1 - i].src) == step)
                     return true;
               }
            }
         }
      }
   }

   return false;
}

/* rast 里有没有"序号超出每次调用的字数时取 0"的判断：atomic_result_slot 的
 * seq_ok 写成 nir_ule_imm(seq + words, words_per_call)，即 uge(words_per_call, …)。 */
static bool
has_seq_bound(nir_shader *s, uint64_t words_per_call)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op == nir_op_uge && nir_src_is_const(alu->src[0].src) &&
                nir_src_as_uint(alu->src[0].src) == words_per_call)
               return true;
         }
      }
   }

   return false;
}

/* rast 里读回 comps 个 32 位分量的值：if 的 phi，一边是 load_global，另一边是常量 0
 * （地址不合法时取 0）。返回这种 phi 的个数。 */
static unsigned
count_readback_phis(nir_shader *s, unsigned comps)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_phi(phi, block) {
            if (phi->def.num_components != comps || phi->def.bit_size != 32)
               continue;

            bool load = false, zero = false;

            nir_foreach_phi_src(src, phi) {
               nir_instr *instr = nir_def_instr(src->src.ssa);

               if (instr->type == nir_instr_type_intrinsic &&
                   nir_instr_as_intrinsic(instr)->intrinsic ==
                      nir_intrinsic_load_global)
                  load = true;
               else if (instr->type == nir_instr_type_load_const &&
                        nir_src_is_const(src->src) &&
                        nir_const_value_as_uint(
                           nir_instr_as_load_const(instr)->value[0], 32) == 0)
                  zero = true;
            }

            if (load && zero)
               n++;
         }
      }
   }

   return n;
}

struct lane_reduce_inject {
   nir_def *keep;
   nir_def *sum;
};

static bool
replace_primitive_id(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct lane_reduce_inject *st = data;

   if (intr->intrinsic != nir_intrinsic_load_primitive_id ||
       &intr->def == st->keep)
      return false;

   nir_def_replace(&intr->def, st->sum);
   return true;
}

/* 把几何着色器里读 gl_PrimitiveIDIn 的地方换成 subgroupAdd(gl_PrimitiveIDIn)：入口处
 * 读一次图元号、做一次 reduce，其余的读都换成这个和。 */
static void
inject_primid_reduce(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   struct lane_reduce_inject st;

   st.keep = nir_load_primitive_id(&b);
   st.sum = nir_reduce(&b, st.keep, .reduction_op = nir_op_iadd);

   nir_shader_intrinsics_pass(s, replace_primitive_id, nir_metadata_control_flow,
                              &st);
}

/* 用例 1：gs_primid 的输出改成 subgroupAdd(gl_PrimitiveIDIn)，发三个顶点。
 *   - 每次调用 1 个字；
 *   - 主 GS：reduce 留着，结果写进转交区一次；
 *   - rast：reduce 换成一次读回（load_global），一条 reduce 都不剩；
 *   - count 段：数量固定，没有 count 段；有的话里面没有转交写。
 */
static void
test_gs_lane_result_reduce(void)
{
   const char *name = "gs lane reduce";
   nir_shader *gs = spirv_to_nir_for_test(gs_primid_spv, GS_PRIMID_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   inject_primid_reduce(gs);

   CHECK(count_intrinsics(gs, nir_intrinsic_reduce) == 1,
         "%s: %u reduce before the split, want 1", name,
         count_intrinsics(gs, nir_intrinsic_reduce));

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL) {
      ralloc_free(gs);
      return;
   }

   CHECK(segs.info.atomic_result_words == 1,
         "%s: %u result words per call, want 1", name,
         segs.info.atomic_result_words);

   nir_def *addrs[2];
   const unsigned stores = count_result_stores(gs, nir_intrinsic_reduce, addrs, 2);
   CHECK(count_intrinsics(gs, nir_intrinsic_reduce) == 1 && stores == 1,
         "%s: the main GS has %u reduce and %u result stores, want 1 and 1",
         name, count_intrinsics(gs, nir_intrinsic_reduce), stores);

   CHECK(count_intrinsics(segs.rast, nir_intrinsic_reduce) == 0,
         "%s: rast keeps %u reduce, want 0", name,
         count_intrinsics(segs.rast, nir_intrinsic_reduce));
   CHECK(count_readback_phis(segs.rast, 1) == 1,
         "%s: rast has %u read-back phis, want 1", name,
         count_readback_phis(segs.rast, 1));

   CHECK(segs.count == NULL ||
            count_result_stores(segs.count, nir_intrinsic_reduce, addrs, 2) == 0,
         "%s: the count segment forwards the reduce result", name);

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   CHECK(count_intrinsics(segs.rast, nir_intrinsic_load_global) == 1,
         "%s: rast has %u load_global, want 1", name,
         count_intrinsics(segs.rast, nir_intrinsic_load_global));

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs lane reduce main");
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs lane reduce rast");

   free_segs(&segs);
   ralloc_free(gs);
}

/* 循环里发顶点的几何着色器（点进点出，最多 4 个顶点）：
 *
 *   n = (subgroupBroadcastFirst(gl_PrimitiveIDIn) & 3) + 1;
 *   for (uint i = 0; i < n; i++) {
 *      [uint a = atomicAdd(*0x2000, 1);]            with_atomic 时
 *      uvec4 m = subgroupBallot(i + 0 < gl_PrimitiveIDIn) ^ … ^
 *                subgroupBallot(i + ballots - 1 < gl_PrimitiveIDIn) [^ uvec4(a)];
 *      out_mask = m; gl_Position = vec4(i, 0, 0, 1); EmitVertex();
 *   }
 *
 * 发几个顶点由 read_first_invocation 决定、不是常数，有 count 段。 */
static nir_shader *
build_gs_lane_loop(unsigned ballots, bool with_atomic)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "gs lane loop");
   nir_shader *s = b.shader;

   s->info.gs.input_primitive = MESA_PRIM_POINTS;
   s->info.gs.output_primitive = MESA_PRIM_POINTS;
   s->info.gs.vertices_in = 1;
   s->info.gs.vertices_out = 4;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   nir_variable *pos = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_POS, glsl_vec4_type());
   nir_variable *mask = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_VAR0, glsl_uvec4_type());
   mask->data.interpolation = INTERP_MODE_FLAT;
   nir_variable *iv = nir_local_variable_create(b.impl, glsl_uint_type(), "i");

   nir_def *prim = nir_load_primitive_id(&b);
   nir_def *n = nir_iadd_imm(
      &b, nir_iand_imm(&b, nir_read_first_invocation(&b, prim), 3), 1);

   nir_store_var(&b, iv, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *i = nir_load_var(&b, iv);
      nir_break_if(&b, nir_uge(&b, i, n));

      nir_def *m = NULL;
      if (with_atomic) {
         nir_def *a = nir_global_atomic(&b, 32, nir_imm_int64(&b, 0x2000),
                                        nir_imm_int(&b, 1),
                                        .atomic_op = nir_atomic_op_iadd);
         m = nir_replicate(&b, a, 4);
      }

      for (unsigned k = 0; k < ballots; k++) {
         nir_def *bal =
            nir_ballot(&b, 4, 32, nir_ult(&b, nir_iadd_imm(&b, i, k), prim));
         m = m != NULL ? nir_ixor(&b, m, bal) : bal;
      }

      nir_store_var(&b, mask, m, 0xf);
      nir_store_var(&b, pos,
                    nir_vec4(&b, nir_u2f32(&b, i), nir_imm_float(&b, 0.0f),
                             nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                    0xf);
      nir_emit_vertex(&b, 0);
      nir_store_var(&b, iv, nir_iadd_imm(&b, i, 1), 0x1);
   }
   nir_pop_loop(&b, NULL);
   nir_end_primitive(&b, 0);

   pan_preprocess_nir(s, BOARD_GPU_ID);
   return s;
}

/* 用例 2：循环里每次发顶点之前 subgroupBallot。
 *   - 字数：循环外的 read_first_invocation 1 个字，循环里的 ballot（uvec4）按
 *     LANE_TEST_LOOP_CALLS 次留位，共 1 + 4 × 32 = 129；
 *   - 主 GS：两条各写转交区一次；循环里的序号每转一次加 4（回边上的 phi + 4）；
 *   - rast：ballot 与 read_first_invocation 都换成读回，读回的 vec4 是"读到的值或 0"
 *     的 phi，且有"序号 + 4 不超过 129"的判断：超过 32 次的部分取 0；
 *   - count 段：read_first_invocation 决定发几个顶点，留在 count 段里由它自己算（与
 *     主 GS 的通道映射相同）；ballot 只流进输出，count 段里没有；没有转交写。
 */
static void
test_gs_lane_result_loop(void)
{
   const char *name = "gs lane loop";
   const unsigned want_words = 1 + 4 * LANE_TEST_LOOP_CALLS;
   nir_shader *gs = build_gs_lane_loop(1, false);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL && segs.count != NULL,
         "%s: panvk_nir_lower_gs failed or made no count segment", name);
   if (!lowered || segs.rast == NULL || segs.count == NULL) {
      free_segs(&segs);
      ralloc_free(gs);
      return;
   }

   CHECK(segs.info.atomic_result_words == want_words,
         "%s: %u result words per call, want %u", name,
         segs.info.atomic_result_words, want_words);

   nir_def *addrs[2];
   CHECK(count_result_stores(gs, nir_intrinsic_ballot, addrs, 2) == 1 &&
            count_result_stores(gs, nir_intrinsic_read_first_invocation, addrs,
                                2) == 1,
         "%s: the main GS has %u ballot and %u read_first_invocation result "
         "stores, want 1 and 1",
         name, count_result_stores(gs, nir_intrinsic_ballot, addrs, 2),
         count_result_stores(gs, nir_intrinsic_read_first_invocation, addrs, 2));
   CHECK(has_phi_step(gs, 4),
         "%s: the main GS sequence does not advance by 4 per loop iteration",
         name);

   CHECK(count_intrinsics(segs.rast, nir_intrinsic_ballot) == 0 &&
            count_intrinsics(segs.rast, nir_intrinsic_read_first_invocation) ==
               0,
         "%s: rast keeps %u ballot and %u read_first_invocation", name,
         count_intrinsics(segs.rast, nir_intrinsic_ballot),
         count_intrinsics(segs.rast, nir_intrinsic_read_first_invocation));
   CHECK(count_readback_phis(segs.rast, 4) == 1,
         "%s: rast has %u vec4 read-back phis, want 1", name,
         count_readback_phis(segs.rast, 4));
   CHECK(has_seq_bound(segs.rast, want_words),
         "%s: rast has no sequence bound against %u words", name, want_words);

   CHECK(count_intrinsics(segs.count, nir_intrinsic_read_first_invocation) == 1 &&
            count_intrinsics(segs.count, nir_intrinsic_ballot) == 0,
         "%s: the count segment has %u read_first_invocation and %u ballot, "
         "want 1 and 0",
         name, count_intrinsics(segs.count, nir_intrinsic_read_first_invocation),
         count_intrinsics(segs.count, nir_intrinsic_ballot));
   CHECK(count_result_stores(segs.count, nir_intrinsic_read_first_invocation,
                             addrs, 2) == 0,
         "%s: the count segment forwards a subgroup result", name);

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs lane loop main");
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs lane loop rast");

   free_segs(&segs);
   ralloc_free(gs);
}

/* 用例 3：原子与子组运算同时有。
 *
 * (a) gs_atomic_index（开发板 CTS 用例的几何着色器，四条 32 位原子）里第一条原子的
 *     结果再做一次 subgroupAdd 才写输出：两类共用序号，每次调用 4 + 1 = 5 个字，
 *     主 GS 五次写的地址互不相同，rast 五处换成读回，原子与 reduce 一条不剩。
 * (b) 合计超过上限：循环里一条原子与 8 条 ballot，按 32 次留位是
 *     1 + 32 × (1 + 8 × 4) = 1057 个字，截到 1024；超出部分由序号判断取 0。
 */
static void
test_gs_lane_result_with_atomics(void)
{
   const char *name = "gs lane atomic";
   nir_shader *gs = spirv_to_nir_v10_buffers_for_test(
      gs_atomic_index_spv, GS_ATOMIC_INDEX_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   lower_buffer_access_for_test(gs);

   nir_intrinsic_instr *first = NULL;
   nir_foreach_block(block, nir_shader_get_entrypoint(gs)) {
      nir_foreach_instr(instr, block) {
         if (first == NULL && instr->type == nir_instr_type_intrinsic &&
             nir_instr_as_intrinsic(instr)->intrinsic ==
                nir_intrinsic_ssbo_atomic)
            first = nir_instr_as_intrinsic(instr);
      }
   }

   CHECK(first != NULL, "%s: no ssbo_atomic in the input", name);
   if (first == NULL) {
      ralloc_free(gs);
      return;
   }

   nir_builder b = nir_builder_at(nir_after_instr(&first->instr));
   nir_def *sum = nir_reduce(&b, &first->def, .reduction_op = nir_op_iadd);
   nir_def_rewrite_uses_after(&first->def, sum);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);

   if (lowered && segs.rast != NULL) {
      CHECK(segs.info.atomic_result_words == 5,
            "%s: %u result words per call, want 5 (4 atomics + 1 reduce)", name,
            segs.info.atomic_result_words);

      nir_def *addrs[8] = {NULL};
      const unsigned atomics = count_result_stores(gs, nir_intrinsic_ssbo_atomic,
                                                   addrs, 8);
      const unsigned reduces = count_result_stores(gs, nir_intrinsic_reduce,
                                                   addrs + MIN2(atomics, 4), 4);
      CHECK(atomics == 4 && reduces == 1,
            "%s: the main GS has %u atomic and %u reduce result stores, want 4 "
            "and 1",
            name, atomics, reduces);
      for (unsigned i = 0; i < 5; i++) {
         for (unsigned j = i + 1; j < 5; j++) {
            CHECK(addrs[i] == NULL || addrs[i] != addrs[j],
                  "%s: result stores %u and %u share one address", name, i, j);
         }
      }

      CHECK(count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic) == 0 &&
               count_intrinsics(segs.rast, nir_intrinsic_reduce) == 0,
            "%s: rast keeps %u ssbo_atomic and %u reduce", name,
            count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic),
            count_intrinsics(segs.rast, nir_intrinsic_reduce));

      CHECK(count_readback_phis(segs.rast, 1) == 5,
            "%s: rast has %u read-back phis, want 5", name,
            count_readback_phis(segs.rast, 1));

      /* 第一条原子读回的值只给 reduce 用，reduce 也换成了读回，它随之没有使用者，
       * 优化后剩 4 次读。 */
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      CHECK(count_intrinsics(segs.rast, nir_intrinsic_load_global) == 4,
            "%s: rast has %u load_global, want 4", name,
            count_intrinsics(segs.rast, nir_intrinsic_load_global));

      substitute_sysvals_for_test(gs);
      compile_v10(gs, false, false, "gs lane atomic main");
      substitute_sysvals_for_test(segs.rast);
      compile_v10(segs.rast, false, false, "gs lane atomic rast");
   }

   free_segs(&segs);
   ralloc_free(gs);

   /* (b) 合计超过上限 */
   name = "gs lane atomic cap";
   gs = build_gs_lane_loop(8, true);
   lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);

   if (lowered && segs.rast != NULL) {
      CHECK(1 + LANE_TEST_LOOP_CALLS * (1 + 8 * 4) > LANE_TEST_MAX_WORDS &&
               segs.info.atomic_result_words == LANE_TEST_MAX_WORDS,
            "%s: %u result words per call, want the cap %u", name,
            segs.info.atomic_result_words, LANE_TEST_MAX_WORDS);

      nir_def *addrs[16];
      CHECK(count_result_stores(gs, nir_intrinsic_global_atomic, addrs, 16) ==
                  1 &&
               count_result_stores(gs, nir_intrinsic_ballot, addrs, 16) == 8,
            "%s: the main GS has %u atomic and %u ballot result stores, want 1 "
            "and 8",
            name, count_result_stores(gs, nir_intrinsic_global_atomic, addrs, 16),
            count_result_stores(gs, nir_intrinsic_ballot, addrs, 16));
      CHECK(has_phi_step(gs, 1 + 8 * 4),
            "%s: the main GS sequence does not advance by %u per iteration",
            name, 1 + 8 * 4);
      CHECK(has_seq_bound(segs.rast, LANE_TEST_MAX_WORDS),
            "%s: rast has no sequence bound against %u words", name,
            LANE_TEST_MAX_WORDS);
      CHECK(count_intrinsics(segs.rast, nir_intrinsic_global_atomic) == 0 &&
               count_intrinsics(segs.rast, nir_intrinsic_ballot) == 0,
            "%s: rast keeps %u global_atomic and %u ballot", name,
            count_intrinsics(segs.rast, nir_intrinsic_global_atomic),
            count_intrinsics(segs.rast, nir_intrinsic_ballot));
   }

   free_segs(&segs);
   ralloc_free(gs);
}

/* 用例 4（没有子组运算的几何着色器生成的三段 NIR 应逐字不变）不在程序里
 * 判：用 PANVK_TEST_DUMP_NIR 导出 test_gs_case 各用例的三段与 test_gs_atomic_result
 * 的主 GS 与 rast，与参照导出逐字比较。 */
static void
test_gs_lane_results(void)
{
   test_gs_lane_result_reduce();
   test_gs_lane_result_loop();
   test_gs_lane_result_with_atomics();
}

static void
test_gs_count_segment_writes(void)
{
   test_gs_count_strips_writes(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                               "gs count ssbo", false);
   test_gs_count_strips_writes(gs_xfb_dynamic_spv, GS_XFB_DYNAMIC_SPV_WORDS,
                               "gs count ssbo xfb", true);
}

/* 几何着色器的用例集合：静态与动态形状、多流、带流输出、带内存副作用。 */
void
test_geometry_shader(void)
{
   test_gs_case(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS, "gs dynamic",
                POLY_GS_SHAPE_DYNAMIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, false,
                false, NULL);
   fflush(stdout);

   test_gs_case(gs_static_points_spv, GS_STATIC_POINTS_SPV_WORDS,
                "gs static points", POLY_GS_SHAPE_STATIC_PER_INSTANCE,
                MESA_PRIM_POINTS, false, false, NULL);
   fflush(stdout);

   /* 开发板 vkgeom gs-static 的 P_LINE 就是这个形态：输出 line_strip 两个顶点，
    * 静态数量。poly 把带拆成列表，输出模式分解成 LINES；rast 的绘制按 LINES
    * 画，要写线宽。
    */
   test_gs_case(gs_static_lines_spv, GS_STATIC_LINES_SPV_WORDS,
                "gs static lines", POLY_GS_SHAPE_STATIC_PER_INSTANCE,
                MESA_PRIM_LINES, false, false, NULL);
   fflush(stdout);

   test_gs_case(gs_invocations_spv, GS_INVOCATIONS_SPV_WORDS, "gs invocations",
                POLY_GS_SHAPE_STATIC_PER_PRIM, MESA_PRIM_POINTS, false, false,
                NULL);
   fflush(stdout);

   test_gs_case(gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS, "gs multistream",
                POLY_GS_SHAPE_STATIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, false,
                true, NULL);
   fflush(stdout);

   test_gs_case(gs_xfb_static_spv, GS_XFB_STATIC_SPV_WORDS, "gs xfb static",
                POLY_GS_SHAPE_STATIC_PER_PRIM, MESA_PRIM_TRIANGLE_STRIP, true,
                false, NULL);
   fflush(stdout);

   test_gs_case(gs_xfb_dynamic_spv, GS_XFB_DYNAMIC_SPV_WORDS, "gs xfb dynamic",
                POLY_GS_SHAPE_DYNAMIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, true,
                false, NULL);
   fflush(stdout);

   /* 带内存副作用的几何着色器。四类写各一条：两条存储缓冲写、一条图像写、两条
    * 原子（一条结果用到）。写都在 EmitVertex 之前，全部留在主 GS 里。发顶点之前有
    * 写存储缓冲的 if，poly 判形状时数不出常数个索引，形状为动态。
    */
   static const struct write_want sidefx_writes = {
      .store = 3, .atomic_unused = 1, .atomic_used = 1,
   };

   test_gs_case(gs_sidefx_spv, GS_SIDEFX_SPV_WORDS, "gs sidefx",
                POLY_GS_SHAPE_DYNAMIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, false,
                false, &sidefx_writes);
   fflush(stdout);

   /* 主仓库 mesa/tests/vkgeom/sidefx_gs.geom 的原样副本（逐字节相同）：真实用例里
    * 的存储缓冲写与原子，写同样在 EmitVertex 之前。
    */
   static const struct write_want vkgeom_writes = {
      .store = 1, .atomic_unused = 1, .atomic_used = 0,
   };

   test_gs_case(gs_sidefx_vkgeom_spv, GS_SIDEFX_VKGEOM_SPV_WORDS,
                "gs sidefx vkgeom", POLY_GS_SHAPE_DYNAMIC_INDEXED,
                MESA_PRIM_TRIANGLE_STRIP, false, false, &vkgeom_writes);
   fflush(stdout);

   test_rast_write_guard();
   fflush(stdout);

   test_gs_sidefx_global();
   fflush(stdout);

   test_gs_writes_in_main_only();
   fflush(stdout);

   test_gs_mutable_ssbo();
   fflush(stdout);

   test_gs_count_segment_writes();
   fflush(stdout);

   test_gs_atomic_result();
   fflush(stdout);

   test_gs_lane_results();
   fflush(stdout);

   /* 所有用例合起来把留给 sysval 的五条都用上了：少一条说明四段的形态变了 */
   check_all_sysvals_exercised();
}


/* 统计地址：每一位单独打开一次、全部打开一次、全部关闭一次。基址固定，第 q 个
 * 计数器的地址 = 基址 + 8 × 比它低的启用位数；没启用时是只读汇点。这段算式与
 * 驱动共用（panvk_nir_stat_query_address），所以这里的结果就是运行时用的地址。
 */
#define STAT_QUERY_TEST_BASE 0x30000000ull
#define STAT_QUERY_TEST_COUNT 11

/* 驱动侧的三个下标必须与 src/poly 用的 pipe 枚举一致。 */
static_assert(PANVK_STAT_QUERY_GS_INVOCATIONS == PIPE_STAT_QUERY_GS_INVOCATIONS,
              "GS invocation counter index changed");
static_assert(PANVK_STAT_QUERY_GS_PRIMITIVES == PIPE_STAT_QUERY_GS_PRIMITIVES,
              "GS primitive counter index changed");
static_assert(PANVK_STAT_QUERY_PS_INVOCATIONS == PIPE_STAT_QUERY_PS_INVOCATIONS,
              "fragment invocation counter index changed");

static uint64_t
stat_query_address_for_test(uint32_t flags, unsigned query, int api_gs)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "stat query address");

   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *addr = panvk_nir_stat_query_address(
      &b, nir_imm_int64(&b, STAT_QUERY_TEST_BASE), nir_imm_int(&b, flags),
      query, api_gs >= 0 ? nir_imm_int(&b, api_gs) : NULL);

   /* 地址要有人用，否则常量折叠把整条链当死代码删掉。折叠后从这条写的地址
    * 操作数取结果。
    */
   nir_store_global(&b, nir_imm_int(&b, 1), addr, .write_mask = 0x1);
   nir_opt_constant_folding(b.shader);

   nir_intrinsic_instr *store = NULL;

   nir_foreach_function_impl(impl, b.shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic ==
                   nir_intrinsic_store_global)
               store = nir_instr_as_intrinsic(instr);
         }
      }
   }

   CHECK(store != NULL, "stat query: the store of the address disappeared");

   nir_scalar s = store != NULL ? nir_scalar_resolved(store->src[1].ssa, 0)
                                : nir_scalar_resolved(nir_imm_int(&b, 0), 0);
   bool is_const = nir_scalar_is_const(s);
   uint64_t val = is_const ? nir_scalar_as_uint(s) : 0;

   CHECK(is_const, "stat query: flags 0x%x query %u did not fold to a constant",
         flags, query);

   ralloc_free(b.shader);
   return val;
}

void
test_stat_query_address(void)
{
   for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
      uint64_t addr = stat_query_address_for_test(0, q, 1);

      CHECK(addr == PAN_SHADER_OOB_ADDRESS,
            "stat query: query %u with no counter enabled = 0x%" PRIx64
            ", want the read-only sink",
            q, addr);
   }

   for (unsigned on = 0; on < STAT_QUERY_TEST_COUNT; on++) {
      for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
         uint64_t want = q == on ? STAT_QUERY_TEST_BASE
                                 : PAN_SHADER_OOB_ADDRESS;
         uint64_t addr = stat_query_address_for_test(1u << on, q, 1);

         CHECK(addr == want,
               "stat query: only counter %u on, query %u = 0x%" PRIx64
               ", want 0x%" PRIx64,
               on, q, addr, want);
      }
   }

   /* 两个计数器：低的在基址，高的往后挪一个槽，其余仍是汇点 */
   for (unsigned a = 0; a < STAT_QUERY_TEST_COUNT; a++) {
      for (unsigned b = a + 1; b < STAT_QUERY_TEST_COUNT; b++) {
         uint32_t flags = (1u << a) | (1u << b);

         for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
            uint64_t want;

            if (q == a)
               want = STAT_QUERY_TEST_BASE;
            else if (q == b)
               want = STAT_QUERY_TEST_BASE + sizeof(uint64_t);
            else
               want = PAN_SHADER_OOB_ADDRESS;

            uint64_t addr = stat_query_address_for_test(flags, q, 1);

            CHECK(addr == want,
                  "stat query: counters %u,%u on, query %u = 0x%" PRIx64
                  ", want 0x%" PRIx64,
                  a, b, q, addr, want);
         }
      }
   }

   for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
      uint64_t want = STAT_QUERY_TEST_BASE + sizeof(uint64_t) * q;
      uint64_t addr = stat_query_address_for_test(0x7ff, q, 1);

      CHECK(addr == want,
            "stat query: all counters on, query %u = 0x%" PRIx64
            ", want 0x%" PRIx64,
            q, addr, want);
   }

   /* api_gs 为 0（内部直通几何着色器）时，只有几何调用与几何
    * 图元两项指汇点；裁剪两项的地址与 api_gs 为 1 时相同。驱动只对几何两项传这个
 * 条件，所以下面裁剪两项按不传条件（NULL）算，核对压缩寻址没有被这个条件影响。
    */
   const uint32_t four_bits =
      (1u << PANVK_STAT_QUERY_GS_INVOCATIONS) |
      (1u << PANVK_STAT_QUERY_GS_PRIMITIVES) |
      (1u << 5 /* 裁剪调用 */) | (1u << 6 /* 裁剪图元 */);

   CHECK(stat_query_address_for_test(four_bits, PANVK_STAT_QUERY_GS_INVOCATIONS,
                                     0) == PAN_SHADER_OOB_ADDRESS,
         "stat query: api_gs 0 must send GS invocations to the sink");
   CHECK(stat_query_address_for_test(four_bits, PANVK_STAT_QUERY_GS_PRIMITIVES,
                                     0) == PAN_SHADER_OOB_ADDRESS,
         "stat query: api_gs 0 must send GS primitives to the sink");
   CHECK(stat_query_address_for_test(four_bits, 5, -1) ==
            STAT_QUERY_TEST_BASE + sizeof(uint64_t) * 2,
         "stat query: clipping invocations must ignore api_gs");
   CHECK(stat_query_address_for_test(four_bits, 6, -1) ==
            STAT_QUERY_TEST_BASE + sizeof(uint64_t) * 3,
         "stat query: clipping primitives must ignore api_gs");
   CHECK(stat_query_address_for_test(four_bits, PANVK_STAT_QUERY_GS_INVOCATIONS,
                                     1) == STAT_QUERY_TEST_BASE,
         "stat query: api_gs 1 must keep the GS invocations address");
}

/* 片元调用计数。同一个片元着色器在"统计能力打开"与"不打开"时
 * 各编一遍：打开时有原子加，不打开时二进制与起点逐字节相同。统计地址在这里用
 * 驱动同一个算式降成常数，避免编出的码随 sysval 取值变。
 */
static void
fs_stats_compile_for_test(bool enable_stats, struct util_dynarray *binary)
{
   nir_shader *fs = spirv_to_nir_for_test(fs_stats_spv, FS_STATS_SPV_WORDS,
                                          MESA_SHADER_FRAGMENT);
   if (fs == NULL)
      return;

   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                    nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   if (enable_stats)
      panvk_nir_lower_fs_stats(fs);

   pan_nir_lower_fs_outputs(fs, false);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(fs, BOARD_GPU_ID);
   substitute_sysvals_for_test(fs);

   pan_shader_compile(fs, &inputs, binary, &info);

   ralloc_free(fs);
}

/* 数一片 NIR 里的 global_atomic 与取 sample_mask_in 的条数。 */
static void
count_fs_stats(nir_shader *s, unsigned *atomics, unsigned *sample_masks)
{
   *atomics = 0;
   *sample_masks = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_global_atomic:
               (*atomics)++;
               break;
            case nir_intrinsic_load_sample_mask_in:
               (*sample_masks)++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 起点（ 结束时）不打开统计能力编出的二进制。不打开时本测试不加任何语句，
 * 所以这份字节必须一成不变。首轮运行打印的 128 字节原文。
 */
static const uint32_t fs_stats_baseline[] = {
   0x00000000u, 0x4000c000u, 0x00ead07cu, 0x087dbc02u, 0x000000d0u, 0x6891c000u,
   0x000000c0u, 0x0091c100u, 0x000000d0u, 0x0091c200u, 0x000000d0u, 0x4891c300u,
   0x323c00f0u, 0x787f4008u, 0x000000c0u, 0x0110f000u, 0x0000f1c0u, 0x002fc110u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u,
};

void
test_fs_stats(void)
{
   struct util_dynarray baseline = UTIL_DYNARRAY_INIT;
   struct util_dynarray with_stats = UTIL_DYNARRAY_INIT;

   fs_stats_compile_for_test(false, &baseline);
   fs_stats_compile_for_test(true, &with_stats);

   const unsigned baseline_size =
      util_dynarray_num_elements(&baseline, uint8_t);
   const unsigned stats_size = util_dynarray_num_elements(&with_stats, uint8_t);

   CHECK(baseline_size > 0, "fs stats: the capability-off binary is empty");
   CHECK(stats_size > 0, "fs stats: the capability-on binary is empty");

   printf("fs stats: capability off %u bytes, on %u bytes\n", baseline_size,
          stats_size);

   /* 打开时多了原子加，二进制必须变。 */
   CHECK(stats_size != baseline_size ||
            memcmp(util_dynarray_element(&baseline, uint8_t, 0),
                   util_dynarray_element(&with_stats, uint8_t, 0),
                   baseline_size) != 0,
         "fs stats: enabling the counters changed nothing in the binary");

   /* 不打开时与起点逐字节相同。 */
   CHECK(baseline_size == sizeof(fs_stats_baseline) &&
            memcmp(util_dynarray_element(&baseline, uint8_t, 0),
                   fs_stats_baseline, sizeof(fs_stats_baseline)) == 0,
         "fs stats: the capability-off binary is not byte-identical to the "
         "starting point");

   util_dynarray_fini(&baseline);
   util_dynarray_fini(&with_stats);

   /* NIR 侧再核一次：不打开时一条新指令都没有，打开时各有一条。 */
   nir_shader *off = spirv_to_nir_for_test(fs_stats_spv, FS_STATS_SPV_WORDS,
                                           MESA_SHADER_FRAGMENT);
   nir_shader *on = spirv_to_nir_for_test(fs_stats_spv, FS_STATS_SPV_WORDS,
                                          MESA_SHADER_FRAGMENT);

   if (off == NULL || on == NULL)
      return;

   panvk_nir_lower_fs_stats(on);

   unsigned off_atomics, off_masks, on_atomics, on_masks;

   count_fs_stats(off, &off_atomics, &off_masks);
   count_fs_stats(on, &on_atomics, &on_masks);

   CHECK(off_atomics == 0 && off_masks == 0,
         "fs stats: the capability-off shader got %u atomics and %u sample "
         "mask loads",
         off_atomics, off_masks);
   CHECK(on_atomics == 1 && on_masks == 1,
         "fs stats: the capability-on shader got %u atomics and %u sample "
         "mask loads, want one each",
         on_atomics, on_masks);

   ralloc_free(off);
   ralloc_free(on);
}

/* 计算调用统计的前提。vkgeom 的 stats_cs 主体为空，
 * 按 v10 编出 0 字节；驱动见到 0 字节不建 SPD（panvk_shader_upload），派发时按
 * "没有着色器"跳过（cmd_dispatch）。计算调用计数因此必须发在这一步之前，计数用的
 * 每组线程数来自 workgroup_size，空着色器照样有。开发板 stats-cs 与 stats-bits 用的
 * 就是这个着色器。
 */
void
test_empty_compute_shader(void)
{
   nir_shader *cs =
      spirv_to_nir_for_test(stats_cs_spv, STATS_CS_SPV_WORDS, MESA_SHADER_COMPUTE);
   if (cs == NULL)
      return;

   CHECK(cs->info.workgroup_size[0] == 64 && cs->info.workgroup_size[1] == 1 &&
            cs->info.workgroup_size[2] == 1,
         "stats_cs: workgroup size %ux%ux%u, want 64x1x1",
         cs->info.workgroup_size[0], cs->info.workgroup_size[1],
         cs->info.workgroup_size[2]);

   pan_preprocess_nir(cs, BOARD_GPU_ID);
   pan_postprocess_nir(cs, BOARD_GPU_ID);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_shader_compile(cs, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);

   printf("empty compute shader: %u bytes\n", size);
   CHECK(size == 0,
         "stats_cs: an empty compute shader compiled to %u bytes; the driver "
         "only skips the dispatch for 0 bytes",
         size);

   util_dynarray_fini(&binary);
   ralloc_free(cs);
}

/* rast 与主 GS 的两个动态状态取遍真实取值再各编一遍：VkProvokingVertexModeEXT
 * 两个、流号 0～3。多流用例才真的用流号选输出，所以用它。 */
void
test_poly_dynamic_values(void)
{
   static const uint32_t provoking_modes[] = {0, 1};

   for (unsigned p = 0; p < ARRAY_SIZE(provoking_modes); p++) {
      for (unsigned stream = 0; stream < 4; stream++) {
         nir_shader *gs = spirv_to_nir_for_test(
            gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS,
            MESA_SHADER_GEOMETRY);
         if (gs == NULL)
            return;

         nir_shader_gather_xfb_info(gs);
         nir_lower_system_values(gs);
         pan_preprocess_nir(gs, BOARD_GPU_ID);
         pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

         struct panvk_gs_nir segs;
         CHECK(panvk_nir_lower_gs(gs, &segs),
               "rast values: panvk_nir_lower_gs failed");

         if (segs.rast != NULL) {
            pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
            substitute_sysvals_for_test_with(segs.rast, provoking_modes[p],
                                             stream);
            check_leftover_intrinsics(segs.rast, false, "rast values");
            compile_v10(segs.rast, false, false, "rast values");
         }

         /* 主 GS 经 lower_gs_inputs 也按 provoking 模式取顶点，两种模式各编一遍 */
         substitute_sysvals_for_test_with(gs, provoking_modes[p], stream);
         check_leftover_intrinsics(gs, false, "main gs values");
         compile_v10(gs, false, true, "main gs values");

         ralloc_free(segs.count);
         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(gs);
      }
   }
}

/* ro_to_rw_poly 与只读汇点：小段手写 NIR，不看 GLSL 能不能表达。 */
void
test_ro_to_rw(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "poly ro_to_rw");
   nir_def *rw = nir_ro_to_rw_poly(&b, nir_load_ro_sink_address_poly(&b));

   nir_store_global(&b, nir_imm_int(&b, 7), rw, .write_mask = 0x1);
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   panvk_nir_lower_poly_intrinsics(b.shader);

   /* 两条都该消失：ro_to_rw 原样返回地址，只读汇点取 PAN_SHADER_OOB_ADDRESS */
   check_leftover_intrinsics(b.shader, false, "ro_to_rw");
   compile_v10(b.shader, false, false, "ro_to_rw");

   ralloc_free(b.shader);
}

