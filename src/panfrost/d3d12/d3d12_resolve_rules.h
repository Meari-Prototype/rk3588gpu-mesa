/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-RT-RSLV
 */

/*
 * 解析的换算与拒绝（模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/）。
 *
 * ResolveSubresource 与 ResolveSubresourceRegion 两个解析入口
 * [SDK: um/d3d12umddi.h] 与 Blt 的解析分路
 * （d3d12_present_rules.h 的拷贝、blit 与解析三条路）共用的换算。本文件是
 * header-only 的纯函数：把一次解析的请求（两端的资源描述与子资源下标、目的
 * 坐标、源矩形、Format 与解析方式）判成三条路之一——经后端
 * cmd_resolve_image 的解析、DECOMPRESS 的非原地图像拷贝、DECOMPRESS 的原地
 * （什么也不录）——并给出后端要的区域结构，或给出一个拒绝原因。函数不分配
 * 内存、不写日志、不加锁、不访问设备；拒绝原因的日志与"只写第一次"由入口
 * 负责（拿 d3d12_resolve_error_name 的串当键与日志里的原因短语）。
 *
 * ResolveSubresource 等于"整个子资源、目的 (0,0)、方式 AVERAGE"的
 * ResolveSubresourceRegion，请求里用 whole 标出，此时要求两端子资源尺寸相同
 * [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/nf-d3d12-id3d12graphicscommandlist-resolvesubresource.md:91]。
 * 语义按 API 页：
 * - 两端必须是二维纹理；源矩形为空表示整个源子资源
 *   [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/nf-d3d12-id3d12graphicscommandlist1-resolvesubresourceregion.md:111]。
 * - 目的须单采样，除非 DECOMPRESS——此时两端采样数相同
 *   [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/nf-d3d12-id3d12graphicscommandlist1-resolvesubresourceregion.md:63、129]。
 * - DECOMPRESS 在源与目的是同一资源对象、同一子资源、源矩形起点等于目的坐标
 *   时原地解压，什么也不做；否则按图像拷贝
 *   [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/nf-d3d12-id3d12graphicscommandlist1-resolvesubresourceregion.md:129；参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:19884-19896；
 *   参考: ext-src/DirectX-Specs/d3d/D3D12AsyncCommands.md:777-821]。
 * - MIN 与 MAX 可用于任何渲染目标或深度模板格式；AVERAGE 只能用于非整数
 *   渲染目标格式（含深度面），不能用于整数格式（含模板面）
 *   [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/ne-d3d12-d3d12_resolve_mode.md:63-71]。
 *
 * 采样器反馈的两种方式（ENCODE/DECODE_SAMPLER_FEEDBACK_0073）走内部计算着色器
 * 转码：方式 4 的反馈图是目的，方式 5 的反馈图是源，另一端是同尺寸的 R8_UINT
 * 纹理或（MinMip 单层时）缓冲。两端描述、子资源与源矩形的核对交给
 * d3d12_feedback_transcode_valid，本文件只按它给的约束排出派发次数与每一趟
 * 的层、级。矩形与目的坐标在解码坐标系里，UINT_MAX 表示整个资源且不能与矩形
 * 同时用 [参考: ext-src/DirectX-Specs/d3d/SamplerFeedback.md:502-512]。
 *
 * 本驱动的转码着色器以存储图像读写不透明一端（d3d12_internal_shader.h 的
 * sampler feedback 六份），因此另一端的 R8_UINT 纹理还必须带
 * ALLOW_UNORDERED_ACCESS；规范把这一端的 flags 交给应用决定
 * [参考: 同上:529-532]，vkd3d-proton 的转码改用采样图像与颜色附件、不要求这一位
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:19113-19121、19347-19349]。
 * 反馈图本身由 d3d12_feedback_desc_valid 要求 ALLOW_UNORDERED_ACCESS。缓冲一端
 * 按它的 GPU 地址读写，不建视图。
 *
 * 格式的四条规则（本文件定下）：
 * 1. Format 不得为 DXGI_FORMAT_UNKNOWN，不得是无类型母格式
 *    （d3d12_format_typeless）。
 * 2. 格式族：Format、源资源格式、目的资源格式三者在同一个族
 *    （d3d12_format_family 的 id 相同）；Format 不属于任何族（id 为
 *    D3D12_FORMAT_FAMILY_NONE）时三者必须是同一个值。这一条比 API 页的三种
 *    格式情形宽（两端有类型而格式不同但同族时也收下），理由：解析在两端图像
 *    各自的格式下进行，同族格式的位布局相同，结果只差 sRGB 换算一项，由
 *    第 3 条处理。
 * 3. sRGB：后端的解析只能表达"两端都按线性格式解析"一个方向
 *    （D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION）。源图像格式
 *    （d3d12_format_resource_pipe，按源的深度模板标志）是 sRGB 而 Format 不是
 *    时置该位；Format 是 sRGB 而源图像格式不是时仍然解析并置 linear_srgb，
 *    结果按线性空间平均。无类型资源的图像取族内代表（例如
 *    R8G8B8A8_TYPELESS 的图像是 R8G8B8A8_UNORM）。[推断] 后端的解析不处理
 *    ENABLE_TRANSFER_FUNCTION 一位，Format 是 sRGB 时结果与 API 语义的差别
 *    只在边缘像素的混合值，本驱动接受这一项差别。
 * 4. 整数与模板不取平均：方式是 AVERAGE 且（平面是模板，或
 *    util_format_is_pure_integer（Format）为真）时拒绝。
 *
 * 子资源下标按 Subresource = mip + 层 × MipLevels + 平面 × MipLevels × 层数
 * 拆（d3d12_tcopy_subresource_plan），平面 1 是带模板深度格式的模板平面。转码
 * 的子资源按同一公式拆；MIN_MIP 的转码资源只有 1 级 mip，两端的子资源号就是
 * 层号（d3d12_feedback_transcode_valid 按此核对），MipRegionUsed 的级与层按
 * 反馈图的 MipLevels 拆。
 * 尺寸、偏移与区间按 64 位算，覆盖回绕。路径的分派与 DECOMPRESS 的原地判定
 * 照 vkd3d-proton 的 d3d12_command_list_ResolveSubresourceRegion 与
 * d3d12_command_list_select_resolve_path
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:19773-19941、11975-12110]。
 */

#ifndef D3D12_RESOLVE_RULES_H
#define D3D12_RESOLVE_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_draw_types.h"
#include "d3d12_feedback_rules.h"
#include "d3d12_format.h"
#include "d3d12_tcopy_rules.h"

#include "util/format/u_format.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一条解析请求走哪条路。 */
enum d3d12_resolve_path {
   D3D12_RESOLVE_PATH_RESOLVE = 1,  /* 经后端 cmd_resolve_image */
   D3D12_RESOLVE_PATH_COPY = 2,     /* DECOMPRESS 的非原地一路：经 cmd_copy_image */
   D3D12_RESOLVE_PATH_NOTHING = 3,  /* DECOMPRESS 原地：什么也不录 */
   D3D12_RESOLVE_PATH_FEEDBACK = 4, /* 采样器反馈转码：经内部计算着色器 */
};

/* 解析请求的拒绝与成功。调用方按类别写原因（d3d12_resolve_error_name 的串），
 * 不把本枚举直接交给运行时。 */
enum d3d12_resolve_error {
   D3D12_RESOLVE_OK = 0,
   D3D12_RESOLVE_ERR_MODE,
   D3D12_RESOLVE_ERR_FEEDBACK,   /* 转码的核对不通过，字段与原因见 plan.feedback_error */
   D3D12_RESOLVE_ERR_DIMENSION,
   D3D12_RESOLVE_ERR_SUBRESOURCE,
   D3D12_RESOLVE_ERR_PLANE,
   D3D12_RESOLVE_ERR_SAMPLES,
   D3D12_RESOLVE_ERR_FORMAT,
   D3D12_RESOLVE_ERR_FORMAT_FAMILY,
   D3D12_RESOLVE_ERR_INTEGER_AVERAGE,
   D3D12_RESOLVE_ERR_SRC_RECT,
   D3D12_RESOLVE_ERR_EXTENT,
   D3D12_RESOLVE_ERR_DST_RANGE,
};

/* 一次解析的请求：两个入口与 Blt 的解析分路填好交下来。src_rect 为空表示
 * 整个源子资源；whole 为真表示 ResolveSubresource 一路（两端子资源尺寸须
 * 相同）；mode 是 D3D12DDI_RESOLVE_MODE 的原值。 */
struct d3d12_resolve_request {
   const D3D12DDIARG_CREATERESOURCE_0109 *src;
   uint32_t src_subresource;
   const D3D12DDIARG_CREATERESOURCE_0109 *dst;
   uint32_t dst_subresource;
   bool same_resource;            /* 源与目的是同一个资源对象 */
   uint32_t dst_x;
   uint32_t dst_y;
   const D3D12DDI_RECT *src_rect; /* NULL 表示整个源子资源 */
   DXGI_FORMAT format;
   uint32_t mode;                 /* D3D12DDI_RESOLVE_MODE 的原值 */
   bool whole;                    /* ResolveSubresource：两端子资源尺寸须相同 */
};

/* 一次采样器反馈转码的计划；path 为 FEEDBACK 时有效。
 *
 * - decode：方式 5 时反馈图是源、另一端是目的；方式 4 时反馈图是目的。
 * - min_mip：反馈图是 MIN_MIP_OPAQUE（只有 0 级的区域值，每个纹素存最小 mip）。
 * - buffer：另一端是缓冲（MIN_MIP 的数组大小 1 才收）。
 * - all：两端子资源都是 UINT_MAX，整个资源一起转码。
 * - layer、mip：单个子资源时的层与级；all 时这两项不用，派发循环按层与级展开。
 *   MIN_MIP 与缓冲的子资源号就是层号，级为 0；MipRegionUsed 的级与层按反馈图
 *   的 MipLevels 拆。
 * - other_layer、other_mip：单个子资源时另一端的层与级。MipRegionUsed 的两端
 *   可以给不同的子资源号，另一端按它自己的子资源号与 MipLevels 拆；其余情形与
 *   layer、mip 相同（缓冲一端为 0）。all 时不用。
 * - passes：派发次数。MIN_MIP 每一层一趟，MipRegionUsed 每一层的每一级一趟
 * 。
 * - width、height：有矩形时的宽高；没有矩形时是首趟的解码尺寸（all 时后续各
 *   级按 d3d12_feedback_decoded_extent 另算）。
 * - src_x、src_y：源矩形在解码坐标系里的起点；dst_x、dst_y 是目的坐标，两者
 *   都按纹素计。
 */
struct d3d12_resolve_feedback {
   bool decode;
   bool min_mip;
   bool buffer;
   bool all;
   bool has_rect;
   unsigned mip_levels;
   unsigned layers;
   unsigned layer;
   unsigned mip;
   unsigned other_layer;
   unsigned other_mip;
   unsigned passes;
   int32_t src_x;
   int32_t src_y;
   int32_t dst_x;
   int32_t dst_y;
   uint32_t width;
   uint32_t height;
};

/* 一次解析的计划。path 为 RESOLVE 时 resolve 有效，为 COPY 时 copy 有效，
 * 为 FEEDBACK 时 feedback 有效，为 NOTHING 时都不看；linear_srgb 只在 RESOLVE
 * 一路有意义（文件头"格式的四条规则"第 3 条）。feedback_error 在 err 为
 * FEEDBACK 或该一路的目的区间不通过时填好，入口拿它的字段与原因写日志。 */
struct d3d12_resolve_plan {
   enum d3d12_resolve_path path;
   struct d3d12_draw_image_resolve resolve; /* path 为 RESOLVE 时有效 */
   struct d3d12_draw_image_copy copy;       /* path 为 COPY 时有效 */
   struct d3d12_resolve_feedback feedback;  /* path 为 FEEDBACK 时有效 */
   struct d3d12_feedback_rules_error feedback_error; /* 转码拒绝的第一项 */
   bool linear_srgb;                        /* Format 是 sRGB 而源图像格式不是 */
};

/* 拒绝原因的短句：入口拿它当"只写第一次"的键与日志里的原因短语。表外的值
 * 回 "unknown"。 */
static inline const char *
d3d12_resolve_error_name(enum d3d12_resolve_error err)
{
   switch (err) {
   case D3D12_RESOLVE_OK:
      return "ok";
   case D3D12_RESOLVE_ERR_MODE:
      return "resolve mode out of range";
   case D3D12_RESOLVE_ERR_FEEDBACK:
      return "sampler feedback transcode";
   case D3D12_RESOLVE_ERR_DIMENSION:
      return "resolve dimension";
   case D3D12_RESOLVE_ERR_SUBRESOURCE:
      return "resolve subresource";
   case D3D12_RESOLVE_ERR_PLANE:
      return "resolve plane mismatch";
   case D3D12_RESOLVE_ERR_SAMPLES:
      return "resolve sample count";
   case D3D12_RESOLVE_ERR_FORMAT:
      return "resolve format";
   case D3D12_RESOLVE_ERR_FORMAT_FAMILY:
      return "resolve format family";
   case D3D12_RESOLVE_ERR_INTEGER_AVERAGE:
      return "resolve integer average";
   case D3D12_RESOLVE_ERR_SRC_RECT:
      return "resolve source rect";
   case D3D12_RESOLVE_ERR_EXTENT:
      return "resolve extent mismatch";
   case D3D12_RESOLVE_ERR_DST_RANGE:
      return "resolve destination range";
   default:
      return "unknown";
   }
}

/* D3D12DDI_RESOLVE_MODE 换成后端的 D3D12_DRAW_RESOLVE_MODE_*（取值与
 * VkResolveModeFlagBits 相等）。方式 0（DECOMPRESS）在上面已分流为拷贝或
 * 原地，走不到本函数；表外的值同样返回 NONE，不交给后端。 */
static inline uint32_t
d3d12_resolve_mode_backend(uint32_t mode)
{
   switch (mode) {
   case D3D12DDI_RESOLVE_MODE_MIN:
      return D3D12_DRAW_RESOLVE_MODE_MIN;
   case D3D12DDI_RESOLVE_MODE_MAX:
      return D3D12_DRAW_RESOLVE_MODE_MAX;
   case D3D12DDI_RESOLVE_MODE_AVERAGE:
      return D3D12_DRAW_RESOLVE_MODE_AVERAGE;
   default:
      return D3D12_DRAW_RESOLVE_MODE_NONE;
   }
}

/* 采样器反馈转码的计划。req 的两端描述、子资源、矩形与目的坐标都已填好；
 * 判定按下面的次序进行，失败时把第一项不合格的字段、原值与原因写进
 * out->feedback_error（同原因的日志由入口按它写）：
 * 1. d3d12_feedback_transcode_valid：方式 4/5、不透明一端是反馈图、两端的
 *    格式、尺寸、mip 数、层数、子资源、矩形。
 * 2. 另一端是纹理时带 ALLOW_UNORDERED_ACCESS（文件头"采样器反馈"一段）。
 * 3. 反馈图的 MipLevels 与 DepthOrArraySize 不为 0。
 * 4. 子资源：UINT_MAX 表示整个资源；否则 MIN_MIP 与缓冲的子资源号是层号、
 *    级为 0，MipRegionUsed 两端各按自己的子资源号与 MipLevels 拆出级与层。
 * 5. 目的范围：目的坐标加本趟宽高（矩形，或 d3d12_feedback_transcode_extent
 *    给的覆盖尺寸：反馈图那一级的解码尺寸与另一端那一级尺寸的较小者）落在目的
 *    一端之内：编码时是反馈图那一级的解码尺寸，解码到纹理时是纹理那一级的尺寸，
 *    解码到缓冲时是解码尺寸，按 64 位算，按越界的那一维写 DstX 或 DstY。源矩形
 *    已由第 1 步按源一端那一级限制。
 *    vkd3d-proton 在没有矩形时从目的宽高减去目的坐标后再取较小者；本驱动按
 *    越界拒绝，见 design.md"与 vkd3d-proton 的不同"。
 * 6. 排派发次数：MIN_MIP 每一层一趟，MipRegionUsed 每层每级一趟。
 */
static inline enum d3d12_resolve_error
d3d12_resolve_feedback_plan_make(const struct d3d12_resolve_request *req,
                                 struct d3d12_resolve_plan *out)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *fb_desc;
   const D3D12DDIARG_CREATERESOURCE_0109 *other_desc;
   struct d3d12_resolve_feedback *feedback = &out->feedback;
   D3D12DDI_RESOLVE_MODE mode = (D3D12DDI_RESOLVE_MODE)req->mode;
   uint32_t fb_sub, other_sub;
   uint64_t dw, dh, cw = 0, ch = 0;
   unsigned flags;
   unsigned mip, region_width, region_height;
   bool decode, min_mip, buffer, all;

   decode = mode == D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   fb_desc = decode ? req->src : req->dst;
   other_desc = decode ? req->dst : req->src;
   fb_sub = decode ? req->src_subresource : req->dst_subresource;
   other_sub = decode ? req->dst_subresource : req->src_subresource;

   if (!d3d12_feedback_transcode_valid(fb_desc, other_desc, mode, fb_sub,
                                       other_sub, req->src_rect,
                                       &out->feedback_error))
      return D3D12_RESOLVE_ERR_FEEDBACK;

   /* 本驱动经计算着色器的存储视图转码，另一端的纹理要能建存储视图。缓冲一端
    * 按 GPU 地址读写，没有这一项要求。 */
   flags = (unsigned)other_desc->Flags;
   if (other_desc->ResourceType != D3D12DDI_RT_BUFFER &&
       (flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) == 0) {
      d3d12_feedback_rules_reject(
         &out->feedback_error, "Flags", flags,
         "the non-opaque transcode texture is read and written as a storage "
         "image and needs ALLOW_UNORDERED_ACCESS",
         E_INVALIDARG);
      return D3D12_RESOLVE_ERR_FEEDBACK;
   }
   if (fb_desc->MipLevels == 0) {
      d3d12_feedback_rules_reject(&out->feedback_error, "MipLevels", 0,
                                  "the feedback map has 0 mip levels",
                                  E_INVALIDARG);
      return D3D12_RESOLVE_ERR_FEEDBACK;
   }
   if (fb_desc->DepthOrArraySize == 0) {
      d3d12_feedback_rules_reject(&out->feedback_error, "DepthOrArraySize", 0,
                                  "the feedback map has 0 array layers",
                                  E_INVALIDARG);
      return D3D12_RESOLVE_ERR_FEEDBACK;
   }

   min_mip =
      fb_desc->Format == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE;
   buffer = other_desc->ResourceType == D3D12DDI_RT_BUFFER;
   all = fb_sub == UINT32_MAX;
   region_width = fb_desc->SamplerFeedbackMipRegion.Width;
   region_height = fb_desc->SamplerFeedbackMipRegion.Height;

   feedback->decode = decode;
   feedback->min_mip = min_mip;
   feedback->buffer = buffer;
   feedback->all = all;
   feedback->mip_levels = fb_desc->MipLevels;
   feedback->layers = fb_desc->DepthOrArraySize;
   feedback->has_rect = req->src_rect != NULL;
   feedback->dst_x = (int32_t)req->dst_x;
   feedback->dst_y = (int32_t)req->dst_y;
   if (feedback->has_rect) {
      feedback->src_x = req->src_rect->left;
      feedback->src_y = req->src_rect->top;
      feedback->width = (uint32_t)(req->src_rect->right -
                                   req->src_rect->left);
      feedback->height = (uint32_t)(req->src_rect->bottom -
                                    req->src_rect->top);
   }

   if (!all) {
      if (min_mip || buffer) {
         feedback->mip = 0;
         feedback->layer = buffer ? 0 : fb_sub;
         feedback->other_mip = 0;
         feedback->other_layer = feedback->layer;
      } else {
         feedback->mip = fb_sub % fb_desc->MipLevels;
         feedback->layer = fb_sub / fb_desc->MipLevels;
         feedback->other_mip = other_sub % other_desc->MipLevels;
         feedback->other_layer = other_sub / other_desc->MipLevels;
      }
      mip = feedback->mip;
      d3d12_feedback_transcode_extent(fb_desc, mip, other_desc,
                                      feedback->other_mip, &cw, &ch);
      if (!feedback->has_rect) {
         feedback->width = (uint32_t)cw;
         feedback->height = (uint32_t)ch;
      }
      /* 目的一端的范围：编码写反馈图，按它那一级的解码尺寸；解码写转码纹理，
       * 按纹理 other_mip 那一级的尺寸；解码写缓冲，按解码尺寸（缓冲没有级，
       * 覆盖尺寸就是解码尺寸）。本趟宽高（矩形，或没有矩形时的覆盖尺寸）
       * 已不超过源一端，这里再保证目的坐标加宽高不超过目的一端。 */
      if (decode && !buffer) {
         dw = d3d12_feedback_mip_dimension(other_desc->Width,
                                           feedback->other_mip);
         dh = d3d12_feedback_mip_dimension(other_desc->Height,
                                           feedback->other_mip);
      } else if (decode) {
         dw = cw;
         dh = ch;
      } else {
         d3d12_feedback_decoded_extent(fb_desc->Width, fb_desc->Height, mip,
                                       region_width, region_height, &dw, &dh);
      }
      if ((uint64_t)req->dst_x + feedback->width > dw) {
         d3d12_feedback_rules_reject(
            &out->feedback_error, "DstX", req->dst_x,
            "the destination x coordinate plus the transcode width exceeds "
            "the destination mip width",
            E_INVALIDARG);
         return D3D12_RESOLVE_ERR_DST_RANGE;
      }
      if ((uint64_t)req->dst_y + feedback->height > dh) {
         d3d12_feedback_rules_reject(
            &out->feedback_error, "DstY", req->dst_y,
            "the destination y coordinate plus the transcode height exceeds "
            "the destination mip height",
            E_INVALIDARG);
         return D3D12_RESOLVE_ERR_DST_RANGE;
      }
      feedback->passes = 1;
   } else {
      /* 整个资源：目的坐标必须为 0，每一级的解码尺寸都要容得下。 */
      feedback->passes = min_mip ? fb_desc->DepthOrArraySize
                                 : (unsigned)fb_desc->DepthOrArraySize *
                                      fb_desc->MipLevels;
      for (mip = 0; mip < (min_mip ? 1u : fb_desc->MipLevels); mip++) {
         d3d12_feedback_decoded_extent(fb_desc->Width, fb_desc->Height, mip,
                                       region_width, region_height, &dw, &dh);
         if ((uint64_t)req->dst_x + dw > dw) {
            d3d12_feedback_rules_reject(
               &out->feedback_error, "DstX", req->dst_x,
               "a whole-resource transcode needs destination x coordinate 0, "
               "the decoded mip width is the transcode width",
               E_INVALIDARG);
            return D3D12_RESOLVE_ERR_DST_RANGE;
         }
         if ((uint64_t)req->dst_y + dh > dh) {
            d3d12_feedback_rules_reject(
               &out->feedback_error, "DstY", req->dst_y,
               "a whole-resource transcode needs destination y coordinate 0, "
               "the decoded mip height is the transcode height",
               E_INVALIDARG);
            return D3D12_RESOLVE_ERR_DST_RANGE;
         }
      }
      d3d12_feedback_transcode_extent(fb_desc, 0, other_desc, 0, &cw, &ch);
      feedback->width = (uint32_t)cw;
      feedback->height = (uint32_t)ch;
   }

   out->path = D3D12_RESOLVE_PATH_FEEDBACK;
   return D3D12_RESOLVE_OK;
}

/* 一次解析的计划。核对按下面的次序进行（单测的期望依赖这个次序），任一步
 * 失败立即回该错误，*out 只保证已被 memset 为 0：
 * 1. 方式：大于 5 的方式拒绝；4、5 交给 d3d12_resolve_feedback_plan_make，
 *    它的拒绝返回 FEEDBACK（字段与原因在 out->feedback_error）。
 * 2. 两端必须是二维纹理。
 * 3. 两端子资源下标各自拆开（d3d12_tcopy_subresource_plan），越界或描述的
 *    mip 级数、层数、平面数为 0 拒绝。
 * 4. 两端平面（aspect）不同拒绝。
 * 5. 采样数：DECOMPRESS 要求两端相等；其余方式要求源至少 2、目的为 1
 *    （文件头引的 API 页：目的须单采样，除非 DECOMPRESS）。
 * 6. Format：不为 UNKNOWN、不是无类型母格式。
 * 7. 格式族（文件头"格式的四条规则"第 2 条）。
 * 8. AVERAGE 的整数与模板拒绝（第 4 条）。
 * 9. 源矩形：为空表示整个源子资源；负坐标、空矩形或越出源 mip 拒绝。
 * 10. whole 一路要求两端子资源尺寸相同。
 * 11. 目的区域（目的坐标加大小）落在目的 mip 之内，按 64 位算。
 * 12. 分派路径并填区域（文件头"语义按 API 页"的 DECOMPRESS 一条）。 */
static inline enum d3d12_resolve_error
d3d12_resolve_plan_make(const struct d3d12_resolve_request *req,
                        struct d3d12_resolve_plan *out)
{
   unsigned src_mip, src_layer, dst_mip, dst_layer;
   uint32_t src_ext[3], dst_ext[3];
   uint32_t src_aspects, dst_aspects;
   uint32_t src_x, src_y, width, height;
   uint32_t mode_backend;
   struct d3d12_draw_image_resolve *resolve;
   struct d3d12_draw_image_copy *copy;

   memset(out, 0, sizeof(*out));

   /* 方式：大于 5 的方式拒绝；采样器反馈的两种方式先走转码一路，不按普通
    * 解析的维度与采样数规则核对。 */
   if (req->mode > D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073)
      return D3D12_RESOLVE_ERR_MODE;
   if (req->mode == D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073 ||
       req->mode == D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073)
      return d3d12_resolve_feedback_plan_make(req, out);

   /* D3D12 的解析只对二维纹理。 */
   if (req->src->ResourceType != D3D12DDI_RT_TEXTURE2D ||
       req->dst->ResourceType != D3D12DDI_RT_TEXTURE2D)
      return D3D12_RESOLVE_ERR_DIMENSION;

   if (d3d12_tcopy_subresource_plan(req->src, req->src_subresource, &src_mip,
                                    &src_layer, src_ext, &src_aspects) !=
       D3D12_TCOPY_OK ||
       d3d12_tcopy_subresource_plan(req->dst, req->dst_subresource, &dst_mip,
                                    &dst_layer, dst_ext, &dst_aspects) !=
       D3D12_TCOPY_OK)
      return D3D12_RESOLVE_ERR_SUBRESOURCE;

   if (src_aspects != dst_aspects)
      return D3D12_RESOLVE_ERR_PLANE;

   /* 采样数：DECOMPRESS 在多采样之间解压，两端须相等；其余方式把多采样
    * 源缩成单采样目的。 */
   if (req->mode == D3D12DDI_RESOLVE_MODE_DECOMPRESS) {
      if (req->src->SampleDesc.Count != req->dst->SampleDesc.Count)
         return D3D12_RESOLVE_ERR_SAMPLES;
   } else {
      if (req->src->SampleDesc.Count < 2 || req->dst->SampleDesc.Count != 1)
         return D3D12_RESOLVE_ERR_SAMPLES;
   }

   /* Format 本身须是有类型的具体格式。 */
   if (req->format == DXGI_FORMAT_UNKNOWN ||
       d3d12_format_typeless(req->format))
      return D3D12_RESOLVE_ERR_FORMAT;

   /* 格式族（文件头第 2 条）：Format 属于一个族时三者同族；Format 不属于
    * 任何族时三者必须是同一个值。 */
   {
      struct d3d12_format_family_info format_family, src_family, dst_family;

      d3d12_format_family(req->format, &format_family);
      d3d12_format_family(req->src->Format, &src_family);
      d3d12_format_family(req->dst->Format, &dst_family);
      if (format_family.id == D3D12_FORMAT_FAMILY_NONE) {
         if (req->format != req->src->Format ||
             req->format != req->dst->Format)
            return D3D12_RESOLVE_ERR_FORMAT_FAMILY;
      } else if (format_family.id != src_family.id ||
                 format_family.id != dst_family.id) {
         return D3D12_RESOLVE_ERR_FORMAT_FAMILY;
      }
   }

   /* AVERAGE 不取整数与模板（文件头第 4 条）。 */
   if (req->mode == D3D12DDI_RESOLVE_MODE_AVERAGE &&
       (src_aspects == D3D12_IMAGE_ASPECT_STENCIL ||
        util_format_is_pure_integer(d3d12_format_to_pipe(req->format))))
      return D3D12_RESOLVE_ERR_INTEGER_AVERAGE;

   /* 源区域：矩形为空取整个源 mip；否则按纹素核对（负坐标、空矩形、越出
    * 源 mip 都拒绝），宽高是右减左、下减上。 */
   if (req->src_rect == NULL) {
      src_x = 0;
      src_y = 0;
      width = src_ext[0];
      height = src_ext[1];
   } else {
      if (req->src_rect->left < 0 || req->src_rect->top < 0 ||
          req->src_rect->right <= req->src_rect->left ||
          req->src_rect->bottom <= req->src_rect->top ||
          (uint64_t)req->src_rect->right > src_ext[0] ||
          (uint64_t)req->src_rect->bottom > src_ext[1])
         return D3D12_RESOLVE_ERR_SRC_RECT;
      src_x = (uint32_t)req->src_rect->left;
      src_y = (uint32_t)req->src_rect->top;
      width = (uint32_t)(req->src_rect->right - req->src_rect->left);
      height = (uint32_t)(req->src_rect->bottom - req->src_rect->top);
   }

   /* ResolveSubresource 一路（whole）要求两端子资源尺寸相同。 */
   if (req->whole && (dst_ext[0] != src_ext[0] || dst_ext[1] != src_ext[1]))
      return D3D12_RESOLVE_ERR_EXTENT;

   /* 目的区域按 64 位核对，覆盖目的坐标回绕。 */
   if ((uint64_t)req->dst_x + width > dst_ext[0] ||
       (uint64_t)req->dst_y + height > dst_ext[1])
      return D3D12_RESOLVE_ERR_DST_RANGE;

   if (req->mode == D3D12DDI_RESOLVE_MODE_DECOMPRESS) {
      /* DECOMPRESS：同一资源对象的同一子资源、源矩形起点等于目的坐标时
       * 原地解压，什么也不录；否则按图像拷贝（vkd3d-proton 的
       * d3d12_command_list_ResolveSubresourceRegion 同判）。 */
      if (req->same_resource && req->src_subresource == req->dst_subresource &&
          src_x == req->dst_x && src_y == req->dst_y)
         out->path = D3D12_RESOLVE_PATH_NOTHING;
      else {
         out->path = D3D12_RESOLVE_PATH_COPY;
         copy = &out->copy;
         copy->src_aspects = src_aspects;
         copy->dst_aspects = dst_aspects;
         copy->src_mip_level = src_mip;
         copy->dst_mip_level = dst_mip;
         copy->src_base_array_layer = src_layer;
         copy->dst_base_array_layer = dst_layer;
         copy->src_layer_count = 1;
         copy->dst_layer_count = 1;
         copy->src_offset[0] = (int32_t)src_x;
         copy->src_offset[1] = (int32_t)src_y;
         copy->src_offset[2] = 0;
         copy->dst_offset[0] = (int32_t)req->dst_x;
         copy->dst_offset[1] = (int32_t)req->dst_y;
         copy->dst_offset[2] = 0;
         copy->extent[0] = width;
         copy->extent[1] = height;
         copy->extent[2] = 1;
      }
      return D3D12_RESOLVE_OK;
   }

   /* 其余三种方式走后端的解析。平面是模板时模板一面取换算的方式、颜色与
    * 深度一面取 SAMPLE_ZERO（模板面不取平均，文件头引的 API 页）；其余
    * 平面反之。 */
   out->path = D3D12_RESOLVE_PATH_RESOLVE;
   mode_backend = d3d12_resolve_mode_backend(req->mode);
   resolve = &out->resolve;
   resolve->src_aspects = src_aspects;
   resolve->dst_aspects = dst_aspects;
   resolve->src_mip_level = src_mip;
   resolve->dst_mip_level = dst_mip;
   resolve->src_base_array_layer = src_layer;
   resolve->dst_base_array_layer = dst_layer;
   resolve->src_layer_count = 1;
   resolve->dst_layer_count = 1;
   resolve->src_offset[0] = (int32_t)src_x;
   resolve->src_offset[1] = (int32_t)src_y;
   resolve->src_offset[2] = 0;
   resolve->dst_offset[0] = (int32_t)req->dst_x;
   resolve->dst_offset[1] = (int32_t)req->dst_y;
   resolve->dst_offset[2] = 0;
   resolve->extent[0] = width;
   resolve->extent[1] = height;
   resolve->extent[2] = 1;
   if (src_aspects == D3D12_IMAGE_ASPECT_STENCIL) {
      resolve->mode = D3D12_DRAW_RESOLVE_MODE_SAMPLE_ZERO;
      resolve->stencil_mode = mode_backend;
   } else {
      resolve->mode = mode_backend;
      resolve->stencil_mode = D3D12_DRAW_RESOLVE_MODE_NONE;
   }

   /* sRGB（文件头第 3 条）：源图像格式是 sRGB 而 Format 不是时按线性格式
    * 解析（SKIP_TRANSFER_FUNCTION）；Format 是 sRGB 而源图像格式不是时仍然
    * 解析，linear_srgb 交给入口写一行说明，结果按线性空间平均。 */
   {
      bool ds = ((unsigned)req->src->Flags &
                 (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
      bool image_srgb =
         util_format_is_srgb(d3d12_format_resource_pipe(req->src->Format, ds));
      bool format_srgb = util_format_is_srgb(d3d12_format_to_pipe(req->format));

      if (image_srgb && !format_srgb)
         resolve->flags = D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION;
      else if (!image_srgb && format_srgb)
         out->linear_srgb = true;
   }
   return D3D12_RESOLVE_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RESOLVE_RULES_H */
