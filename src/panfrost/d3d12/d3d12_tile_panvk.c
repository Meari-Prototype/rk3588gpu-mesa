/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-API
 *
 * 设备后端表的稀疏一节：建与拆保留资源的 PanVK 稀疏对象、取稀疏布局与格式属性、
 * 取物理设备的稀疏特性，以及把块绑定排到队列的完成点之后。前端
 * （d3d12_reserved.c、d3d12_tile_map.c 等）经这张表调用，本文件只做换算与转交：
 *
 * - 建稀疏缓冲：usage 是 VkBufferUsageFlags 的位，块数由 PanVK 按 64 KiB 取整后
 *   交回；块大小与 PanVK 的 PANVK_D3D12_SPARSE_TILE_BYTES 相等，由本文件的编译期
 *   断言核对。
 * - 建稀疏图像：把 struct d3d12_image_params 换成 VkImageCreateInfo（二维、单采样、
 *   最优 tiling、不带修饰符链）；两个稀疏位由 PanVK 一侧加上。取值不合的在这里写
 *   原因并返回 E_FAIL。
 * - 布局、格式属性与特性三项把 PanVK 交回的字段逐个复制进前端结构，前端不读
 *   PanVK 的结构。
 * - 绑定两项把前端结构换成 panvk_d3d12.h"稀疏"一节的数组（句柄经 uintptr_t
 *   换算），调用期间分配，返回前释放；队列句柄不透明，按原样转交。队列必须
 *   非空：D3D12 传输上的 kmod 设备没有设备稀疏上下文，页表更新只能排在某条
 *   D3D12 队列的同步点之后（同步点 0 合法，表示立即执行），空队列在这里写原因
 *   拒绝，不交给 PanVK。原因行的前缀取批里调用方给的入口名（what）。
 *
 * 失败原因由 PanVK 一侧写出（对象、操作下标、字段与取值），本文件只写自己判出的
 * 参数与取值问题，并按 d3d12_sparse_backend.h 稀疏一节的规则折算返回码。本文件只被 D3D12 驱动
 * 编译（src/panfrost/d3d12/meson.build 的一份静态库），Vulkan 驱动那一档的编译
 * 单元不因本文件增加。
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>

#include "d3d12_panvk_backend.h"

#include "d3d12_layout_rules.h"

/* 块大小两个头各写一份（前端不引 PanVK 的头），相等由这里核对。 */
_Static_assert(D3D12_SPARSE_TILE_BYTES == PANVK_D3D12_SPARSE_TILE_BYTES,
               "the front-end and PanVK tile sizes are the same");

HRESULT
d3d12_panvk_sparse_buffer_create(struct d3d12_device *dev, uint32_t usage,
                                 uint64_t size, void **out_buffer,
                                 struct d3d12_sparse_buffer_info *out_info)
{
   VkBuffer buffer = VK_NULL_HANDLE;
   struct panvk_d3d12_sparse_buffer_info info;
   VkResult result;

   if (out_buffer != NULL)
      *out_buffer = NULL;
   if (out_info != NULL)
      *out_info = (struct d3d12_sparse_buffer_info){};

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out_buffer == NULL || out_info == NULL) {
      D3D12_LOG_ONCE("sparse_buffer_create: outputs",
                     "pfnCreateHeapAndResource: sparse buffer create: out_buffer "
                     "is %s, out_info is %s, size %" PRIu64 ", usage 0x%x, return "
                     "E_FAIL (0x80004005)",
                     out_buffer == NULL ? "NULL" : "valid",
                     out_info == NULL ? "NULL" : "valid", size, usage);
      return E_FAIL;
   }

   result = panvk_d3d12_internal_sparse_buffer_create(
      dev->logical_device, usage, size, &buffer, &info);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateHeapAndResource: sparse buffer create: size "
                      "%" PRIu64 ", usage 0x%x failed (VkResult %d, HRESULT "
                      "0x%08lx)", size, usage, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }

   *out_buffer = D3D12_PANVK_FROM_VK(buffer);
   *out_info = (struct d3d12_sparse_buffer_info){
      .address = info.address,
      .tile_count = info.tile_count,
   };
   return S_OK;
}

void
d3d12_panvk_sparse_buffer_destroy(struct d3d12_device *dev, void *buffer)
{
   if (dev == NULL || dev->logical_device == NULL || buffer == NULL)
      return;

   panvk_d3d12_internal_sparse_buffer_destroy(
      dev->logical_device, D3D12_PANVK_TO_VK(VkBuffer, buffer));
}

/* 建图像参数换成二维稀疏图像要求的 VkImageCreateInfo。取值不合时写原因并回
 * E_FAIL；params 只在调用期间读取。 */
static HRESULT
d3d12_panvk_sparse_image_ci(const struct d3d12_image_params *params,
                            VkImageCreateInfo *out)
{
   VkFormat format;

   if (params == NULL || out == NULL) {
      D3D12_LOG_ONCE("sparse_image_create: params",
                     "pfnCreateHeapAndResource: sparse image create: params is "
                     "%s, out is %s, return E_FAIL (0x80004005)",
                     params == NULL ? "NULL" : "valid",
                     out == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   if (params->type != D3D12DDI_RT_TEXTURE2D) {
      D3D12_LOG_ONCE("sparse_image_create: type",
                     "pfnCreateHeapAndResource: sparse image create: resource "
                     "type %d is not a 2D texture, format %d, return E_FAIL "
                     "(0x80004005)",
                     (int)params->type, (int)params->format);
      return E_FAIL;
   }

   if (params->sample_count != 1) {
      D3D12_LOG_ONCE("sparse_image_create: samples",
                     "pfnCreateHeapAndResource: sparse image create: sample "
                     "count %u, format %d, return E_FAIL (0x80004005)",
                     params->sample_count, (int)params->format);
      return E_FAIL;
   }

   format = d3d12_panvk_vk_format(params->format);
   if (format == VK_FORMAT_UNDEFINED) {
      D3D12_LOG_ONCE("sparse_image_create: format",
                     "pfnCreateHeapAndResource: sparse image create: format %d "
                     "has no Vulkan counterpart, return E_FAIL (0x80004005)",
                     (int)params->format);
      return E_FAIL;
   }

   if (params->width == 0 || params->height == 0 || params->mip_levels == 0 ||
       params->depth_or_layers == 0 || params->width > UINT32_MAX) {
      D3D12_LOG_ONCE("sparse_image_create: extent",
                     "pfnCreateHeapAndResource: sparse image create: extent "
                     "%" PRIu64 "x%u, mips %u, layers %u, return E_FAIL "
                     "(0x80004005)",
                     params->width, params->height, params->mip_levels,
                     params->depth_or_layers);
      return E_FAIL;
   }

   *out = (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {
         .width = (uint32_t)params->width,
         .height = params->height,
         .depth = 1,
      },
      .mipLevels = params->mip_levels,
      .arrayLayers = params->depth_or_layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = (VkImageUsageFlags)params->usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .flags = (VkImageCreateFlags)params->create_flags,
   };
   return S_OK;
}

HRESULT
d3d12_panvk_sparse_image_create(struct d3d12_device *dev,
                                const struct d3d12_image_params *params,
                                void **out_image, uint64_t *out_address)
{
   VkImageCreateInfo ci;
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   HRESULT hr;
   VkResult result;

   if (out_image != NULL)
      *out_image = NULL;
   if (out_address != NULL)
      *out_address = 0;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out_image == NULL || out_address == NULL) {
      D3D12_LOG_ONCE("sparse_image_create: outputs",
                     "pfnCreateHeapAndResource: sparse image create: out_image "
                     "is %s, out_address is %s, return E_FAIL (0x80004005)",
                     out_image == NULL ? "NULL" : "valid",
                     out_address == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   hr = d3d12_panvk_sparse_image_ci(params, &ci);
   if (hr != S_OK)
      return hr;

   result = panvk_d3d12_internal_sparse_image_create(dev->logical_device, &ci,
                                                     &image, &address);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateHeapAndResource: sparse image create: format %d, "
                      "width %" PRIu64 ", height %u, mips %u, layers %u failed "
                      "(VkResult %d, HRESULT 0x%08lx)",
                      (int)params->format, params->width, params->height,
                      params->mip_levels, params->depth_or_layers, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }

   *out_image = D3D12_PANVK_FROM_VK(image);
   *out_address = address;
   return S_OK;
}

void
d3d12_panvk_sparse_image_destroy(struct d3d12_device *dev, void *image)
{
   if (dev == NULL || dev->logical_device == NULL || image == NULL)
      return;

   panvk_d3d12_internal_sparse_image_destroy(
      dev->logical_device, D3D12_PANVK_TO_VK(VkImage, image));
}

HRESULT
d3d12_panvk_sparse_image_layout(struct d3d12_device *dev, void *image,
                                struct d3d12_sparse_image_layout *out)
{
   struct panvk_d3d12_sparse_image_layout layout;
   VkResult result;

   if (out != NULL)
      *out = (struct d3d12_sparse_image_layout){};

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (image == NULL || out == NULL) {
      D3D12_LOG_ONCE("sparse_image_layout: params",
                     "pfnGetResourceTiling: sparse image layout: image is %s, "
                     "out is %s, return E_FAIL (0x80004005)",
                     image == NULL ? "NULL" : "valid",
                     out == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   result = panvk_d3d12_internal_sparse_image_layout(
      dev->logical_device, D3D12_PANVK_TO_VK(VkImage, image), &layout);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnGetResourceTiling: sparse image layout of image %p "
                      "failed (VkResult %d, HRESULT 0x%08lx)", image,
                      (int)result, (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }

   *out = (struct d3d12_sparse_image_layout){
      .granularity_width = layout.granularity_width,
      .granularity_height = layout.granularity_height,
      .granularity_depth = layout.granularity_depth,
      .standard = layout.standard,
      .single_miptail = layout.single_miptail,
      .mip_tail_first_lod = layout.mip_tail_first_lod,
      .mip_tail_size = layout.mip_tail_size,
      .mip_tail_offset = layout.mip_tail_offset,
      .mip_tail_stride = layout.mip_tail_stride,
      .packed_tiles_per_slice = layout.packed_tiles_per_slice,
   };
   return S_OK;
}

HRESULT
d3d12_panvk_sparse_format_props(struct d3d12_device *dev, uint32_t pipe_format,
                                uint32_t sample_count, uint32_t usage,
                                struct d3d12_sparse_format_props *out)
{
   struct panvk_d3d12_sparse_format_props props;
   VkFormat format;
   VkResult result;

   if (out != NULL)
      *out = (struct d3d12_sparse_format_props){};

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out == NULL) {
      D3D12_LOG_ONCE("sparse_format_props: out",
                     "pfnCheckFormatSupport: sparse format properties: out is "
                     "NULL, pipe format %u, samples %u, usage 0x%x, return "
                     "E_FAIL (0x80004005)", pipe_format, sample_count, usage);
      return E_FAIL;
   }

   format = d3d12_panvk_vk_format((enum pipe_format)pipe_format);
   if (format == VK_FORMAT_UNDEFINED) {
      /* 没有 Vulkan 对应项：按不支持回答，不算失败（与格式能力一项同口径）。 */
      return S_OK;
   }

   result = panvk_d3d12_internal_sparse_format_props(
      dev->logical_device, format, sample_count, usage, &props);
   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCheckFormatSupport: sparse format properties of pipe "
                      "format %u, samples %u, usage 0x%x failed (VkResult %d, "
                      "HRESULT 0x%08lx)", pipe_format, sample_count, usage,
                      (int)result, (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }

   *out = (struct d3d12_sparse_format_props){
      .supported = props.supported,
      .standard = props.standard,
      .granularity_width = props.granularity_width,
      .granularity_height = props.granularity_height,
      .granularity_depth = props.granularity_depth,
   };
   return S_OK;
}

bool
d3d12_panvk_sparse_features(struct d3d12_device *dev,
                            struct d3d12_sparse_features *out)
{
   struct panvk_d3d12_sparse_features features;

   if (out != NULL)
      *out = (struct d3d12_sparse_features){};

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return false;
   if (out == NULL) {
      D3D12_LOG_ONCE("sparse_features: out",
                     "pfnGetCaps: sparse features: out is NULL, return false");
      return false;
   }

   if (!panvk_d3d12_internal_sparse_features(dev->logical_device, &features))
      return false;

   *out = (struct d3d12_sparse_features){
      .sparse_binding = features.sparse_binding,
      .sparse_residency_buffer = features.sparse_residency_buffer,
      .sparse_residency_image_2d = features.sparse_residency_image_2d,
      .residency_standard_2d_block_shape =
         features.residency_standard_2d_block_shape,
      .sparse_residency_4_samples = features.sparse_residency_4_samples,
      .filter_minmax_single_component_formats =
         features.filter_minmax_single_component_formats,
   };
   return true;
}

/* 把前端的一批绑定换成 PanVK 一侧的数组。两个数组按个数在调用期间分配，由调用方
 * 释放。返回 E_OUTOFMEMORY 表示分配失败（已写原因）。 */
static HRESULT
d3d12_panvk_sparse_bind_convert(
   const char *what, const struct d3d12_sparse_bind *batch,
   struct panvk_d3d12_sparse_bind *out,
   struct panvk_d3d12_sparse_opaque_bind **out_opaque,
   struct panvk_d3d12_sparse_image_bind **out_image_binds)
{
   *out_opaque = NULL;
   *out_image_binds = NULL;

   if (batch->opaque_count > 0) {
      struct panvk_d3d12_sparse_opaque_bind *binds =
         malloc(sizeof(*binds) * batch->opaque_count);

      if (binds == NULL) {
         d3d12_log_error("%s: sparse bind: no host memory for %u opaque "
                         "binding(s)", what, batch->opaque_count);
         return E_OUTOFMEMORY;
      }

      for (uint32_t i = 0; i < batch->opaque_count; i++) {
         const struct d3d12_sparse_opaque_bind *in = &batch->opaque[i];

         binds[i] = (struct panvk_d3d12_sparse_opaque_bind){
            .resource_offset = in->resource_offset,
            .size = in->size,
            .memory = D3D12_PANVK_TO_VK(VkDeviceMemory, in->memory),
            .memory_offset = in->memory_offset,
         };
      }
      *out_opaque = binds;
   }

   if (batch->image_bind_count > 0) {
      struct panvk_d3d12_sparse_image_bind *binds =
         malloc(sizeof(*binds) * batch->image_bind_count);

      if (binds == NULL) {
         free(*out_opaque);
         *out_opaque = NULL;
         d3d12_log_error("%s: sparse bind: no host memory for %u image region "
                         "binding(s)", what, batch->image_bind_count);
         return E_OUTOFMEMORY;
      }

      for (uint32_t i = 0; i < batch->image_bind_count; i++) {
         const struct d3d12_sparse_image_bind *in = &batch->image_binds[i];

         binds[i] = (struct panvk_d3d12_sparse_image_bind){
            .memory = D3D12_PANVK_TO_VK(VkDeviceMemory, in->memory),
            .memory_offset = in->memory_offset,
            .mip_level = in->mip_level,
            .array_layer = in->array_layer,
            .offset_x = in->offset_x,
            .offset_y = in->offset_y,
            .offset_z = in->offset_z,
            .width = in->width,
            .height = in->height,
            .depth = in->depth,
         };
      }
      *out_image_binds = binds;
   }

   *out = (struct panvk_d3d12_sparse_bind){
      .buffer = D3D12_PANVK_TO_VK(VkBuffer, batch->buffer),
      .image = D3D12_PANVK_TO_VK(VkImage, batch->image),
      .opaque = *out_opaque,
      .opaque_count = batch->opaque_count,
      .image_binds = *out_image_binds,
      .image_bind_count = batch->image_bind_count,
   };
   return S_OK;
}

HRESULT
d3d12_panvk_sparse_bind(struct d3d12_device *dev, void *queue,
                        uint64_t after_value,
                        const struct d3d12_sparse_bind *batch,
                        uint64_t *out_done)
{
   struct panvk_d3d12_sparse_bind converted;
   struct panvk_d3d12_sparse_opaque_bind *opaque = NULL;
   struct panvk_d3d12_sparse_image_bind *image_binds = NULL;
   const char *what =
      batch != NULL && batch->what != NULL ? batch->what : "sparse bind";
   HRESULT hr;
   VkResult result;

   if (out_done != NULL)
      *out_done = 0;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (queue == NULL) {
      d3d12_log_once(__func__, "queue",
                     "%s: sparse bind rejected: queue is NULL, after value "
                     "%" PRIu64 ": page table updates on this device are "
                     "ordered by the caller with a D3D12 queue sync point, "
                     "there is no device sparse context, return E_INVALIDARG "
                     "(0x80070057)", what, after_value);
      return E_INVALIDARG;
   }
   if (batch == NULL || out_done == NULL ||
       ((batch->buffer == NULL) == (batch->image == NULL)) ||
       (batch->opaque_count > 0 && batch->opaque == NULL) ||
       (batch->image_bind_count > 0 && batch->image_binds == NULL)) {
      D3D12_LOG_ONCE("sparse_bind: batch",
                     "sparse bind: batch is %s, out_done is %s, buffer is %p, "
                     "image is %p, %u opaque and %u image binding(s), return "
                     "E_FAIL (0x80004005)",
                     batch == NULL ? "NULL" : "valid",
                     out_done == NULL ? "NULL" : "valid",
                     batch == NULL ? NULL : batch->buffer,
                     batch == NULL ? NULL : batch->image,
                     batch == NULL ? 0 : batch->opaque_count,
                     batch == NULL ? 0 : batch->image_bind_count);
      return E_FAIL;
   }

   hr = d3d12_panvk_sparse_bind_convert(what, batch, &converted, &opaque,
                                       &image_binds);
   if (hr != S_OK)
      return hr;

   result = panvk_d3d12_internal_sparse_bind(
      dev->logical_device, (struct panvk_d3d12_queue *)queue, after_value,
      &converted, out_done);

   free(opaque);
   free(image_binds);

   if (result != VK_SUCCESS) {
      d3d12_log_error("%s: sparse bind of %u opaque and %u image binding(s) "
                      "on queue %p after point %" PRIu64 " failed (VkResult "
                      "%d, HRESULT 0x%08lx)", what, batch->opaque_count,
                      batch->image_bind_count, queue, after_value, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }

   return S_OK;
}

HRESULT
d3d12_panvk_sparse_bind_repeat(struct d3d12_device *dev, void *queue,
                               uint64_t after_value, void *buffer, void *image,
                               void *memory, uint64_t memory_offset,
                               uint64_t range, uint64_t *out_done)
{
   VkResult result;

   if (out_done != NULL)
      *out_done = 0;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (queue == NULL) {
      D3D12_LOG_ONCE("sparse_bind_repeat: queue",
                     "sparse repeat bind rejected: queue is NULL, after value "
                     "%" PRIu64 ", memory %p, range %" PRIu64 ": page table "
                     "updates on this device are ordered by the caller with a "
                     "D3D12 queue sync point, there is no device sparse "
                     "context, return E_INVALIDARG (0x80070057)",
                     after_value, memory, range);
      return E_INVALIDARG;
   }
   if (out_done == NULL || ((buffer == NULL) == (image == NULL)) ||
       memory == NULL) {
      D3D12_LOG_ONCE("sparse_bind_repeat: params",
                     "sparse repeat bind: out_done is %s, buffer is %p, image "
                     "is %p, memory is %p, return E_FAIL (0x80004005)",
                     out_done == NULL ? "NULL" : "valid", buffer, image, memory);
      return E_FAIL;
   }

   result = panvk_d3d12_internal_sparse_bind_repeat(
      dev->logical_device, (struct panvk_d3d12_queue *)queue, after_value,
      D3D12_PANVK_TO_VK(VkBuffer, buffer),
      D3D12_PANVK_TO_VK(VkImage, image),
      D3D12_PANVK_TO_VK(VkDeviceMemory, memory), memory_offset, range,
      out_done);
   if (result != VK_SUCCESS) {
      d3d12_log_error("sparse repeat bind: memory %p, offset %" PRIu64
                      ", range %" PRIu64 " failed (VkResult %d, HRESULT "
                      "0x%08lx)", memory, memory_offset, range, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }

   return S_OK;
}
