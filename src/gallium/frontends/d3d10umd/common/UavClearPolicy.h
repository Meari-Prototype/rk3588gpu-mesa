/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavClearPolicy.h --
 *    rk3588gpu-win D11-UAV-CLEAR：可读写资源清除的格式换算。
 *    纯逻辑：不依赖 WDK / D3D 头、不读全局状态。PC 单测直接 #include
 *    （src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_clear）。
 *
 *    四件事：
 *      1. ClearUnorderedAccessViewUint 的换算：按通道位数取低位。一个元素的
 *         4 个通道依次取 Values[0..3] 的低 N 位（N = 该通道的位数），放进元素
 *         里那一位段；元素里没有对应通道的分量（swizzle 是 0 / 1 / NONE）不写。
 *         原始与结构化缓冲没有有类型格式（PIPE_FORMAT_NONE），每个 32 位字写
 *         Values[0]，与 D3D11 的规定一致。R10G10B10A2、R11G11B10 这类打包
 *         格式按各通道的位数与位移拆，不做缩放。
 *      2. ClearUnorderedAccessViewFloat 的换算：只收浮点、UNORM、SNORM 通道的
 *         格式；UINT / SINT 格式拒绝（D3D11 规定 Float 清除不用于整数格式）。
 *         UNORM / SNORM 按格式缩放并夹到范围内，浮点格式按通道位宽化成
 *         IEEE 位型，都由 util_format_pack_rgba 做。
 *      3. 元素字节数上限 16（11_0 的有类型 UAV 写格式最大是 4 个 32 位通道）。
 *      4. ClearView 的浮点颜色：浮点、UNORM、SNORM 走第 2 条；整数格式把
 *         每个分量当“整数值的浮点”，向零取整后夹到该通道的范围，NaN 为 0。
 *         另有视图类型分类、像素矩形与缓冲元素范围的裁剪、深度值夹到 [0, 1]。
 *
 *    换算是按视图格式做的，不是按资源格式：TYPELESS 资源的 pipe 格式是某个
 *    有类型格式（Format.cpp 的映射），视图格式可以不同（例如 R32_TYPELESS
 *    资源的 R32_UINT 视图）。调用方在 Uav.cpp 里先核视图与资源的块字节数相同。
 * 文档：D11-UAV-CLEAR
 */

#ifndef D3D10UMD_UAV_CLEAR_POLICY_H
#define D3D10UMD_UAV_CLEAR_POLICY_H

#include <stdint.h>
#include <string.h>

#include "util/format/u_format.h"

namespace d3d10umd_uavclear {

/* 一个元素的最大字节数。11_0 的有类型 UAV 写格式里最大是
 * R32G32B32A32_*（16 字节）。 */
enum { CLEAR_PATTERN_MAX = 16 };

enum ClearKind {
   CLEAR_UINT = 0,
   CLEAR_FLOAT = 1,
};

enum ClearVerdict {
   CLEAR_OK = 0,
   CLEAR_REJECT_FORMAT,   /* 格式不能按这种方式清（整数格式的浮点清除） */
   CLEAR_REJECT_LAYOUT,   /* 通道位移取不到（数组布局、位移越过元素） */
   CLEAR_REJECT_PATTERN,  /* 块字节数为 0 或超过 16 */
};

inline const char *
ClearVerdictText(ClearVerdict v)
{
   switch (v) {
   case CLEAR_REJECT_FORMAT:
      return "the format has no float, UNORM or SNORM channel (float clear is "
             "not defined for integer formats)";
   case CLEAR_REJECT_LAYOUT:
      return "the format layout has no per-channel shift";
   case CLEAR_REJECT_PATTERN:
      return "the element size is not encodable as a clear pattern";
   default:
      return "ok";
   }
}

/* 浮点清除的格式门：每个通道都是浮点、UNORM 或 SNORM 才收。
 * UTIL_FORMAT_TYPE_UNSIGNED / SIGNED 的 normalized 位区分 UNORM / SNORM 与
 * UINT / SINT。 */
inline bool
FloatClearFormat(enum pipe_format format)
{
   if (format == PIPE_FORMAT_NONE)
      return false;

   const struct util_format_description *desc = util_format_description(format);
   if (!desc)
      return false;

   for (unsigned c = 0; c < desc->nr_channels; c++) {
      switch (desc->channel[c].type) {
      case UTIL_FORMAT_TYPE_FLOAT:
         break;
      case UTIL_FORMAT_TYPE_UNSIGNED:
      case UTIL_FORMAT_TYPE_SIGNED:
         if (!desc->channel[c].normalized)
            return false;
         break;
      default:
         return false;
      }
   }

   return desc->nr_channels > 0;
}

/* 整数清除的换算。format 为 PIPE_FORMAT_NONE 时是原始 / 结构化缓冲：每个
 * 32 位字写 values[0]。其他格式按通道位数取低位。 */
inline ClearVerdict
PackClearUint(enum pipe_format format, const uint32_t values[4],
              uint8_t pattern[CLEAR_PATTERN_MAX], unsigned *pattern_size)
{
   /* 原始与结构化缓冲：槽位约定第 1 条把视图建成 R32_UINT 缓冲图像，D3D11
    * 规定每个 32 位字写第一个值。 */
   if (format == PIPE_FORMAT_NONE) {
      memcpy(pattern, &values[0], sizeof values[0]);
      *pattern_size = sizeof values[0];
      return CLEAR_OK;
   }

   const struct util_format_description *desc = util_format_description(format);
   if (!desc)
      return CLEAR_REJECT_LAYOUT;

   const unsigned block = util_format_get_blocksize(format);
   if (block == 0 || block > CLEAR_PATTERN_MAX)
      return CLEAR_REJECT_PATTERN;

   memset(pattern, 0, CLEAR_PATTERN_MAX);
   /* 已经占过的位：两个通道的位段重叠说明这张格式表的位移不能直接拼，拒绝。
    * 压缩、子采样、多平面布局的通道没有位移或压在同一个位上，落到这里。 */
   uint64_t used[2] = { 0, 0 };

   for (unsigned c = 0; c < 4; c++) {
      const unsigned channel = desc->swizzle[c];
      /* PIPE_SWIZZLE_0 / _1 / _NONE：元素里没有这个分量。 */
      if (channel > PIPE_SWIZZLE_W)
         continue;

      const unsigned bits = desc->channel[channel].size;
      const unsigned shift = desc->channel[channel].shift;
      if (bits == 0 || bits > 32 || shift + bits > block * 8)
         return CLEAR_REJECT_LAYOUT;

      const uint32_t value =
         bits == 32 ? values[c] : (values[c] & ((1u << bits) - 1u));
      for (unsigned b = 0; b < bits; b++) {
         const unsigned bit = shift + b;
         const uint64_t mask = (uint64_t)1 << (bit % 64);

         if (used[bit / 64] & mask)
            return CLEAR_REJECT_LAYOUT;
         used[bit / 64] |= mask;

         if (value & (1u << b))
            pattern[bit / 8] |= (uint8_t)(1u << (bit % 8));
      }
   }

   *pattern_size = block;
   return CLEAR_OK;
}

/* 浮点清除的换算。UNORM / SNORM 的缩放与夹范围、浮点通道的位型都由
 * util_format_pack_rgba 做（它按格式的通道类型选 pack_rgba_float）。 */
inline ClearVerdict
PackClearFloat(enum pipe_format format, const float values[4],
               uint8_t pattern[CLEAR_PATTERN_MAX], unsigned *pattern_size)
{
   if (!FloatClearFormat(format))
      return CLEAR_REJECT_FORMAT;

   const unsigned block = util_format_get_blocksize(format);
   if (block == 0 || block > CLEAR_PATTERN_MAX)
      return CLEAR_REJECT_PATTERN;

   memset(pattern, 0, CLEAR_PATTERN_MAX);
   util_format_pack_rgba(format, pattern, values, 1);
   *pattern_size = block;
   return CLEAR_OK;
}

/* NaN 的位型判断。不依赖编译器对浮点比较的优化，与 util_is_nan 同一条件。 */
inline bool
ClearFloatIsNaN(float value)
{
   uint32_t bits;
   memcpy(&bits, &value, sizeof bits);
   return (bits & 0x7fffffffu) > 0x7f800000u;
}

/* 一个浮点分量换成整数通道的位型。向零取整，越界与 ±INF 夹到该通道能表示的
 * 范围，NaN 为 0。有符号通道的结果是补码（低 N 位就是通道里的位）。 */
inline uint32_t
FloatToClearIntBits(float value, unsigned bits, bool is_signed)
{
   if (bits == 0 || bits > 32)
      return 0u;

   if (!is_signed) {
      const float limit = bits == 32 ? 4294967296.0f : (float)(1u << bits);
      const uint32_t maxv = bits == 32 ? 0xffffffffu : ((1u << bits) - 1u);
      /* NaN 与负数、−INF 都不满足 >= 0。 */
      if (!(value >= 0.0f))
         return 0u;
      if (value >= limit)
         return maxv;
      return (uint32_t)value;
   }

   if (ClearFloatIsNaN(value))
      return 0u;

   if (bits == 32) {
      if (value <= -2147483648.0f)
         return 0x80000000u;
      if (value >= 2147483648.0f)
         return 0x7fffffffu;
      return (uint32_t)(int32_t)value;
   }

   const int32_t minv = -(int32_t)(1u << (bits - 1));
   const int32_t maxv = (int32_t)((1u << (bits - 1)) - 1u);
   if (value <= (float)minv)
      return (uint32_t)minv;
   if (value >= (float)(maxv + 1))
      return (uint32_t)maxv;
   return (uint32_t)(int32_t)value;
}

/* ClearView 的整数颜色：先按通道把浮点收成整数，再按整数清除的位段拼进元素。
 * 原始与结构化缓冲没有有类型格式，按一个 32 位无符号字收 Color[0]。 */
inline ClearVerdict
PackClearViewInteger(enum pipe_format format, const float color[4],
                     uint8_t pattern[CLEAR_PATTERN_MAX], unsigned *pattern_size)
{
   uint32_t values[4];

   if (format == PIPE_FORMAT_NONE) {
      values[0] = FloatToClearIntBits(color[0], 32, false);
      values[1] = 0;
      values[2] = 0;
      values[3] = 0;
      return PackClearUint(format, values, pattern, pattern_size);
   }

   const struct util_format_description *desc = util_format_description(format);
   if (!desc)
      return CLEAR_REJECT_LAYOUT;

   for (unsigned c = 0; c < 4; c++) {
      const unsigned channel = desc->swizzle[c];
      if (channel > PIPE_SWIZZLE_W) {
         values[c] = 0;
         continue;
      }
      const bool is_signed =
         desc->channel[channel].type == UTIL_FORMAT_TYPE_SIGNED;
      values[c] = FloatToClearIntBits(color[c], desc->channel[channel].size,
                                      is_signed);
   }
   return PackClearUint(format, values, pattern, pattern_size);
}

/* ClearView 的颜色换算。整数格式走“整数值的浮点”；其余走浮点清除
 *（UNORM / SNORM 缩放，浮点通道保留位型）。整数格式的浮点清除入口仍然拒绝。 */
inline ClearVerdict
PackClearViewColor(enum pipe_format format, const float color[4],
                   uint8_t pattern[CLEAR_PATTERN_MAX], unsigned *pattern_size)
{
   if (format == PIPE_FORMAT_NONE || util_format_is_pure_integer(format))
      return PackClearViewInteger(format, color, pattern, pattern_size);
   return PackClearFloat(format, color, pattern, pattern_size);
}

/* D3D11DDI_HANDLETYPE 的取值，与 d3d10umddi.h 的枚举顺序一致。驱动编译时用
 * static_assert 与真枚举核对。12 是无序访问视图，开发板实测 ClearView 送的
 * 就是这个值。 */
enum {
   CV_HT_RESOURCE = 0,
   CV_HT_SHADERRESOURCEVIEW = 1,
   CV_HT_RENDERTARGETVIEW = 2,
   CV_HT_DEPTHSTENCILVIEW = 3,
   CV_HT_SHADER = 4,
   CV_HT_ELEMENTLAYOUT = 5,
   CV_HT_BLENDSTATE = 6,
   CV_HT_DEPTHSTENCILSTATE = 7,
   CV_HT_RASTERIZERSTATE = 8,
   CV_HT_SAMPLERSTATE = 9,
   CV_HT_QUERY = 10,
   CV_HT_COMMANDLIST = 11,
   CV_HT_UNORDEREDACCESSVIEW = 12,
   CV_HT_DECODE = 13,
   CV_HT_VIDEOPROCESSORENUM = 14,
   CV_HT_VIDEOPROCESSOR = 15,
   CV_HT_VIDEODECODEROUTPUTVIEW = 16,
   CV_HT_VIDEOPROCESSORINPUTVIEW = 17,
   CV_HT_VIDEOPROCESSOROUTPUTVIEW = 18,
   CV_HT_CACHESESSION = 19,
   CV_HT_COUNT = 20
};

enum ClearViewKind {
   CLEARVIEW_RTV = 0,
   CLEARVIEW_DSV,
   CLEARVIEW_UAV,
   CLEARVIEW_VIDEO,          /* 视频视图：写原因后不做 */
   CLEARVIEW_UNSUPPORTED     /* 其余类型：写类型原值后不做 */
};

inline ClearViewKind
ClearViewKindFor(unsigned view_type)
{
   switch (view_type) {
   case CV_HT_RENDERTARGETVIEW:
      return CLEARVIEW_RTV;
   case CV_HT_DEPTHSTENCILVIEW:
      return CLEARVIEW_DSV;
   case CV_HT_UNORDEREDACCESSVIEW:
      return CLEARVIEW_UAV;
   case CV_HT_VIDEODECODEROUTPUTVIEW:
   case CV_HT_VIDEOPROCESSORINPUTVIEW:
   case CV_HT_VIDEOPROCESSOROUTPUTVIEW:
      return CLEARVIEW_VIDEO;
   default:
      return CLEARVIEW_UNSUPPORTED;
   }
}

inline const char *
ClearViewKindReason(ClearViewKind kind)
{
   switch (kind) {
   case CLEARVIEW_VIDEO:
      return "video views are not cleared";
   case CLEARVIEW_UNSUPPORTED:
      return "the view type is not a render-target view, a depth-stencil view "
             "or an unordered-access view";
   default:
      return NULL;
   }
}

/* 深度模板视图：只收有深度、没有模板的格式。带模板的格式 ClearView 不定义。 */
enum DepthViewVerdict {
   DEPTH_VIEW_OK = 0,
   DEPTH_VIEW_NO_DEPTH,
   DEPTH_VIEW_HAS_STENCIL
};

inline DepthViewVerdict
DepthViewClearVerdict(enum pipe_format format)
{
   const struct util_format_description *desc = util_format_description(format);
   if (!desc || !util_format_has_depth(desc))
      return DEPTH_VIEW_NO_DEPTH;
   if (util_format_has_stencil(desc))
      return DEPTH_VIEW_HAS_STENCIL;
   return DEPTH_VIEW_OK;
}

inline const char *
DepthViewClearReason(DepthViewVerdict verdict)
{
   switch (verdict) {
   case DEPTH_VIEW_NO_DEPTH:
      return "the depth-stencil format has no depth channel";
   case DEPTH_VIEW_HAS_STENCIL:
      return "the depth-stencil format has a stencil channel (only depth-only "
             "formats are cleared)";
   default:
      return NULL;
   }
}

/* 深度清值取 Color[0]，NaN 为 0，夹到深度缓冲的 [0, 1]。 */
inline float
ClearViewDepthValue(float color0)
{
   if (ClearFloatIsNaN(color0) || !(color0 >= 0.0f))
      return 0.0f;
   if (color0 > 1.0f)
      return 1.0f;
   return color0;
}

/* 矩形指针为空，或个数为 0（此时不读指针，指针可以非空）时清整张视图。 */
inline bool
ClearViewClearsWhole(const void *rects, unsigned num_rects)
{
   return rects == NULL || num_rects == 0;
}

struct ClearRectSpan {
   unsigned x;
   unsigned y;
   unsigned width;
   unsigned height;
};

/* 像素矩形夹进 [0, bound_w) × [0, bound_h)。空矩形与倒置矩形返回 false，
 * 调用方跳过，越界的那一部分不在结果里。 */
inline bool
ClipClearPixelRect(int left, int top, int right, int bottom,
                   unsigned bound_w, unsigned bound_h,
                   struct ClearRectSpan *out)
{
   if (!out || right <= left || bottom <= top)
      return false;
   if (left < 0)
      left = 0;
   if (top < 0)
      top = 0;
   if (right < 0 || bottom < 0)
      return false;
   if ((unsigned)left >= bound_w || (unsigned)top >= bound_h)
      return false;
   if ((unsigned)right > bound_w)
      right = (int)bound_w;
   if ((unsigned)bottom > bound_h)
      bottom = (int)bound_h;
   if (right <= left || bottom <= top)
      return false;
   out->x = (unsigned)left;
   out->y = (unsigned)top;
   out->width = (unsigned)(right - left);
   out->height = (unsigned)(bottom - top);
   return true;
}

/* 纹理清除的一层暂存要多少字节：行字节数乘行数。暂存缓冲与 texture_subdata 的层距
 * 都是 32 位，乘积放不进 32 位时返回 false，调用方拒绝这次清除并写原因。不先判
 * 就相乘，16384×16384 的 R32G32B32A32 一层是 4 GiB，32 位乘积回绕成 0：暂存只分配
 * 0 字节，texture_subdata 却按 16384 行读它。行字节数为 0 时同样返回 false。 */
inline bool
ClearStagingLayerBytes(unsigned row_bytes, unsigned rows, unsigned *layer_bytes)
{
   if (row_bytes == 0 || layer_bytes == NULL)
      return false;
   const uint64_t total = (uint64_t)row_bytes * rows;
   if (total > 0xffffffffull)
      return false;
   *layer_bytes = (unsigned)total;
   return true;
}

/* 缓冲矩形：top 与 bottom 只用来判空（调用方写成 0 与 1）。left 与 right
 * 是相对视图起点的元素范围 [left, right)，夹进 [0, num_elements)。 */
inline bool
ClipClearElementRect(int left, int top, int right, int bottom,
                     unsigned num_elements, unsigned *out_first,
                     unsigned *out_count)
{
   if (!out_first || !out_count || right <= left || bottom <= top)
      return false;
   if (left < 0)
      left = 0;
   if (right < 0)
      return false;
   if ((unsigned)left >= num_elements)
      return false;
   if ((unsigned)right > num_elements)
      right = (int)num_elements;
   if (right <= left)
      return false;
   *out_first = (unsigned)left;
   *out_count = (unsigned)(right - left);
   return true;
}

} /* namespace d3d10umd_uavclear */

#endif /* D3D10UMD_UAV_CLEAR_POLICY_H */
