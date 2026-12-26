/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoB10State.h --
 *    D3D11 视频接口 10 位输出的纯逻辑：P010 解码纹理的紧凑区给解码单元的地址
 *    与行距、紧凑区转 P010 时每层两次绘制的矩形与源尺寸、CPU 参照拆包。
 *
 *    VDPU381 的 10 位输出只有 RK 紧凑 10 位，P010 解码纹理每层在两个 P010 平面
 *    之后另有紧凑区（布局在 VideoFormatLayout.h 的 vfmtComputeLayout）。解码单元写
 *    紧凑区，每帧解完由公共层的 VideoCoreB10Convert 在 3D 上下文上画两次（亮度、色度）转成
 *    P010。着色器的整数拆包与本头的 b10Sample 逐位相同：两者都按下面同一条
 *    规则取样本，单测按本头核对手算字节，着色器按同一算式写。
 *
 *    紧凑 10 位：一行是一条低位在前的位串，第 S 个样本占第 10 × S 到 10 × S + 9
 *    位，位号 n 在第 n / 8 字节的第 n % 8 位，每 4 个样本恰好 5 字节（DRM 的
 *    NV15，见 drm_fourcc.h）。色度一行是交错的 Cb、Cr，按同一排法。P010 的样值
 *    是 10 位值左移 6 位；解码单元收到 8 位码流时按 NV12 写紧凑区（一个样本一个
 *    字节），P010 的样值是 8 位值左移 8 位。
 *
 *    只依赖标准头与 VideoFormat.h，电脑上逐值单测（VideoB10State_test.cpp）。
 */
// 文档：VID-D11V-B10
#pragma once

#include <stdint.h>
#include <stddef.h>

#include "VideoFormat.h"

/* 紧凑区里的样本位深：解码单元按码流的位深写，10 位写紧凑 10 位，8 位写 NV12。 */
enum B10SourceBits {
   B10_SRC_BITS_8  = 8,
   B10_SRC_BITS_10 = 10
};

/* 一个 P010 样值：紧凑区一行 row 里的第 s 个样本，左移到 16 位的高位。
 * 10 位：样本总跨两个字节（10 > 8），第二个字节不超出一行的字节宽
 * ceil(样本数 × 10 / 8)，调用方保证 row 至少有那么多字节。 */
static inline uint16_t b10Sample(const uint8_t *row, uint32_t s, uint32_t src_bits)
{
   if (src_bits == B10_SRC_BITS_8)
      return (uint16_t)((uint32_t)row[s] << 8);
   const uint32_t bit = s * 10u;
   const uint32_t two = (uint32_t)row[bit >> 3] |
                        ((uint32_t)row[(bit >> 3) + 1u] << 8);
   return (uint16_t)(((two >> (bit & 7u)) & 0x3FFu) << 6);
}

/* 紧凑区一行的字节宽：10 位为 ceil(样本数 × 10 / 8)，8 位为样本数。 */
static inline uint32_t b10SourceRowBytes(uint32_t samples, uint32_t src_bits)
{
   return src_bits == B10_SRC_BITS_8 ? samples
                                     : (uint32_t)vfmtCompactRowBytes(samples);
}

/* CPU 参照：一个平面 rows 行、每行 samples 个样本拆成 P010（16 位小端）。
 * 亮度与色度一行的样本数都是图像宽（色度是宽 / 2 对 Cb、Cr）。
 * 只给单测与排障用：1080p 每帧约 3 MB 的拆包不放在 CPU 访问路径上。 */
static inline void b10UnpackPlane(const uint8_t *src, uint64_t src_pitch,
                                  uint32_t rows, uint32_t samples,
                                  uint32_t src_bits, uint8_t *dst,
                                  uint64_t dst_pitch)
{
   for (uint32_t y = 0; y < rows; y++) {
      const uint8_t *row = src + src_pitch * y;
      uint8_t *out = dst + dst_pitch * y;
      for (uint32_t s = 0; s < samples; s++) {
         const uint16_t v = b10Sample(row, s, src_bits);
         out[2u * s] = (uint8_t)(v & 0xFFu);
         out[2u * s + 1u] = (uint8_t)(v >> 8);
      }
   }
}

/* 解码单元的输出地址：一层的亮度起点、色度起点（都从分配起点算）、行距与对齐
 * 高度。带紧凑区的 P010 指紧凑区，NV12 指它自己的两个平面；寄存器库按
 * "色度起点 = 亮度起点 + 行距 × 对齐高度"写色度，两种格式都满足这一条。 */
struct B10DecodeTarget {
   uint64_t luma_offset;
   uint64_t chroma_offset;
   uint64_t stride;
   uint32_t aligned_height;
   int      compact;       /* 1 = 指紧凑区，解完要转换 */
};

static inline void b10DecodeTarget(const struct VfmtLayout *layout,
                                   uint32_t layer, struct B10DecodeTarget *out)
{
   const uint64_t base = layout->array_stride * (uint64_t)layer;
   out->compact = layout->compact_pitch != 0;
   out->stride = out->compact ? layout->compact_pitch : layout->row_pitch;
   out->luma_offset = base + (out->compact ? layout->compact_offset[0]
                                           : layout->plane_offset[0]);
   out->chroma_offset = base + (out->compact ? layout->compact_offset[1]
                                             : layout->plane_offset[1]);
   out->aligned_height = layout->aligned_height;
}

/* 纹理自己的两个平面（不看紧凑区）：解码单元能直接写 P010 时用（AV1 的后处理器）。 */
static inline void b10PlaneTarget(const struct VfmtLayout *layout, uint32_t layer,
                                  struct B10DecodeTarget *out)
{
   const uint64_t base = layout->array_stride * (uint64_t)layer;
   out->compact = 0;
   out->stride = layout->row_pitch;
   out->luma_offset = base + layout->plane_offset[0];
   out->chroma_offset = base + layout->plane_offset[1];
   out->aligned_height = layout->aligned_height;
}

/* 紧凑区一个平面的源别名尺寸（R8_UINT，一个纹素一个字节）：宽是紧凑字节宽，
 * 高是这一平面的行数（亮度为资源高，色度为高 / 2）。别名按资源的逻辑高度建，
 * 与 P010 平面别名同一口径；对齐出来的行不读。 */
static inline void b10CompactExtent(uint32_t width, uint32_t height,
                                    uint32_t plane, uint32_t *out_width,
                                    uint32_t *out_height)
{
   *out_width = (uint32_t)vfmtCompactRowBytes(width);
   *out_height = plane == 0 ? height : height / 2u;
}

/* 转换一层的两次绘制。目标是 P010 平面别名的这一层，按 R16_UINT（亮度）与
 * R16G16_UINT（色度）画满整个平面；源是同一层的紧凑区别名。输出像素 x 的第 c
 * 个分量取样本 x × samples_per_pixel + c。 */
struct B10PlaneDraw {
   uint32_t plane;              /* 0 亮度、1 色度 */
   uint32_t dst_width;          /* 目标平面的像素宽（亮度为宽，色度为宽 / 2） */
   uint32_t dst_height;         /* 目标平面的行数 */
   uint32_t samples_per_pixel;  /* 亮度 1，色度 2（Cb、Cr） */
   uint32_t src_row_bytes;      /* 源一行要读到的字节数（不超过源别名宽） */
};

struct B10LayerPlan {
   uint32_t layer;
   uint32_t src_bits;
   uint32_t shift;              /* 10 位 6，8 位 8：着色器与 b10Sample 同值 */
   struct B10PlaneDraw draw[2];
};

/* 规划的核对结果：0 为成立，其余指出不成立的字段（拒绝日志写字段名与取值）。 */
enum B10PlanStatus {
   B10_PLAN_OK = 0,
   B10_PLAN_NO_COMPACT,     /* 资源没有紧凑区（不是带 BIND_DECODER 的 P010） */
   B10_PLAN_LAYER,          /* 层号不小于层数 */
   B10_PLAN_SRC_BITS,       /* 位深不是 8 或 10 */
   B10_PLAN_SIZE            /* 宽或高为 0 或奇数 */
};

static inline const char *b10PlanFieldText(enum B10PlanStatus st)
{
   switch (st) {
   case B10_PLAN_NO_COMPACT: return "layout.compact_pitch";
   case B10_PLAN_LAYER:      return "layer";
   case B10_PLAN_SRC_BITS:   return "srcBits";
   case B10_PLAN_SIZE:       return "size";
   default:                  return "none";
   }
}

static inline enum B10PlanStatus
b10PlanLayer(const struct VfmtLayout *layout, uint32_t width, uint32_t height,
             uint32_t array_size, uint32_t layer, uint32_t src_bits,
             struct B10LayerPlan *out)
{
   if (layout->compact_pitch == 0)
      return B10_PLAN_NO_COMPACT;
   if (layer >= array_size)
      return B10_PLAN_LAYER;
   if (src_bits != B10_SRC_BITS_8 && src_bits != B10_SRC_BITS_10)
      return B10_PLAN_SRC_BITS;
   if (width == 0 || height == 0 || (width & 1u) || (height & 1u))
      return B10_PLAN_SIZE;

   out->layer = layer;
   out->src_bits = src_bits;
   out->shift = src_bits == B10_SRC_BITS_8 ? 8u : 6u;
   for (uint32_t p = 0; p < 2u; p++) {
      struct B10PlaneDraw *d = &out->draw[p];
      d->plane = p;
      d->dst_width = p == 0 ? width : width / 2u;
      d->dst_height = p == 0 ? height : height / 2u;
      d->samples_per_pixel = p == 0 ? 1u : 2u;
      /* 两个平面一行都是 width 个样本。 */
      d->src_row_bytes = b10SourceRowBytes(width, src_bits);
   }
   return B10_PLAN_OK;
}
