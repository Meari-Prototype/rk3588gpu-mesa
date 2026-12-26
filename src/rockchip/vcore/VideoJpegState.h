/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoJpegState.h --
 *    rkjpegd 的六个 JPEG 类 profile（MJPEG 与 JPEG 的 4:2:0、4:2:2、4:4:4）的
 *    纯逻辑。入口（解码器公共层 vcore_decode_jpeg.cpp 的结束帧，D3D11 一侧接线）用
 *    本头做四件事：
 *      1. 一帧的缓冲集合规则（JpegBufferSetRule）：图像参数 DXVA_PicParams_MJPEG
 *         64 字节、量化矩阵 DXVA_QMatrix_MJPEG 512 字节（可缺）、霍夫曼表
 *         DXVA_HuffmanTable_MJPEG 2,176 字节（可缺），没有片控制。判定本身是共用
 *         的 CheckBufferSet（VideoDecoderState.h）：规则的 huffSize 非 0 时收类型
 *         10、noSlice 为真时不收片控制。
 *      2. 采样格式：由解码 profile 定（JpegSampling），交库的 VCODEC_JPEG_SAMP_*。
 *         DXVA 的图像参数不给采样因子，库从码流的 SOF 段核对采样与这里给的值。
 *      3. 输出描述（JpegOutputDesc）：解码直接写应用的输出表面，亮度与色度的
 *         32 位地址、行距与格式从输出视图来。库里 OutputGpu 是亮度地址、
 *         OutputPitch 是行距、OutputChromaOffset 是色度地址减亮度地址（YUY2 为
 *         0）、OutputFormat 是 DXGI 的 NV12（103）或 YUY2（107）。本头核库要求
 *         的两条对齐（亮度地址 64 字节、行距 16 的倍数）与色度平面的位置，不符
 *         时出参给出原因与取值，调用方写拒绝日志。
 *      4. 组库输入（PrepareJpegBuild）：填 VCODEC_JPEG_BUILD_IN。本帧没交量化
 *         矩阵与霍夫曼表时两个指针为空，库用 T.81 附录 K 的缺省表；StreamCapacity
 *         是码流块的字节数（库补 EOI 用它的余量）。
 *
 *    没有跨帧状态：库文件头写明每帧独立（量化表与霍夫曼表每帧从缓冲整段取，
 *    或取缺省表），本头因此没有表面号表、没有"等关键帧"，也不需要恢复点。
 *
 *    依赖：标准头、<windows.h>、<dxva.h>（三个 MJPEG 结构的真实字节）、主仓库
 *    driver/ 的契约头 rk3588gpu_wddm.h 与寄存器库的公开头 vcodec_jpeg.h、
 *    VideoDecoderState.h（缓冲集合核对）与 VideoCaps.h（Codec 枚举与
 *    CodecIsJpeg）。dxva.h 与库的头都用到 <windows.h> 的基本类型，故本头自己先
 *    包含 <windows.h>，避免 extern "C" 把 windows.h 包进 C 链接；dxva.h 的包含
 *    宏照 VideoCaps.h，跳过本头用不到的三段；契约头先按 C++ 处理，再让库的头按
 *    C 链接包含进来，C++ 直接包含会得到 C++ 名修饰。不引 WDK 的 d3d10umddi.h：
 *    本头不碰 DDI 的缓冲描述。
 *
 *    本头不分配、不写日志、没有全局可写状态，可重入；判定只读出参。
 */
// 文档：VID-D11V-JPEG
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <windows.h>

/* 解码段（__DIRECTX_VA_DECODER__）保留，其余三段跳过（写法照 VideoCaps.h：
 * 其中 DXVAColorMask 用负值左移，clang-cl 在 C++ 下判为非常量表达式）。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__
#include <dxva.h>

/* 契约头先按 C++ 处理（它只有结构、常量与内联判定），再让库的头按 C 链接
 * 包含进来：库是纯 C，头不带 extern "C"，C++ 直接包含会得到 C++ 名修饰。 */
#include "rk3588gpu_wddm.h"
#ifdef __cplusplus
extern "C" {
#endif
#include "vcodec_jpeg.h"
#ifdef __cplusplus
}
#endif

/* 共用的缓冲类型与缓冲集合核对、Codec 枚举。 */
#include "VideoDecoderState.h"
#include "VideoCaps.h"

namespace d3d10umd_vidjpeg {

using d3d10umd_vidcaps::Codec;

/* 缓冲类型、BufferItem、BufferSetStatus 与 BufferSetCheck 是共用的；JPEG 类
 * 格式收图像参数、量化矩阵与霍夫曼表（都可缺）与码流四类，没有片控制。 */
using d3d10umd_viddec::DecoderBufferType;
using d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS;
using d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX;
using d3d10umd_viddec::BUFFER_SLICE_CONTROL;
using d3d10umd_viddec::BUFFER_BITSTREAM;
using d3d10umd_viddec::BUFFER_HUFFMAN_TABLE;
using d3d10umd_viddec::BufferItem;
using d3d10umd_viddec::BufferSetStatus;
using d3d10umd_viddec::BUFFERSET_OK;
using d3d10umd_viddec::BUFFERSET_PIC_PARAMS_MISSING;
using d3d10umd_viddec::BUFFERSET_PIC_PARAMS_SIZE;
using d3d10umd_viddec::BUFFERSET_BITSTREAM_MISSING;
using d3d10umd_viddec::BUFFERSET_BITSTREAM_EMPTY;
using d3d10umd_viddec::BUFFERSET_QUANT_MATRIX_MANY;
using d3d10umd_viddec::BUFFERSET_QUANT_MATRIX_SIZE;
using d3d10umd_viddec::BUFFERSET_HUFFMAN_MANY;
using d3d10umd_viddec::BUFFERSET_HUFFMAN_SIZE;
using d3d10umd_viddec::BUFFERSET_TYPE_UNSUPPORTED;
using d3d10umd_viddec::BufferSetCheck;
using d3d10umd_viddec::BufferSetFieldText;

/* ------------------------------------------------------------------ */
/* 1. 一帧的缓冲集合规则                                               */
/* ------------------------------------------------------------------ */

/* 六个 JPEG 类 profile 的规则：图像参数一份 64 字节；量化矩阵与霍夫曼表可缺、
 * 至多一份，大小是各自的 DXVA 结构；没有片控制（带了按 TYPE_UNSUPPORTED 拒，
 * 类型 6），也不要求片控制、不判片数。 */
inline d3d10umd_viddec::BufferSetRule
JpegBufferSetRule(void)
{
   d3d10umd_viddec::BufferSetRule r;
   r.picSize = (uint32_t)sizeof(DXVA_PicParams_MJPEG);
   r.qmSize = (uint32_t)sizeof(DXVA_QMatrix_MJPEG);
   r.sliceUnit = 0u;
   r.sliceMax = 0u;
   r.sliceManyIsCount = false;
   r.huffSize = (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG);
   r.noSlice = true;
   return r;
}

/* 按本格式的规则核一帧收到的缓冲集合。 */
inline BufferSetCheck
CheckJpegBufferSet(const BufferItem *items, uint32_t count)
{
   return d3d10umd_viddec::CheckBufferSet(items, count, JpegBufferSetRule());
}

/* ------------------------------------------------------------------ */
/* 2. 采样格式                                                         */
/* ------------------------------------------------------------------ */

/* 不是 JPEG 类格式的取值：库按 Sampling 不为 VCODEC_JPEG_SAMP_* 拒绝。 */
enum { JPEG_SAMPLING_NONE = 0xFFFFFFFFu };

/* 解码 profile 到库的采样格式。MJPEG 与 JPEG 两组 GUID 的采样因子相同，只按
 * 420、422、444 分；DXVA 不给采样因子，库从码流的 SOF 段核对。 */
inline uint32_t
JpegSampling(Codec codec)
{
   switch (codec) {
   case d3d10umd_vidcaps::CODEC_MJPEG_420:
   case d3d10umd_vidcaps::CODEC_JPEG_420:
      return VCODEC_JPEG_SAMP_420;
   case d3d10umd_vidcaps::CODEC_MJPEG_422:
   case d3d10umd_vidcaps::CODEC_JPEG_422:
      return VCODEC_JPEG_SAMP_422;
   case d3d10umd_vidcaps::CODEC_MJPEG_444:
   case d3d10umd_vidcaps::CODEC_JPEG_444:
      return VCODEC_JPEG_SAMP_444;
   default:
      return JPEG_SAMPLING_NONE;
   }
}

/* ------------------------------------------------------------------ */
/* 3. 输出描述                                                         */
/* ------------------------------------------------------------------ */

/* 本帧的输出目标（应用输出视图的那一层）：亮度与色度的 32 位地址、行距（字节）
 * 与对齐高度。NV12 的色度地址是色度平面起点；YUY2 只有一个平面，色度地址不用。 */
struct JpegTarget {
   uint32_t luma;
   uint32_t chroma;
   uint32_t pitch;
   uint32_t alignedHeight;
};

/* 交给库的四项输出描述（VCODEC_JPEG_BUILD_IN 的同名四项）。 */
struct JpegOutput {
   uint32_t gpu;
   uint32_t pitch;
   uint32_t chromaOffset;
   uint32_t format;
};

/* 输出描述的核对结果：0 为成立，其余指出不成立的字段。NV12 的色度偏移按
 * 亮度与色度两个地址相减得到，要求不小于行距 × 对齐高度且是 16 的倍数（库自己
 * 也按码流的高核一遍，这里先用资源布局拒掉明显错的，日志写取值）。 */
enum JpegOutputStatus {
   JPEG_OUTPUT_OK = 0,
   JPEG_OUTPUT_FORMAT,  /* 输出格式不是 NV12 或 YUY2 */
   JPEG_OUTPUT_LUMA,    /* 亮度地址不是 64 字节对齐 */
   JPEG_OUTPUT_PITCH,   /* 行距为 0、超过 16 位寄存器的表示或不是 16 的倍数 */
   JPEG_OUTPUT_CHROMA   /* NV12 的色度地址在亮度之前、偏移不是 16 的倍数或小于一帧亮度 */
};

inline const char *
JpegOutputFieldText(JpegOutputStatus st)
{
   switch (st) {
   case JPEG_OUTPUT_FORMAT: return "outputFormat";
   case JPEG_OUTPUT_LUMA:   return "outputGpu";
   case JPEG_OUTPUT_PITCH:  return "outputPitch";
   case JPEG_OUTPUT_CHROMA: return "outputChromaOffset";
   default:                 return "output";
   }
}

/* 由输出目标与输出的 DXGI 格式填四项输出描述。dxgi 取 VideoCaps.h 的
 * OUTPUT_FORMAT_NV12 与 OUTPUT_FORMAT_YUY2（DXGI_FORMAT_NV12 103、
 * DXGI_FORMAT_YUY2 107）。YUY2 的色度偏移固定 0；NV12 的色度偏移是色度地址减
 * 亮度地址。拒绝时 out 不填。 */
inline JpegOutputStatus
JpegOutputDesc(const JpegTarget &target, uint32_t dxgi, JpegOutput &out)
{
   const bool nv12 = dxgi == d3d10umd_vidcaps::OUTPUT_FORMAT_NV12;
   const bool yuy2 = dxgi == d3d10umd_vidcaps::OUTPUT_FORMAT_YUY2;
   if (!nv12 && !yuy2)
      return JPEG_OUTPUT_FORMAT;
   if ((target.luma & 63u) != 0u)
      return JPEG_OUTPUT_LUMA;
   /* 行距进库的寄存器是按 16 字节为单位的 16 位字段（vcodec_jpeg.c 的核对），
    * 这里同样先拒放不进的取值。 */
   if (target.pitch == 0u || (target.pitch & 15u) != 0u ||
       target.pitch / 16u > 0xFFFFu)
      return JPEG_OUTPUT_PITCH;

   uint32_t chromaOffset = 0u;
   if (nv12) {
      const uint64_t offset = (uint64_t)target.chroma - (uint64_t)target.luma;
      const uint64_t minOffset =
         (uint64_t)target.pitch * (uint64_t)target.alignedHeight;
      if ((uint64_t)target.chroma < (uint64_t)target.luma ||
          (offset & 15u) != 0u || offset < minOffset)
         return JPEG_OUTPUT_CHROMA;
      chromaOffset = (uint32_t)offset;
   }

   out.gpu = target.luma;
   out.pitch = target.pitch;
   out.chromaOffset = chromaOffset;
   out.format = dxgi;
   return JPEG_OUTPUT_OK;
}

/* ------------------------------------------------------------------ */
/* 4. 组库输入                                                         */
/* ------------------------------------------------------------------ */

/* 一帧的库输入。qm 与 huff 是本帧交来的量化矩阵与霍夫曼表（逐字节的副本由提交
 * 路径落在解码器的本帧状态里），本帧没交时为 NULL，库用 T.81 附录 K 的缺省表。
 * streamGpu 与 streamCpu 是本作业槽码流块的地址与 CPU 指针（库在码流缺 EOI 时
 * 在余量里补 FF D9，StreamCpu 可写）；streamCapacity 是码流块的字节数。
 * tableGpu 与 tableCpu 是本作业槽辅助块里的 1,280 字节表缓冲（库每帧写满）。
 * output 是 JpegOutputDesc 填的四项。 */
inline VCODEC_JPEG_BUILD_IN
PrepareJpegBuild(const DXVA_PicParams_MJPEG &pp, const DXVA_QMatrix_MJPEG *qm,
                 const DXVA_HuffmanTable_MJPEG *huff, uint32_t sampling,
                 uint32_t streamGpu, uint8_t *streamCpu, uint32_t streamLength,
                 uint32_t streamCapacity, uint32_t tableGpu, uint8_t *tableCpu,
                 const JpegOutput &output)
{
   VCODEC_JPEG_BUILD_IN in;
   memset(&in, 0, sizeof(in));
   in.Pp = &pp;
   in.Qm = qm;
   in.Huff = huff;
   in.Sampling = sampling;
   in.StreamGpu = streamGpu;
   in.StreamCpu = streamCpu;
   in.StreamLength = streamLength;
   in.StreamCapacity = streamCapacity;
   in.TableGpu = tableGpu;
   in.TableCpu = tableCpu;
   in.OutputGpu = output.gpu;
   in.OutputPitch = output.pitch;
   in.OutputChromaOffset = output.chromaOffset;
   in.OutputFormat = output.format;
   in.ResvStart = 0u;
   in.ResvSize = 0u;
   return in;
}

/* 每类缓冲在驱动内部的落点容量：图像参数与量化矩阵是解码库结构的字节数，
 * 霍夫曼表是它的结构字节数，码流由调用方给（作业槽码流块的字节数）。片控制与
 * 其余类型回 0（JPEG 不收片控制）。 */
inline uint64_t
JpegSubmitBufferCapacity(uint32_t bufferType, uint64_t streamBytes)
{
   switch (bufferType) {
   case BUFFER_PICTURE_PARAMETERS:
      return (uint64_t)sizeof(DXVA_PicParams_MJPEG);
   case BUFFER_INVERSE_QUANTIZATION_MATRIX:
      return (uint64_t)sizeof(DXVA_QMatrix_MJPEG);
   case BUFFER_HUFFMAN_TABLE:
      return (uint64_t)sizeof(DXVA_HuffmanTable_MJPEG);
   case BUFFER_BITSTREAM:
      return streamBytes;
   default:
      return 0u;
   }
}

} /* namespace d3d10umd_vidjpeg */
