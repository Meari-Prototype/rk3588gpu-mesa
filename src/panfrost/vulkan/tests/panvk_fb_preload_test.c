/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 帧缓冲预载着色器按附件各自视图类型取像素（W3D-M1）。
 *
 * 板上 blender 的 MRT 混用视图类型（RT0 2D、RT1 单层 2D_ARRAY 或 CUBE），
 * cmd_preload_color_attachments 的跨附件 view_type 相等断言崩溃。这里经驱动的
 * 键装配与 NIR 生成入口核对：
 *   1. 2D+2D_ARRAY（单层与多层）、2D+CUBE、1D+1D_ARRAY、深度 2D+模板 2D_ARRAY
 *      都生成合法的 NIR，不触发断言；
 *   2. 每条 tex 指令按附件各自的视图类型生成采样维数、is_array 与坐标分量数；
 *   3. CUBE 与 2D_ARRAY 在同一槽生成逐字节相同的键，且键里没有未清的填充字节。
 */
// 文档：VK-RAST-LVOUT

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/shader_enums.h"
#include "panfrost/compiler/pan_compiler.h"
#include "util/format/u_format.h"
#include "util/macros.h"

#include "panvk_mempool.h"
#include "panvk_image_view.h"
#include "panvk_macros.h"

size_t panvk_per_arch(fb_preload_test_key_size)(void);
void panvk_per_arch(fb_preload_test_color_key)(
   void *key_buf, size_t key_size, VkSampleCountFlagBits samples,
   bool needs_layer_id, uint32_t rt_count,
   const struct panvk_image_view *const *iviews,
   const enum pipe_format *formats, const bool *preload);
void panvk_per_arch(fb_preload_test_zs_key)(
   void *key_buf, size_t key_size, VkSampleCountFlagBits samples,
   bool needs_layer_id, const struct panvk_image_view *z_iview,
   const struct panvk_image_view *s_iview);
nir_shader *panvk_per_arch(fb_preload_test_nir_shader)(
   const void *key_buf, size_t key_size);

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

#define TEST_KEY_SIZE 256

static void
init_iview(struct panvk_image_view *iview, VkImageViewType view_type)
{
   memset(iview, 0, sizeof(*iview));
   iview->vk.view_type = view_type;
   iview->pview.nr_samples = 1;
}

static unsigned
tex_resource_index(const nir_tex_instr *tex)
{
#if PAN_ARCH >= 9
   /* Valhall 的纹理句柄是 pan_res_handle(0, tex_idx + 1)。 */
   return pan_res_handle_get_index(tex->texture_index) - 1;
#else
   return tex->texture_index;
#endif
}

struct tex_expect {
   enum glsl_sampler_dim dim;
   bool is_array;
   unsigned coord_components;
};

static void
check_shader_tex(nir_shader *nir, const char *name,
                 const struct tex_expect *expected, unsigned count)
{
   nir_validate_shader(nir, name);

   bool seen[8] = { 0 };
   unsigned total = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_tex)
               continue;

            const nir_tex_instr *tex = nir_instr_as_tex(instr);
            const unsigned idx = tex_resource_index(tex);

            total++;
            CHECK(idx < count, "%s: unexpected texture index %u", name, idx);
            if (idx >= count)
               continue;

            CHECK(!seen[idx], "%s: duplicate texture index %u", name, idx);
            seen[idx] = true;

            CHECK(tex->op == nir_texop_txf, "%s: tex %u op %u, want txf",
                  name, idx, (unsigned)tex->op);
            CHECK(tex->sampler_dim == expected[idx].dim,
                  "%s: tex %u sampler_dim %u, want %u", name, idx,
                  (unsigned)tex->sampler_dim, (unsigned)expected[idx].dim);
            CHECK(tex->is_array == expected[idx].is_array,
                  "%s: tex %u is_array %d, want %d", name, idx,
                  tex->is_array, expected[idx].is_array);
            CHECK(tex->coord_components == expected[idx].coord_components,
                  "%s: tex %u coord_components %u, want %u", name, idx,
                  tex->coord_components, expected[idx].coord_components);
         }
      }
   }

   CHECK(total == count, "%s: %u tex instructions, want %u", name, total,
         count);
   for (unsigned i = 0; i < count; i++)
      CHECK(seen[i], "%s: missing tex instruction for slot %u", name, i);
}

static void
build_color_key(void *key, VkSampleCountFlagBits samples, bool needs_layer_id,
                const struct panvk_image_view *const *iviews,
                uint32_t rt_count)
{
   enum pipe_format formats[8];
   bool preload[8];

   for (uint32_t i = 0; i < rt_count; i++) {
      formats[i] = PIPE_FORMAT_R8G8B8A8_UNORM;
      preload[i] = true;
   }

   panvk_per_arch(fb_preload_test_color_key)(
      key, panvk_per_arch(fb_preload_test_key_size)(), samples,
      needs_layer_id, rt_count, iviews, formats, preload);
}

struct color_case {
   const char *name;
   VkImageViewType rt0, rt1;
   bool needs_layer_id;
   struct tex_expect expect[2];
};

static const struct color_case color_cases[] = {
   {
      "2D + 2D_ARRAY single layer", VK_IMAGE_VIEW_TYPE_2D,
      VK_IMAGE_VIEW_TYPE_2D_ARRAY, false,
      {
         { GLSL_SAMPLER_DIM_2D, false, 2 },
         { GLSL_SAMPLER_DIM_2D, true, 3 },
      },
   },
   {
      "2D + 2D_ARRAY multi layer", VK_IMAGE_VIEW_TYPE_2D,
      VK_IMAGE_VIEW_TYPE_2D_ARRAY, true,
      {
         { GLSL_SAMPLER_DIM_2D, false, 2 },
         { GLSL_SAMPLER_DIM_2D, true, 3 },
      },
   },
   {
      "2D + CUBE", VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE, false,
      {
         { GLSL_SAMPLER_DIM_2D, false, 2 },
         { GLSL_SAMPLER_DIM_2D, true, 3 },
      },
   },
   {
      "1D + 1D_ARRAY", VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_1D_ARRAY,
      false,
      {
         { GLSL_SAMPLER_DIM_1D, false, 1 },
         { GLSL_SAMPLER_DIM_1D, true, 2 },
      },
   },
};

static void
test_color_mixed_view_types(void)
{
   const size_t key_size = panvk_per_arch(fb_preload_test_key_size)();
   uint8_t key[TEST_KEY_SIZE];

   CHECK(key_size > 0 && key_size <= sizeof(key), "key size %zu", key_size);

   for (unsigned c = 0; c < ARRAY_SIZE(color_cases); c++) {
      const struct color_case *tc = &color_cases[c];
      struct panvk_image_view rt0, rt1;
      const struct panvk_image_view *iviews[2];

      init_iview(&rt0, tc->rt0);
      init_iview(&rt1, tc->rt1);
      iviews[0] = &rt0;
      iviews[1] = &rt1;

      memset(key, 0xa5, sizeof(key));
      build_color_key(key, VK_SAMPLE_COUNT_1_BIT, tc->needs_layer_id, iviews,
                      2);

      nir_shader *nir =
         panvk_per_arch(fb_preload_test_nir_shader)(key, key_size);
      CHECK(nir != NULL, "%s: NIR shader is NULL", tc->name);
      if (nir == NULL)
         continue;

      check_shader_tex(nir, tc->name, tc->expect, 2);
      ralloc_free(nir);
   }
}

static void
test_zs_mixed_view_types(void)
{
   const size_t key_size = panvk_per_arch(fb_preload_test_key_size)();
   uint8_t key[TEST_KEY_SIZE];
   struct panvk_image_view z_iview, s_iview;
   const struct tex_expect expect[2] = {
      { GLSL_SAMPLER_DIM_2D, false, 2 },
      { GLSL_SAMPLER_DIM_2D, true, 3 },
   };

   init_iview(&z_iview, VK_IMAGE_VIEW_TYPE_2D);
   init_iview(&s_iview, VK_IMAGE_VIEW_TYPE_2D_ARRAY);

   memset(key, 0xa5, sizeof(key));
   panvk_per_arch(fb_preload_test_zs_key)(
      key, key_size, VK_SAMPLE_COUNT_1_BIT, false, &z_iview, &s_iview);

   nir_shader *nir = panvk_per_arch(fb_preload_test_nir_shader)(key, key_size);
   CHECK(nir != NULL, "depth 2D + stencil 2D_ARRAY: NIR shader is NULL");
   if (nir != NULL) {
      check_shader_tex(nir, "depth 2D + stencil 2D_ARRAY", expect, 2);
      ralloc_free(nir);
   }
}

static void
test_cube_key_matches_2d_array(void)
{
   const size_t key_size = panvk_per_arch(fb_preload_test_key_size)();
   struct panvk_image_view rt0, rt_cube, rt_2d_array, rt_2d;
   const struct panvk_image_view *cube_views[2];
   const struct panvk_image_view *array_views[2];
   const struct panvk_image_view *plane_views[2];
   uint8_t key_cube[TEST_KEY_SIZE];
   uint8_t key_array[TEST_KEY_SIZE];
   uint8_t key_plane[TEST_KEY_SIZE];

   init_iview(&rt0, VK_IMAGE_VIEW_TYPE_2D);
   init_iview(&rt_cube, VK_IMAGE_VIEW_TYPE_CUBE);
   init_iview(&rt_2d_array, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
   init_iview(&rt_2d, VK_IMAGE_VIEW_TYPE_2D);
   cube_views[0] = array_views[0] = plane_views[0] = &rt0;
   cube_views[1] = &rt_cube;
   array_views[1] = &rt_2d_array;
   plane_views[1] = &rt_2d;

   /* 两个键在装配前填不同字节，确认填充字节也被清零。 */
   memset(key_cube, 0xff, sizeof(key_cube));
   memset(key_array, 0x00, sizeof(key_array));
   memset(key_plane, 0x5a, sizeof(key_plane));

   build_color_key(key_cube, VK_SAMPLE_COUNT_1_BIT, false, cube_views, 2);
   build_color_key(key_array, VK_SAMPLE_COUNT_1_BIT, false, array_views, 2);
   build_color_key(key_plane, VK_SAMPLE_COUNT_1_BIT, false, plane_views, 2);

   CHECK(memcmp(key_cube, key_array, key_size) == 0,
         "CUBE and 2D_ARRAY in the same slot must produce the same key");
   CHECK(memcmp(key_cube, key_plane, key_size) != 0,
         "CUBE and 2D in the same slot must produce different keys");

   /* 深度/模板一侧同样按规范化视图类型进键。 */
   memset(key_cube, 0xff, sizeof(key_cube));
   memset(key_array, 0x00, sizeof(key_array));
   panvk_per_arch(fb_preload_test_zs_key)(
      key_cube, key_size, VK_SAMPLE_COUNT_1_BIT, false, &rt_cube, NULL);
   panvk_per_arch(fb_preload_test_zs_key)(
      key_array, key_size, VK_SAMPLE_COUNT_1_BIT, false, &rt_2d_array, NULL);
   CHECK(memcmp(key_cube, key_array, key_size) == 0,
         "depth CUBE and 2D_ARRAY must produce the same key");
}

int
main(void)
{
   test_color_mixed_view_types();
   test_zs_mixed_view_types();
   test_cube_key_matches_2d_array();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
