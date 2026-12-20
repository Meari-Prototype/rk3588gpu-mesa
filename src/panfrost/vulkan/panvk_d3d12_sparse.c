/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-TILE-RSVD、D12-TILE-MAP
 *
 * PanVK 一侧的"稀疏"一节：把 D3D12 的保留资源建成 PanVK 的稀疏对象、取稀疏布局
 * 与格式属性、回答稀疏特性，并把一批块绑定排到给定 D3D12 队列的完成点之后。
 * 声明、调用条件与所有权在 panvk_d3d12.h 的"稀疏"一节。
 *
 * 对象与绑定的落法：
 * - 保留缓冲是带两个稀疏位的 VkBuffer，对象大小按 64 KiB 向上取整（D3D12 的块），
 *   段的大小由 panvk_sparse.h 的预留再按 64 KiB 取整；两者相等时最后一块不满也能
 *   整块绑定。
 * - 保留纹理是带两个稀疏位的二维最优 tiling VkImage，不挂修饰符与显式修饰符
 *   （PanVK 的稀疏图像只按最优 tiling 建，AFBC 与稀疏互斥）；mip 尾的起点、大小、
 *   偏移与层距由 PanVK 的 GetImageSparseMemoryRequirements2 回答，本文件不复写
 *   Mali 的布局公式。
 * - 绑定直接交给 panvk_sparse.h 的 panvk_sparse_bind_after 与
 *   panvk_sparse_bind_repeat_after，不经 vkQueueBindSparse：D3D12 前端不持有
 *   Vulkan 队列，排序点是队列完成时间线的监视栅栏与点。
 * - 给了队列的绑定一律带 PANVK_SPARSE_BIND_QUEUED：页表更新排在同步点之后
 *   （Flags.DoNotWait 为 0），入口不在 CPU 上等完成点，随后在队列的内核上下文上
 *   GPU 等这条时间线到达完成点；此后交到这个上下文的提交与运行时的信号、等待都
 *   排在页表更新之后。队列上排着应用的 GPU 等待（等一个以后才由 CPU 信号的栅栏）
 *   时，入口因此不会阻塞。排出之后把队列的下一个信号点推进到完成点，下一次提交的
 *   信号值从完成点加一（panvk_d3d12_queue.c 的
 *   panvk_d3d12_internal_queue_note_sparse_done）。
 * - 给了队列就给同步点，点为 0 也给：队列还没有提交过时完成时间线停在 0，页表
 *   更新排在"到达 0"之后，即立即执行，完成点仍然写回这条时间线。D3D12 传输上的
 *   kmod 设备没有设备稀疏上下文（页表更新由调用方排序），点为 0 时若不给同步点
 *   就落到设备稀疏上下文，被 panvk_sparse_update 拒绝。queue 为空的语义不变：
 *   after_value 为 0 时用设备稀疏上下文（只在有它的设备上可用），非 0 时拒绝。
 *
 * 本文件只被 D3D12 驱动调用，编进 d3d12/meson.build 的 libd3d12_panvk_dev（不进
 * libpanvk：Vulkan 驱动那一档的编译单元一个也不多）。Vulkan 驱动那一档没有调用方，
 * 行为不因本文件改变。
 */

#include <stdlib.h>
#include <string.h>

#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_format.h"
#include "vk_log.h"
#include "vk_semaphore.h"

#include "panvk_d3d12.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_physical_device.h"
#include "panvk_sparse.h"

#ifdef PAN_WDDM

/* 队列完成时间线的监视栅栏（vk_wddm_sync_resolve 与 struct vk_wddm_sync）。 */
#include "vk_wddm_sync.h"

/* 参数为空、对象或绑定的取值不合、以及排序点取不到各写第一次，之后只计数：
 * 同一原因重复出现时日志不被同样的行占满。计数按入口与原因分开，一个入口写过
 * 之后，另一个入口的拒绝仍写第一次。 */
enum panvk_d3d12_sparse_log_reason {
   PANVK_D3D12_SPARSE_LOG_BUFFER_ARGS = 0,
   PANVK_D3D12_SPARSE_LOG_BUFFER_OVERFLOW,
   PANVK_D3D12_SPARSE_LOG_IMAGE_ARGS,
   PANVK_D3D12_SPARSE_LOG_LAYOUT_ARGS,
   PANVK_D3D12_SPARSE_LOG_FORMAT_PROPS_ARGS,
   PANVK_D3D12_SPARSE_LOG_CREATE_BUFFER,
   PANVK_D3D12_SPARSE_LOG_CREATE_IMAGE,
   PANVK_D3D12_SPARSE_LOG_LAYOUT,
   PANVK_D3D12_SPARSE_LOG_FORMAT_PROPS,
   PANVK_D3D12_SPARSE_LOG_FEATURES,
   PANVK_D3D12_SPARSE_LOG_BIND_PARAMS,
   PANVK_D3D12_SPARSE_LOG_BIND_QUEUE,
   PANVK_D3D12_SPARSE_LOG_BIND_SYNC,
   PANVK_D3D12_SPARSE_LOG_COUNT,
};

static uint32_t panvk_d3d12_sparse_log_counts[PANVK_D3D12_SPARSE_LOG_COUNT];

static uint32_t
panvk_d3d12_sparse_log_once(enum panvk_d3d12_sparse_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_sparse_log_counts[reason]) == 1;
}

VkResult
panvk_d3d12_internal_sparse_buffer_create(
   struct panvk_device *device, uint32_t usage, uint64_t size,
   VkBuffer *out_buffer, struct panvk_d3d12_sparse_buffer_info *out_info)
{
   if (out_buffer != NULL)
      *out_buffer = VK_NULL_HANDLE;
   if (out_info != NULL)
      *out_info = (struct panvk_d3d12_sparse_buffer_info){};

   if (device == NULL || out_buffer == NULL || out_info == NULL || size == 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BUFFER_ARGS))
         mesa_loge("panvk_d3d12: sparse buffer create rejected: device is %s, "
                   "out_buffer is %s, out_info is %s, size is %" PRIu64
                   ": the call needs a device, both output pointers and a "
                   "nonzero size",
                   device == NULL ? "NULL" : "valid",
                   out_buffer == NULL ? "NULL" : "valid",
                   out_info == NULL ? "NULL" : "valid", size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 对象大小取 D3D12 的块（64 KiB）向上取整：最后一块不满时，前端仍按整块绑定
    * 到堆里的 64 KiB 偏移，段与对象因此按整块留出。 */
   if (size > UINT64_MAX - (PANVK_D3D12_SPARSE_TILE_BYTES - 1)) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BUFFER_OVERFLOW))
         mesa_loge("panvk_d3d12: sparse buffer create rejected: size is %" PRIu64
                   ", rounding it up to a 64 KiB block would wrap",
                   size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   const uint64_t rounded = ALIGN_POT(size, PANVK_D3D12_SPARSE_TILE_BYTES);
   const VkBufferCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = rounded,
      .usage = (VkBufferUsageFlags)usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT |
               VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT,
   };
   VkBuffer buffer = VK_NULL_HANDLE;
   VkResult result =
      panvk_CreateBuffer(panvk_device_to_handle(device), &create_info, NULL,
                         &buffer);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_CREATE_BUFFER))
         mesa_loge("panvk_d3d12: sparse buffer create rejected: size %" PRIu64
                   " (rounded %" PRIu64 "), usage 0x%x: panvk_CreateBuffer "
                   "failed (VkResult %d)",
                   size, rounded, usage, (int)result);
      return result;
   }

   VK_FROM_HANDLE(panvk_buffer, buf, buffer);

   *out_buffer = buffer;
   out_info->address = buf->vk.device_address;
   out_info->tile_count = DIV_ROUND_UP(size, PANVK_D3D12_SPARSE_TILE_BYTES);
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_sparse_buffer_destroy(struct panvk_device *device,
                                           VkBuffer buffer)
{
   if (device == NULL || buffer == VK_NULL_HANDLE)
      return;

   panvk_DestroyBuffer(panvk_device_to_handle(device), buffer, NULL);
}

VkResult
panvk_d3d12_internal_sparse_image_create(
   struct panvk_device *device, const VkImageCreateInfo *create_info,
   VkImage *out_image, uint64_t *out_address)
{
   if (out_image != NULL)
      *out_image = VK_NULL_HANDLE;
   if (out_address != NULL)
      *out_address = 0;

   if (device == NULL || create_info == NULL || out_image == NULL ||
       out_address == NULL) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_IMAGE_ARGS))
         mesa_loge("panvk_d3d12: sparse image create rejected: device is %s, "
                   "create_info is %s, out_image is %s, out_address is %s: the "
                   "call needs a device, a create info and both output pointers",
                   device == NULL ? "NULL" : "valid",
                   create_info == NULL ? "NULL" : "valid",
                   out_image == NULL ? "NULL" : "valid",
                   out_address == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (create_info->imageType != VK_IMAGE_TYPE_2D ||
       create_info->samples != VK_SAMPLE_COUNT_1_BIT ||
       create_info->tiling != VK_IMAGE_TILING_OPTIMAL ||
       create_info->pNext != NULL || create_info->mipLevels == 0 ||
       create_info->extent.width == 0 || create_info->extent.height == 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_CREATE_IMAGE))
         mesa_loge("panvk_d3d12: sparse image create rejected: type %d, "
                   "samples 0x%x, tiling %d, pNext %s, mips %u, extent %ux%ux%u: "
                   "a sparse image is 2D, single-sampled, optimal tiling, "
                   "without a modifier chain and with nonzero mip and extent",
                   (int)create_info->imageType, create_info->samples,
                   (int)create_info->tiling,
                   create_info->pNext == NULL ? "NULL" : "set",
                   create_info->mipLevels, create_info->extent.width,
                   create_info->extent.height, create_info->extent.depth);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 稀疏驻留只收单 aspect（单平面）的格式（上游只支持单平面的稀疏图像）。 */
   const VkImageAspectFlags aspects = vk_format_aspects(create_info->format);
   if (aspects == 0 || (aspects & (aspects - 1)) != 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_CREATE_IMAGE))
         mesa_loge("panvk_d3d12: sparse image create rejected: format %d has "
                   "aspects 0x%x: a sparse residency image has one aspect",
                   create_info->format, aspects);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 先经稀疏格式查询判可建：它核格式、用途、尺寸上限与块形状，并写出拒绝原因
    * （本文件不回填原因行，那一入口按同一组条件回答）。 */
   struct panvk_d3d12_sparse_format_props props;
   VkResult result = panvk_d3d12_internal_sparse_format_props(
      device, create_info->format, (uint32_t)create_info->samples,
      (uint32_t)create_info->usage, &props);
   if (result != VK_SUCCESS)
      return result;
   if (!props.supported) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_CREATE_IMAGE))
         mesa_loge("panvk_d3d12: sparse image create rejected: format %d, "
                   "samples 0x%x, usage 0x%x, extent %ux%ux%u, mips %u: the "
                   "sparse format query does not accept the image",
                   create_info->format, create_info->samples,
                   create_info->usage, create_info->extent.width,
                   create_info->extent.height, create_info->extent.depth,
                   create_info->mipLevels);
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }

   VkImageCreateInfo local = *create_info;
   local.tiling = VK_IMAGE_TILING_OPTIMAL;
   local.pNext = NULL;
   local.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                  VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;

   VkImage image = VK_NULL_HANDLE;
   result = panvk_CreateImage(panvk_device_to_handle(device), &local, NULL,
                              &image);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_CREATE_IMAGE))
         mesa_loge("panvk_d3d12: sparse image create rejected: format %d, "
                   "extent %ux%ux%u, mips %u, layers %u: panvk_CreateImage "
                   "failed (VkResult %d)",
                   create_info->format, create_info->extent.width,
                   create_info->extent.height, create_info->extent.depth,
                   create_info->mipLevels, create_info->arrayLayers,
                   (int)result);
      return result;
   }

   VK_FROM_HANDLE(panvk_image, img, image);

   *out_image = image;
   *out_address = img->sparse.device_address;
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_sparse_image_destroy(struct panvk_device *device,
                                          VkImage image)
{
   if (device == NULL || image == VK_NULL_HANDLE)
      return;

   panvk_DestroyImage(panvk_device_to_handle(device), image, NULL);
}

VkResult
panvk_d3d12_internal_sparse_image_layout(
   struct panvk_device *device, VkImage image,
   struct panvk_d3d12_sparse_image_layout *out)
{
   if (out != NULL)
      memset(out, 0, sizeof(*out));

   if (device == NULL || image == VK_NULL_HANDLE || out == NULL) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_LAYOUT_ARGS))
         mesa_loge("panvk_d3d12: sparse image layout rejected: device is %s, "
                   "image is 0x%" PRIx64 ", out is %s: the call needs a device, "
                   "an image and an output pointer",
                   device == NULL ? "NULL" : "valid", (uint64_t)image,
                   out == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_image, img, image);
   if (!(img->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_LAYOUT))
         mesa_loge("panvk_d3d12: sparse image layout rejected: image 0x%" PRIx64
                   " has create flags 0x%x without "
                   "VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT",
                   (uint64_t)image, img->vk.create_flags);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkImageSparseMemoryRequirementsInfo2 req_info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2,
      .image = image,
   };
   VkSparseImageMemoryRequirements2 req = {
      .sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_MEMORY_REQUIREMENTS_2,
   };
   uint32_t count = 1;

   panvk_GetImageSparseMemoryRequirements2(panvk_device_to_handle(device),
                                           &req_info, &count, &req);
   if (count == 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_LAYOUT))
         mesa_loge("panvk_d3d12: sparse image layout rejected: image 0x%" PRIx64
                   ": GetImageSparseMemoryRequirements2 answered no requirement",
                   (uint64_t)image);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkSparseImageMemoryRequirements *r = &req.memoryRequirements;
   const VkSparseImageFormatProperties *fp = &r->formatProperties;

   *out = (struct panvk_d3d12_sparse_image_layout){
      .granularity_width = fp->imageGranularity.width,
      .granularity_height = fp->imageGranularity.height,
      .granularity_depth = fp->imageGranularity.depth,
      .standard =
         (fp->flags & VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT) == 0,
      .single_miptail =
         (fp->flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0,
      .mip_tail_first_lod = r->imageMipTailFirstLod,
      .mip_tail_size = r->imageMipTailSize,
      .mip_tail_offset = r->imageMipTailOffset,
      .mip_tail_stride = r->imageMipTailStride,
      .packed_tiles_per_slice =
         r->imageMipTailSize == 0
            ? 0
            : DIV_ROUND_UP(r->imageMipTailSize, PANVK_D3D12_SPARSE_TILE_BYTES),
   };
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_sparse_format_props(
   struct panvk_device *device, VkFormat format, uint32_t samples,
   uint32_t usage, struct panvk_d3d12_sparse_format_props *out)
{
   if (out != NULL)
      memset(out, 0, sizeof(*out));

   if (device == NULL || out == NULL) {
      if (panvk_d3d12_sparse_log_once(
             PANVK_D3D12_SPARSE_LOG_FORMAT_PROPS_ARGS))
         mesa_loge("panvk_d3d12: sparse format properties rejected: device is "
                   "%s, out is %s: the call needs a device and an output pointer",
                   device == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_physical_device *phys =
      to_panvk_physical_device(device->vk.physical);
   const VkPhysicalDeviceSparseImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2,
      .format = format,
      .type = VK_IMAGE_TYPE_2D,
      .samples = (VkSampleCountFlagBits)samples,
      .usage = (VkImageUsageFlags)usage,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
   };
   VkSparseImageFormatProperties2 prop = {
      .sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2,
   };
   uint32_t count = 1;

   panvk_GetPhysicalDeviceSparseImageFormatProperties2(
      vk_physical_device_to_handle(&phys->vk), &info, &count, &prop);
   if (count == 0) {
      /* 格式没有对应项、采样数不是 1、用途不被接受或块形状不合法：PanVK 的
       * 稀疏格式查询不出答案。这不是失败，调用方按"不支持"回答。 */
      return VK_SUCCESS;
   }

   *out = (struct panvk_d3d12_sparse_format_props){
      .supported = true,
      .standard =
         (prop.properties.flags &
          VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT) == 0,
      .granularity_width = prop.properties.imageGranularity.width,
      .granularity_height = prop.properties.imageGranularity.height,
      .granularity_depth = prop.properties.imageGranularity.depth,
   };
   return VK_SUCCESS;
}

bool
panvk_d3d12_internal_sparse_features(
   struct panvk_device *device, struct panvk_d3d12_sparse_features *out)
{
   if (out != NULL)
      memset(out, 0, sizeof(*out));

   if (device == NULL || out == NULL || device->vk.physical == NULL) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_FEATURES))
         mesa_loge("panvk_d3d12: sparse features rejected: device is %s, "
                   "physical device is %s, out is %s",
                   device == NULL ? "NULL" : "valid",
                   device == NULL || device->vk.physical == NULL ? "NULL"
                                                                 : "valid",
                   out == NULL ? "NULL" : "valid");
      return false;
   }

   const struct vk_features *f = &device->vk.physical->supported_features;
   const struct vk_properties *props = &device->vk.physical->properties;

   *out = (struct panvk_d3d12_sparse_features){
      .sparse_binding = f->sparseBinding,
      .sparse_residency_buffer = f->sparseResidencyBuffer,
      .sparse_residency_image_2d = f->sparseResidencyImage2D,
      .residency_standard_2d_block_shape =
         props->sparseResidencyStandard2DBlockShape,
      .sparse_residency_4_samples = f->sparseResidency4Samples,
      .filter_minmax_single_component_formats =
         props->filterMinmaxSingleComponentFormats,
   };
   return true;
}

/* 把队列的完成时间线换成 panvk_sparse.h 的排序点：fence 是时间线的监视栅栏，
 * value 是调用方给的点（时间线信号量按原值取，二值包装取它的下一个点）。
 * 返回假时已写出原因。 */
static bool
sparse_queue_sync_point(struct panvk_d3d12_queue *queue, uint64_t after_value,
                        struct panvk_sparse_sync_point *out)
{
   const VkSemaphore completion =
      panvk_d3d12_internal_queue_completion(queue);

   if (completion == VK_NULL_HANDLE) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_SYNC))
         mesa_loge("panvk_d3d12: sparse bind rejected: queue %p has no "
                   "completion timeline, after value %" PRIu64,
                   (void *)queue, after_value);
      return false;
   }

   VK_FROM_HANDLE(vk_semaphore, sem, completion);

   struct vk_wddm_sync *wsync = NULL;
   uint64_t value = 0;
   VkResult result = vk_wddm_sync_resolve(
      vk_semaphore_get_active_sync(sem), after_value, &wsync, &value);
   if (result != VK_SUCCESS || wsync == NULL) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_SYNC))
         mesa_loge("panvk_d3d12: sparse bind rejected: queue %p, completion "
                   "timeline 0x%" PRIx64 ", after value %" PRIu64
                   ": vk_wddm_sync_resolve failed (VkResult %d, sync %p)",
                   (void *)queue, (uint64_t)completion, after_value,
                   (int)result, (void *)wsync);
      return false;
   }

   const uint32_t group = panvk_d3d12_internal_queue_group_handle(queue);
   if (group == 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_SYNC))
         mesa_loge("panvk_d3d12: sparse bind rejected: queue %p has no kernel "
                   "context group, after value %" PRIu64,
                   (void *)queue, after_value);
      return false;
   }

   *out = (struct panvk_sparse_sync_point){
      .hcontext = group,
      .fence = wsync->fence,
      .value = value,
   };
   return true;
}

/* 把前端的一批绑定换成 panvk_sparse_bind_batch 的两份数组。数组由调用方在调用
 * 后 free；转换时逐项核对数组为空。
 * 返回 VK_SUCCESS 或 VK_ERROR_INITIALIZATION_FAILED（已写出原因）。 */
static VkResult
sparse_bind_convert(const struct panvk_d3d12_sparse_bind *batch,
                    struct panvk_sparse_bind_batch *out,
                    VkSparseMemoryBind **out_opaque,
                    VkSparseImageMemoryBind **out_image_binds)
{
   *out = (struct panvk_sparse_bind_batch){};
   *out_opaque = NULL;
   *out_image_binds = NULL;

   VK_FROM_HANDLE(panvk_buffer, buf, batch->buffer);
   VK_FROM_HANDLE(panvk_image, img, batch->image);

   VkImageAspectFlags aspect = 0;
   if (batch->image != VK_NULL_HANDLE) {
      aspect = vk_format_aspects(img->vk.format);
      if (aspect == 0 || (aspect & (aspect - 1)) != 0) {
         if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_PARAMS))
            mesa_loge("panvk_d3d12: sparse bind rejected: image 0x%" PRIx64
                      " format %d has aspects 0x%x, a sparse image region "
                      "binding needs one aspect",
                      (uint64_t)batch->image, img->vk.format, aspect);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   if (batch->opaque_count > 0) {
      VkSparseMemoryBind *binds =
         malloc(sizeof(*binds) * batch->opaque_count);

      if (binds == NULL) {
         if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_PARAMS))
            mesa_loge("panvk_d3d12: sparse bind rejected: no host memory for "
                      "%u opaque binding(s)", batch->opaque_count);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }

      for (uint32_t i = 0; i < batch->opaque_count; i++) {
         const struct panvk_d3d12_sparse_opaque_bind *in = &batch->opaque[i];

         binds[i] = (VkSparseMemoryBind){
            .resourceOffset = in->resource_offset,
            .size = in->size,
            .memory = in->memory,
            .memoryOffset = in->memory_offset,
            .flags = 0,
         };
      }
      *out_opaque = binds;
   }

   if (batch->image_bind_count > 0) {
      VkSparseImageMemoryBind *binds =
         malloc(sizeof(*binds) * batch->image_bind_count);

      if (binds == NULL) {
         free(*out_opaque);
         *out_opaque = NULL;
         if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_PARAMS))
            mesa_loge("panvk_d3d12: sparse bind rejected: no host memory for "
                      "%u image region binding(s)", batch->image_bind_count);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }

      for (uint32_t i = 0; i < batch->image_bind_count; i++) {
         const struct panvk_d3d12_sparse_image_bind *in =
            &batch->image_binds[i];

         binds[i] = (VkSparseImageMemoryBind){
            .subresource =
               {
                  .aspectMask = aspect,
                  .mipLevel = in->mip_level,
                  .arrayLayer = in->array_layer,
               },
            .offset =
               {
                  .x = (int32_t)in->offset_x,
                  .y = (int32_t)in->offset_y,
                  .z = (int32_t)in->offset_z,
               },
            .extent =
               {
                  .width = in->width,
                  .height = in->height,
                  .depth = in->depth,
               },
            .memory = in->memory,
            .memoryOffset = in->memory_offset,
            .flags = 0,
         };
      }
      *out_image_binds = binds;
   }

   *out = (struct panvk_sparse_bind_batch){
      .buffer = buf,
      .image = img,
      .opaque = *out_opaque,
      .opaque_count = batch->opaque_count,
      .image_binds = *out_image_binds,
      .image_bind_count = batch->image_bind_count,
   };
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_sparse_bind(struct panvk_device *device,
                                 struct panvk_d3d12_queue *queue,
                                 uint64_t after_value,
                                 const struct panvk_d3d12_sparse_bind *batch,
                                 uint64_t *out_done)
{
   struct panvk_sparse_bind_batch converted;
   VkSparseMemoryBind *opaque = NULL;
   VkSparseImageMemoryBind *image_binds = NULL;
   struct panvk_sparse_sync_point sync;
   VkResult result;

   if (out_done != NULL)
      *out_done = 0;

   if (device == NULL || batch == NULL || out_done == NULL ||
       (batch->buffer == VK_NULL_HANDLE) == (batch->image == VK_NULL_HANDLE) ||
       (batch->opaque_count > 0 && batch->opaque == NULL) ||
       (batch->image_bind_count > 0 && batch->image_binds == NULL)) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_PARAMS))
         mesa_loge("panvk_d3d12: sparse bind rejected: device is %s, batch is "
                   "%s, out_done is %s, buffer 0x%" PRIx64 ", image 0x%" PRIx64
                   ", opaque %s (%u), image binds %s (%u): the batch needs one "
                   "object, non-null arrays for the counts and an output pointer",
                   device == NULL ? "NULL" : "valid",
                   batch == NULL ? "NULL" : "valid",
                   out_done == NULL ? "NULL" : "valid",
                   batch == NULL ? (uint64_t)0 : (uint64_t)batch->buffer,
                   batch == NULL ? (uint64_t)0 : (uint64_t)batch->image,
                   batch == NULL || batch->opaque == NULL ? "NULL" : "valid",
                   batch == NULL ? 0 : batch->opaque_count,
                   batch == NULL || batch->image_binds == NULL ? "NULL" : "valid",
                   batch == NULL ? 0 : batch->image_bind_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (batch->buffer != VK_NULL_HANDLE && batch->image_bind_count > 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_PARAMS))
         mesa_loge("panvk_d3d12: sparse bind rejected: buffer 0x%" PRIx64
                   " received %u image region binding(s); a buffer has no image "
                   "regions",
                   (uint64_t)batch->buffer, batch->image_bind_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (queue == NULL && after_value != 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_QUEUE))
         mesa_loge("panvk_d3d12: sparse bind rejected: queue is NULL, after "
                   "value %" PRIu64 ": a nonzero completion point needs the "
                   "queue that owns it", after_value);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = sparse_bind_convert(batch, &converted, &opaque, &image_binds);
   if (result != VK_SUCCESS)
      return result;

   if (queue != NULL && !sparse_queue_sync_point(queue, after_value, &sync)) {
      free(opaque);
      free(image_binds);
      return VK_ERROR_UNKNOWN;
   }

   result = panvk_sparse_bind_after(
      device, &converted, queue != NULL ? &sync : NULL,
      queue != NULL ? PANVK_SPARSE_BIND_QUEUED : 0, out_done);

   free(opaque);
   free(image_binds);

   /* 失败时 *out_done 不为 0 表示至少一块页表更新已排出：全部排出而 GPU 等待
    * 没有发出，或中途一块回错而前面的块已排出（panvk_sparse_update 已对它们的
    * 完成点发过 GPU 等待）。分页上下文仍会把栅栏信号到 *out_done，队列的下一个
    * 信号值同样要从它加一起。*out_done 为 0 时一块都没排出，队列的点不动。 */
   if (result == VK_SUCCESS || *out_done != 0)
      panvk_d3d12_internal_queue_note_sparse_done(queue, *out_done);

   return result;
}

VkResult
panvk_d3d12_internal_sparse_bind_repeat(
   struct panvk_device *device, struct panvk_d3d12_queue *queue,
   uint64_t after_value, VkBuffer buffer, VkImage image, VkDeviceMemory memory,
   uint64_t memory_offset, uint64_t range, uint64_t *out_done)
{
   struct panvk_sparse_sync_point sync;
   VkResult result;

   if (out_done != NULL)
      *out_done = 0;

   if (device == NULL || out_done == NULL ||
       (buffer == VK_NULL_HANDLE) == (image == VK_NULL_HANDLE) ||
       memory == VK_NULL_HANDLE) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_PARAMS))
         mesa_loge("panvk_d3d12: sparse repeat bind rejected: device is %s, "
                   "out_done is %s, buffer 0x%" PRIx64 ", image 0x%" PRIx64
                   ", memory 0x%" PRIx64 ": the call needs one object, a nonzero "
                   "memory object and an output pointer",
                   device == NULL ? "NULL" : "valid",
                   out_done == NULL ? "NULL" : "valid", (uint64_t)buffer,
                   (uint64_t)image, (uint64_t)memory);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (queue == NULL && after_value != 0) {
      if (panvk_d3d12_sparse_log_once(PANVK_D3D12_SPARSE_LOG_BIND_QUEUE))
         mesa_loge("panvk_d3d12: sparse repeat bind rejected: queue is NULL, "
                   "after value %" PRIu64 ": a nonzero completion point needs "
                   "the queue that owns it", after_value);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (queue != NULL && !sparse_queue_sync_point(queue, after_value, &sync))
      return VK_ERROR_UNKNOWN;

   VK_FROM_HANDLE(panvk_buffer, buf, buffer);
   VK_FROM_HANDLE(panvk_image, img, image);

   result = panvk_sparse_bind_repeat_after(
      device, buf, img, memory, memory_offset, range,
      queue != NULL ? &sync : NULL,
      queue != NULL ? PANVK_SPARSE_BIND_QUEUED : 0, out_done);

   /* 失败而 *out_done 不为 0 的含义同 panvk_d3d12_internal_sparse_bind。 */
   if (result == VK_SUCCESS || *out_done != 0)
      panvk_d3d12_internal_queue_note_sparse_done(queue, *out_done);

   return result;
}

#endif /* PAN_WDDM */
