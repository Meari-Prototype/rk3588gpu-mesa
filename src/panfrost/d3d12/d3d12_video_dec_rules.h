/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码器与解码器堆的建参核对（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 建解码器与建解码器堆共用一份判定：profile 在能力回答的 profile 计划里且报出、
 * 加密只收 NONE、隔行只收逐行；堆另核尺寸、输出格式与 DPB 个数。判定次序固定，
 * 第一处不合即停，原因短词进日志与单测。能力回答（d3d12_video_caps.c 的
 * DECODE_SUPPORT 与 DECODER_HEAP_SIZE）按同一组公共层入口算，本头不另写尺寸界、
 * 输出格式表与加密 GUID 表，只把调用方查好的计划行与填好的配置对照一遍。
 *
 * 本头是纯 C、只有静态内联，不包含 vcore 与视频事实的头：计划行按下面
 * struct d3d12_video_dec_plan_row 的四个字段由调用方从 VcoreCProfileRow 取。
 * C 与 C++ 都能包含（单测按 C 包含）。
 *
 * 一帧的帧参数与资源核对也在本头：pfnDecodeFrame 把 DDI 入参与资源对象里核对
 * 要用的取值填进 struct d3d12_video_dec_args，本头按固定的次序判定。图像参数、
 * 量化矩阵、片控制与霍夫曼表的结构大小取 dxva.h 的结构（每个编码格式各一组），
 * 那是 SDK 头，不是本项目的头。旧格式（MPEG-1/2、MPEG-4 Part 2、VP8）没有霍夫
 * 曼表，JPEG 没有片控制结构；两类的份数由公共层的结束帧再判一次，本头只核结构
 * 大小与种类。
 *
 * 一张"编码格式到两个队列角色"的表也在本头：解出的帧建在哪个上下文的块里
 * （home）与作业提交到哪个单元（job）。角色值属于队列的规则头，本头不包含它，
 * 只交出数值，与队列头的一致由执行一侧的编译期断言核对。
 *
 * 一帧执行完之后结果也在本头定：结局码到 D3D12 解码状态的映射，以及按编码尺寸
 * 算的宏块数。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_DEC_RULES_H
#define D3D12_VIDEO_DEC_RULES_H

#include <stdint.h>
#include <string.h>

/* dxva.h 用 windows.h 的 DWORD 等类型；本头不引 D3D12 的 DDI 头。 */
#include <windows.h>
#include <dxva.h>

/* 解码之后的后处理（转换与直方图）的判定：一帧录制调同一份核对，与能力回答
 * 同源。该头同样只含静态内联、不引 DDI 头。 */
#include "d3d12_video_dec_post_rules.h"

/* DXVA 表面号的个数上限：7 位表面号（0～127），与公共层 VideoDecoderState.h 的
 * SURFACE_COUNT 同值。DPB 个数与紧凑参考面表的项数都用它。 */
#define D3D12_VIDEO_DEC_SURFACE_COUNT 128u

/* 原因短词：进拒绝行（reject field=<短词>）与单测。 */
#define D3D12_VIDEO_DEC_WHY_NODE_MASK "node-mask"
#define D3D12_VIDEO_DEC_WHY_PROTECTED_SESSION "protected-session"
#define D3D12_VIDEO_DEC_WHY_PROFILE_NOT_REPORTED "profile-not-reported"
#define D3D12_VIDEO_DEC_WHY_ENCRYPTION "encryption"
#define D3D12_VIDEO_DEC_WHY_INTERLACE "interlace"
#define D3D12_VIDEO_DEC_WHY_SIZE "size"
#define D3D12_VIDEO_DEC_WHY_FORMAT "format"
#define D3D12_VIDEO_DEC_WHY_DPB_COUNT "dpb-count"

/* 执行一侧的原因短词：跨堆参考。 */
#define D3D12_VIDEO_DEC_WHY_REF_HEAP "ref-heap"

/* 一帧录制的原因短词：两个参数块、两个对象、profile 与帧参数的核对在前，资源与
 * 参考的核对在后，然后是解码直方图的四个分量、解码时转换与解密三组。 */
#define D3D12_VIDEO_DEC_WHY_INPUT_ARGS "input-args"
#define D3D12_VIDEO_DEC_WHY_OUTPUT_ARGS "output-args"
#define D3D12_VIDEO_DEC_WHY_DECODER "decoder"
#define D3D12_VIDEO_DEC_WHY_HEAP "heap"
#define D3D12_VIDEO_DEC_WHY_PROFILE "profile"
#define D3D12_VIDEO_DEC_WHY_CODEC "codec"
#define D3D12_VIDEO_DEC_WHY_ARG_COUNT "arg-count"
#define D3D12_VIDEO_DEC_WHY_ARG_TYPE "arg-type"
#define D3D12_VIDEO_DEC_WHY_ARG_DATA "arg-data"
#define D3D12_VIDEO_DEC_WHY_PIC_SIZE "pic-size"
#define D3D12_VIDEO_DEC_WHY_QM_SIZE "qm-size"
#define D3D12_VIDEO_DEC_WHY_SLICE_SIZE "slice-size"
#define D3D12_VIDEO_DEC_WHY_HUFF_SIZE "huff-size"
#define D3D12_VIDEO_DEC_WHY_PIC_COUNT "pic-count"
#define D3D12_VIDEO_DEC_WHY_SLICE_COUNT "slice-count"
#define D3D12_VIDEO_DEC_WHY_HUFF_COUNT "huff-count"
#define D3D12_VIDEO_DEC_WHY_BITSTREAM "bitstream"
#define D3D12_VIDEO_DEC_WHY_BITSTREAM_RANGE "bitstream-range"
#define D3D12_VIDEO_DEC_WHY_OUTPUT "output"
#define D3D12_VIDEO_DEC_WHY_OUTPUT_FORMAT "output-format"
#define D3D12_VIDEO_DEC_WHY_OUTPUT_PLANE "output-plane"
#define D3D12_VIDEO_DEC_WHY_REF_COUNT "ref-count"
#define D3D12_VIDEO_DEC_WHY_REF_RESOURCE "ref-resource"
#define D3D12_VIDEO_DEC_WHY_REF_HEAP "ref-heap"
#define D3D12_VIDEO_DEC_WHY_DECRYPTION "decryption"

/* 直方图一项的六个短词：没有缓冲的项带了偏移、解码格式不报直方图、分量不在
 * 解码格式里、缓冲不是缓冲资源、偏移没有按 256 对齐、一份缓冲放不下 1024 字节
 * 的一个分量。 */
#define D3D12_VIDEO_DEC_WHY_HIST_OFFSET "hist-offset"
#define D3D12_VIDEO_DEC_WHY_HIST_FORMAT "hist-format"
#define D3D12_VIDEO_DEC_WHY_HIST_COMPONENT "hist-component"
#define D3D12_VIDEO_DEC_WHY_HIST_RESOURCE "hist-resource"
#define D3D12_VIDEO_DEC_WHY_HIST_ALIGN "hist-align"
#define D3D12_VIDEO_DEC_WHY_HIST_SIZE "hist-size"

/* 转换的短词：两侧颜色空间对的结论沿用共用判定的"color-space"，其余四项在本头
 * 判定。 */
#define D3D12_VIDEO_DEC_WHY_CONV_COLOR_SPACE "color-space"
#define D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_FORMAT "conv-reference-format"
#define D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SUBRESOURCE "conv-reference-subresource"
#define D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SIZE "conv-reference-size"
#define D3D12_VIDEO_DEC_WHY_CONV_OUTPUT_SIZE "conv-output-size"

/* D3D12DDI_VIDEO_DECODE_BITSTREAM_ENCRYPTION_NONE 的 16 字节（WDK 头
 * d3d12umddi.h 的 DEFINE_GUID 原值，与能力回答里那一份同值）。按 GUID 的内存
 * 布局写：Data1、Data2、Data3 小端，Data4 按字节。 */
static const unsigned char d3d12_video_dec_encryption_none[16] = {
   0xd0, 0xbe, 0x81, 0x1b, 0xc7, 0xa0, 0xd3, 0x11,
   0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5,
};

/* 一次建解码器或建解码器堆的配置：两个 GUID 按 16 字节存（与 GUID 同布局），
 * interlace 取 D3D12DDI_VIDEO_CODED_INTERLACE_TYPE_0020 的取值，format 取
 * DXGI_FORMAT 的取值。is_heap 为 0 时 width、height、format 与 dpb_count 不参与
 * 核对（建解码器没有这几项）。 */
struct d3d12_video_dec_config {
   unsigned char profile[16];
   unsigned char encryption[16];
   uint32_t interlace;
   uint32_t width;
   uint32_t height;
   uint32_t format;
   uint32_t dpb_count;
   uint32_t node_mask;
   int protected_session;
   int is_heap;
};

/* 计划一行里核对要用的四个字段：报没报、主输出格式、第二种输出格式（0 = 没有）
 * 与尺寸核对的结果（调用方按编码格式调 vcore_c_decoder_size_supported）。 */
struct d3d12_video_dec_plan_row {
   int reported;
   int size_supported;
   uint32_t output_format;
   uint32_t output_format_alt;
};

/* 核对一次配置：通过返回 1、*why 置 NULL；拒绝返回 0、*why 置上面的原因短词。
 * why 不得为空（调用方都传局部变量的地址）。次序固定：
 *   1. NodeMask 只收 0 与 1（本设备只有节点 0）；
 *   2. 不收受保护会话（本驱动不报受保护会话）；
 *   3. profile 必须在计划里且报出（表外的 GUID 由调用方传 NULL 计划行）；
 *   4. 加密只收 NONE；
 *   5. 隔行只收逐行（取值为 0）；
 *   6. 堆：尺寸在库的范围内（计划行的 size_supported）；
 *   7. 堆：输出格式是该行的主格式或第二种格式；
 *   8. 堆：DPB 个数 1～D3D12_VIDEO_DEC_SURFACE_COUNT。
 * 判定与能力回答逐项对应：第 3～5 项同 DECODE_SUPPORT，第 6～8 项同
 * DECODER_HEAP_SIZE。 */
static inline int
d3d12_video_dec_check_config(const struct d3d12_video_dec_plan_row *row,
                             const struct d3d12_video_dec_config *cfg,
                             const char **why)
{
   *why = NULL;
   if (cfg == NULL)
      return 0;

   if (cfg->node_mask != 0u && cfg->node_mask != 1u) {
      *why = D3D12_VIDEO_DEC_WHY_NODE_MASK;
      return 0;
   }
   if (cfg->protected_session) {
      *why = D3D12_VIDEO_DEC_WHY_PROTECTED_SESSION;
      return 0;
   }
   if (row == NULL || !row->reported) {
      *why = D3D12_VIDEO_DEC_WHY_PROFILE_NOT_REPORTED;
      return 0;
   }
   if (memcmp(cfg->encryption, d3d12_video_dec_encryption_none, 16) != 0) {
      *why = D3D12_VIDEO_DEC_WHY_ENCRYPTION;
      return 0;
   }
   if (cfg->interlace != 0u) {
      *why = D3D12_VIDEO_DEC_WHY_INTERLACE;
      return 0;
   }
   if (!cfg->is_heap)
      return 1;

   if (!row->size_supported) {
      *why = D3D12_VIDEO_DEC_WHY_SIZE;
      return 0;
   }
   if (cfg->format != row->output_format &&
       (row->output_format_alt == 0u || cfg->format != row->output_format_alt)) {
      *why = D3D12_VIDEO_DEC_WHY_FORMAT;
      return 0;
   }
   if (cfg->dpb_count < 1u || cfg->dpb_count > D3D12_VIDEO_DEC_SURFACE_COUNT) {
      *why = D3D12_VIDEO_DEC_WHY_DPB_COUNT;
      return 0;
   }
   return 1;
}

/* ---- 一帧的帧参数与资源核对 ------------------------------------------------ */

/* 一帧最多几份帧参数：与 WDK 头 d3d12umddi.h 的
 * D3D12DDI_VIDEO_DECODE_MAX_ARGUMENTS_0020 同值。本头不包含 DDI 头，录制入口
 * 用 _Static_assert 核对两者一致。 */
#define D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX 10u

/* 编码格式号：与 vcore_c.h 的 VcoreCCodec 同值（本头不包含 vcore 的头），录制
 * 入口用 _Static_assert 核对。表里的十八项都是本模块报出的解码格式：前六项在
 * VDPU381 与 VDPU981 上，旧格式六项在 VDPU121 上，JPEG 六项在 RKJPEGD 上。 */
enum d3d12_video_dec_codec {
   D3D12_VIDEO_DEC_CODEC_H264 = 0,
   D3D12_VIDEO_DEC_CODEC_HEVC_MAIN = 1,
   D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10 = 2,
   D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0 = 3,
   D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2 = 4,
   D3D12_VIDEO_DEC_CODEC_AV1_MAIN = 5,
   D3D12_VIDEO_DEC_CODEC_MPEG2 = 6,
   D3D12_VIDEO_DEC_CODEC_MPEG1 = 7,
   D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1 = 8,
   D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE = 9,
   D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE = 10,
   D3D12_VIDEO_DEC_CODEC_VP8 = 11,
   D3D12_VIDEO_DEC_CODEC_MJPEG_420 = 12,
   D3D12_VIDEO_DEC_CODEC_MJPEG_422 = 13,
   D3D12_VIDEO_DEC_CODEC_MJPEG_444 = 14,
   D3D12_VIDEO_DEC_CODEC_JPEG_420 = 15,
   D3D12_VIDEO_DEC_CODEC_JPEG_422 = 16,
   D3D12_VIDEO_DEC_CODEC_JPEG_444 = 17,
};

/* 编码格式名（日志与拒绝行用），与能力回答的 profile 名同字。表外的格式号回
 * "unknown"。 */
static inline const char *
d3d12_video_dec_codec_name(uint32_t codec)
{
   switch (codec) {
   case D3D12_VIDEO_DEC_CODEC_H264:
      return "H.264";
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN:
      return "HEVC Main";
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10:
      return "HEVC Main10";
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0:
      return "VP9 Profile 0";
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2:
      return "VP9 Profile 2";
   case D3D12_VIDEO_DEC_CODEC_AV1_MAIN:
      return "AV1 Main";
   case D3D12_VIDEO_DEC_CODEC_MPEG2:
      return "MPEG-2";
   case D3D12_VIDEO_DEC_CODEC_MPEG1:
      return "MPEG-1";
   case D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1:
      return "MPEG-2 and 1";
   case D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE:
      return "MPEG-4 Part 2 Simple";
   case D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE:
      return "MPEG-4 Part 2 Advanced Simple";
   case D3D12_VIDEO_DEC_CODEC_VP8:
      return "VP8";
   case D3D12_VIDEO_DEC_CODEC_MJPEG_420:
      return "MJPEG 4:2:0";
   case D3D12_VIDEO_DEC_CODEC_MJPEG_422:
      return "MJPEG 4:2:2";
   case D3D12_VIDEO_DEC_CODEC_MJPEG_444:
      return "MJPEG 4:4:4";
   case D3D12_VIDEO_DEC_CODEC_JPEG_420:
      return "JPEG 4:2:0";
   case D3D12_VIDEO_DEC_CODEC_JPEG_422:
      return "JPEG 4:2:2";
   case D3D12_VIDEO_DEC_CODEC_JPEG_444:
      return "JPEG 4:4:4";
   default:
      return "unknown";
   }
}

/* 一种编码格式的四份帧参数结构的大小（dxva.h 的结构）：图像参数、量化矩阵、
 * 片控制与霍夫曼表。没有该类结构的格式（VP9、AV1 没有量化矩阵，旧格式没有霍夫
 * 曼表，JPEG 没有片控制）与表外的格式号返回 0。 */
static inline void
d3d12_video_dec_struct_sizes(uint32_t codec, uint32_t *pic, uint32_t *qm,
                             uint32_t *slice, uint32_t *huff)
{
   uint32_t pic_size = 0, qm_size = 0, slice_size = 0, huff_size = 0;

   switch (codec) {
   case D3D12_VIDEO_DEC_CODEC_H264:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_H264);
      qm_size = (uint32_t)sizeof(DXVA_Qmatrix_H264);
      slice_size = (uint32_t)sizeof(DXVA_Slice_H264_Short);
      break;
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN:
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_HEVC);
      qm_size = (uint32_t)sizeof(DXVA_Qmatrix_HEVC);
      slice_size = (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
      break;
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0:
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_VP9);
      slice_size = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
      break;
   case D3D12_VIDEO_DEC_CODEC_AV1_MAIN:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_AV1);
      slice_size = (uint32_t)sizeof(DXVA_Tile_AV1);
      break;
   case D3D12_VIDEO_DEC_CODEC_MPEG2:
   case D3D12_VIDEO_DEC_CODEC_MPEG1:
   case D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1:
      /* 旧格式的图像参数一份共用：MPEG-1 与 MPEG-2 都交 DXVA_PictureParameters。 */
      pic_size = (uint32_t)sizeof(DXVA_PictureParameters);
      qm_size = (uint32_t)sizeof(DXVA_QmatrixData);
      slice_size = (uint32_t)sizeof(DXVA_SliceInfo);
      break;
   case D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE:
   case D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2);
      qm_size = (uint32_t)sizeof(DXVA_QmatrixData);
      slice_size = (uint32_t)sizeof(DXVA_SliceInfo);
      break;
   case D3D12_VIDEO_DEC_CODEC_VP8:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_VP8);
      slice_size = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
      break;
   case D3D12_VIDEO_DEC_CODEC_MJPEG_420:
   case D3D12_VIDEO_DEC_CODEC_MJPEG_422:
   case D3D12_VIDEO_DEC_CODEC_MJPEG_444:
   case D3D12_VIDEO_DEC_CODEC_JPEG_420:
   case D3D12_VIDEO_DEC_CODEC_JPEG_422:
   case D3D12_VIDEO_DEC_CODEC_JPEG_444:
      pic_size = (uint32_t)sizeof(DXVA_PicParams_MJPEG);
      qm_size = (uint32_t)sizeof(DXVA_QMatrix_MJPEG);
      huff_size = (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG);
      break;
   default:
      break;
   }

   if (pic != NULL)
      *pic = pic_size;
   if (qm != NULL)
      *qm = qm_size;
   if (slice != NULL)
      *slice = slice_size;
   if (huff != NULL)
      *huff = huff_size;
}

/* 把平面格式的子资源号拆成 mip、层与平面。子资源号按
 * MipSlice + ArraySlice × MipLevels + PlaneSlice × MipLevels × ArraySize 排；
 * 拆出的平面号不小于 planes（本驱动的输出格式是两平面或单平面）或层数、级数为
 * 0 时返回 0，
 * 三个出参仍按算式写出。 */
static inline int
d3d12_video_dec_subres_split_planes(uint32_t subresource, uint32_t mips,
                                    uint32_t layers, uint32_t planes,
                                    uint32_t *mip, uint32_t *layer,
                                    uint32_t *plane)
{
   uint32_t per_plane, rest;

   *mip = 0;
   *layer = 0;
   *plane = 0;
   if (mips == 0u || layers == 0u || planes == 0u)
      return 0;
   per_plane = mips * layers;
   if (per_plane == 0u || per_plane / mips != layers)
      return 0;

   *plane = subresource / per_plane;
   rest = subresource % per_plane;
   *mip = rest % mips;
   *layer = rest / mips;
   return *plane < planes;
}

/* 两平面格式的拆分：执行一侧取参考与输出平面的调用点都按两平面格式拆（这些格式
 * 在本模块只有 NV12 与 P010），单平面打包格式（YUY2）的输出在录制一侧按格式的
 * 平面数核。 */
static inline int
d3d12_video_dec_subres_split(uint32_t subresource, uint32_t mips,
                             uint32_t layers, uint32_t *mip, uint32_t *layer,
                             uint32_t *plane)
{
   return d3d12_video_dec_subres_split_planes(subresource, mips, layers, 2u, mip,
                                              layer, plane);
}

/* 一份帧参数：种类（0 图像参数、1 量化矩阵、2 片控制、3 霍夫曼表）、数据指针
 * 是否非空与字节数。种类 3 只有 JPEG 的六项收，其余格式出现即拒绝。 */
struct d3d12_video_dec_arg {
   uint32_t type;
   int has_data;
   uint64_t size;
};

/* 直方图的分量个数：与 WDK 头 d3d12umddi.h 的
 * D3D12DDI_VIDEO_DECODE_MAX_HISTOGRAM_COMPONENTS 同值。本头不包含 DDI 头，录制
 * 入口用 _Static_assert 核对。 */
#define D3D12_VIDEO_DEC_HIST_COMPONENTS 4u

/* 一个直方图分量的入参：缓冲给没给、资源是不是缓冲、缓冲的字节数与偏移。给了
 * 缓冲的项在录制时按分量能力、256 字节对齐与 1024 字节的范围核对。 */
struct d3d12_video_dec_hist_arg {
   int has_buffer;
   int is_buffer;
   uint32_t resource_type;
   uint64_t offset;
   uint64_t buffer_size;
};

/* 一帧录制要核对的取值：调用方从解码器、解码器堆、DDI 入参与资源对象取出之后
 * 填好。字段的"-1 表示没有"只有两个下标项用（ref_missing、ref_heap_bad）。 */
struct d3d12_video_dec_args {
   uint32_t codec;
   int decoder_ok;
   int heap_ok;
   int profile_match;
   uint32_t heap_codec;

   unsigned num_args;
   struct d3d12_video_dec_arg args[D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX];

   int bitstream_is_buffer;
   uint32_t bitstream_resource_type;
   uint64_t bitstream_offset;
   uint64_t bitstream_size;
   uint64_t bitstream_buffer_size;

   int output_ok;
   uint32_t output_format;
   uint32_t heap_format;
   uint32_t heap_width;
   uint32_t heap_height;
   uint32_t output_subresource;
   uint32_t output_mips;
   uint32_t output_layers;
   uint32_t output_planes;

   uint32_t ref_count;
   uint32_t heap_dpb;
   int32_t ref_missing;
   int32_t ref_heap_bad;

   /* 直方图的四个分量各一项。 */
   struct d3d12_video_dec_hist_arg hist[D3D12_VIDEO_DEC_HIST_COMPONENTS];

   /* 解码时转换的核对输入：Enable 为 0 时这一组不参与核对（输出宽高与参考
    * 纹理不看）。解码一侧的格式与尺寸取解码器堆的（heap_format、heap_width、
    * heap_height），输出的格式取目的资源的（output_format）。conv_pair_why 是
    * 调用方经 d3d12_video_process_pair_check 对两侧格式与颜色空间判定的结论
    * （通过时为 NULL）。 */
   int conversion_enable;
   uint32_t conv_decode_color_space;
   uint32_t conv_out_color_space;
   const char *conv_pair_why;
   uint32_t conv_out_width;
   uint32_t conv_out_height;
   int conv_ref_given;
   uint32_t conv_ref_format;
   uint32_t conv_ref_width;
   uint32_t conv_ref_height;
   int conv_ref_subresource_ok;
   uint32_t conv_ref_subresource;
   uint32_t conv_out_res_width;
   uint32_t conv_out_res_height;

   int decryption_present;
};

/* 核对一帧：通过返回 1、*why 置 NULL；拒绝返回 0、*why 置原因短词、*value 置出错的
 * 取值。why 与 value 不得为空（调用方都传局部变量的地址），a 不得为空。次序
 * 固定，第一处不合即停：
 *   1. 解码器与解码器堆非空且已建出（句柄与魔数）；
 *   2. 两个对象的 profile 相同（取值是解码器堆的编码格式号）；
 *   3. 编码格式有帧参数的结构大小；
 *   4. 帧参数个数 1～D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX；
 *   5. 每项种类 0～3、数据指针非空、字节数与该格式的结构大小相合（图像参数与
 *      量化矩阵恰好一份的结构，片控制是结构大小的正整数倍，霍夫曼表恰好一份的
 *      结构；没有量化矩阵的格式出现量化矩阵一项、没有霍夫曼表的格式出现种类 3、
 *      没有片控制结构的格式（JPEG）出现片控制一项，都按不合规拒绝）；
 *   6. 图像参数恰好一项、有片控制结构的格式片控制恰好一项、霍夫曼表至多一项；
 *   7. 码流是缓冲，偏移与字节数落在缓冲之内且字节数大于 0；
 *   8. 目的资源已建出；转换不开时它的格式等于解码器堆的格式（开转换时它是转换
 *      的目的，格式由第 12 项判）；
 *   9. 目的资源的子资源是本格式平面的平面 0 的 mip 0（两平面格式的平面数 2，单
 *      平面打包格式 1）；
 *  10. 参考个数不超过解码器堆的 DPB 个数、每项资源非空、给了堆的项是本模块
 *      的解码器堆；
 *  11. 直方图的四个分量：没有给缓冲的项偏移须为 0，给了的项要解码格式报直方图、
 *      分量在格式里、资源是缓冲、偏移按 256 对齐、偏移之后放得下一份 1024 字节；
 *  12. 转换：解码一侧的格式是 NV12 或 P010、两侧颜色空间与格式对通过、输出宽高
 *      非 0、为偶数且不大于解码宽高；参考纹理非空时它的格式等于解码格式、子资源
 *      是平面 0 的 mip 0、宽高不小于解码宽高；目的资源的宽高不小于输出宽高；
 *  13. 解密参数为空（能力报不支持）。
 * 第 1、2 项与能力回答的 profile 判定同源，第 8、10 项与建堆的核对同源，第 12
 * 项与类 3 的回答同源（d3d12_video_dec_conv_check）。 */
static inline int
d3d12_video_dec_check_args(const struct d3d12_video_dec_args *a,
                           const char **why, uint64_t *value)
{
   uint32_t pic_size, qm_size, slice_size, huff_size;
   unsigned i, pic_args = 0, slice_args = 0, huff_args = 0;
   uint32_t mip, layer, plane;

   *why = NULL;
   *value = 0;

   if (!a->decoder_ok) {
      *why = D3D12_VIDEO_DEC_WHY_DECODER;
      return 0;
   }
   if (!a->heap_ok) {
      *why = D3D12_VIDEO_DEC_WHY_HEAP;
      return 0;
   }
   if (!a->profile_match) {
      *why = D3D12_VIDEO_DEC_WHY_PROFILE;
      *value = a->heap_codec;
      return 0;
   }

   d3d12_video_dec_struct_sizes(a->codec, &pic_size, &qm_size, &slice_size,
                                &huff_size);
   if (pic_size == 0u) {
      *why = D3D12_VIDEO_DEC_WHY_CODEC;
      *value = a->codec;
      return 0;
   }

   if (a->num_args < 1u || a->num_args > D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX) {
      *why = D3D12_VIDEO_DEC_WHY_ARG_COUNT;
      *value = a->num_args;
      return 0;
   }

   for (i = 0; i < a->num_args; ++i) {
      const struct d3d12_video_dec_arg *arg = &a->args[i];

      if (arg->type > 3u) {
         *why = D3D12_VIDEO_DEC_WHY_ARG_TYPE;
         *value = arg->type;
         return 0;
      }
      if (!arg->has_data) {
         *why = D3D12_VIDEO_DEC_WHY_ARG_DATA;
         *value = i;
         return 0;
      }

      switch (arg->type) {
      case 0:
         if (arg->size != pic_size) {
            *why = D3D12_VIDEO_DEC_WHY_PIC_SIZE;
            *value = arg->size;
            return 0;
         }
         ++pic_args;
         break;
      case 1:
         /* 没有量化矩阵的格式（VP9、AV1、VP8）的 qm_size 为 0：这种格式带
          * Type=1、Size=0 的一项时 0 == 0 会判过，而录制一侧对 0 字节的副本
          * 回空、不置错，这一帧会既不记录也不写原因。按不合规拒绝。 */
         if (qm_size == 0u || arg->size != qm_size) {
            *why = D3D12_VIDEO_DEC_WHY_QM_SIZE;
            *value = arg->size;
            return 0;
         }
         break;
      case 2:
         /* JPEG 没有片控制结构（片位置在图像参数的 scanOffset 与 scanSize 里）：
          * 片控制项的字节数按"与该格式的片控制结构不合"拒绝。 */
         if (slice_size == 0u || arg->size == 0u ||
             arg->size % slice_size != 0u) {
            *why = D3D12_VIDEO_DEC_WHY_SLICE_SIZE;
            *value = arg->size;
            return 0;
         }
         ++slice_args;
         break;
      default:
         /* 种类 3 只有 JPEG 的六项收：其余格式的霍夫曼表大小为 0，出现即按种类
          * 不合规拒绝。JPEG 的表大小与结构不符按单独的原因拒绝。 */
         if (huff_size == 0u) {
            *why = D3D12_VIDEO_DEC_WHY_ARG_TYPE;
            *value = arg->type;
            return 0;
         }
         if (arg->size != huff_size) {
            *why = D3D12_VIDEO_DEC_WHY_HUFF_SIZE;
            *value = arg->size;
            return 0;
         }
         ++huff_args;
         break;
      }
   }
   if (pic_args != 1u) {
      *why = D3D12_VIDEO_DEC_WHY_PIC_COUNT;
      *value = pic_args;
      return 0;
   }
   if (slice_size != 0u && slice_args != 1u) {
      *why = D3D12_VIDEO_DEC_WHY_SLICE_COUNT;
      *value = slice_args;
      return 0;
   }
   if (huff_args > 1u) {
      *why = D3D12_VIDEO_DEC_WHY_HUFF_COUNT;
      *value = huff_args;
      return 0;
   }

   if (!a->bitstream_is_buffer) {
      *why = D3D12_VIDEO_DEC_WHY_BITSTREAM;
      *value = a->bitstream_resource_type;
      return 0;
   }
   if (a->bitstream_size == 0u ||
       a->bitstream_offset > a->bitstream_buffer_size ||
       a->bitstream_size > a->bitstream_buffer_size - a->bitstream_offset) {
      *why = D3D12_VIDEO_DEC_WHY_BITSTREAM_RANGE;
      *value = a->bitstream_offset + a->bitstream_size;
      return 0;
   }

   if (!a->output_ok) {
      *why = D3D12_VIDEO_DEC_WHY_OUTPUT;
      return 0;
   }
   if (!a->conversion_enable && a->output_format != a->heap_format) {
      *why = D3D12_VIDEO_DEC_WHY_OUTPUT_FORMAT;
      *value = a->output_format;
      return 0;
   }
   if (!d3d12_video_dec_subres_split_planes(
          a->output_subresource, a->output_mips, a->output_layers,
          a->output_planes, &mip, &layer, &plane) ||
       mip != 0u || plane != 0u) {
      *why = D3D12_VIDEO_DEC_WHY_OUTPUT_PLANE;
      *value = a->output_subresource;
      return 0;
   }

   if (a->ref_count > a->heap_dpb) {
      *why = D3D12_VIDEO_DEC_WHY_REF_COUNT;
      *value = a->ref_count;
      return 0;
   }
   if (a->ref_missing >= 0) {
      *why = D3D12_VIDEO_DEC_WHY_REF_RESOURCE;
      *value = (uint64_t)a->ref_missing;
      return 0;
   }
   if (a->ref_heap_bad >= 0) {
      *why = D3D12_VIDEO_DEC_WHY_REF_HEAP;
      *value = (uint64_t)a->ref_heap_bad;
      return 0;
   }

   /* 直方图：没有给缓冲的项不带偏移；给了的项按解码格式的能力位、分量、资源
    * 类型、256 字节的对齐与 1024 字节的范围判。 */
   for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
      const struct d3d12_video_dec_hist_arg *h = &a->hist[i];
      uint32_t components = 0u;

      if (!h->has_buffer) {
         if (h->offset != 0u) {
            *why = D3D12_VIDEO_DEC_WHY_HIST_OFFSET;
            *value = h->offset;
            return 0;
         }
         continue;
      }
      if (!d3d12_video_dec_hist_caps(a->heap_format, &components, NULL, NULL)) {
         *why = D3D12_VIDEO_DEC_WHY_HIST_FORMAT;
         *value = a->heap_format;
         return 0;
      }
      if ((components & (1u << i)) == 0u) {
         *why = D3D12_VIDEO_DEC_WHY_HIST_COMPONENT;
         *value = i;
         return 0;
      }
      if (!h->is_buffer) {
         *why = D3D12_VIDEO_DEC_WHY_HIST_RESOURCE;
         *value = h->resource_type;
         return 0;
      }
      if (h->offset % D3D12_VIDEO_DEC_HIST_OFFSET_ALIGN != 0u) {
         *why = D3D12_VIDEO_DEC_WHY_HIST_ALIGN;
         *value = h->offset;
         return 0;
      }
      /* 偏移已越过缓冲大小时取值写偏移本身：再加 1024 会在极大的偏移上回绕。 */
      if (h->offset > h->buffer_size) {
         *why = D3D12_VIDEO_DEC_WHY_HIST_SIZE;
         *value = h->offset;
         return 0;
      }
      if ((uint64_t)D3D12_VIDEO_DEC_HIST_BYTES > h->buffer_size - h->offset) {
         *why = D3D12_VIDEO_DEC_WHY_HIST_SIZE;
         *value = h->offset + D3D12_VIDEO_DEC_HIST_BYTES;
         return 0;
      }
   }

   /* 转换：格式与尺寸的判定取规则头（与类 3 的回答同一份），参考纹理与目的
    * 资源另核。取值按原因写一侧的数：格式、颜色空间或尺寸。 */
   if (a->conversion_enable) {
      const char *conv_why = NULL;

      if (!d3d12_video_dec_conv_check(a->heap_format, a->output_format,
                                      a->conv_pair_why, a->heap_width,
                                      a->heap_height, a->conv_out_width,
                                      a->conv_out_height, &conv_why)) {
         *why = conv_why;
         /* 除规则头自己的四项，conv_why 还可能是共用判定的 "input-format"、
          * "output-format"、"color-space" 与 "size"；取值写那一侧的格式、颜色
          * 空间或尺寸。 */
         if (strcmp(conv_why, D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT) == 0 ||
             strcmp(conv_why, "input-format") == 0) {
            *value = a->heap_format;
         } else if (strcmp(conv_why, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT) ==
                    0) {
            *value = a->output_format;
         } else if (strcmp(conv_why, D3D12_VIDEO_DEC_WHY_CONV_COLOR_SPACE) == 0) {
            *value = a->conv_decode_color_space;
         } else if (strcmp(conv_why, "size") == 0) {
            *value = a->heap_width;
         } else if (strcmp(conv_why, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE) == 0) {
            *value = a->conv_out_width == 0u || (a->conv_out_width & 1u) != 0u
                        ? a->conv_out_width
                        : a->conv_out_height;
         } else if (strcmp(conv_why, D3D12_VIDEO_DEC_POST_WHY_UPSCALE) == 0) {
            *value = a->conv_out_width > a->heap_width ? a->conv_out_width
                                                       : a->conv_out_height;
         } else {
            *value = a->conv_out_width;
         }
         return 0;
      }
      if (a->conv_ref_given) {
         if (a->conv_ref_format != a->heap_format) {
            *why = D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_FORMAT;
            *value = a->conv_ref_format;
            return 0;
         }
         if (!a->conv_ref_subresource_ok) {
            *why = D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SUBRESOURCE;
            *value = a->conv_ref_subresource;
            return 0;
         }
         if (a->conv_ref_width < a->heap_width ||
             a->conv_ref_height < a->heap_height) {
            *why = D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SIZE;
            *value = a->conv_ref_width < a->heap_width ? a->conv_ref_width
                                                       : a->conv_ref_height;
            return 0;
         }
      }
      if (a->conv_out_res_width < a->conv_out_width) {
         *why = D3D12_VIDEO_DEC_WHY_CONV_OUTPUT_SIZE;
         *value = a->conv_out_res_width;
         return 0;
      }
      if (a->conv_out_res_height < a->conv_out_height) {
         *why = D3D12_VIDEO_DEC_WHY_CONV_OUTPUT_SIZE;
         *value = a->conv_out_res_height;
         return 0;
      }
   }

   if (a->decryption_present) {
      *why = D3D12_VIDEO_DEC_WHY_DECRYPTION;
      *value = 1u;
      return 0;
   }
   return 1;
}

/* ---- 一帧结果的判定 -------------------------------------------------------- */

/* 解码状态：与 WDK 头 d3d12umddi.h 的 D3D12DDI_VIDEO_DECODE_STATUS_0020 同值。
 * 本头不包含 DDI 头：五个取值由 d3d12_video_dec.c 用 _Static_assert 核对。 */
#define D3D12_VIDEO_DEC_STATUS_OK 0u
#define D3D12_VIDEO_DEC_STATUS_CONTINUE 1u
#define D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY 2u
#define D3D12_VIDEO_DEC_STATUS_RESTART 3u
#define D3D12_VIDEO_DEC_STATUS_RATE_EXCEEDED 4u

/* 设备已移除时没有状态可写：这一帧的结果留在记录里，应用随后从设备丢失的路径
 * 得到错误，查询统计的前提已经不成立。 */
#define D3D12_VIDEO_DEC_STATUS_NONE 0xFFFFFFFFu

/* 一帧的结局码（vcore_c.h 的 VcoreCDecResult）到解码状态。
 *
 * OK 就是成功。REJECTED 的帧没有解出画面、后续帧可以继续，按"可继续、不显示"
 * 报：应用丢弃这一帧。FAILED 在已经提交、参考有效的几步上表示"画面可能不对但
 * 状态流不受影响"，报"可继续"：10 位转换（P010）、视频到 3D 的等待（video->3D）、
 * 解码之后的后处理（post，直方图）与旧格式的原生缓冲到应用表面的拷贝（native-copy，
 * 作业已解完、原生缓冲与参考有效，只是应用表面没有更新）；其余失败（组库输入、
 * 提交、等待、JPEG 的色度填充）这一帧没有交给视频单元或提交失败，报"可继续、不
 * 显示"。OUT_OF_MEMORY 报"重启"：这一帧的解码器状态不可信，应用从随机访问点重来。
 * 设备丢失没有状态（见 D3D12_VIDEO_DEC_STATUS_NONE）。
 *
 * stage 取公共层 VideoCoreDecOutcome::stage（失败时报出的那一步），后处理报
 * "post"；为 NULL 时按"其余失败"处理。 */
static inline uint32_t
d3d12_video_dec_status_of(uint32_t outcome, const char *stage)
{
   switch (outcome) {
   case 0u: /* VCORE_C_DEC_OK */
      return D3D12_VIDEO_DEC_STATUS_OK;
   case 1u: /* VCORE_C_DEC_REJECTED */
      return D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY;
   case 2u: /* VCORE_C_DEC_FAILED */
      if (stage != NULL &&
          (strcmp(stage, "P010") == 0 || strcmp(stage, "video->3D") == 0 ||
           strcmp(stage, "post") == 0 || strcmp(stage, "native-copy") == 0))
         return D3D12_VIDEO_DEC_STATUS_CONTINUE;
      return D3D12_VIDEO_DEC_STATUS_CONTINUE_SKIP_DISPLAY;
   case 3u: /* VCORE_C_DEC_OUT_OF_MEMORY */
      return D3D12_VIDEO_DEC_STATUS_RESTART;
   default: /* VCORE_C_DEC_DEVICE_LOST 与表外的取值 */
      return D3D12_VIDEO_DEC_STATUS_NONE;
   }
}

/* 一帧的宏块数：宽高按 16 像素取整之后的块数。失败的帧取解码器堆的样本宽高
 * （整帧），解成的帧取码流的编码尺寸（见下面的两个取法）。 */
static inline uint64_t
d3d12_video_dec_mb_count(uint32_t width, uint32_t height)
{
   return (uint64_t)((width + 15u) / 16u) * (uint64_t)((height + 15u) / 16u);
}

/* 本帧码流的编码尺寸（像素），按编码格式从图像参数的副本取。H.264 与 MPEG-1/2
 * 的宏块数直接是图像参数里的宏块宽高；HEVC 的编码尺寸是块数乘最小编码块的边长；
 * VP9、AV1、MPEG-4 Part 2、VP8 与 JPEG 的图像参数带像素宽高，按 16 取整之后算
 * 块数（JPEG 的宽为 0 时这一帧的编码尺寸不可得，返回 0）。表外的格式号或 pic 为空
 * 时返回 0。 */
static inline uint64_t
d3d12_video_dec_coded_mb_count(uint32_t codec, const void *pic)
{
   if (pic == NULL)
      return 0u;

   switch (codec) {
   case D3D12_VIDEO_DEC_CODEC_H264: {
      const DXVA_PicParams_H264 *p = (const DXVA_PicParams_H264 *)pic;

      return (uint64_t)((uint32_t)p->wFrameWidthInMbsMinus1 + 1u) *
             (uint64_t)((uint32_t)p->wFrameHeightInMbsMinus1 + 1u);
   }
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN:
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10: {
      const DXVA_PicParams_HEVC *p = (const DXVA_PicParams_HEVC *)pic;
      const uint32_t log2min = (uint32_t)p->log2_min_luma_coding_block_size_minus3 +
                               3u;

      return d3d12_video_dec_mb_count((uint32_t)p->PicWidthInMinCbsY
                                          << (log2min & 31u),
                                      (uint32_t)p->PicHeightInMinCbsY
                                          << (log2min & 31u));
   }
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0:
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2: {
      const DXVA_PicParams_VP9 *p = (const DXVA_PicParams_VP9 *)pic;

      return d3d12_video_dec_mb_count(p->width, p->height);
   }
   case D3D12_VIDEO_DEC_CODEC_AV1_MAIN: {
      const DXVA_PicParams_AV1 *p = (const DXVA_PicParams_AV1 *)pic;

      return d3d12_video_dec_mb_count(p->width, p->height);
   }
   case D3D12_VIDEO_DEC_CODEC_MPEG2:
   case D3D12_VIDEO_DEC_CODEC_MPEG1:
   case D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1: {
      const DXVA_PictureParameters *p = (const DXVA_PictureParameters *)pic;

      return (uint64_t)((uint32_t)p->wPicWidthInMBminus1 + 1u) *
             (uint64_t)((uint32_t)p->wPicHeightInMBminus1 + 1u);
   }
   case D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE:
   case D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE: {
      const DXVA_PicParams_MPEG4_PART2 *p =
         (const DXVA_PicParams_MPEG4_PART2 *)pic;

      return d3d12_video_dec_mb_count(p->vop_width, p->vop_height);
   }
   case D3D12_VIDEO_DEC_CODEC_VP8: {
      const DXVA_PicParams_VP8 *p = (const DXVA_PicParams_VP8 *)pic;

      return d3d12_video_dec_mb_count(p->width, p->height);
   }
   case D3D12_VIDEO_DEC_CODEC_MJPEG_420:
   case D3D12_VIDEO_DEC_CODEC_MJPEG_422:
   case D3D12_VIDEO_DEC_CODEC_MJPEG_444:
   case D3D12_VIDEO_DEC_CODEC_JPEG_420:
   case D3D12_VIDEO_DEC_CODEC_JPEG_422:
   case D3D12_VIDEO_DEC_CODEC_JPEG_444: {
      const DXVA_PicParams_MJPEG *p = (const DXVA_PicParams_MJPEG *)pic;

      if (p->width == 0u)
         return 0u;
      return d3d12_video_dec_mb_count(p->width, p->height);
   }
   default:
      return 0u;
   }
}

/* ---- 编码格式到两个队列角色 ------------------------------------------------ */

/* 本头不包含队列的规则头（那份头包含本头），角色的数值写在这里，与
 * d3d12_video_queue_rules.h 的 enum d3d12_video_role 的一致由执行一侧的编译期
 * 断言核对。 */
#define D3D12_VIDEO_DEC_ROLE_SHADOW_MAIN 2u
#define D3D12_VIDEO_DEC_ROLE_SHADOW_AUX 3u
#define D3D12_VIDEO_DEC_ROLE_SHADOW_LEG 6u
#define D3D12_VIDEO_DEC_ROLE_SHADOW_JPG 7u

/* 一种编码格式的两个队列角色：home 是解出的帧所在块建在哪个上下文的映射里，
 * job 是作业提交到哪个单元。H.264、HEVC、VP9 的两份都是主上下文的影子；AV1 的
 * home 在 VDPU381 的影子、job 在 VDPU981 的影子；旧格式六项两份都是 VDPU121
 * 的影子；JPEG 六项两份都是 RKJPEGD 的影子（公共层对这两类要求两份相同）。表外
 * 的格式号返回 0，两个出参不写。 */
static inline int
d3d12_video_dec_roles_of(uint32_t codec, uint32_t *home, uint32_t *job)
{
   switch (codec) {
   case D3D12_VIDEO_DEC_CODEC_H264:
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN:
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10:
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0:
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2:
      *home = D3D12_VIDEO_DEC_ROLE_SHADOW_MAIN;
      *job = D3D12_VIDEO_DEC_ROLE_SHADOW_MAIN;
      return 1;
   case D3D12_VIDEO_DEC_CODEC_AV1_MAIN:
      *home = D3D12_VIDEO_DEC_ROLE_SHADOW_MAIN;
      *job = D3D12_VIDEO_DEC_ROLE_SHADOW_AUX;
      return 1;
   case D3D12_VIDEO_DEC_CODEC_MPEG2:
   case D3D12_VIDEO_DEC_CODEC_MPEG1:
   case D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1:
   case D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE:
   case D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE:
   case D3D12_VIDEO_DEC_CODEC_VP8:
      *home = D3D12_VIDEO_DEC_ROLE_SHADOW_LEG;
      *job = D3D12_VIDEO_DEC_ROLE_SHADOW_LEG;
      return 1;
   case D3D12_VIDEO_DEC_CODEC_MJPEG_420:
   case D3D12_VIDEO_DEC_CODEC_MJPEG_422:
   case D3D12_VIDEO_DEC_CODEC_MJPEG_444:
   case D3D12_VIDEO_DEC_CODEC_JPEG_420:
   case D3D12_VIDEO_DEC_CODEC_JPEG_422:
   case D3D12_VIDEO_DEC_CODEC_JPEG_444:
      *home = D3D12_VIDEO_DEC_ROLE_SHADOW_JPG;
      *job = D3D12_VIDEO_DEC_ROLE_SHADOW_JPG;
      return 1;
   default:
      return 0;
   }
}

#endif /* D3D12_VIDEO_DEC_RULES_H */
