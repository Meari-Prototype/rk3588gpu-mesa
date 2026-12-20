/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 着色器缓存键与已启用特性的单测。
 *
 * 运行时把驱动的 hash_state 结果并入管线缓存的键。编译结果依赖设备已启用的部分
 * 特性（varying 槽位布局、变体个数、插入的指令），这些特性不同的两个设备不能得到
 * 相同的键。本测经离线设备调用驱动注册的 hash_state（不另写一份散列），核对：
 *   1. 两组特性完全相同时键相同；
 *   2. 影响编译的每一项特性单独打开时，键都与全部关闭时不同；
 *   3. 不影响编译的特性（各举几项）单独打开时，键与全部关闭时相同；
 *   4. 两组真实的特性组合得到不同的键：全部关闭（vkcube 建设备时
 *      pEnabledFeatures 为 NULL）与物理设备支持的全部特性（一致性测试的缺省设备
 *      打开支持的全部特性；取值由驱动填物理设备的同一个函数给出）。
 *   5. 核心配置：最大着色核号不同的两种 shader_present 得到不同的键，最大核号相同
 *      的两种得到相同的键（编译只内联最大核号）。
 *   6. 调试开关：PANVK_DEBUG 含 polygon_mode_positions 时键不同；不影响编译的
 *      PANVK_DEBUG 位（trace、nir）不改变键。RK_GS_XFB_TRACE 在进程内只读一次，
 *      meson 另以 RK_GS_XFB_TRACE=1 登记一次本测：两次运行都核对键里带的是本进程
 *      的取值，且与取反时的键不同。
 *   7. 驱动的特性表与本测按编译路径逐项列的特性相同（名字与偏移）。
 *   8. 子组阶段位：物理设备报告的 subgroupSupportedStages 决定顶点与域着色器
 *      是否为子组运算多编软件变体，它是编译环境的一项，经编译环境进键。几何链
 *      可用时的 0x3f 与不可用时的 0x30 两种取值得到不同的键，同一取值两次得到
 *      相同的键；编译环境里阶段位落在自己的字节上。
 * 第 1～6 项与第 8 项分别在 state 为 NULL（计算管线与着色器对象的调用方式）与带渲染通道
 * 状态（图形管线的调用方式）两种调用下核对。
 */
// 文档：UMC-CC-COMP

#include "genxml/gen_macros.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_offline.h"
#include "panvk_rt_tuning.h"
#include "panvk_shader_compile_env.h"
#include "vk_graphics_state.h"

static struct panvk_offline *offline;
static int failures;

#define FEATURE(name) { #name, offsetof(struct vk_features, name) }

struct feature_ref {
   const char *name;
   size_t offset;
};

/* 编译路径读取的特性，逐项取自 panvk_vX_shader.c 的 compile_shader_variants 与
 * panvk_vX_nir_lower_descriptors.c。 */
static const struct feature_ref compile_features[] = {
   FEATURE(multiViewport),
   FEATURE(shaderClipDistance),
   FEATURE(shaderCullDistance),
   FEATURE(fillModeNonSolid),
   FEATURE(vertexPipelineStoresAndAtomics),
   FEATURE(geometryShader),
   FEATURE(pipelineStatisticsQuery),
   FEATURE(nullDescriptor),
};

/* 编译路径不读的特性 */
static const struct feature_ref other_features[] = {
   FEATURE(samplerAnisotropy),
   FEATURE(robustBufferAccess),
   FEATURE(tessellationShader),
   FEATURE(depthClamp),
};

static void
set_feature(struct vk_features *f, size_t offset, bool v)
{
   *(bool *)((char *)f + offset) = v;
}

static void
key(const struct vk_features *f, bool with_state, blake3_hash out)
{
   struct vk_render_pass_state rp = {0};
   struct vk_graphics_pipeline_state gs = {0};
   gs.rp = &rp;

   offline->dev.vk.shader_ops->hash_state(
      &offline->pdev.vk, with_state ? &gs : NULL, f,
      with_state ? VK_SHADER_STAGE_ALL_GRAPHICS : VK_SHADER_STAGE_COMPUTE_BIT,
      out);
}

static void
expect(bool cond, const char *what, const char *name, bool with_state)
{
   if (!cond) {
      fprintf(stderr, "FAIL: %s: %s (state=%s)\n", what, name,
              with_state ? "graphics" : "NULL");
      failures++;
   }
}

static void
run(bool with_state)
{
   struct vk_features none, none2;
   memset(&none, 0, sizeof(none));
   memset(&none2, 0, sizeof(none2));

   blake3_hash k_none, k_other;
   key(&none, with_state, k_none);
   key(&none2, with_state, k_other);
   expect(memcmp(k_none, k_other, sizeof(k_none)) == 0,
          "equal feature sets give different keys", "all off", with_state);

   const struct vk_features *supported = &offline->pdev.vk.supported_features;
   blake3_hash k_sup, k_sup2;
   struct vk_features sup_copy = *supported;
   key(supported, with_state, k_sup);
   key(&sup_copy, with_state, k_sup2);
   expect(memcmp(k_sup, k_sup2, sizeof(k_sup)) == 0,
          "equal feature sets give different keys", "supported", with_state);
   expect(memcmp(k_none, k_sup, sizeof(k_none)) != 0,
          "different feature sets give the same key", "off vs supported",
          with_state);

   for (unsigned i = 0; i < ARRAY_SIZE(compile_features); i++) {
      struct vk_features f;
      memset(&f, 0, sizeof(f));
      set_feature(&f, compile_features[i].offset, true);
      blake3_hash k;
      key(&f, with_state, k);
      expect(memcmp(k, k_none, sizeof(k)) != 0,
             "compile-affecting feature not in key", compile_features[i].name,
             with_state);

      /* 从支持的全部特性里单独关掉这一项，键同样要变 */
      struct vk_features g = *supported;
      set_feature(&g, compile_features[i].offset, false);
      key(&g, with_state, k);
      if (*(const bool *)((const char *)supported +
                          compile_features[i].offset)) {
         expect(memcmp(k, k_sup, sizeof(k)) != 0,
                "compile-affecting feature not in key (from supported)",
                compile_features[i].name, with_state);
      }
   }

   for (unsigned i = 0; i < ARRAY_SIZE(other_features); i++) {
      struct vk_features f;
      memset(&f, 0, sizeof(f));
      set_feature(&f, other_features[i].offset, true);
      blake3_hash k;
      key(&f, with_state, k);
      expect(memcmp(k, k_none, sizeof(k)) == 0,
             "feature that does not affect compilation changes the key",
             other_features[i].name, with_state);
   }

   /* 核心配置。开发板的 0x50005（核 0、2、16、18，开发板实测）最大核号 18；
    * 0x40001（核 0、18）最大核号同为 18，编出的二进制相同，键也相同；
    * 0x5（核 0、2）与 0xf（核 0～3）最大核号是 2 与 3，键不同。后三种是设想的
    * 核心配置。 */
   {
      static const struct {
         uint64_t present;
         bool same_as_board;
         const char *what;
      } cores[] = {
         {0x40001ull, true, "shader_present 0x40001 (max core 18)"},
         {0x5ull, false, "shader_present 0x5 (max core 2)"},
         {0xfull, false, "shader_present 0xf (max core 3)"},
      };
      const uint64_t board = offline->kmod_dev.props.shader_present;

      for (unsigned i = 0; i < ARRAY_SIZE(cores); i++) {
         blake3_hash k;

         offline->kmod_dev.props.shader_present = cores[i].present;
         key(&none, with_state, k);
         offline->kmod_dev.props.shader_present = board;
         expect((memcmp(k, k_none, sizeof(k)) == 0) == cores[i].same_as_board,
                cores[i].same_as_board
                   ? "same max core number gives a different key"
                   : "different max core number gives the same key",
                cores[i].what, with_state);
      }
   }

   /* PANVK_DEBUG 的位：polygon_mode_positions 改变多边形模式几何着色器的
    * 光栅化段，键要变；trace 与 nir 只影响日志与转储，键不变。 */
   {
      static const struct {
         uint64_t bit;
         bool changes_key;
         const char *what;
      } bits[] = {
         {PANVK_DEBUG_POLYGON_MODE_POSITIONS, true,
          "PANVK_DEBUG=polygon_mode_positions"},
         {PANVK_DEBUG_TRACE, false, "PANVK_DEBUG=trace"},
         {PANVK_DEBUG_NIR, false, "PANVK_DEBUG=nir"},
      };
      const uint64_t saved = panvk_debug;

      for (unsigned i = 0; i < ARRAY_SIZE(bits); i++) {
         blake3_hash k;

         panvk_debug = saved | bits[i].bit;
         key(&none, with_state, k);
         panvk_debug = saved;
         expect((memcmp(k, k_none, sizeof(k)) != 0) == bits[i].changes_key,
                bits[i].changes_key
                   ? "compile-affecting debug switch not in key"
                   : "debug switch that does not affect compilation changes "
                     "the key",
                bits[i].what, with_state);
      }
   }

   /* 子组阶段位。0x3f 是几何链可用时（v10 且 RK_VK_GS 不为 0）报告的片元、
    * 计算与顶点、外壳、域、几何；0x30 是几何链不可用时只报的片元与计算。离线
    * 设备的取值随本进程的 RK_VK_GS，测完恢复。 */
   {
      const VkShaderStageFlags gs_on =
         VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT |
         VK_SHADER_STAGE_VERTEX_BIT |
         VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
         VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
         VK_SHADER_STAGE_GEOMETRY_BIT;
      const VkShaderStageFlags gs_off =
         VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
      VkShaderStageFlags *stages =
         &offline->pdev.vk.properties.subgroupSupportedStages;
      const VkShaderStageFlags saved = *stages;
      blake3_hash k_on, k_on2, k_off, k_off2;

      *stages = gs_on;
      key(&none, with_state, k_on);
      key(&none, with_state, k_on2);
      *stages = gs_off;
      key(&none, with_state, k_off);
      key(&none, with_state, k_off2);
      *stages = saved;

      expect(memcmp(k_on, k_on2, sizeof(k_on)) == 0 &&
                memcmp(k_off, k_off2, sizeof(k_off)) == 0,
             "equal subgroupSupportedStages give different keys",
             "subgroupSupportedStages 0x3f, 0x30", with_state);
      expect(memcmp(k_on, k_off, sizeof(k_on)) != 0,
             "subgroupSupportedStages not in key",
             "subgroupSupportedStages 0x3f vs 0x30", with_state);
   }
}

/* 编译环境的散列，与 hash_state 在 state 为 NULL 时的计算相同 */
static void
env_digest(const struct panvk_shader_compile_env *env, blake3_hash out)
{
   struct mesa_blake3 ctx;

   _mesa_blake3_init(&ctx);
   panvk_shader_compile_env_hash(&ctx, env);
   _mesa_blake3_final(&ctx, out);
}

/* RK_GS_XFB_TRACE 在进程内只读一次，不能在同一进程里切换。state 为 NULL 时
 * hash_state 的结果就是编译环境的散列：按本进程的开关取值填编译环境，键必须与
 * 它相同，并与开关取反时不同。meson 以 RK_GS_XFB_TRACE=1 另运行一次本测，两种
 * 取值各核对一遍。光线追踪调优三项同样按本进程的取值填（驱动的
 * panvk_shader_get_compile_env 的填法）：光追管线的遍历栈缺省是共享栈，不是 0。 */
static void
run_xfb_trace(void)
{
   const bool xfb = panvk_gs_xfb_trace_enabled();
   const struct panvk_rt_tuning *tuning = panvk_rt_tuning_get();
   const struct vk_features *supported = &offline->pdev.vk.supported_features;
   const struct vk_features *sets[2] = {NULL, supported};
   const char *names[2] = {"all off", "supported"};
   const uint32_t subgroup_stages =
      offline->pdev.vk.properties.subgroupSupportedStages;

   printf("RK_GS_XFB_TRACE in this process: %s\n", xfb ? "on" : "off");

   for (unsigned s = 0; s < 2; s++) {
      struct panvk_shader_compile_env env;
      blake3_hash got, want, flipped;
      struct vk_features none;

      memset(&none, 0, sizeof(none));
      panvk_shader_compile_env_init_rt(
         &env, sets[s] ? sets[s] : &none,
         offline->kmod_dev.props.shader_present, xfb, false, subgroup_stages,
         tuning->stack_pipeline, tuning->stack_ray_query,
         panvk_rt_tuning_swizzle_box16_byte(tuning));
      env_digest(&env, want);
      env.gs_xfb_trace = !xfb;
      env_digest(&env, flipped);

      key(sets[s] ? sets[s] : &none, false, got);
      expect(memcmp(got, want, sizeof(got)) == 0,
             "the key is not the hash of the compile environment with this "
             "process's RK_GS_XFB_TRACE",
             names[s], false);
      expect(memcmp(got, flipped, sizeof(got)) != 0,
             "RK_GS_XFB_TRACE not in key", names[s], false);
   }
}

/* 编译环境的填法：每项特性落在自己的字节上；核号是 shader_present 的最高位号；
 * 两个开关与子组阶段位各一个字节。驱动的特性表与本测的 compile_features 逐项
 * 相同。 */
static void
run_env_init(void)
{
   struct panvk_shader_compile_env env;
   uint8_t bytes[PANVK_SHADER_COMPILE_ENV_SIZE];
   struct vk_features f;

   expect(ARRAY_SIZE(compile_features) == PANVK_COMPILE_FEATURE_COUNT,
          "the driver's feature table and this test list different counts",
          "feature table", false);
   for (unsigned i = 0; i < ARRAY_SIZE(compile_features) &&
                        i < PANVK_COMPILE_FEATURE_COUNT;
        i++) {
      const struct panvk_compile_feature *d = panvk_compile_feature_at(i);

      expect(strcmp(d->name, compile_features[i].name) == 0 &&
                d->offset == compile_features[i].offset,
             "the driver's feature table differs from the compile path",
             compile_features[i].name, false);

      memset(&f, 0, sizeof(f));
      set_feature(&f, compile_features[i].offset, true);
      panvk_shader_compile_env_init(&env, &f, 0x50005ull, false, false, 0);
      panvk_shader_compile_env_to_bytes(&env, bytes);
      for (unsigned b = 0; b < PANVK_SHADER_COMPILE_ENV_SIZE; b++) {
         const uint8_t want = b == i ? 1 : b == PANVK_COMPILE_FEATURE_COUNT ? 18 : 0;

         expect(bytes[b] == want, "compile environment byte has a wrong value",
                compile_features[i].name, false);
      }
   }

   static const struct {
      uint64_t present;
      uint8_t max_id;
   } cores[] = {
      {0x50005ull, 18}, {0x40001ull, 18}, {0x5ull, 2}, {0xfull, 3},
      {0x1ull, 0}, {0x8000000000000000ull, 63},
   };
   for (unsigned i = 0; i < ARRAY_SIZE(cores); i++) {
      char what[64];

      snprintf(what, sizeof(what), "shader_present 0x%llx",
               (unsigned long long)cores[i].present);
      panvk_shader_compile_env_init(&env, NULL, cores[i].present, false, false,
                                    0);
      expect(env.core_max_id == cores[i].max_id,
             "core_max_id is not the highest bit of shader_present", what,
             false);
   }

   panvk_shader_compile_env_init(&env, NULL, 0x50005ull, true, false, 0);
   panvk_shader_compile_env_to_bytes(&env, bytes);
   expect(bytes[PANVK_COMPILE_FEATURE_COUNT + 1] == 1 &&
             bytes[PANVK_COMPILE_FEATURE_COUNT + 2] == 0 &&
             bytes[PANVK_COMPILE_FEATURE_COUNT + 3] == 0,
          "RK_GS_XFB_TRACE is not in its byte", "gs_xfb_trace", false);
   panvk_shader_compile_env_init(&env, NULL, 0x50005ull, false, true, 0);
   panvk_shader_compile_env_to_bytes(&env, bytes);
   expect(bytes[PANVK_COMPILE_FEATURE_COUNT + 1] == 0 &&
             bytes[PANVK_COMPILE_FEATURE_COUNT + 2] == 1 &&
             bytes[PANVK_COMPILE_FEATURE_COUNT + 3] == 0,
          "polygon_mode_positions is not in its byte",
          "polygon_mode_positions", false);

   /* 子组阶段位按属性表的条件取三种值：0x3f（几何链可用）、0x30（几何链不可用）、
    * 0xbf（几何链可用且 RK_VK_MESH=1）。每种取值原样落在最后一个字节上，其余
    * 字节不变。 */
   static const uint32_t stage_values[] = {0x3f, 0x30, 0xbf};
   for (unsigned i = 0; i < ARRAY_SIZE(stage_values); i++) {
      char what[64];

      snprintf(what, sizeof(what), "subgroupSupportedStages 0x%x",
               stage_values[i]);
      panvk_shader_compile_env_init(&env, NULL, 0x50005ull, false, false,
                                    stage_values[i]);
      panvk_shader_compile_env_to_bytes(&env, bytes);
      for (unsigned b = 0; b < PANVK_SHADER_COMPILE_ENV_SIZE; b++) {
         const uint8_t want = b == PANVK_COMPILE_FEATURE_COUNT     ? 18
                              : b == PANVK_COMPILE_FEATURE_COUNT + 3
                                 ? (uint8_t)stage_values[i]
                                 : 0;

         expect(bytes[b] == want, "compile environment byte has a wrong value",
                what, false);
      }
   }
}

int
main(void)
{
   char err[256] = "";

   glsl_type_singleton_init_or_ref();

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      fprintf(stderr, "offline_init failed: %s\n", err);
      free(offline);
      glsl_type_singleton_decref();
      return 1;
   }

   /* 打印物理设备对影响编译的各项特性的支持情况。不支持的一项在"从支持的全部
    * 特性里单独关掉"的核对中跳过。 */
   const struct vk_features *sup = &offline->pdev.vk.supported_features;
   printf("supported: multiViewport=%d shaderClipDistance=%d "
          "shaderCullDistance=%d fillModeNonSolid=%d "
          "vertexPipelineStoresAndAtomics=%d geometryShader=%d "
          "pipelineStatisticsQuery=%d nullDescriptor=%d\n",
          sup->multiViewport, sup->shaderClipDistance, sup->shaderCullDistance,
          sup->fillModeNonSolid, sup->vertexPipelineStoresAndAtomics,
          sup->geometryShader, sup->pipelineStatisticsQuery,
          sup->nullDescriptor);

   run(false);
   run(true);
   run_xfb_trace();
   run_env_init();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_shader_cache_key: all checks passed\n");
   return failures ? 1 : 0;
}
