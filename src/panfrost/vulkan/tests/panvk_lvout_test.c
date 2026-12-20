/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 层号与视口号输出的报出项单测。
 *
 * 核对三件事：
 *   1. 判定矩阵：五个架构（v6、v7、v9、v10、v13）× 几何着色器开关两种取值，逐组
 *      核对三项报出项。判据是"只有 v10 且开关打开时三项都为真"，其余组合三项都为假；
 *      三项必须同真同假，缺一项就有程序编不过（见 panvk_lvout.h 开头）。
 *   2. 真实输入：开发板的组合是 v10、RK_VK_GS 未设，三项都应为真。开发板同一份日志
 *      里 vkgeom 的顶点着色器 rast_vp_vs 带的 capability 是 5254，解析失败的建内置
 *      是 SpvBuiltInViewportIndex。
 *      这里核对 5254 确实是 SPIR-V 的 ShaderViewportIndexLayerEXT，另两条 capability
 *      （ShaderLayer 69、ShaderViewportIndex 70，SPIR-V 1.5 核心）也在同一份头文件里。
 *   3. 报出项的名字：扩展名取 SDK 的宏，与应用查询时报的名字一致。
 *   4. 分层帧缓冲按 tiler 描述符切分：层数到描述符个数、最后一个描述符的层掩码。
 *   5. 帧缓冲预载取像素：七种视图类型的坐标排法；立方体描述符改成二维数组后只有
 *      维数与数组长度变。
 */
// 文档：VK-RAST-LVOUT

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "compiler/spirv/spirv.h"
#include "util/bitscan.h"

#include "panvk_lvout.h"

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

/* 开发板日志里 vkgeom 的那个顶点着色器（rast_vp_vs）的 capability 编号与内置编号
 *  */
#define BOARD_SHADER_VIEWPORT_INDEX_LAYER_CAP 5254u

struct caps_case {
   const char *name;
   unsigned arch;
   bool gs_enabled;
   bool expected;
};

/* 架构取值按 PAN_ARCH 的五个档（src/panfrost/vulkan/meson.build 的
 * panvk_per_arch_libs）；v10 是开发板的 Mali-G610
 *。 */
static const struct caps_case cases[] = {
   { "v6, gs off", 6, false, false },
   { "v6, gs on", 6, true, false },
   { "v7, gs off", 7, false, false },
   { "v7, gs on", 7, true, false },
   { "v9, gs off", 9, false, false },
   { "v9, gs on", 9, true, false },
   { "v10, gs off", 10, false, false },
   { "v10, gs on", 10, true, true },
   { "v13, gs off", 13, false, false },
   { "v13, gs on", 13, true, false },
};

static void
test_caps_matrix(void)
{
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct caps_case *c = &cases[i];
      const struct panvk_lvout_caps caps = panvk_lvout_caps(c->arch, c->gs_enabled);

      CHECK(caps.shader_output_layer == c->expected,
            "%s: shaderOutputLayer, want %d", c->name, c->expected);
      CHECK(caps.shader_output_viewport_index == c->expected,
            "%s: shaderOutputViewportIndex, want %d", c->name, c->expected);
      CHECK(caps.shader_viewport_index_layer_ext == c->expected,
            "%s: VK_EXT_shader_viewport_index_layer, want %d", c->name,
            c->expected);

      /* 三项同真同假：SPIR-V 的三条 capability 各由其中一项决定，缺一项就有
       * 程序编不过（开发板就是缺扩展那一项）。 */
      CHECK(caps.shader_output_layer == caps.shader_output_viewport_index &&
               caps.shader_output_layer ==
                  caps.shader_viewport_index_layer_ext,
            "%s: the three reported items must agree", c->name);
   }
}

static void
test_board_input(void)
{
   /* 开发板：Mali-G610 是 v10，的日志写着 RK_VK_GS=unset，
    * 总开关因此是打开。
    * 这一组必须三项都为真，否则 vkgeom -raster 的 rast_vp_vs 编不过。 */
   const struct panvk_lvout_caps board = panvk_lvout_caps(10, true);

   CHECK(board.shader_output_layer, "board v10 + RK_VK_GS=unset: shaderOutputLayer");
   CHECK(board.shader_output_viewport_index,
         "board v10 + RK_VK_GS=unset: shaderOutputViewportIndex");
   CHECK(board.shader_viewport_index_layer_ext,
         "board v10 + RK_VK_GS=unset: VK_EXT_shader_viewport_index_layer");

   /* 同一个包的 RK_VK_GS=0 对照：三项一起关。 */
   const struct panvk_lvout_caps board_off = panvk_lvout_caps(10, false);

   CHECK(!board_off.shader_output_layer &&
            !board_off.shader_output_viewport_index &&
            !board_off.shader_viewport_index_layer_ext,
         "board v10 + RK_VK_GS=0: the three items must all be off");
}

static void
test_spirv_capabilities(void)
{
   /* 开发板日志里 vkgeom 的顶点着色器带的就是这一条；编号对不上说明测的不是同一个
    * capability。 */
   CHECK(SpvCapabilityShaderViewportIndexLayerEXT ==
            BOARD_SHADER_VIEWPORT_INDEX_LAYER_CAP,
         "ShaderViewportIndexLayerEXT is %u, the board log says %u",
         (unsigned)SpvCapabilityShaderViewportIndexLayerEXT,
         (unsigned)BOARD_SHADER_VIEWPORT_INDEX_LAYER_CAP);

   /* SPIR-V 1.5 的两条核心 capability：应用用 --target-env=vulkan1.2 及以上编
    * 着色器时，写层号与视口号带的是这两条，不是 5254。两条都要能认，所以报出项
    * 里的两个特性不能省。 */
   CHECK(SpvCapabilityShaderLayer == 69, "ShaderLayer is %u",
         (unsigned)SpvCapabilityShaderLayer);
   CHECK(SpvCapabilityShaderViewportIndex == 70, "ShaderViewportIndex is %u",
         (unsigned)SpvCapabilityShaderViewportIndex);

   /* 视口号还要多视口那一条：spirv_to_nir 接受 gl_ViewportIndex 之后，视口变换与
    * 各视口裁剪框由多视口那套代码做。它由报出的 multiViewport 特性打开
    *。 */
   CHECK(SpvCapabilityMultiViewport == 57, "MultiViewport is %u",
         (unsigned)SpvCapabilityMultiViewport);
}

static void
test_reported_names(void)
{
   /* 应用与 vkgeom 按这个名字查扩展；报出的名字必须与 SDK 的一致。 */
   CHECK(strcmp(VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME,
                "VK_EXT_shader_viewport_index_layer") == 0,
         "extension name is \"%s\"",
         VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME);
}

struct td_case {
   uint32_t layer_count;
   uint32_t td_count;
   uint8_t last_mask;
};

/* 层数取 CTS dEQP-VK.geometry.layered 的五种图像（一维数组 4、6 层，二维数组 4、6
 * 层，立方体 6 层，立方体数组 12 层，三维 8、6 片按二维数组视图渲染）
 *，
 * 再加 1 层、描述符边界（8、9）与 8 的倍数（16、24）。0 层是不知道帧缓冲层数的
 * 次级命令缓冲记录时的取值：个数与掩码都是 0，要在运行期读。 */
static const struct td_case td_cases[] = {
   { 0, 0, 0x00 },  { 1, 1, 0x01 },  { 4, 1, 0x0f },  { 6, 1, 0x3f },
   { 8, 1, 0xff },  { 9, 2, 0x01 },  { 12, 2, 0x0f }, { 16, 2, 0xff },
   { 24, 3, 0xff }, { 256, 32, 0xff },
};

static void
test_tiler_desc_split(void)
{
   for (unsigned i = 0; i < sizeof(td_cases) / sizeof(td_cases[0]); i++) {
      const struct td_case *c = &td_cases[i];
      const uint32_t td_count = panvk_lvout_td_count(c->layer_count);
      const uint8_t last_mask = panvk_lvout_last_td_layer_mask(c->layer_count);

      CHECK(td_count == c->td_count, "%u layers: %u tiler descs, want %u",
            c->layer_count, td_count, c->td_count);
      CHECK(last_mask == c->last_mask, "%u layers: last mask 0x%02x, want 0x%02x",
            c->layer_count, last_mask, c->last_mask);

      /* 每个描述符的层掩码之和必须正好是帧缓冲的层数：前面的满 8 层，最后一个管
       * 剩下的。 */
      if (c->layer_count) {
         const uint32_t covered =
            (td_count - 1) * PANVK_LVOUT_LAYERS_PER_TD +
            util_bitcount(last_mask);
         CHECK(covered == c->layer_count, "%u layers: masks cover %u",
               c->layer_count, covered);
      }
   }
}

struct fetch_case {
   VkImageViewType view_type;
   VkImageViewType fetch_type;
   unsigned pos_comps;
   bool has_layer;
   bool tex_as_2d_array;
};

/* VkImageViewType 的七个取值逐个覆盖一遍。期望值：一维族只有 x，数组类型把层号放
 * 在位置分量之后，立方体两种按二维数组取并改描述符。 */
static const struct fetch_case fetch_cases[] = {
   { VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_1D, 1, false, false },
   { VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, 2, false, false },
   { VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D, 2, true, false },
   { VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2, true, true },
   { VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_1D_ARRAY, 1, true, false },
   { VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2, true, false },
   { VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2, true, true },
};

static void
test_preload_fetch(void)
{
   for (unsigned i = 0; i < sizeof(fetch_cases) / sizeof(fetch_cases[0]); i++) {
      const struct fetch_case *c = &fetch_cases[i];
      const struct panvk_lvout_preload_fetch f =
         panvk_lvout_preload_fetch(c->view_type);

      CHECK(f.view_type == c->fetch_type, "view type %d: fetch as %d, want %d",
            c->view_type, f.view_type, c->fetch_type);
      CHECK(f.pos_comps == c->pos_comps, "view type %d: %u pos comps, want %u",
            c->view_type, f.pos_comps, c->pos_comps);
      CHECK(f.has_layer == c->has_layer, "view type %d: has_layer %d, want %d",
            c->view_type, f.has_layer, c->has_layer);
      CHECK(f.tex_as_2d_array == c->tex_as_2d_array,
            "view type %d: tex_as_2d_array %d, want %d", c->view_type,
            f.tex_as_2d_array, c->tex_as_2d_array);
   }
}

/* 立方体描述符改成二维数组：维数与数组长度变，其余字段不变。尺寸取 CTS
 * geometry.layered 的立方体 36×36（6 层，1 个立方体）与立方体数组 64×64（12 层，
 * 2 个立方体）；格式、载荷地址是随意的非零值，只看是否原样保留。 */
static void
test_cube_tex_as_2d_array(void)
{
   static const struct {
      unsigned size, cubes;
   } cubes[] = { { 36, 1 }, { 64, 2 } };

   for (unsigned i = 0; i < sizeof(cubes) / sizeof(cubes[0]); i++) {
      struct mali_texture_packed cube;
      pan_pack(&cube, TEXTURE, cfg) {
         cfg.dimension = MALI_TEXTURE_DIMENSION_CUBE;
         cfg.format = 0x123456;
         cfg.width = cubes[i].size;
         cfg.height = cubes[i].size;
         cfg.swizzle = 0x688;
         cfg.texel_interleave = true;
         cfg.levels = 1;
         cfg.sample_count = 1;
         cfg.surfaces = 0x12345600ull;
         cfg.array_size = cubes[i].cubes;
      }

      const struct mali_texture_packed arr =
         panvk_lvout_cube_tex_as_2d_array(&cube);

      pan_unpack(&cube, TEXTURE, before);
      pan_unpack(&arr, TEXTURE, after);

      CHECK(after.dimension == MALI_TEXTURE_DIMENSION_2D,
            "%ux%u cube: dimension %u, want 2D", cubes[i].size, cubes[i].size,
            (unsigned)after.dimension);
      CHECK(after.array_size == 6 * cubes[i].cubes,
            "%ux%u cube: array size %u, want %u", cubes[i].size, cubes[i].size,
            after.array_size, 6 * cubes[i].cubes);
      CHECK(after.format == before.format && after.width == before.width &&
               after.height == before.height &&
               after.swizzle == before.swizzle &&
               after.texel_interleave == before.texel_interleave &&
               after.levels == before.levels &&
               after.sample_count == before.sample_count &&
               after.surfaces == before.surfaces,
            "%ux%u cube: other fields must be kept", cubes[i].size,
            cubes[i].size);
   }
}

int
main(void)
{
   test_caps_matrix();
   fflush(stdout);
   test_board_input();
   fflush(stdout);
   test_spirv_capabilities();
   fflush(stdout);
   test_reported_names();
   fflush(stdout);
   test_tiler_desc_split();
   fflush(stdout);
   test_preload_fetch();
   fflush(stdout);
   test_cube_tex_as_2d_array();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
