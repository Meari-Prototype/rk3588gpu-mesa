/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoNativeState.h --
 *    VDPU121 原生布局拷进应用 NV12 表面的纯逻辑：原生块的线性字节下标、CPU
 *    参照取样、一次拷贝的两次绘制（亮度、色度）与源大小核对。
 *
 *    VDPU121 的输出按"行距 = 宏块宽 × 16、色度紧接亮度"的隐含布局写
 *    （vcodec_vdpu121.h 的 VCODEC_VDPU121_LAYOUT；算式的依据在
 *    rk3588gpu-win/docs/video/decode-regs/legacy/reference.md）。原生块是 PIPE_BUFFER，
 *    字节布局与隐含布局逐字节一一对应，所以源一律按线性字节下标取，不按
 *    二维坐标：
 *      亮度第 (x, y) 像素：下标 y × Pitch + x；
 *      色度第 (x, y) 像素：下标 ChromaOffset + y × Pitch + 2x（Cb）与其后
 *      一字节（Cr）。色度的 x、y 是应用色度平面的坐标（宽 / 2、高 / 2）。
 *    着色器里的算式与本头逐字节相同（VideoNativeNir.h 的 native_nir_base），
 *    单测把两者逐点比较。
 *
 *    拷贝在 3D 上下文画两次：亮度画 R8 目标（宽 × 高），色度画 R8G8 目标
 *    （(宽+1)/2 × (高+1)/2，4:2:0 的有效区域按向上取整）；规划（nativePlanLayer）
 *    给出两次绘制的目标尺寸并核对源块装得下着色器会读到的最大下标。只依赖标准
 *    头，电脑上逐值单测（VideoNativeState_test.cpp）。
 */
// 文档：VID-D11V-LEGCY
#pragma once

#include <stdint.h>

/* 线性字节下标：与上面文件头的两条算式同式，也是着色器的下标算式。plane
 * 0 亮度、1 色度；plane 2 以上没有布局，调用方（与规划）先行拒绝。 */
static inline uint32_t
nativeByteIndex(uint32_t pitch, uint32_t chromaOffset, uint32_t plane,
                uint32_t x, uint32_t y)
{
   return plane == 0u ? y * pitch + x
                      : chromaOffset + y * pitch + 2u * x;
}

/* CPU 参照取样：亮度回该像素的字节；色度回两个字节，低 8 位 Cb、次 8 位 Cr
 * （两字节相邻）。只给单测与排障用：原生块在 GPU 内存里，CPU 取样要走映射，
 * 不放在拷贝路径上。x、y 是目标像素坐标（亮度 0..宽-1 × 0..高-1，色度
 * 0..宽/2-1 × 0..高/2-1），越界由调用方保证。 */
static inline uint32_t
nativeSample(const uint8_t *buf, uint32_t pitch, uint32_t chromaOffset,
             uint32_t plane, uint32_t x, uint32_t y)
{
   const uint32_t i = nativeByteIndex(pitch, chromaOffset, plane, x, y);
   return plane == 0u ? (uint32_t)buf[i]
                      : (uint32_t)buf[i] | ((uint32_t)buf[i + 1u] << 8);
}

/* 源原生块给拷贝的三项布局读数（vcodec_vdpu121_layout 出参的对应字段）。 */
struct NativeSourceLayout {
   uint32_t pitch;         /* 行距（Pitch，宏块宽 × 16） */
   uint32_t chroma_offset; /* 色度起点（ChromaOffset，Pitch × 对齐高度） */
   uint32_t frame_size;    /* 原生块字节数（FrameSize，4096 对齐后） */
};

/* 一次拷贝的两次绘制。目标是应用表面的两个平面别名，亮度按 R8_UINT、色度按
 * R8G8_UINT 画满整个平面；源是同一个原生块的 texel buffer 视图，输出像素
 * (x, y) 取 nativeByteIndex 给的下标开始的 samples_per_pixel 个字节。 */
struct NativePlaneDraw {
   uint32_t plane;             /* 0 亮度、1 色度 */
   uint32_t dst_width;         /* 目标平面的像素宽（亮度为宽，色度为 (宽+1)/2） */
   uint32_t dst_height;        /* 目标平面的行数（亮度为高，色度为 (高+1)/2） */
   uint32_t samples_per_pixel; /* 亮度 1，色度 2（Cb、Cr） */
};

struct NativeLayerPlan {
   struct NativePlaneDraw draw[2];
   uint32_t max_byte_index; /* 着色器会读到的最大字节下标（色度末像素的 Cr） */
   uint32_t pitch;          /* 源行距，两次绘制共用（进日志） */
   uint32_t chroma_offset;  /* 源色度起点（进日志） */
   uint32_t frame_size;     /* 源原生块字节数（进日志） */
};

/* 规划的核对结果：0 为成立，其余指出不成立的字段（拒绝日志写字段名与取值）。
 * SOURCE 拒绝时日志另写需要的大小（max_byte_index + 1）与源大小（frame_size）。 */
enum NativePlanStatus {
   NATIVE_PLAN_OK = 0,
   NATIVE_PLAN_SIZE,   /* 宽或高为 0（图像尺寸只决定有效区域，奇数合法） */
   NATIVE_PLAN_PITCH,  /* 源行距放不下目标一行 */
   NATIVE_PLAN_SOURCE  /* 源块装不下着色器会读到的最大下标 */
};

static inline const char *
nativePlanFieldText(enum NativePlanStatus st)
{
   switch (st) {
   case NATIVE_PLAN_SIZE:   return "size";
   case NATIVE_PLAN_PITCH:  return "pitch";
   case NATIVE_PLAN_SOURCE: return "frameSize";
   default:                 return "none";
   }
}

/* 规划一次拷贝的两次绘制。width、height 是本帧的图像尺寸（可以不是宏块对齐
 * 的，例如 VP8 的 175×143；原生块与应用表面都按对齐后的纹理尺寸收，图像尺寸
 * 只决定两次绘制画到的有效区域）；src 是原生块的布局。最大下标按色度末像素的
 * Cr 算：色度平面取 (宽+1)/2 × (高+1)/2（IChrome 4:2:0 的有效区域按向上取整，
 * 与直接提交一侧读回参照 Vp8hI420Md5 的算法同一口径），末像素的 Cr 在
 * ChromaOffset + ((高+1)/2 − 1) × Pitch + 2 × ((宽+1)/2) − 1；布局的色度紧接
 * 亮度（ChromaOffset 不小于高 × Pitch），这一项是着色器会读到的最大下标，宽高
 * 为偶数时与旧算式（高/2 − 1）× Pitch + 宽 − 1 相同。按 64 位算防止异常输入在
 * 32 位上绕回；不小于 frame_size（原生块装不下，一般是源块与目标尺寸配错）按
 * SOURCE 拒绝。SOURCE 与 PITCH 拒绝时填日志要用的四项（拒绝行写需要的大小与
 * 源大小），draw 两项不填。 */
static inline enum NativePlanStatus
nativePlanLayer(uint32_t width, uint32_t height,
                const struct NativeSourceLayout *src,
                struct NativeLayerPlan *out)
{
   if (width == 0u || height == 0u)
      return NATIVE_PLAN_SIZE;

   const uint32_t chroma_w = (width + 1u) / 2u;
   const uint32_t chroma_h = (height + 1u) / 2u;
   const uint64_t max_index = (uint64_t)src->chroma_offset +
                              (uint64_t)(chroma_h - 1u) * src->pitch +
                              2u * (uint64_t)chroma_w - 1u;
   out->max_byte_index = (uint32_t)max_index;
   out->pitch = src->pitch;
   out->chroma_offset = src->chroma_offset;
   out->frame_size = src->frame_size;

   /* 源大小核对在前：源块装不下时拒绝行写需要的大小与源大小（本文件枚举的
    * 注释）；行距放不下一行（宽大于行距，正常布局不会出现）在后。 */
   if (max_index >= src->frame_size)
      return NATIVE_PLAN_SOURCE;
   if (src->pitch < width)
      return NATIVE_PLAN_PITCH;

   out->draw[0].plane = 0u;
   out->draw[0].dst_width = width;
   out->draw[0].dst_height = height;
   out->draw[0].samples_per_pixel = 1u;
   out->draw[1].plane = 1u;
   out->draw[1].dst_width = chroma_w;
   out->draw[1].dst_height = chroma_h;
   out->draw[1].samples_per_pixel = 2u;
   return NATIVE_PLAN_OK;
}
