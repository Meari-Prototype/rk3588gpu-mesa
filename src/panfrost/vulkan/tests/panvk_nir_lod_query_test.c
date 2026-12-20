/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * OpImageQueryLod 分量 0 钳位算式（panvk_nir_lod_query.h）的主机单测。
 *
 * 采样器描述符用 v10 的 genxml 按驱动 panvk_sampler_fill_desc 的同名字段打包，
 * 纹理描述符按 pan_sampled_texture_emit 的 Minimum LOD 字段打包（取第 3 字），
 * λ' 与纹理级数直接给常量；NIR builder 打开逐条常量折叠，算式应折叠成一个常量，
 * 与按 Vulkan 规则算出的期望值逐个比较。描述符降级里读描述符、换下标的部分
 * 依赖设备与描述符集布局，不在这里覆盖，由开发板 d3d12probe 的 sm66_calc_lod 验证。
 */
// 文档：VK-CMD-GFX

#include <float.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "compiler/glsl_types.h"
#include "genxml/gen_macros.h"
#include "panfrost/compiler/pan_compiler.h"

/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "panvk_nir_lod_query.h"
#pragma clang diagnostic pop

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

struct lod_case {
   const char *name;
   enum mali_mipmap_mode mipmap_mode;
   float min_lod;
   float max_lod;
   uint32_t levels;
   float view_min_lod;   /* 纹理描述符的 Minimum LOD（视图空间） */
   float lambda_prime;
   float want;
};

/* 开发板实测：d3d12probe -sm6 的 sm66_calc_lod，7 级纹理，采样器
 * D3D12_FILTER_MIN_MAG_MIP_POINT（mipmap 模式 NEAREST）、MinLOD 0、
 * MaxLOD D3D12_FLOAT32_MAX；三轮的不钳位 LOD 依次为 2、-1、8，
 * 同一位置隐式 LOD 采样取到的级为 2、0、6。 */
static const struct lod_case cases[] = {
   {"board round0", MALI_MIPMAP_MODE_NEAREST, 0.0f, FLT_MAX, 7, 0.0f, 2.0f, 2.0f},
   {"board round1", MALI_MIPMAP_MODE_NEAREST, 0.0f, FLT_MAX, 7, 0.0f, -1.0f, 0.0f},
   {"board round2", MALI_MIPMAP_MODE_NEAREST, 0.0f, FLT_MAX, 7, 0.0f, 8.0f, 6.0f},
   /* LINEAR（硬件的 Trilinear）不取整，只钳位 */
   {"linear frac", MALI_MIPMAP_MODE_TRILINEAR, 0.0f, FLT_MAX, 7, 0.0f, 2.5f, 2.5f},
   {"linear over", MALI_MIPMAP_MODE_TRILINEAR, 0.0f, FLT_MAX, 7, 0.0f, 8.0f, 6.0f},
   /* NEAREST 按 ceil(d' + 0.5) - 1：正好 .5 取低一级 */
   {"nearest half", MALI_MIPMAP_MODE_NEAREST, 0.0f, FLT_MAX, 7, 0.0f, 2.5f, 2.0f},
   {"nearest up", MALI_MIPMAP_MODE_NEAREST, 0.0f, FLT_MAX, 7, 0.0f, 2.75f, 3.0f},
   /* None 只取第 0 级 */
   {"none", MALI_MIPMAP_MODE_NONE, 0.0f, FLT_MAX, 7, 0.0f, 3.0f, 0.0f},
   /* 采样器的 min/max LOD */
   {"sampler min", MALI_MIPMAP_MODE_TRILINEAR, 1.5f, 4.0f, 7, 0.0f, 0.0f, 1.5f},
   {"sampler max", MALI_MIPMAP_MODE_TRILINEAR, 1.5f, 4.0f, 7, 0.0f, 5.0f, 4.0f},
   {"levels below max", MALI_MIPMAP_MODE_TRILINEAR, 1.5f, 4.0f, 3, 0.0f, 5.0f, 2.0f},
   /* VK_LOD_CLAMP_NONE（1000.0）打包时饱和到 31.996，16 级纹理不提前钳。λ' 取 12：
    * 若 13 位定点回绕（1000 * 256 取低 13 位约为 0），结果会钳到 0 而不是 12 */
   {"clamp none", MALI_MIPMAP_MODE_TRILINEAR, 0.0f, 1000.0f, 16, 0.0f, 12.0f, 12.0f},
   /* 单级纹理：任何 λ' 都钳到 0 */
   {"one level", MALI_MIPMAP_MODE_TRILINEAR, 0.0f, FLT_MAX, 1, 0.0f, 3.0f, 0.0f},
   /* 视图的最小 LOD（D3D12 SRV 的 ResourceMinLODClamp 经
    * VkImageViewMinLodCreateInfoEXT 写进纹理描述符）：7 级、视图下限 2.5，
    * λ' = 1。LINEAR 取 max(clamp(1, 0, 6), 2.5) = 2.5；NEAREST 先取大再取整，
    * nearest(2.5) = ceil(3.0) - 1 = 2 */
   {"view min linear", MALI_MIPMAP_MODE_TRILINEAR, 0.0f, FLT_MAX, 7, 2.5f, 1.0f, 2.5f},
   {"view min nearest", MALI_MIPMAP_MODE_NEAREST, 0.0f, FLT_MAX, 7, 2.5f, 1.0f, 2.0f},
   /* λ' 高于视图下限时下限不起作用 */
   {"view min below", MALI_MIPMAP_MODE_TRILINEAR, 0.0f, FLT_MAX, 7, 2.5f, 4.25f, 4.25f},
};

static bool
run_case(const struct lod_case *c)
{
   struct mali_sampler_packed desc;
   pan_pack(&desc, SAMPLER, cfg) {
      cfg.mipmap_mode = c->mipmap_mode;
      cfg.minimum_lod = c->min_lod;
      cfg.maximum_lod = c->max_lod;
   }

   struct mali_texture_packed tex;
   pan_pack(&tex, TEXTURE, cfg) {
      /* 尺寸字段带 minus(1) 修饰，打包要求不小于 1；本测只读第 3 字 */
      cfg.width = 1;
      cfg.height = 1;
      cfg.levels = c->levels;
      cfg.minimum_lod = c->view_min_lod;
      cfg.maximum_lod = c->levels - 1;
   }

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "lod_query_test");
   b.constant_fold_alu = true;

   nir_def *lod = panvk_nir_lod_query_clamped(
      &b, nir_imm_float(&b, c->lambda_prime), nir_imm_int(&b, desc.opaque[0]),
      nir_imm_int(&b, desc.opaque[1]), nir_imm_int(&b, c->levels),
      nir_imm_int(&b, tex.opaque[3]));

   bool ok;
   if (!nir_src_is_const(nir_src_for_ssa(lod))) {
      printf("FAIL %s: result did not fold to a constant\n", c->name);
      ok = false;
   } else {
      float got = nir_src_as_float(nir_src_for_ssa(lod));
      ok = got == c->want;
      printf("%s %s: lambda'=%g levels=%u got=%g want=%g\n",
             ok ? "ok" : "FAIL", c->name, c->lambda_prime, c->levels, got,
             c->want);
   }

   ralloc_free(b.shader);
   return ok;
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   unsigned failures = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (!run_case(&cases[i]))
         failures++;
   }

   glsl_type_singleton_decref();

   printf("RESULT %s (%u failure(s))\n", failures ? "FAIL" : "pass", failures);
   return failures ? 1 : 0;
}
