/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 尺寸与采样数查询的系统值降低（pan_nir_lower_sysvals.c）的 PC 单测。
 *
 * D3D11 的 SM5 着色器可以对相对下标的资源 t[r + n] 取尺寸与采样数（resinfo、
 * sampleinfo、samplepos）。tgsi_to_nir 把它们落成带 nir_tex_src_texture_offset
 * 的 txs、query_levels 与 texture_samples；驱动按"基址槽 + 动态偏移"读本阶段的
 * 逐槽表（PAN_SYSVAL_TEXTURE_SIZE_TABLE、PAN_SYSVAL_TEXTURE_SAMPLES_TABLE）。
 *
 * 用例：
 *   1. 常量下标的 txs、query_levels、texture_samples 仍落到按槽号的单格系统值
 *      （TEXTURE_SIZE、TEXTURE_SAMPLES），不读表；
 *   2. 带动态偏移的三种查询各落到表系统值，id 只带维度与是否数组，原指令的用点
 *      换成 load_global_constant 与越界置 0 的 bcsel；
 *   3. 同一着色器里常量下标与动态下标各一条，两种系统值都在表里；
 *   4. 降低后的着色器照驱动的次序编过 v10，二进制非空。
 * 维度取 D3D 资源的几种：二维、二维数组（立方体资源上建成二维数组的视图也是
 * 这一种）、三维、立方体数组。
 * 文档：D11-SM5-T2N
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_nir.h"

/* 开发板的设备：Mali-G610，Valhall v10。 */
#define TEST_ARCH   10
#define TEST_GPU_ID 0xa8670000u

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

struct query_desc {
   const char *name;
   nir_texop op;
   enum glsl_sampler_dim dim;
   bool is_array;
   unsigned texture_index;
   bool dynamic;
};

/* 一条查询，结果写进缓冲 0 的开头。dynamic 时动态偏移取缓冲 1 的第一个字。 */
static void
emit_query(nir_builder *b, const struct query_desc *q)
{
   const unsigned nsrc = q->dynamic ? 1 : 0;
   const bool has_lod = q->op == nir_texop_txs;
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, nsrc + has_lod);
   unsigned n = 0;

   tex->op = q->op;
   tex->sampler_dim = q->dim;
   tex->is_array = q->is_array;
   tex->texture_index = q->texture_index;
   tex->dest_type = nir_type_uint32;
   if (q->dynamic) {
      nir_def *off = nir_load_ssbo(b, 1, 32, nir_imm_int(b, 1),
                                   nir_imm_int(b, 0), .align_mul = 4);
      tex->src[n++] = nir_tex_src_for_ssa(nir_tex_src_texture_offset, off);
   }
   if (has_lod)
      tex->src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_int(b, 0));

   const unsigned comps =
      q->op == nir_texop_txs ? nir_tex_instr_dest_size(tex) : 1;
   nir_def_init(&tex->instr, &tex->def, comps, 32);
   nir_builder_instr_insert(b, &tex->instr);
   nir_store_ssbo(b, nir_pad_vector_imm_int(b, &tex->def, 0, 4),
                  nir_imm_int(b, 0), nir_imm_int(b, 0), .write_mask = 0xf,
                  .align_mul = 16);
   BITSET_SET(b->shader->info.textures_used, q->texture_index);
}

static unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op)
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

static bool
has_sysval(const struct panfrost_sysvals *sv, unsigned sysval)
{
   for (unsigned i = 0; i < sv->sysval_count; i++) {
      if (sv->sysvals[i] == sysval)
         return true;
   }
   return false;
}

static unsigned
expected_sysval(const struct query_desc *q)
{
   /* 立方体的尺寸是二维（txs 的结果分量数减去数组层），其余取坐标分量数。 */
   const unsigned dims =
      q->dim == GLSL_SAMPLER_DIM_CUBE
         ? 2
         : glsl_get_sampler_dim_coordinate_components(q->dim);

   if (q->op == nir_texop_texture_samples)
      return q->dynamic ? PAN_SYSVAL(TEXTURE_SAMPLES_TABLE, 0)
                        : PAN_SYSVAL(TEXTURE_SAMPLES, q->texture_index);
   return q->dynamic
             ? PAN_SYSVAL(TEXTURE_SIZE_TABLE,
                          PAN_TXS_SYSVAL_ID(0, dims, q->is_array))
             : PAN_SYSVAL(TEXTURE_SIZE,
                          PAN_TXS_SYSVAL_ID(q->texture_index, dims,
                                            q->is_array));
}

static nir_shader *
build_shader(const nir_shader_compiler_options *options, const char *name,
             const struct query_desc *qs, unsigned nq)
{
   nir_builder b =
      nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options, "%s", name);

   for (unsigned i = 0; i < nq; i++)
      emit_query(&b, &qs[i]);
   b.shader->info.num_ssbos = 2;
   return b.shader;
}

static void
run_case(const nir_shader_compiler_options *options, const char *name,
         const struct query_desc *qs, unsigned nq, bool compile)
{
   nir_shader *s = build_shader(options, name, qs, nq);
   unsigned dynamic = 0;
   struct panfrost_sysvals sysvals;

   for (unsigned i = 0; i < nq; i++)
      dynamic += qs[i].dynamic;

   memset(&sysvals, 0, sizeof(sysvals));
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);
   nir_opt_dce(s);
   nir_validate_shader(s, name);

   for (unsigned i = 0; i < nq; i++) {
      CHECK(has_sysval(&sysvals, expected_sysval(&qs[i])),
            "%s: query %u (%s) sysval 0x%x missing from %u sysval(s)", name, i,
            qs[i].name, expected_sysval(&qs[i]), sysvals.sysval_count);
   }

   unsigned tex_left = 0;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block)
            tex_left += instr->type == nir_instr_type_tex;
      }
   }
   CHECK(tex_left == 0, "%s: %u texture queries left after the lowering",
         name, tex_left);
   CHECK(count_intrinsic(s, nir_intrinsic_load_global_constant) == dynamic,
         "%s: %u table loads, want %u", name,
         count_intrinsic(s, nir_intrinsic_load_global_constant), dynamic);

   if (compile && !failures) {
      struct pan_compile_inputs inputs = {
         .gpu_id = TEST_GPU_ID,
         .gpu_variant = 0,
         .pushable_ubos = BITFIELD_BIT(0) | BITFIELD_BIT(PAN_UBO_SYSVALS),
      };

      pan_preprocess_nir(s, TEST_GPU_ID);
      pan_postprocess_nir(s, TEST_GPU_ID);
      panfrost_nir_lower_res_indices(s, &inputs);
      pan_nir_lower_texture_late(s, inputs.gpu_id);

      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      struct pan_shader_info info;
      memset(&info, 0, sizeof(info));
      pan_shader_compile(s, &inputs, &binary, &info);
      CHECK(binary.size > 0, "%s: empty panfrost binary", name);
      util_dynarray_fini(&binary);
   }

   ralloc_free(s);
}

int
main(void)
{
   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(TEST_ARCH);

   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   static const struct query_desc constant[] = {
      {"txs 2d t3", nir_texop_txs, GLSL_SAMPLER_DIM_2D, false, 3, false},
      {"levels 2d t3", nir_texop_query_levels, GLSL_SAMPLER_DIM_2D, false, 3,
       false},
      {"samples ms t5", nir_texop_texture_samples, GLSL_SAMPLER_DIM_MS, false,
       5, false},
   };
   static const struct query_desc dynamic[] = {
      {"txs 2d t[r+2]", nir_texop_txs, GLSL_SAMPLER_DIM_2D, false, 2, true},
      {"txs 2darray t[r+0]", nir_texop_txs, GLSL_SAMPLER_DIM_2D, true, 0, true},
      {"txs 3d t[r+7]", nir_texop_txs, GLSL_SAMPLER_DIM_3D, false, 7, true},
      {"txs cubearray t[r+1]", nir_texop_txs, GLSL_SAMPLER_DIM_CUBE, true, 1,
       true},
      {"levels 2darray t[r+4]", nir_texop_query_levels, GLSL_SAMPLER_DIM_2D,
       true, 4, true},
      {"samples ms t[r+6]", nir_texop_texture_samples, GLSL_SAMPLER_DIM_MS,
       false, 6, true},
   };

   run_case(options, "constant", constant, ARRAY_SIZE(constant), false);
   for (unsigned i = 0; i < ARRAY_SIZE(dynamic); i++)
      run_case(options, dynamic[i].name, &dynamic[i], 1, false);

   const struct query_desc mixed[] = {constant[0], dynamic[0], dynamic[5]};
   run_case(options, "mixed", mixed, ARRAY_SIZE(mixed), true);

   if (failures) {
      fprintf(stderr, "pan_nir_lower_sysvals_test: %d check(s) failed\n",
              failures);
      return 1;
   }
   return 0;
}
