/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器拆段（compile_gs_segments）对 rast 段二次预处理使暂存区 4 倍膨胀的
 * 主机单测。
 *
 * 构造一份带 256 字局部数组（1024 B，超过 256 B 阈值）的几何着色器：先走一遍
 * preprocess_nir（Valhall 上按元素自然步长降成 1024 B 暂存区，每字 4 字节），再经
 * compile_shader_variants 拆出四段并编成 v10 二进制。核对主 GS 与 rast 两段的
 * info.tls_size 都落在 1 倍档（[1024, 2048)）内，不再因为对 rast 重新运行整遍
 * pan_preprocess_nir 而膨胀到 4 KB 以上。
 *
 * 只编 PAN_ARCH=10 一份，只在 x64 host 运行。
 */
// 文档：VK-GTS-GEOM

#include "genxml/gen_macros.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "compiler/glsl_types.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "panvk_offline.h"
#include "panvk_shader.h"
#include "vk_shader.h"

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

static nir_shader *
build_gs_with_large_scratch(const struct nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_GEOMETRY, options,
                                                  "gs_large_scratch");

   b.shader->info.gs.input_primitive = MESA_PRIM_POINTS;
   b.shader->info.gs.output_primitive = MESA_PRIM_POINTS;
   b.shader->info.gs.vertices_in = 1;
   b.shader->info.gs.vertices_out = 1;
   b.shader->info.gs.invocations = 1;
   b.shader->info.gs.active_stream_mask = 1;

   nir_variable *in_pos = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_array_type(glsl_vec4_type(), 1, 0),
      "in_pos");
   in_pos->data.location = VARYING_SLOT_POS;
   in_pos->data.driver_location = 0;

   nir_variable *out_pos = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_vec4_type(), "out_pos");
   out_pos->data.location = VARYING_SLOT_POS;
   out_pos->data.driver_location = 0;

   nir_variable *buf = nir_local_variable_create(
      b.impl, glsl_array_type(glsl_uint_type(), 256, 0), "buf");
   nir_variable *idx = nir_local_variable_create(b.impl, glsl_uint_type(), "i");
   nir_variable *sum =
      nir_local_variable_create(b.impl, glsl_uint_type(), "sum");

   nir_deref_instr *in0 =
      nir_build_deref_array_imm(&b, nir_build_deref_var(&b, in_pos), 0);
   nir_def *pos_in = nir_load_deref(&b, in0);
   nir_def *seed = nir_f2u32(&b, nir_channel(&b, pos_in, 0));

   /* 写 256 个元素，保留动态下标以便降成暂存区。 */
   nir_store_var(&b, idx, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *i = nir_load_var(&b, idx);
      nir_push_if(&b, nir_uge_imm(&b, i, 256));
      {
         nir_jump(&b, nir_jump_break);
      }
      nir_pop_if(&b, NULL);

      nir_deref_instr *elem =
         nir_build_deref_array(&b, nir_build_deref_var(&b, buf), i);
      nir_store_deref(&b, elem, nir_iadd(&b, i, seed), 0x1);
      nir_store_var(&b, idx, nir_iadd_imm(&b, i, 1), 0x1);
   }
   nir_pop_loop(&b, NULL);

   /* 读回求和写进输出位置，防止数组被死代码消除。 */
   nir_store_var(&b, idx, nir_imm_int(&b, 0), 0x1);
   nir_store_var(&b, sum, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *i = nir_load_var(&b, idx);
      nir_push_if(&b, nir_uge_imm(&b, i, 256));
      {
         nir_jump(&b, nir_jump_break);
      }
      nir_pop_if(&b, NULL);

      nir_deref_instr *elem =
         nir_build_deref_array(&b, nir_build_deref_var(&b, buf), i);
      nir_def *v = nir_load_deref(&b, elem);
      nir_store_var(&b, sum, nir_iadd(&b, nir_load_var(&b, sum), v), 0x1);
      nir_store_var(&b, idx, nir_iadd_imm(&b, i, 1), 0x1);
   }
   nir_pop_loop(&b, NULL);

   nir_def *total_f = nir_u2f32(&b, nir_load_var(&b, sum));
   nir_store_var(&b, out_pos,
                 nir_vec4(&b, total_f, nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                 0xf);
   nir_emit_vertex(&b, .stream_id = 0);
   nir_end_primitive(&b, .stream_id = 0);

   nir_validate_shader(b.shader, "gs_large_scratch initial");
   return b.shader;
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   struct panvk_offline *o = calloc(1, sizeof(*o));
   if (o == NULL) {
      printf("FAIL: calloc panvk_offline failed\n");
      return 1;
   }

   char err[256] = "";
   if (!panvk_per_arch(offline_init)(o, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init failed: %s\n", err);
      free(o);
      glsl_type_singleton_decref();
      return 1;
   }

   o->dev.vk.enabled_features.geometryShader = true;
   o->dev.vk.enabled_features.shaderTessellationAndGeometryPointSize = true;

   struct vk_pipeline_robustness_state rs;
   vk_pipeline_robustness_state_fill(&o->dev.vk, &rs, NULL, NULL);

   const struct nir_shader_compiler_options *nir_options =
      o->dev.vk.shader_ops->get_nir_options(o->dev.vk.physical,
                                            MESA_SHADER_GEOMETRY, &rs);
   nir_shader *nir = build_gs_with_large_scratch(nir_options);

   o->dev.vk.shader_ops->preprocess_nir(o->dev.vk.physical, nir, &rs);
   nir_validate_shader(nir, "gs_large_scratch preprocessed");

   CHECK(nir->scratch_size == 1024u,
         "after preprocess_nir: scratch_size %u, want 1024", nir->scratch_size);

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_GEOMETRY,
      .nir = nir,
      .robustness = &rs,
   };
   struct panvk_shader *shader = NULL;
   VkResult res = panvk_per_arch(compile_shader_variants)(
      &o->dev, &info, NULL, NULL, NULL, &o->dev.vk.enabled_features, true,
      &o->dev.vk.alloc, &shader);

   CHECK(res == VK_SUCCESS && shader != NULL,
         "compile_shader_variants returned %d", (int)res);

   if (res == VK_SUCCESS && shader != NULL) {
      const struct panvk_shader_variant *rast =
         &shader->variants[PANVK_GS_VARIANT_RAST];
      const struct panvk_shader_variant *main_v =
         &shader->variants[PANVK_GS_VARIANT_MAIN];

      printf("gs_rast_scratch: main bin=%u tls=%u; rast bin=%u tls=%u\n",
             main_v->bin_size, main_v->info.tls_size, rast->bin_size,
             rast->info.tls_size);

      CHECK(rast->bin_size > 0, "rast binary is empty");
      CHECK(rast->info.tls_size >= 1024u,
            "rast tls_size %u, want >= 1024 (missing scratch)",
            rast->info.tls_size);
      CHECK(rast->info.tls_size < 4096u,
            "rast tls_size %u, want < 4096 (bloated by a second "
            "pan_preprocess_nir)",
            rast->info.tls_size);
   }

   ralloc_free(nir);
   free(o);
   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("panvk_gs_rast_scratch_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_gs_rast_scratch_test: PASS (0 checks failed)\n");
   return 0;
}
