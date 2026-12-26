/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-BCOPY
 */

/*
 * 缓冲拷贝三个命令列表表项的实现（模块文档
 * rk3588gpu-win/docs/d3d12/commands/buffer-copy/）。
 *
 * pfnCopyBufferRegion（13）与 pfnAtomicCopyBufferRegion（51）经设备后端表的
 * cmd_copy_buffer 往当前命令缓冲录一次缓冲拷贝；pfnResourceCopy（下标 11）按
 * 资源类型分派：两个缓冲经 cmd_copy_buffer 整段拷贝，两个纹理经 cmd_copy_image
 * 逐个 mip 与平面整拷（与 vkd3d-proton 的 d3d12_command_list_CopyResource 相同
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:11204-11376]）。三个入口的
 * 公共次序：经 d3d12_cmd_list_recording_target 按转换表核对录制态并取设备与当
 * 前命令缓冲 → 两端资源各按 d3d12_resource.h 的只读查询核对（句柄非空、对象
 * 建出、资源类型）→ 越界与溢出按 64 位判定 → 经后端表录制。参数不合法（含资
 * 源类型不配）写一行原因、忽略这一次调用，不进入出错态；后端缺失与后端失败
 * 按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 *
 * 采样器反馈图另走一支（resource_copy_feedback）：两端都是反馈图且描述相同才
 * 录，按私有 R32G32_UINT 图像整张拷贝、范围取填充宽高；一侧是反馈图或两端描述
 * 不同时写原因跳过（规范只允许用 CopyResource 拷贝反馈图）。
 *
 * 谓词区间：拷贝在 D3D12 的名单里（原子拷贝不收）。区间在参数核对之后、录拷贝
 * 之前开，录完关；资源整段拷贝与缓冲拷贝 cover_meta 为真。没有谓词时区间函数不
 * 调后端，录进后端的调用与没有谓词时逐条相同。
 *
 * 越界判定用"偏移不超过大小、长度不超过剩余空间"的两个比较：三个量都是
 * 64 位，偏移加长度的和即使回绕也判得出来。越界的界取
 * 缓冲的分配大小（Width 按 64 KiB 取整，缓冲在堆里占这么多），不是描述里的 Width。
 *
 * 立即写入 pfnWriteBufferImmediate（下标 56）也经后端表录制，一次写 4 字节：
 * 目的只有 GPU 地址，经设备查找表（d3d12_va_map.h）找所在缓冲与偏移；目的落在
 * 保留缓冲里时另记写记录（d3d12_cmd_list_track_reserved_write），层级 2 交出之后
 * 清它的零页。模式
 * MARKER_OUT 先录一条全局屏障再写（这一项之前的命令全部完成；常量与关闭列表
 * 的那条相同）；DEFAULT 与 MARKER_IN 按次序写；pModes 为空按 DEFAULT。
 */

#include "d3d12_cmd_copy.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_cmd_tcopy.h"
#include "d3d12_device.h"
#include "d3d12_feedback_rules.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_tcopy_rules.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"
#include "d3d12_va_map.h"

#include <stdlib.h>

/* 两端共用的第一步核对（CopyBufferRegion 的 Dst 与 Src、ResourceCopy 的两端）：
 * 句柄为空或对象没有建出时写一行原因、返回 NULL；否则回资源对象，*out_desc 交出
 * 描述副本。side 是日志行里的字段名（"Dst" 或 "Src"）。 */
static const struct d3d12_resource *
copy_resource_get(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                  const char *side, D3D12DDI_HRESOURCE hResource,
                  const D3D12DDIARG_CREATERESOURCE_0109 **out_desc)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)hResource.pDrvPrivate;

   if (resource == NULL) {
      D3D12_LOG_ONCE("copy resource handle is NULL",
                     "%s: command list %p: %s resource handle is NULL, the "
                     "copy is skipped",
                     entry, hCommandList.pDrvPrivate, side);
      return NULL;
   }
   if (!d3d12_resource_is_created(resource) ||
       d3d12_resource_desc(resource) == NULL) {
      D3D12_LOG_ONCE("copy resource not created",
                     "%s: command list %p: %s resource %p is not a created "
                     "buffer or texture, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return NULL;
   }
   *out_desc = d3d12_resource_desc(resource);
   return resource;
}

/* 缓冲一端的核对：资源类型必须是 BUFFER，且有所在堆的后端缓冲。通过时经
 * *out_buffer 交出后端缓冲句柄（cmd_copy_buffer 按不透明指针传），*out_base
 * 交出缓冲在其中的起始偏移，交给后端的偏移都要加上它。纹理没有后端缓冲，不
 * 能交给 cmd_copy_buffer（PanVK 一侧遇空缓冲回失败，整张列表进入出错态）。 */
static bool
copy_buffer_resolve(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                    const char *side, const struct d3d12_resource *resource,
                    const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                    void **out_buffer, UINT64 *out_base)
{
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("copy resource not a buffer",
                     "%s: command list %p: %s resource %p type=%u is not a "
                     "buffer, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource, (unsigned)desc->ResourceType);
      return false;
   }
   *out_buffer = d3d12_resource_backend_buffer(resource, out_base);
   if (*out_buffer == NULL) {
      D3D12_LOG_ONCE("copy resource no backend buffer",
                     "%s: command list %p: %s buffer %p has no backend "
                     "buffer, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   return true;
}

/* 越界与溢出的判定：偏移不超过大小、长度不超过剩余空间。三个量都是 64 位，
 * 两个比较都不可能溢出；偏移加长度回绕（例如偏移 UINT64_MAX-1、长度 2）时
 * 第一个或第二个比较照样拒绝。 */
static bool
copy_range_valid(UINT64 offset, UINT64 num_bytes, UINT64 size)
{
   return offset <= size && num_bytes <= size - offset;
}

/* pfnCopyBufferRegion 与 pfnAtomicCopyBufferRegion 的公共实现（
 * 两者经 cmd_copy_buffer，原子拷贝不另做）。entry 只进日志行。predicated 由入口
 * 给：D3D12 的名单只收 CopyBufferRegion，原子拷贝不收。 */
static void
copy_buffer_region_common(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                          const D3D12DDIARG_BUFFER_PLACEMENT *dst,
                          const D3D12DDIARG_BUFFER_PLACEMENT *src,
                          UINT64 num_bytes, bool predicated)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   const struct d3d12_resource *dst_resource;
   const struct d3d12_resource *src_resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *dst_desc = NULL;
   const D3D12DDIARG_CREATERESOURCE_0109 *src_desc = NULL;
   void *dst_buffer;
   void *src_buffer;
   UINT64 dst_base = 0;
   UINT64 src_base = 0;
   UINT64 dst_offset = dst->BaseAddress.UMD.Offset;
   UINT64 src_offset = src->BaseAddress.UMD.Offset;
   UINT64 dst_size;
   UINT64 src_size;
   bool begun;
   HRESULT hr;

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;
   dst_resource = copy_resource_get(entry, hCommandList, "Dst",
                                    dst->BaseAddress.UMD.hResource, &dst_desc);
   if (dst_resource == NULL)
      return;
   src_resource = copy_resource_get(entry, hCommandList, "Src",
                                    src->BaseAddress.UMD.hResource, &src_desc);
   if (src_resource == NULL)
      return;
   if (!copy_buffer_resolve(entry, hCommandList, "Dst", dst_resource, dst_desc,
                            &dst_buffer, &dst_base) ||
       !copy_buffer_resolve(entry, hCommandList, "Src", src_resource, src_desc,
                            &src_buffer, &src_base))
      return;

   if (num_bytes == 0) {
      d3d12_log_verbose("%s: command list %p: length 0, nothing recorded",
                        entry, hCommandList.pDrvPrivate);
      return;
   }

   /* 界取分配大小（缓冲在堆里占的字节数）；两端各判各的。 */
   dst_size = d3d12_resource_size(dst_resource);
   if (!copy_range_valid(dst_offset, num_bytes, dst_size)) {
      D3D12_LOG_ONCE("copy dst range rejected",
                     "%s: command list %p: Dst offset=%llu plus length=%llu "
                     "exceeds the resource size=%llu, the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)dst_offset,
                     (unsigned long long)num_bytes,
                     (unsigned long long)dst_size);
      return;
   }
   src_size = d3d12_resource_size(src_resource);
   if (!copy_range_valid(src_offset, num_bytes, src_size)) {
      D3D12_LOG_ONCE("copy src range rejected",
                     "%s: command list %p: Src offset=%llu plus length=%llu "
                     "exceeds the resource size=%llu, the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)src_offset,
                     (unsigned long long)num_bytes,
                     (unsigned long long)src_size);
      return;
   }
   /* 目的不要求可写标志：保留缓冲作目的时记下，交出之后清它的零页。 */
   if (!d3d12_cmd_list_track_reserved_write(hCommandList, entry, dst_resource))
      return;

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_buffer == NULL) {
      D3D12_LOG_ONCE("no command copy backend",
                     "%s: command list %p: this build has no command copy "
                     "backend, the copy is not recorded",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   /* 越界按资源各自的大小判过；交给后端的是堆的 VkBuffer 里的偏移。 */
   dst_offset += dst_base;
   src_offset += src_base;
   /* 谓词区间：参数核对完成之后开、录完拷贝之后关。cover_meta 真：拷贝经 meta
    * 的图形或计算路径时同样跳过。没有谓词时两个区间函数都不调后端。 */
   begun = predicated &&
           d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
   hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, dst_buffer, dst_offset,
                                      src_buffer, src_offset, num_bytes);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend copy failed",
                     "%s: command list %p: backend cmd_copy_buffer returned "
                     "HRESULT 0x%08lx (dst %p offset=%llu, src %p offset=%llu, "
                     "size=%llu), the copy is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     dst_buffer, (unsigned long long)dst_offset, src_buffer,
                     (unsigned long long)src_offset,
                     (unsigned long long)num_bytes);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("%s: command list %p: copied size=%llu: dst %p "
                     "offset=%llu, src %p offset=%llu",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)num_bytes, dst_buffer,
                     (unsigned long long)dst_offset, src_buffer,
                     (unsigned long long)src_offset);
}

void APIENTRY
d3d12_cmd_list_copy_buffer_region(D3D12DDI_HCOMMANDLIST hCommandList,
                                  D3D12DDIARG_BUFFER_PLACEMENT dst,
                                  D3D12DDIARG_BUFFER_PLACEMENT src,
                                  UINT64 num_bytes)
{
   copy_buffer_region_common(hCommandList, "pfnCopyBufferRegion", &dst, &src,
                             num_bytes, true);
}

void APIENTRY
d3d12_cmd_list_atomic_copy_buffer_region(D3D12DDI_HCOMMANDLIST hCommandList,
                                         D3D12DDIARG_BUFFER_PLACEMENT dst,
                                         D3D12DDIARG_BUFFER_PLACEMENT src,
                                         UINT64 num_bytes)
{
   copy_buffer_region_common(hCommandList, "pfnAtomicCopyBufferRegion", &dst,
                             &src, num_bytes, false);
}

/* 两个缓冲的整资源拷贝：按两者描述里较小的 Width 整段拷贝，两端偏移都是
 * 缓冲在堆的 VkBuffer 里的起点。Width 建立时校验过至少为 1，这里不用再判 0。
 * D3D12 要求两者 Width 相等，vkd3d-proton 按目的的 Width 拷 [参考:
 * ext-src/vkd3d-proton/libs/vkd3d/command.c:11254-11280]；取较小者在两者相等时
 * 结果相同，不等时不越界。 */
static void
resource_copy_buffers(D3D12DDI_HCOMMANDLIST hCommandList,
                      struct d3d12_device *dev, void *cmdbuf,
                      const struct d3d12_resource *dst_resource,
                      const D3D12DDIARG_CREATERESOURCE_0109 *dst_desc,
                      const struct d3d12_resource *src_resource,
                      const D3D12DDIARG_CREATERESOURCE_0109 *src_desc)
{
   const char *entry = "pfnResourceCopy";
   void *dst_buffer;
   void *src_buffer;
   UINT64 dst_base = 0;
   UINT64 src_base = 0;
   UINT64 num_bytes;
   HRESULT hr;

   if (!copy_buffer_resolve(entry, hCommandList, "Dst", dst_resource, dst_desc,
                            &dst_buffer, &dst_base) ||
       !copy_buffer_resolve(entry, hCommandList, "Src", src_resource, src_desc,
                            &src_buffer, &src_base))
      return;
   num_bytes = dst_desc->Width < src_desc->Width ? dst_desc->Width
                                                 : src_desc->Width;

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_buffer == NULL) {
      D3D12_LOG_ONCE("no command copy backend",
                     "pfnResourceCopy: command list %p: this build has no "
                     "command copy backend, the copy is not recorded",
                     hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, dst_buffer, dst_base,
                                      src_buffer, src_base, num_bytes);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend copy failed",
                     "pfnResourceCopy: command list %p: backend "
                     "cmd_copy_buffer returned HRESULT 0x%08lx (dst %p, "
                     "src %p, size=%llu), the copy is not recorded",
                     hCommandList.pDrvPrivate, (unsigned long)hr, dst_buffer,
                     src_buffer, (unsigned long long)num_bytes);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("pfnResourceCopy: command list %p: copied size=%llu: "
                     "dst %p, src %p",
                     hCommandList.pDrvPrivate, (unsigned long long)num_bytes,
                     dst_buffer, src_buffer);
}

/* 采样器反馈图的整张拷贝（pfnResourceCopy）：只收两端都是反馈图且描述相同的
 * 组合。一张私有 R32G32_UINT 图像、0 级 mip、全部层，范围取填充宽高——填充宽高
 * 按编码的区域对数与区域大小算出，与建图时同一份（d3d12_texture.h 的
 * d3d12_texture_feedback_info）。规范只允许用 CopyResource 拷贝反馈图
 * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:497-500]；vkd3d-proton 同样
 * 把拷贝范围换成填充尺寸
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:11320-11322]。一侧是反馈图、
 * 另一侧不是，或两端描述不同（含 mip 区域不同，填充宽高与编码都不同）时写原因
 * 跳过，不进入出错态。 */
static void
resource_copy_feedback(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_device *dev, void *cmdbuf,
                       const struct d3d12_resource *dst_resource,
                       const D3D12DDIARG_CREATERESOURCE_0109 *dst_desc,
                       const struct d3d12_resource *src_resource,
                       const D3D12DDIARG_CREATERESOURCE_0109 *src_desc)
{
   struct d3d12_texture_feedback info;
   struct d3d12_draw_image_copy region;
   unsigned layers;
   HRESULT hr;

   if (!d3d12_texture_is_feedback(dst_resource) ||
       !d3d12_texture_is_feedback(src_resource)) {
      D3D12_LOG_ONCE("resource copy feedback one side",
                     "%s: command list %p: Dst resource %p (format %u) and Src "
                     "resource %p (format %u): only one of the two is a "
                     "sampler feedback map, a feedback map can only be copied "
                     "to another feedback map, the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (const void *)dst_resource, (unsigned)dst_desc->Format,
                     (const void *)src_resource, (unsigned)src_desc->Format);
      return;
   }
   /* 描述相等取规则头的纯函数 d3d12_feedback_desc_equal；两版建资源结构在
    * mip 区域之前的字段逐个相同，这里按较早的 _0075 版读。 */
   if (!d3d12_feedback_desc_equal(
          (const D3D12DDIARG_CREATERESOURCE_0075 *)dst_desc,
          (const D3D12DDIARG_CREATERESOURCE_0075 *)src_desc)) {
      D3D12_LOG_ONCE("resource copy feedback description",
                     "%s: command list %p: Dst feedback map %p (format %u, "
                     "%llux%u, mips %u, layers %u, region %ux%ux%u) and Src "
                     "feedback map %p (format %u, %llux%u, mips %u, layers %u, "
                     "mip region %ux%ux%u) have different descriptions, the "
                     "copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (const void *)dst_resource, (unsigned)dst_desc->Format,
                     (unsigned long long)dst_desc->Width,
                     (unsigned)dst_desc->Height, (unsigned)dst_desc->MipLevels,
                     (unsigned)dst_desc->DepthOrArraySize,
                     (unsigned)dst_desc->SamplerFeedbackMipRegion.Width,
                     (unsigned)dst_desc->SamplerFeedbackMipRegion.Height,
                     (unsigned)dst_desc->SamplerFeedbackMipRegion.Depth,
                     (const void *)src_resource, (unsigned)src_desc->Format,
                     (unsigned long long)src_desc->Width,
                     (unsigned)src_desc->Height, (unsigned)src_desc->MipLevels,
                     (unsigned)src_desc->DepthOrArraySize,
                     (unsigned)src_desc->SamplerFeedbackMipRegion.Width,
                     (unsigned)src_desc->SamplerFeedbackMipRegion.Height,
                     (unsigned)src_desc->SamplerFeedbackMipRegion.Depth);
      return;
   }
   if (!d3d12_texture_feedback_info(src_resource, &info)) {
      D3D12_LOG_ONCE("resource copy feedback info",
                     "%s: command list %p: Src feedback map %p has no padded "
                     "extent, the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (const void *)src_resource);
      return;
   }

   /* 私有图像只有 0 级 mip，层数同配对纹理的数组大小。 */
   layers = d3d12_texture_rules_layer_count(src_desc);
   memset(&region, 0, sizeof(region));
   region.src_aspects = D3D12_IMAGE_ASPECT_COLOR;
   region.src_mip_level = 0;
   region.src_base_array_layer = 0;
   region.src_layer_count = layers;
   region.dst_aspects = D3D12_IMAGE_ASPECT_COLOR;
   region.dst_mip_level = 0;
   region.dst_base_array_layer = 0;
   region.dst_layer_count = layers;
   region.extent[0] = (uint32_t)info.padded_width;
   region.extent[1] = (uint32_t)info.padded_height;
   region.extent[2] = 1;

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_image == NULL) {
      D3D12_LOG_ONCE("no command copy image backend",
                     "%s: command list %p: no command copy image backend, "
                     "the feedback copy is not recorded",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_copy_image(dev, cmdbuf, src_resource->texture.image,
                                    dst_resource->texture.image, 1, &region);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend feedback copy image failed",
                     "%s: command list %p: backend cmd_copy_image returned "
                     "HRESULT 0x%08lx (src feedback image %p, dst feedback "
                     "image %p, extent %ux%ux1, layers %u), the copy is not "
                     "recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     src_resource->texture.image, dst_resource->texture.image,
                     region.extent[0], region.extent[1], layers);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("%s: command list %p: copied feedback map %p to %p: "
                     "extent %ux%ux1, layers 0+%u",
                     entry, hCommandList.pDrvPrivate,
                     src_resource->texture.image, dst_resource->texture.image,
                     region.extent[0], region.extent[1], layers);
}

/* 两个纹理的整资源拷贝，按 vkd3d-proton 的 d3d12_command_list_CopyResource：
 * 每个平面、每个 mip 一个区域，区域覆盖全部数组层，偏移 0，大小取两端第 mip
 * 级在该平面里的尺寸的较小者
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:11281-11375]。
 * 后端表的区域只收一个 aspect 位：深度模板的两个平面与两个平面的视频格式
 * （NV12、P010）的两个平面各一个区域，视频的色度平面区域尺寸按 4:2:0 半宽半高。
 *
 * 资源类型、mip 级数、层数、平面数或采样数不同时写原因跳过，不进入出错态。
 * 每对平面能否拷贝与 CopyTextureRegion 用同一个判定 d3d12_tcopy_formats_copyable：
 * aspect 相同而块字节数不同（vkd3d-proton 在这一条件下同样跳过），或深度模板
 * 平面与颜色之间没有启用 maintenance8、格式对不在 Vulkan 名单里时，同样写原因
 * 跳过。 */
static void
resource_copy_textures(D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_device *dev, void *cmdbuf,
                       const struct d3d12_resource *dst_resource,
                       const D3D12DDIARG_CREATERESOURCE_0109 *dst_desc,
                       const struct d3d12_resource *src_resource,
                       const D3D12DDIARG_CREATERESOURCE_0109 *src_desc)
{
   unsigned dst_mips = d3d12_texture_rules_mip_levels(dst_desc);
   unsigned src_mips = d3d12_texture_rules_mip_levels(src_desc);
   unsigned dst_layers = d3d12_texture_rules_layer_count(dst_desc);
   unsigned src_layers = d3d12_texture_rules_layer_count(src_desc);
   unsigned dst_planes = d3d12_format_plane_count(dst_desc->Format);
   unsigned src_planes = d3d12_format_plane_count(src_desc->Format);
   struct d3d12_draw_image_copy *regions;
   uint32_t region_count;
   void *dst_image = dst_resource->texture.image;
   void *src_image = src_resource->texture.image;
   unsigned plane, mip;
   uint32_t i = 0;
   bool maintenance8;
   HRESULT hr;

   if (dst_desc->ResourceType != src_desc->ResourceType ||
       dst_mips != src_mips || dst_layers != src_layers ||
       dst_planes != src_planes || dst_planes == 0 ||
       dst_desc->SampleDesc.Count != src_desc->SampleDesc.Count) {
      D3D12_LOG_ONCE("resource copy texture shape",
                     "pfnResourceCopy: command list %p: Dst texture %p "
                     "(type=%u mips=%u layers=%u planes=%u samples=%u) and "
                     "Src texture %p (type=%u mips=%u layers=%u planes=%u "
                     "samples=%u) differ in shape, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)dst_resource,
                     (unsigned)dst_desc->ResourceType, dst_mips, dst_layers,
                     dst_planes, (unsigned)dst_desc->SampleDesc.Count,
                     (const void *)src_resource,
                     (unsigned)src_desc->ResourceType, src_mips, src_layers,
                     src_planes, (unsigned)src_desc->SampleDesc.Count);
      return;
   }
   maintenance8 = d3d12_cmd_tcopy_maintenance8(dev);
   for (plane = 0; plane < dst_planes; plane++) {
      const uint32_t dst_aspects =
         d3d12_tcopy_plane_aspect(dst_desc, dst_planes, plane);
      const uint32_t src_aspects =
         d3d12_tcopy_plane_aspect(src_desc, src_planes, plane);
      const enum d3d12_tcopy_error err = d3d12_tcopy_formats_copyable(
         src_desc, src_aspects, dst_desc, dst_aspects, maintenance8);
      struct d3d12_texture_rules_block dst_block, src_block;

      if (err == D3D12_TCOPY_ERR_FORMAT_MISMATCH) {
         d3d12_tcopy_texture_block(dst_desc, dst_aspects, &dst_block);
         d3d12_tcopy_texture_block(src_desc, src_aspects, &src_block);
         D3D12_LOG_ONCE("resource copy texture format",
                        "pfnResourceCopy: command list %p: Dst texture %p "
                        "format=%u (%u bytes per block) and Src texture %p "
                        "format=%u (%u bytes per block) have different block "
                        "sizes, the copy is skipped",
                        hCommandList.pDrvPrivate, (const void *)dst_resource,
                        (unsigned)dst_desc->Format, dst_block.bytes,
                        (const void *)src_resource, (unsigned)src_desc->Format,
                        src_block.bytes);
         return;
      }
      if (err != D3D12_TCOPY_OK) {
         D3D12_LOG_ONCE("resource copy texture aspect",
                        "pfnResourceCopy: command list %p: plane %u: Dst "
                        "texture %p format=%u aspects=0x%x and Src texture %p "
                        "format=%u aspects=0x%x, maintenance8=%d: depth or "
                        "stencil to color needs maintenance8 and a format "
                        "pair from the Vulkan formats-compatible-zs-color "
                        "list, the copy is skipped",
                        hCommandList.pDrvPrivate, plane,
                        (const void *)dst_resource, (unsigned)dst_desc->Format,
                        (unsigned)dst_aspects, (const void *)src_resource,
                        (unsigned)src_desc->Format, (unsigned)src_aspects,
                        maintenance8 ? 1 : 0);
         return;
      }
   }
   if (dst_image == NULL || src_image == NULL) {
      D3D12_LOG_ONCE("resource copy texture image",
                     "pfnResourceCopy: command list %p: Dst texture %p image=%p "
                     "or Src texture %p image=%p has no backend image, the copy "
                     "is skipped",
                     hCommandList.pDrvPrivate, (const void *)dst_resource,
                     dst_image, (const void *)src_resource, src_image);
      return;
   }

   region_count = dst_planes * dst_mips;
   regions = calloc(region_count, sizeof(*regions));
   if (regions == NULL) {
      D3D12_LOG_ONCE("resource copy region alloc",
                     "pfnResourceCopy: command list %p: cannot allocate %u copy "
                     "region(s), the copy is skipped",
                     hCommandList.pDrvPrivate, (unsigned)region_count);
      return;
   }
   for (plane = 0; plane < dst_planes; plane++) {
      for (mip = 0; mip < dst_mips; mip++) {
         struct d3d12_draw_image_copy *region = &regions[i++];
         uint32_t dst_extent[3], src_extent[3];
         unsigned k;

         d3d12_tcopy_plane_mip_extent(dst_desc, plane, mip, dst_extent);
         d3d12_tcopy_plane_mip_extent(src_desc, plane, mip, src_extent);
         region->src_aspects =
            d3d12_tcopy_plane_aspect(src_desc, src_planes, plane);
         region->src_mip_level = mip;
         region->src_base_array_layer = 0;
         region->src_layer_count = src_layers;
         region->dst_aspects =
            d3d12_tcopy_plane_aspect(dst_desc, dst_planes, plane);
         region->dst_mip_level = mip;
         region->dst_base_array_layer = 0;
         region->dst_layer_count = dst_layers;
         for (k = 0; k < 3; k++)
            region->extent[k] = dst_extent[k] < src_extent[k] ? dst_extent[k]
                                                              : src_extent[k];
      }
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_image == NULL) {
      D3D12_LOG_ONCE("no command copy image backend",
                     "pfnResourceCopy: command list %p: this build has no "
                     "command copy image backend, the copy is not recorded",
                     hCommandList.pDrvPrivate);
      free(regions);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_copy_image(dev, cmdbuf, src_image, dst_image,
                                     region_count, regions);
   free(regions);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend copy image failed",
                     "pfnResourceCopy: command list %p: backend cmd_copy_image "
                     "returned HRESULT 0x%08lx (src image %p, dst image %p, "
                     "regions=%u), the copy is not recorded",
                     hCommandList.pDrvPrivate, (unsigned long)hr, src_image,
                     dst_image, (unsigned)region_count);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose("pfnResourceCopy: command list %p: copied %u texture "
                     "region(s): src image %p, dst image %p, mips=%u "
                     "layers=%u planes=%u",
                     hCommandList.pDrvPrivate, (unsigned)region_count,
                     src_image, dst_image, dst_mips, dst_layers, dst_planes);
}

void APIENTRY
d3d12_cmd_list_resource_copy(D3D12DDI_HCOMMANDLIST hCommandList,
                             D3D12DDI_HRESOURCE hDstResource,
                             D3D12DDI_HRESOURCE hSrcResource)
{
   const char *entry = "pfnResourceCopy";
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   const struct d3d12_resource *dst_resource;
   const struct d3d12_resource *src_resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *dst_desc = NULL;
   const D3D12DDIARG_CREATERESOURCE_0109 *src_desc = NULL;
   bool dst_is_buffer, src_is_buffer;
   bool begun;

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;
   dst_resource =
      copy_resource_get(entry, hCommandList, "Dst", hDstResource, &dst_desc);
   if (dst_resource == NULL)
      return;
   src_resource =
      copy_resource_get(entry, hCommandList, "Src", hSrcResource, &src_desc);
   if (src_resource == NULL)
      return;

   /* 按资源类型分派：两端同为缓冲或同为纹理，类型不配时写原因跳过。 */
   dst_is_buffer = dst_desc->ResourceType == D3D12DDI_RT_BUFFER;
   src_is_buffer = src_desc->ResourceType == D3D12DDI_RT_BUFFER;
   if (dst_is_buffer != src_is_buffer) {
      D3D12_LOG_ONCE("resource copy type mismatch",
                     "pfnResourceCopy: command list %p: Dst resource %p "
                     "type=%u and Src resource %p type=%u are not both buffers "
                     "or both textures, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)dst_resource,
                     (unsigned)dst_desc->ResourceType,
                     (const void *)src_resource,
                     (unsigned)src_desc->ResourceType);
      return;
   }
   /* 目的不要求可写标志：保留资源作目的时记下，交出之后清它的零页。 */
   if (!d3d12_cmd_list_track_reserved_write(hCommandList, entry, dst_resource))
      return;
   /* 谓词区间：资源类型核对之后开、录完拷贝之后关；两个分支（缓冲、纹理）都经
    * meta 或后端录制，cover_meta 真。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
   if (dst_is_buffer)
      resource_copy_buffers(hCommandList, dev, cmdbuf, dst_resource, dst_desc,
                            src_resource, src_desc);
   else if (d3d12_texture_is_feedback(dst_resource) ||
            d3d12_texture_is_feedback(src_resource))
      resource_copy_feedback(entry, hCommandList, dev, cmdbuf, dst_resource,
                             dst_desc, src_resource, src_desc);
   else
      resource_copy_textures(hCommandList, dev, cmdbuf, dst_resource, dst_desc,
                             src_resource, src_desc);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}

/* ---- 立即写入（命令列表表下标 56） ------------------------------------------ */

/* 三个模式（D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032）：DEFAULT=0、MARKER_IN=1、
 * MARKER_OUT=2；取值在此之外的参数跳过。 */
#define D3D12_CMD_WBI_MODE_LAST D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT

void APIENTRY
d3d12_cmd_list_write_buffer_immediate(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   UINT i;

   list = d3d12_cmd_list_dispatch_target(
      hCommandList, "pfnWriteBufferImmediate", &dev, &cmdbuf);
   if (list == NULL)
      return;

   if (Count == 0) {
      d3d12_log_verbose("pfnWriteBufferImmediate: command list %p: count 0, "
                        "nothing recorded",
                        hCommandList.pDrvPrivate);
      return;
   }
   if (pParams == NULL) {
      D3D12_LOG_ONCE("write buffer immediate null params",
                     "pfnWriteBufferImmediate: command list %p: invalid "
                     "argument: pParams is NULL but Count=%u, the call is "
                     "skipped",
                     hCommandList.pDrvPrivate, (unsigned)Count);
      return;
   }

   /* Bundle：每条写入录成一个命令包（模式按 DEFAULT 补齐），地址、模式与缓冲
    * 的核对留给重放（同一个入口逐条核对），与直接列表上的效果相同。 */
   if (d3d12_cmd_bundle_record_write_buffer_immediate(
          list, "pfnWriteBufferImmediate", Count, pParams, pModes))
      return;

   for (i = 0; i < Count; i++) {
      const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *param = &pParams[i];
      /* 模式按 UINT32 读出：枚举类型与 int 兼容，0x80000000 以上的取值按
       * 枚举读回为负，有符号比较会把"模式在此之外"判成假。 */
      const UINT32 mode =
         pModes != NULL ? (UINT32)pModes[i]
                        : (UINT32)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
      uint64_t address = param->Dst;
      const struct d3d12_resource *reserved;
      void *buffer;
      uint64_t offset;
      uint64_t size;
      HRESULT hr;

      /* 模式在此之外的参数跳过（单测按"未定/未指定"逐个输入）。 */
      if (mode > (UINT32)D3D12_CMD_WBI_MODE_LAST) {
         D3D12_LOG_ONCE("write buffer immediate mode",
                        "pfnWriteBufferImmediate: command list %p: "
                        "pParams[%u] mode=%u is not one of "
                        "D3D12DDI_WRITEBUFFERIMMEDIATE_MODE (0..2), the "
                        "parameter is skipped",
                        hCommandList.pDrvPrivate, (unsigned)i, (unsigned)mode);
         continue;
      }

      /* MARKER_OUT 先录一条全局屏障：这一项之前的命令全部完成，写与读对
       * 后续命令与 CPU 可见（常量与关闭列表的那条相同）。 */
      if (mode == D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT) {
         if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
            D3D12_LOG_ONCE("no command barrier backend",
                           "pfnWriteBufferImmediate: command list %p: this "
                           "build has no command barrier backend, the MARKER_OUT "
                           "barrier for pParams[%u] is not recorded",
                           hCommandList.pDrvPrivate, (unsigned)i);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return;
         }
         hr = dev->backend->cmd->cmd_barrier(
            dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS,
            D3D12_CMD_ACCESS_MEMORY_WRITE,
            D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST,
            D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
               D3D12_CMD_ACCESS_HOST_READ);
         if (FAILED(hr)) {
            D3D12_LOG_ONCE("backend marker barrier failed",
                           "pfnWriteBufferImmediate: command list %p: backend "
                           "cmd_barrier returned HRESULT 0x%08lx (pParams[%u] "
                           "mode=MARKER_OUT), the write is not recorded",
                           hCommandList.pDrvPrivate, (unsigned long)hr,
                           (unsigned)i);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return;
         }
         d3d12_log_verbose("pfnWriteBufferImmediate: command list %p: "
                           "MARKER_OUT barrier recorded before pParams[%u]",
                           hCommandList.pDrvPrivate, (unsigned)i);
      }

      /* 目的地址按 4 字节对齐（一次写 4 字节）。 */
      if ((address & 3) != 0) {
         D3D12_LOG_ONCE("write buffer immediate unaligned",
                        "pfnWriteBufferImmediate: command list %p: pParams[%u] "
                        "Dst=0x%016llx is not 4-byte aligned, the parameter is "
                        "skipped",
                        hCommandList.pDrvPrivate, (unsigned)i,
                        (unsigned long long)address);
         continue;
      }

      /* 经查找表找所在缓冲（堆或保留缓冲）：地址不在任何建出的缓冲里时跳过（模块
       * 文档 memory/gpu-va/ 的"查找表"）。 */
      if (!d3d12_va_map_lookup_reserved(&dev->va_map, address, &buffer, &offset,
                                        &size, &reserved)) {
         D3D12_LOG_ONCE("write buffer immediate no buffer",
                        "pfnWriteBufferImmediate: command list %p: pParams[%u] "
                        "Dst=0x%016llx is not inside any created buffer, the "
                        "parameter is skipped",
                        hCommandList.pDrvPrivate, (unsigned)i,
                        (unsigned long long)address);
         continue;
      }
      /* 地址命中之后 4 字节仍不得越过缓冲末尾：缓冲小于 4 字节或地址落在最后
       * 4 字节之内（但越过了末尾）时同样跳过。 */
      if (size < 4 || offset > size - 4) {
         D3D12_LOG_ONCE("write buffer immediate range",
                        "pfnWriteBufferImmediate: command list %p: pParams[%u] "
                        "Dst=0x%016llx: the 4-byte write crosses the end of the "
                        "buffer (offset=%llu, buffer size=%llu), the parameter "
                        "is skipped",
                        hCommandList.pDrvPrivate, (unsigned)i,
                        (unsigned long long)address,
                        (unsigned long long)offset, (unsigned long long)size);
         continue;
      }
      /* 目的不要求可写标志：落在保留缓冲里时记下，层级 2 交出之后清它的零页（写到
       * NULL 块的值落在零页上，不清会被此后的读取看到）。记录失败时列表已进入出错
       * 态，不再录。 */
      if (reserved != NULL &&
          !d3d12_cmd_list_track_reserved_write(hCommandList,
                                               "pfnWriteBufferImmediate",
                                               reserved))
         return;

      if (dev->backend == NULL || dev->backend->cmd->cmd_update_buffer == NULL) {
         D3D12_LOG_ONCE("no command update backend",
                        "pfnWriteBufferImmediate: command list %p: this build "
                        "has no command update backend, the write of pParams[%u]"
                        " is not recorded",
                        hCommandList.pDrvPrivate, (unsigned)i);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      /* 数据指针直接指向调用方的参数数组：后端在录制时同步复制，调用返回后
       * 数组就归调用方了（假后端的记录不复制数据，单测在返回前核对）。 */
      hr = dev->backend->cmd->cmd_update_buffer(dev, cmdbuf, buffer, offset,
                                           sizeof(param->Value), &param->Value);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend update failed",
                        "pfnWriteBufferImmediate: command list %p: backend "
                        "cmd_update_buffer returned HRESULT 0x%08lx (buffer %p, "
                        "offset=%llu, size=4, value=0x%08x), the write is not "
                        "recorded",
                        hCommandList.pDrvPrivate, (unsigned long)hr, buffer,
                        (unsigned long long)offset,
                        (unsigned)param->Value);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      d3d12_log_verbose("pfnWriteBufferImmediate: command list %p: pParams[%u] "
                        "mode=%u written: buffer %p offset=%llu value=0x%08x",
                        hCommandList.pDrvPrivate, (unsigned)i, (unsigned)mode,
                        buffer, (unsigned long long)offset,
                        (unsigned)param->Value);
   }
}
