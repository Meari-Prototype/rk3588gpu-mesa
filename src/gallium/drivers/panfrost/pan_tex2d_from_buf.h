/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视图的类别与"二维图像建在缓冲上"的布局换算，纯函数。
 *
 * gallium 的采样视图与图像视图各带一个联合体，按视图的类别取其中一个成员：
 *   - 纹理资源上的视图取 u.tex（mip 级与层）；
 *   - 缓冲资源上的一维纹素缓冲取 u.buf（字节偏移与字节数）；
 *   - 缓冲资源上的二维图像取 u.tex2d_from_buf（像素偏移、按像素计的行距、宽、
 *     高）。OpenCL 的 cl_khr_image2d_from_buffer 用这一类：资源目标是
 *     PIPE_BUFFER，采样视图的 is_tex2d_from_buf 为真，图像视图的 access 带
 *     PIPE_IMAGE_ACCESS_TEX2D_FROM_BUFFER。
 *
 * 后两类的资源目标同为 PIPE_BUFFER，只看资源目标会把二维图像当成一维纹素缓冲：
 * 描述符发成一维、联合体按 u.buf 读出错误的宽度、取大小的系统值只给一个分量。
 * 驱动里判"缓冲上的视图"的各处都经 pan_view_kind 取类别，不直接比资源目标。
 */
// 文档：CMP-FEAT-EXT

#ifndef __PAN_TEX2D_FROM_BUF_H
#define __PAN_TEX2D_FROM_BUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pipe/p_defines.h"

enum pan_view_kind {
   /* 纹理资源上的视图，联合体取 u.tex */
   PAN_VIEW_KIND_TEXTURE,
   /* 缓冲上的一维纹素缓冲，联合体取 u.buf */
   PAN_VIEW_KIND_BUFFER,
   /* 缓冲上的二维图像，联合体取 u.tex2d_from_buf */
   PAN_VIEW_KIND_TEX2D_FROM_BUF,
};

/* target 是视图所在资源的目标。is_tex2d_from_buf 对采样视图取同名成员，对图像视图
 * 取 access 里 PIPE_IMAGE_ACCESS_TEX2D_FROM_BUFFER 一位。这个标志只对缓冲资源有
 * 意义，纹理资源上带了它也按纹理处理。 */
static inline enum pan_view_kind
pan_view_kind(enum pipe_texture_target target, bool is_tex2d_from_buf)
{
   if (target != PIPE_BUFFER)
      return PAN_VIEW_KIND_TEXTURE;

   return is_tex2d_from_buf ? PAN_VIEW_KIND_TEX2D_FROM_BUF
                            : PAN_VIEW_KIND_BUFFER;
}

/* 缓冲上的视图在着色器里按几维取大小：一维纹素缓冲 1，二维图像 2。纹理资源上的
 * 视图由着色器指令自己的维度决定，这里返回 0 表示不作限定。 */
static inline unsigned
pan_view_kind_size_dims(enum pan_view_kind kind)
{
   switch (kind) {
   case PAN_VIEW_KIND_BUFFER:
      return 1;
   case PAN_VIEW_KIND_TEX2D_FROM_BUF:
      return 2;
   default:
      return 0;
   }
}

/* 二维图像在缓冲里的位置，单位已由像素换成字节 */
struct pan_tex2d_from_buf_layout {
   uint32_t width_px;
   uint32_t height_px;
   /* 相邻两行起点的间隔 */
   uint32_t row_stride_B;
   /* 第一个像素相对缓冲起点的偏移 */
   uint64_t offset_B;
   /* 从 offset_B 起到最后一个像素末尾的字节数。最后一行只算到 width_px，不要求
    * 缓冲在其后还留满一个行距 */
   uint64_t size_B;
};

/*
 * 把 pipe_tex2d_from_buf 的四个按像素计的值换成字节布局，并核对它能否写进纹理
 * 描述符。
 *
 * blocksize_B 是格式每像素的字节数；align_B 是硬件对线性纹理的行距与起点的对齐
 * 要求（2 的幂）；buf_size_B 是缓冲资源的字节数。
 *
 * 通过时填 out 并返回 NULL。不通过时返回不满足的那一项的名字（英文，供日志用），
 * out 仍填已算出的值，调用方把它们一并写进日志。
 */
static inline const char *
pan_tex2d_from_buf_layout_init(unsigned blocksize_B, unsigned align_B,
                               uint64_t buf_size_B, unsigned offset_px,
                               unsigned row_stride_px, unsigned width_px,
                               unsigned height_px,
                               struct pan_tex2d_from_buf_layout *out)
{
   out->width_px = width_px;
   out->height_px = height_px;
   out->row_stride_B = row_stride_px * blocksize_B;
   out->offset_B = (uint64_t)offset_px * blocksize_B;
   out->size_B = 0;

   if (!blocksize_B)
      return "format block size";

   if (!width_px || !height_px)
      return "extent";

   if (row_stride_px < width_px)
      return "row_stride smaller than width";

   out->size_B = (uint64_t)out->row_stride_B * (height_px - 1) +
                 (uint64_t)width_px * blocksize_B;

   if (align_B && (out->row_stride_B & (align_B - 1)))
      return "row_stride alignment";

   if (align_B && (out->offset_B & (align_B - 1)))
      return "offset alignment";

   if (out->offset_B > buf_size_B || out->size_B > buf_size_B - out->offset_B)
      return "range exceeds buffer";

   return NULL;
}

#endif
