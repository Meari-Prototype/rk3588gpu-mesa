/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-DRAW-TCOPY
 */

/*
 * 纹理拷贝的前端入口（模块文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/）。
 *
 * pfnCopyTextureRegion（命令列表表下标 10）的公共次序：经
 * d3d12_cmd_list_recording_target 按转换表核对录制态并取设备与当前命令缓冲
 * （它在回真之前结束开着的渲染通道）→ 按两端的布局分派三种组合（同
 * vkd3d-proton 的 d3d12_command_list_init_copy_texture_region）：
 * - 纹理到缓冲（源 SELECT_SUBRESOURCE、目的为两种足迹之一）：DstX、DstY、
 *   DstZ 是目的足迹内按纹素计的位置，由计划函数换成缓冲偏移；源方框只决定图像
 *   偏移与大小。经后端表的 cmd_copy_image_to_buffer 录一次。
 * - 缓冲到纹理（源为两种足迹之一、目的 SELECT_SUBRESOURCE）：源方框是足迹内的
 *   区域，决定缓冲偏移；DstX、DstY、DstZ 是图像偏移。经 cmd_copy_buffer_to_image
 *   录一次。
 * - 纹理到纹理（两端 SELECT_SUBRESOURCE）：两端块字节数不同且 aspect 相同时
 *   写原因跳过；其余按块换算两端偏移与大小，经 cmd_copy_image 录一个区域。
 * 其余组合（两端都是缓冲足迹、表外布局）写原因跳过。任一端的资源是采样器
 * 反馈图时整次调用写原因跳过：规范只允许用 CopyResource 拷贝反馈图。缓冲一侧
 * 的计划：解足迹、展开子资源、按块对齐方框、换算行距（不能整除时按块行拆段）、
 * 核对缓冲偏移的对齐与缓冲的区间（d3d12_tcopy_rules.h）。
 *
 * 参数不合法写一行原因、忽略这一次调用，不进入出错态；后端缺失与后端失败按
 * 录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。第一次
 * 调用的原始字段写关键行；计划行与拒绝行写出足迹的 Physical* 原值（按纹素）与
 * 换算后的块数，供开发板核对足迹的单位与按行拆段（d3d12_tcopy_rules.h 的文件头
 * 注释）。
 *
 * 谓词区间：纹理拷贝在 D3D12 的名单里。区间在两端布局核对之后、三种组合录命令
 * 之前开，录完关，cover_meta 为真。没有谓词时区间函数不调后端，录进后端的调用
 * 与没有谓词时逐条相同。
 */

#include "d3d12_cmd_tcopy.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_tcopy_rules.h"
#include "d3d12_texture.h"
#include "d3d12_texture_view_rules.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 规则头的 aspect 位与后端表收的位同值：颜色、深度与模板三位在设备头
 * （D3D12_IMAGE_ASPECT_*），两个平面位在纹理视图的规则头
 * （d3d12_texture_view_rules.h），五对取值都在这里核对。 */
static_assert(D3D12_TCOPY_ASPECT_COLOR == D3D12_IMAGE_ASPECT_COLOR,
              "color aspect value");
static_assert(D3D12_TCOPY_ASPECT_DEPTH == D3D12_IMAGE_ASPECT_DEPTH,
              "depth aspect value");
static_assert(D3D12_TCOPY_ASPECT_STENCIL == D3D12_IMAGE_ASPECT_STENCIL,
              "stencil aspect value");
static_assert(D3D12_TCOPY_ASPECT_PLANE_0 == D3D12_IMAGE_ASPECT_PLANE_0,
              "plane 0 aspect value");
static_assert(D3D12_TCOPY_ASPECT_PLANE_1 == D3D12_IMAGE_ASPECT_PLANE_1,
              "plane 1 aspect value");

/* 错误类别的日志键：同一原因只写第一次、之后计数。返回的都是字符串常量。 */
static const char *
tcopy_error_key(enum d3d12_tcopy_error err)
{
   switch (err) {
   case D3D12_TCOPY_ERR_NULL_ARGUMENT:
      return "null argument";
   case D3D12_TCOPY_ERR_LAYOUT:
      return "layout";
   case D3D12_TCOPY_ERR_LAYOUT_DATA:
      return "layout data";
   case D3D12_TCOPY_ERR_FORMAT:
      return "format";
   case D3D12_TCOPY_ERR_DIMENSION:
      return "dimension";
   case D3D12_TCOPY_ERR_PITCH:
      return "pitch";
   case D3D12_TCOPY_ERR_SUBRESOURCE:
      return "subresource";
   case D3D12_TCOPY_ERR_BOX_EMPTY:
      return "box empty";
   case D3D12_TCOPY_ERR_BOX_RANGE:
      return "box range";
   case D3D12_TCOPY_ERR_OVERFLOW:
      return "overflow";
   case D3D12_TCOPY_ERR_ALIGNMENT:
      return "alignment";
   case D3D12_TCOPY_ERR_FORMAT_MISMATCH:
      return "format mismatch";
   case D3D12_TCOPY_ERR_ASPECT_MISMATCH:
      return "aspect mismatch";
   case D3D12_TCOPY_OK:
   default:
      return "unknown";
   }
}

/* 足迹与计划的拒绝：一行写出原因类别与全部原始字段（布局、格式、物理与虚拟
 * 尺寸、行距、片距、起点、目的坐标、纹理描述、子资源与方框）。调用点是 DDI
 * 入口名，同一原因只写第一次。 */
static void
tcopy_reject(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
             enum d3d12_tcopy_error err,
             const struct d3d12_tcopy_footprint *fp, const uint32_t dst[3],
             const D3D12DDIARG_CREATERESOURCE_0109 *texture,
             uint32_t subresource, const D3D12DDI_BOX *box, const char *units)
{
   d3d12_log_once(
      entry, tcopy_error_key(err),
      "%s: command list %p: %s: layout=%u format=%u physical=%ux%ux%u "
      "blocks=%ux%ux%u virtual=%ux%ux%u pitch=%u slice=%u start=%llu "
      "dst=%u,%u,%u; texture=%llux%ux%u mips=%u; subresource=%u; box=%p "
      "(%ld,%ld,%ld)-(%ld,%ld,%ld)%s, the copy is skipped",
      entry, hCommandList.pDrvPrivate, tcopy_error_key(err),
      (unsigned)fp->layout, (unsigned)fp->format, fp->layout_physical[0],
      fp->layout_physical[1], fp->layout_physical[2], fp->physical[0],
      fp->physical[1], fp->physical[2], fp->virtual[0], fp->virtual[1],
      fp->virtual[2], (unsigned)fp->row_pitch, (unsigned)fp->slice_pitch,
      (unsigned long long)fp->start, (unsigned)dst[0], (unsigned)dst[1],
      (unsigned)dst[2],
      texture != NULL ? (unsigned long long)texture->Width : 0ull,
      texture != NULL ? (unsigned)texture->Height : 0u,
      texture != NULL ? (unsigned)texture->DepthOrArraySize : 0u,
      texture != NULL ? (unsigned)texture->MipLevels : 0u,
      (unsigned)subresource, (const void *)box,
      box != NULL ? (long)box->Left : 0L, box != NULL ? (long)box->Top : 0L,
      box != NULL ? (long)box->Front : 0L, box != NULL ? (long)box->Right : 0L,
      box != NULL ? (long)box->Bottom : 0L,
      box != NULL ? (long)box->Back : 0L, units != NULL ? units : "");
}

/* 一侧的布局类别。 */
enum tcopy_side_kind {
   TCOPY_SIDE_TEXTURE,
   TCOPY_SIDE_BUFFER,
   TCOPY_SIDE_OTHER,
};

/* 一侧的资源是采样器反馈图时回真。反馈图只能用 CopyResource 拷贝
 * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:497-500]，本入口的三种
 * 组合（纹理到缓冲、缓冲到纹理、纹理到纹理）都写原因跳过。句柄为空或对象没有
 * 建出时不算反馈图，由各组合原有的核对写原因。 */
static bool
tcopy_side_feedback(const D3D12DDIARG_BUFFER_PLACEMENT *placement)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)
         placement->BaseAddress.UMD.hResource.pDrvPrivate;

   return d3d12_texture_is_feedback(resource);
}

static enum tcopy_side_kind
tcopy_side_kind(D3D12DDIARG_PLACED_RESOURCE placed)
{
   switch ((unsigned)placed.Layout) {
   case (unsigned)D3D12DDI_RL_SELECT_SUBRESOURCE:
      return TCOPY_SIDE_TEXTURE;
   case (unsigned)D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED:
   case (unsigned)D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED:
      return TCOPY_SIDE_BUFFER;
   default:
      return TCOPY_SIDE_OTHER;
   }
}

/* 纹理一侧：资源已建出、是纹理、有后端图像，子资源下标放得进 32 位。side 是
 * 日志里的 "source" 或 "destination"，日志键按它分开。不合格时写原因回假。 */
static bool
tcopy_texture_side(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                   const char *side,
                   const D3D12DDIARG_BUFFER_PLACEMENT *placement,
                   const struct d3d12_resource **out_resource,
                   const D3D12DDIARG_CREATERESOURCE_0109 **out_desc,
                   uint32_t *out_subresource)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)
         placement->BaseAddress.UMD.hResource.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   uint64_t subresource = placement->BaseAddress.UMD.Offset;
   char key[64];

   if (resource == NULL || !d3d12_resource_is_created(resource)) {
      snprintf(key, sizeof(key), "copy texture region %s resource", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s resource %p is not a created "
                     "texture, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || (desc->ResourceType != D3D12DDI_RT_TEXTURE1D &&
                        desc->ResourceType != D3D12DDI_RT_TEXTURE2D &&
                        desc->ResourceType != D3D12DDI_RT_TEXTURE3D)) {
      snprintf(key, sizeof(key), "copy texture region %s type", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s resource %p type=%u is not a "
                     "texture, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource,
                     desc != NULL ? (unsigned)desc->ResourceType : 0u);
      return false;
   }
   /* 图像句柄按不透明指针交给后端表；纹理对象的字段对模块外不透明，本入口
    * 与 d3d12_texture_view.c 一样直接读 texture.image（没有只读查询）。 */
   if (resource->texture.image == NULL) {
      snprintf(key, sizeof(key), "copy texture region %s image", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s texture %p has no backend image, "
                     "the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   if (subresource > UINT32_MAX) {
      snprintf(key, sizeof(key), "copy texture region %s subresource", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s subresource=%llu exceeds the "
                     "32-bit subresource index, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (unsigned long long)subresource);
      return false;
   }
   *out_resource = resource;
   *out_desc = desc;
   *out_subresource = (uint32_t)subresource;
   return true;
}

/* 缓冲一侧：资源已建出、是缓冲、有后端缓冲。交出后端缓冲与资源在堆的
 * VkBuffer 里的起点。不合格时写原因回假。 */
static bool
tcopy_buffer_side(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                  const char *side,
                  const D3D12DDIARG_BUFFER_PLACEMENT *placement,
                  const struct d3d12_resource **out_resource, void **out_buffer,
                  uint64_t *out_base)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)
         placement->BaseAddress.UMD.hResource.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   char key[64];

   if (resource == NULL || !d3d12_resource_is_created(resource)) {
      snprintf(key, sizeof(key), "copy texture region %s resource", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s resource %p is not a created "
                     "buffer, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      snprintf(key, sizeof(key), "copy texture region %s type", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s resource %p type=%u is not a "
                     "buffer, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource,
                     desc != NULL ? (unsigned)desc->ResourceType : 0u);
      return false;
   }
   *out_buffer = d3d12_resource_backend_buffer(resource, out_base);
   if (*out_buffer == NULL) {
      snprintf(key, sizeof(key), "copy texture region %s backend", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s buffer %p has no backend buffer, "
                     "the copy is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   *out_resource = resource;
   return true;
}

/* 打包 4:2:2 格式的像素换算（d3d12_tcopy_packed_prepare）。像素坐标不对齐时写
 * 原因并回假，调用方跳过这次拷贝；换算过时写一行关键行（第一次），供开发板上
 * 核对换算前后的宽。 */
static bool
tcopy_packed_prepare(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                     DXGI_FORMAT box_format, DXGI_FORMAT coords_format,
                     DXGI_FORMAT footprint_format, uint32_t layout,
                     const void *layout_data, const uint32_t coords[3],
                     const D3D12DDI_BOX *box, struct d3d12_tcopy_packed *out)
{
   const enum d3d12_tcopy_error err = d3d12_tcopy_packed_prepare(
      box_format, coords_format, footprint_format, layout, layout_data, coords,
      box, out);

   if (err == D3D12_TCOPY_ERR_ALIGNMENT) {
      d3d12_log_once(
         entry, "packed 4:2:2 alignment",
         "%s: command list %p: packed 4:2:2 copy: DstX=%u (format=%u, %u "
         "pixel(s) per texel), box=%p left=%ld right=%ld (format=%u, %u "
         "pixel(s) per texel): an x coordinate is not a multiple of the "
         "pixels per texel, the copy is skipped",
         entry, hCommandList.pDrvPrivate, (unsigned)coords[0],
         (unsigned)coords_format, out->coords_pixels, (const void *)box,
         box != NULL ? (long)box->Left : 0L,
         box != NULL ? (long)box->Right : 0L, (unsigned)box_format,
         out->box_pixels);
      return false;
   }
   if (err != D3D12_TCOPY_OK) {
      /* 目前只有缺参数一种；按出错码写原因短词，不套用对齐的说法。 */
      d3d12_log_once(
         entry, "packed 4:2:2 argument",
         "%s: command list %p: packed 4:2:2 copy: %s (coords=%p, out=%p, box "
         "format=%u, coords format=%u, footprint format=%u), the copy is "
         "skipped",
         entry, hCommandList.pDrvPrivate, tcopy_error_key(err),
         (const void *)coords, (const void *)out, (unsigned)box_format,
         (unsigned)coords_format, (unsigned)footprint_format);
      return false;
   }
   if (out->footprint_converted || out->box_converted ||
       out->coords_converted)
      d3d12_log_once(
         entry, "packed 4:2:2 converted",
         "%s: command list %p: packed 4:2:2 copy converted from pixels to "
         "image texels: footprint format=%u layout=%u %s, DstX=%u->%u, "
         "box left/right=%ld/%ld->%ld/%ld",
         entry, hCommandList.pDrvPrivate, (unsigned)footprint_format,
         (unsigned)layout,
         out->footprint_converted ? "width divided" : "unchanged",
         (unsigned)coords[0], (unsigned)out->coords[0],
         box != NULL ? (long)box->Left : 0L,
         box != NULL ? (long)box->Right : 0L,
         out->box != NULL ? (long)out->box->Left : 0L,
         out->box != NULL ? (long)out->box->Right : 0L);
   return true;
}

/* 缓冲与图像之间的一次拷贝（两个方向）：texture 一侧给子资源，footprint 一侧
 * 给足迹。解足迹、出计划、核缓冲起点的对齐与缓冲区间、展开成段，经后端表的
 * cmd_copy_image_to_buffer 或 cmd_copy_buffer_to_image 录一次。to_buffer 为真
 * 是图像到缓冲；coords 是目的坐标。 */
static void
tcopy_buffer_image(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                   struct d3d12_device *dev, void *cmdbuf, bool to_buffer,
                   const D3D12DDIARG_BUFFER_PLACEMENT *texture_placement,
                   const D3D12DDIARG_BUFFER_PLACEMENT *buffer_placement,
                   D3D12DDIARG_PLACED_RESOURCE buffer_placed,
                   const uint32_t coords[3], const D3D12DDI_BOX *box)
{
   const char *texture_side = to_buffer ? "source" : "destination";
   const char *buffer_side = to_buffer ? "destination" : "source";
   const struct d3d12_resource *texture_resource;
   const struct d3d12_resource *buffer_resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *texture_desc;
   struct d3d12_tcopy_footprint footprint;
   struct d3d12_tcopy_packed packed;
   struct d3d12_tcopy_plan plan;
   struct d3d12_draw_image_copy_region *regions;
   enum d3d12_tcopy_error err;
   uint32_t subresource;
   uint64_t buffer_size;
   uint64_t end;
   void *image;
   void *buffer;
   uint64_t buffer_base = 0;
   uint32_t i;
   HRESULT hr;

   if (!tcopy_texture_side(entry, hCommandList, texture_side,
                           texture_placement, &texture_resource, &texture_desc,
                           &subresource))
      return;
   if (!tcopy_buffer_side(entry, hCommandList, buffer_side, buffer_placement,
                          &buffer_resource, &buffer, &buffer_base))
      return;

   /* YUY2 的足迹、方框与目的坐标按像素给出，图像按一对像素一个纹素建：先换成
    * 图像纹素再解足迹（d3d12_tcopy_rules.h 的"打包 4:2:2"一段）。两个方向的
    * 方框与坐标都在这一纹理的像素里。 */
   if (!tcopy_packed_prepare(entry, hCommandList, texture_desc->Format,
                             texture_desc->Format, texture_desc->Format,
                             (uint32_t)buffer_placed.Layout,
                             buffer_placed.pLayout, coords, box, &packed))
      return;
   err = d3d12_tcopy_footprint_parse(
      (uint32_t)buffer_placed.Layout, packed.layout_data,
      buffer_placement->BaseAddress.UMD.Offset, texture_desc->Format,
      ((unsigned)texture_desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0,
      &footprint);
   if (err == D3D12_TCOPY_OK) {
      err = to_buffer
               ? d3d12_tcopy_plan_image_to_buffer(
                    texture_desc, subresource, &footprint, packed.coords[0],
                    packed.coords[1], packed.coords[2], packed.box, &plan)
               : d3d12_tcopy_plan_buffer_to_image(
                    texture_desc, subresource, &footprint, packed.coords[0],
                    packed.coords[1], packed.coords[2], packed.box, &plan);
   }
   if (err != D3D12_TCOPY_OK) {
      /* 拒绝行写交给解足迹与计划的值（换算之后的）；换算过的各项另写单位与
       * 换算前的足迹格式与宽，避免把图像纹素当成像素读。 */
      char units[192] = "";
      char raw[64] = "";

      if (packed.footprint_converted)
         snprintf(raw, sizeof(raw), ", original format=%u width=%u pixels",
                  (unsigned)packed.footprint_raw_format,
                  packed.footprint_raw_width);
      if (packed.footprint_converted || packed.coords_converted ||
          packed.box_converted)
         snprintf(units, sizeof(units),
                  " (packed 4:2:2, %u pixel(s) per texel: footprint in %s%s; "
                  "dst x in %s; box x in %s)",
                  packed.footprint_pixels,
                  packed.footprint_converted ? "image texels" : "pixels", raw,
                  packed.coords_converted ? "image texels" : "pixels",
                  packed.box_converted ? "image texels" : "pixels");
      tcopy_reject(entry, hCommandList, err, &footprint, packed.coords,
                   texture_desc, subresource, packed.box, units);
      return;
   }

   /* 两个平面的视频格式（NV12、P010）的足迹按该平面的拷贝足迹格式描述缓冲
    * （d3d12_tcopy_footprint_format_valid）：亮度平面收 R8_TYPELESS 一族、色度
    * 平面收 R8G8_TYPELESS 一族（P010 是 R16 与 R16G16 两族），族外格式写原因
    * 跳过。其余格式的足迹格式照旧不校验。 */
   if (d3d12_format_is_video_planar(texture_desc->Format) &&
       !d3d12_tcopy_footprint_format_valid(texture_desc->Format,
                                           plan.aspects, footprint.format)) {
      D3D12_LOG_ONCE(
         "copy texture region footprint format",
         "%s: command list %p: %s footprint format=%u does not match the copy "
         "footprint format of plane aspect=0x%x of texture format=%u (the "
         "luma plane takes R8_TYPELESS-family formats, the chroma plane "
         "takes R8G8_TYPELESS-family formats, P010 takes R16 and R16G16 "
         "families), the copy is skipped",
         entry, hCommandList.pDrvPrivate, buffer_side,
         (unsigned)footprint.format, (unsigned)plan.aspects,
         (unsigned)texture_desc->Format);
      return;
   }

   /* 深度大于 1 的足迹另用一个键：开发板上要核对三维足迹的 SlicePitch 是否等于
    * 行距乘块行数，二维的拷贝先出现时也要写出这一行。两个方向各用一组键。 */
   d3d12_log_once(
      __func__,
      to_buffer ? (footprint.physical[2] > 1 ? "copy texture region plan 3d"
                                             : "copy texture region plan")
                : (footprint.physical[2] > 1
                      ? "copy texture region upload plan 3d"
                      : "copy texture region upload plan"),
      "%s: command list %p: %s footprint layout=%u format=%u block=%ux%u/%u "
      "physical=%ux%ux%u blocks=%ux%ux%u virtual=%ux%ux%u pitch=%u slice=%u "
      "start=%llu dst=%u,%u,%u; subresource=%u aspect=0x%x mip=%u layer=%u; "
      "image box=%u,%u,%u %ux%ux%u; row_length=%u image_height=%u "
      "offset=%llu segments=%u split_rows=%d split_slices=%d",
      entry, hCommandList.pDrvPrivate, buffer_side,
      (unsigned)footprint.layout, (unsigned)footprint.format,
      footprint.block_width, footprint.block_height, footprint.block_bytes,
      footprint.layout_physical[0], footprint.layout_physical[1],
      footprint.layout_physical[2], footprint.physical[0],
      footprint.physical[1], footprint.physical[2],
      footprint.virtual[0], footprint.virtual[1], footprint.virtual[2],
      (unsigned)footprint.row_pitch, (unsigned)footprint.slice_pitch,
      (unsigned long long)footprint.start, (unsigned)coords[0],
      (unsigned)coords[1], (unsigned)coords[2], (unsigned)subresource,
      (unsigned)plan.aspects, (unsigned)plan.mip_level,
      (unsigned)plan.base_array_layer, plan.image_offset[0],
      plan.image_offset[1], plan.image_offset[2], plan.image_extent[0],
      plan.image_extent[1], plan.image_extent[2],
      (unsigned)plan.buffer_row_length, (unsigned)plan.buffer_image_height,
      (unsigned long long)plan.buffer_offset, (unsigned)plan.segment_count,
      (int)plan.split_rows, (int)plan.split_slices);

   /* 本入口只经 PanVK 的 CmdCopyImageToBuffer2 与 CmdCopyBufferToImage2，即
    * vk_meta 的拷贝着色器；缓冲一侧只需按块字节数的最低置位对齐（12 字节的
    * 纹素是 4 字节，深度与模板面至少 4 字节），不要求 Vulkan VUID-07975 的纹素
    * 块大小倍数。计划已核对资源内的偏移；资源在堆的 VkBuffer 里的起点也要满足
    * 同一对齐，否则写原因跳过。约定与依据见 d3d12_tcopy_rules.h 的文件头注释。 */
   if (buffer_base % plan.buffer_alignment != 0) {
      D3D12_LOG_ONCE("copy texture region buffer alignment",
                     "%s: command list %p: %s buffer %p starts at offset=%llu "
                     "in the heap buffer, not a multiple of the copy "
                     "alignment=%u, the copy is skipped",
                     entry, hCommandList.pDrvPrivate, buffer_side,
                     (const void *)buffer_resource,
                     (unsigned long long)buffer_base,
                     (unsigned)plan.buffer_alignment);
      return;
   }

   buffer_size = d3d12_resource_size(buffer_resource);
   if (!d3d12_tcopy_plan_buffer_end(&plan, &end) || end > buffer_size) {
      D3D12_LOG_ONCE("copy texture region buffer range",
                     "%s: command list %p: the copy ends at offset=%llu, "
                     "beyond the %s buffer size=%llu (start=%llu, row "
                     "pitch=%u, slice pitch=%u, segments=%u), the copy is "
                     "skipped",
                     entry, hCommandList.pDrvPrivate, (unsigned long long)end,
                     buffer_side, (unsigned long long)buffer_size,
                     (unsigned long long)plan.buffer_offset,
                     (unsigned)plan.row_pitch, (unsigned)plan.slice_pitch,
                     (unsigned)plan.segment_count);
      return;
   }

   regions = malloc((size_t)plan.segment_count * sizeof(*regions));
   if (regions == NULL) {
      D3D12_LOG_ONCE("copy texture region region alloc",
                     "%s: command list %p: cannot allocate %u copy region(s), "
                     "the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned)plan.segment_count);
      return;
   }
   for (i = 0; i < plan.segment_count; i++) {
      struct d3d12_tcopy_region region;

      d3d12_tcopy_plan_segment(&plan, i, &region);
      /* 计划里的偏移相对资源；交给后端的是堆的 VkBuffer 里的偏移。 */
      regions[i].buffer_offset = buffer_base + region.buffer_offset;
      regions[i].buffer_row_length = region.buffer_row_length;
      regions[i].buffer_image_height = region.buffer_image_height;
      regions[i].aspects = region.aspects;
      regions[i].mip_level = region.mip_level;
      regions[i].base_array_layer = region.base_array_layer;
      regions[i].layer_count = region.layer_count;
      memcpy(regions[i].image_offset, region.image_offset,
             sizeof(regions[i].image_offset));
      memcpy(regions[i].image_extent, region.image_extent,
             sizeof(regions[i].image_extent));
   }

   if (dev->backend == NULL ||
       (to_buffer ? dev->backend->cmd->cmd_copy_image_to_buffer == NULL
                  : dev->backend->cmd->cmd_copy_buffer_to_image == NULL)) {
      D3D12_LOG_ONCE(to_buffer ? "no command copy image backend"
                               : "no command copy buffer backend",
                     "%s: command list %p: this build has no command copy %s "
                     "backend, the copy is not recorded",
                     entry, hCommandList.pDrvPrivate,
                     to_buffer ? "image to buffer" : "buffer to image");
      free(regions);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }

   image = texture_resource->texture.image;
   hr = to_buffer ? dev->backend->cmd->cmd_copy_image_to_buffer(
                       dev, cmdbuf, image, buffer, plan.segment_count, regions)
                  : dev->backend->cmd->cmd_copy_buffer_to_image(
                       dev, cmdbuf, buffer, image, plan.segment_count, regions);
   free(regions);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE(to_buffer ? "backend copy image to buffer failed"
                               : "backend copy buffer to image failed",
                     "%s: command list %p: backend cmd_copy_%s returned "
                     "HRESULT 0x%08lx (image %p, buffer %p, regions=%u), the "
                     "copy is not recorded",
                     entry, hCommandList.pDrvPrivate,
                     to_buffer ? "image_to_buffer" : "buffer_to_image",
                     (unsigned long)hr, image, buffer,
                     (unsigned)plan.segment_count);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose(
      "%s: command list %p: copied %u region(s) %s: image %p, buffer %p, "
      "first offset=%llu, row length=%u, image height=%u, extent=%ux%ux%u",
      entry, hCommandList.pDrvPrivate, (unsigned)plan.segment_count,
      to_buffer ? "image to buffer" : "buffer to image", image, buffer,
      (unsigned long long)plan.buffer_offset, (unsigned)plan.buffer_row_length,
      (unsigned)plan.buffer_image_height, plan.image_extent[0],
      plan.image_extent[1], plan.image_extent[2]);
}

/* 纹理之间的一次拷贝：两端各是纹理的一个子资源。计划（含格式相容核对）见
 * d3d12_tcopy_plan_image_to_image，经后端表的 cmd_copy_image 录一个区域。 */
static void
tcopy_image_image(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                  struct d3d12_device *dev, void *cmdbuf,
                  const D3D12DDIARG_BUFFER_PLACEMENT *dst_placement,
                  const D3D12DDIARG_BUFFER_PLACEMENT *src_placement,
                  const uint32_t coords[3], const D3D12DDI_BOX *box)
{
   const struct d3d12_resource *src_resource, *dst_resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *src_desc, *dst_desc;
   struct d3d12_tcopy_image_copy plan;
   struct d3d12_tcopy_packed packed;
   struct d3d12_draw_image_copy region;
   uint32_t src_subresource, dst_subresource;
   enum d3d12_tcopy_error err;
   unsigned k;
   HRESULT hr;

   if (!tcopy_texture_side(entry, hCommandList, "source", src_placement,
                           &src_resource, &src_desc, &src_subresource) ||
       !tcopy_texture_side(entry, hCommandList, "destination", dst_placement,
                           &dst_resource, &dst_desc, &dst_subresource))
      return;

   const bool maintenance8 = d3d12_cmd_tcopy_maintenance8(dev);

   /* 源方框按源纹理的像素、目的坐标按目的纹理的像素换成图像纹素（YUY2）。 */
   if (!tcopy_packed_prepare(entry, hCommandList, src_desc->Format,
                             dst_desc->Format, DXGI_FORMAT_UNKNOWN, 0u, NULL,
                             coords, box, &packed))
      return;
   err = d3d12_tcopy_plan_image_to_image(
      src_desc, src_subresource, dst_desc, dst_subresource, packed.coords[0],
      packed.coords[1], packed.coords[2], packed.box, maintenance8, &plan);
   if (err != D3D12_TCOPY_OK) {
      d3d12_log_once(
         entry, tcopy_error_key(err),
         "%s: command list %p: %s: texture to texture: source %p "
         "format=%u subresource=%u aspects=0x%x, destination %p format=%u "
         "subresource=%u aspects=0x%x, maintenance8=%d, dst=%u,%u,%u, box=%p "
         "(%ld,%ld,%ld)-(%ld,%ld,%ld), the copy is skipped",
         entry, hCommandList.pDrvPrivate, tcopy_error_key(err),
         (const void *)src_resource, (unsigned)src_desc->Format,
         (unsigned)src_subresource, (unsigned)plan.src_aspects,
         (const void *)dst_resource, (unsigned)dst_desc->Format,
         (unsigned)dst_subresource, (unsigned)plan.dst_aspects,
         maintenance8 ? 1 : 0,
         (unsigned)coords[0], (unsigned)coords[1], (unsigned)coords[2],
         (const void *)box, box != NULL ? (long)box->Left : 0L,
         box != NULL ? (long)box->Top : 0L,
         box != NULL ? (long)box->Front : 0L,
         box != NULL ? (long)box->Right : 0L,
         box != NULL ? (long)box->Bottom : 0L,
         box != NULL ? (long)box->Back : 0L);
      return;
   }

   region.src_aspects = plan.src_aspects;
   region.src_mip_level = plan.src_mip_level;
   region.src_base_array_layer = plan.src_array_layer;
   region.src_layer_count = 1;
   region.dst_aspects = plan.dst_aspects;
   region.dst_mip_level = plan.dst_mip_level;
   region.dst_base_array_layer = plan.dst_array_layer;
   region.dst_layer_count = 1;
   for (k = 0; k < 3; k++) {
      region.src_offset[k] = (int32_t)plan.src_offset[k];
      region.dst_offset[k] = (int32_t)plan.dst_offset[k];
      region.extent[k] = plan.extent[k];
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_image == NULL) {
      D3D12_LOG_ONCE("no command copy image backend",
                     "%s: command list %p: this build has no command copy "
                     "image backend, the copy is not recorded",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_copy_image(dev, cmdbuf, src_resource->texture.image,
                                     dst_resource->texture.image, 1, &region);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend copy image failed",
                     "%s: command list %p: backend cmd_copy_image returned "
                     "HRESULT 0x%08lx (source image %p, destination image %p), "
                     "the copy is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     src_resource->texture.image, dst_resource->texture.image);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   d3d12_log_verbose(
      "%s: command list %p: copied texture %p subresource %u to texture %p "
      "subresource %u: src=%u,%u,%u dst=%u,%u,%u extent=%ux%ux%u",
      entry, hCommandList.pDrvPrivate, (const void *)src_resource,
      (unsigned)src_subresource, (const void *)dst_resource,
      (unsigned)dst_subresource, plan.src_offset[0], plan.src_offset[1],
      plan.src_offset[2], plan.dst_offset[0], plan.dst_offset[1],
      plan.dst_offset[2], plan.extent[0], plan.extent[1], plan.extent[2]);
}

bool
d3d12_cmd_tcopy_maintenance8(struct d3d12_device *dev)
{
   struct d3d12_gfx_caps caps;

   return dev->backend != NULL && dev->backend->gfx_caps != NULL &&
          dev->backend->gfx_caps(dev, &caps) && caps.maintenance8;
}

void APIENTRY
d3d12_cmd_list_copy_texture_region(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_BUFFER_PLACEMENT *pDstBuffer,
   D3D12DDIARG_PLACED_RESOURCE DstPlacedResource, UINT DstX, UINT DstY,
   UINT DstZ, const D3D12DDIARG_BUFFER_PLACEMENT *pSrcBuffer,
   D3D12DDIARG_PLACED_RESOURCE SrcPlacedResource,
   const D3D12DDI_BOX *pSrcBox)
{
   const char *entry = "pfnCopyTextureRegion";
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   const uint32_t coords[3] = { DstX, DstY, DstZ };
   enum tcopy_side_kind src_kind, dst_kind;
   bool begun;

   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   if (pDstBuffer == NULL || pSrcBuffer == NULL) {
      D3D12_LOG_ONCE("copy texture region null placement",
                     "%s: command list %p: Dst=%p Src=%p, a placement is NULL, "
                     "the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (const void *)pDstBuffer, (const void *)pSrcBuffer);
      return;
   }

   /* 采样器反馈图不在本入口的拷贝范围内：规范只允许用 CopyResource 拷贝。 */
   if (tcopy_side_feedback(pSrcBuffer) || tcopy_side_feedback(pDstBuffer)) {
      D3D12_LOG_ONCE(
         "copy texture region sampler feedback",
         "%s: command list %p: Src resource %p and Dst resource %p: a sampler "
         "feedback map can only be copied with CopyResource, the copy is "
         "skipped",
         entry, hCommandList.pDrvPrivate,
         (const void *)pSrcBuffer->BaseAddress.UMD.hResource.pDrvPrivate,
         (const void *)pDstBuffer->BaseAddress.UMD.hResource.pDrvPrivate);
      return;
   }

   /* 第一次调用的原始字段：布局、布局数据指针、起点与方框。足迹的 Physical*
    * 原值在计划行与拒绝行里写出。 */
   D3D12_LOG_ONCE(
      "copy texture region raw fields",
      "%s: command list %p: Dst layout=%u pLayout=%p offset=%llu x=%u y=%u "
      "z=%u; Src layout=%u pLayout=%p offset=%llu; box=%p",
      entry, hCommandList.pDrvPrivate, (unsigned)DstPlacedResource.Layout,
      DstPlacedResource.pLayout,
      (unsigned long long)pDstBuffer->BaseAddress.UMD.Offset, (unsigned)DstX,
      (unsigned)DstY, (unsigned)DstZ, (unsigned)SrcPlacedResource.Layout,
      SrcPlacedResource.pLayout,
      (unsigned long long)pSrcBuffer->BaseAddress.UMD.Offset,
      (const void *)pSrcBox);

   /* 按两端的布局分派，同 vkd3d-proton 的
    * d3d12_command_list_init_copy_texture_region
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:10239-10370]：纹理到缓冲、
    * 缓冲到纹理、纹理到纹理三种组合，其余（两端都是缓冲足迹、表外布局）写原因
    * 跳过。 */
   src_kind = tcopy_side_kind(SrcPlacedResource);
   dst_kind = tcopy_side_kind(DstPlacedResource);
   /* 三种可录的组合里目的都不要求可写标志：保留资源（纹理或缓冲足迹所在的缓冲）
    * 作目的时记下，交出之后清它的零页。 */
   if ((src_kind == TCOPY_SIDE_TEXTURE || dst_kind == TCOPY_SIDE_TEXTURE) &&
       src_kind != TCOPY_SIDE_OTHER && dst_kind != TCOPY_SIDE_OTHER) {
      if (!d3d12_cmd_list_track_reserved_write(
             hCommandList, entry,
             (const struct d3d12_resource *)
                pDstBuffer->BaseAddress.UMD.hResource.pDrvPrivate))
         return;
   }
   /* 谓词区间：两端布局核对之后开、录完拷贝之后关。cover_meta 真：纹理拷贝经
    * meta 的图形或计算路径时同样跳过。 */
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
   if (src_kind == TCOPY_SIDE_TEXTURE && dst_kind == TCOPY_SIDE_BUFFER) {
      tcopy_buffer_image(entry, hCommandList, dev, cmdbuf, true, pSrcBuffer,
                         pDstBuffer, DstPlacedResource, coords, pSrcBox);
   } else if (src_kind == TCOPY_SIDE_BUFFER &&
              dst_kind == TCOPY_SIDE_TEXTURE) {
      tcopy_buffer_image(entry, hCommandList, dev, cmdbuf, false, pDstBuffer,
                         pSrcBuffer, SrcPlacedResource, coords, pSrcBox);
   } else if (src_kind == TCOPY_SIDE_TEXTURE &&
              dst_kind == TCOPY_SIDE_TEXTURE) {
      tcopy_image_image(entry, hCommandList, dev, cmdbuf, pDstBuffer,
                        pSrcBuffer, coords, pSrcBox);
   } else {
      char key[48];

      /* 每种布局组合各写第一次。 */
      snprintf(key, sizeof(key), "copy texture region layouts %u %u",
               (unsigned)SrcPlacedResource.Layout,
               (unsigned)DstPlacedResource.Layout);
      D3D12_LOG_ONCE(key,
                     "%s: command list %p: source layout=%u and destination "
                     "layout=%u: a copy needs SELECT_SUBRESOURCE (0x40) on one "
                     "side and a pitched buffer footprint (1 or 2) or "
                     "SELECT_SUBRESOURCE on the other, the copy is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned)SrcPlacedResource.Layout,
                     (unsigned)DstPlacedResource.Layout);
   }
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
}
