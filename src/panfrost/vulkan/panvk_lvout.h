/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * rk3588gpu-win：顶点阶段写层号与视口号（VK-RAST-LVOUT）。
 *
 * 报哪几项能力、打开哪几条 SPIR-V capability，出自下面这一个判断。三项报出项必须
 * 同时开、同时关，因为 SPIR-V 的三条 capability 各由其中一项决定：
 *   - VkPhysicalDeviceVulkan12Features::shaderOutputLayer 打开 ShaderLayer（69）；
 *   - VkPhysicalDeviceVulkan12Features::shaderOutputViewportIndex 打开
 *     ShaderViewportIndex（70）；
 *   - 扩展 VK_EXT_shader_viewport_index_layer 打开 ShaderViewportIndexLayerEXT
 *     （5254）。
 *
 * 驱动不能自己往 spirv_to_nir_options.capabilities 里填：vk_spirv_to_nir 把整个
 * 结构体换成 vk_physical_device_get_spirv_capabilities() 的结果
 * 而这个生成函数只读报出的特性与扩展。所以"打开
 * capability"的唯一入口是报出项，两件事只能有一个判定。
 *
 * 只报前面的两个特性、不报扩展时，用 #extension GL_ARB_shader_viewport_layer_array
 * 编出的顶点着色器带一条 OpCapability ShaderViewportIndexLayerEXT，spirv_to_nir 打
 * "Unsupported SPIR-V capability" 之后在顶点阶段拒绝 SpvBuiltInViewportIndex，
 * vkgeom -raster 在建设备资源时崩溃
 * （开发板实测）。
 *
 * 单测见 tests/panvk_lvout_test.c。
 */
// 文档：VK-RAST-LVOUT

#ifndef PANVK_LVOUT_H
#define PANVK_LVOUT_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

#include "util/macros.h"

/* 三项报出项。字段名与驱动填的位置一一对应：
 * panvk_vX_physical_device.c 的 get_physical_device_features 填前两项，
 * get_physical_device_extensions 填第三项。 */
struct panvk_lvout_caps {
   /* VkPhysicalDeviceVulkan12Features::shaderOutputLayer */
   bool shader_output_layer;

   /* VkPhysicalDeviceVulkan12Features::shaderOutputViewportIndex */
   bool shader_output_viewport_index;

   /* 扩展 VK_EXT_shader_viewport_index_layer */
   bool shader_viewport_index_layer_ext;
};

/* arch 是 PAN_ARCH；gs_enabled 是几何着色器总开关的当前值，即
 * panvk_gs_enabled_init 的结果（v10 且 RK_VK_GS 不为 "0"）。
 *
 * 层号与视口号输出跟着几何着色器总开关走：分层的间接绘制与视口号的视口变换都建在
 * 那套机制上，关掉总开关时它们一起不可用。
 *
 * panvk_get_spirv_options 里不填 capabilities：那个字段会被上面说的生成函数覆盖，
 * 填了也不生效。 */
static inline struct panvk_lvout_caps
panvk_lvout_caps(unsigned arch, bool gs_enabled)
{
   const bool on = arch == 10 && gs_enabled;

   return (struct panvk_lvout_caps){
      .shader_output_layer = on,
      .shader_output_viewport_index = on,
      .shader_viewport_index_layer_ext = on,
   };
}

/* 一个 tiler 描述符最多管的层数。驱动按 8 层一个描述符切分帧缓冲的层，
 * csf/panvk_cmd_buffer.h 的 MAX_LAYERS_PER_TILER_DESC 必须与它同值（那边有静态
 * 断言）。 */
#define PANVK_LVOUT_LAYERS_PER_TD 8u

/* 帧缓冲层数对应的 tiler 描述符个数。层数为 0 时得 0：只有不知道帧缓冲层数的次级
 * 命令缓冲会出现 0，那时个数要在运行期从子队列上下文读。 */
static inline uint32_t
panvk_lvout_td_count(uint32_t layer_count)
{
   return DIV_ROUND_UP(layer_count, PANVK_LVOUT_LAYERS_PER_TD);
}

/* 最后一个 tiler 描述符的层掩码，填进全屏绘制（RUN_FULLSCREEN）图元标志的
 * View mask。前面的描述符都管满 8 层，最后一个管剩下的层；层数是 8 的倍数时最后一个
 * 也是满的，掩码为 0xff。不能按"层数除以 8 的余数"取：16 层时那样得 0，第二个描述符
 * 上的全屏绘制一层也不画。 */
static inline uint8_t
panvk_lvout_last_td_layer_mask(uint32_t layer_count)
{
   if (layer_count == 0)
      return 0;

   const uint32_t full_tds = panvk_lvout_td_count(layer_count) - 1;
   const uint32_t last_layers =
      layer_count - full_tds * PANVK_LVOUT_LAYERS_PER_TD;

   return (uint8_t)((1u << last_layers) - 1u);
}

/* 帧缓冲预载着色器怎样从附件取像素。 */
struct panvk_lvout_preload_fetch {
   /* 按哪种视图类型建取像素指令（采样维数与是否数组）。 */
   VkImageViewType view_type;

   /* 坐标里位置分量的个数：一维视图 1 个（x），其余 2 个（x、y）。 */
   unsigned pos_comps;

   /* 位置分量之后是否再跟一个层号分量。 */
   bool has_layer;

   /* 附件的纹理描述符是否要改成二维数组再交给预载着色器（维数改成二维，数组长度
    * 从立方体个数改成面数）。 */
   bool tex_as_2d_array;
};

/* view_type 是附件视图的类型。
 *
 * 一维数组的层号是坐标的第 2 个分量：按二维数组那样把层号放在第 3 个分量，取像素
 * 指令把 y（恒为 0）当层号，所有层都预载成 0 层的内容。
 *
 * 立方体与立方体数组按二维数组取：层号就是"立方体号 × 6 + 面号"，与帧缓冲的层号
 * 一致。按立方体取时编译器把坐标当方向向量换算面号与面内坐标
 * （bifrost_compile.c 的 bi_emit_tex_valhall 对 GLSL_SAMPLER_DIM_CUBE 一律走
 * bi_emit_texc_cube_coord），整数像素坐标经这一步全错，0 面也错。SPIR-V 不允许对
 * 立方体做按整数坐标取像素（OpImageFetch），这条路只有预载会走到。
 * v7 起纹理描述符的载荷把立方体的面当作额外的层排（pan_texture.c 的
 * pan_emit_iview_texture_payload）；v6 的载荷按"层、级、面"排，附件视图只有一级，
 * 排法同样是逐层连续，所以改维数与数组长度即可，载荷不动。
 *
 * 三维视图不能当帧缓冲附件，保留原有的取法（x、y 与层号三个分量）。 */
static inline struct panvk_lvout_preload_fetch
panvk_lvout_preload_fetch(VkImageViewType view_type)
{
   switch (view_type) {
   case VK_IMAGE_VIEW_TYPE_1D:
      return (struct panvk_lvout_preload_fetch){
         .view_type = view_type, .pos_comps = 1, .has_layer = false};
   case VK_IMAGE_VIEW_TYPE_1D_ARRAY:
      return (struct panvk_lvout_preload_fetch){
         .view_type = view_type, .pos_comps = 1, .has_layer = true};
   case VK_IMAGE_VIEW_TYPE_2D_ARRAY:
   case VK_IMAGE_VIEW_TYPE_3D:
      return (struct panvk_lvout_preload_fetch){
         .view_type = view_type, .pos_comps = 2, .has_layer = true};
   case VK_IMAGE_VIEW_TYPE_CUBE:
   case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:
      return (struct panvk_lvout_preload_fetch){
         .view_type = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
         .pos_comps = 2,
         .has_layer = true,
         .tex_as_2d_array = true,
      };
   case VK_IMAGE_VIEW_TYPE_2D:
   default:
      return (struct panvk_lvout_preload_fetch){
         .view_type = VK_IMAGE_VIEW_TYPE_2D, .pos_comps = 2,
         .has_layer = false};
   }
}

#ifdef PAN_ARCH
#include "genxml/gen_macros.h"

/* 立方体或立方体数组附件的纹理描述符改成二维数组，给预载着色器用
 * （panvk_lvout_preload_fetch 的 tex_as_2d_array）。维数改成二维；数组长度原来按
 * 立方体个数计，改成面数（乘 6）。格式、宽高、级数、载荷地址等其余字段原样保留。 */
static inline struct mali_texture_packed
panvk_lvout_cube_tex_as_2d_array(const struct mali_texture_packed *tex)
{
   pan_unpack(tex, TEXTURE, desc);
   desc.dimension = MALI_TEXTURE_DIMENSION_2D;
   desc.array_size *= 6;

   struct mali_texture_packed out;
   pan_pack(&out, TEXTURE, cfg) {
      cfg = desc;
   }

   return out;
}
#endif

#endif /* PANVK_LVOUT_H */
