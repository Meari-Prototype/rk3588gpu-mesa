/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-MEM

/*
 * 图像能不能用某个修饰符：panvk_image.c 建图选修饰符（panvk_image_can_use_mod）
 * 与绑定 D3D 纹理句柄导入的内存时按导入描述换修饰符（panvk_image_use_imported_layout）
 * 共用的一组条件。
 *
 * 本头只含不查设备的那部分：强制线性、稀疏驻留与 64 KiB 交错布局的对应、AFBC 的
 * 各项排除条件与 16x16 交错的排除条件。其余（修饰符处理表按设备属性与图像属性判，
 * pan_image_test_props）由调用方在本函数放行之后再判。纯函数，单测直接传入取值。
 *
 * 稀疏驻留图像只用 64 KiB 交错布局（DRM_FORMAT_MOD_ARM_INTERLEAVED_64K），不带稀疏
 * 驻留位的图像（含只带 SPARSE_BINDING 的）不用它：
 *   - 64K 布局一块正好是一段 64 KiB 的连续内存，块的宽高只按块字节数取，压缩格式
 *     与 vk_meta 拷贝用的同字节数 UINT 视图寻址相同，所以带
 *     BLOCK_TEXEL_VIEW_COMPATIBLE 的块压缩图像也能按块绑定；
 *   - 与上游不同，上游对非稀疏图像也开放 64K。这里不开放：非稀疏图像的修饰符选择
 *     保持原样（块压缩加传输用途仍是线性，其余仍是 AFBC 或 16x16 交错），上游给
 *     非稀疏 64K 图像的内存对齐仍是 4096 字节，块的起点不一定落在 64 KiB 边界上。
 * pan lib 一层按 pan_image_usage 的 standard_sparse_mapping_granularity 做同样的
 * 判定（pan_image_test_props 与 pan_interleaved_64k_check），本头的两条使 16x16
 * 交错（本头放行、不交处理表）也服从这条规则，并在拒绝时给出 PanVK 一侧的原因。
 *
 * 另有两条与 Win32 外部内存有关的建图规则，同样不查设备：
 *   - 可导出成 D3D 资源的图像选修饰符时只在可共享布局表里选
 *     （panvk_image_mod_rules_shareable_mods）；
 *   - D3D 纹理句柄的 LINEAR 图像按建侧建共享线性纹理的行距建
 *     （panvk_image_mod_rules_import_linear_pitch）。
 */

#ifndef PANVK_IMAGE_MOD_RULES_H
#define PANVK_IMAGE_MOD_RULES_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

#include "drm-uapi/drm_fourcc.h"

/* 可共享布局表（修饰符集合的唯一一份）与共享线性表面的行距对齐 */
#include "kmod/pan_wddm_display.h"
#include "kmod/pan_wddm_shared_desc.h"
/* D3D 用户态驱动建单级单层共享线性纹理的行距规则（gallium 的
 * panfrost_wddm_shared_linear_layout 调同一个函数） */
#include "gallium/drivers/panfrost/pan_resource_layout.h"

/* 判定要用的图像属性。usage 是选修饰符时的用途：panvk_image_init 补过元操作的
 * 前置用途（选修饰符之前补的那几位）、还没补后置用途（按选出的修饰符补的 STORAGE）。
 * 绑定时重判必须用同一份，否则建图时按非 AFBC 补上的 STORAGE 会把 AFBC 挡掉。 */
struct panvk_image_mod_facts {
   unsigned arch;                 /* 后端架构号 */
   bool debug_linear;             /* PANVK_DEBUG(LINEAR) */
   bool debug_no_afbc;            /* PANVK_DEBUG(NO_AFBC) */
   uint32_t tiling;               /* VkImageTiling */
   uint32_t image_type;           /* VkImageType */
   uint32_t usage;                /* 选修饰符时的 usage | stencil_usage */
   uint32_t create_flags;         /* VkImageCreateFlags（补过元操作的位） */
   uint32_t format_plane_count;   /* vk_format_get_plane_count(format) */
   /* separateDepthStencilLayouts 已开启，且图像是单平面交错的深度模板 */
   bool separate_ds_interleaved;
   /* vk_image_can_be_aliased_to_yuv_plane */
   bool can_alias_yuv_plane;
};

/* 判定结果 */
enum panvk_image_mod_rule {
   /* 本头的条件都满足，调用方再交修饰符处理表判 */
   PANVK_IMAGE_MOD_RULE_CHECK_HANDLER = 0,
   /* 可用，不再交处理表（强制线性的图像用线性、16x16 交错放行） */
   PANVK_IMAGE_MOD_RULE_USABLE,
   /* 不可用，原因见 out_reason */
   PANVK_IMAGE_MOD_RULE_REJECT,
};

static inline bool
panvk_image_mod_rules_is_afbc(uint64_t mod)
{
   return (mod >> 52) ==
          (DRM_FORMAT_MOD_ARM_TYPE_AFBC | (DRM_FORMAT_MOD_VENDOR_ARM << 4));
}

/* 按图像属性判修饰符 mod。拒绝时 *out_reason 是第一处不满足的条件（英文静态
 * 字符串，写日志用），其余结果写 NULL。条件与次序照上游 panvk_image_can_use_mod，
 * 另加三条：稀疏驻留图像只用 64K、不带稀疏驻留位的图像不用 64K（见文件头）、稀疏
 * 图像不用 AFBC。上游在 pan_image_test_props 里按 PAN_MOD_FORMAT_CAP_SPARSE_MAP
 * 排除稀疏驻留图像的其余修饰符。 */
static inline enum panvk_image_mod_rule
panvk_image_mod_rules_check(const struct panvk_image_mod_facts *f, uint64_t mod,
                            const char **out_reason)
{
   const bool forced_linear = f->debug_linear ||
                              f->tiling == VK_IMAGE_TILING_LINEAR ||
                              f->image_type == VK_IMAGE_TYPE_1D;

   *out_reason = NULL;

   /* 要求线性的图像只收线性，不看其余条件 */
   if (forced_linear) {
      if (mod == DRM_FORMAT_MOD_LINEAR)
         return PANVK_IMAGE_MOD_RULE_USABLE;
      *out_reason = f->debug_linear
                       ? "PANVK_DEBUG=linear allows only the linear modifier"
                       : "a LINEAR-tiled or 1D image takes only the linear "
                         "modifier";
      return PANVK_IMAGE_MOD_RULE_REJECT;
   }

   /* 稀疏驻留图像按标准块形状逐块绑定，一块对应一段 64 KiB 内存只在 64K 布局下
    * 成立。处理表也拒绝 64K 时（例如多重采样），选修饰符的循环找不到任何修饰符，
    * 由 panvk_image_init 写原因并拒绝建图。 */
   if (f->create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) {
      if (mod != DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
         *out_reason = "a sparse residency image takes only the 64 KiB "
                       "interleaved modifier";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }
   } else if (mod == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
      *out_reason = "the 64 KiB interleaved modifier is used only for sparse "
                    "residency images";
      return PANVK_IMAGE_MOD_RULE_REJECT;
   }

   if (mod == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
      /* 多平面 YUV 与可别名到 YUV 平面的图像不用 64K（照上游
       * panvk_image_can_use_mod）：硬件不支持多平面 YUV 用这种布局，可别名到
       * YUV 平面的图像要与被别名的平面布局相容。其余条件（YUV、块字节数、多重
       * 采样、主机拷贝、WSI）交处理表判。 */
      if (f->format_plane_count > 1 || f->can_alias_yuv_plane) {
         *out_reason = "a multi-plane format or an image aliasable to a YUV "
                       "plane does not use the 64 KiB interleaved modifier";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }
      return PANVK_IMAGE_MOD_RULE_CHECK_HANDLER;
   }

   if (panvk_image_mod_rules_is_afbc(mod)) {
      /* 稀疏图像不用 AFBC（与 panvk_image_can_use_afbc 相同）：不透明绑定按线性
       * 地址区间换内存，AFBC 的头与负载区不按这种区间独立。 */
      if (f->create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) {
         *out_reason = "a sparse image does not use AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      if (f->debug_no_afbc) {
         *out_reason = "PANVK_DEBUG=no_afbc disables AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* 存储图像与主机拷贝不能用 AFBC */
      if (f->usage & (VK_IMAGE_USAGE_STORAGE_BIT |
                      VK_IMAGE_USAGE_HOST_TRANSFER_BIT)) {
         *out_reason = "the image has STORAGE or HOST_TRANSFER usage, which "
                       "AFBC does not support";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* v7 及以下带 MUTABLE_FORMAT 不能用 AFBC */
      if ((f->create_flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) &&
          f->arch <= 7) {
         *out_reason = "MUTABLE_FORMAT on arch 7 or older does not allow AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* 多平面 YUV 暂不用 AFBC */
      if (f->format_plane_count > 1) {
         *out_reason = "a multi-plane format does not use AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* 交错深度模板做不了深度与模板分开的布局转换 */
      if (f->separate_ds_interleaved) {
         *out_reason = "interleaved depth/stencil with separate depth/stencil "
                       "layouts does not allow AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* 单平面与多平面之间的别名暂不支持 */
      if ((f->create_flags & VK_IMAGE_CREATE_ALIAS_BIT) &&
          (f->create_flags & VK_IMAGE_CREATE_DISJOINT_BIT)) {
         *out_reason = "ALIAS together with DISJOINT does not allow AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* 后台的多重采样图像不用 AFBC，基础图像随之不用 */
      if (f->create_flags &
          VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT) {
         *out_reason = "MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED does not allow "
                       "AFBC";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }
   }

   if (mod == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED) {
      /* 多平面 YUV 与可别名到 YUV 平面的图像不用 16x16 交错 */
      if (f->format_plane_count > 1 || f->can_alias_yuv_plane) {
         *out_reason = "a multi-plane format or an image aliasable to a YUV "
                       "plane does not use 16x16 u-interleaved";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      /* 压缩格式要非压缩视图时两种格式的交错排法不同 */
      if (f->create_flags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) {
         *out_reason = "BLOCK_TEXEL_VIEW_COMPATIBLE does not allow 16x16 "
                       "u-interleaved";
         return PANVK_IMAGE_MOD_RULE_REJECT;
      }

      return PANVK_IMAGE_MOD_RULE_USABLE;
   }

   return PANVK_IMAGE_MOD_RULE_CHECK_HANDLER;
}

/* 按选出的修饰符补的后置用途：带传输目的的颜色图像不是 AFBC 时补 STORAGE，
 * vk_meta 的拷贝可以走计算着色器（AFBC 不能作存储图像，不补）。usage 是选修饰符
 * 时的用途；建图与绑定导入内存换修饰符之后都从它起算，换成 AFBC 的图像因此不带
 * 建图时按非 AFBC 补上的 STORAGE。 */
static inline uint32_t
panvk_image_mod_rules_post_usage(uint32_t usage, bool color_aspect,
                                 uint64_t mod)
{
   if ((usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && color_aspect &&
       !panvk_image_mod_rules_is_afbc(mod))
      usage |= VK_IMAGE_USAGE_STORAGE_BIT;
   return usage;
}

/* 可共享布局表的行数上限：候选数组按它定长 */
#define PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX 3u

/* 选修饰符时的候选限制。带不透明 Win32 句柄、外部内存判定入口在修饰符未定时
 * 报"导出成资源"（二维、单平面、单采样、非稀疏、族表内格式）的图像，候选限为
 * 可共享布局表里的修饰符（线性、16x16 交错、AFBC 0x51），使物理设备查询报"可
 * 导出成资源"的组合建出的修饰符一定在表内，D3D 两侧能按描述块打开成资源。
 * 不限时（返回 0）按全部支持的修饰符选：
 *   - DRM_FORMAT_MODIFIER 平铺：照应用给的修饰符或修饰符列表；
 *   - 判定入口报"只写堆"的图像（一维与三维、多平面、多采样、族表外格式）：
 *     导出本来写不成资源，限制修饰符只损失性能。
 * 次序不由本函数定：选修饰符的循环按 pan_format.h 的偏好次序逐个试，候选只决定
 * 收不收，实际次序为 AFBC 0x51、16x16 交错、线性。返回写进 mods 的个数 */
static inline uint32_t
panvk_image_mod_rules_shareable_mods(bool export_as_resource, uint32_t tiling,
                                     uint64_t *mods, uint32_t cap)
{
   unsigned count;
   const struct pan_wddm_shared_mod_row *rows =
      pan_wddm_shared_mod_table(&count);
   uint32_t n = 0;

   if (!export_as_resource ||
       tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT)
      return 0;

   for (unsigned i = 0; i < count && n < cap; i++)
      mods[n++] = rows[i].modifier;
   return n;
}

/* D3D 纹理句柄（D3D11_TEXTURE、D3D11_TEXTURE_KMT、D3D12_RESOURCE）的单级单层
 * 二维 LINEAR 图像在建图时的第 0 级显式行距，返回 0 表示按 PanVK 的隐式线性布局建。
 *
 * LINEAR 图像的布局应用可绑定前后 vkGetImageSubresourceLayout 必须返回同一份。
 * 绑定时布局按导入描述用共用布局函数重算（单级单层按描述里的行距走显式布局，多级
 * 或多层走隐式布局），所以建图时就按建侧的规则落位。句柄类型决定建侧，每种建侧的
 * 规则只由纹理参数决定：
 *   - D3D11 的两种句柄只能来自 D3D 用户态驱动建的共享纹理（带描述块的资源按"不是
 *     D3D 用户态驱动建的"拒绝）：单级单层的行距是一行块的字节数按 256 字节
 *     （PAN_WDDM_DISPLAY_PITCH_ALIGN）向上取整，与 gallium 的
 *     panfrost_wddm_shared_linear_layout 调同一个函数；
 *   - D3D12_RESOURCE 来自 D3D12 前端：行主序纹理没收到运行时的行主序布局时、以及
 *     按 PanVK 自然线性布局建的纹理，行距都是一行块的字节数按 64 字节
 *     （PAN_WDDM_SHARED_PITCH_ALIGN）向上取整。运行时给了行主序行距且与它不同的
 *     资源，绑定时布局不同即拒绝（只能以 OPTIMAL 图像导入）。
 * 多级或多层两侧都走隐式布局，与 PanVK 的隐式线性布局逐字节相同，不给行距。
 *
 * row_bytes 是一行块的字节数（util_format_get_stride），block_rows 是块行数
 * （util_format_get_nblocksy）；三维、多平面、多采样的图像判定入口已拒绝，这里
 * 仍按"不是单平面二维"不给行距 */
static inline uint32_t
panvk_image_mod_rules_import_linear_pitch(uint32_t handle_types,
                                          uint32_t tiling, uint32_t image_type,
                                          uint32_t mip_levels,
                                          uint32_t array_layers,
                                          uint32_t plane_count,
                                          uint64_t row_bytes,
                                          uint32_t block_rows)
{
   uint32_t align;
   uint32_t pitch;
   uint64_t size;

   switch (handle_types) {
   case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT:
   case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT:
      align = PAN_WDDM_DISPLAY_PITCH_ALIGN;
      break;
   case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT:
      align = PAN_WDDM_SHARED_PITCH_ALIGN;
      break;
   default:
      return 0;
   }

   if (tiling != VK_IMAGE_TILING_LINEAR || image_type != VK_IMAGE_TYPE_2D ||
       mip_levels != 1 || array_layers != 1 || plane_count != 1)
      return 0;

   if (!pan_wddm_shared_linear_pitch(row_bytes, block_rows, align, &pitch,
                                     &size))
      return 0;
   return pitch;
}

#endif /* PANVK_IMAGE_MOD_RULES_H */
