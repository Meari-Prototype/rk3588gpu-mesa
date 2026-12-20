/*
 * Copyright © 2025 Arm Ltd.
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_image.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include <inttypes.h>
#include <string.h>

#include "pan_afbc.h"
#include "pan_props.h"

#include "panvk_android.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_ext_mem_win32.h"
#include "panvk_image.h"
#include "panvk_image_mod_rules.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"
#include "panvk_sample_count.h"
#include "panvk_sparse.h"
#include "panvk_sparse_ops.h"

#include "drm-uapi/drm_fourcc.h"
#include "util/u_atomic.h"
#include "util/u_debug.h"
#include "util/u_drm.h"

#include "vk_format.h"
#include "vk_log.h"
#include "vk_object.h"
#include "vk_util.h"

#ifdef _WIN32
/* WDDM 共享分配在两个前端共用的布局函数：导入图像按导入描述重算布局、导出与
 * D3D12 前端核对布局都经它 */
#include "lib/pan_wddm_shared_layout.h"
#endif

bool
panvk_image_can_use_afbc(
   struct panvk_physical_device *phys_dev, VkFormat fmt,
   VkImageUsageFlags usage, VkImageType type, VkImageTiling tiling,
   VkImageCreateFlags flags)
{
   unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
   enum pipe_format pfmt = vk_format_to_pipe_format(fmt);

   /* Disallow AFBC if either of these is true
    * - PANVK_DEBUG does not have the 'afbc' flag set
    * - storage image views are requested
    * - host image copies are requested
    * - the GPU doesn't support AFBC
    * - the format is not AFBC-able
    * - tiling is set to linear
    * - this is a 1D image
    * - this is a 3D image on a pre-v7 GPU
    * - this is a mutable format image on v7- (format re-interpretation is
    *   not possible on Bifrost hardware)
    * - this is a sparse image
    *
    * Some of these checks are redundant with tests provided by the AFBC mod
    * handler when pan_image_test_props() is called, but we need them because
    * panvk_image_can_use_afbc() is also called from
    * GetPhysicalDeviceImageFormatProperties2() and we don't have enough
    * information to conduct a full image property check in this context.
    */
   return !PANVK_DEBUG(NO_AFBC) &&
          !(usage &
            (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT)) &&
          pan_query_afbc(&phys_dev->kmod.dev->props) &&
          pan_afbc_supports_format(arch, pfmt) &&
          tiling != VK_IMAGE_TILING_LINEAR && type != VK_IMAGE_TYPE_1D &&
          (type != VK_IMAGE_TYPE_3D || arch >= 7) &&
          (!(flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) || arch >= 9) &&
          (!(flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT));
}

static enum mali_texture_dimension
panvk_image_type_to_mali_tex_dim(VkImageType type)
{
   switch (type) {
   case VK_IMAGE_TYPE_1D:
      return MALI_TEXTURE_DIMENSION_1D;
   case VK_IMAGE_TYPE_2D:
      return MALI_TEXTURE_DIMENSION_2D;
   case VK_IMAGE_TYPE_3D:
      return MALI_TEXTURE_DIMENSION_3D;
   default:
      UNREACHABLE("Invalid image type");
   }
}

static struct pan_image_usage
get_iusage(struct panvk_image *image, const VkImageCreateInfo *create_info)
{
   const struct wsi_image_create_info *wsi_info =
      vk_find_struct_const(create_info->pNext, WSI_IMAGE_CREATE_INFO_MESA);
   struct pan_image_usage iusage = {0};

   if (image->vk.usage &
       (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))
      iusage.bind |= PAN_BIND_SAMPLER_VIEW;

   if (image->vk.usage & VK_IMAGE_USAGE_STORAGE_BIT)
      iusage.bind |= PAN_BIND_STORAGE_IMAGE;

   if (image->vk.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
      iusage.bind |= PAN_BIND_DEPTH_STENCIL;

   if (image->vk.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      iusage.bind |= PAN_BIND_RENDER_TARGET;

   /* 稀疏驻留图像按标准块形状逐块绑定（照上游）：pan lib 据此只收 64 KiB 交错
    * 布局；不置位时 pan lib 不给 64K（本树 64K 只给稀疏驻留图像） */
   iusage.standard_sparse_mapping_granularity =
      !!(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT);
   iusage.host_copy =
      !!(image->vk.usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT);
   iusage.legacy_scanout = wsi_info && wsi_info->scanout;
   iusage.wsi = wsi_info != NULL;

   return iusage;
}

static unsigned
get_plane_count(struct panvk_image *image)
{
   bool combined_ds = vk_format_aspects(image->vk.format) ==
                      (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);

   /* Only depth+stencil images can be made multiplanar behind the scene. */
   if (!combined_ds)
      return vk_format_get_plane_count(image->vk.format);

   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);

   /* Z32_S8X24 is not supported on v9+, and we don't want to use it
    * on v7- anyway, because it's less efficient than the multiplanar
    * alternative.
    */
   if (image->vk.format == VK_FORMAT_D32_SFLOAT_S8_UINT)
      return 2;

   assert(image->vk.format == VK_FORMAT_D24_UNORM_S8_UINT);

   /* We can do AFBC(S8) on Valhall and we're thus better off using planar
    * Z24+S8 so we can use AFBC when separateDepthStencilLayouts=true.
    */
   return arch >= 9 ? 2 : 1;
}

static enum pipe_format
select_depth_plane_pfmt(const struct panvk_image *image, uint64_t mod)
{
   switch (image->vk.format) {
   case VK_FORMAT_D24_UNORM_S8_UINT:
      /* We only use packed Z24 when AFBC is involved, to simplify copies on on
       * AFBC resources.
       */
      return drm_is_afbc(mod) ? PIPE_FORMAT_Z24_UNORM_PACKED
                              : PIPE_FORMAT_Z24X8_UNORM;
   case VK_FORMAT_D32_SFLOAT_S8_UINT:
      return PIPE_FORMAT_Z32_FLOAT;
   default:
      UNREACHABLE("Invalid depth+stencil format");
   }
}

static enum pipe_format
select_stencil_plane_pfmt(const struct panvk_image *image)
{
   switch (image->vk.format) {
   case VK_FORMAT_D24_UNORM_S8_UINT:
   case VK_FORMAT_D32_SFLOAT_S8_UINT:
      return PIPE_FORMAT_S8_UINT;
   default:
      UNREACHABLE("Invalid depth+stencil format");
   }
}

static enum pipe_format
select_plane_pfmt(const struct panvk_image *image, uint64_t mod, unsigned plane)
{
   if (panvk_image_is_planar_depth_stencil(image)) {
      return plane > 0 ? select_stencil_plane_pfmt(image)
                       : select_depth_plane_pfmt(image, mod);
   }

   VkFormat plane_format = vk_format_get_plane_format(image->vk.format, plane);
   return vk_format_to_pipe_format(plane_format);
}

/* 图像能不能用修饰符 mod：先按 panvk_image_mod_rules.h 的条件判（建图与绑定导入
 * 内存时换修饰符共用），放行后再交修饰符处理表逐平面判。usage 是选修饰符时的
 * usage | stencil_usage。可用回 NULL，不可用回第一处不满足的条件（英文静态字符串，
 * 写日志用）。 */
static const char *
panvk_image_mod_unusable_reason(const struct panvk_image *image,
                                const struct pan_image_usage *iusage,
                                VkImageUsageFlags usage, uint64_t mod,
                                bool optimal_only)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   const struct panvk_image_mod_facts facts = {
      .arch = pan_arch(phys_dev->kmod.dev->props.gpu_id),
      .debug_linear = PANVK_DEBUG(LINEAR),
      .debug_no_afbc = PANVK_DEBUG(NO_AFBC),
      .tiling = image->vk.tiling,
      .image_type = image->vk.image_type,
      .usage = usage,
      .create_flags = image->vk.create_flags,
      .format_plane_count = vk_format_get_plane_count(image->vk.format),
      .separate_ds_interleaved =
         image->vk.base.device->enabled_features.separateDepthStencilLayouts &&
         panvk_image_is_interleaved_depth_stencil(image),
      .can_alias_yuv_plane = vk_image_can_be_aliased_to_yuv_plane(&image->vk),
   };
   const char *reason;

   switch (panvk_image_mod_rules_check(&facts, mod, &reason)) {
   case PANVK_IMAGE_MOD_RULE_REJECT:
      return reason;
   case PANVK_IMAGE_MOD_RULE_USABLE:
      return NULL;
   case PANVK_IMAGE_MOD_RULE_CHECK_HANDLER:
      break;
   }

   assert(image->vk.tiling == VK_IMAGE_TILING_OPTIMAL ||
          image->vk.tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT);

   /* Defer the rest of the checks to the mod handler. */
   struct pan_image_props iprops = {
      .modifier = mod,
      .dim = panvk_image_type_to_mali_tex_dim(image->vk.image_type),
      .array_size = image->vk.array_layers,
      .nr_samples = image->vk.samples,
      .nr_slices = image->vk.mip_levels,
   };

   for (uint8_t plane = 0; plane < image->plane_count; plane++) {
      iprops.format = select_plane_pfmt(image, mod, plane);
      iprops.extent_px = (struct pan_image_extent){
         .width = vk_format_get_plane_width(image->vk.format, plane,
                                            image->vk.extent.width),
         .height = vk_format_get_plane_height(image->vk.format, plane,
                                              image->vk.extent.height),
         .depth = image->vk.extent.depth,
      };

      enum pan_mod_support supported =
         pan_image_test_props(&phys_dev->kmod.dev->props, &iprops, iusage);
      if (supported == PAN_MOD_NOT_SUPPORTED)
         return "the modifier handler does not support the image format, "
                "size or usage";
      if (supported == PAN_MOD_NOT_OPTIMAL && optimal_only)
         return "the modifier handler reports the modifier as not optimal";
   }

   return NULL;
}

static bool
panvk_image_can_use_mod(struct panvk_image *image,
                        const struct pan_image_usage *iusage, uint64_t mod,
                        bool optimal_only)
{
   return panvk_image_mod_unusable_reason(
             image, iusage, image->vk.usage | image->vk.stencil_usage, mod,
             optimal_only) == NULL;
}

static uint64_t
panvk_image_get_explicit_mod(
   struct panvk_image *image, const struct pan_image_usage *iusage,
   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit)
{
   uint64_t mod = explicit->drmFormatModifier;

   assert(!vk_format_is_depth_or_stencil(image->vk.format));
   assert(image->vk.samples == 1);
   assert(image->vk.array_layers == 1 ||
          (explicit->pPlaneLayouts != NULL &&
           explicit->drmFormatModifierPlaneCount == image->plane_count));
   assert(image->vk.image_type != VK_IMAGE_TYPE_3D);
   assert(panvk_image_can_use_mod(image, iusage, mod, false));

   /* 多层只按显式层距排：pan_layout.c 的显式布局对"层数大于 1 而没有层距"回假
    * （pan_image_layout_init），不在这里先断言的话，建图像在布局那一步失败，
    * 原因只剩一句 VK_ERROR_INITIALIZATION_FAILED。 */
   if (image->vk.array_layers > 1) {
      for (uint32_t plane = 0; plane < image->plane_count; plane++)
         assert(explicit->pPlaneLayouts[plane].arrayPitch != 0);
   }

   return mod;
}

/* 按 pan_format.h 的偏好次序找第一个图像能用、且在 mods 里的修饰符（mod_count 为
 * 0 时不限）；先只收处理表报"最优"的，再放宽。找不到回 DRM_FORMAT_MOD_INVALID */
static uint64_t
panvk_image_find_mod_in_list(struct panvk_image *image,
                             const struct pan_image_usage *iusage,
                             const uint64_t *mods, uint32_t mod_count)
{
   PAN_SUPPORTED_MODIFIERS(supported_mods);

   for (unsigned pass = 0; pass < 2; pass++) {
      for (unsigned i = 0; i < ARRAY_SIZE(supported_mods); ++i) {
         if (!panvk_image_can_use_mod(image, iusage, supported_mods[i],
                                      pass == 0))
            continue;

         if (!mod_count ||
             drm_find_modifier(supported_mods[i], mods, mod_count))
            return supported_mods[i];
      }
   }

   return DRM_FORMAT_MOD_INVALID;
}

static uint64_t
panvk_image_get_mod_from_list(struct panvk_image *image,
                              const struct pan_image_usage *iusage,
                              const uint64_t *mods, uint32_t mod_count)
{
   const uint64_t mod =
      panvk_image_find_mod_in_list(image, iusage, mods, mod_count);

   /* If we reached that point without finding a proper modifier, there's
    * a serious issue. */
   assert(mod != DRM_FORMAT_MOD_INVALID && "Invalid modifier");
   return mod;
}

#ifdef _WIN32
/* 可导出成 D3D 资源的图像的修饰符候选（panvk_image_mod_rules_shareable_mods）：
 * 带外部内存结构、判定入口在修饰符未定时报 EXPORT_RESOURCE 的图像（只有两种不透明
 * 句柄会得到这个结果）才限制，与物理设备查询、建图核对同一个入口、同一组输入。
 * 返回写进 mods 的个数，0 表示不限 */
static uint32_t
panvk_image_export_mod_candidates(const struct panvk_image *image,
                                  const VkImageCreateInfo *pCreateInfo,
                                  uint64_t *mods, uint32_t cap)
{
   const VkExternalMemoryImageCreateInfo *ext_info = vk_find_struct_const(
      pCreateInfo->pNext, EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
   struct panvk_ext_mem_win32_facts facts;
   struct panvk_ext_mem_win32_plan plan;

   if (!ext_info || !ext_info->handleTypes)
      return 0;

   panvk_image_ext_mem_win32_facts(image, false, &facts);
   return panvk_image_mod_rules_shareable_mods(
      panvk_ext_mem_win32_plan(ext_info->handleTypes, &facts, &plan) ==
         PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
      image->vk.tiling, mods, cap);
}

/* 可导出图像在可共享布局表里找不到能用的修饰符：按全部修饰符选，导出时由判定
 * 入口退回只写堆。写一行原因，同一原因前 4 次与之后每 1024 次各写一行 */
static void
panvk_image_log_no_shareable_mod(const struct panvk_image *image)
{
   static unsigned counter;
   const unsigned n = p_atomic_inc_return(&counter);

   if (n <= 4 || (n % 1024) == 0)
      mesa_logw("panvk: vkCreateImage exportable image %p (format %d, %ux%u, "
                "tiling %d, usage 0x%x, flags 0x%x): field modifier has no "
                "usable value in the shareable layout table (linear, 16x16 "
                "u-interleaved, AFBC 0x51); the image picks from all "
                "modifiers and a dedicated export is written as a heap only "
                "(#%u)",
                (const void *)image, (int)image->vk.format,
                image->vk.extent.width, image->vk.extent.height,
                (int)image->vk.tiling, (unsigned)image->vk.usage,
                (unsigned)image->vk.create_flags, n);
}
#endif

static uint64_t
panvk_image_get_mod(struct panvk_image *image,
                    const VkImageCreateInfo *pCreateInfo)
{
   /* 视频图像（解码写出的那张与 DPB）只按线性排：视频单元只认公共层那一种布局，
    * 与 tiling 报 OPTIMAL 还是 LINEAR 无关。视频代码只在
    * Windows 档编（VK/meson.build 的 Windows 块），Linux 来宾档留原有的修饰符选择。 */
#ifdef _WIN32
   if (panvk_image_is_video_usage(image->vk.usage))
      return DRM_FORMAT_MOD_LINEAR;
#endif

   struct pan_image_usage iusage = get_iusage(image, pCreateInfo);

   if (pCreateInfo->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
      const VkImageDrmFormatModifierListCreateInfoEXT *mod_list =
         vk_find_struct_const(pCreateInfo->pNext,
                              IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT);
      const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit_mod =
         vk_find_struct_const(
            pCreateInfo->pNext,
            IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);

      if (explicit_mod)
         return panvk_image_get_explicit_mod(image, &iusage, explicit_mod);

      if (mod_list)
         return panvk_image_get_mod_from_list(image, &iusage,
                   mod_list->pDrmFormatModifiers,
                   mod_list->drmFormatModifierCount);

      assert(!"Missing modifier info");
   }

   /* legacy scanout (images without any external modifier info) should default to LINEAR. */
   if (iusage.legacy_scanout)
      return DRM_FORMAT_MOD_LINEAR;

#ifdef _WIN32
   /* 可导出成 D3D 资源的图像只在可共享布局表里选，D3D 两侧才能按描述块打开成
    * 资源；PANVK_DEBUG=linear、no_afbc 与用途的限制仍然经修饰符规则生效 */
   uint64_t shareable[PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX];
   const uint32_t shareable_count = panvk_image_export_mod_candidates(
      image, pCreateInfo, shareable, ARRAY_SIZE(shareable));

   if (shareable_count != 0) {
      const uint64_t mod = panvk_image_find_mod_in_list(
         image, &iusage, shareable, shareable_count);

      if (mod != DRM_FORMAT_MOD_INVALID)
         return mod;
      panvk_image_log_no_shareable_mod(image);
   }
#endif

   /* 稀疏驻留图像只有 64K 一个候选。修饰符规则或处理表拒绝 64K 时（处理表的原因
    * 由处理表写出）没有可选的修饰符：先按线性排出一份布局，供不检查返回值的查询
    * 入口（栈上的图像对象）读取，panvk_image_init 随后按"修饰符不是 64K"拒绝建图
    * 并写原因，不走 panvk_image_get_mod_from_list 的断言。格式查询对这些组合不报
    * 稀疏驻留。 */
   if (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) {
      const uint64_t mod = panvk_image_find_mod_in_list(image, &iusage, NULL, 0);

      return mod != DRM_FORMAT_MOD_INVALID ? mod : DRM_FORMAT_MOD_LINEAR;
   }

   /* Without external dependencies, pick the best modifier that supports the image. */
   return panvk_image_get_mod_from_list(image, &iusage, NULL, 0);
}

static bool
is_disjoint(const struct panvk_image *image)
{
   assert((image->plane_count > 1 &&
           !vk_format_is_depth_or_stencil(image->vk.format)) ||
          (image->vk.create_flags & VK_IMAGE_CREATE_ALIAS_BIT) ||
          !(image->vk.create_flags & VK_IMAGE_CREATE_DISJOINT_BIT));
   return image->vk.create_flags & VK_IMAGE_CREATE_DISJOINT_BIT;
}

static bool
strict_import(struct panvk_image *image, uint32_t plane)
{
   /* We can't do strict imports for AFBC because a Vulkan-based compositor
    * might be importing buffers from clients that are relying on the old
    * behavior. The only exception is AFBC(YUV) because support for these
    * formats was added after we started enforcing WSI pitch. */
   if (drm_is_afbc(image->vk.drm_format_mod) &&
       !pan_format_is_yuv(image->planes[plane].image.props.format))
      return false;

   return true;
}

static VkResult
panvk_image_init_layouts(struct panvk_image *image,
                         const VkImageCreateInfo *pCreateInfo)
{
   struct panvk_device *dev = to_panvk_device(image->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit_info =
      vk_find_struct_const(
         pCreateInfo->pNext,
         IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);

   const struct pan_mod_handler *mod_handler =
      pan_mod_get_handler(arch, image->vk.drm_format_mod);
   struct pan_image_layout_constraints plane_layout = {
      .offset_B = 0,
   };

   /* 视频图像：布局由公共层算一次（panvk_video_image.c），不合的形状在这里拒绝并写
    * 原因；不是视频用途时这一步不参与，下面的路径与起点逐项相同。
    * 视频代码只在 Windows 档编：Linux 来宾档不引用它，也不回退到
    * 任何视频逻辑，下面的路径与起点逐项相同。
    *
    * 两张摘要先清零：本函数也会在未清零的图像对象上调用（见
    * panvk_GetDeviceImageMemoryRequirements 的栈上对象），两支只填自己那一张。
    * 编码 DPB 的图像每层是一份重建帧，不走公共层的 NV12 布局，它的平面按 PanVK 的
    * 自然排法初始化（视频单元只按摘要里的层距与块偏移寻址）；其余视频用途（解码的
    * 两位与编码输入）只填公共层那一张。 */
#ifdef _WIN32
   memset(&image->video, 0, sizeof(image->video));
   memset(&image->video_enc, 0, sizeof(image->video_enc));

   if (panvk_image_is_encode_dpb_usage(pCreateInfo->usage)) {
      VkResult enc_result =
         panvk_video_enc_image_check_create(pCreateInfo, &image->video_enc);
      if (enc_result != VK_SUCCESS)
         return enc_result;
   } else {
      VkResult video_result =
         panvk_video_image_check_create(pCreateInfo, &image->video);
      if (video_result != VK_SUCCESS)
         return video_result;
   }
#endif

   /* 稀疏驻留图像的层距按块字节数（64 KiB）对齐，每层的 mip 尾按块绑定。64K 布局
    * 的行距本身是 64 KiB 的整数倍，不设 U 形专用的行距对齐（u_tiled.row_align_B）。 */
   if (pCreateInfo->flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)
      plane_layout.array_align_B = panvk_get_sparse_block_desc(pCreateInfo->imageType, pCreateInfo->format).size_B;
   for (uint8_t plane = 0; plane < image->plane_count; plane++) {
      enum pipe_format pfmt =
         select_plane_pfmt(image, image->vk.drm_format_mod, plane);

#ifdef _WIN32
      if (image->video.valid) {
         /* 视频图像按公共层的布局落位：每个平面的层内起点、各平面
          * 共用的行距、层距。单层时公共层给 0（没有层距），PanVK 按自然层距排。
          * 稀疏的字段（array_align_B）留在上面的初值上。 */
         plane_layout.offset_B = image->video.plane_offset_B[plane];
         plane_layout.wsi_row_pitch_B = (uint32_t)image->video.row_pitch_B;
         plane_layout.wsi_array_stride_B = image->video.array_stride_B;
      } else
#endif
      if (explicit_info) {
         plane_layout = (struct pan_image_layout_constraints){
            .offset_B = explicit_info->pPlaneLayouts[plane].offset,
            .wsi_row_pitch_B = explicit_info->pPlaneLayouts[plane].rowPitch,
            /* 层距：调用方给了就按它落位（Vulkan 只要求层数大于 1 时给，
             * 单层时通常为 0，pan_layout.c 按 0 视为没有显式层距）。 */
            .wsi_array_stride_B = explicit_info->pPlaneLayouts[plane].arrayPitch,
         };
      }
#ifdef _WIN32
      else if (image->explicit_row_pitch != 0) {
         /* D3D 纹理句柄的单级单层 LINEAR 图像：按建侧建共享线性纹理的行距落位
          * （panvk_image_init 按 panvk_image_mod_rules_import_linear_pitch 取），
          * 绑定时按描述重算的布局与它相同 */
         plane_layout.wsi_row_pitch_B = image->explicit_row_pitch;
      }
#endif

      image->planes[plane].image = (struct pan_image){
         .props = {
            .modifier = image->vk.drm_format_mod,
            .format = pfmt,
            .dim = panvk_image_type_to_mali_tex_dim(image->vk.image_type),
            .extent_px = {
               .width = vk_format_get_plane_width(image->vk.format, plane,
                                                  image->vk.extent.width),
               .height = vk_format_get_plane_height(image->vk.format, plane,
                                                    image->vk.extent.height),
               .depth = image->vk.extent.depth,
            },
            .array_size = image->vk.array_layers,
            .nr_samples = image->vk.samples,
            .nr_slices = image->vk.mip_levels,
         },
         .mod_handler = mod_handler,
         .planes = {&image->planes[plane].plane},
      };

      plane_layout.strict = strict_import(image, plane);
      if (!pan_image_layout_init(arch, &image->planes[plane].image, 0,
                                 &plane_layout)) {
         return panvk_error(image->vk.base.device,
                            VK_ERROR_INITIALIZATION_FAILED);
      }

#ifdef _WIN32
      if (!image->video.valid && !is_disjoint(image) && !explicit_info)
#else
      if (!is_disjoint(image) && !explicit_info)
#endif
         plane_layout.offset_B += image->planes[plane].plane.layout.data_size_B;
   }

#ifdef _WIN32
   /* 建成后核对：逐平面比 PanVK 落下的偏移、行距与层距与公共层的
    * 布局。不一致时视频单元会写到别处，按驱动内部的不一致回失败。 */
   if (image->video.valid) {
      VkResult check = panvk_video_image_check_layout(image);
      if (check != VK_SUCCESS)
         return check;
   }
#endif

   return VK_SUCCESS;
}

static void
panvk_image_pre_mod_select_meta_adjustments(struct panvk_image *image)
{
   const VkImageAspectFlags aspects = vk_format_aspects(image->vk.format);
   const VkImageUsageFlags all_usage =
      image->vk.usage | image->vk.stencil_usage;

   /* We do image blit/resolve with vk_meta, so when an image is flagged as
    * being a potential transfer source, we also need to add the sampled usage.
    */
   if (image->vk.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
      image->vk.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
   if (image->vk.stencil_usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
      image->vk.stencil_usage |= VK_IMAGE_USAGE_SAMPLED_BIT;

   /* Similarly, image that can be a transfer destination can be attached
    * as a color or depth-stencil attachment by vk_meta. */
   if (image->vk.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) {
      if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
         image->vk.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

      if (aspects & VK_IMAGE_ASPECT_COLOR_BIT)
         image->vk.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   }

   if (image->vk.stencil_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
      image->vk.stencil_usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

   /* vk_meta creates 2D array views of 3D images. */
   if (all_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT &&
       image->vk.image_type == VK_IMAGE_TYPE_3D)
      image->vk.create_flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

   /* Needed for resolve operations. */
   if (image->vk.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      image->vk.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;

   if (image->vk.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT &&
       aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
      image->vk.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;

   if (image->vk.stencil_usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
      image->vk.stencil_usage |= VK_IMAGE_USAGE_SAMPLED_BIT;

   if ((image->vk.usage &
        (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) &&
       vk_format_is_compressed(image->vk.format)) {
      /* We need to be able to create RGBA views of compressed formats for
       * vk_meta copies. */
      image->vk.create_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
   }
}

static void
panvk_image_post_mod_select_meta_adjustments(struct panvk_image *image)
{
   const VkImageAspectFlags aspects = vk_format_aspects(image->vk.format);

   /* If the image didn't end up using AFBC, we should add the storage flag
    * to allow vkmeta to take the compute based copying path. */
   image->vk.usage = panvk_image_mod_rules_post_usage(
      image->vk.usage, (aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0,
      image->vk.drm_format_mod);
}

static uint64_t
panvk_image_get_total_size(const struct panvk_image *image)
{
   uint64_t size = 0;
   for (uint8_t plane = 0; plane < image->plane_count; plane++) {
      const struct pan_image_layout *layout =
         &image->planes[plane].plane.layout;
      size = MAX2(size, layout->slices[0].offset_B + layout->data_size_B);
   }
   return size;
}

static uint64_t
panvk_image_get_sparse_size(const struct panvk_image *image)
{
   struct panvk_device *device = to_panvk_device(image->vk.base.device);
   uint64_t image_size = panvk_image_get_total_size(image);
   uint64_t page_size = panvk_get_gpu_page_size(device);
   return ALIGN_POT(image_size, page_size);
}

#ifdef _WIN32
/* rk3588gpu-win：外部内存导入图像的创建前检查与绑定时改定布局
 * （VK_KHR_external_memory_win32）。
 *
 * 建图：六种 Win32 句柄都收（属性表里的类型）。带纹理句柄（D3D11 的两种与
 * D3D12_RESOURCE）的图像只收二维、单采样、OPTIMAL 与 LINEAR，格式要有对应的
 * DXGI 格式；堆与不透明句柄是整块内存，不限平铺与格式。判定由
 * panvk_ext_mem_win32.h 的纯函数做，这里只取字段、写原因行。带纹理句柄的单级单层
 * LINEAR 图像按建侧的共享线性行距落位（panvk_image_mod_rules_import_linear_pitch）；
 * 可导出成 D3D 资源的图像只在可共享布局表里选修饰符。
 *
 * 绑定：导入的描述与图像对不上就拒绝；D3D 用户态驱动建的纹理与 D3D12 建的资源，
 * 布局一律按导入描述用两个前端共用的 pan_wddm_shared_layout 重算（单级单层与多级
 * 多层同一条路）。LINEAR 图像的布局不换，重算结果与建图时的布局不同即拒绝。描述
 * 的修饰符与建图时选的不同时，先按建图选修饰符的同一组条件核图像能用它；重算后
 * 把图像布局的六项事实交三个打开方共用的纯函数核（描述块来源：修饰符、平面数、
 * 行距、层距、平面 1 起点、按 4 KiB 取整的总长；头部来源：修饰符、行距、总长不
 * 超过分配）。本驱动导出的分配不重算，描述块带二维纹理时按图像自己的布局核同一组。
 *
 * 每次拒绝回 PANVK_IMAGE_EXT_MEM_REJECT，并写一行原因：对象、句柄类型、第一处
 * 不合格的字段与原值。
 */

/* 建图与绑定拒绝外部内存时的返回码。vkCreateImage 的 errorcodes 是
 * OUT_OF_HOST_MEMORY、OUT_OF_DEVICE_MEMORY、COMPRESSION_EXHAUSTED_EXT、
 * INVALID_OPAQUE_CAPTURE_ADDRESS_KHR、UNKNOWN 与 VALIDATION_FAILED，
 * vkBindImageMemory 与 vkBindImageMemory2 的是 OUT_OF_HOST_MEMORY、
 * OUT_OF_DEVICE_MEMORY、UNKNOWN 与 VALIDATION_FAILED（vk.xml 两个命令的
 * errorcodes 属性），都没有 VK_ERROR_INVALID_EXTERNAL_HANDLE（那是
 * vkAllocateMemory 导入的码）。这里的拒绝出自导入的描述与图像对不上、或应用给了
 * 查询不报的组合，不是内存不足，取 VK_ERROR_UNKNOWN（规范：应用给了无效输入或
 * 实现出错）；原因行写出字段与原值 */
#define PANVK_IMAGE_EXT_MEM_REJECT VK_ERROR_UNKNOWN

/* 拒绝一行并回 PANVK_IMAGE_EXT_MEM_REJECT */
static VkResult
panvk_image_import_reject(struct vk_device *dev, const char *object,
                          uint32_t handle_type,
                          const struct panvk_ext_mem_win32_classified *c)
{
   panvk_ext_mem_win32_log_source(object, handle_type, 0, NULL, c);
   return panvk_error(dev, PANVK_IMAGE_EXT_MEM_REJECT);
}

/* 一行像素的字节数：pipe 格式的块字节数与块宽度（压缩格式按块算）。导入的行距
 * 要装得下一行，判据与 panvk_ext_mem_win32_check_pitch 相同 */
static uint32_t
panvk_image_import_min_pitch(enum pipe_format pfmt, uint32_t width)
{
   const struct util_format_description *fmt = util_format_description(pfmt);

   if (fmt == NULL || fmt->block.width == 0)
      return 0;

   return (uint32_t)(util_format_get_blocksize(pfmt) *
                     DIV_ROUND_UP(width, fmt->block.width));
}

void
panvk_image_ext_mem_win32_facts(const struct panvk_image *image,
                                bool modifier_known,
                                struct panvk_ext_mem_win32_facts *out)
{
   *out = (struct panvk_ext_mem_win32_facts){
      .kind = PANVK_EXT_MEM_WIN32_IMAGE,
      .image_type = image->vk.image_type,
      .vk_format = image->vk.format,
      .pipe_format = vk_format_to_pipe_format(image->vk.format),
      .tiling = image->vk.tiling,
      .usage = (uint32_t)(image->app_usage | image->app_stencil_usage),
      .create_flags = image->vk.create_flags,
      .samples = (uint32_t)image->vk.samples,
      .plane_count = image->plane_count,
      .modifier_known = modifier_known,
      .modifier = modifier_known ? image->vk.drm_format_mod : 0,
   };
}

/* 判定入口的拒绝写成原因行（与来源判定同一格式、按原因计数） */
static VkResult
panvk_image_plan_reject(struct vk_device *dev, const char *object,
                        uint32_t handle_type,
                        const struct panvk_ext_mem_win32_plan *plan)
{
   const struct panvk_ext_mem_win32_classified c = {
      .status = plan->status,
      .field = plan->field,
      .value = plan->value,
      .reason = plan->reason,
   };

   return panvk_image_import_reject(dev, object, handle_type, &c);
}

/* 建图的外部内存核对：交判定入口，与物理设备查询同一个函数、同一组参数（修饰
 * 符还没选，按未定）。回 UNSUPPORTED 即拒绝：句柄类型不是恰好一种 Win32 句柄，
 * 或 D3D 纹理句柄的图像不满足 D3D 纹理的条件。不透明句柄与 D3D12 堆不拒绝 */
static VkResult
panvk_image_check_ext_win32(struct panvk_image *image,
                            const VkImageCreateInfo *pCreateInfo)
{
   const VkExternalMemoryImageCreateInfo *ext_info = vk_find_struct_const(
      pCreateInfo->pNext, EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
   struct panvk_ext_mem_win32_facts facts;
   struct panvk_ext_mem_win32_plan plan;

   if (!ext_info || !ext_info->handleTypes)
      return VK_SUCCESS;

   panvk_image_ext_mem_win32_facts(image, false, &facts);
   if (panvk_ext_mem_win32_plan(ext_info->handleTypes, &facts, &plan) ==
       PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED)
      return panvk_image_plan_reject(image->vk.base.device,
                                     "vkCreateImage external memory",
                                     ext_info->handleTypes, &plan);

   return VK_SUCCESS;
}

/* 带 D3D 纹理句柄的 LINEAR 图像在建图时的显式行距（规则见
 * panvk_image_mod_rules_import_linear_pitch）；其余图像回 0，按隐式布局建 */
static uint32_t
panvk_image_import_linear_row_pitch(const struct panvk_image *image,
                                    const VkImageCreateInfo *pCreateInfo)
{
   const VkExternalMemoryImageCreateInfo *ext_info = vk_find_struct_const(
      pCreateInfo->pNext, EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
   const enum pipe_format pfmt = vk_format_to_pipe_format(image->vk.format);

   if (!ext_info || pfmt == PIPE_FORMAT_NONE)
      return 0;

   return panvk_image_mod_rules_import_linear_pitch(
      ext_info->handleTypes, image->vk.tiling, image->vk.image_type,
      image->vk.mip_levels, image->vk.array_layers, image->plane_count,
      util_format_get_stride(pfmt, image->vk.extent.width),
      util_format_get_nblocksy(pfmt, image->vk.extent.height));
}

/* 图像 mip 0 的 WSI 行距，与导入描述里记的行距比较。取唯一的
 * pan_wddm_shared_wsi_row_pitch（可共享布局表的口径：线性为行距，16x16 交错为
 * 交错块行字节除以 16，AFBC 为超级块列数 × 超级块载荷字节 ÷ 超级块高）；修饰符
 * 不在表内时回 0，与任何导入描述都不相等 */
static uint64_t
panvk_image_import_row_pitch(const struct panvk_image *image)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   const struct pan_image *pimg = &image->planes[0].image;

   return pan_wddm_shared_wsi_row_pitch(
      pan_arch(phys_dev->kmod.dev->props.gpu_id), pimg->props.format,
      pimg->props.modifier, &image->planes[0].plane.layout, 0);
}

const char *
panvk_image_shared_layout_diff(const struct panvk_image *image,
                               uint32_t explicit_row_pitch)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   const unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);

   for (uint8_t plane = 0; plane < image->plane_count; plane++) {
      const struct pan_image_props *props = &image->planes[plane].image.props;
      const struct pan_image_layout *layout = &image->planes[plane].plane.layout;
      const bool is_3d = props->dim == MALI_TEXTURE_DIMENSION_3D;
      struct pan_image_layout ref;
      const char *diff;

      if (!pan_wddm_shared_layout(
             arch, props->format, props->dim, props->extent_px.width,
             props->extent_px.height,
             is_3d ? props->extent_px.depth : props->array_size,
             props->nr_slices, props->modifier, explicit_row_pitch, &ref))
         return "the shared layout function rejects the format and modifier";

      diff = pan_wddm_shared_layout_compare(layout, &ref, props->nr_slices,
                                            props->modifier, NULL, NULL, NULL);
      if (diff != NULL)
         return diff;
   }

   return NULL;
}

bool
panvk_image_shared_layout_facts(const struct panvk_image *image,
                                struct pan_wddm_shared_layout_facts *out)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   const struct pan_image_props *props = &image->planes[0].image.props;
   const bool is_3d = props->dim == MALI_TEXTURE_DIMENSION_3D;

   return pan_wddm_shared_layout_facts_of(
      pan_arch(phys_dev->kmod.dev->props.gpu_id), props->format,
      image->vk.drm_format_mod,
      is_3d ? props->extent_px.depth : props->array_size, image->plane_count,
      &image->planes[0].plane.layout,
      image->plane_count > 1 ? &image->planes[1].plane.layout : NULL, out);
}

/* 按导入描述重算单平面图像的布局并换上：修饰符取描述的，格式取图像第一个平面的
 * pipe 格式，宽高、层数与级数取图像的（绑定判定已核它们与描述相同），显式行距
 * 按 panvk_ext_mem_win32_layout_explicit_pitch 取。布局由两个前端共用的
 * pan_wddm_shared_layout 算：建侧（D3D 用户态驱动经 gallium、D3D12 前端经
 * PanVK 并与同一函数核对）对同一组属性算出逐字节相同的布局。
 * 共用函数拒绝时（它自己写一行带字段与取值的日志）回 LAYOUT_NOT_REBUILDABLE，
 * 图像不改。换上之后 explicit_row_pitch 记交给共用函数的那个值，导出与比较布局时
 * 按同一组属性算 */
static enum panvk_ext_mem_win32_status
panvk_image_apply_shared_layout(
   struct panvk_image *image, const struct panvk_ext_mem_win32_import_desc *desc)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   const unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
   const uint64_t mod = desc->modifier;
   const enum pipe_format pfmt = select_plane_pfmt(image, mod, 0);
   struct panvk_image_plane *plane = &image->planes[0];
   struct pan_image_layout layout;

   /* 共用函数先拒掉描述块不能携带的修饰符，之后再取修饰符的处理表 */
   if (!pan_wddm_shared_layout(
          arch, pfmt, panvk_image_type_to_mali_tex_dim(image->vk.image_type),
          image->vk.extent.width, image->vk.extent.height,
          image->vk.array_layers, image->vk.mip_levels, mod,
          panvk_ext_mem_win32_layout_explicit_pitch(desc), &layout))
      return PANVK_EXT_MEM_WIN32_LAYOUT_NOT_REBUILDABLE;

   image->vk.drm_format_mod = mod;
   image->explicit_row_pitch = panvk_ext_mem_win32_layout_explicit_pitch(desc);
   plane->image.props.modifier = mod;
   plane->image.props.format = pfmt;
   plane->image.mod_handler = pan_mod_get_handler(arch, mod);
   plane->plane.layout = layout;

   return PANVK_EXT_MEM_WIN32_OK;
}

/* 绑定导入内存时"图像自己的布局与导入描述不一致"的原因行：导入描述与图像两侧的
 * 修饰符、mip 0 行距与总长都写出，再写第一处不同的项与原因。counter 由调用方按
 * 原因各给一个，前 4 次与之后每 1024 次各写一行 */
static void
panvk_image_log_layout_conflict(unsigned *counter, uint32_t handle_type,
                                const struct panvk_ext_mem_win32_import_desc *desc,
                                const struct panvk_image *image,
                                uint64_t image_pitch, uint64_t image_size,
                                const char *field, const char *reason)
{
   const unsigned n = p_atomic_inc_return(counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_loge("panvk: vkBindImageMemory imported memory rejected: handleType "
             "0x%x (%s), imported modifier 0x%016" PRIx64 " row pitch %u "
             "layout size %" PRIu64 ", image %p modifier 0x%016" PRIx64
             " row pitch %" PRIu64 " layout size %" PRIu64 " (tiling %d): "
             "field %s differs, reason: %s (this reason %u times)",
             handle_type, panvk_ext_mem_win32_handle_type_name(handle_type),
             desc->modifier, desc->pitch, desc->image_size,
             (const void *)image, image->vk.drm_format_mod, image_pitch,
             image_size, (int)image->vk.tiling, field, reason, n);
}

/* 三个打开方共用的纯函数报的第一处差异换成导入的状态 */
static enum panvk_ext_mem_win32_status
panvk_image_layout_diff_status(enum pan_wddm_shared_diff_item item)
{
   switch (item) {
   case PAN_WDDM_SHARED_DIFF_NONE:
      return PANVK_EXT_MEM_WIN32_OK;
   case PAN_WDDM_SHARED_DIFF_MODIFIER:
      return PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_MISMATCH;
   case PAN_WDDM_SHARED_DIFF_ROW_PITCH:
      return PANVK_EXT_MEM_WIN32_LAYOUT_PITCH_MISMATCH;
   case PAN_WDDM_SHARED_DIFF_IMAGE_SIZE:
      return PANVK_EXT_MEM_WIN32_LAYOUT_SIZE_MISMATCH;
   default:
      return PANVK_EXT_MEM_WIN32_LAYOUT_DESC_MISMATCH;
   }
}

/* 图像现在的布局能不能按导入的描述用：取图像布局的六项事实
 * （panvk_image_shared_layout_facts，与导出写描述块同一个函数），描述块来源交
 * pan_wddm_shared_layout_check，头部来源交 pan_wddm_shared_layout_check_head
 * （D3D12 打开方与 gallium 打开描述块来源调同一组纯函数）。合格回 OK；不合格时
 * c 写状态、第一处差异的字段、图像一侧的值与原因，facts 交回图像的事实供原因行 */
static enum panvk_ext_mem_win32_status
panvk_image_check_imported_layout(
   const struct panvk_image *image,
   const struct panvk_ext_mem_win32_import_desc *desc,
   struct pan_wddm_shared_layout_facts *facts,
   struct panvk_ext_mem_win32_classified *c)
{
   struct pan_wddm_shared_diff diff;
   bool ok;

   (void)panvk_image_shared_layout_facts(image, facts);
   ok = desc->has_block
           ? pan_wddm_shared_layout_check(&desc->block, facts, &diff)
           : pan_wddm_shared_layout_check_head(desc->modifier, desc->pitch,
                                               desc->size, facts, &diff);
   if (ok)
      return PANVK_EXT_MEM_WIN32_OK;

   c->status = panvk_image_layout_diff_status(diff.item);
   c->field = diff.field;
   c->value = diff.local;
   c->reason = diff.reason;
   return c->status;
}

/* 本驱动导出的分配：导入方不按描述重算布局（规范要求导入方的建图参数与导出方
 * 相同），但两个进程选出的修饰符仍可能不同（PANVK_DEBUG=linear 或 no_afbc 只在
 * 一侧设置，或两侧驱动版本不同）。描述块带二维纹理时按图像自己的布局核描述块
 * （panvk_image_check_imported_layout，与 D3D 来源重算后的核对同一个函数），不合
 * 写原因并回 PANVK_IMAGE_EXT_MEM_REJECT；描述块只写堆（非专用导出、D3D
 * 表达不了而退回只写堆的专用导出）时没有可核的布局，直接成功 */
static VkResult
panvk_image_check_panvk_import(struct panvk_image *image, uint32_t handle_type,
                               const struct panvk_ext_mem_win32_import_desc *desc)
{
   static unsigned conflicts;
   struct panvk_ext_mem_win32_classified c = { 0 };
   struct pan_wddm_shared_layout_facts facts;

   if (!panvk_ext_mem_win32_import_has_surface(desc))
      return VK_SUCCESS;

   if (panvk_image_check_imported_layout(image, desc, &facts, &c) ==
       PANVK_EXT_MEM_WIN32_OK)
      return VK_SUCCESS;

   panvk_image_log_layout_conflict(
      &conflicts, handle_type, desc, image, facts.row_pitch, facts.image_size,
      c.field,
      c.status == PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_MISMATCH
         ? "the exporting and importing processes picked different "
           "modifiers for the same image parameters (for example "
           "PANVK_DEBUG=linear or no_afbc set on one side only)"
         : c.reason);
   return panvk_error(image->vk.base.device, PANVK_IMAGE_EXT_MEM_REJECT);
}

/* 导入的内存上的图像：核对并改定布局。
 *
 * 本驱动导出的分配不重算，按图像自己的布局核描述块（panvk_image_check_panvk_import）。
 * D3D12 建的堆是整块内存、没有纹理描述，也不重算，只核偏移加
 * 布局总长放得进分配。D3D 用户态驱动建的纹理与 D3D12 建的资源：偏移为 0 → 单平面
 * → 描述与图像的格式、宽高、级数、层数、采样数与平铺相容 → 建侧布局是共用布局
 * （描述块带 CROSS_API）→ LINEAR 图像按描述重算的布局与建图时的布局相同 →
 * 描述的修饰符与建图时选的不同时，按建图时同一组条件
 * 核这张图像能用它 → 按描述重算布局 → 共用纯函数核描述与重算的布局
 * （panvk_image_check_imported_layout）→ 总长放得进 BO → 按新修饰符重新补后置用途。
 * 任何一步不合格都写原因并回 PANVK_IMAGE_EXT_MEM_REJECT，图像保持原有的
 * 布局：绑定失败后应用可能换一块内存再绑。
 */
static VkResult
panvk_image_use_imported_layout(struct panvk_image *image,
                                struct panvk_device_memory *mem,
                                uint64_t offset, bool ms_sub_image)
{
   struct panvk_ext_mem_win32_import_desc desc;
   struct panvk_ext_mem_win32_classified c = { 0 };
   struct vk_device *dev = image->vk.base.device;
   const char *object = "vkBindImageMemory imported memory";
   /* 原因行写导入时的句柄类型（运行时公共代码按导入结构记在内存对象上） */
   const uint32_t handle_type = mem->vk.import_handle_type;
   const enum panvk_ext_mem_win32_source source = mem->win32_import.source;
   const uint64_t bo_size = pan_kmod_bo_size(mem->bo);
   enum panvk_ext_mem_win32_status status;
   const bool imported =
      panvk_ext_mem_win32_import_get(&mem->win32_import, &desc);

   switch (panvk_ext_mem_win32_bind_check_of(imported, source, ms_sub_image)) {
   case PANVK_EXT_MEM_WIN32_BIND_CHECK_NONE:
      return VK_SUCCESS;
   case PANVK_EXT_MEM_WIN32_BIND_CHECK_PANVK_DESC:
      return panvk_image_check_panvk_import(image, handle_type, &desc);
   case PANVK_EXT_MEM_WIN32_BIND_CHECK_HEAP_RANGE: {
      /* D3D12 的堆：整块内存，图像按自己的布局放在应用给的偏移上。按内存
       * 对象的大小（allocationSize）核，不按 BO：规范要求图像落在内存对象
       * 之内（VUID-vkBindImageMemory-size-01049），BO 是共享分配按页取整后
       * 的大小，可能比内存对象大 */
      const uint64_t mem_size = mem->vk.size;
      const uint64_t size = panvk_image_get_total_size(image);

      if (offset > mem_size || size > mem_size - offset) {
         panvk_ext_mem_win32_log_size_handle(object, handle_type, offset + size,
                                             &desc);
         return panvk_error(dev, PANVK_IMAGE_EXT_MEM_REJECT);
      }
      return VK_SUCCESS;
   }
   case PANVK_EXT_MEM_WIN32_BIND_CHECK_REBUILD:
      break;
   }

   status = panvk_ext_mem_win32_check_bind_offset(source, offset);
   if (status != PANVK_EXT_MEM_WIN32_OK) {
      c.status = status;
      c.field = "memoryOffset";
      c.value = offset;
      c.reason = "is not 0, but the imported texture starts at offset 0 of "
                 "its dedicated allocation";
      return panvk_image_import_reject(dev, object, handle_type, &c);
   }

   /* 图像本身能不能按 D3D 纹理用：与建图、查询同一个判定入口（单平面、二维、
    * 两种平铺之一、族表内格式、单采样、不带多采样渲染到单采样与稀疏标志）。
    * 建图时没带外部内存结构的图像在这里第一次核 */
   struct panvk_ext_mem_win32_facts facts;
   struct panvk_ext_mem_win32_plan plan;

   panvk_image_ext_mem_win32_facts(image, true, &facts);
   if (panvk_ext_mem_win32_plan(handle_type, &facts, &plan) !=
       PANVK_EXT_MEM_WIN32_PLAN_IMPORT_OK)
      return panvk_image_plan_reject(dev, object, handle_type, &plan);

   const enum pipe_format pfmt = vk_format_to_pipe_format(image->vk.format);

   const struct panvk_ext_mem_win32_image_info info = {
      .width = image->vk.extent.width,
      .height = image->vk.extent.height,
      .mip_levels = image->vk.mip_levels,
      .array_size = image->vk.array_layers,
      .samples = image->vk.samples,
      .pipe_format = pfmt,
      .min_pitch = panvk_image_import_min_pitch(pfmt, image->vk.extent.width),
      .tiling = image->vk.tiling,
   };

   status = panvk_ext_mem_win32_check_image_layout(&desc, &info, &c);
   if (status != PANVK_EXT_MEM_WIN32_OK)
      return panvk_image_import_reject(dev, object, handle_type, &c);

   status = panvk_ext_mem_win32_check_shared_layout(&desc);
   if (status != PANVK_EXT_MEM_WIN32_OK) {
      c.status = status;
      c.field = "CROSS_API";
      c.value = 0;
      c.reason = "is clear in the description block, so the creator's layout "
                 "differs from the shared layout and cannot be reproduced";
      return panvk_image_import_reject(dev, object, handle_type, &c);
   }

   /* LINEAR 图像的布局应用可见（vkGetImageSubresourceLayout 在绑定前后都可以
    * 取），绑定时不换：建图时已按句柄类型对应的建侧规则落位
    * （panvk_image_mod_rules_import_linear_pitch），这里核按描述重算的布局与它
    * 逐项相同，不同即拒绝。D3D12 前端收到运行时给的行主序行距、且与 64 字节对齐
    * 的行距不同时会走到这里，这种资源只能以 OPTIMAL 图像导入 */
   if (image->vk.tiling == VK_IMAGE_TILING_LINEAR) {
      static unsigned linear_conflicts;
      const char *diff = panvk_image_shared_layout_diff(
         image, panvk_ext_mem_win32_layout_explicit_pitch(&desc));

      if (diff != NULL) {
         panvk_image_log_layout_conflict(
            &linear_conflicts, handle_type, &desc, image,
            panvk_image_import_row_pitch(image),
            panvk_image_get_total_size(image), diff,
            "the layout rebuilt from the imported description differs from "
            "the layout this LINEAR image was created with, and a LINEAR "
            "image keeps its subresource layout across vkBindImageMemory");
         return panvk_error(dev, PANVK_IMAGE_EXT_MEM_REJECT);
      }
   }

   /* 描述的修饰符与建图时选的不同：按建图选修饰符的同一组条件（选修饰符时的
    * 用途）核这张图像能不能用它。建图时排除了 AFBC 的图像（存储或主机拷贝
    * 用途、强制线性、v7 及以下的可变格式、多平面等）不能换成 AFBC，否则主机
    * 拷贝按 AFBC 断言、存储图像写进 AFBC 数据 */
   if (desc.modifier != image->vk.drm_format_mod) {
      const char *unusable = panvk_image_mod_unusable_reason(
         image, &image->mod_iusage,
         image->mod_usage | image->mod_stencil_usage, desc.modifier, false);

      if (unusable != NULL) {
         c.status = PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_NOT_USABLE;
         c.field = "Modifier";
         c.value = desc.modifier;
         c.reason = unusable;
         return panvk_image_import_reject(dev, object, handle_type, &c);
      }
   }

   /* 重算失败或核对不合格时把平面、修饰符与显式行距还原 */
   const struct panvk_image_plane saved_plane = image->planes[0];
   const uint64_t saved_mod = image->vk.drm_format_mod;
   const uint32_t saved_explicit_row_pitch = image->explicit_row_pitch;

   status = panvk_image_apply_shared_layout(image, &desc);
   if (status != PANVK_EXT_MEM_WIN32_OK) {
      c.status = status;
      c.field = "Modifier";
      c.value = desc.modifier;
      c.reason = "with the imported row pitch, mip level and layer counts "
                 "cannot be laid out by the shared layout function";
      return panvk_image_import_reject(dev, object, handle_type, &c);
   }

   const uint64_t size = panvk_image_get_total_size(image);
   struct pan_wddm_shared_layout_facts layout_facts;

   status = panvk_image_check_imported_layout(image, &desc, &layout_facts, &c);
   if (status != PANVK_EXT_MEM_WIN32_OK) {
      image->planes[0] = saved_plane;
      image->vk.drm_format_mod = saved_mod;
      image->explicit_row_pitch = saved_explicit_row_pitch;
      return panvk_image_import_reject(dev, object, handle_type, &c);
   }

   /* BO 的大小是共享分配按页取整后的大小（kmod 导入时取整），与
    * panvk_ext_mem_win32_import_size 同一口径 */
   if (size > bo_size) {
      image->planes[0] = saved_plane;
      image->vk.drm_format_mod = saved_mod;
      image->explicit_row_pitch = saved_explicit_row_pitch;
      panvk_ext_mem_win32_log_size_handle(object, handle_type, size, &desc);
      return panvk_error(dev, PANVK_IMAGE_EXT_MEM_REJECT);
   }

   /* 修饰符换过之后从选修饰符时的用途起重新补后置用途（不是 AFBC 时 vk_meta
    * 可走计算着色器的拷贝，补 STORAGE；换成 AFBC 时去掉建图时按非 AFBC 补的
    * STORAGE），使图像与按这个修饰符建出的图像相同 */
   image->vk.usage = image->mod_usage;
   image->vk.stencil_usage = image->mod_stencil_usage;
   panvk_image_post_mod_select_meta_adjustments(image);

   return VK_SUCCESS;
}
#endif /* _WIN32 */

/* 设备对这个格式不报的采样数取到设备报的采样数，理由见 panvk_sample_count.h。
 * 要在布局、元操作标志与修饰符的选择之前做：它们都读 vk.samples。压缩格式没有
 * 多重采样，不处理。每次取整写一行，前 4 次与之后每 1024 次各写一行。 */
static void
panvk_image_adjust_samples(struct panvk_image *image)
{
   if (image->vk.samples == VK_SAMPLE_COUNT_1_BIT ||
       vk_format_is_compressed(image->vk.format))
      return;

   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);
   const VkSampleCountFlags supported =
      panvk_image_format_sample_counts(phys_dev, image->vk.format);
   const VkSampleCountFlagBits samples =
      panvk_image_storage_samples(image->vk.samples, supported);

   if (samples == image->vk.samples)
      return;

   static unsigned counter;
   const unsigned n = p_atomic_inc_return(&counter);

   if (n <= 4 || (n % 1024) == 0) {
      mesa_logw("panvk: image %p (format %d, %ux%u) asks for %u samples, "
                "which this device does not report for the format (reported "
                "sample counts 0x%x); the image uses %u samples instead (#%u)",
                (const void *)image, (int)image->vk.format,
                image->vk.extent.width, image->vk.extent.height,
                (unsigned)image->vk.samples, (unsigned)supported,
                (unsigned)samples, n);
   }

   image->vk.samples = samples;
}

VkResult
panvk_image_init(struct panvk_image *image,
                 const VkImageCreateInfo *pCreateInfo)
{
   const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit_info =
      vk_find_struct_const(pCreateInfo->pNext,
                           IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);

   /* 应用给的用途：vk_image_init 照 VkImageCreateInfo 写进来，下面补元操作的
    * 位之前记下 */
   image->app_usage = image->vk.usage;
   image->app_stencil_usage = image->vk.stencil_usage;
   image->explicit_row_pitch =
      explicit_info != NULL && explicit_info->pPlaneLayouts != NULL &&
            explicit_info->drmFormatModifierPlaneCount > 0
         ? (uint32_t)explicit_info->pPlaneLayouts[0].rowPitch
         : 0;

   panvk_image_adjust_samples(image);

   /* Needs to happen early for some panvk_image_ helpers to work. */
   image->plane_count = get_plane_count(image);

   /* Add any create/usage flags that might be needed for meta operations.
    * This is run before the modifier selection because some
    * usage/create_flags influence the modifier selection logic. */
   panvk_image_pre_mod_select_meta_adjustments(image);

   /* 选修饰符时的用途，绑定导入内存时换修饰符按它重判 */
   image->mod_usage = image->vk.usage;
   image->mod_stencil_usage = image->vk.stencil_usage;
   image->mod_iusage = get_iusage(image, pCreateInfo);

#ifdef _WIN32
   /* rk3588gpu-win：外部图像（VK_KHR_external_memory_win32 导入）的句柄类型、
    * 布局与格式。不合规的一律回 PANVK_IMAGE_EXT_MEM_REJECT 并写一行原因。 */
   VkResult ext_result = panvk_image_check_ext_win32(image, pCreateInfo);
   if (ext_result != VK_SUCCESS)
      return ext_result;

   if (image->explicit_row_pitch == 0)
      image->explicit_row_pitch =
         panvk_image_import_linear_row_pitch(image, pCreateInfo);
#endif

   /* Now that we've patched the create/usage flags, we can proceed with the
    * modifier selection. */
   image->vk.drm_format_mod = panvk_image_get_mod(image, pCreateInfo);

   /* Some modifiers like AFBC affect some decisions we make for vkmeta, but
    * we don't want to outright prevent these modifiers. If those weren't used,
    * we apply additional flags here. */
   panvk_image_post_mod_select_meta_adjustments(image);

   VkResult result = panvk_image_init_layouts(image, pCreateInfo);
   if (result != VK_SUCCESS)
      return result;

   /* 稀疏驻留图像只在 64K 布局下能按块绑定。修饰符规则只给它留 64K；落到线性
    * （PANVK_DEBUG=linear、LINEAR tiling，或处理表拒绝 64K 后 panvk_image_get_mod
    * 的退路）时拒绝建图，不报一份按块绑定会写错地址的 mip 尾。放在布局之后：不检查
    * 返回值的查询入口（栈上的图像对象）读到的仍是算好的布局。原因只写第一次，之后
    * 计数。 */
   if ((image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) &&
       image->vk.drm_format_mod != DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
      static uint32_t refused;

      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("panvk: sparse residency image refused (object=image "
                   "format=%d extent=%ux%u samples=%u flags=0x%x usage=0x%x "
                   "field=modifier value=0x%" PRIx64 "): only the 64 KiB "
                   "interleaved layout can be bound per sparse block",
                   image->vk.format, image->vk.extent.width,
                   image->vk.extent.height, (unsigned)image->vk.samples,
                   image->vk.create_flags, image->vk.usage,
                   image->vk.drm_format_mod);
      return panvk_error(image->vk.base.device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   return VK_SUCCESS;
}

static void
panvk_image_plane_bind_mem(struct panvk_device *dev,
                           struct panvk_image_plane *plane,
                           struct panvk_device_memory *mem, uint64_t offset)
{
   plane->plane.base = mem->addr.dev + offset;
   plane->mem = mem;
   plane->mem_offset = offset;
}

static void
panvk_image_plane_bind_addr(struct panvk_device *dev,
                            struct panvk_image_plane *plane,
                            uint64_t addr)
{
   plane->plane.base = addr;
}

/* 多采样渲染到单采样的图像另建各采样数的多采样图像。任一张无法创建时销毁已建的、
 * 把 ms_imgs 全部清空并返回错误，调用方随之销毁主图像并让 vkCreateImage 失败
 * （VK_EXT_multisampled_render_to_single_sampled 不改 vkCreateImage 的返回码
 * 集合，建子图像的错误码原样交回） */
static VkResult
create_ms_images(struct panvk_device *dev, struct panvk_image *img,
                 const VkImageCreateInfo *pCreateInfo,
                 const VkAllocationCallbacks *pAllocator)
{
   struct panvk_physical_device *pdev =
      to_panvk_physical_device(dev->vk.physical);

   VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = pCreateInfo->format,
      .type = pCreateInfo->imageType,
      .tiling = pCreateInfo->tiling,
      .usage = pCreateInfo->usage,
      .flags = pCreateInfo->flags,
   };
   VkImageFormatProperties2 properties = {};
   panvk_GetPhysicalDeviceImageFormatProperties2(
      vk_physical_device_to_handle(&pdev->vk), &info, &properties);

   VkImageCreateInfo ms_img_info = *pCreateInfo;

   assert(ms_img_info.flags &
          VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT);
   ms_img_info.flags &=
      ~VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;

   for (uint32_t msaa_idx = 0; msaa_idx < ARRAY_SIZE(img->ms_imgs);
        ++msaa_idx) {
      VkSampleCountFlagBits msaa = 1 << (msaa_idx + 1);

      if ((properties.imageFormatProperties.sampleCounts & msaa) == 0) {
         img->ms_imgs[msaa_idx] = VK_NULL_HANDLE;
         continue;
      }

      ms_img_info.samples = msaa;

      img->ms_imgs[msaa_idx] = VK_NULL_HANDLE;
      VkResult result =
         panvk_CreateImage(panvk_device_to_handle(dev), &ms_img_info,
                           pAllocator, &img->ms_imgs[msaa_idx]);
      if (result != VK_SUCCESS) {
         static uint32_t failed;

         if (p_atomic_inc_return(&failed) == 1)
            mesa_loge("panvk: multisampled-render-to-single-sampled image "
                      "refused (object=image format=%d extent=%ux%u "
                      "flags=0x%x field=samples value=%u): creating the "
                      "multisampled image returned %d",
                      pCreateInfo->format, pCreateInfo->extent.width,
                      pCreateInfo->extent.height, pCreateInfo->flags,
                      (unsigned)msaa, result);
         for (uint32_t i = 0; i < ARRAY_SIZE(img->ms_imgs); ++i) {
            if (i < msaa_idx)
               panvk_DestroyImage(panvk_device_to_handle(dev), img->ms_imgs[i],
                                  pAllocator);
            img->ms_imgs[i] = VK_NULL_HANDLE;
         }
         return result;
      }

      struct panvk_image *res = panvk_image_from_handle(img->ms_imgs[msaa_idx]);
      assert(res->vk.format == img->vk.format);
      assert(res->plane_count == img->plane_count);
      for (uint32_t i = 0; i < res->plane_count; ++i) {
         assert(res->planes[i].image.props.format ==
                img->planes[i].image.props.format);
      }
   }

   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateImage(VkDevice device, const VkImageCreateInfo *pCreateInfo,
                  const VkAllocationCallbacks *pAllocator, VkImage *pImage)
{
   VK_FROM_HANDLE(panvk_device, dev, device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   VkResult result;

   if (panvk_android_is_gralloc_image(pCreateInfo)) {
      return panvk_android_create_gralloc_image(device, pCreateInfo, pAllocator,
                                                pImage);
   }

   if (wsi_common_is_swapchain_image(pCreateInfo)) {
      return wsi_common_create_swapchain_image(&phys_dev->wsi_device,
                                               pCreateInfo,
                                               pImage);
   }

   struct panvk_image *image =
      vk_image_create(&dev->vk, pCreateInfo, pAllocator, sizeof(*image));
   if (!image)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   result = panvk_image_init(image, pCreateInfo);
   if (result != VK_SUCCESS) {
      vk_image_destroy(&dev->vk, pAllocator, &image->vk);
      return result;
   }

   uint64_t size = panvk_image_get_total_size(image);

   /*
    * From the Vulkan spec:
    *
    *    If the size of the resultant image would exceed maxResourceSize, then
    *    vkCreateImage must fail and return VK_ERROR_OUT_OF_DEVICE_MEMORY.
    */
   if (size > UINT32_MAX) {
      result = panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      goto err_destroy_image;
   }

   if (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) {
      uint64_t va_range = panvk_image_get_sparse_size(image);

#ifdef PAN_WDDM
      /* Windows 上每个稀疏图像占一段自己的预留，理由同 panvk_buffer.c 的同一处：
       * 页表更新回调要求一次调用的目的地址同属一段 VidMm 预留。整段按 64 KiB
       * 向上取整，与块形状的粒度相同，图像的各级布局都落在段内。 */
      result = panvk_sparse_reserve(dev, va_range, "image",
                                    &image->sparse.device_address,
                                    &image->sparse.bo);
      if (result != VK_SUCCESS)
         goto err_destroy_image;
#else
      image->sparse.device_address = panvk_as_alloc(dev, va_range,
         pan_choose_gpu_va_alignment(dev->kmod.vm, va_range));
      if (!image->sparse.device_address) {
         result = panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         goto err_destroy_image;
      }
#endif

      for (unsigned plane = 0; plane < image->plane_count; plane++) {
         panvk_image_plane_bind_addr(dev, &image->planes[plane],
                                     image->sparse.device_address);
      }

#ifdef PAN_WDDM
      /* 放在最后，理由与按设备的判定同 panvk_buffer.c 的同一处（见
       * panvk_sparse_map_image_at_create）。 */
      result = panvk_sparse_map_image_at_create(dev, image);
      if (result != VK_SUCCESS) {
         result = panvk_error(dev, result);
         goto err_free_va;
      }
#else
      if ((image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) ||
          PANVK_DEBUG(FORCE_BLACKHOLE)) {
         /* Map last so that we don't have a possibility of getting any more
          * errors, in which case we'd have to unmap.
          */
         result = panvk_map_to_blackhole(dev, image->sparse.device_address,
                                         va_range);
         if (result != VK_SUCCESS) {
            result = panvk_error(dev, result);
            goto err_free_va;
         }
      }
#endif
   }

   if (pCreateInfo->flags &
       VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT) {
      result = create_ms_images(dev, image, pCreateInfo, pAllocator);
      if (result != VK_SUCCESS) {
         /* 主图像已完整建好（含稀疏预留与黑洞映射），ms_imgs 已全部清空：按
          * vkDestroyImage 的同一段拆掉 */
         panvk_DestroyImage(device, panvk_image_to_handle(image), pAllocator);
         return result;
      }
   }

   *pImage = panvk_image_to_handle(image);
   return VK_SUCCESS;

err_free_va:
   if (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) {
#ifdef PAN_WDDM
      pan_kmod_bo_put(image->sparse.bo);
#else
      panvk_as_free(dev, image->sparse.device_address,
                    panvk_image_get_sparse_size(image));
#endif
   }

err_destroy_image:
   vk_image_destroy(&dev->vk, pAllocator, &image->vk);
   return result;
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyImage(VkDevice _device, VkImage _image,
                   const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_image, image, _image);

   if (!image)
      return;

   if (image->vk.create_flags &
       VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT) {
      for (uint32_t i = 0; i < ARRAY_SIZE(image->ms_imgs); ++i) {
         panvk_DestroyImage(_device, image->ms_imgs[i], pAllocator);
      }
   }

   if (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) {
#ifdef PAN_WDDM
      /* 身份 BO 的分配先销毁，再按预留起点整段 Free，段里的映射随之放掉，不再
       * 逐个 UNMAP（理由同 panvk_buffer.c 的销毁一处）。D3D12 一侧要先等最后
       * 一次绑定的完成点。 */
      pan_kmod_bo_put(image->sparse.bo);
      image->sparse.bo = NULL;
#else
      uint64_t va_range = panvk_image_get_sparse_size(image);

      struct pan_kmod_vm_op unmap = {
         .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
         .va = {
            .start = image->sparse.device_address,
            .size = va_range,
         },
      };
      ASSERTED int ret = pan_kmod_vm_bind(
         device->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &unmap, 1);
      assert(!ret);

      panvk_as_free(device, image->sparse.device_address, va_range);
#endif
   }

   vk_image_destroy(&device->vk, pAllocator, &image->vk);
}

static void
get_image_subresource_layout(const struct panvk_image *image,
                             const VkImageSubresource2 *subres2,
                             VkSubresourceLayout2 *layout2)
{
   const VkImageSubresource *subres = &subres2->imageSubresource;
   VkSubresourceLayout *layout = &layout2->subresourceLayout;

#ifdef _WIN32
   /* 编码 DPB 图像：一层是一份重建帧（FBC 头、FBC 体、缩略帧与同位运动矢量），不是
    * NV12 的两个平面，没有可按平面报的行距与偏移。规范允许实现把 DPB 槽的不透明
    * 元数据放进图像本身（videocoding.adoc 的 DPB 一节："the implementation may: also
    * maintain opaque metadata ... stored ... as part of the video picture resource"），
    * 这一层内容因此对应用不是平面数据；本实现按"没有可用的布局"报全 0，不按平面
    * 编一份与内存不符的 NV12 布局。同一原因只写第一行，此后不再写。 */
   if (image->video_enc.valid) {
      static uint32_t count;
      VkSubresourceHostMemcpySize *memcpy_size =
         vk_find_struct(layout2->pNext, SUBRESOURCE_HOST_MEMCPY_SIZE);

      memset(layout, 0, sizeof(*layout));
      if (memcpy_size != NULL)
         memcpy_size->size = 0;

      if (p_atomic_inc_return(&count) == 1) {
         mesa_logw("panvk: image subresource layout not reported for an encode "
                   "DPB image (object=image 0x%p, format=%d, extent=%ux%u, "
                   "layers=%u, codec=%u, layerStride=%llu B); its layers hold "
                   "the driver's reconstruction data rather than planes; later "
                   "images are not logged",
                   (const void *)image, (int)image->vk.format,
                   image->vk.extent.width, image->vk.extent.height,
                   image->vk.array_layers, image->video_enc.codec,
                   (unsigned long long)image->video_enc.layer_stride_B);
      }
      return;
   }
#endif

   unsigned plane = panvk_plane_index(image, subres->aspectMask);
   assert(plane < PANVK_MAX_PLANES);

   const struct pan_image_slice_layout *slice_layout =
      &image->planes[plane].plane.layout.slices[subres->mipLevel];

   layout->offset =
      slice_layout->offset_B +
      (subres->arrayLayer * image->planes[plane].plane.layout.array_stride_B);
   layout->size = slice_layout->size_B;
   layout->arrayPitch = image->planes[plane].plane.layout.array_stride_B;

   if (drm_is_afbc(image->vk.drm_format_mod)) {
      /* row/depth pitch expressed in (AFBC superblocks * payload size).
       *
       * 每个平面是一张单平面的 pan_image（panvk_image_init_layouts 只填它的
       * planes[0]），平面下标因此按 0 传。按图像级的平面下标传时，带模板的深度
       * 格式拆成两个平面后，模板平面（S8_UINT，格式平面数 1）的下标 1 不满足
       * pan_image_get_wsi_row_pitch 的断言，断言关闭时 AFBC 的行距函数读到空的
       * planes[1]。 */
      layout->rowPitch = pan_image_get_wsi_row_pitch(
         &image->planes[plane].image, 0, subres->mipLevel);
      layout->depthPitch = slice_layout->afbc.surface_stride_B;
   } else {
      layout->rowPitch = slice_layout->tiled_or_linear.row_stride_B;
      layout->depthPitch = slice_layout->tiled_or_linear.surface_stride_B;
   }

   VkSubresourceHostMemcpySize *memcpy_size =
      vk_find_struct(layout2->pNext, SUBRESOURCE_HOST_MEMCPY_SIZE);
   if (memcpy_size) {
      /* When copying to/from a D24S8 image, we can't use the normal memcpy
       * path because we need to interleave the depth/stencil components. For
       * the stencil aspect, the copied data only needs 1 byte/px instead of 4.
       */
      if (image->vk.format == VK_FORMAT_D24_UNORM_S8_UINT &&
          image->plane_count == 1) {
         switch (subres->aspectMask) {
            case VK_IMAGE_ASPECT_DEPTH_BIT:
               memcpy_size->size = slice_layout->size_B;
               break;
            case VK_IMAGE_ASPECT_STENCIL_BIT:
               memcpy_size->size = slice_layout->size_B / 4;
               break;
            default:
               UNREACHABLE("invalid aspect");
         }
      } else {
         memcpy_size->size = slice_layout->size_B;
      }
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetImageSubresourceLayout2(VkDevice device, VkImage image,
                                 const VkImageSubresource2 *pSubresource,
                                 VkSubresourceLayout2 *pLayout)
{
   VK_FROM_HANDLE(panvk_image, img, image);

   get_image_subresource_layout(img, pSubresource, pLayout);
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetDeviceImageSubresourceLayoutKHR(
   VkDevice device, const VkDeviceImageSubresourceInfoKHR *pInfo,
   VkSubresourceLayout2KHR *pLayout)
{
   VK_FROM_HANDLE(panvk_device, dev, device);
   struct panvk_image image = {0};

   vk_image_init(&dev->vk, &image.vk, pInfo->pCreateInfo);
   panvk_image_init(&image, pInfo->pCreateInfo);
   get_image_subresource_layout(&image, pInfo->pSubresource, pLayout);
   vk_image_finish(&image.vk);
}

static uint64_t
panvk_image_get_sparse_binding_granularity(struct panvk_image *image)
{
   struct panvk_device *dev = to_panvk_device(image->vk.base.device);

   assert(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT);

   if (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)
      return panvk_get_sparse_block_desc(image->vk.image_type, image->vk.format).size_B;

   return panvk_get_gpu_page_size(dev);
}

static void
append_ms_to_ss_memory_reqs(VkMemoryRequirements2 *pMemoryRequirements,
                            const VkMemoryRequirements2 *append)
{
   pMemoryRequirements->memoryRequirements.alignment =
      MAX2(pMemoryRequirements->memoryRequirements.alignment,
           append->memoryRequirements.alignment);
   /* After the previous images, align this images start properly. */
   pMemoryRequirements->memoryRequirements.size =
      align(pMemoryRequirements->memoryRequirements.size,
            append->memoryRequirements.alignment);
   pMemoryRequirements->memoryRequirements.size +=
      append->memoryRequirements.size;
   pMemoryRequirements->memoryRequirements.memoryTypeBits &=
      append->memoryRequirements.memoryTypeBits;
   assert(pMemoryRequirements->memoryRequirements.memoryTypeBits != 0);
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetImageMemoryRequirements2(VkDevice device,
                                  const VkImageMemoryRequirementsInfo2 *pInfo,
                                  VkMemoryRequirements2 *pMemoryRequirements)
{
   VK_FROM_HANDLE(panvk_image, image, pInfo->image);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(image->vk.base.device->physical);

   /* For sparse resources alignment specifies binding granularity, rather than
    * the alignment requirement. It's up to us to satisfy the alignment
    * requirement when allocating the VA range.
    */
   const bool sparse =
      (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0;
   uint64_t alignment =
      sparse ? panvk_image_get_sparse_binding_granularity(image) : 4096;
   const VkImagePlaneMemoryRequirementsInfo *plane_info =
      vk_find_struct_const(pInfo->pNext, IMAGE_PLANE_MEMORY_REQUIREMENTS_INFO);
   const bool disjoint = is_disjoint(image);
   const VkImageAspectFlags aspects =
      plane_info ? plane_info->planeAspect : image->vk.aspects;
   uint8_t plane = panvk_plane_index(image, aspects);
   uint64_t size_non_sparse =
      disjoint ? image->planes[plane].plane.layout.data_size_B :
      panvk_image_get_total_size(image);

#ifdef _WIN32
   /* 视频图像：对齐取 64 KiB，大小取公共层布局的总大小与 PanVK 算出的较大者。
    * PanVK 按平面高度算，公共层按对齐高度算，
    * 两者可以只差几十行；取大者保证按布局寻址的每一个平面与层都装得下。非稀疏时
    * 大小另按这个对齐向上取整（与 D3D12 同一口径），稀疏时按绑定的粒度取整，见下式。
    * 编码 DPB 图像同理：大小取摘要里的层距乘层数（已按 64 KiB 取整）。 */
   if (image->video.valid || image->video_enc.valid) {
      size_non_sparse = MAX2(size_non_sparse, image->video.valid
                                                ? image->video.total_size_B
                                                : image->video_enc.total_size_B);
      if (!sparse) {
         alignment = PANVK_VIDEO_IMAGE_ALIGNMENT;
         size_non_sparse = align64(size_non_sparse, alignment);
      }
   }
#endif

   /* 稀疏按绑定的粒度取整；其余（含上面已取整的视频图像，Windows 档才有）用算出的
    * 值。普通图像逐项不变。 */
   const uint64_t size = sparse ? align64(size_non_sparse, alignment)
                                : size_non_sparse;

   pMemoryRequirements->memoryRequirements.memoryTypeBits =
      BITFIELD_MASK(phys_dev->memory.type_count);
   pMemoryRequirements->memoryRequirements.alignment = alignment;
   pMemoryRequirements->memoryRequirements.size = size;

   vk_foreach_struct_const(ext, pMemoryRequirements->pNext) {
      switch (ext->sType) {
      case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS: {
         VkMemoryDedicatedRequirements *dedicated = (void *)ext;
         /* 导入的 D3D 纹理与 D3D12 资源只能专用分配（与物理设备查询侧报的
          * DEDICATED_ONLY 同一组句柄类型） */
         dedicated->requiresDedicatedAllocation =
            vk_image_is_android_hardware_buffer(&image->vk) ||
            panvk_ext_mem_win32_image_requires_dedicated(
               image->vk.external_handle_types);
         dedicated->prefersDedicatedAllocation = dedicated->requiresDedicatedAllocation;
         break;
      }
      default:
         vk_debug_ignored_stype(ext->sType);
         break;
      }
   }

   if (image->vk.create_flags &
       VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT) {
      for (uint32_t i = 0; i < ARRAY_SIZE(image->ms_imgs); ++i) {
         if (image->ms_imgs[i] == VK_NULL_HANDLE)
            continue;

         VkImageMemoryRequirementsInfo2 info = *pInfo;
         info.image = image->ms_imgs[i];

         VkMemoryRequirements2 sub_reqs_2 = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
            .memoryRequirements = {},
         };
         panvk_GetImageMemoryRequirements2(device, &info, &sub_reqs_2);
         append_ms_to_ss_memory_reqs(pMemoryRequirements, &sub_reqs_2);
      }
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetDeviceImageMemoryRequirements(VkDevice device,
                                       const VkDeviceImageMemoryRequirements *pInfo,
                                       VkMemoryRequirements2 *pMemoryRequirements)
{
   VK_FROM_HANDLE(panvk_device, dev, device);

   /* Make a copy so we can turn off the ms2ss flag. */
   VkDeviceImageMemoryRequirements info = *pInfo;
   VkImageCreateInfo create_info = *(pInfo->pCreateInfo);
   create_info.flags &=
      ~VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
   info.pCreateInfo = &create_info;

   struct panvk_image image;
   vk_image_init(&dev->vk, &image.vk, &create_info);
   panvk_image_init(&image, &create_info);

   VkImageMemoryRequirementsInfo2 info2 = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
      .image = panvk_image_to_handle(&image),
   };
   panvk_GetImageMemoryRequirements2(device, &info2, pMemoryRequirements);
   vk_image_finish(&image.vk);

   if (pInfo->pCreateInfo->flags &
       VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT) {
      for (uint32_t msaa_idx = 0; msaa_idx < ARRAY_SIZE(image.ms_imgs);
           ++msaa_idx) {
         /* idx 0 has sample count 2, 1 has sample count 4, ... */
         create_info.samples = 1 << (msaa_idx + 1);
         create_info.flags &=
            ~VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;

         VkMemoryRequirements2 msaa_reqs = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
            .memoryRequirements = {},
         };
         panvk_GetDeviceImageMemoryRequirements(device, &info, &msaa_reqs);
         append_ms_to_ss_memory_reqs(pMemoryRequirements, &msaa_reqs);
      }
   }
}

/* See Vulkan spec, 35.4.3. Standard Sparse Image Block Shapes for details */
enum {
   STANDARD_SPARSE_BLOCK_SIZE_B = 65536,
};

/* Sparse block extents, in texel blocks, single sample.
 * Indexed by log2(texel block size in bytes).
 * See Vulkan spec, 35.4.3. Standard Sparse Image Block Shapes for details. */
static struct VkExtent3D standard_sparse_2d_blocks[] = {
   /*  1 */ {256, 256, 1},
   /*  2 */ {256, 128, 1},
   /*  4 */ {128, 128, 1},
   /*  8 */ {128, 64, 1},
   /* 16 */ {64, 64, 1},
};

struct panvk_sparse_block_desc
panvk_get_sparse_block_desc(VkImageType type, VkFormat format)
{
   const struct util_format_description *fmt_desc = vk_format_description(format);

   uint32_t texel_block_size_B = fmt_desc->block.bits / 8;

   switch (type) {
   case VK_IMAGE_TYPE_2D: {
      if (!util_is_power_of_two_nonzero(texel_block_size_B))
         break;

      uint32_t texel_block_size_B_log2 = util_logbase2(texel_block_size_B);
      if (texel_block_size_B_log2 >= ARRAY_SIZE(standard_sparse_2d_blocks))
         break;
      struct VkExtent3D extent = standard_sparse_2d_blocks[texel_block_size_B_log2];

      assert(extent.width * extent.height * extent.depth * texel_block_size_B == STANDARD_SPARSE_BLOCK_SIZE_B);

      extent.width *= fmt_desc->block.width;
      extent.height *= fmt_desc->block.height;
      extent.depth *= fmt_desc->block.depth;

      return (struct panvk_sparse_block_desc){
         .extent = extent,
         .size_B = STANDARD_SPARSE_BLOCK_SIZE_B,
         .standard = true,
      };
   }

   default:
      break;
   }

   return (struct panvk_sparse_block_desc){};
}

VkSparseImageFormatProperties
panvk_get_sparse_image_fmt_props(VkImageType type, VkFormat format)
{
   struct panvk_sparse_block_desc sblock_desc = panvk_get_sparse_block_desc(type, format);
   if (!panvk_sparse_block_is_valid(sblock_desc))
      return (VkSparseImageFormatProperties){};

   VkSparseImageFormatProperties fmt_props = {};
   fmt_props.aspectMask = vk_format_aspects(format);
   fmt_props.imageGranularity = sblock_desc.extent;
   /* 宽高不是块形状整数倍的级与其后各级进 mip 尾（sparsemem.adoc 的
    * ALIGNED_MIP_SIZE 与 residencyAlignedMipSize，规范允许实现报这一位），物理
    * 设备相应报 residencyAlignedMipSize。与上游不同，上游 64K 下不报这一位：这里
    * 保留它，mip 尾的起点与 D3D12 平铺层级 1 的打包起点（第一个有一边不是块尺寸
    * 整数倍的级）相同。 */
   fmt_props.flags |= VK_SPARSE_IMAGE_FORMAT_ALIGNED_MIP_SIZE_BIT;
   if (!sblock_desc.standard)
      fmt_props.flags |= VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT;
   return fmt_props;
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetImageSparseMemoryRequirements2(
   VkDevice device, const VkImageSparseMemoryRequirementsInfo2 *pInfo,
   uint32_t *pSparseMemoryRequirementCount,
   VkSparseImageMemoryRequirements2 *pSparseMemoryRequirements)
{
   VK_FROM_HANDLE(panvk_image, image, pInfo->image);
   VK_OUTARRAY_MAKE_TYPED(VkSparseImageMemoryRequirements2, out, pSparseMemoryRequirements,
                          pSparseMemoryRequirementCount);

   if (!(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT))
      return;

   /* We only support single-plane images right now. See
    * https://gitlab.freedesktop.org/panfrost/mesa/-/issues/243 details. */
   unsigned plane_idx = 0;

   struct panvk_sparse_block_desc sblock = panvk_get_sparse_block_desc(image->vk.image_type, image->vk.format);
   assert(panvk_sparse_block_is_valid(sblock));

   struct panvk_image_plane *plane = &image->planes[plane_idx];

   /* mip 尾按 sparsemem.adoc 的 ALIGNED_MIP_SIZE 规则算：第一个宽或高不是块形状
    * 整数倍的级与其后各级进 mip 尾（判定与不照上游的原因见
    * panvk_sparse_ops_mip_tail）。级数不超过布局的 MAX_MIP_LEVELS。 */
   struct panvk_sparse_level levels[MAX_MIP_LEVELS];
   const uint32_t level_count =
      MIN2(plane->image.props.nr_slices, ARRAY_SIZE(levels));

   for (uint32_t level = 0; level < level_count; level++) {
      levels[level] = (struct panvk_sparse_level){
         .width = u_minify(plane->image.props.extent_px.width, level),
         .height = u_minify(plane->image.props.extent_px.height, level),
         .offset = plane->plane.layout.slices[level].offset_B,
      };
   }

   struct panvk_sparse_mip_tail tail;
   panvk_sparse_ops_mip_tail(levels, level_count, sblock.extent.width,
                             sblock.extent.height,
                             plane->plane.layout.array_stride_B, &tail);

   vk_outarray_append_typed(VkSparseImageMemoryRequirements2, &out, p) {
      p->memoryRequirements = (VkSparseImageMemoryRequirements){
         .formatProperties = panvk_get_sparse_image_fmt_props(image->vk.image_type, image->vk.format),
         .imageMipTailFirstLod = tail.first_lod,
         .imageMipTailSize = tail.size,
         .imageMipTailOffset = tail.offset,
         .imageMipTailStride = tail.stride,
      };
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetDeviceImageSparseMemoryRequirements(VkDevice device,
                                             const VkDeviceImageMemoryRequirements *pInfo,
                                             uint32_t *pSparseMemoryRequirementCount,
                                             VkSparseImageMemoryRequirements2 *pSparseMemoryRequirements)
{
   VK_FROM_HANDLE(panvk_device, dev, device);

   struct panvk_image image;
   vk_image_init(&dev->vk, &image.vk, pInfo->pCreateInfo);
   panvk_image_init(&image, pInfo->pCreateInfo);

   VkImageSparseMemoryRequirementsInfo2 info2 = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2,
      .image = panvk_image_to_handle(&image),
   };
   panvk_GetImageSparseMemoryRequirements2(device, &info2,
      pSparseMemoryRequirementCount, pSparseMemoryRequirements);
   vk_image_finish(&image.vk);
}

static VkResult panvk_image_bind_mem(struct panvk_device *dev,
                                     struct panvk_image *image,
                                     struct panvk_device_memory *mem,
                                     uint64_t offset,
                                     const VkBindImagePlaneMemoryInfo *plane_info,
                                     bool ms_sub_image);

/* 把图像各平面恢复为未绑定，绑定半途失败时用 */
static void
panvk_image_unbind_planes(struct panvk_image *image)
{
   for (unsigned plane = 0; plane < image->plane_count; plane++) {
      image->planes[plane].plane.base = 0;
      image->planes[plane].mem = NULL;
      image->planes[plane].mem_offset = 0;
   }
}

/* 多采样渲染到单采样的主图像绑定之后，把各采样数的子图像依次排在主图像内存要求
 * 的尾部（主图像的内存要求已把它们算进去）。子图像是驱动内部的对象，按
 * ms_sub_image 绑定，不做导入布局核对（panvk_ext_mem_win32_bind_check_of）。任一
 * 张绑定失败时把已绑的子图像恢复为未绑定并交回错误，调用方随之恢复主图像 */
static VkResult
bind_ms_images(struct panvk_device *dev, struct panvk_image *image,
               struct panvk_device_memory *mem, uint64_t offset)
{
   uint64_t total_size = 0;
   {
      VkImageMemoryRequirementsInfo2 reqs_info = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
         .image = panvk_image_to_handle(image),
      };
      VkMemoryRequirements2 reqs2 = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
         .memoryRequirements = {},
      };
      panvk_GetImageMemoryRequirements2(panvk_device_to_handle(dev), &reqs_info,
                                        &reqs2);

      total_size = reqs2.memoryRequirements.size;
   }

   uint64_t sub_sz[ARRAY_SIZE(image->ms_imgs)];
   uint64_t sub_al[ARRAY_SIZE(image->ms_imgs)];

   for (uint32_t i = 0; i < ARRAY_SIZE(image->ms_imgs); ++i) {
      if (image->ms_imgs[i] == VK_NULL_HANDLE) {
         sub_sz[i] = 0;
         sub_al[i] = 1;
         continue;
      }

      VkImageMemoryRequirementsInfo2 reqs_info = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
         .image = image->ms_imgs[i],
      };
      VkMemoryRequirements2 reqs2 = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
         .memoryRequirements = {},
      };
      panvk_GetImageMemoryRequirements2(panvk_device_to_handle(dev), &reqs_info,
                                        &reqs2);

      sub_sz[i] = reqs2.memoryRequirements.size;
      sub_al[i] = reqs2.memoryRequirements.alignment;
   }

   /*
    *           sub_imgs_aligned_size
    *        ----------------------------
    * [ base, sub_0, sub_1, sub_2, sub_3 ]
    *  -->-> -->->       ...      ------>
    *  sz a  sz a                size only
    */
   uint64_t sub_imgs_aligned_size = 0;
   for (uint32_t i = 0; i < ARRAY_SIZE(image->ms_imgs); ++i) {
      sub_imgs_aligned_size += sub_sz[i];
      if (i < ARRAY_SIZE(image->ms_imgs) - 1) {
         sub_imgs_aligned_size = align(sub_imgs_aligned_size, sub_al[i + 1]);
      }
   }

   uint64_t sub_image_offset = offset + total_size - sub_imgs_aligned_size;

   for (uint32_t i = 0; i < ARRAY_SIZE(image->ms_imgs); ++i) {
      if (image->ms_imgs[i] == VK_NULL_HANDLE)
         continue;

      sub_image_offset = align(sub_image_offset, sub_al[i]);

      const VkResult res = panvk_image_bind_mem(
         dev, panvk_image_from_handle(image->ms_imgs[i]), mem,
         sub_image_offset, NULL, true);
      if (res != VK_SUCCESS) {
         static uint32_t failed;

         if (p_atomic_inc_return(&failed) == 1)
            mesa_loge("panvk: vkBindImageMemory rejected: object=image "
                      "format=%d extent=%ux%u, field=ms_imgs[%u] value=%u "
                      "(sample count), reason: binding the internal "
                      "multisampled image returned %d",
                      image->vk.format, image->vk.extent.width,
                      image->vk.extent.height, i, 2u << i, res);
         for (uint32_t j = 0; j < i; ++j) {
            if (image->ms_imgs[j] != VK_NULL_HANDLE)
               panvk_image_unbind_planes(
                  panvk_image_from_handle(image->ms_imgs[j]));
         }
         return res;
      }

      sub_image_offset += sub_sz[i];
   }

   return VK_SUCCESS;
}

/* 绑定一张图像到已解析出的内存。ms_sub_image 为真表示多采样渲染到单采样的驱动
 * 内部子图像（见 bind_ms_images）。plane_info 只对 DISJOINT 图像有意义 */
static VkResult
panvk_image_bind_mem(struct panvk_device *dev, struct panvk_image *image,
                     struct panvk_device_memory *mem, uint64_t offset,
                     const VkBindImagePlaneMemoryInfo *plane_info,
                     bool ms_sub_image)
{
#ifdef _WIN32
   /* rk3588gpu-win：导入的内存按导入描述改定布局 */
   VkResult import_result =
      panvk_image_use_imported_layout(image, mem, offset, ms_sub_image);
   if (import_result != VK_SUCCESS)
      return import_result;
#else
   (void)ms_sub_image;
#endif

   if (is_disjoint(image)) {
      const uint8_t plane =
         panvk_plane_index(image, plane_info->planeAspect);
      panvk_image_plane_bind_mem(dev, &image->planes[plane], mem, offset);
   } else {
      for (unsigned plane = 0; plane < image->plane_count; plane++)
         panvk_image_plane_bind_mem(dev, &image->planes[plane], mem, offset);
   }

   if (!!(image->vk.create_flags &
          VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT)) {
      const VkResult ms_result = bind_ms_images(dev, image, mem, offset);

      if (ms_result != VK_SUCCESS) {
         panvk_image_unbind_planes(image);
         return ms_result;
      }
   }

   return VK_SUCCESS;
}

static VkResult
panvk_image_bind(struct panvk_device *dev,
                 const VkBindImageMemoryInfo *bind_info)
{
   VK_FROM_HANDLE(panvk_image, image, bind_info->image);
   VK_FROM_HANDLE(panvk_device_memory, mem, bind_info->memory);
   uint64_t offset = bind_info->memoryOffset;

   assert(!(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT));

   if (!mem) {
      VkDeviceMemory mem_handle;
#ifdef VK_USE_PLATFORM_ANDROID_KHR
      VkResult result =
         panvk_android_get_wsi_memory(dev, bind_info, &mem_handle);
      if (result != VK_SUCCESS)
         return result;
#else
      const VkBindImageMemorySwapchainInfoKHR *swapchain_info =
         vk_find_struct_const(bind_info->pNext,
                              BIND_IMAGE_MEMORY_SWAPCHAIN_INFO_KHR);
      assert(swapchain_info && swapchain_info->swapchain != VK_NULL_HANDLE);
      mem_handle = wsi_common_get_memory(swapchain_info->swapchain,
                                         swapchain_info->imageIndex);
#endif
      mem = panvk_device_memory_from_handle(mem_handle);
      offset = 0;
   }

   assert(mem);

   return panvk_image_bind_mem(
      dev, image, mem, offset,
      vk_find_struct_const(bind_info->pNext, BIND_IMAGE_PLANE_MEMORY_INFO),
      false);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_BindImageMemory2(VkDevice device, uint32_t bindInfoCount,
                       const VkBindImageMemoryInfo *pBindInfos)
{
   VK_FROM_HANDLE(panvk_device, dev, device);
   VkResult result = VK_SUCCESS;

   for (uint32_t i = 0; i < bindInfoCount; i++) {
      const VkBindMemoryStatus *bind_status =
         vk_find_struct_const(&pBindInfos[i], BIND_MEMORY_STATUS);
      VkResult bind_result = panvk_image_bind(dev, &pBindInfos[i]);
      if (bind_status)
         *bind_status->pResult = bind_result;
      if (bind_result != VK_SUCCESS)
         result = bind_result;
   }

   return result;
}
