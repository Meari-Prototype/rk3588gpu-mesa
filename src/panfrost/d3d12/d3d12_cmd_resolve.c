/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-RT-RSLV
 */

/*
 * 两个解析入口（模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/）。
 *
 * pfnResourceResolveSubresource（命令列表表下标 14）与
 * pfnResourceResolveSubresourceRegion（下标 54）共用 resolve_record：第一次
 * 调用写一行关键行（入口名与全部参数）→ 经公共解析
 * d3d12_cmd_list_recording_target 核对录制态并取设备与当前命令缓冲（它在回真
 * 之前结束开着的渲染通道）→ 两端资源各核成已建资源（反馈转码的另一端可以是
 * 缓冲）→ 调 d3d12_resolve_plan_make 出计划 → 按 plan.path 录命令：解析经
 * 后端表的 cmd_resolve_image，DECOMPRESS 的非原地经 cmd_copy_image，原地什么
 * 也不录，采样器反馈的转码经内部计算着色器的六份 sfb_* 着色器派发。
 *
 * 转码按计划的派发数逐趟派发：每趟取两端各自那一层（MipRegionUsed 另按级取
 * R8_UINT 的那一级）的存储视图描述，推常量写矩形起点、目的坐标与宽高，交
 * d3d12_internal_shader_dispatch_sfb。MIN_MIP 每一层一趟；MipRegionUsed 每层的
 * 每一级一趟，级与级之间另录一条计算到计算的屏障（vkd3d-proton 对连续两趟的
 * 写写依赖同样加一条 [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:19276-19282]）。
 * 每趟派发助手自己录描述符的传输写→计算读屏障。反馈图与转码纹理的布局转换
 * 由运行时的转换屏障表达（本驱动的图像总在 GENERAL 布局，见
 * d3d12_barrier_rules.h 文件头）。
 *
 * 计划的拒绝与 linear_srgb 各写一行（同一原因只写第一次），参数不合法忽略这
 * 一次调用、不进出错态；后端缺失与失败按 d3d12_cmd_list_backend_failed 处理
 * （列表进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 *
 * 谓词区间：解析在 D3D12 的名单里（ResolveSubresourceRegion 按 ResolveSubresource
 * 处理）。区间在计划核对之后、录解析之前开，录完关，cover_meta 为真。没有谓词
 * 时区间函数不调后端，录进后端的调用与没有谓词时逐条相同。
 */

#include "d3d12_cmd_resolve.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_device.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_resolve_rules.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_view.h"

#include <stdio.h>
#include <string.h>

/* 一侧的资源句柄：资源已建出、是纹理、有后端图像；allow_buffer 为真时也收
 * 缓冲（采样器反馈转码的另一端，按 GPU 地址读写、不建视图）。side 是日志里的
 * "source" 或 "destination"，日志键按它分开。不合格时写原因回假。 */
static bool
resolve_texture_side(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                     const char *side, D3D12DDI_HRESOURCE handle,
                     bool allow_buffer,
                     const struct d3d12_resource **out_resource,
                     const D3D12DDIARG_CREATERESOURCE_0109 **out_desc)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)handle.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   char key[64];

   if (resource == NULL || !d3d12_resource_is_created(resource)) {
      snprintf(key, sizeof(key), "resolve %s resource", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s resource %p is not a created "
                     "texture, the resolve is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL ||
       (desc->ResourceType != D3D12DDI_RT_TEXTURE1D &&
        desc->ResourceType != D3D12DDI_RT_TEXTURE2D &&
        desc->ResourceType != D3D12DDI_RT_TEXTURE3D &&
        !(allow_buffer && desc->ResourceType == D3D12DDI_RT_BUFFER))) {
      snprintf(key, sizeof(key), "resolve %s type", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s resource %p type=%u is not a "
                     "texture, the resolve is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource,
                     desc != NULL ? (unsigned)desc->ResourceType : 0u);
      return false;
   }
   /* 图像句柄按不透明指针交给后端表；纹理对象的字段对模块外不透明，本入口
    * 与 d3d12_texture_view.c 一样直接读 texture.image（没有只读查询）。缓冲
    * 没有图像，它的 GPU 地址由 d3d12_resource_address 回答。 */
   if (desc->ResourceType != D3D12DDI_RT_BUFFER &&
       resource->texture.image == NULL) {
      snprintf(key, sizeof(key), "resolve %s image", side);
      d3d12_log_once(entry, key,
                     "%s: command list %p: %s texture %p has no backend "
                     "image, the resolve is skipped",
                     entry, hCommandList.pDrvPrivate, side,
                     (const void *)resource);
      return false;
   }
   *out_resource = resource;
   *out_desc = desc;
   return true;
}

/* 取一张纹理某一层（MipRegionUsed 另按级取 R8_UINT 的那一级）的存储视图描述，
 * 写进 out（D3D12_INTERNAL_SFB_DESC_BYTES 字节）。反馈图固定 0 级、格式
 * R32G32_UINT、层数取这一层；R8_UINT 的一端按级与层取单层视图。视图经
 * 纹理视图缓存建出，描述随视图存活。键或视图参数换不出来时写一行原因回假；
 * 建视图失败时写原因、报列表错误并回假（后端失败按录制中的失败处理）。
 *
 * 层数为 1 时 d3d12_texture_view_type 建的是 VK_IMAGE_VIEW_TYPE_2D，而六份
 * 转码着色器声明的是 uimage2DArray（sfb_common.glsl）；PanVK 的存储描述不携带
 * 视图维度，着色器按视图的第 0 层取，因此单层视图在写法上仍是二维而非二维数组。
 * 这一处待开发板 -sfb 判据确认：若 PanVK 按描述维度拒绝或取错层，需在着色器或
 * 视图一侧改成二维数组视图，不在本入口内修改。 */
static bool
resolve_feedback_storage_desc(const char *entry,
                              D3D12DDI_HCOMMANDLIST hCommandList,
                              struct d3d12_device *dev,
                              const struct d3d12_resource *resource,
                              unsigned format, unsigned mip, unsigned layer,
                              uint8_t out[D3D12_INTERNAL_SFB_DESC_BYTES])
{
   struct d3d12_texture_view_params key;
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view view;

   memset(&key, 0, sizeof(key));
   key.resource = resource;
   key.view_class = D3D12_TEXTURE_VIEW_CLASS_UAV;
   key.format = format;
   key.dimension = D3D12DDI_RD_TEXTURE2D;
   key.base_mip = mip;
   key.mip_count = 1;
   key.base_layer = layer;
   key.layer_count = 1;

   memset(&image_params, 0, sizeof(image_params));
   if (!d3d12_texture_view_image_params(&key, resource, &image_params)) {
      d3d12_log_once(entry, "resolve feedback view params",
                     "%s: command list %p: resource %p format %u mip %u layer "
                     "%u has no storage view parameters, the transcode is "
                     "not recorded",
                     entry, hCommandList.pDrvPrivate, (const void *)resource,
                     format, mip, layer);
      return false;
   }
   if (!d3d12_texture_view_get(
          dev, (struct d3d12_texture_view_table *)&resource->texture.views,
          &key, &image_params, &view)) {
      d3d12_log_once(entry, "resolve feedback view",
                     "%s: command list %p: resource %p format %u mip %u layer "
                     "%u: the storage view is not created, the transcode is "
                     "not recorded",
                     entry, hCommandList.pDrvPrivate, (const void *)resource,
                     format, mip, layer);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   memcpy(out, view.descs.storage, D3D12_INTERNAL_SFB_DESC_BYTES);
   return true;
}

/* 采样器反馈的一次转码：按计划的派发数逐趟派发六份 sfb_* 中的一份。反馈图
 * 取它那一层的存储视图描述，R8_UINT 一端取它自己那一级、那一层的存储视图描述
 * （MipRegionUsed 单个子资源时两端的级与层可以不同）；缓冲一端给 GPU 地址。推常量写矩形起点、目的坐标与本趟宽高，解码另写配对纹理
 * 与反馈图的填充尺寸、mip 数与这一趟的级。级与级之间（同一层内还有下一级时）
 * 录一条计算到计算的屏障；最后一趟之后不录。失败时按派发助手的回报处理
 * （它已报列表错误），本函数只回假。 */
static bool
resolve_feedback_record(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_cmd_list *list, struct d3d12_device *dev,
                        void *cmdbuf,
                        const struct d3d12_resource *feedback_resource,
                        const struct d3d12_resource *other_resource,
                        const struct d3d12_resolve_plan *plan)
{
   const struct d3d12_resolve_feedback *feedback = &plan->feedback;
   const D3D12DDIARG_CREATERESOURCE_0109 *fb_desc =
      d3d12_resource_desc(feedback_resource);
   struct d3d12_texture_feedback info;
   struct d3d12_internal_sfb_encode_push encode;
   struct d3d12_internal_sfb_decode_push decode;
   struct d3d12_internal_sfb_target src, dst;
   enum d3d12_internal_shader_kind which;
   unsigned pass;
   bool encodes;
   HRESULT hr;

   if (!d3d12_texture_feedback_info(feedback_resource, &info)) {
      d3d12_log_once(entry, "resolve feedback info",
                     "%s: command list %p: feedback resource %p has no "
                     "feedback image information, the transcode is not "
                     "recorded",
                     entry, hCommandList.pDrvPrivate,
                     (const void *)feedback_resource);
      return false;
   }

   encodes = !feedback->decode;
   if (encodes) {
      if (feedback->buffer)
         which = D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP_BUFFER;
      else if (feedback->min_mip)
         which = D3D12_INTERNAL_SHADER_SFB_ENCODE_MIN_MIP;
      else
         which = D3D12_INTERNAL_SHADER_SFB_ENCODE_MIP_USED;
   } else {
      if (feedback->buffer)
         which = D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP_BUFFER;
      else if (feedback->min_mip)
         which = D3D12_INTERNAL_SHADER_SFB_DECODE_MIN_MIP;
      else
         which = D3D12_INTERNAL_SHADER_SFB_DECODE_MIP_USED;
   }

   for (pass = 0; pass < feedback->passes; pass++) {
      uint8_t feedback_desc[D3D12_INTERNAL_SFB_DESC_BYTES];
      uint8_t other_desc[D3D12_INTERNAL_SFB_DESC_BYTES];
      unsigned layer, mip, other_layer, other_mip, width, height;
      bool next_mip;

      /* 整个资源时两端同级同层；单个子资源时另一端按计划里它自己的级与层
       * （MipRegionUsed 的两端可以给不同的子资源号）。 */
      if (feedback->all) {
         layer = feedback->min_mip ? pass : pass / feedback->mip_levels;
         mip = feedback->min_mip ? 0 : pass % feedback->mip_levels;
         other_layer = layer;
         other_mip = mip;
      } else {
         layer = feedback->layer;
         mip = feedback->mip;
         other_layer = feedback->other_layer;
         other_mip = feedback->other_mip;
      }

      if (feedback->has_rect) {
         width = feedback->width;
         height = feedback->height;
      } else {
         uint64_t dw = 0, dh = 0;

         /* 转码纹理较细的级可以比该级的解码尺寸小，只派发两者都有的部分。 */
         d3d12_feedback_transcode_extent(fb_desc, mip,
                                         d3d12_resource_desc(other_resource),
                                         other_mip, &dw, &dh);
         width = (uint32_t)dw;
         height = (uint32_t)dh;
      }

      if (!resolve_feedback_storage_desc(
             entry, hCommandList, dev, feedback_resource,
             (unsigned)DXGI_FORMAT_R32G32_UINT, 0, layer, feedback_desc))
         return false;

      memset(&src, 0, sizeof(src));
      memset(&dst, 0, sizeof(dst));
      if (feedback->buffer) {
         uint64_t address = d3d12_resource_address(other_resource);
         uint64_t need = (uint64_t)width * height;

         if (address == 0 || (address & 3u) != 0) {
            d3d12_log_once(entry, "resolve feedback buffer address",
                           "%s: command list %p: transcode buffer %p has GPU "
                           "address 0x%016llx (4-byte aligned when usable), the "
                           "transcode is not recorded",
                           entry, hCommandList.pDrvPrivate,
                           (const void *)other_resource,
                           (unsigned long long)address);
            return false;
         }
         if (d3d12_resource_size(other_resource) < need) {
            d3d12_log_once(entry, "resolve feedback buffer size",
                           "%s: command list %p: transcode buffer %p is %llu "
                           "byte(s), this pass needs %llu, the transcode is "
                           "not recorded",
                           entry, hCommandList.pDrvPrivate,
                           (const void *)other_resource,
                           (unsigned long long)d3d12_resource_size(
                              other_resource),
                           (unsigned long long)need);
            return false;
         }
         if (encodes)
            src.buffer_address = address;
         else
            dst.buffer_address = address;
      } else {
         if (!resolve_feedback_storage_desc(
                entry, hCommandList, dev, other_resource,
                (unsigned)DXGI_FORMAT_R8_UINT, other_mip, other_layer,
                other_desc))
            return false;
         if (encodes)
            src.image_desc = other_desc;
         else
            dst.image_desc = other_desc;
      }
      if (encodes)
         dst.image_desc = feedback_desc;
      else
         src.image_desc = feedback_desc;

      if (encodes) {
         memset(&encode, 0, sizeof(encode));
         encode.src_x = feedback->src_x;
         encode.src_y = feedback->src_y;
         encode.dst_x = feedback->dst_x;
         encode.dst_y = feedback->dst_y;
         encode.width = (int32_t)width;
         encode.height = (int32_t)height;
         encode.src_mip = (int32_t)other_mip;
         encode.dst_mip = (int32_t)mip;
         hr = d3d12_internal_shader_dispatch_sfb(
            hCommandList, list, dev, cmdbuf, entry, which, &encode,
            (uint32_t)sizeof(encode), width, height, 1u, &src, &dst);
      } else {
         memset(&decode, 0, sizeof(decode));
         decode.src_x = feedback->src_x;
         decode.src_y = feedback->src_y;
         decode.dst_x = feedback->dst_x;
         decode.dst_y = feedback->dst_y;
         decode.width = (int32_t)width;
         decode.height = (int32_t)height;
         decode.paired_width = (int32_t)fb_desc->Width;
         decode.paired_height = (int32_t)fb_desc->Height;
         decode.inv_paired_width = 1.0f / (float)fb_desc->Width;
         decode.inv_paired_height = 1.0f / (float)fb_desc->Height;
         decode.inv_feedback_width = 1.0f / (float)info.padded_width;
         decode.inv_feedback_height = 1.0f / (float)info.padded_height;
         decode.feedback_width = (int32_t)info.padded_width;
         decode.feedback_height = (int32_t)info.padded_height;
         decode.mip_levels = (int32_t)fb_desc->MipLevels;
         decode.mip_level = (int32_t)mip;
         hr = d3d12_internal_shader_dispatch_sfb(
            hCommandList, list, dev, cmdbuf, entry, which, &decode,
            (uint32_t)sizeof(decode), width, height, 1u, &src, &dst);
      }
      if (FAILED(hr)) {
         d3d12_log_once(entry, "resolve feedback dispatch",
                        "%s: command list %p: the sampler feedback transcode "
                        "dispatch returned HRESULT 0x%08lx (mip %u, layer %u, "
                        "%ux%u), the transcode is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        mip, layer, width, height);
         return false;
      }

      /* 同一层的下一级写同一个反馈纹素的另一组 4 位：两趟之间是写写依赖，
       * 与 vkd3d-proton 的"Resolve WAW hazards between stages"同一条屏障。 */
      next_mip = feedback->all && !feedback->min_mip &&
                 (pass % feedback->mip_levels) + 1u < feedback->mip_levels;
      if (next_mip) {
         if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
            d3d12_log_once(entry, "resolve feedback no barrier backend",
                           "%s: command list %p: this build has no command "
                           "barrier backend, the transcode between mip levels "
                           "is not recorded",
                           entry, hCommandList.pDrvPrivate);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return false;
         }
         hr = dev->backend->cmd->cmd_barrier(
            dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
            D3D12_CMD_ACCESS_SHADER_WRITE, D3D12_CMD_STAGE_COMPUTE_SHADER,
            D3D12_CMD_ACCESS_SHADER_WRITE | D3D12_CMD_ACCESS_SHADER_READ);
         if (FAILED(hr)) {
            d3d12_log_once(entry, "resolve feedback barrier failed",
                           "%s: command list %p: backend cmd_barrier returned "
                           "HRESULT 0x%08lx between mip levels of the sampler "
                           "feedback transcode, it is not recorded",
                           entry, hCommandList.pDrvPrivate, (unsigned long)hr);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return false;
         }
      }
   }
   return true;
}

/* 一次解析的公共主体（两个入口的差别只在参数与 whole）。次序：关键行 → 公共
 * 解析 → 两端资源 → 计划（拒绝写原因，err 的名字串作键与原因短语）→
 * linear_srgb 一行 → 按路径录命令 → 成功写详细行。predicate 为假时不读写谓词
 * 区间：显式渲染通道结束时的解析不受条件渲染控制，经本函数传假
 * （d3d12_cmd_rpass.c）。 */
void
d3d12_cmd_resolve_record(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                         D3D12DDI_HRESOURCE hDstResource, UINT DstSubresource,
                         UINT DstX, UINT DstY, D3D12DDI_HRESOURCE hSrcResource,
                         UINT SrcSubresource, const D3D12DDI_RECT *pSrcRect,
                         DXGI_FORMAT Format, uint32_t mode, bool whole,
                         bool predicate)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   const struct d3d12_resource *src, *dst;
   const D3D12DDIARG_CREATERESOURCE_0109 *src_desc, *dst_desc;
   struct d3d12_resolve_request req;
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;
   uint32_t mode_line, stencil_line, flags_line;
   int32_t src_x, src_y, dst_ox, dst_oy;
   uint32_t width, height;
   bool begun;
   HRESULT hr;

   /* 第一次调用的原始字段。 */
   d3d12_log_first(entry, "call",
                   "%s: command list %p: hDstResource=%p DstSubresource=%u "
                   "DstX=%u DstY=%u hSrcResource=%p SrcSubresource=%u "
                   "pSrcRect=%p Format=%u ResolveMode=%u",
                   entry, hCommandList.pDrvPrivate, hDstResource.pDrvPrivate,
                   DstSubresource, DstX, DstY, hSrcResource.pDrvPrivate,
                   SrcSubresource, (const void *)pSrcRect, (unsigned)Format,
                   mode);
   list = d3d12_cmd_list_dispatch_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   /* 采样器反馈转码的另一端可以是缓冲（MinMip 单层）；其余方式两端都是纹理。 */
   {
      bool allow_buffer =
         mode == (uint32_t)D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073 ||
         mode == (uint32_t)D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;

      if (!resolve_texture_side(entry, hCommandList, "source", hSrcResource,
                                allow_buffer, &src, &src_desc) ||
          !resolve_texture_side(entry, hCommandList, "destination",
                                hDstResource, allow_buffer, &dst, &dst_desc))
         return;
   }

   memset(&req, 0, sizeof(req));
   req.src = src_desc;
   req.src_subresource = SrcSubresource;
   req.dst = dst_desc;
   req.dst_subresource = DstSubresource;
   req.same_resource = src == dst;
   req.dst_x = DstX;
   req.dst_y = DstY;
   req.src_rect = pSrcRect;
   req.format = Format;
   req.mode = mode;
   req.whole = whole;
   err = d3d12_resolve_plan_make(&req, &plan);
   if (err != D3D12_RESOLVE_OK) {
      /* 转码的拒绝带第一项不合格的字段、原值与原因（d3d12_feedback_rules_error）；
       * 其余拒绝按错误的短句写。两者都写出两端对象与全部相关取值。 */
      if (plan.feedback_error.field != NULL) {
         d3d12_log_once(
            entry, plan.feedback_error.reason,
            "%s: command list %p: %s: %s=%llu %s: source %p format=%u "
            "subresource=%u, destination %p format=%u subresource=%u, "
            "DstX=%u DstY=%u, pSrcRect=%p (%ld,%ld)-(%ld,%ld), Format=%u "
            "ResolveMode=%u, the resolve is skipped",
            entry, hCommandList.pDrvPrivate, d3d12_resolve_error_name(err),
            plan.feedback_error.field,
            plan.feedback_error.value, plan.feedback_error.reason,
            (const void *)src, (unsigned)src_desc->Format, SrcSubresource,
            (const void *)dst, (unsigned)dst_desc->Format, DstSubresource,
            DstX, DstY, (const void *)pSrcRect,
            pSrcRect != NULL ? (long)pSrcRect->left : 0L,
            pSrcRect != NULL ? (long)pSrcRect->top : 0L,
            pSrcRect != NULL ? (long)pSrcRect->right : 0L,
            pSrcRect != NULL ? (long)pSrcRect->bottom : 0L,
            (unsigned)Format, mode);
         return;
      }
      d3d12_log_once(
         entry, d3d12_resolve_error_name(err),
         "%s: command list %p: %s: source %p format=%u samples=%u "
         "subresource=%u, destination %p format=%u samples=%u subresource=%u, "
         "DstX=%u DstY=%u, pSrcRect=%p (%ld,%ld)-(%ld,%ld), Format=%u "
         "ResolveMode=%u, the resolve is skipped",
         entry, hCommandList.pDrvPrivate, d3d12_resolve_error_name(err),
         (const void *)src, (unsigned)src_desc->Format,
         (unsigned)src_desc->SampleDesc.Count, SrcSubresource,
         (const void *)dst, (unsigned)dst_desc->Format,
         (unsigned)dst_desc->SampleDesc.Count, DstSubresource, DstX, DstY,
         (const void *)pSrcRect,
         pSrcRect != NULL ? (long)pSrcRect->left : 0L,
         pSrcRect != NULL ? (long)pSrcRect->top : 0L,
         pSrcRect != NULL ? (long)pSrcRect->right : 0L,
         pSrcRect != NULL ? (long)pSrcRect->bottom : 0L,
         (unsigned)Format, mode);
      return;
   }

   /* Format 是 sRGB 而源图像格式不是：解析仍然进行，两端按线性格式平均
    * （d3d12_resolve_rules.h 文件头第 3 条）。 */
   if (plan.linear_srgb) {
      d3d12_log_once(entry, "resolve srgb format on a linear image",
                     "%s: command list %p: Format=%u is sRGB but the source "
                     "image format %u is not, the samples are resolved in "
                     "linear space",
                     entry, hCommandList.pDrvPrivate, (unsigned)Format,
                     (unsigned)src_desc->Format);
   }

   if (plan.path == D3D12_RESOLVE_PATH_NOTHING) {
      d3d12_log_verbose(
         "%s: command list %p: in-place decompress of resource %p "
         "subresource %u, nothing recorded",
         entry, hCommandList.pDrvPrivate, (const void *)src, SrcSubresource);
      return;
   }
   /* 解析的目的不要求渲染目标标志（显式渲染通道结束时的解析也经这里）：保留资源
    * 作目的时记下，交出之后清它的零页。 */
   if (!d3d12_cmd_list_track_reserved_write(hCommandList, entry, dst))
      return;

   /* 谓词区间：计划核对之后开、录完解析之后关。解析在 D3D12 的名单里，
    * cover_meta 真（解析经 meta 的图形路径时同样跳过）。没有谓词时两个区间函数
    * 都不调后端。predicate 为假时区间整个不开：显式渲染通道结束时的解析不受条
    * 件渲染控制（渲染通道不在 D3D12 的谓词名单里）。 */
   begun = predicate
              ? d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true)
              : false;

   if (plan.path == D3D12_RESOLVE_PATH_FEEDBACK) {
      /* 反馈图在目的一侧是方式 4，在源一侧是方式 5。 */
      const struct d3d12_resource *feedback =
         plan.feedback.decode ? src : dst;
      const struct d3d12_resource *other =
         plan.feedback.decode ? dst : src;

      if (!resolve_feedback_record(entry, hCommandList, list, dev, cmdbuf,
                                   feedback, other, &plan)) {
         d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
         return;
      }
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      mode_line = plan.feedback.decode ? 5u : 4u;
      stencil_line = 0;
      flags_line = 0;
      src_x = plan.feedback.src_x;
      src_y = plan.feedback.src_y;
      dst_ox = plan.feedback.dst_x;
      dst_oy = plan.feedback.dst_y;
      width = plan.feedback.width;
      height = plan.feedback.height;
   } else if (plan.path == D3D12_RESOLVE_PATH_COPY) {
      if (dev->backend == NULL || dev->backend->cmd->cmd_copy_image == NULL) {
         D3D12_LOG_ONCE("no command copy image backend",
                        "%s: command list %p: this build has no command copy "
                        "image backend, the decompress copy is not recorded",
                        entry, hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
         return;
      }
      hr = dev->backend->cmd->cmd_copy_image(dev, cmdbuf, src->texture.image,
                                        dst->texture.image, 1, &plan.copy);
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend copy image failed",
                        "%s: command list %p: backend cmd_copy_image returned "
                        "HRESULT 0x%08lx, the decompress copy is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      /* DECOMPRESS 的拷贝没有解析方式与转换位，详细行的三项写 0。 */
      mode_line = 0;
      stencil_line = 0;
      flags_line = 0;
      src_x = plan.copy.src_offset[0];
      src_y = plan.copy.src_offset[1];
      dst_ox = plan.copy.dst_offset[0];
      dst_oy = plan.copy.dst_offset[1];
      width = plan.copy.extent[0];
      height = plan.copy.extent[1];
   } else {
      if (dev->backend == NULL || dev->backend->cmd->cmd_resolve_image == NULL) {
         D3D12_LOG_ONCE("no command resolve image backend",
                        "%s: command list %p: this build has no command "
                        "resolve image backend, the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
         return;
      }
      hr = dev->backend->cmd->cmd_resolve_image(dev, cmdbuf, src->texture.image,
                                           dst->texture.image, &plan.resolve);
      d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend resolve image failed",
                        "%s: command list %p: backend cmd_resolve_image "
                        "returned HRESULT 0x%08lx, the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      mode_line = plan.resolve.mode;
      stencil_line = plan.resolve.stencil_mode;
      flags_line = plan.resolve.flags;
      src_x = plan.resolve.src_offset[0];
      src_y = plan.resolve.src_offset[1];
      dst_ox = plan.resolve.dst_offset[0];
      dst_oy = plan.resolve.dst_offset[1];
      width = plan.resolve.extent[0];
      height = plan.resolve.extent[1];
   }

   d3d12_log_verbose(
      "%s: command list %p: resolved texture %p subresource %u into texture "
      "%p subresource %u: mode 0x%x stencil 0x%x flags 0x%x, src=%d,%d "
      "dst=%d,%d extent=%ux%u",
      entry, hCommandList.pDrvPrivate, (const void *)src, SrcSubresource,
      (const void *)dst, DstSubresource, mode_line, stencil_line, flags_line,
      src_x, src_y, dst_ox, dst_oy, width, height);
}

void APIENTRY
d3d12_cmd_list_resolve_subresource(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HRESOURCE hDstResource,
                                   UINT DstSubresource,
                                   D3D12DDI_HRESOURCE hSrcResource,
                                   UINT SrcSubresource, DXGI_FORMAT Format)
{
   d3d12_cmd_resolve_record("pfnResourceResolveSubresource", hCommandList, hDstResource,
                  DstSubresource, 0, 0, hSrcResource, SrcSubresource, NULL,
                  Format, (uint32_t)D3D12DDI_RESOLVE_MODE_AVERAGE, true, true);
}

void APIENTRY
d3d12_cmd_list_resolve_subresource_region(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDstResource,
   UINT DstSubresource, UINT DstX, UINT DstY, D3D12DDI_HRESOURCE hSrcResource,
   UINT SrcSubresource, D3D12DDI_RECT *pSrcRect, DXGI_FORMAT Format,
   D3D12DDI_RESOLVE_MODE ResolveMode)
{
   d3d12_cmd_resolve_record("pfnResourceResolveSubresourceRegion", hCommandList,
                  hDstResource, DstSubresource, DstX, DstY, hSrcResource,
                  SrcSubresource, pSrcRect, Format, (uint32_t)ResolveMode,
                  false, true);
}
