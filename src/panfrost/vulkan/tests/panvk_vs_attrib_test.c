/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 顶点着色器输入位置到属性号的换算单测。
 *
 * v9 起设备报 maxVertexInputAttributes = 32（MAX_VS_ATTRIBS）。spirv_to_nir 把
 * Vulkan 的 Location n 记成 VERT_ATTRIB_GENERIC0 + n；OpenGL 的 gl_vert_attrib 只列到
 * VERT_ATTRIB_GENERIC15，位置 16～31 换算后落在 VERT_ATTRIB_EDGEFLAG 及其之后。驱动按
 * panvk_shader.h 的 panvk_vs_input_attrib 取属性号，按
 * panvk_vs_input_location_valid 判位置，按 panvk_vs_attribs_mask 取读到的属性掩码。
 *
 * 用例：
 *   1. 纯换算：位置 0、15、16、31 换成属性号 0、15、16、31，掩码只有对应的一位，
 *      位置判为有效；位置 32（VERT_ATTRIB_GENERIC0 + 32）与 VERT_ATTRIB_GENERIC0 之前
 *      的 VERT_ATTRIB_POINT_SIZE 判为无效。位置 0～31 全读时掩码是 0xffffffff。
 *   2. 真实输入：一致性测试 vertex_input.max_attributes.32_attributes 的形状（开发板
 *      实测：位置 0～31 各一个输入，旧驱动在编译时断言位置不超过
 *      VERT_ATTRIB_GENERIC15 而崩溃）与只读位置 0、15、16、31 的着色器，经离线设备
 *      （开发板的 GPU 参数）转成 NIR，核对每个输入变量换出的属性号等于它在 GLSL
 *      里的位置、inputs_read 换出的掩码；再经驱动的 compile_shader_variants 编译，
 *      结果为 VK_SUCCESS（换算前这一步在断言处中止），硬件变体的二进制非空。
 */
// 文档：VK-CMD-GFX

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "panvk_offline.h"
#include "panvk_shader.h"

#include "poly_shaders/vs_attrib32_spv.h"
#include "poly_shaders/vs_attrib_sparse_spv.h"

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

static void
test_pure_mapping(void)
{
   static const unsigned positions[] = {0, 15, 16, 31};

   CHECK(MAX_VS_ATTRIBS == 32, "MAX_VS_ATTRIBS is %u, want 32 on v10",
         (unsigned)MAX_VS_ATTRIBS);

   for (unsigned i = 0; i < ARRAY_SIZE(positions); i++) {
      const unsigned pos = positions[i];
      const unsigned location = VERT_ATTRIB_GENERIC0 + pos;
      const uint32_t mask = panvk_vs_attribs_mask(BITFIELD64_BIT(location));

      CHECK(panvk_vs_input_location_valid(location),
            "position %u (location %u) is rejected", pos, location);
      CHECK(panvk_vs_input_attrib(location) == pos,
            "position %u (location %u) maps to attribute %u", pos, location,
            panvk_vs_input_attrib(location));
      CHECK(mask == BITFIELD_BIT(pos),
            "position %u (location %u): mask 0x%08x, want 0x%08x", pos,
            location, mask, BITFIELD_BIT(pos));
   }

   /* 位置 16 与 OpenGL 的 VERT_ATTRIB_EDGEFLAG 同值，在 Vulkan 里仍是属性 16 */
   CHECK(VERT_ATTRIB_GENERIC0 + 16 == VERT_ATTRIB_EDGEFLAG,
         "location of position 16 is %u, VERT_ATTRIB_EDGEFLAG is %u",
         (unsigned)(VERT_ATTRIB_GENERIC0 + 16), (unsigned)VERT_ATTRIB_EDGEFLAG);

   const unsigned past_end = VERT_ATTRIB_GENERIC0 + MAX_VS_ATTRIBS;
   CHECK(!panvk_vs_input_location_valid(past_end),
         "position 32 (location %u) is accepted", past_end);
   CHECK(!panvk_vs_input_location_valid(VERT_ATTRIB_POINT_SIZE),
         "VERT_ATTRIB_POINT_SIZE (location %u) is accepted",
         (unsigned)VERT_ATTRIB_POINT_SIZE);

   /* 位置 0～31 全读：inputs_read 的第 15～46 位 */
   const uint64_t all = BITFIELD64_RANGE(VERT_ATTRIB_GENERIC0, MAX_VS_ATTRIBS);
   CHECK(panvk_vs_attribs_mask(all) == 0xffffffffu,
         "all 32 positions: mask 0x%08x, want 0xffffffff",
         panvk_vs_attribs_mask(all));
   /* 位置 32 之后的位不进掩码 */
   CHECK(panvk_vs_attribs_mask(BITFIELD64_BIT(past_end)) == 0,
         "location %u leaks into the mask", past_end);
}

/* 把一个顶点着色器经离线设备转成 NIR、核对换算，再编译。want_mask 是按 GLSL 位置
 * 写出的期望掩码。 */
static void
test_compile(const char *name, const uint32_t *spv, size_t spv_size,
             uint32_t want_mask)
{
   const VkShaderModuleCreateInfo module_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = spv_size,
      .pCode = spv,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = &module_info,
      .stage = VK_SHADER_STAGE_VERTEX_BIT,
      .pName = "main",
   };
   struct vk_pipeline_robustness_state rs;
   struct panvk_shader *shader = NULL;
   nir_shader *nir = NULL;

   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      offline, &stage_info, NULL, &rs, NULL, NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL, "%s: spirv to nir: VkResult %d",
         name, result);
   if (result != VK_SUCCESS || nir == NULL)
      return;

   /* 每个输入变量名是 a<位置>（见 .vert），换出的属性号要等于这个位置 */
   unsigned inputs = 0;
   nir_foreach_shader_in_variable(var, nir) {
      const unsigned want = (unsigned)strtoul(var->name + 1, NULL, 10);

      inputs++;
      CHECK(panvk_vs_input_location_valid(var->data.location),
            "%s: input %s (location %u) is rejected", name, var->name,
            var->data.location);
      CHECK(panvk_vs_input_attrib(var->data.location) == want,
            "%s: input %s (location %u) maps to attribute %u, want %u", name,
            var->name, var->data.location,
            panvk_vs_input_attrib(var->data.location), want);
   }
   CHECK(inputs == util_bitcount(want_mask), "%s: %u inputs, want %u", name,
         inputs, util_bitcount(want_mask));

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   const uint32_t mask = panvk_vs_attribs_mask(nir->info.inputs_read);
   CHECK(mask == want_mask,
         "%s: inputs_read 0x%016" PRIx64 " gives mask 0x%08x, want 0x%08x",
         name, nir->info.inputs_read, mask, want_mask);

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_VERTEX,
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
      return;

   /* 硬件变体一定编出来。不核对 pan_shader_info 的 attributes_read 与
    * attributes_read_count：前者是 32 位，pan_compiler.c 把 64 位的 inputs_read
    * 赋给它时丢掉第 32 位以上（位置 17～31），后者按截断后的值计数；v9 起 PanVK
    * 不读这两项，属性号以上面核对的换算为准。 */
   const struct panvk_shader_variant *hw = panvk_shader_hw_variant(shader);
   CHECK(hw->bin_size > 0, "%s: the hardware variant has an empty binary",
         name);

   /* 离线设备没有设备内存，着色器只占主机内存；销毁只释放主机内存 */
   shader->vk.ops->destroy(&offline->dev.vk, &shader->vk,
                           &offline->dev.vk.alloc);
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

   test_pure_mapping();
   /* 开发板实测：max_attributes.32_attributes 的 32 个位置 */
   test_compile("32 attributes", vs_attrib32_spv, sizeof(vs_attrib32_spv),
                0xffffffffu);
   test_compile("positions 0/15/16/31", vs_attrib_sparse_spv,
                sizeof(vs_attrib_sparse_spv),
                BITFIELD_BIT(0) | BITFIELD_BIT(15) | BITFIELD_BIT(16) |
                   BITFIELD_BIT(31));

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_vs_attrib: all checks passed\n");
   else
      printf("panvk_vs_attrib: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
