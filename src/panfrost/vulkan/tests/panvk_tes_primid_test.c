/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 域着色器单独编译时补丁号输出的单测（着色器对象 VK_EXT_shader_object 的写法）。
 *
 * 细分之后、绘制时没有几何段，片元段读到的 gl_PrimitiveID 由 tiler 从域着色器硬件
 * 变体写的 VARYING_SLOT_PRIMITIVE_ID 装入。着色器对象单独编一个域着色器时同一批里
 * 没有片元段，nextStage 可以同时含 GEOMETRY 与 FRAGMENT：绘制时可能接几何段（用
 * 软件变体，补丁号由 poly 写给几何段），也可能直接接片元段（用硬件变体，补丁号要
 * 硬件变体自己写）。
 *
 * 编译走驱动的 compile_shader_variants：批量入口 compile_shaders 对单独一段的
 * 编译就是调它再上传（片元段读不读图元号传 NULL、info.next_stage 由它按
 * next_stage_mask 置）。上传要设备内存，离线设备没有，所以不经批量入口。
 *
 * 用例：vkgeom 的 tess_tri.tese 经离线设备（开发板的 GPU 参数）转成 NIR，按
 * nextStage 的四种取值单独编译：
 *   - FRAGMENT：硬件变体写 PRIMITIVE_ID；不编软件变体；
 *   - GEOMETRY | FRAGMENT：硬件变体写；编软件变体；
 *   - GEOMETRY：硬件变体不写（绘制时一定接几何段）；编软件变体；
 *   - 0（后面没有阶段）：硬件变体写；不编软件变体。
 * 编了软件变体的两种，软件变体的 outputs_written 含 PRIMITIVE_ID，两种的软件
 * 变体二进制逐字节相同：补丁号只由 poly 写一条（poly 一侧恰好一条的核对在
 * panvk_nir_lower_poly_test 的 test_tes_primid_sw），GEOMETRY | FRAGMENT 时驱动
 * 不再给软件变体多补一条。GEOMETRY | FRAGMENT 的硬件变体二进制与 FRAGMENT 时
 * 逐字节相同：两种都直接接片元段，硬件变体的写法相同。
 */
// 文档：VK-GTS-TESS

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "panvk_offline.h"
#include "panvk_shader.h"

#include "poly_shaders/tess_tri_spv.h"

static struct panvk_offline *offline;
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

/* 一次编译留下的结果：两个变体的字节数、散列与 outputs_written。 */
struct tes_result {
   bool ok;
   uint32_t hw_size, sw_size;
   uint64_t hw_hash, sw_hash;
   uint64_t hw_outputs, sw_outputs;
};

static uint64_t
variant_hash(const struct panvk_shader_variant *v)
{
   const uint8_t *p = v->bin_ptr;
   uint64_t h = 0xcbf29ce484222325ull;

   for (uint32_t i = 0; p != NULL && i < v->bin_size; i++) {
      h ^= p[i];
      h *= 0x100000001b3ull;
   }
   return h;
}

static struct tes_result
compile_tes(const char *name, VkShaderStageFlags next_stage_mask)
{
   const VkShaderModuleCreateInfo module_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(tess_tri_spv),
      .pCode = tess_tri_spv,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = &module_info,
      .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
      .pName = "main",
   };
   struct tes_result r = {0};
   struct vk_pipeline_robustness_state rs;
   struct panvk_shader *shader = NULL;
   nir_shader *nir = NULL;

   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      offline, &stage_info, NULL, &rs, NULL, NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL, "%s: spirv to nir: VkResult %d",
         name, result);
   if (result != VK_SUCCESS || nir == NULL)
      return r;

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_TESS_EVAL,
      .next_stage_mask = next_stage_mask,
      .nir = nir,
      .robustness = &rs,
   };
   result = panvk_per_arch(compile_shader_variants)(
      &offline->dev, &info, NULL, NULL, NULL,
      &offline->dev.vk.enabled_features, false, &offline->dev.vk.alloc,
      &shader);
   ralloc_free(nir);
   CHECK(result == VK_SUCCESS && shader != NULL, "%s: compile: VkResult %d",
         name, result);
   if (result != VK_SUCCESS || shader == NULL)
      return r;

   const struct panvk_shader_variant *hw =
      &shader->variants[PANVK_TES_VARIANT_HW];
   const struct panvk_shader_variant *sw =
      &shader->variants[PANVK_TES_VARIANT_SW];

   r.ok = true;
   r.hw_size = hw->bin_size;
   r.sw_size = sw->bin_size;
   r.hw_hash = variant_hash(hw);
   r.sw_hash = variant_hash(sw);
   r.hw_outputs = hw->info.outputs_written;
   r.sw_outputs = sw->info.outputs_written;

   /* 二进制的字节数与散列：两种 nextStage 下同一个变体二进制相同与否，看这一行
    * 就能判断，不必另行转储。 */
   printf("info %s: hardware %u bytes fnv1a 0x%016" PRIx64
          " outputs 0x%016" PRIx64 ", software %u bytes fnv1a 0x%016" PRIx64
          " outputs 0x%016" PRIx64 "\n",
          name, r.hw_size, r.hw_hash, r.hw_outputs, r.sw_size, r.sw_hash,
          r.sw_outputs);

   /* 离线设备没有设备内存，着色器只占主机内存；销毁只释放主机内存 */
   shader->vk.ops->destroy(&offline->dev.vk, &shader->vk,
                           &offline->dev.vk.alloc);
   return r;
}

static void
check_variants(const char *name, const struct tes_result *r,
               bool want_hw_primid, bool want_sw)
{
   if (!r->ok)
      return;

   const bool hw_primid = (r->hw_outputs & VARYING_BIT_PRIMITIVE_ID) != 0;

   CHECK(r->hw_size > 0, "%s: the hardware variant has an empty binary", name);
   CHECK(hw_primid == want_hw_primid,
         "%s: the hardware variant %s the patch id, want %s", name,
         hw_primid ? "writes" : "does not write",
         want_hw_primid ? "written" : "not written");
   CHECK((r->sw_size > 0) == want_sw,
         "%s: the software variant is %s, want %s", name,
         r->sw_size > 0 ? "compiled" : "not compiled",
         want_sw ? "compiled" : "not compiled");
   if (want_sw)
      CHECK(r->sw_outputs & VARYING_BIT_PRIMITIVE_ID,
            "%s: the software variant does not write the patch id for the "
            "geometry stage",
            name);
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

   const struct tes_result fs =
      compile_tes("next fragment", VK_SHADER_STAGE_FRAGMENT_BIT);
   const struct tes_result gs_fs = compile_tes(
      "next geometry or fragment",
      VK_SHADER_STAGE_GEOMETRY_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
   const struct tes_result gs =
      compile_tes("next geometry", VK_SHADER_STAGE_GEOMETRY_BIT);
   const struct tes_result none = compile_tes("no next stage", 0);

   check_variants("next fragment", &fs, true, false);
   check_variants("next geometry or fragment", &gs_fs, true, true);
   check_variants("next geometry", &gs, false, true);
   check_variants("no next stage", &none, true, false);

   if (gs_fs.ok && gs.ok) {
      CHECK(gs_fs.sw_size == gs.sw_size && gs_fs.sw_hash == gs.sw_hash,
            "next geometry or fragment: the software variant (%u bytes, "
            "0x%016" PRIx64 ") differs from next geometry (%u bytes, 0x%016"
            PRIx64 "): the patch id is written more than once",
            gs_fs.sw_size, gs_fs.sw_hash, gs.sw_size, gs.sw_hash);
   }
   if (gs_fs.ok && fs.ok) {
      CHECK(gs_fs.hw_size == fs.hw_size && gs_fs.hw_hash == fs.hw_hash,
            "next geometry or fragment: the hardware variant (%u bytes, "
            "0x%016" PRIx64 ") differs from next fragment (%u bytes, 0x%016"
            PRIx64 ")",
            gs_fs.hw_size, gs_fs.hw_hash, fs.hw_size, fs.hw_hash);
   }

   free(offline);
   glsl_type_singleton_decref();

   printf("panvk_tes_primid: %s\n",
          failures == 0 ? "all checks passed" : "FAILED");
   return failures == 0 ? 0 : 1;
}
