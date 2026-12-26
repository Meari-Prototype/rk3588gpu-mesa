/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV
 * （模块文档 rk3588gpu-win/docs/d3d12/textures/image-interop/、
 * rk3588gpu-win/docs/d3d12/textures/texture-views/ 与
 * rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 后端表的纹理一节与视图两项：把 PanVK 一侧的图像、格式能力与视图入口交给
 * D3D12 前端。这些项在 d3d12_device_backend.h 的 struct d3d12_device_backend 里，由
 * d3d12_device_panvk.c 填进 d3d12_device_backend_panvk。本文件做三件事：
 *
 * - 把前端的建图像参数（struct d3d12_image_params，d3d12_layout_rules.h）换成
 *   PanVK 收的 VkImageCreateInfo：pipe 格式经 d3d12_panvk_vk_format 换成
 *   VkFormat（B8G8R8X8 两个格式换成 B8G8R8A8，见 d3d12_panvk_backend.h），一维
 *   与三维的 extent 与 arrayLayers 按 Vulkan 的约束折算，采样数、用途位与建立
 *   标志位按数值交，颜色图像可用的视图格式（资源格式在前）换成
 *   VkImageFormatListCreateInfo 挂进 pNext；可显示线性路线把参数里的行距转交成
 *   显式线性修饰符（VkImageDrmFormatModifierExplicitCreateInfoEXT），PanVK 一侧
 *   据此建线性布局；视频平面格式的线性路线把建图像参数里的两个平面偏移、同一个
 *   行距与层距转交成两项 VkSubresourceLayout 的显式线性修饰符；显式修饰符路线把
 *   参数里的 modifier 与 row_pitch 转交成显式修饰符（线性）或只含这一项的修饰符
 *   列表（其余）；
 * - 调 panvk_d3d12_internal_image_query、_image_create、_image_destroy、
 *   _image_subresource 与 _format_features，以及 _image_view_create 与
 *   _image_view_destroy；
 * - 把 VkResult 折算成 HRESULT，并把 PanVK 交回的图像信息、子资源信息、格式能力
 *   与两份视图描述复制进 d3d12_device.h 的 struct d3d12_texture_info、
 *   _subresource_info、_format_features 与 _image_view_descs。
 *
 * 视图两项的换算：前端的视图参数（struct d3d12_image_view_params）把 pipe 格式
 * 换成 VkFormat，维度、aspect 位、分量映射、视图用途、三维存储视图的 z 片范围与
 * 最小 LOD 按数值装进 PanVK 一侧的视图参数（那里拼出 VkImageViewCreateInfo），
 * 两份 32 字节描述从 PanVK 交回的字节原样复制。
 *
 * 前端与 PanVK 的两组常量落在不同的头文件（d3d12_layout_rules.h、
 * d3d12_device.h 与 vulkan_core.h），取值靠人工对齐。错了不会编译失败，只会
 * 静默建出用途不对的图像或看错维度、aspect 与分量的视图，因此下面用
 * static_assert 逐项核对：布局类别三位、五个标准掩码、六个用途位、三个建立
 * 标志位，以及视图维度七项、aspect 五位（颜色、深度、模板与两个平面）、分量
 * 映射七项与描述的字节数。
 *
 * 具体行为——修饰符的路线（含两个可显示掩码指定的修饰符）、可建判定、大小、对齐、
 * 子资源口径与失败收尾——都在 PanVK 一侧的 panvk_d3d12_image.c；视图的维度与范围
 * 核对、建视图与交回描述在 panvk_d3d12_view.c。本文件不重复实现，也不读 PanVK
 * 对象的字段。失败原因由 PanVK 一侧写出；设备、输出指针或参数不合法时，本文件
 * 写一行原因。
 *
 * 本文件与 d3d12_device_panvk.c 编在同一份静态库（src/panfrost/d3d12/meson.build），
 * 只给 D3D12 驱动用。Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include "d3d12_layout_rules.h"

/* 两个平面 aspect 的取值（D3D12_IMAGE_ASPECT_PLANE_0、_PLANE_1）在这里：设备头
 * 只列颜色、深度与模板三位，平面两位归纹理视图与纹理拷贝。 */
#include "d3d12_texture_view_rules.h"

#include "drm-uapi/drm_fourcc.h"

#include <inttypes.h>
#include <stdint.h>
#include <string.h>

/* 布局类别的取值与类别位：前端按它们挑修饰符路线，PanVK 按同一组取值回答选出的
 * 类别。两边相等，前端把前端的掩码直接交给 PanVK。 */
static_assert(D3D12_IMAGE_LAYOUT_LINEAR == PANVK_D3D12_IMAGE_LAYOUT_LINEAR,
              "layout category 0 differs");
static_assert(D3D12_IMAGE_LAYOUT_U_INTERLEAVED ==
                 PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED,
              "layout category 1 differs");
static_assert(D3D12_IMAGE_LAYOUT_AFBC == PANVK_D3D12_IMAGE_LAYOUT_AFBC,
              "layout category 2 differs");
static_assert(D3D12_IMAGE_LAYOUT_MASK_ALL == PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
              "layout mask all differs");
static_assert(D3D12_IMAGE_LAYOUT_MASK_NO_AFBC ==
                 PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC,
              "layout mask no-AFBC differs");
static_assert(D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY ==
                 PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY,
              "layout mask linear-only differs");
/* 两个可显示路线（D12-PRES-DISP 的 PanVK 一侧，模块文档
 * rk3588gpu-win/docs/d3d12/textures/layouts/）：前端按计划挑其中一条，PanVK 按同一取值挑
 * 修饰符路线。分叉时会建出显示控制器扫不了的布局。 */
static_assert(D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC ==
                 PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC,
              "layout mask displayable-AFBC differs");
static_assert(D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR ==
                 PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR,
              "layout mask displayable-linear differs");
/* 视频格式的唯一一条路线（模块文档 rk3588gpu-win/docs/video/d3d12-video/resources/）：前端按
 * 它交各平面的显式线性修饰符，PanVK 按同一取值挑修饰符路线。 */
static_assert(D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR ==
                 PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR,
              "layout mask video-linear differs");
/* 显式修饰符路线（跨 API 共享的纹理按描述块记下的修饰符重建）：前端把修饰符与
 * 行距装进 pNext 链，PanVK 按同一取值挑修饰符路线。 */
static_assert(D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER ==
                 PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER,
              "layout mask explicit-modifier differs");

/* 用途位与建立标志位：前端的换算（d3d12_layout_rules.h）按 Vulkan 的位值给出，
 * 本文件原样装进 VkImageCreateInfo。位值分叉时图像会少一种用途，或者丢了可共存
 * 的视图格式。 */
static_assert(D3D12_IMAGE_USAGE_TRANSFER_SRC == VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
              "transfer-src usage bit differs");
static_assert(D3D12_IMAGE_USAGE_TRANSFER_DST == VK_IMAGE_USAGE_TRANSFER_DST_BIT,
              "transfer-dst usage bit differs");
static_assert(D3D12_IMAGE_USAGE_SAMPLED == VK_IMAGE_USAGE_SAMPLED_BIT,
              "sampled usage bit differs");
static_assert(D3D12_IMAGE_USAGE_STORAGE == VK_IMAGE_USAGE_STORAGE_BIT,
              "storage usage bit differs");
static_assert(D3D12_IMAGE_USAGE_COLOR_ATTACHMENT ==
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
              "color-attachment usage bit differs");
static_assert(D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT ==
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
              "depth-stencil usage bit differs");
static_assert(D3D12_IMAGE_CREATE_MUTABLE_FORMAT ==
                 VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
              "mutable-format create flag differs");
static_assert(D3D12_IMAGE_CREATE_CUBE_COMPATIBLE ==
                 VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
              "cube-compatible create flag differs");
static_assert(D3D12_IMAGE_CREATE_2D_ARRAY_COMPATIBLE ==
                 VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT,
              "2d-array-compatible create flag differs");

/* 视图维度、aspect 位、分量映射与描述字节数：前端按整数交出，PanVK 一侧按
 * Vulkan 的枚举收。位值或枚举值分叉时，视图会看错维度、平面或分量。 */
static_assert(D3D12_IMAGE_VIEW_TYPE_1D == VK_IMAGE_VIEW_TYPE_1D,
              "view type 1D differs");
static_assert(D3D12_IMAGE_VIEW_TYPE_2D == VK_IMAGE_VIEW_TYPE_2D,
              "view type 2D differs");
static_assert(D3D12_IMAGE_VIEW_TYPE_3D == VK_IMAGE_VIEW_TYPE_3D,
              "view type 3D differs");
static_assert(D3D12_IMAGE_VIEW_TYPE_CUBE == VK_IMAGE_VIEW_TYPE_CUBE,
              "view type cube differs");
static_assert(D3D12_IMAGE_VIEW_TYPE_1D_ARRAY == VK_IMAGE_VIEW_TYPE_1D_ARRAY,
              "view type 1D array differs");
static_assert(D3D12_IMAGE_VIEW_TYPE_2D_ARRAY == VK_IMAGE_VIEW_TYPE_2D_ARRAY,
              "view type 2D array differs");
static_assert(D3D12_IMAGE_VIEW_TYPE_CUBE_ARRAY == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
              "view type cube array differs");
static_assert(D3D12_IMAGE_ASPECT_COLOR == VK_IMAGE_ASPECT_COLOR_BIT,
              "color aspect differs");
static_assert(D3D12_IMAGE_ASPECT_DEPTH == VK_IMAGE_ASPECT_DEPTH_BIT,
              "depth aspect differs");
static_assert(D3D12_IMAGE_ASPECT_STENCIL == VK_IMAGE_ASPECT_STENCIL_BIT,
              "stencil aspect differs");
static_assert(D3D12_IMAGE_ASPECT_PLANE_0 == VK_IMAGE_ASPECT_PLANE_0_BIT,
              "plane 0 aspect differs");
static_assert(D3D12_IMAGE_ASPECT_PLANE_1 == VK_IMAGE_ASPECT_PLANE_1_BIT,
              "plane 1 aspect differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY == VK_COMPONENT_SWIZZLE_IDENTITY,
              "identity swizzle differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_ZERO == VK_COMPONENT_SWIZZLE_ZERO,
              "zero swizzle differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_ONE == VK_COMPONENT_SWIZZLE_ONE,
              "one swizzle differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_R == VK_COMPONENT_SWIZZLE_R,
              "R swizzle differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_G == VK_COMPONENT_SWIZZLE_G,
              "G swizzle differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_B == VK_COMPONENT_SWIZZLE_B,
              "B swizzle differs");
static_assert(D3D12_IMAGE_VIEW_SWIZZLE_A == VK_COMPONENT_SWIZZLE_A,
              "A swizzle differs");
static_assert(D3D12_IMAGE_VIEW_DESC_BYTES ==
                 PANVK_D3D12_IMAGE_VIEW_DESC_BYTES,
              "the view descriptor is 32 bytes");

static_assert(D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE ==
                 VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT,
              "block-texel-view-compatible create flag differs");
/* 视频平面格式的用途由视图格式满足（资源格式只报采样特性）。 */
static_assert(D3D12_IMAGE_CREATE_EXTENDED_USAGE ==
                 VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
              "extended-usage create flag differs");

/* 格式列表的条数上限，与 vkd3d-proton 的 VKD3D_MAX_COMPATIBLE_FORMAT_COUNT 相同
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/vkd3d_private.h:56]。去重后的格式超过
 * 上限时不截断、不拒绝：不挂格式列表，图像只带 MUTABLE_FORMAT（与 vkd3d-proton
 * 满表时的做法相同 [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:363-367]）。 */
#define D3D12_TEXTURE_PANVK_MAX_FORMATS 10

/* 一次建图像参数的 VkImageCreateInfo 与格式列表。pNext 指向本结构的
 * format_list，可显示线性路线时还指向 explicit_mod（显式线性修饰符，行距取建
 * 图像参数的 row_pitch）；视频线性路线同样指向 explicit_mod，但修饰符描述格式的
 * 每一个平面（平面偏移、同一个行距与层距都取建图像参数）；显式修饰符路线按建图像
 * 参数的 modifier 指向 explicit_mod（线性且带行距）或 modifier_list（只含这一项）。
 * 都只在本次调用期间有效，调用方的参数与族表不改。 */
struct d3d12_panvk_image_ci {
   VkImageCreateInfo ci;
   VkImageFormatListCreateInfo format_list;
   VkImageDrmFormatModifierExplicitCreateInfoEXT explicit_mod;
   VkImageDrmFormatModifierListCreateInfoEXT modifier_list;
   VkSubresourceLayout plane_layout;
   VkSubresourceLayout plane_layouts[2];
   VkFormat formats[D3D12_TEXTURE_PANVK_MAX_FORMATS];
   uint64_t modifier_value;
};

/* 建图像参数在换算之前能判的拒绝：为空、格式没有 Vulkan 对应项、资源类型不是
 * 三种纹理之一。写出的原因带对象、字段与取值；同一原因只写第一次。布局类别
 * 掩码与尺寸由 PanVK 一侧判（它写原因）。 */
static bool
d3d12_panvk_image_check_params(const struct d3d12_image_params *params,
                               const char *entry)
{
   if (params == NULL) {
      D3D12_LOG_ONCE("null params",
                     "%s: params is NULL, return E_FAIL (0x80004005)", entry);
      return false;
   }

   if (params->format == PIPE_FORMAT_NONE ||
       d3d12_panvk_vk_format(params->format) == VK_FORMAT_UNDEFINED) {
      D3D12_LOG_ONCE("no Vulkan format",
                     "%s: format %d has no Vulkan counterpart, type %d, "
                     "width %" PRIu64 ", height %u, mips %u, samples %u, "
                     "return E_FAIL (0x80004005)",
                     entry, (int)params->format, (int)params->type,
                     params->width, params->height, params->mip_levels,
                     params->sample_count);
      return false;
   }

   if (params->type != D3D12DDI_RT_TEXTURE1D &&
       params->type != D3D12DDI_RT_TEXTURE2D &&
       params->type != D3D12DDI_RT_TEXTURE3D) {
      D3D12_LOG_ONCE("resource type",
                     "%s: resource type %d is not a 1D, 2D or 3D texture, "
                     "format %d, return E_FAIL (0x80004005)",
                     entry, (int)params->type, (int)params->format);
      return false;
   }

   return true;
}

/* 建图像参数的换算，调用前须经 d3d12_panvk_image_check_params。
 *
 * 类型与尺寸：一维图像的 height 与 depth 都是 1，二维的 depth 是 1，三维的
 * arrayLayers 是 1（三维的深度在 extent.depth）。D3D12 的尺寸上限在描述校验处
 * （16384、2048），这里只按 VkExtent3D 的 32 位字段装。
 *
 * 采样数：D3D12 的 1、2、4、8、16 与 VkSampleCountFlagBits 的对应取值相等，直接
 * 换算；Vulkan 没有 2 采样的取值，PanVK 一侧对 2 采样判不可建。
 *
 * 视图格式表（d3d12_layout_rules_view_formats 的回答）：只在颜色图像上交给
 * Vulkan 的格式列表。列表先放资源格式，再逐项经 d3d12_format_resource_pipe 换成
 * pipe 格式、再换 VkFormat；无类型格式与没有 Vulkan 对应项的格式跳过，重复项只留
 * 一个；超过 D3D12_TEXTURE_PANVK_MAX_FORMATS 时不挂列表。深度模板图像不带列表：
 * D3D12 的深度族里有 R32_FLOAT、X24 这类成员，换成 Vulkan 格式后不能全部与深度
 * 格式构成合法的视图格式列表，深度模板视图按资源格式的深度代表建，族内规则在
 * 前端视图规则处核对。
 *
 * 扩展用途：带 MUTABLE_FORMAT 的图像，资源格式本身缺少用途所需的任一项格式特性
 * （采样、存储、颜色附件、深度模板附件）时加 EXTENDED_USAGE，用途改由视图格式
 * 满足。这与 vkd3d-proton 的 vkd3d_format_needs_extended_usage 相同，只查资源格式
 * 本身 [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:619-638、1061-1063]；不加
 * 时 PanVK 的可建查询按资源格式过滤用途（panvk_physical_device.c 的图像格式
 * 查询），资源格式缺这一特性而视图格式有时会被判不可建。特性按 PanVK 可建查询
 * 所用的 tiling 取：两条线性路线取线性 tiling 的特性，其余取最优 tiling 的特性。 */
static bool
d3d12_panvk_image_fill_ci(struct d3d12_device *dev,
                          const struct d3d12_image_params *params,
                          struct d3d12_panvk_image_ci *out)
{
   const bool depth_stencil =
      (params->usage & D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT) != 0;
   VkImageType type;
   uint32_t height;
   uint32_t depth;
   uint32_t layers;

   switch (params->type) {
   case D3D12DDI_RT_TEXTURE1D:
      type = VK_IMAGE_TYPE_1D;
      height = 1;
      depth = 1;
      layers = params->depth_or_layers;
      break;
   case D3D12DDI_RT_TEXTURE2D:
      type = VK_IMAGE_TYPE_2D;
      height = params->height;
      depth = 1;
      layers = params->depth_or_layers;
      break;
   default:
      type = VK_IMAGE_TYPE_3D;
      height = params->height;
      depth = params->depth_or_layers;
      layers = 1;
      break;
   }

   out->ci = (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = type,
      .format = d3d12_panvk_vk_format(params->format),
      .extent = {
         .width = (uint32_t)params->width,
         .height = height,
         .depth = depth,
      },
      .mipLevels = params->mip_levels,
      .arrayLayers = layers,
      .samples = (VkSampleCountFlagBits)params->sample_count,
      /* tiling 只是占位：PanVK 一侧按布局类别掩码改写副本，本文件不改调用方的
       * 参数，也不保留指向它的指针。 */
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = (VkImageUsageFlags)params->usage,
      .flags = (VkImageCreateFlags)params->create_flags,
   };

   if ((params->create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) != 0) {
      struct panvk_d3d12_format_features features;
      const bool linear =
         params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY ||
         params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR ||
         (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER &&
          params->modifier == DRM_FORMAT_MOD_LINEAR);
      VkFormatFeatureFlags2 required = 0;
      VkFormatFeatureFlags2 supported;

      if (panvk_d3d12_internal_format_features(dev->logical_device,
                                               out->ci.format,
                                               &features) != VK_SUCCESS)
         return false;
      supported = linear ? features.linear_tiling : features.optimal_tiling;
      if ((params->usage & D3D12_IMAGE_USAGE_SAMPLED) != 0)
         required |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;
      if ((params->usage & D3D12_IMAGE_USAGE_STORAGE) != 0)
         required |= VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;
      if ((params->usage & D3D12_IMAGE_USAGE_COLOR_ATTACHMENT) != 0)
         required |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
      if ((params->usage & D3D12_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT) != 0)
         required |= VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;
      if ((supported & required) != required)
         out->ci.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
   }

   /* 可显示线性路线：把建图像参数的行距转交成显式线性修饰符（PanVK 一侧的
    * 路线据此建布局，显示控制器按这一行距取行）。只有这一条掩码读 row_pitch：
    * 其余掩码的行距由 PanVK 按格式与宽度选。 */
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR) {
      out->plane_layout = (VkSubresourceLayout){
         .offset = 0,
         .rowPitch = (VkDeviceSize)params->row_pitch,
      };
      out->explicit_mod =
         (VkImageDrmFormatModifierExplicitCreateInfoEXT){
            .sType =
               VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
            .pNext = out->ci.pNext,
            .drmFormatModifier = DRM_FORMAT_MOD_LINEAR,
            .drmFormatModifierPlaneCount = 1,
            .pPlaneLayouts = &out->plane_layout,
         };
      out->ci.pNext = &out->explicit_mod;
   }

   /* 视频线性路线：修饰符描述格式的每一个平面，偏移、行距与层距都取建图像参数的
    * 布局（各平面同一行距）。两平面的视频格式（NV12、P010）是两个平面，单平面
    * 打包格式（YUY2、AYUV）是一个平面。层数为 1 时层距写 0（Vulkan 只要求多层时
    * 给层距，PanVK 的显式布局按 0 用自然层距）。 */
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR) {
      for (unsigned i = 0; i < params->plane_count; i++) {
         out->plane_layouts[i] = (VkSubresourceLayout){
            .offset = (VkDeviceSize)params->plane_offset[i],
            .rowPitch = (VkDeviceSize)params->row_pitch,
            .arrayPitch = (VkDeviceSize)params->array_pitch,
         };
      }
      out->explicit_mod =
         (VkImageDrmFormatModifierExplicitCreateInfoEXT){
            .sType =
               VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
            .pNext = out->ci.pNext,
            .drmFormatModifier = DRM_FORMAT_MOD_LINEAR,
            .drmFormatModifierPlaneCount = params->plane_count,
            .pPlaneLayouts = out->plane_layouts,
         };
      out->ci.pNext = &out->explicit_mod;
   }

   /* 显式修饰符路线（跨 API 共享的纹理按描述块记下的修饰符重建）：线性且带行距
    * 时按显式修饰符建（单 mip 单层，PanVK 的显式布局前提），其余按只含这一个
    * 修饰符的列表建。修饰符原值由 PanVK 在查询时交回（struct
    * d3d12_texture_info 的 modifier），前端原样转交；PanVK 一侧再核一遍它认识的
    * 三种修饰符。 */
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER) {
      if (params->modifier == DRM_FORMAT_MOD_LINEAR && params->row_pitch != 0) {
         out->plane_layout = (VkSubresourceLayout){
            .offset = 0,
            .rowPitch = (VkDeviceSize)params->row_pitch,
         };
         out->explicit_mod =
            (VkImageDrmFormatModifierExplicitCreateInfoEXT){
               .sType =
                  VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
               .pNext = out->ci.pNext,
               .drmFormatModifier = params->modifier,
               .drmFormatModifierPlaneCount = 1,
               .pPlaneLayouts = &out->plane_layout,
            };
         out->ci.pNext = &out->explicit_mod;
         out->ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
      } else {
         out->modifier_value = params->modifier;
         out->modifier_list =
            (VkImageDrmFormatModifierListCreateInfoEXT){
               .sType =
                  VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
               .pNext = out->ci.pNext,
               .drmFormatModifierCount = 1,
               .pDrmFormatModifiers = &out->modifier_value,
            };
         out->ci.pNext = &out->modifier_list;
         out->ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
      }

      /* 修饰符路线下 tiling 由本文件给（PanVK 一侧按掩码再改写一次副本）。 */
   }

   if (depth_stencil ||
       (params->create_flags & D3D12_IMAGE_CREATE_MUTABLE_FORMAT) == 0 ||
       params->castable_formats == NULL || params->castable_format_count == 0)
      return true;

   /* 列表先放资源格式本身（以资源格式建的视图也必须在列表里，
    * VUID-VkImageViewCreateInfo-pNext-01585），再放表里的有类型格式；无类型格式
    * 不能建视图，跳过（vkd3d-proton 同样跳过 [参考: ext-src/vkd3d-proton/libs/
    * vkd3d/resource.c:326-339]）。 */
   unsigned count = 0;
   bool overflow = false;
   out->formats[count++] = d3d12_panvk_vk_format(params->format);
   for (unsigned i = 0; i < params->castable_format_count; i++) {
      if (d3d12_format_typeless(params->castable_formats[i]))
         continue;
      enum pipe_format pipe =
         d3d12_format_resource_pipe(params->castable_formats[i], false);
      VkFormat format = d3d12_panvk_vk_format(pipe);
      unsigned j;

      if (format == VK_FORMAT_UNDEFINED)
         continue;
      for (j = 0; j < count; j++) {
         if (out->formats[j] == format)
            break;
      }
      if (j < count)
         continue;
      if (count == D3D12_TEXTURE_PANVK_MAX_FORMATS) {
         overflow = true;
         break;
      }
      out->formats[count++] = format;
   }

   if (overflow) {
      d3d12_log_verbose("d3d12_panvk_image_fill_ci: format %d has more than %u "
                        "distinct view formats, the image is mutable without a "
                        "format list",
                        (int)params->format, D3D12_TEXTURE_PANVK_MAX_FORMATS);
      return true;
   }

   if (count > 1) {
      out->format_list = (VkImageFormatListCreateInfo){
         .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
         .pNext = out->ci.pNext,
         .viewFormatCount = count,
         .pViewFormats = out->formats,
      };
      out->ci.pNext = &out->format_list;
   }
   return true;
}

HRESULT
d3d12_panvk_image_query(struct d3d12_device *dev,
                        const struct d3d12_image_params *params,
                        struct d3d12_texture_info *out_info)
{
   struct d3d12_panvk_image_ci local;
   struct panvk_d3d12_image_info info;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (out_info == NULL) {
      D3D12_LOG_ONCE("null out",
                     "%s: out_info is NULL, device %p, return E_FAIL "
                     "(0x80004005)",
                     __func__, (void *)dev);
      return E_FAIL;
   }

   if (!d3d12_panvk_image_check_params(params, __func__) ||
       !d3d12_panvk_image_fill_ci(dev, params, &local))
      return E_FAIL;

   result = panvk_d3d12_internal_image_query(
      dev->logical_device, &local.ci, params->layout_mask, &info);
   if (result != VK_SUCCESS)
      return d3d12_panvk_hr(result);

   *out_info = (struct d3d12_texture_info){
      .size = info.size,
      .alignment = info.alignment,
      .layout = info.layout,
      .plane_count = info.plane_count,
      .modifier = info.modifier,
      .shared_layout_match = info.shared_layout_match,
      .shared_layout_diff = info.shared_layout_diff,
   };
   return S_OK;
}

/* 后端表"能否用显式修饰符"一项：把建图像参数换成 PanVK 收的建图像信息，交给
 * panvk_d3d12_internal_image_explicit_usable 回答。参数为空、设备或逻辑设备不在、
 * 格式没有 Vulkan 对应项时返回假并给一句原因，不写日志（原因由调用方按形状与
 * 原因写一次）。 */
bool
d3d12_panvk_image_explicit_usable(struct d3d12_device *dev,
                                  const struct d3d12_image_params *params,
                                  const char **out_reason)
{
   struct d3d12_panvk_image_ci local;
   const char *reason = NULL;

   if (out_reason != NULL)
      *out_reason = NULL;
   if (dev == NULL || dev->logical_device == NULL || params == NULL ||
       out_reason == NULL)
      return false;

   if (!d3d12_panvk_image_check_params(params, __func__) ||
       !d3d12_panvk_image_fill_ci(dev, params, &local)) {
      *out_reason = "the image parameters are not usable";
      return false;
   }

   if (panvk_d3d12_internal_image_explicit_usable(dev->logical_device, &local.ci,
                                                  &reason) != VK_SUCCESS) {
      *out_reason = reason != NULL
                       ? reason
                       : "the shape is not usable with an explicit modifier";
      return false;
   }

   return true;
}

HRESULT
d3d12_panvk_image_create(struct d3d12_device *dev,
                         const struct d3d12_image_params *params, void *memory,
                         uint64_t offset, void **out_image,
                         uint64_t *out_address)
{
   struct d3d12_panvk_image_ci local;
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (out_image == NULL || out_address == NULL || memory == NULL) {
      D3D12_LOG_ONCE("null output",
                     "%s: out_image is %p, out_address is %p, memory is %p, "
                     "offset %" PRIu64 ", return E_FAIL (0x80004005)",
                     __func__, out_image, (void *)out_address, memory, offset);
      return E_FAIL;
   }

   if (!d3d12_panvk_image_check_params(params, __func__) ||
       !d3d12_panvk_image_fill_ci(dev, params, &local))
      return E_FAIL;

   result = panvk_d3d12_internal_image_create(
      dev->logical_device, &local.ci, params->layout_mask,
      D3D12_PANVK_TO_VK(VkDeviceMemory, memory), offset, &image, &address);
   if (result != VK_SUCCESS)
      return d3d12_panvk_hr(result);

   *out_image = D3D12_PANVK_FROM_VK(image);
   *out_address = address;
   return S_OK;
}

void
d3d12_panvk_image_destroy(struct d3d12_device *dev, void *image)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_image_destroy(dev->logical_device,
                                      D3D12_PANVK_TO_VK(VkImage, image));
}

HRESULT
d3d12_panvk_image_subresource(
   struct d3d12_device *dev, void *image, unsigned plane, unsigned mip_level,
   unsigned array_layer, struct d3d12_texture_subresource_info *out_info)
{
   struct panvk_d3d12_subresource_info info;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (out_info == NULL) {
      D3D12_LOG_ONCE("null out",
                     "%s: out_info is NULL, image %p, plane %u, mip %u, "
                     "layer %u, return E_FAIL (0x80004005)",
                     __func__, image, plane, mip_level, array_layer);
      return E_FAIL;
   }

   result = panvk_d3d12_internal_image_subresource(
      dev->logical_device, D3D12_PANVK_TO_VK(VkImage, image), plane, mip_level,
      array_layer, &info);
   if (result != VK_SUCCESS)
      return d3d12_panvk_hr(result);

   *out_info = (struct d3d12_texture_subresource_info){
      .offset = info.offset,
      .size = info.size,
      .row_pitch = info.row_pitch,
      .depth_pitch = info.depth_pitch,
      .array_pitch = info.array_pitch,
      .afbc_header_offset = info.afbc_header_offset,
      .afbc_header_size = info.afbc_header_size,
   };
   return S_OK;
}

/* 格式能力：pipe 格式换成 Vulkan 格式后交给 PanVK，四组量原样复制进前端的结构。
 *
 * 格式没有 Vulkan 对应项（PIPE_FORMAT_NONE）不是拒绝：换出来的
 * VK_FORMAT_UNDEFINED 在 PanVK 一侧回答全 0，前端据此报"不支持"。pipe 格式的数值
 * 越出 enum pipe_format 时才是拒绝：这样的取值不是格式表能交出的，换成 VkFormat
 * 会读到表外。 */
HRESULT
d3d12_panvk_format_features(struct d3d12_device *dev, uint32_t pipe_format,
                            struct d3d12_format_features *out_info)
{
   struct panvk_d3d12_format_features info;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (out_info == NULL) {
      D3D12_LOG_ONCE("null out",
                     "%s: out_info is NULL, device %p, pipe format %u, return "
                     "E_FAIL (0x80004005)",
                     __func__, (void *)dev, pipe_format);
      return E_FAIL;
   }

   if (pipe_format >= PIPE_FORMAT_COUNT) {
      D3D12_LOG_ONCE("pipe format out of range",
                     "%s: pipe format %u is outside enum pipe_format (0 to "
                     "%u), return E_FAIL (0x80004005)",
                     __func__, pipe_format, PIPE_FORMAT_COUNT - 1);
      return E_FAIL;
   }

   result = panvk_d3d12_internal_format_features(
      dev->logical_device, d3d12_panvk_vk_format((enum pipe_format)pipe_format),
      &info);
   if (result != VK_SUCCESS)
      return d3d12_panvk_hr(result);

   *out_info = (struct d3d12_format_features){
      .optimal_tiling = info.optimal_tiling,
      .linear_tiling = info.linear_tiling,
      .buffer = info.buffer,
      .sample_counts = info.sample_counts,
   };
   return S_OK;
}

/* 视图参数在换算之前能判的拒绝：参数、图像与两个输出为空；视图格式的数值越出
 * enum pipe_format；视图格式没有 Vulkan 对应项；分量映射的四个取值有一个越出表
 * （VkComponentSwizzle 只到 A）。视图维度与图像类型的相容、aspect 与范围由 PanVK
 * 一侧判并写原因（panvk_d3d12_view.c）。写出的原因带对象、字段与取值；同一原因
 * 只写第一次。 */
static bool
d3d12_panvk_image_view_check_params(
   const struct d3d12_image_view_params *params, const char *entry)
{
   if (params == NULL || params->image == NULL) {
      D3D12_LOG_ONCE("null view params",
                     "%s: params is %p, image is %p, return E_FAIL "
                     "(0x80004005)",
                     entry, (const void *)params,
                     params != NULL ? params->image : NULL);
      return false;
   }

   if (params->format >= PIPE_FORMAT_COUNT) {
      D3D12_LOG_ONCE("view format out of range",
                     "%s: view format %u is outside enum pipe_format (0 to "
                     "%u), image %p, type %u, return E_FAIL (0x80004005)",
                     entry, params->format, PIPE_FORMAT_COUNT - 1,
                     params->image, params->type);
      return false;
   }

   if (params->format == PIPE_FORMAT_NONE ||
       d3d12_panvk_vk_format((enum pipe_format)params->format) ==
          VK_FORMAT_UNDEFINED) {
      D3D12_LOG_ONCE("no Vulkan format",
                     "%s: view format %d has no Vulkan counterpart, image %p, "
                     "type %u, aspects 0x%x, return E_FAIL (0x80004005)",
                     entry, (int)params->format, params->image, params->type,
                     params->aspects);
      return false;
   }

   for (unsigned i = 0; i < 4; i++) {
      if (params->components[i] > D3D12_IMAGE_VIEW_SWIZZLE_A) {
         D3D12_LOG_ONCE("component swizzle",
                        "%s: components {%u, %u, %u, %u} have a value outside "
                        "identity to A (0 to %u), image %p, format %d, return "
                        "E_FAIL (0x80004005)",
                        entry, params->components[0], params->components[1],
                        params->components[2], params->components[3],
                        D3D12_IMAGE_VIEW_SWIZZLE_A, params->image,
                        (int)params->format);
         return false;
      }
   }

   return true;
}

/* 视图两项：前端的视图参数换成 PanVK 一侧的视图参数（那里拼出
 * VkImageViewCreateInfo 与它的用途、z 片、最小 LOD 三个扩展结构），建出视图后把
 * 两份 32 字节描述原样复制进前端的结构。用途位、z 片范围与最小 LOD 按数值交。 */
HRESULT
d3d12_panvk_image_view_create(struct d3d12_device *dev,
                              const struct d3d12_image_view_params *params,
                              void **out_view,
                              struct d3d12_image_view_descs *out_descs)
{
   struct panvk_d3d12_image_view_params panvk_params;
   struct panvk_d3d12_image_view_descs panvk_descs;
   VkImageView view = VK_NULL_HANDLE;
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (out_view == NULL || out_descs == NULL) {
      D3D12_LOG_ONCE("null view output",
                     "%s: out_view is %p, out_descs is %p, image is %p, "
                     "return E_FAIL (0x80004005)",
                     __func__, (void *)out_view, (void *)out_descs,
                     params != NULL ? params->image : NULL);
      return E_FAIL;
   }

   if (!d3d12_panvk_image_view_check_params(params, __func__))
      return E_FAIL;

   panvk_params = (struct panvk_d3d12_image_view_params){
      .image = D3D12_PANVK_TO_VK(VkImage, params->image),
      .format = d3d12_panvk_vk_format((enum pipe_format)params->format),
      .type = (VkImageViewType)params->type,
      .aspects = (VkImageAspectFlags)params->aspects,
      .base_mip_level = params->base_mip_level,
      .level_count = params->level_count,
      .base_array_layer = params->base_array_layer,
      .layer_count = params->layer_count,
      .components = {
         .r = (VkComponentSwizzle)params->components[0],
         .g = (VkComponentSwizzle)params->components[1],
         .b = (VkComponentSwizzle)params->components[2],
         .a = (VkComponentSwizzle)params->components[3],
      },
      .usage = (VkImageUsageFlags)params->usage,
      .z_slice_offset = params->z_slice_offset,
      .z_slice_count = params->z_slice_count,
      .min_lod = params->min_lod,
   };

   result = panvk_d3d12_internal_image_view_create(dev->logical_device,
                                                   &panvk_params, &view,
                                                   &panvk_descs);
   if (result != VK_SUCCESS)
      return d3d12_panvk_hr(result);

   memcpy(out_descs->texture, panvk_descs.texture, D3D12_IMAGE_VIEW_DESC_BYTES);
   memcpy(out_descs->storage, panvk_descs.storage, D3D12_IMAGE_VIEW_DESC_BYTES);
   *out_view = D3D12_PANVK_FROM_VK(view);
   return S_OK;
}

void
d3d12_panvk_image_view_destroy(struct d3d12_device *dev, void *view)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_image_view_destroy(dev->logical_device,
                                          D3D12_PANVK_TO_VK(VkImageView, view));
}
