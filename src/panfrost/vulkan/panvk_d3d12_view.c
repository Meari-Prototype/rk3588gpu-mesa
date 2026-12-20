/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-TEX-TVIEW
 *
 * 为 D3D12 的纹理视图建 PanVK 的 VkImageView，并交出两份 32 字节硬件描述：
 * 采样视图（SRV）用的纹理描述与存储视图（UAV）用的存储描述。描述从视图对象
 * 自己的 descs 复制——PanVK 的建视图路径把平面载荷写在那里，PanVK 的绑定按
 * 同一份字节用视图——本文件不改写任何字段，交出的描述就是 PanVK 为这个视图
 * 写下的字节（同一图像上另建的视图只在指向自己描述表的数据地址上不同）。
 *
 * 建视图经设备分发表 CreateImageView，销毁经 DestroyImageView：与 PanVK 自己
 * 建视图走同一条路（同一个 vk_image_view_init 与 prepare_tex_descs）。视图
 * 用途由前端按视图类别给出，经 VkImageViewUsageCreateInfo 交给 Vulkan 运行时
 * （参考 vkd3d-proton 对每类视图挂同一结构）；不带 STORAGE 的视图 PanVK 不写
 * 存储描述，storage 交全 0。三维 UAV 的 z 片范围经
 * VkImageViewSlicedCreateInfoEXT 交给运行时，PanVK 的存储描述按它取片；SRV 的
 * 最小 LOD 经 VkImageViewMinLodCreateInfoEXT 交给运行时，PanVK 的纹理描述按它
 * 写 Minimum LOD（参考 vkd3d-proton 在视图上钳制最小 LOD）。
 *
 * 本文件只被 D3D12 驱动编译，编进 d3d12/meson.build 带 -DPAN_ARCH=10 的那份
 * 静态库（d3d12_panvk_dev_shader）：panvk_image_view.h 要求先定义 PAN_ARCH，
 * 而本文件要读 struct panvk_image_view 的 descs。descs 的成员（tex、zs 与
 * storage_tex）与 mali_texture_packed（32 字节）在 v10、v12、v13 上相同：
 * genxml 三个版本的 Texture 结构逐字段一致，panvk_image_view.h 的条件编译只
 * 分 PAN_ARCH>=9 与更早。因此与 panvk_d3d12_bind.c 一样只编 v10 一份——假
 * kmod 设备与开发板都是 v10。声明与描述的含义在 panvk_d3d12.h 的"纹理"一节；
 * 设计口径在 rk3588gpu-win/docs/d3d12/textures/texture-views/design.md 的"编码"。
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/u_atomic.h"
#include "util/u_math.h"

#include "vk_format.h"
#include "vk_image.h"
#include "vk_log.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_image.h"
#include "panvk_image_view.h"

#ifdef PAN_WDDM

/* 交出的两份描述就是 Valhall 的纹理描述：32 字节。架构核对见文件头注释。 */
static_assert(sizeof(struct mali_texture_packed) ==
                 PANVK_D3D12_IMAGE_VIEW_DESC_BYTES,
              "the D3D12 view descriptors are the Valhall texture descriptor, "
              "32 bytes");

/* 同一种拒绝只写第一次，之后只计数。计数走原子加：调用方可能从多个线程取
 * 视图（视图缓存归 D12-TEX-TVIEW 的前端，本节不加锁）。 */
enum panvk_d3d12_view_log {
   PANVK_D3D12_VIEW_LOG_PARAMS = 0,
   PANVK_D3D12_VIEW_LOG_TYPE,
   PANVK_D3D12_VIEW_LOG_ASPECTS,
   PANVK_D3D12_VIEW_LOG_USAGE,
   PANVK_D3D12_VIEW_LOG_RANGE,
   PANVK_D3D12_VIEW_LOG_SLICES,
   PANVK_D3D12_VIEW_LOG_MIN_LOD,
   PANVK_D3D12_VIEW_LOG_CREATE,
   PANVK_D3D12_VIEW_LOG_COUNT,
};

static uint32_t panvk_d3d12_view_log_counts[PANVK_D3D12_VIEW_LOG_COUNT];

static bool
panvk_d3d12_view_log_once(enum panvk_d3d12_view_log reason)
{
   return p_atomic_inc_return(&panvk_d3d12_view_log_counts[reason]) == 1;
}

/* 视图维度与图像类型相容：一维看一维；二维看二维，三维图像带
 * 2D_ARRAY_COMPATIBLE 位时也可看二维；立方看带 CUBE_COMPATIBLE 位的二维。
 * 与 vk_image_view_init 的核对同一口径，这里先行判掉，调试档的 assert 不做
 * 唯一的防线。 */
static bool
panvk_d3d12_view_type_matches(const struct panvk_image *image,
                              VkImageViewType type)
{
   switch (type) {
   case VK_IMAGE_VIEW_TYPE_1D:
   case VK_IMAGE_VIEW_TYPE_1D_ARRAY:
      return image->vk.image_type == VK_IMAGE_TYPE_1D;
   case VK_IMAGE_VIEW_TYPE_2D:
   case VK_IMAGE_VIEW_TYPE_2D_ARRAY:
      return image->vk.image_type == VK_IMAGE_TYPE_2D ||
             (image->vk.image_type == VK_IMAGE_TYPE_3D &&
              (image->vk.create_flags &
               VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT) != 0);
   case VK_IMAGE_VIEW_TYPE_3D:
      return image->vk.image_type == VK_IMAGE_TYPE_3D;
   case VK_IMAGE_VIEW_TYPE_CUBE:
   case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:
      return image->vk.image_type == VK_IMAGE_TYPE_2D &&
             (image->vk.create_flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT);
   default:
      return false;
   }
}

VkResult
panvk_d3d12_internal_image_view_create(
   struct panvk_device *device,
   const struct panvk_d3d12_image_view_params *params, VkImageView *out_view,
   struct panvk_d3d12_image_view_descs *out_descs)
{
   if (device == NULL || params == NULL || out_view == NULL ||
       out_descs == NULL || params->image == VK_NULL_HANDLE) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_PARAMS))
         mesa_loge("panvk_d3d12: image view create rejected: device is %s, "
                   "params is %s, out_view is %s, out_descs is %s, image is "
                   "0x%llx: the call needs a valid device, params, both "
                   "output pointers and an image",
                   device == NULL ? "NULL" : "valid",
                   params == NULL ? "NULL" : "valid",
                   out_view == NULL ? "NULL" : "valid",
                   out_descs == NULL ? "NULL" : "valid",
                   params == NULL
                      ? 0ull
                      : (unsigned long long)params->image);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_image, image, params->image);

   if (!panvk_d3d12_view_type_matches(image, params->type)) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_TYPE))
         mesa_loge("panvk_d3d12: image view create rejected: view type %d on "
                   "image type %d, flags 0x%x: the view type has to match the "
                   "image type (a 2D view of a 3D image needs the 2D array "
                   "compatible flag, a cube view needs the cube compatible "
                   "flag)",
                   (int)params->type, (int)image->vk.image_type,
                   image->vk.create_flags);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* aspect 与视图格式的核对。三种情形：
    * - 单平面图像的颜色、深度与模板位：位须落在图像的 aspect 之内，且被视图格式
    *   的 aspect 覆盖（模板值在 R 的分量重排由前端另做）；
    * - 多平面图像的平面视图（PLANE_0、PLANE_1）：一次只看一个平面，图像须带
    *   MUTABLE_FORMAT（VUID-VkImageViewCreateInfo-image-12397），视图格式的纹素
    *   块大小须等于该平面的格式（VUID-VkImageViewCreateInfo-image-01586 与
    *   formats.adoc 的 formats-compatible-planes：每 texel block 位数相同即
    *   size-compatible）。纹素块大小相同的平面格式互相收：NV12 的亮度平面收
    *   R8_UNORM、R8_UINT，色度平面收 R8G8_UNORM、R8G8_UINT；P010 的两个平面是
    *   2 字节与 4 字节，色度平面另收 R32_UINT；
    * - 其余（平面位与颜色位混用、平面号超出图像的平面数、位落在图像之外）：
    *   拒绝。 */
   const VkImageAspectFlags plane_bits =
      VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT |
      VK_IMAGE_ASPECT_PLANE_2_BIT;
   bool aspects_ok = params->aspects != 0 &&
                     (params->aspects & ~image->vk.aspects) == 0;

   if (aspects_ok && (params->aspects & plane_bits) != 0) {
      const uint32_t plane = params->aspects == VK_IMAGE_ASPECT_PLANE_0_BIT ? 0u
                             : params->aspects == VK_IMAGE_ASPECT_PLANE_1_BIT
                                ? 1u
                                : 2u;

      aspects_ok =
         util_bitcount(params->aspects) == 1 &&
         (image->vk.create_flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0 &&
         plane < vk_format_get_plane_count(image->vk.format) &&
         (vk_format_aspects(params->format) & VK_IMAGE_ASPECT_COLOR_BIT) != 0 &&
         vk_format_get_blocksize(params->format) ==
            vk_format_get_blocksize(
               vk_format_get_plane_format(image->vk.format, plane));
   } else if (aspects_ok) {
      aspects_ok = (vk_format_aspects(params->format) & params->aspects) ==
                   params->aspects;
   }

   if (!aspects_ok) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_ASPECTS))
         mesa_loge("panvk_d3d12: image view create rejected: aspects 0x%x, "
                   "format %d, image aspects 0x%x, image format %d, image "
                   "create flags 0x%x: a color, depth or stencil view needs "
                   "aspects inside the image's aspects and covered by the view "
                   "format's aspects; a plane view of a multi-planar image "
                   "needs one plane bit, a mutable-format image and a view "
                   "format with the same texel block size as that plane's "
                   "format",
                   params->aspects, (int)params->format, image->vk.aspects,
                   (int)image->vk.format, image->vk.create_flags);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 视图用途须落在图像在所看 aspect 上的用途之内
    * （VUID-VkImageViewUsageCreateInfo-usage、vk_image_view_init 的断言）。
    * 0 表示不挂用途结构，视图取图像在所看 aspect 上的全部用途（PanVK 一侧的
    * 单测与内部视图用这一写法；D3D12 前端总按视图类别给一位）。 */
   const VkImageUsageFlags image_usage =
      vk_image_usage(&image->vk, params->aspects);
   if ((params->usage & ~image_usage) != 0) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_USAGE))
         mesa_loge("panvk_d3d12: image view create rejected: view usage "
                   "0x%x, image usage 0x%x on aspects 0x%x: the view usage "
                   "has to be inside the image's usage",
                   params->usage, image_usage, params->aspects);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 层上限：三维视图只有一层（z 片范围另核）；二维视图看三维图像时层是这
    * 一级 mip 的 z 片，只能看一级（VUID-VkImageViewCreateInfo-image-02724、
    * -04970）；其余按数组层数。 */
   const bool image_3d = image->vk.image_type == VK_IMAGE_TYPE_3D;
   const bool view_3d = params->type == VK_IMAGE_VIEW_TYPE_3D;
   uint32_t layer_limit = image->vk.array_layers;
   if (image_3d && !view_3d)
      layer_limit = params->base_mip_level < image->vk.mip_levels
                       ? u_minify(image->vk.extent.depth, params->base_mip_level)
                       : 0;

   if (params->level_count == 0 || params->layer_count == 0 ||
       params->base_mip_level > image->vk.mip_levels ||
       params->level_count > image->vk.mip_levels - params->base_mip_level ||
       params->base_array_layer > layer_limit ||
       params->layer_count > layer_limit - params->base_array_layer ||
       (image_3d && !view_3d && params->level_count != 1)) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_RANGE))
         mesa_loge("panvk_d3d12: image view create rejected: view type %d, "
                   "mips %u+%u, layers %u+%u: the image has %u mips and %u "
                   "layers at this mip, both counts have to be non-zero and "
                   "a 2D view of a 3D image has 1 mip",
                   (int)params->type, params->base_mip_level,
                   params->level_count, params->base_array_layer,
                   params->layer_count, image->vk.mip_levels, layer_limit);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 三维视图的 z 片范围：落在这一级 mip 的深度之内。 */
   const uint32_t mip_depth =
      image_3d ? u_minify(image->vk.extent.depth, params->base_mip_level) : 1;
   if (params->z_slice_count != 0 &&
       (!view_3d || params->z_slice_offset >= mip_depth ||
        params->z_slice_count > mip_depth - params->z_slice_offset)) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_SLICES))
         mesa_loge("panvk_d3d12: image view create rejected: view type %d, "
                   "z slices %u+%u at mip %u: a z slice range needs a 3D view "
                   "and has to fit in the mip's depth %u",
                   (int)params->type, params->z_slice_offset,
                   params->z_slice_count, params->base_mip_level, mip_depth);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 最小 LOD 按图像的 mip 号计，不超过视图的最后一级
    * （VUID-VkImageViewMinLodCreateInfoEXT-minLod-06456，vk_image_view_init 的
    * 断言）。NaN 与负数由前端换成 0，这里同样拒绝。 */
   const float last_level =
      (float)(params->base_mip_level + params->level_count - 1);
   if (!(params->min_lod >= 0.0f) || params->min_lod > last_level) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_MIN_LOD))
         mesa_loge("panvk_d3d12: image view create rejected: min LOD %f on "
                   "mips %u+%u: the min LOD has to be a number from 0 to the "
                   "view's last mip level %u",
                   (double)params->min_lod, params->base_mip_level,
                   params->level_count,
                   params->base_mip_level + params->level_count - 1);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 三个扩展结构只在本入口内部使用：vk_image_view_init 按
    * VkImageViewUsageCreateInfo 取视图用途，按 VkImageViewSlicedCreateInfoEXT
    * 填 storage.z_slice_offset/count（PanVK 的存储描述按它取片），按
    * VkImageViewMinLodCreateInfoEXT 填 min_lod（PanVK 的纹理描述按它写
    * Minimum LOD）。 */
   VkImageViewMinLodCreateInfoEXT min_lod_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_MIN_LOD_CREATE_INFO_EXT,
      .minLod = params->min_lod,
   };
   VkImageViewSlicedCreateInfoEXT sliced_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_SLICED_CREATE_INFO_EXT,
      .pNext = params->min_lod > 0.0f ? &min_lod_info : NULL,
      .sliceOffset = params->z_slice_offset,
      .sliceCount = params->z_slice_count,
   };
   const void *chain = params->z_slice_count != 0 ? (const void *)&sliced_info
                                                  : sliced_info.pNext;
   VkImageViewUsageCreateInfo usage_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
      .pNext = chain,
      .usage = params->usage,
   };
   if (params->usage != 0)
      chain = &usage_info;

   const VkImageViewCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .pNext = chain,
      .image = params->image,
      .viewType = params->type,
      .format = params->format,
      .components = params->components,
      .subresourceRange = {
         .aspectMask = params->aspects,
         .baseMipLevel = params->base_mip_level,
         .levelCount = params->level_count,
         .baseArrayLayer = params->base_array_layer,
         .layerCount = params->layer_count,
      },
   };

   VkImageView view = VK_NULL_HANDLE;
   VkResult result = device->vk.dispatch_table.CreateImageView(
      panvk_device_to_handle(device), &create_info, NULL, &view);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_view_log_once(PANVK_D3D12_VIEW_LOG_CREATE))
         mesa_loge("panvk_d3d12: image view create rejected: format %d, type "
                   "%d, aspects 0x%x: CreateImageView failed (VkResult %d), "
                   "no object was built",
                   (int)params->format, (int)params->type, params->aspects,
                   (int)result);
      return result;
   }

   VK_FROM_HANDLE(panvk_image_view, iview, view);

   memcpy(out_descs->texture, &iview->descs.tex[0],
          PANVK_D3D12_IMAGE_VIEW_DESC_BYTES);
   if (iview->vk.usage & VK_IMAGE_USAGE_STORAGE_BIT)
      memcpy(out_descs->storage, &iview->descs.storage_tex[0],
             PANVK_D3D12_IMAGE_VIEW_DESC_BYTES);
   else
      memset(out_descs->storage, 0, PANVK_D3D12_IMAGE_VIEW_DESC_BYTES);

   *out_view = view;
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_image_view_destroy(struct panvk_device *device,
                                        VkImageView view)
{
   if (device == NULL || view == VK_NULL_HANDLE)
      return;

   device->vk.dispatch_table.DestroyImageView(
      panvk_device_to_handle(device), view, NULL);
}

#endif /* PAN_WDDM */
