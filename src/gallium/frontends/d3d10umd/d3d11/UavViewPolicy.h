/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavViewPolicy.h --
 *    rk3588gpu-win D11-UAV-VIEW：可读写资源视图的建法判定。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_view）。
 *
 *    三件事：
 *      1. 视图维度：UAV 只收 BUFFER、TEXTURE1D（含 1D 数组）、TEXTURE2D
 *         （含 2D 数组）、TEXTURE3D。UNKNOWN、TEXTURECUBE 与 BUFFEREX 拒绝。
 *      2. 缓冲视图：原始（RAW）、结构化（格式 UNKNOWN）、有类型三种。
 *         RAW 与 APPEND / COUNTER 不能组合；APPEND 与 COUNTER 只对结构化
 *         缓冲成立；元素数按元素大小折成字节范围。带 APPEND 或 COUNTER 的
 *         视图要配一块 4 字节的隐藏计数缓冲（布局见 rk3588gpu-win/docs/d3d11/uav/views/）。
 *      3. 纹理视图：视图维度与资源的形状必须相容（立方体资源上的 TEXTURE2D
 *         按二维数组看待）；MipSlice 与层范围落在资源内。3D 的层就是 W 切片，
 *         个数取 MipSlice 那一级的深度。
 *
 *    位值 [SDK: um/d3d10umddi.h 的 D3D10DDIRESOURCE_TYPE 与 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW]；Uav.cpp 用
 *    static_assert 对齐 WDK 头（单测不引 WDK）。
 * 文档：D11-UAV-VIEW
 */

#ifndef D3D10UMD_UAV_VIEW_POLICY_H
#define D3D10UMD_UAV_VIEW_POLICY_H

#include <stdint.h>

namespace d3d10umd_uavview {

/* D3D10DDIRESOURCE_TYPE [SDK: um/d3d10umddi.h 的 D3D10DDIRESOURCE_TYPE]。0 是 UNKNOWN：
 * 头文件里没有这个名字，但运行时传进来的取值可能为 0，按拒绝处理。 */
enum Dimension {
   DIM_UNKNOWN       = 0,
   DIM_BUFFER        = 1,
   DIM_TEXTURE1D     = 2,
   DIM_TEXTURE2D     = 3,
   DIM_TEXTURE3D     = 4,
   DIM_TEXTURECUBE   = 5,
   DIM_BUFFEREX      = 6,
};

/* 资源的形状（Uav.cpp 从 pipe_resource->target 折算）。UAV 视图在 1D / 2D
 * 数组上仍用 TEXTURE1D / TEXTURE2D 维度，ArraySize 说明层范围；3D 的层是
 * W 切片。CUBE 一族的资源上只能建 TEXTURE2D 维度的 UAV：运行时不会把 UAV 的
 * 视图维度设为 TEXTURECUBE [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATEUNORDEREDACCESSVIEW]，功能规范允许把立方体
 * 看作 6 × N 层的二维数组
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:2738、:2748]。 */
enum ResourceShape {
   SHAPE_BUFFER = 0,
   SHAPE_TEXTURE1D,
   SHAPE_TEXTURE1D_ARRAY,
   SHAPE_TEXTURE2D,
   SHAPE_TEXTURE2D_ARRAY,
   SHAPE_TEXTURE3D,
   SHAPE_TEXTURECUBE,
   SHAPE_TEXTURECUBE_ARRAY,
   SHAPE_OTHER,
};

/* D3D11DDIARG_BUFFER_UNORDEREDACCESSVIEW.Flags
 * [SDK: um/d3d10umddi.h 的 D3D11DDIARG_BUFFER_UNORDEREDACCESSVIEW 的 Flags]。 */
enum BufferFlag {
   FLAG_RAW     = 0x00000001u,
   FLAG_APPEND  = 0x00000002u,
   FLAG_COUNTER = 0x00000004u,
};

/* 隐藏计数缓冲的大小：一个 32 位计数 [rk3588gpu-win/docs/d3d11/sm5/uav-load/ README 第 3 条]。
 *  把初始计数写进去， 的 CopyStructureCount 从这里拷 4 字节。 */
enum CounterLayout {
   COUNTER_BYTES = 4u,
};

enum ViewVerdict {
   VIEW_OK = 0,
   VIEW_REJECT_DIMENSION,        /* UNKNOWN / TEXTURECUBE / BUFFEREX */
   VIEW_REJECT_SHAPE,            /* 视图维度与资源形状不相容 */
   VIEW_REJECT_FORMAT,           /* 格式翻不出、结构化的步长为 0 或不是 4 的倍数 */
   VIEW_REJECT_BUFFER_KIND,      /* 资源是不是结构化的，与视图种类不符 */
   VIEW_REJECT_FLAGS,            /* 未知标志位、RAW 与计数标志组合 */
   VIEW_REJECT_RANGE,            /* 元素数 / 字节范围越过缓冲 */
   VIEW_REJECT_SLICE,            /* MipSlice 或层范围越过资源 */
};

inline const char *
ViewVerdictText(ViewVerdict v)
{
   switch (v) {
   case VIEW_REJECT_DIMENSION:
      return "the view dimension is not a UAV dimension";
   case VIEW_REJECT_SHAPE:
      return "the view dimension does not match the resource shape";
   case VIEW_REJECT_FORMAT:
      return "the view format cannot be used for this UAV";
   case VIEW_REJECT_BUFFER_KIND:
      return "the view kind (typed / raw / structured) does not match the "
             "resource";
   case VIEW_REJECT_FLAGS:
      return "the buffer flags are not a valid combination";
   case VIEW_REJECT_RANGE:
      return "the element range extends beyond the buffer";
   case VIEW_REJECT_SLICE:
      return "the mip slice or layer range extends beyond the resource";
   default:
      return "ok";
   }
}

/* 缓冲视图折出来的范围（字节）。image 是 R32_UINT 缓冲图像
 * [rk3588gpu-win/docs/d3d11/sm5/uav-load/ README 第 1 条]，所以起止都按字节交给
 * pipe_image_view.u.buf。 */
struct BufferView {
   unsigned first_byte;
   unsigned size_bytes;
   unsigned element_size;   /* 一个元素的字节数 */
   unsigned num_elements;   /* element_size 为单位，~0u 已折成实际个数 */
   bool raw;
   bool structured;
   bool wants_counter;
};

/* 缓冲视图判定。调用方先算好：
 *   format_is_unknown       DDI 的 Format == DXGI_FORMAT_UNKNOWN（结构化视图）
 *   format_is_raw_typeless  DDI 的 Format == DXGI_FORMAT_R32_TYPELESS
 *   typed_element_size      有类型视图的格式字节数（FormatTranslate 之后；
 *                           0 = 格式翻不出）
 *   byte_stride             资源的 ByteStride（0 = 普通缓冲）
 *   buffer_bytes            缓冲的字节数
 *   first / num             DDI 的 FirstElement / NumElements（num 可为 ~0u，
 *                           表示到缓冲末尾）
 *
 * 规则：
 *   - 未知标志位、RAW 与 APPEND/COUNTER 同时出现：拒绝；
 *   - RAW：元素 4 字节，格式必须是 UNKNOWN 或 R32_TYPELESS；
 *   - 结构化（UNKNOWN）：资源的步长非 0 且是 4 的倍数，元素大小 = 步长；
 *   - 有类型：资源不能是结构化的，元素大小 = 格式字节数（不要求 4 的倍数：
 *     有类型缓冲视图的格式与 1D/2D/3D 视图一样自由，4 字节的要求只对原始与
 *     结构化成立 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:3204-3209]）；
 *   - APPEND / COUNTER 只对结构化视图成立；
 *   - 元素数不能为 0，范围必须在缓冲内。 */
inline ViewVerdict
CheckBufferView(unsigned flags, bool format_is_unknown,
                bool format_is_raw_typeless, unsigned typed_element_size,
                unsigned byte_stride, unsigned buffer_bytes, unsigned first,
                unsigned num, BufferView *out)
{
   const unsigned known =
      (unsigned)FLAG_RAW | (unsigned)FLAG_APPEND | (unsigned)FLAG_COUNTER;

   if ((flags & ~known) != 0)
      return VIEW_REJECT_FLAGS;

   const bool raw = (flags & (unsigned)FLAG_RAW) != 0;
   const bool wants_counter =
      (flags & ((unsigned)FLAG_APPEND | (unsigned)FLAG_COUNTER)) != 0;
   const bool structured = format_is_unknown;

   if (raw && wants_counter)
      return VIEW_REJECT_FLAGS;

   unsigned element_size = 0;

   if (raw) {
      if (!format_is_unknown && !format_is_raw_typeless)
         return VIEW_REJECT_FORMAT;
      if (byte_stride != 0)
         return VIEW_REJECT_BUFFER_KIND;
      element_size = 4u;
   } else if (structured) {
      if (byte_stride == 0 || (byte_stride & 3u) != 0)
         return VIEW_REJECT_FORMAT;
      element_size = byte_stride;
   } else {
      if (typed_element_size == 0)
         return VIEW_REJECT_FORMAT;
      if (byte_stride != 0)
         return VIEW_REJECT_BUFFER_KIND;
      if (wants_counter)
         return VIEW_REJECT_FLAGS;
      element_size = typed_element_size;
   }

   /* 元素数 0 的 UAV 没有意义：D3D11 要求 NumElements >= 1。 */
   if (num == 0)
      return VIEW_REJECT_RANGE;

   const uint64_t first_bytes = (uint64_t)first * element_size;
   if (first_bytes > buffer_bytes)
      return VIEW_REJECT_RANGE;

   const uint64_t avail = (uint64_t)buffer_bytes - first_bytes;
   const uint64_t bytes =
      num == 0xffffffffu ? avail : (uint64_t)num * element_size;
   if (bytes == 0 || bytes > avail)
      return VIEW_REJECT_RANGE;

   out->first_byte = (unsigned)first_bytes;
   out->size_bytes = (unsigned)bytes;
   out->element_size = element_size;
   out->num_elements = (unsigned)(bytes / element_size);
   out->raw = raw;
   out->structured = structured;
   out->wants_counter = wants_counter;
   return VIEW_OK;
}

/* 视图可用的层数：1D / 2D（含数组与立方体）是资源的 array_size（立方体为
 * 6 × N）；3D 是 MipSlice 那一级的深度 max(depth0 >> MipSlice, 1)。功能规范对
 * 3D UAV 的要求是 WSize <= MipSlice 级的 W - FirstW
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:3050-3056]。
 * MipSlice 不小于 32 时按 1 算（越过 mip 数的 MipSlice 由 CheckTextureView 拒绝）。 */
inline unsigned
TextureViewLayers(unsigned shape, unsigned array_size, unsigned depth0,
                  unsigned mip_slice)
{
   if (shape != SHAPE_TEXTURE3D)
      return array_size;
   if (mip_slice >= 32u)
      return 1u;
   const unsigned d = depth0 >> mip_slice;
   return d ? d : 1u;
}

/* 纹理视图判定。resource_layers 取 TextureViewLayers 的结果。
 * 成功时回视图的第一层与最后一层（3D 是 W 切片）。 */
inline ViewVerdict
CheckTextureView(unsigned dimension, unsigned shape, unsigned mip_slice,
                 unsigned levels, unsigned first_layer, unsigned size,
                 unsigned resource_layers, unsigned *out_first,
                 unsigned *out_last)
{
   switch (dimension) {
   case DIM_TEXTURE1D:
      if (shape != SHAPE_TEXTURE1D && shape != SHAPE_TEXTURE1D_ARRAY)
         return VIEW_REJECT_SHAPE;
      break;
   case DIM_TEXTURE2D:
      if (shape != SHAPE_TEXTURE2D && shape != SHAPE_TEXTURE2D_ARRAY &&
          shape != SHAPE_TEXTURECUBE && shape != SHAPE_TEXTURECUBE_ARRAY)
         return VIEW_REJECT_SHAPE;
      break;
   case DIM_TEXTURE3D:
      if (shape != SHAPE_TEXTURE3D)
         return VIEW_REJECT_SHAPE;
      break;
   default:
      return VIEW_REJECT_DIMENSION;
   }

   if (mip_slice >= levels)
      return VIEW_REJECT_SLICE;
   if (size == 0 || first_layer > resource_layers ||
       size > resource_layers - first_layer)
      return VIEW_REJECT_SLICE;

   *out_first = first_layer;
   *out_last = first_layer + size - 1u;
   return VIEW_OK;
}

/* 维度名字（日志用）。 */
inline const char *
DimensionText(unsigned dimension)
{
   switch (dimension) {
   case DIM_BUFFER:
      return "BUFFER";
   case DIM_TEXTURE1D:
      return "TEXTURE1D";
   case DIM_TEXTURE2D:
      return "TEXTURE2D";
   case DIM_TEXTURE3D:
      return "TEXTURE3D";
   case DIM_TEXTURECUBE:
      return "TEXTURECUBE";
   case DIM_BUFFEREX:
      return "BUFFEREX";
   default:
      return "UNKNOWN";
   }
}

} /* namespace d3d10umd_uavview */

#endif /* D3D10UMD_UAV_VIEW_POLICY_H */
