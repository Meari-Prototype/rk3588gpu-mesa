/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-SFB
 */

/*
 * D3D12 采样器反馈图的描述校验、尺寸换算、子资源拆分与转码兼容性。
 *
 * 本文件只含 static inline 纯函数：不分配内存、不访问设备、不写日志。调用方
 * 把 d3d12_feedback_rules_error 的字段、原值与原因写进自己的拒绝日志；同一原因
 * 只写第一次由调用方负责。这里只依赖 D3D12 DDI 头，不包含 Vulkan 或 PanVK 头。
 *
 * 反馈图的不透明图像编码照 vkd3d-proton：0 级解码区域数按 16 对齐，低 4 位
 * 换成 mip 区域宽高的对数；一个图像纹素是 R32G32_UINT，共 8 字节。D3D 一侧仍
 * 保留配对纹理的宽高、mip 数与数组大小，子资源按 mip + 层 × MipLevels 编号。
 */

#ifndef D3D12_FEEDBACK_RULES_H
#define D3D12_FEEDBACK_RULES_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

/* 校验失败时的字段、原值、原因短语与返回码。err 可以为空。 */
struct d3d12_feedback_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
   HRESULT hr;
};

static inline void
d3d12_feedback_rules_reject(struct d3d12_feedback_rules_error *err,
                            const char *field, unsigned long long value,
                            const char *reason, HRESULT hr)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
      err->hr = hr;
   }
}

/* 只有运行时的两种不透明格式是反馈图。 */
static inline bool
d3d12_feedback_is_format(DXGI_FORMAT fmt)
{
   return fmt == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE ||
          fmt == DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE;
}

/* 反馈图描述的第一个不合格项。收下返回 1，拒绝返回 0。除格式必须属于两种反馈
 * 格式外，判定次序固定为：ResourceType、SampleDesc、Layout、资源标志、mip
 * 区域。普通格式误带 SAMPLER_FEEDBACK 位也在 Format 一项拒绝，不让它落入
 * 普通纹理路径。
 *
 * 反馈图由格式确定，运行时可以不给 SAMPLER_FEEDBACK 位（0x800），这一位带不带
 * 都收。规范的资源属性只按格式与 ALLOW_UNORDERED_ACCESS 定义反馈图："Their
 * format is DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE or
 * DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE." "They are created with
 * the flag D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS."
 * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:225-246]。开发板实测：
 * 系统自带的运行时对两种反馈图交下 Flags=0x98（SIMULTANEOUS_ACCESS、
 * SHADER_RESOURCE、UNORDERED_ACCESS），不带 0x800；这两个附加位在资源标志
 * 一项不拒绝。 */
static inline int
d3d12_feedback_desc_valid(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                          struct d3d12_feedback_rules_error *err)
{
   const D3D12DDI_MIP_REGION_0075 *region;
   unsigned flags;

   if (desc == NULL) {
      d3d12_feedback_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (desc->ResourceType != D3D12DDI_RT_TEXTURE2D) {
      d3d12_feedback_rules_reject(err, "ResourceType", desc->ResourceType,
                                  "a sampler feedback map is a 2D texture",
                                  E_INVALIDARG);
      return 0;
   }
   if (!d3d12_feedback_is_format(desc->Format)) {
      d3d12_feedback_rules_reject(
         err, "Format", desc->Format,
         "is not SAMPLER_FEEDBACK_MIN_MIP_OPAQUE or "
         "SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE",
         E_INVALIDARG);
      return 0;
   }
   if (desc->SampleDesc.Count != 1) {
      d3d12_feedback_rules_reject(err, "SampleDesc.Count",
                                  desc->SampleDesc.Count,
                                  "a sampler feedback map is single-sampled",
                                  E_INVALIDARG);
      return 0;
   }
   if (desc->SampleDesc.Quality != 0) {
      d3d12_feedback_rules_reject(err, "SampleDesc.Quality",
                                  desc->SampleDesc.Quality,
                                  "a sampler feedback map has sample quality 0",
                                  E_INVALIDARG);
      return 0;
   }
   if (desc->Layout != D3D12DDI_TL_UNDEFINED) {
      d3d12_feedback_rules_reject(
         err, "Layout", desc->Layout,
         "a sampler feedback map has texture layout UNKNOWN",
         E_INVALIDARG);
      return 0;
   }

   flags = (unsigned)desc->Flags;
   if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) == 0) {
      d3d12_feedback_rules_reject(
         err, "Flags", flags,
         "a sampler feedback map needs ALLOW_UNORDERED_ACCESS",
         E_INVALIDARG);
      return 0;
   }
   if ((flags & (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                           D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) != 0) {
      d3d12_feedback_rules_reject(
         err, "Flags", flags,
         "a sampler feedback map has no ALLOW_RENDER_TARGET or "
         "ALLOW_DEPTH_STENCIL flag",
         E_INVALIDARG);
      return 0;
   }

   region = &desc->SamplerFeedbackMipRegion;
   if (region->Width < 4) {
      d3d12_feedback_rules_reject(err, "SamplerFeedbackMipRegion.Width",
                                  region->Width,
                                  "mip region width/height is less than 4",
                                  E_INVALIDARG);
      return 0;
   }
   if (region->Height < 4) {
      d3d12_feedback_rules_reject(err, "SamplerFeedbackMipRegion.Height",
                                  region->Height,
                                  "mip region width/height is less than 4",
                                  E_INVALIDARG);
      return 0;
   }
   if (region->Depth > 1) {
      d3d12_feedback_rules_reject(err, "SamplerFeedbackMipRegion.Depth",
                                  region->Depth,
                                  "mip region depth is greater than 1",
                                  E_INVALIDARG);
      return 0;
   }
   if ((region->Width & (region->Width - 1)) != 0) {
      d3d12_feedback_rules_reject(err, "SamplerFeedbackMipRegion.Width",
                                  region->Width,
                                  "mip region width is not a power of two",
                                  E_INVALIDARG);
      return 0;
   }
   if ((region->Height & (region->Height - 1)) != 0) {
      d3d12_feedback_rules_reject(err, "SamplerFeedbackMipRegion.Height",
                                  region->Height,
                                  "mip region height is not a power of two",
                                  E_INVALIDARG);
      return 0;
   }
   if ((uint64_t)region->Width * 2 > desc->Width) {
      d3d12_feedback_rules_reject(
         err, "SamplerFeedbackMipRegion.Width", region->Width,
         "mip region width is larger than half the texture width",
         E_INVALIDARG);
      return 0;
   }
   if ((uint64_t)region->Height * 2 > desc->Height) {
      d3d12_feedback_rules_reject(
         err, "SamplerFeedbackMipRegion.Height", region->Height,
         "mip region height is larger than half the texture height",
         E_INVALIDARG);
      return 0;
   }

   return 1;
}

/* 两份反馈图描述是否相同。拷贝反馈图要求两端是同一份编码：Format、宽高、mip
 * 数、数组大小、采样数与 mip 区域任一不同，私有 R32G32_UINT 图像的填充宽高、
 * 区域对数与层数就不同，不能按一张拷到另一张。取较早的 _0075 版结构（mip 区域
 * 从这一版起带版本号），它在 SamplerFeedbackMipRegion 之前的字段与 _0109 版
 * 逐个相同。 */
static inline bool
d3d12_feedback_desc_equal(const D3D12DDIARG_CREATERESOURCE_0075 *a,
                          const D3D12DDIARG_CREATERESOURCE_0075 *b)
{
   if (a == NULL || b == NULL)
      return false;

   return a->Format == b->Format && a->Width == b->Width &&
          a->Height == b->Height && a->MipLevels == b->MipLevels &&
          a->DepthOrArraySize == b->DepthOrArraySize &&
          a->SampleDesc.Count == b->SampleDesc.Count &&
          a->SampleDesc.Quality == b->SampleDesc.Quality &&
          a->SamplerFeedbackMipRegion.Width ==
             b->SamplerFeedbackMipRegion.Width &&
          a->SamplerFeedbackMipRegion.Height ==
             b->SamplerFeedbackMipRegion.Height &&
          a->SamplerFeedbackMipRegion.Depth ==
             b->SamplerFeedbackMipRegion.Depth;
}

/* 指定 mip 的配对纹理边长；D3D 的尾 mip 最小为 1。 */
static inline uint64_t
d3d12_feedback_mip_dimension(uint64_t size, unsigned mip)
{
   if (mip >= 64)
      size = 0;
   else
      size >>= mip;
   return size != 0 ? size : 1;
}

/* 指定 mip 解码后的区域数：该级配对纹理宽高各除以区域宽高，向上取整。 */
static inline void
d3d12_feedback_decoded_extent(uint64_t w, uint64_t h, unsigned mip,
                              unsigned rw, unsigned rh,
                              uint64_t *dw, uint64_t *dh)
{
   uint64_t mw, mh;

   if (dw == NULL || dh == NULL)
      return;
   if (w == 0 || h == 0 || rw == 0 || rh == 0) {
      *dw = 0;
      *dh = 0;
      return;
   }

   mw = d3d12_feedback_mip_dimension(w, mip);
   mh = d3d12_feedback_mip_dimension(h, mip);
   *dw = mw / rw + (mw % rw != 0);
   *dh = mh / rh + (mh % rh != 0);
}

/* 一趟转码实际覆盖的宽高：反馈图 fb_mip 级的解码尺寸，另一端是纹理时再取它
 * other_mip 级的宽高中较小的一个。MipRegionUsed 单个子资源的两端可以各给
 * 子资源号 [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:509]，两端的级
 * 因此分开传；其余情形两者相同。规范只要求转码纹理 0 级不小于解码尺寸、mip 数
 * 取配对纹理的 mip 数 [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:517-527]；
 * 非 2 的幂时较细的级可以比该级的解码尺寸小（配对宽 100、区域宽 8：第 1 级解码
 * 宽 7，宽 13 的转码纹理第 1 级宽 6），超出的区域不转码，与 vkd3d-proton 的
 * "Cover minimum"相同 [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:19688-19699]。
 * 缓冲一端没有级，取解码尺寸。 */
static inline void
d3d12_feedback_transcode_extent(const D3D12DDIARG_CREATERESOURCE_0109 *fb_desc,
                                unsigned fb_mip,
                                const D3D12DDIARG_CREATERESOURCE_0109 *other_desc,
                                unsigned other_mip, uint64_t *w, uint64_t *h)
{
   uint64_t ow, oh;

   if (w == NULL || h == NULL)
      return;
   if (fb_desc == NULL) {
      *w = 0;
      *h = 0;
      return;
   }
   d3d12_feedback_decoded_extent(fb_desc->Width, fb_desc->Height, fb_mip,
                                 fb_desc->SamplerFeedbackMipRegion.Width,
                                 fb_desc->SamplerFeedbackMipRegion.Height, w,
                                 h);
   if (other_desc == NULL || other_desc->ResourceType == D3D12DDI_RT_BUFFER)
      return;
   ow = d3d12_feedback_mip_dimension(other_desc->Width, other_mip);
   oh = d3d12_feedback_mip_dimension(other_desc->Height, other_mip);
   if (ow < *w)
      *w = ow;
   if (oh < *h)
      *h = oh;
}

/* 私有 R32G32_UINT 图像的填充宽高。区域对数只写低 4 位；若覆盖低位后小于
 * 实际区域数，再加 16。rw、rh 须先经描述校验，是 2 的幂。 */
static inline void
d3d12_feedback_padded_extent(uint64_t w, uint64_t h, unsigned rw, unsigned rh,
                             uint64_t *pw, uint64_t *ph)
{
   uint64_t dw, dh;
   unsigned log_rw = 0, log_rh = 0;
   unsigned value;

   if (pw == NULL || ph == NULL)
      return;
   d3d12_feedback_decoded_extent(w, h, 0, rw, rh, &dw, &dh);
   if (dw == 0 || dh == 0) {
      *pw = 0;
      *ph = 0;
      return;
   }

   for (value = rw; value > 1; value >>= 1)
      log_rw++;
   for (value = rh; value > 1; value >>= 1)
      log_rh++;

   *pw = (dw & ~(uint64_t)15) | log_rw;
   *ph = (dh & ~(uint64_t)15) | log_rh;
   if (*pw < dw)
      *pw += 16;
   if (*ph < dh)
      *ph += 16;
}

/* 子资源拆分的三种结果。ALL 时 mip 与 layer 都写成 UINT_MAX。 */
enum d3d12_feedback_subresource_kind {
   D3D12_FEEDBACK_SUBRESOURCE_INVALID = 0,
   D3D12_FEEDBACK_SUBRESOURCE_ONE = 1,
   D3D12_FEEDBACK_SUBRESOURCE_ALL = 2,
};

static inline enum d3d12_feedback_subresource_kind
d3d12_feedback_subresource(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                           uint32_t sub, unsigned *mip, unsigned *layer)
{
   uint32_t count;

   if (desc == NULL || mip == NULL || layer == NULL)
      return D3D12_FEEDBACK_SUBRESOURCE_INVALID;
   if (sub == UINT32_MAX) {
      *mip = UINT32_MAX;
      *layer = UINT32_MAX;
      return D3D12_FEEDBACK_SUBRESOURCE_ALL;
   }
   if (desc->MipLevels == 0 || desc->DepthOrArraySize == 0)
      return D3D12_FEEDBACK_SUBRESOURCE_INVALID;

   count = (uint32_t)desc->MipLevels * desc->DepthOrArraySize;
   if (sub >= count)
      return D3D12_FEEDBACK_SUBRESOURCE_INVALID;
   *mip = sub % desc->MipLevels;
   *layer = sub / desc->MipLevels;
   return D3D12_FEEDBACK_SUBRESOURCE_ONE;
}

/* 核对一次转码的两端描述、子资源号与源矩形。mode 为 4（编码）时 other 是
 * 源，为 5（解码）时 other 是目的。R8_TYPELESS 只在解码目的收下。 */
static inline int
d3d12_feedback_transcode_valid(const D3D12DDIARG_CREATERESOURCE_0109 *fb_desc,
                               const D3D12DDIARG_CREATERESOURCE_0109 *other_desc,
                               D3D12DDI_RESOLVE_MODE mode,
                               uint32_t sub_fb, uint32_t sub_other,
                               const D3D12DDI_RECT *rect,
                               struct d3d12_feedback_rules_error *err)
{
   uint64_t dw, dh, limit_w, limit_h;
   unsigned expected_mips, fb_mip = 0, other_mip = 0;
   bool fb_all, other_all, decode;

   if (mode != D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073 &&
       mode != D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073) {
      d3d12_feedback_rules_reject(err, "ResolveMode", mode,
                                  "is not sampler feedback encode or decode",
                                  E_INVALIDARG);
      return 0;
   }
   decode = mode == D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   if (!d3d12_feedback_desc_valid(fb_desc, err))
      return 0;
   if (other_desc == NULL) {
      d3d12_feedback_rules_reject(err, "other_desc", 0, "is NULL",
                                  E_INVALIDARG);
      return 0;
   }

   d3d12_feedback_decoded_extent(fb_desc->Width, fb_desc->Height, 0,
                                 fb_desc->SamplerFeedbackMipRegion.Width,
                                 fb_desc->SamplerFeedbackMipRegion.Height,
                                 &dw, &dh);

   if (other_desc->ResourceType == D3D12DDI_RT_BUFFER) {
      if (fb_desc->Format != DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE) {
         d3d12_feedback_rules_reject(
            err, "Format", fb_desc->Format,
            "only MIN_MIP feedback can be transcoded with a buffer",
            E_INVALIDARG);
         return 0;
      }
      if (fb_desc->DepthOrArraySize != 1) {
         d3d12_feedback_rules_reject(
            err, "DepthOrArraySize", fb_desc->DepthOrArraySize,
            "only single-layer MIN_MIP feedback can be transcoded with a buffer",
            E_INVALIDARG);
         return 0;
      }
      if (other_desc->Format != DXGI_FORMAT_UNKNOWN) {
         d3d12_feedback_rules_reject(err, "Format", other_desc->Format,
                                     "a transcode buffer has format UNKNOWN",
                                     E_INVALIDARG);
         return 0;
      }
      if (other_desc->SampleDesc.Count != 1) {
         d3d12_feedback_rules_reject(err, "SampleDesc.Count",
                                     other_desc->SampleDesc.Count,
                                     "a transcode buffer is single-sampled",
                                     E_INVALIDARG);
         return 0;
      }
      if (other_desc->SampleDesc.Quality != 0) {
         d3d12_feedback_rules_reject(err, "SampleDesc.Quality",
                                     other_desc->SampleDesc.Quality,
                                     "a transcode buffer has sample quality 0",
                                     E_INVALIDARG);
         return 0;
      }
      if (other_desc->Width < dw * dh) {
         d3d12_feedback_rules_reject(err, "Width", other_desc->Width,
                                     "buffer byte size is smaller than the "
                                     "decoded feedback texel count",
                                     E_INVALIDARG);
         return 0;
      }
   } else {
      if (other_desc->ResourceType != D3D12DDI_RT_TEXTURE2D) {
         d3d12_feedback_rules_reject(
            err, "ResourceType", other_desc->ResourceType,
            "the non-opaque transcode resource is a 2D texture or a buffer",
            E_INVALIDARG);
         return 0;
      }
      if (other_desc->Format != DXGI_FORMAT_R8_UINT &&
          !(decode && other_desc->Format == DXGI_FORMAT_R8_TYPELESS)) {
         d3d12_feedback_rules_reject(
            err, "Format", other_desc->Format,
            "the non-opaque transcode texture is R8_UINT, or R8_TYPELESS "
            "when it is the decode destination",
            E_INVALIDARG);
         return 0;
      }
      if (other_desc->Width < dw) {
         d3d12_feedback_rules_reject(
            err, "Width", other_desc->Width,
            "is smaller than the decoded feedback width", E_INVALIDARG);
         return 0;
      }
      if (other_desc->Height < dh) {
         d3d12_feedback_rules_reject(
            err, "Height", other_desc->Height,
            "is smaller than the decoded feedback height", E_INVALIDARG);
         return 0;
      }
      if (other_desc->DepthOrArraySize != fb_desc->DepthOrArraySize) {
         d3d12_feedback_rules_reject(
            err, "DepthOrArraySize", other_desc->DepthOrArraySize,
            "the transcode texture and feedback map have different array sizes",
            E_INVALIDARG);
         return 0;
      }
      expected_mips =
         fb_desc->Format == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE
            ? 1
            : fb_desc->MipLevels;
      if (other_desc->MipLevels != expected_mips) {
         d3d12_feedback_rules_reject(
            err, "MipLevels", other_desc->MipLevels,
            fb_desc->Format == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE
               ? "a MIN_MIP transcode texture has 1 mip level"
               : "a MIP_REGION_USED transcode texture has the paired mip count",
            E_INVALIDARG);
         return 0;
      }
      if (other_desc->SampleDesc.Count != 1) {
         d3d12_feedback_rules_reject(err, "SampleDesc.Count",
                                     other_desc->SampleDesc.Count,
                                     "a transcode texture is single-sampled",
                                     E_INVALIDARG);
         return 0;
      }
      if (other_desc->SampleDesc.Quality != 0) {
         d3d12_feedback_rules_reject(err, "SampleDesc.Quality",
                                     other_desc->SampleDesc.Quality,
                                     "a transcode texture has sample quality 0",
                                     E_INVALIDARG);
         return 0;
      }
   }

   /* “全部”与子矩形不能同时用；一端为全部而另一端为单个子资源也不收。 */
   fb_all = sub_fb == UINT32_MAX;
   other_all = sub_other == UINT32_MAX;
   if (fb_all != other_all) {
      d3d12_feedback_rules_reject(
         err, "Subresources", sub_fb,
         "source and destination must both select one subresource or both "
         "select all subresources",
         E_INVALIDARG);
      return 0;
   }
   if (fb_all && rect != NULL) {
      d3d12_feedback_rules_reject(
         err, "pSrcRect", 1,
         "a sub-rectangle cannot be used when both subresource indices are "
         "UINT_MAX",
         E_INVALIDARG);
      return 0;
   }

   if (!fb_all) {
      if (other_desc->ResourceType == D3D12DDI_RT_BUFFER) {
         if (sub_fb != 0 || sub_other != 0) {
            d3d12_feedback_rules_reject(
               err, "Subresources", sub_fb,
               "a single-layer MIN_MIP buffer transcode uses subresource 0",
               E_INVALIDARG);
            return 0;
         }
      } else if (fb_desc->Format ==
                 DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE) {
         if (sub_fb >= fb_desc->DepthOrArraySize || sub_fb != sub_other) {
            d3d12_feedback_rules_reject(
               err, "Subresources", sub_fb,
               "a MIN_MIP transcode uses the same array layer on both sides",
               E_INVALIDARG);
            return 0;
         }
      } else {
         uint32_t count = (uint32_t)fb_desc->MipLevels *
                          fb_desc->DepthOrArraySize;
         if (sub_fb >= count || sub_other >= count) {
            d3d12_feedback_rules_reject(err, "Subresources", sub_fb,
                                        "transcode subresource is out of bounds",
                                        E_INVALIDARG);
            return 0;
         }
         /* 两端可以给不同的子资源号：规范让两端各给子资源号
          * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:509]，运行时也不
          * 要求相同；vkd3d-proton 同样收下并按各自的级与层转码
          * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:19366-19367、19580]。 */
         fb_mip = sub_fb % fb_desc->MipLevels;
         other_mip = sub_other % other_desc->MipLevels;
      }
   }

   if (rect != NULL) {
      if (rect->left < 0 || rect->top < 0 || rect->right <= rect->left ||
          rect->bottom <= rect->top) {
         d3d12_feedback_rules_reject(err, "pSrcRect", 0,
                                     "transcode source rectangle is empty or "
                                     "has a negative coordinate",
                                     E_INVALIDARG);
         return 0;
      }
      /* 源矩形是源一端的坐标，只按源一端那一级限制：解码的源是反馈图
       * fb_mip 级的解码尺寸，编码的源是另一端 other_mip 级的尺寸（缓冲没有
       * 级，取解码尺寸）。目的一端由计划里目的坐标加矩形宽高的核对保证，
       * 规范定义源、目的矩形同样大小
       * [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:505]。 */
      if (decode) {
         d3d12_feedback_decoded_extent(
            fb_desc->Width, fb_desc->Height, fb_mip,
            fb_desc->SamplerFeedbackMipRegion.Width,
            fb_desc->SamplerFeedbackMipRegion.Height, &limit_w, &limit_h);
      } else if (other_desc->ResourceType == D3D12DDI_RT_BUFFER) {
         limit_w = dw;
         limit_h = dh;
      } else {
         limit_w = d3d12_feedback_mip_dimension(other_desc->Width, other_mip);
         limit_h = d3d12_feedback_mip_dimension(other_desc->Height, other_mip);
      }
      if ((uint64_t)rect->right > limit_w) {
         d3d12_feedback_rules_reject(err, "pSrcRect.right", rect->right,
                                     "transcode source rectangle exceeds the "
                                     "source mip width",
                                     E_INVALIDARG);
         return 0;
      }
      if ((uint64_t)rect->bottom > limit_h) {
         d3d12_feedback_rules_reject(err, "pSrcRect.bottom", rect->bottom,
                                     "transcode source rectangle exceeds the "
                                     "source mip height",
                                     E_INVALIDARG);
         return 0;
      }
   }

   return 1;
}

#endif /* D3D12_FEEDBACK_RULES_H */
