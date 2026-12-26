/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频纹理布局的填法与查询（模块文档 rk3588gpu-win/docs/video/d3d12-video/resources/）。
 *
 * 布局的公式只有公共层一处（VideoFormatLayout.h 的 vfmtComputeD3d12Layout）：本文件把
 * 它的结果装进 struct d3d12_video_res_layout，不另算行距、对齐高度、平面偏移与
 * 层大小。编码只供参考资源的每层另留重建帧区：层大小取公共层的层大小与重建帧
 * 字节数的较大者（d3d12_video_res_layer_bytes），层距与总大小按 vfmtFillLayout
 * 的同一条规则随层大小放大。纹理对象的布局由 d3d12_texture.c 在建立时填，本文件
 * 的查询只读它。
 *
 * 本文件编进 d3d12 的前端静态库（d3d12/meson.build），x64 档在电脑上单测。
 *
 * 文档：VID-D12V-RES
 */

#include "d3d12_video_res.h"

#include "d3d12_format.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_enc_layout.h"

/* 视频格式的平面构成（VideoFormat.h 的 vfmtGetInfo）与 D3D12 的布局
 * （VideoFormatLayout.h 的 vfmtComputeD3d12Layout）。 */
#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/VideoFormatLayout.h"

#include <stdlib.h>
#include <string.h>

bool
d3d12_video_res_layout_fill(DXGI_FORMAT format, uint32_t width, uint32_t height,
                            uint32_t layers, unsigned kind,
                            struct d3d12_video_res_layout *out)
{
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)format);
   struct VfmtLayout layout;
   uint64_t recon_slice_bytes = 0;
   uint64_t layer_bytes;

   /* 公共层收的四种视频格式都按这一份布局算：NV12 与 P010 是两平面，YUY2 与
    * AYUV 是单平面打包（vfmtFillLayout 对单平面只排亮度一层，平面 1 偏移写 0）。 */
   if (info == NULL || out == NULL ||
       (info->num_planes != 1u && info->num_planes != 2u))
      return false;

   /* 编码只供参考资源的每层另留重建帧区：字节数由编码库的布局函数算，尺寸在库
    * 的界外时回假，由调用方按库的原因码写拒绝行。 */
   if (kind == D3D12_VIDEO_RES_KIND_ENCODE_REF &&
       d3d12_video_enc_recon_slice_bytes(width, height, &recon_slice_bytes) != 0)
      return false;

   vfmtComputeD3d12Layout(info, width, height, layers, &layout);
   layer_bytes = d3d12_video_res_layer_bytes(layout.slice_size,
                                             recon_slice_bytes);

   *out = (struct d3d12_video_res_layout){
      .format = format,
      .width = width,
      .height = height,
      .layers = layers,
      .kind = kind,
      .row_pitch = layout.row_pitch,
      .aligned_height = layout.aligned_height,
      .plane_offset = { layout.plane_offset[0], layout.plane_offset[1] },
      .slice_size = layer_bytes,
      /* 层距与总大小按 vfmtFillLayout 的同一条规则随层大小放大：单层层距为 0、
       * 总大小是一层，多层时层距等于层大小、总大小是层大小乘层数。 */
      .array_stride = layers > 1 ? layer_bytes : 0,
      .total_size = layers > 1 ? layer_bytes * layers : layer_bytes,
      .recon_slice_bytes = recon_slice_bytes,
   };
   return true;
}

bool
d3d12_video_res_layout_recorded(DXGI_FORMAT format, uint32_t width,
                                uint32_t height, uint32_t layers,
                                uint64_t row_pitch, uint64_t plane1_offset,
                                uint64_t slice_pitch, uint64_t total_size,
                                struct d3d12_video_res_layout *out)
{
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)format);
   uint64_t aligned_height;
   uint64_t slice_size;

   if (info == NULL || out == NULL || row_pitch == 0 || layers == 0 ||
       (info->num_planes != 1u && info->num_planes != 2u))
      return false;

   /* 每层的大小：单层取整幅大小，多层取记下的层距，层距乘层数不能超过整幅。 */
   if (layers > 1u) {
      if (slice_pitch == 0 || slice_pitch > total_size / layers)
         return false;
      slice_size = slice_pitch;
   } else {
      slice_size = total_size;
   }

   /* 两平面：色度起点之前的整行都归亮度，对齐高度取这个行数，不能少于高度；
    * 色度按半高的行数放在层内。单平面打包格式没有色度，对齐高度取高度。 */
   if (info->num_planes == 2u) {
      aligned_height = plane1_offset / row_pitch;
      if (aligned_height < height || aligned_height > UINT32_MAX ||
          plane1_offset + row_pitch * ((height + 1u) / 2u) > slice_size)
         return false;
   } else {
      if (plane1_offset != 0 || row_pitch * height > slice_size)
         return false;
      aligned_height = height;
   }

   *out = (struct d3d12_video_res_layout){
      .format = format,
      .width = width,
      .height = height,
      .layers = layers,
      .kind = D3D12_VIDEO_RES_KIND_PLAIN,
      .row_pitch = row_pitch,
      .aligned_height = (uint32_t)aligned_height,
      .plane_offset = { 0, plane1_offset },
      .slice_size = slice_size,
      .array_stride = layers > 1u ? slice_size : 0,
      .total_size = total_size,
      .recon_slice_bytes = 0,
   };
   return true;
}

const char *
d3d12_video_res_kind_name(unsigned kind)
{
   switch (kind) {
   case D3D12_VIDEO_RES_KIND_PLAIN:
      return "plain";
   case D3D12_VIDEO_RES_KIND_DECODE_REF:
      return "decode-ref";
   case D3D12_VIDEO_RES_KIND_ENCODE_REF:
      return "encode-ref";
   default:
      return "unknown";
   }
}

void
d3d12_video_res_cache_set(struct d3d12_video_res_cache *cache,
                          const struct d3d12_video_res_layout *layout)
{
   *cache = (struct d3d12_video_res_cache){
      .row_pitch = layout->row_pitch,
      .aligned_height = layout->aligned_height,
      .kind = layout->kind,
      .plane_offset = { layout->plane_offset[0], layout->plane_offset[1] },
      .slice_size = layout->slice_size,
      .array_stride = layout->array_stride,
      .total_size = layout->total_size,
      .recon_slice_bytes = layout->recon_slice_bytes,
   };
}

bool
d3d12_video_res_layout_get(const struct d3d12_resource *resource,
                           struct d3d12_video_res_layout *out)
{
   if (resource == NULL || out == NULL || !d3d12_resource_is_created(resource))
      return false;
   if (!d3d12_format_is_video(resource->desc.Format))
      return false;

   *out = (struct d3d12_video_res_layout){
      .format = resource->desc.Format,
      .width = (uint32_t)resource->desc.Width,
      .height = resource->desc.Height,
      .layers = d3d12_texture_rules_layer_count(&resource->desc),
      .kind = resource->texture.video.kind,
      .row_pitch = resource->texture.video.row_pitch,
      .aligned_height = resource->texture.video.aligned_height,
      .plane_offset = { resource->texture.video.plane_offset[0],
                        resource->texture.video.plane_offset[1] },
      .slice_size = resource->texture.video.slice_size,
      .array_stride = resource->texture.video.array_stride,
      .total_size = resource->texture.video.total_size,
      .recon_slice_bytes = resource->texture.video.recon_slice_bytes,
   };
   return true;
}

HRESULT
d3d12_video_res_va32(struct d3d12_device *dev,
                     const struct d3d12_resource *resource, uint64_t *out_va)
{
   struct d3d12_heap *heap;
   uint64_t heap_va = 0;
   uint64_t va;
   HRESULT hr;

   if (out_va != NULL)
      *out_va = 0;
   if (dev == NULL || resource == NULL || out_va == NULL ||
       !d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("video res va32 no resource",
                     "d3d12_video_res_va32: invalid argument: resource %p is "
                     "not created or an argument is NULL (dev=%p out=%p), "
                     "return E_INVALIDARG (0x80070057)",
                     (const void *)resource, (const void *)dev,
                     (void *)out_va);
      return E_INVALIDARG;
   }

   heap = resource->heap;
   if (heap == NULL || d3d12_heap_allocation(heap) == 0) {
      D3D12_LOG_ONCE("video res va32 no heap allocation",
                     "d3d12_video_res_va32: resource %p heap %p has no "
                     "allocation (hAllocation=0x%08x), return E_INVALIDARG "
                     "(0x80070057)",
                     (const void *)resource, (void *)heap,
                     heap != NULL ? (unsigned)d3d12_heap_allocation(heap) : 0u);
      return E_INVALIDARG;
   }

   hr = d3d12_heap_video_va32(dev, heap, &heap_va);
   if (FAILED(hr))
      return hr;

   va = heap_va + resource->offset;
   if (va > 0xFFFFFFFFull) {
      D3D12_LOG_ONCE("video res va32 overflow",
                     "d3d12_video_res_va32: heap %p video address 0x%llx plus "
                     "the offset 0x%llx of resource %p exceeds 32 bits, "
                     "return E_INVALIDARG (0x80070057)",
                     (void *)heap, (unsigned long long)heap_va,
                     (unsigned long long)resource->offset,
                     (const void *)resource);
      return E_INVALIDARG;
   }

   *out_va = va;
   return S_OK;
}

HRESULT
d3d12_video_res_create_internal(struct d3d12_device *dev, DXGI_FORMAT format,
                                UINT width, UINT height,
                                struct d3d12_resource **out)
{
   struct d3d12_video_res_layout layout;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc_info;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HRESOURCE hResource;
   struct d3d12_heap *heap = NULL;
   struct d3d12_resource *resource = NULL;
   HRESULT hr;

   if (out != NULL)
      *out = NULL;
   if (dev == NULL || out == NULL || width == 0 || height == 0) {
      d3d12_log_once("d3d12_video_res_create_internal", "invalid arg",
                     "d3d12: video-res create_internal rejected: dev=%p "
                     "out=%p size=%ux%u, return E_INVALIDARG (0x80070057)",
                     (void *)dev, (void *)out, (unsigned)width,
                     (unsigned)height);
      return E_INVALIDARG;
   }

   if (!d3d12_video_res_layout_fill(format, width, height, 1u,
                                    D3D12_VIDEO_RES_KIND_PLAIN, &layout)) {
      d3d12_log_once("d3d12_video_res_create_internal", "bad layout",
                     "d3d12: video-res create_internal rejected: unsupported "
                     "format %u or size %ux%u, return E_INVALIDARG (0x80070057)",
                     (unsigned)format, (unsigned)width, (unsigned)height);
      return E_INVALIDARG;
   }

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   d3d12_resource_check_allocation_info(
      hDevice, &desc, (D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS)0, 0u, 1u,
      &alloc_info);
   if (alloc_info.ResourceDataSize == UINT64_MAX ||
       alloc_info.ResourceDataSize == 0) {
      d3d12_log_once("d3d12_video_res_create_internal", "alloc info",
                     "d3d12: video-res create_internal failed: dev=%p format=%u "
                     "size=%ux%u returned unsupported allocation size, return "
                     "E_FAIL (0x80004005)",
                     (void *)dev, (unsigned)format, (unsigned)width,
                     (unsigned)height);
      return E_FAIL;
   }

   heap = calloc(1, d3d12_heap_private_size());
   resource = calloc(1, d3d12_resource_private_size());
   if (heap == NULL || resource == NULL) {
      d3d12_log_once("d3d12_video_res_create_internal", "oom",
                     "d3d12: video-res create_internal failed: out of host "
                     "memory for format=%u size=%ux%u, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned)format, (unsigned)width, (unsigned)height);
      free(resource);
      free(heap);
      return E_OUTOFMEMORY;
   }

   /* 内部纹理不能落到只含 BUFFERS 的嵌入式堆（纹理安置校验要求 NON_RT_DS_TEXTURES）：
    * 这里直接走 L0 不可映射的非 RT/DS 纹理堆 + 提交纹理创建路径。 */
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = alloc_info.ResourceDataSize;
   heap_desc.Alignment = 0;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap;
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource;

   hr = d3d12_heap_create(hDevice, hHeap, hRTHeap, &heap_desc);
   if (FAILED(hr)) {
      d3d12_log_once("d3d12_video_res_create_internal", "heap create",
                     "d3d12: video-res create_internal failed: dev=%p format=%u "
                     "size=%ux%u heap bytes=%llu, d3d12_heap_create returned "
                     "HRESULT 0x%08x",
                     (void *)dev, (unsigned)format, (unsigned)width,
                     (unsigned)height,
                     (unsigned long long)heap_desc.ByteSize, (unsigned)hr);
      free(resource);
      free(heap);
      return hr;
   }

   hr = d3d12_resource_create(hDevice, hHeap, &desc, true, hResource);
   if (FAILED(hr)) {
      d3d12_log_once("d3d12_video_res_create_internal", "resource create",
                     "d3d12: video-res create_internal failed: dev=%p format=%u "
                     "size=%ux%u, d3d12_resource_create returned HRESULT 0x%08x",
                     (void *)dev, (unsigned)format, (unsigned)width,
                     (unsigned)height, (unsigned)hr);
      d3d12_heap_destroy(hDevice, hHeap);
      free(resource);
      free(heap);
      return hr;
   }

   *out = resource;
   return S_OK;
}

HRESULT
d3d12_video_res_create_internal_buffer(struct d3d12_device *dev, UINT64 bytes,
                                       struct d3d12_resource **out)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 alloc_info;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HRESOURCE hResource;
   struct d3d12_heap *heap = NULL;
   struct d3d12_resource *resource = NULL;
   void *map_ptr = NULL;
   UINT64 map_bytes;
   HRESULT hr;

   if (out != NULL)
      *out = NULL;
   if (dev == NULL || out == NULL || bytes == 0) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer", "invalid arg",
                     "d3d12: video-res create_internal_buffer rejected: dev=%p "
                     "out=%p bytes=%llu, return E_INVALIDARG (0x80070057)",
                     (void *)dev, (void *)out, (unsigned long long)bytes);
      return E_INVALIDARG;
   }

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = bytes;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   d3d12_resource_check_allocation_info(
      hDevice, &desc, (D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS)0, 0u, 1u,
      &alloc_info);
   if (alloc_info.ResourceDataSize == UINT64_MAX ||
       alloc_info.ResourceDataSize == 0) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer", "alloc info",
                     "d3d12: video-res create_internal_buffer rejected: dev=%p "
                     "bytes=%llu invalid size, return E_INVALIDARG (0x80070057)",
                     (void *)dev, (unsigned long long)bytes);
      return E_INVALIDARG;
   }

   heap = calloc(1, d3d12_heap_private_size());
   resource = calloc(1, d3d12_resource_private_size());
   if (heap == NULL || resource == NULL) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer", "oom",
                     "d3d12: video-res create_internal_buffer failed: out of "
                     "host memory for bytes=%llu, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned long long)bytes);
      free(resource);
      free(heap);
      return E_OUTOFMEMORY;
   }

   /* 内部缓冲区须既能进提交缓冲创建（堆含 VkBuffer 并带有 BUFFERS），又要在交付
    * 硬件前完成整块写零：用 d3d12_heap_create_runtime 建 L0 WRITE_COMBINE 缓冲堆，
    * hRTHeap 置空由 kmod 管理驻留。 */
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = alloc_info.ResourceDataSize;
   heap_desc.Alignment = 0;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = heap;
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource;

   hr = d3d12_heap_create_runtime(hDevice, hHeap, hRTHeap, &heap_desc, NULL);
   if (FAILED(hr)) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer", "heap create",
                     "d3d12: video-res create_internal_buffer failed: dev=%p "
                     "bytes=%llu heap bytes=%llu, d3d12_heap_create_runtime "
                     "returned HRESULT 0x%08x",
                     (void *)dev, (unsigned long long)bytes,
                     (unsigned long long)heap_desc.ByteSize, (unsigned)hr);
      free(resource);
      free(heap);
      return hr;
   }

   hr = d3d12_heap_map(hDevice, hHeap, &map_ptr);
   if (FAILED(hr)) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer", "heap map",
                     "d3d12: video-res create_internal_buffer failed: heap=%p "
                     "bytes=%llu, d3d12_heap_map returned HRESULT 0x%08x",
                     (void *)heap, (unsigned long long)bytes, (unsigned)hr);
      d3d12_heap_destroy(hDevice, hHeap);
      free(resource);
      free(heap);
      return hr;
   }

   map_bytes = d3d12_heap_byte_size(heap);
   if (map_ptr == NULL || map_bytes > (UINT64)SIZE_MAX) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer", "map size",
                     "d3d12: video-res create_internal_buffer failed: heap=%p "
                     "ptr=%p mapped bytes=%llu unusable, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (void *)heap, map_ptr, (unsigned long long)map_bytes);
      d3d12_heap_unmap(hDevice, hHeap);
      d3d12_heap_destroy(hDevice, hHeap);
      free(resource);
      free(heap);
      return E_OUTOFMEMORY;
   }

   memset(map_ptr, 0, (size_t)map_bytes);
   d3d12_heap_unmap(hDevice, hHeap);

   hr = d3d12_resource_create(hDevice, hHeap, &desc, true, hResource);
   if (FAILED(hr)) {
      d3d12_log_once("d3d12_video_res_create_internal_buffer",
                     "resource create",
                     "d3d12: video-res create_internal_buffer failed: dev=%p "
                     "bytes=%llu, d3d12_resource_create returned HRESULT 0x%08x",
                     (void *)dev, (unsigned long long)bytes, (unsigned)hr);
      d3d12_heap_destroy(hDevice, hHeap);
      free(resource);
      free(heap);
      return hr;
   }

   *out = resource;
   return S_OK;
}

void
d3d12_video_res_destroy_internal(struct d3d12_device *dev,
                                 struct d3d12_resource *resource)
{
   struct d3d12_heap *heap;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HRESOURCE hResource;

   if (dev == NULL || resource == NULL)
      return;

   heap = d3d12_resource_heap(resource);
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource;

   d3d12_resource_destroy(hDevice, hResource);
   if (heap != NULL) {
      D3D12DDI_HHEAP hHeap;

      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = heap;
      d3d12_heap_destroy(hDevice, hHeap);
   }

   free(resource);
   free(heap);
}
