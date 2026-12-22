/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCaps.h --
 *    D3D11 视频能力（VID-D11V-CAPS）的纯逻辑判定。
 *    入口（VideoCaps.cpp）按本头回答视频设备的 profile 枚举、解码配置、
 *    解码缓冲信息、尺寸核对与 QueryVideoCapabilities。本头只做不依赖运行时的
 *    换算与判定，电脑上逐值单测（VideoCaps_test.cpp，登记在
 *    src/rockchip/vcore/meson.build）。
 *
 *    依赖：标准头与 dxva.h（取解码结构的真实字节大小：H.264 的
 *    DXVA_PicParams_H264 / DXVA_Qmatrix_H264 / DXVA_Slice_H264_Short，HEVC 的
 *    DXVA_PicParams_HEVC / DXVA_Qmatrix_HEVC / DXVA_Slice_HEVC_Short，VP9 的
 *    DXVA_PicParams_VP9 / DXVA_Slice_VPx_Short，AV1 的 DXVA_PicParams_AV1 /
 *    DXVA_Tile_AV1；VP9 与 AV1 只用图像参数、片（tile）控制与码流三类缓冲，
 *    没有量化矩阵。VDPU121 的旧格式用 MPEG 系的 DXVA_PictureParameters /
 *    DXVA_QmatrixData / DXVA_SliceInfo、MPEG-4 的 DXVA_PicParams_MPEG4_PART2 与
 *    VP8 的 DXVA_PicParams_VP8 / DXVA_Slice_VPx_Short）。dxva.h 用到 <windows.h>
 *    的基本类型，包含本头前
 *    先有 <windows.h>（驱动侧经 DriverIncludes.h、单测侧自己包含）。不引 WDK
 *    的 d3d10umddi.h：DDI 的枚举与配置结构按原值写出并注明出处，VideoCaps.cpp
 *    用 static_assert 对齐。
 *
 *    覆盖五块：
 *      1. profile 表与"要报哪些、每行为何不报"。H.264、HEVC Main / Main10、
 *         VP9 profile 0 / 2 与 AV1 Main 的寄存器库与输出就绪。HEVC Main10 与 VP9
 *         profile 2 只报 P010 输出（解码单元写紧凑 10 位，结束帧之后转成 P010）；
 *         AV1 Main 报 NV12 与 P010 两种输出（8 位码流写 NV12，10 位码流写 P010，
 *         都由 VDPU981 的后处理器直接写两个平面）。解码 profile 还要该格式所在的
 *         视频单元有节点（节点映射：打开适配器时按节点元数据的名字记下各单元的
 *         节点序；H.264、HEVC、VP9 在 VDPU381，AV1 在 VDPU981）、0xE08 读数表明
 *         视频在运行与专利开关为开才报：H.264 受 VideoDecodeH264 管，HEVC 两行受
 *         VideoDecodeHevc 管，VP9 与 AV1 没有专利开关。表里另有 VDPU121 的六行
 *         （MPEG-2、MPEG-1、MPEG-2 与 1、MPEG-4 Part 2 Simple、Advanced Simple 无
 *         GMC、VP8）：寄存器库与两个接口的接线已就绪，报出与否按 CodecNodeAvailable
 *         （VDPU121 的单元有节点即报，只看本单元，不要求 VDPU381 的节点与
 *         VideoEnable）；主上下文单元与第 3～5 块的按格式事实按格式回答（主上下文
 *         取 VDPU121 本单元、ConfigBitstreamRaw = 1、缓冲类型与大小、尺寸
 *         48 × 48～1920 × 1088 与像素率 1088p60），值与解码器状态头的
 *         LegacyBufferSetRule 及寄存器库的布局常量同值，单测逐项锁定。表尾另有
 *         rkjpegd 的六行（MJPEG_VLD_420/422/444、JPEG_VLD_420/422/444）：主上下文
 *         取 RKJPEGD 本单元、ConfigBitstreamRaw = 1、四类缓冲（图像参数、量化矩阵、
 *         码流、霍夫曼表）、尺寸 16 × 16～4096 × 4096，422 两行另收 YUY2 输出。
 *         D3D9 没有霍夫曼表缓冲类型与 JPEG 的 GUID，这六行在表里标 d3d9 为假，
 *         D3D9 一侧的计划按这一列过滤。
 *      2. 专利开关的常量与"缺省关"判定：值名 VideoDecodeH264、VideoDecodeHevc，
 *         适配器键 REG_DWORD；值不存在为关、1 为开、其它值按关。读适配器键、
 *         类型核对与回调缺失在 VideoCaps.cpp 的解析里，本头只判一个读数"存不存在 + 取值"。
 *         VideoCaps.cpp 的接线映射（ParseAdapterRegistrySwitch 的读数 → 这里的入参、
 *         0xE08 一次转义的结果 → VideoState、每行状态的汇总短词）也放本头，
 *         纯输入纯输出、电脑上逐值单测（时机未到与回调缺失按关）。视频处理另有
 *         一个同键的 VideoVpHw：只有读到 DWORD 且值为 0 时为关，其余都为开
 *         （VpHwAllowed，缺省打开）。
 *      3. 解码配置：三个加密 GUID 取 DXVA_NoEncrypt、其余字段 0；按格式取
 *         ConfigBitstreamRaw：H.264 为 2（寄存器库只收短片格式），HEVC、VP9、
 *         AV1 与 VDPU121 的六种旧格式为 1（DXVA 规范：1 表示码流缓冲是原始码流，
 *         VLD 配置；Chromium 选这几种格式的解码配置要求 1；HEVC 的短片格式与 1
 *         同义，片控制是 DXVA_Slice_HEVC_Short）。
 *      4. 解码缓冲信息：H.264 与 HEVC 四类（图像参数、量化矩阵、片控制、码流）；
 *         VP9 三类（图像参数 DXVA_PicParams_VP9、片控制 DXVA_Slice_VPx_Short、
 *         码流）；AV1 三类（图像参数 DXVA_PicParams_AV1、tile 控制 128 项
 *         DXVA_Tile_AV1、码流）。VDPU121 的六种旧格式：MPEG 系四类（图像参数
 *         DXVA_PictureParameters 或 DXVA_PicParams_MPEG4_PART2、量化矩阵
 *         DXVA_QmatrixData、片控制 544 项 DXVA_SliceInfo、码流），VP8 三类（图像
 *         参数 DXVA_PicParams_VP8、片控制 1 项 DXVA_Slice_VPx_Short、码流，没有
 *         量化矩阵）。rkjpegd 四类（图像参数 DXVA_PicParams_MJPEG、量化矩阵
 *         DXVA_QMatrix_MJPEG、码流、霍夫曼表 DXVA_HuffmanTable_MJPEG；没有片
 *         控制）。码流算式各格式相同；旧格式的片控制与码流按 1920 × 1088 的
 *         上界给固定值，JPEG 的码流按 4096 × 4096 的上界给固定值。尺寸公式见下面
 *         的函数。
 *      5. 尺寸核对与 QUERY_DECODER_CAPS 的答复：H.264 宽高 64～16384 且为偶数，
 *         像素率不超过 7680 × 4320 × 30 帧每秒答 0；HEVC 与 VP9 宽 64～8192、
 *         高 64～4352，像素率不超过 7680 × 4320 × 60 帧每秒答 0；AV1 宽 64～4096、
 *         高 64～2304，像素率不超过 4096 × 2304 × 60 帧每秒答 0；VDPU121 的六种
 *         旧格式宽高 48～1920 × 48～1088，像素率不超过 1920 × 1088 × 60 帧每秒答
 *         0；JPEG 宽高 16～4096，没有吞吐数据，界内一律答 0；超过界答
 *         NON_REAL_TIME，尺寸超范围答 UNSUPPORTED。下采样与直方图的查询答不支持。
 *         加密类型先判：pCryptoType 不为空且不是 DXVA_NoEncrypt 时答 UNSUPPORTED
 *         （DecoderCapsCryptoAllowed），不看尺寸与像素率。
 */
// 文档：VID-D11V-CAPS

#ifndef D3D10UMD_VIDEO_CAPS_H
#define D3D10UMD_VIDEO_CAPS_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 接线映射要用适配器键开关的读数类型 RegSwitchRead 与解析
 * ParseAdapterRegistrySwitch；UmdPolicy.h 只含标准头与本目录的 TileLayout.h，
 * 不拉 WDK / windows.h，纯逻辑单测（VideoCaps_test.cpp）仍然编译。 */
#include "UmdPolicy.h"

/* dxva.h 里本头只用解码结构：H.264 的 DXVA_PicParams_H264 /
 * DXVA_Qmatrix_H264 / DXVA_Slice_H264_Short，VP9 的 DXVA_PicParams_VP9 /
 * DXVA_Slice_VPx_Short。VP9 只用图像参数、片控制与码流三类缓冲，没有量化矩阵。
 * 先定义 SAMPLEFORMAT、DEINTERLACE、PROCAMPCONTROL 三段的内部包含宏，把这三段
 * 跳过：其中 DXVAColorMask 用负值左移，clang-cl 在 C++ 下判为非常量表达式。
 * 解码段（__DIRECTX_VA_DECODER__）保留。dxva.h 仍需 <windows.h> 的基本类型
 * （包含本头前先有 <windows.h>）。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__
#include <dxva.h>

namespace d3d10umd_vidcaps {

/* ------------------------------------------------------------------ */
/* GUID 聚合                                                           */
/* ------------------------------------------------------------------ */

/* 与 Windows 的 GUID / D3D11_1DDI 各结构里的 Guid 字段同布局
 * [SDK: shared/guiddef.h]。本头按值比较，不引用 dxva.h 里 DEFINE_GUID 生成的
 * 外部符号（那要链接 uuid/dxva2 库，纯逻辑单测与驱动 DLL 都不链；取一次
 * 这类符号的地址同样会在链接处断掉，arm64 实测）。VideoCaps.cpp 把
 * 这些值原样写进 DDI 字段，并 static_assert 本头的枚举、布局对照与 SDK 逐位
 * 一致；字面量与 dxva.h 的 DXVA_Mode* / DXVA_NoEncrypt 的逐分量核对在
 * VideoCaps_test.cpp（那份单测只读常量，不取这些符号的地址）。 */
struct CapsGuid {
   uint32_t a;
   uint16_t b;
   uint16_t c;
   uint8_t  d[8];
};

constexpr bool
GuidEqual(const CapsGuid &x, const CapsGuid &y)
{
   if (x.a != y.a || x.b != y.b || x.c != y.c)
      return false;
   for (int i = 0; i < 8; ++i)
      if (x.d[i] != y.d[i])
         return false;
   return true;
}

/* DXVA_NoEncrypt：无加密 [SDK: um/dxva.h]。 */
constexpr CapsGuid GUID_NO_ENCRYPT =
   { 0x1b81bed0, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };

/* ------------------------------------------------------------------ */
/* 1. profile 表                                                       */
/* ------------------------------------------------------------------ */

enum Codec {
   CODEC_H264,
   CODEC_HEVC_MAIN,
   CODEC_HEVC_MAIN10,
   CODEC_VP9_PROFILE0,
   CODEC_VP9_PROFILE2,
   CODEC_AV1_MAIN,
   CODEC_MPEG2,
   CODEC_MPEG1,
   CODEC_MPEG2AND1,
   CODEC_MPEG4_SP,
   CODEC_MPEG4_ASP,
   CODEC_VP8,
   CODEC_MJPEG_420,
   CODEC_MJPEG_422,
   CODEC_MJPEG_444,
   CODEC_JPEG_420,
   CODEC_JPEG_422,
   CODEC_JPEG_444,
   CODEC_COUNT,
};

enum { OUTPUT_FORMAT_NV12 = 103, OUTPUT_FORMAT_P010 = 104, OUTPUT_FORMAT_YUY2 = 107 };

/* 视频单元号，与 rk3588gpu_wddm.h 的 RKG_VID_SUB_UNIT_* 同值（VideoCaps.cpp 用
 * static_assert 核对；本头不包含契约头，纯逻辑单测只加本目录的头路径）。内核按
 * 起来了的单元依次编节点序，单元号不随节点序变。 */
enum VideoUnit {
   VIDEO_UNIT_VDPU381 = 1,  /* H.264、HEVC、VP9 解码（vdec0） */
   VIDEO_UNIT_VDPU981 = 2,  /* AV1 解码 */
   VIDEO_UNIT_VEPU580 = 3,  /* 编码核 0 */
   VIDEO_UNIT_VDPU121 = 4,  /* MPEG-1/2、MPEG-4、H.263、VP8 解码 */
   VIDEO_UNIT_RKJPEGD = 5,  /* JPEG 解码 */
   VIDEO_UNIT_VEPU121 = 6,  /* 四核 JPEG 编码：编码单元，本驱动用户态不建它的上下文，
                             * 名字表里没有名字（节点不收） */
   VIDEO_UNIT_RGA3 = 7,     /* RGA3：两核二维加速，视频处理分流用 */
   VIDEO_UNIT_IEP2 = 8,     /* IEP2：硬件去隔行（I5O2 运动自适应），视频处理用 */
};
enum { VIDEO_UNIT_COUNT = 8 };

/* 一行的状态：报出，或因六种原因之一不报。 */
enum RowStatus {
   ROW_REPORTED,          /* 报 */
   ROW_LIB_NOT_READY,     /* 寄存器库未就绪 */
   ROW_OUTPUT_NOT_READY,  /* 输出格式未就绪（留给新格式接入期间用） */
   ROW_NODE_UNAVAILABLE,  /* 视频节点不可用（0xE08 读数不满足） */
   ROW_SWITCH_OFF,        /* 专利开关关 / 缺省关 */
   ROW_D3D9_UNSUPPORTED,  /* 这一行只在 D3D11 一侧报出，D3D9 一侧的计划把它滤掉 */
   ROW_D3D12_UNSUPPORTED, /* D3D12 没有定义这个 profile，D3D12 一侧的计划把它滤掉 */
};

/* profile 表一行：GUID、编码格式、输出格式、开关名（无开关为空）、缺省是否报、
 * 寄存器库是否就绪、输出格式是否就绪、第二种输出格式、D3D9 一侧报不报。HEVC 两行
 * 共用一个开关 VideoDecodeHevc。HEVC Main10 与 VP9 profile 2 的输出是 P010（紧凑
 * 10 位在结束帧之后转成 P010）。AV1 Main 一个 profile 覆盖 8 位与 10 位，两种输出
 * 都收。d3d9 为假的行只在 D3D11 一侧报出：D3D9 的 DXVA2 没有霍夫曼表缓冲类型
 * （D3DDDIFMT 的压缩缓冲止于 158），JPEG 的码流交不进解码器。 */
struct ProfileRow {
   Codec       codec;
   uint32_t    unit;         /* 解码该格式的视频单元（VideoUnit），按节点映射取它的节点序 */
   CapsGuid    guid;
   const char *enc;          /* 编码格式名 */
   uint32_t    outputFormat; /* DXGI 输出格式 [SDK: shared/dxgiformat.h] */
   const char *switchName;   /* 专利开关值名；无开关为 0 */
   bool        defaultReport;
   bool        libReady;     /* 本编码的寄存器库是否就绪 */
   bool        outputReady;  /* 该 profile 的解码输出路径是否就绪 */
   uint32_t    outputFormatAlt; /* 第二种输出格式；0 = 只有 outputFormat 一种 */
   bool        d3d9;         /* D3D9 一侧报不报这一行 */
};

/* 前六个 profile 的 GUID 取自 dxva.h；H.264 行用 DXVA_ModeH264_E，
 * 与 D3D11 的 D3D11_DECODER_PROFILE_H264_VLD_NOFGT 同值 [SDK: um/dxva.h]。
 * HEVC / AV1 的 GUID 与同名 DXVA_Mode* 一致。AV1 Main 行（DXVA_ModeAV1_VLD_Profile0）
 * 的主输出格式是 NV12，另收 P010（outputFormatAlt）：8 位码流经后处理器写 NV12，
 * 10 位码流写 P010；输出纹理与码流位深不符时解码器在结束帧写原因拒绝。
 *
 * H.264 行同样收两种输出格式，理由同一：Windows 的 H.264 解码 profile 表里没有
 * High10 的 GUID（d3d11.h 只有 _H264_VLD_NOFGT/_FGT、_WITHFMOASO_NOFGT、_STEREO_
 * 两项与 _MULTIVIEW_NOFGT，dxva.h 的 DXVA_ModeH264_A～F 同理 [SDK: um/d3d11.h、
 * um/dxva.h]，10.0.26100 版），位深与色度不进 GUID：应用按同一个 VLD GUID 建解码器，
 * 再用 CheckVideoDecoderFormat 挑输出纹理的格式。因此 10 位 H.264 经同一行报 P010
 * 输出（紧凑 10 位在结束帧之后转成 P010），单色 4:0:0 走 NV12 并把色度平面填 0x80
 * （硬件只写亮度）。输出纹理与码流位深不符（10 位码流配 NV12、8 位码流配 P010）时解
 * 码器在结束帧写原因拒绝，与 AV1 同一口径。4:2:2 与 4:4:4 仍不报：4:2:2 的解码输出
 * 还没做，4:4:4 硬件没有。 */
constexpr ProfileRow PROFILE_TABLE[CODEC_COUNT] = {
   { CODEC_H264, VIDEO_UNIT_VDPU381, { 0x1b81be68, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } },
     "H.264", OUTPUT_FORMAT_NV12, "VideoDecodeH264", false, true, true, OUTPUT_FORMAT_P010, true },
   { CODEC_HEVC_MAIN, VIDEO_UNIT_VDPU381, { 0x5b11d51b, 0x2f4c, 0x4452, { 0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0 } },
     "HEVC Main", OUTPUT_FORMAT_NV12, "VideoDecodeHevc", false, true, true, 0u, true },
   { CODEC_HEVC_MAIN10, VIDEO_UNIT_VDPU381, { 0x107af0e0, 0xef1a, 0x4d19, { 0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13 } },
     "HEVC Main10", OUTPUT_FORMAT_P010, "VideoDecodeHevc", false, true, true, 0u, true },
   { CODEC_VP9_PROFILE0, VIDEO_UNIT_VDPU381, { 0x463707f8, 0xa1d0, 0x4585, { 0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e } },
     "VP9 Profile 0", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   { CODEC_VP9_PROFILE2, VIDEO_UNIT_VDPU381, { 0xa4c749ef, 0x6ecf, 0x48aa, { 0x84, 0x48, 0x50, 0xa7, 0xa1, 0x16, 0x5f, 0xf7 } },
     "VP9 Profile 2", OUTPUT_FORMAT_P010, 0, true, true, true, 0u, true },
   { CODEC_AV1_MAIN, VIDEO_UNIT_VDPU981, { 0xb8be4ccb, 0xcf53, 0x46ba, { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a } },
     "AV1 Main", OUTPUT_FORMAT_NV12, 0, true, true, true, OUTPUT_FORMAT_P010, true },
   /* VDPU121 的六行排在已报出的六行之后（报出的次序按表序，前六行的位置不变）。
    * GUID 取自 d3d11.h 的 D3D11_DECODER_PROFILE_MPEG2_VLD、_MPEG1_VLD、
    * _MPEG2and1_VLD [SDK: um/d3d11.h]、_MPEG4PT2_VLD_SIMPLE、
    * _MPEG4PT2_VLD_ADVSIMPLE_NOGMC [SDK: um/d3d11.h] 与 _VP8_VLD
    * [SDK: um/d3d11.h]。libReady 为真：寄存器库与解码器状态已就绪、两个
    * 接口（D3D11 与 D3D9 的 DXVA2）都已接线；报出与否按 CodecNodeAvailable——
    * VDPU121 的单元有节点时报出，没有节点时报 node-unavailable（与库就绪前的
    * 不同：那会让该侧的应用选中、到建解码器时才失败）。 */
   { CODEC_MPEG2, VIDEO_UNIT_VDPU121, { 0xee27417f, 0x5e28, 0x4e65, { 0xbe, 0xea, 0x1d, 0x26, 0xb5, 0x08, 0xad, 0xc9 } },
     "MPEG-2", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   { CODEC_MPEG1, VIDEO_UNIT_VDPU121, { 0x6f3ec719, 0x3735, 0x42cc, { 0x80, 0x63, 0x65, 0xcc, 0x3c, 0xb3, 0x66, 0x16 } },
     "MPEG-1", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   { CODEC_MPEG2AND1, VIDEO_UNIT_VDPU121, { 0x86695f12, 0x340e, 0x4f04, { 0x9f, 0xd3, 0x92, 0x53, 0xdd, 0x32, 0x74, 0x60 } },
     "MPEG-2 and 1", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   { CODEC_MPEG4_SP, VIDEO_UNIT_VDPU121, { 0xefd64d74, 0xc9e8, 0x41d7, { 0xa5, 0xe9, 0xe9, 0xb0, 0xe3, 0x9f, 0xa3, 0x19 } },
     "MPEG-4 Part 2 Simple", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   { CODEC_MPEG4_ASP, VIDEO_UNIT_VDPU121, { 0xed418a9f, 0x010d, 0x4eda, { 0x9a, 0xe3, 0x9a, 0x65, 0x35, 0x8d, 0x8d, 0x2e } },
     "MPEG-4 Part 2 Advanced Simple", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   { CODEC_VP8, VIDEO_UNIT_VDPU121, { 0x90b899ea, 0x3a62, 0x4705, { 0x88, 0xb3, 0x8d, 0xf0, 0x4b, 0x27, 0x44, 0xe7 } },
     "VP8", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, true },
   /* rkjpegd 的六行排在表尾（次序 MJPEG 的 420、422、444，再 JPEG 的 420、422、
    * 444）。GUID 取自 d3d11.h 的 D3D11_DECODER_PROFILE_MJPEG_VLD_* 与 _JPEG_VLD_*
    * [SDK: um/d3d11.h]，与 dxva.h 的 DXVA_ModeMJPEG_VLD_*、
    * DXVA_ModeJPEG_VLD_* 同值 [SDK: um/dxva.h]。libReady 为真：寄存器库与
    * D3D11 的接线都已就绪；D3D9 按 d3d9 列不报（DXVA2 没有霍夫曼表缓冲类型）。
    * 422 两行另收 YUY2 输出（outputFormatAlt）：相机管线与 FrameServer 的源端解码
    * 要 NV12 或 YUY2。MJPEG_VLD_4444 不报（硬件没有四分量输出）。 */
   { CODEC_MJPEG_420, VIDEO_UNIT_RKJPEGD, { 0x725cb506, 0x0c29, 0x43c4, { 0x94, 0x40, 0x8e, 0x93, 0x97, 0x90, 0x3a, 0x04 } },
     "MJPEG 4:2:0", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, false },
   { CODEC_MJPEG_422, VIDEO_UNIT_RKJPEGD, { 0x5b77b9cd, 0x1a35, 0x4c30, { 0x9f, 0xd8, 0xef, 0x4b, 0x60, 0xc0, 0x35, 0xdd } },
     "MJPEG 4:2:2", OUTPUT_FORMAT_NV12, 0, true, true, true, OUTPUT_FORMAT_YUY2, false },
   { CODEC_MJPEG_444, VIDEO_UNIT_RKJPEGD, { 0xd95161f9, 0x0d44, 0x47e6, { 0xbc, 0xf5, 0x1b, 0xfb, 0xfb, 0x26, 0x8f, 0x97 } },
     "MJPEG 4:4:4", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, false },
   { CODEC_JPEG_420, VIDEO_UNIT_RKJPEGD, { 0xcf782c83, 0xbef5, 0x4a2c, { 0x87, 0xcb, 0x60, 0x19, 0xe7, 0xb1, 0x75, 0xac } },
     "JPEG 4:2:0", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, false },
   { CODEC_JPEG_422, VIDEO_UNIT_RKJPEGD, { 0xf04df417, 0xeee2, 0x4067, { 0xa7, 0x78, 0xf3, 0x5c, 0x15, 0xab, 0x97, 0x21 } },
     "JPEG 4:2:2", OUTPUT_FORMAT_NV12, 0, true, true, true, OUTPUT_FORMAT_YUY2, false },
   { CODEC_JPEG_444, VIDEO_UNIT_RKJPEGD, { 0x4cd00e17, 0x89ba, 0x48ef, { 0xb9, 0xf9, 0xed, 0xcb, 0x82, 0x71, 0x3f, 0x65 } },
     "JPEG 4:4:4", OUTPUT_FORMAT_NV12, 0, true, true, true, 0u, false },
};

/* VDPU121 的六种格式（MPEG-1/2、MPEG-4 Part 2 两种、VP8）。这六行的寄存器库与
 * 两个接口的接线已就绪（libReady 为真），profile 计划里按 CodecNodeAvailable
 * 报出与否：VDPU121 的单元有节点时报出（进解码组），没有节点时报
 * node-unavailable、不进解码组（入口侧对没报出的行先按"未报出"拒绝）。主上下文
 * 单元与按格式的事实（ConfigBitstreamRaw、缓冲类型与大小、尺寸界）按格式回答，
 * 单测逐项锁定。 */
inline bool
CodecIsVdpu121(Codec codec)
{
   return codec == CODEC_MPEG2 || codec == CODEC_MPEG1 || codec == CODEC_MPEG2AND1 ||
          codec == CODEC_MPEG4_SP || codec == CODEC_MPEG4_ASP || codec == CODEC_VP8;
}

/* rkjpegd 的六种格式（MJPEG 与 JPEG 的 420、422、444）。这六行只在 D3D11 一侧
 * 报出：D3D9 的 DXVA2 没有霍夫曼表缓冲类型（D3DDDIFMT 的压缩缓冲止于 158，见
 * D3D9VideoCaps.h），交不进解码器。 */
inline bool
CodecIsJpeg(Codec codec)
{
   return codec == CODEC_MJPEG_420 || codec == CODEC_MJPEG_422 ||
          codec == CODEC_MJPEG_444 || codec == CODEC_JPEG_420 ||
          codec == CODEC_JPEG_422 || codec == CODEC_JPEG_444;
}

/* 该行收不收这种 DXGI 输出格式（CheckVideoDecoderFormat、建解码器与建输出视图
 * 共用这一处判定）。 */
inline bool
ProfileAcceptsOutput(const ProfileRow &row, uint32_t dxgiFormat)
{
   return dxgiFormat == row.outputFormat ||
          (row.outputFormatAlt != 0u && dxgiFormat == row.outputFormatAlt);
}

inline const ProfileRow *
FindProfile(const CapsGuid &g)
{
   for (int i = 0; i < CODEC_COUNT; ++i)
      if (GuidEqual(PROFILE_TABLE[i].guid, g))
         return &PROFILE_TABLE[i];
   return 0;
}

/* ------------------------------------------------------------------ */
/* 2. 专利开关与视频节点                                               */
/* ------------------------------------------------------------------ */

enum { SWITCH_NAME_H264_IDX = 0, SWITCH_NAME_HEVC_IDX = 1 };

inline const char *
SwitchName(int idx)
{
   return idx == SWITCH_NAME_H264_IDX ? "VideoDecodeH264" : "VideoDecodeHevc";
}

/* 开关读数：present = 值是否存在（不存在、类型不对、回调缺失都按不存在，解析在
 * 解析在 VideoCaps.cpp）；value = 读到的 DWORD。缺省关；1 为开；其它值按关。 */
inline bool
SwitchOn(bool present, uint32_t value)
{
   return present && value == 1;
}

/* 接线映射（VideoCaps.cpp）：一次 ParseAdapterRegistrySwitch 的读数换成
 * BuildProfilePlan 的入参与汇总行的短词。缺省归类：不是"读到 1 / 读到别的值"
 * 的读数一律 present = false（按关），值清零。 */
enum SwitchKind {
   SWITCH_KIND_ON,          /* 读到 REG_DWORD = 1：开 */
   SWITCH_KIND_OFF_VALUE,   /* 读到 REG_DWORD 但值不是 1：关，值原样带出 */
   SWITCH_KIND_MISSING,     /* 键里没这个值（含打开返回后仍回 INVALIDHANDLE） */
   SWITCH_KIND_WRONG_TYPE,  /* 值不是 4 字节：类型不对，按关 */
   SWITCH_KIND_NO_CALLBACK, /* 运行时没给 pfnQueryAdapterInfoCb2 */
   SWITCH_KIND_CALL_FAILED, /* 回调回别的失败码 */
   SWITCH_KIND_NOT_READY,   /* 打开适配器途中回 INVALIDHANDLE：时机未到，按关 */
   SWITCH_KIND_BAD_STATUS,  /* Status 是 SDK 之外的取值 */
};

inline int
SwitchKindFromRead(const ::d3d10umd_policy::RegSwitchRead &r)
{
   if (r.state == ::d3d10umd_policy::REG_SWITCH_ON)
      return SWITCH_KIND_ON;
   if (r.state == ::d3d10umd_policy::REG_SWITCH_OFF)
      return SWITCH_KIND_OFF_VALUE;
   switch (r.why) {
   case ::d3d10umd_policy::REG_SWITCH_WHY_INVALID_HANDLE:
      return SWITCH_KIND_NOT_READY;
   case ::d3d10umd_policy::REG_SWITCH_WHY_NOT_DWORD:
      return SWITCH_KIND_WRONG_TYPE;
   case ::d3d10umd_policy::REG_SWITCH_WHY_NO_CALLBACK:
      return SWITCH_KIND_NO_CALLBACK;
   case ::d3d10umd_policy::REG_SWITCH_WHY_CALL_FAILED:
      return SWITCH_KIND_CALL_FAILED;
   case ::d3d10umd_policy::REG_SWITCH_WHY_STATUS:
      return SWITCH_KIND_BAD_STATUS;
   default: /* NO_VALUE_HANDLE / NOT_FOUND / WRONG_QUERY / NOT_READ 都按键里没值 */
      return SWITCH_KIND_MISSING;
   }
}

/* 读数 → SwitchOn 的 (present, value)：只有确认读到了 DWORD 值才算"存在"；
 * 时机未到、回调缺失、类型不对都按不存在（"做法"第 3 条）。 */
inline bool
SwitchPresentFromKind(int kind)
{
   return kind == SWITCH_KIND_ON || kind == SWITCH_KIND_OFF_VALUE;
}

inline uint32_t
SwitchValueFromKind(int kind, uint32_t dword)
{
   return SwitchPresentFromKind(kind) ? dword : 0u;
}

/* 汇总行正文里开关一项的短词用；视频处理开关另用 VpHwSummaryAppend 追加在行尾。 */
inline const char *
SwitchKindText(int kind)
{
   switch (kind) {
   case SWITCH_KIND_ON:          return "on";
   case SWITCH_KIND_OFF_VALUE:   return "off-value";
   case SWITCH_KIND_MISSING:     return "missing";
   case SWITCH_KIND_WRONG_TYPE:  return "wrong-type";
   case SWITCH_KIND_NO_CALLBACK: return "no-callback";
   case SWITCH_KIND_CALL_FAILED: return "call-failed";
   case SWITCH_KIND_NOT_READY:   return "not-ready";
   default:                      return "bad-status";
   }
}

/* 视频处理是否允许交给 RGA3（适配器键的 REG_DWORD VideoVpHw）。只有"读到 DWORD
 * 且值为 0"为假：不设、值为非 0、读不到（类型不对、回调缺失、时机未到）都为真。
 * 分流对应用不可见、能力答复不变，所以缺省打开；0 是对照与排障用的关闭开关。 */
inline bool
VpHwAllowed(int kind, uint32_t value)
{
   return !(kind == SWITCH_KIND_OFF_VALUE && value == 0u);
}

/* 视频能力汇总行末尾追加视频处理开关一项：读到 DWORD（on、off-value）时写
 * " vp-hw=<短词>:<值>"，没读到只写短词。line 是已经拼好的整行，cap 是它的容量。 */
inline void
VpHwSummaryAppend(char *line, size_t cap, int kind, uint32_t value)
{
   if (line == 0 || cap == 0)
      return;
   const size_t used = strlen(line);
   if (used >= cap)
      return;
   if (SwitchPresentFromKind(kind))
      snprintf(line + used, cap - used, " vp-hw=%s:%u", SwitchKindText(kind),
               (unsigned)value);
   else
      snprintf(line + used, cap - used, " vp-hw=%s", SwitchKindText(kind));
}

/* 0xE08 的字段镜像，只取本头要判的五项。字段偏移见 rk3588gpu_wddm.h 的 rkgpu_video_state
 * （Size 0、Version 4、Nodes 8、VideoEnable 12、Running 16），
 * 版本 1（64 字节）与版本 2（104 字节，末尾追加 AV1 段）的这五项偏移相同，
 * 解析读到的原样传进来。 */
struct VideoState {
   uint32_t Size;
   uint32_t Version;
   uint32_t Nodes;
   uint32_t VideoEnable;
   uint32_t Running;
};

/* 0xE08 出参的两种版本：版本 1 是 64 字节；版本 2 是 104 字节，前 64 字节的布局
 * 与版本 1 相同。 */
enum {
   VIDEO_STATE_V1_SIZE = 64u,
   VIDEO_STATE_V2_SIZE = 104u,
   VIDEO_STATE_V2      = 2u,
};

/* 读数的版本与大小相符：版本 1 恰 64 字节；版本 2 及以上不少于 104 字节（以后
 * 的版本只在末尾追加）。其余（版本 0、版本 1 却不是 64 字节、版本 2 不足 104
 * 字节）不认这份读数。 */
inline bool
VideoStateAbiOk(const VideoState &s)
{
   if (s.Version == 1u)
      return s.Size == VIDEO_STATE_V1_SIZE;
   return s.Version >= VIDEO_STATE_V2 && s.Size >= VIDEO_STATE_V2_SIZE;
}

/* ---- 节点映射：视频单元 → 节点序 ----
 * 内核把起来了的视频单元按 VDPU381、VDPU981、VEPU580、VDPU121、RKJPEGD 的次序
 * 从节点序 1 起连续编号，没起来的单元没有节点，后面的单元随之前移（例如 AV1 关、
 * 编码开时编码节点是 2）。节点数因此说明不了某个单元在哪个节点上。两侧在打开
 * 适配器时按节点序 1、2、3…… 查 KMTQAITYPE_NODEMETADATA，按答复的 FriendlyName
 * 与 EngineType 认出单元、记下节点序（VideoNodeMapAdd）；判定与建上下文都按单元
 * 查这张表。 */

/* DXGK_ENGINE_TYPE 用到的几个值 [SDK: shared/d3dkmdt.h]，VideoCaps.cpp
 * 用 static_assert 与 SDK 枚举对齐。 */
enum {
   NODE_ENGINE_TYPE_OTHER            = 0,
   NODE_ENGINE_TYPE_3D               = 1,
   NODE_ENGINE_TYPE_VIDEO_DECODE     = 2,
   NODE_ENGINE_TYPE_VIDEO_ENCODE     = 3,
   NODE_ENGINE_TYPE_VIDEO_PROCESSING = 4,
};

/* 一个适配器的节点数上限是 64（节点序 0～63），查节点元数据只查到节点序 63。 */
enum { VIDEO_NODE_QUERY_MAX = 64 };

/* 名字表一项：内核在节点元数据里报的名字（与 rk3588gpu_wddm.h 的
 * RKG_VID_NODE_NAME_STR_* 逐字相同，VideoCaps.cpp 用 static_assert 核对）、单元号与
 * 期望的引擎类型。名字为空指针的一项永不匹配：该单元的节点既不会被认成任何单元，
 * 也不会记进映射（单元 6 是编码单元，本驱动用户态不用它）。 */
struct VideoNodeName {
   const char *name;
   uint32_t    unit;
   uint32_t    engineType;
};

/* 名字表，次序即单元号次序（下标 = 单元号 - 1）。单元 6 没有名字，第 7 项是
 * RGA3 节点、第 8 项是 IEP2 节点（两者引擎类型都是"视频处理"）。 */
constexpr VideoNodeName VIDEO_NODE_NAMES[VIDEO_UNIT_COUNT] = {
   { "VDPU381", VIDEO_UNIT_VDPU381, NODE_ENGINE_TYPE_VIDEO_DECODE },
   { "VDPU981", VIDEO_UNIT_VDPU981, NODE_ENGINE_TYPE_VIDEO_DECODE },
   { "VEPU580", VIDEO_UNIT_VEPU580, NODE_ENGINE_TYPE_VIDEO_ENCODE },
   { "VDPU121", VIDEO_UNIT_VDPU121, NODE_ENGINE_TYPE_VIDEO_DECODE },
   { "RKJPEGD", VIDEO_UNIT_RKJPEGD, NODE_ENGINE_TYPE_VIDEO_DECODE },
   { 0, VIDEO_UNIT_VEPU121, NODE_ENGINE_TYPE_VIDEO_ENCODE },
   { "RGA3", VIDEO_UNIT_RGA3, NODE_ENGINE_TYPE_VIDEO_PROCESSING },
   { "IEP2", VIDEO_UNIT_IEP2, NODE_ENGINE_TYPE_VIDEO_PROCESSING },
};

/* 两个名字逐字节相等（长度也相等），区分大小写，不做前缀匹配：名字由契约头一份
 * 给出，放宽只会把别的驱动的节点认成本驱动的单元。空指针不等于任何名字。 */
constexpr bool
VideoNodeNameEqual(const char *a, const char *b)
{
   if (a == 0 || b == 0)
      return false;
   while (*a != '\0' && *a == *b) {
      ++a;
      ++b;
   }
   return *a == *b;
}

/* 名字对应的名字表项；不在表里回 0。 */
inline const VideoNodeName *
FindVideoNodeName(const char *name)
{
   for (int i = 0; i < VIDEO_UNIT_COUNT; ++i)
      if (VideoNodeNameEqual(VIDEO_NODE_NAMES[i].name, name))
         return &VIDEO_NODE_NAMES[i];
   return 0;
}

/* 节点映射：ordinal[单元号 - 1] 是该单元的节点序，0 = 没有该单元的节点（节点序 0
 * 是 3D 节点，不会是视频单元）。全 0 即"没有视频节点"。 */
struct VideoNodeMap {
   uint32_t ordinal[VIDEO_UNIT_COUNT];
};

inline VideoNodeMap
VideoNodeMapEmpty(void)
{
   VideoNodeMap m;
   for (int i = 0; i < VIDEO_UNIT_COUNT; ++i)
      m.ordinal[i] = 0u;
   return m;
}

/* 某单元的节点序；单元号不在 1～VIDEO_UNIT_COUNT 时回 0。 */
inline uint32_t
VideoNodeOrdinal(const VideoNodeMap &m, uint32_t unit)
{
   if (unit < 1u || unit > (uint32_t)VIDEO_UNIT_COUNT)
      return 0u;
   return m.ordinal[unit - 1u];
}

/* VideoNodeMapAdd 的结果。调用方按它写日志：TYPE_MISMATCH 与 DUPLICATE 写一行
 * （对象 node、字段与取值，同一原因只写第一次）；UNKNOWN 只计数；ORDINAL_ZERO
 * 是 3D 节点，不写。 */
enum VideoNodeAddResult {
   VIDEO_NODE_ADD_TAKEN,          /* 记下 */
   VIDEO_NODE_ADD_ORDINAL_ZERO,   /* 节点序 0（3D 节点），不收 */
   VIDEO_NODE_ADD_UNKNOWN,        /* 名字不在名字表 */
   VIDEO_NODE_ADD_TYPE_MISMATCH,  /* 名字认得，引擎类型与名字表不符：拒收 */
   VIDEO_NODE_ADD_DUPLICATE,      /* 该单元已有节点序：保留第一个 */
};

/* 加一个节点。判定次序：节点序为 0 → 名字不在名字表 → 引擎类型不符 → 该单元已有
 * 节点序 → 记下。只有 TAKEN 改 *map。 */
inline VideoNodeAddResult
VideoNodeMapAdd(VideoNodeMap *map, const char *name, uint32_t engineType, uint32_t ordinal)
{
   if (ordinal == 0u)
      return VIDEO_NODE_ADD_ORDINAL_ZERO;
   const VideoNodeName *n = FindVideoNodeName(name);
   if (n == 0)
      return VIDEO_NODE_ADD_UNKNOWN;
   if (engineType != n->engineType)
      return VIDEO_NODE_ADD_TYPE_MISMATCH;
   if (map->ordinal[n->unit - 1u] != 0u)
      return VIDEO_NODE_ADD_DUPLICATE;
   map->ordinal[n->unit - 1u] = ordinal;
   return VIDEO_NODE_ADD_TAKEN;
}

/* 结果的短词（日志行用）。 */
inline const char *
VideoNodeAddResultText(VideoNodeAddResult r)
{
   switch (r) {
   case VIDEO_NODE_ADD_TAKEN:         return "taken";
   case VIDEO_NODE_ADD_ORDINAL_ZERO:  return "ordinal-zero";
   case VIDEO_NODE_ADD_UNKNOWN:       return "unknown-name";
   case VIDEO_NODE_ADD_TYPE_MISMATCH: return "engine-type-mismatch";
   default:                           return "duplicate";
   }
}

/* 一个格式所在的单元（profile 表的 unit 列）；表外的取值回 0。 */
inline uint32_t
CodecUnit(Codec codec)
{
   if ((int)codec < 0 || (int)codec >= (int)CODEC_COUNT)
      return 0u;
   return PROFILE_TABLE[codec].unit;
}

/* 一个格式所在单元的节点序；没有该单元的节点回 0。 */
inline uint32_t
CodecNodeOrdinal(const VideoNodeMap &map, Codec codec)
{
   return VideoNodeOrdinal(map, CodecUnit(codec));
}

/* 一个格式的解码器把主上下文（32 位映射、作业槽环与输出栅栏）建在哪个单元上。
 * VDPU121 的六种旧格式与 rkjpegd 的六种 JPEG 以本单元的上下文作主上下文：
 * 主上下文与作业上下文是同一个，映射、作业槽环与输出栅栏都在同一处，不需要每帧
 * 接力栅栏，也没有跨节点的等待，可用性因此不要求 VDPU381 的节点。其余格式的
 * 主上下文在 VDPU381：H.264、HEVC、VP9 的作业也在它上面；AV1 的作业单元是
 * VDPU981（CodecUnit），映射与输出栅栏经主上下文 VDPU381、由结束帧按帧接力。
 * 表外的取值回 0。 */
inline uint32_t
CodecHomeUnit(Codec codec)
{
   if ((int)codec < 0 || (int)codec >= (int)CODEC_COUNT)
      return 0u;
   const uint32_t unit = PROFILE_TABLE[codec].unit;
   return unit == VIDEO_UNIT_VDPU121 || unit == VIDEO_UNIT_RKJPEGD
             ? unit
             : (uint32_t)VIDEO_UNIT_VDPU381;
}

/* 一个格式能不能解码，判定只在这一处。0xE08 读数被认（VideoStateAbiOk）是两种
 * 格式共同的前提；读数的 Nodes 不参与（节点数说明不了单元在哪个节点）。此外的
 * 判定按格式所在单元分两支：
 *   · VDPU121 与 rkjpegd 的行：本单元有节点即可。这些格式的解码器以本单元的
 *     上下文作主上下文（CodecHomeUnit），可用性不要求 VDPU381 的节点，
 *     也不看 VideoEnable 与 Running——这两个读数描述的是 vdec0；内核随启动设备
 *     与 D0 经公共段与低速段为 VDPU121 上电，不要求 vdec0 在运行，vdec0 关掉而
 *     旧格式单元有节点时旧格式仍然可用。
 *   · 其余行（四种已上板格式）：VideoEnable = 1、Running = 1、VDPU381 有节点、
 *     该格式所在单元有节点，四条都满足才可用。要求 VDPU381 的节点在，是因为
 *     这些格式的主上下文建在它上面；VideoEnable = 0 时内核不为视频上电、没有
 *     视频节点，任何已上板格式的 profile 都不报。 */
inline bool
CodecNodeAvailable(const VideoState &s, const VideoNodeMap &map, Codec codec)
{
   if (!VideoStateAbiOk(s))
      return false;
   const uint32_t unit = CodecUnit(codec);
   if (unit == VIDEO_UNIT_VDPU121 || unit == VIDEO_UNIT_RKJPEGD)
      return CodecNodeOrdinal(map, codec) != 0u;
   if (s.VideoEnable != 1u || s.Running != 1u)
      return false;
   return VideoNodeOrdinal(map, VIDEO_UNIT_VDPU381) != 0u &&
          CodecNodeOrdinal(map, codec) != 0u;
}

/* VDPU381 的三种格式能不能解码（H.264 的判定）。 */
inline bool
DecoderAvailable(const VideoState &s, const VideoNodeMap &map)
{
   return CodecNodeAvailable(s, map, CODEC_H264);
}

/* IEP2 能不能用于自适应去隔行：0xE08 读数被认（VideoStateAbiOk）、节点映射里单元 8
 * 有节点序、VideoVpHw 的读数允许（VpHwAllowed：只有读到 DWORD 且值为 0 时不允许）。
 * 不要求 VideoEnable 与 Running：IEP2 的上电链有自己的开关，只在链完成后报节点；
 * 这两个读数描述的是 vdec0，与 IEP2 无关。 */
inline bool
Iep2Available(const VideoState &s, const VideoNodeMap &m, int vp_hw_kind,
              uint32_t vp_hw_value)
{
   return VideoStateAbiOk(s) &&
          VideoNodeOrdinal(m, (uint32_t)VIDEO_UNIT_IEP2) != 0u &&
          VpHwAllowed(vp_hw_kind, vp_hw_value);
}

/* 视频处理硬件（RGA3、IEP2）的表面做 32 位映射时用哪个单元的上下文（选分页队列）。
 * 次序：本设备已建了解码主上下文（VDPU381）时用它，与解码同一做法；否则节点映射里
 * 有 RGA3 时用 RGA3；再否则节点映射里有 IEP2 时用 IEP2。三者都没有时回 0（不映射，
 * 表面交 GPU）。
 * 映射建在进程的视频影子页表里，各视频单元共用同一份地址，所以哪个单元的分页队列
 * 都能用；IEP2 一项不能省：只开了 IEP2、没有 RGA3 节点、本设备又没有解码器时，
 * 去隔行的三帧输入都要靠它映射，否则三帧都没有地址，IEP2 一个作业也交不出去。 */
inline uint32_t
VpHwMapUnit(bool home_ctx_built, const VideoNodeMap &m)
{
   if (home_ctx_built)
      return (uint32_t)VIDEO_UNIT_VDPU381;
   if (VideoNodeOrdinal(m, (uint32_t)VIDEO_UNIT_RGA3) != 0u)
      return (uint32_t)VIDEO_UNIT_RGA3;
   if (VideoNodeOrdinal(m, (uint32_t)VIDEO_UNIT_IEP2) != 0u)
      return (uint32_t)VIDEO_UNIT_IEP2;
   return 0u;
}

/* 汇总行的节点部分。read 为真时写
 *   "node-map VDPU381=<n> VDPU981=<n> VEPU580=<n> VDPU121=<n> RKJPEGD=<n>
 *    RGA3=<n> IEP2=<n> queried=<k> stop-nt=0x<8 位十六进制>"
 * （queried 是答复了的视频节点个数，stop-nt 是停下的那一次查询的返回值；名字表中的
 * 空名一项（单元 6）不写）；read 为假（没有认出本 GPU、枚举失败等，没有发查询）时写
 * "node-map not-read (<why>)"。返回 snprintf 的结果；cap 为 0 时不写。 */
inline int
VideoNodeMapText(char *buf, size_t cap, bool read, const VideoNodeMap &m,
                 uint32_t queried, uint32_t stopNt, const char *why)
{
   if (!read)
      return snprintf(buf, cap, "node-map not-read (%s)", why && why[0] ? why : "unknown");

   int n = snprintf(buf, cap, "node-map");
   for (int i = 0; i < VIDEO_UNIT_COUNT; ++i) {
      if (VIDEO_NODE_NAMES[i].name == 0)
         continue;
      if (n < 0 || (size_t)n >= cap)
         return n;
      n += snprintf(buf + n, cap - (size_t)n, " %s=%u",
                    VIDEO_NODE_NAMES[i].name, (unsigned)m.ordinal[i]);
   }
   if (n >= 0 && (size_t)n < cap)
      n += snprintf(buf + n, cap - (size_t)n, " queried=%u stop-nt=0x%08x",
                    (unsigned)queried, (unsigned)stopNt);
   return n;
}

/* 接线映射：一次 0xE08 转义的结果换成 VideoState。read_ok = 通道与信封
 * 都成功且内核回填的出参不少于 64 字节（版本 1 的大小；版本 2 回填 104）；
 * 失败（回调缺失、通道回错、信封拒、回填太短）一律全 0 进来——Size 对不上，
 * 节点判定回不满足，汇总行写读数 0。backfill = 内核回填的出参字节数。 */
inline VideoState
VideoStateFromE08(bool read_ok, uint32_t size, uint32_t version, uint32_t nodes,
                  uint32_t video_enable, uint32_t running, uint32_t backfill)
{
   VideoState s;
   if (!read_ok || backfill < (uint32_t)VIDEO_STATE_V1_SIZE) {
      s.Size = 0;
      s.Version = 0;
      s.Nodes = 0;
      s.VideoEnable = 0;
      s.Running = 0;
      return s;
   }
   s.Size = size;
   s.Version = version;
   s.Nodes = nodes;
   s.VideoEnable = video_enable;
   s.Running = running;
   return s;
}

/* 一行的判定结果。 */
struct RowDecision {
   Codec      codec;
   CapsGuid   guid;
   bool       reported;
   RowStatus  status;
};

struct ProfilePlan {
   CapsGuid      reportedGuids[CODEC_COUNT];
   uint32_t      reportedCount;
   RowDecision   rows[CODEC_COUNT];
};

/* 按两开关读数、0xE08 读数、节点映射、库就绪与输出就绪算出要报的 profile 与每行
 * 原因。判定的优先级：库未就绪 → 输出未就绪 → 视频节点不可用 → 开关关；都没有才
 * 报。输出未就绪排在节点之前，因为它不随设备状态变化。 */
inline ProfilePlan
BuildProfilePlan(bool swH264Present, uint32_t swH264Value,
                 bool swHevcPresent, uint32_t swHevcValue,
                 const VideoState &state, const VideoNodeMap &nodes)
{
   const bool onH264 = SwitchOn(swH264Present, swH264Value);
   const bool onHevc = SwitchOn(swHevcPresent, swHevcValue);

   ProfilePlan plan;
   plan.reportedCount = 0;
   for (int i = 0; i < CODEC_COUNT; ++i) {
      const ProfileRow &row = PROFILE_TABLE[i];
      RowDecision &dec = plan.rows[i];
      dec.codec = row.codec;
      dec.guid = row.guid;
      dec.reported = false;

      if (!row.libReady) {
         dec.status = ROW_LIB_NOT_READY;
         continue;
      }
      if (!row.outputReady) {
         dec.status = ROW_OUTPUT_NOT_READY;
         continue;
      }
      if (!CodecNodeAvailable(state, nodes, row.codec)) {
         dec.status = ROW_NODE_UNAVAILABLE;
         continue;
      }
      if (row.switchName != 0) {
         const bool on = (row.codec == CODEC_H264) ? onH264 : onHevc;
         if (!on) {
            dec.status = ROW_SWITCH_OFF;
            continue;
         }
      }
      dec.reported = true;
      dec.status = ROW_REPORTED;
      plan.reportedGuids[plan.reportedCount++] = row.guid;
   }
   return plan;
}

/* GetVideoDecoderProfileCount：要报的 profile 数。 */
inline uint32_t
ProfileCount(const ProfilePlan &plan)
{
   return plan.reportedCount;
}

/* 本设备报出的 profile 里有没有收 YUY2 作解码输出的（只有 JPEG 4:2:2 两行收，
 * 见 PROFILE_TABLE 的 outputFormatAlt）。CheckFormatSupport 的 YUY2 DECODER_OUTPUT
 * 位跟它走（VideoFormat.h 的 vfmtCheckFormatSupportForDeviceWithYuy2）：JPEG 解码
 * 不可用（rkjpegd 节点不在）时本设备报不出这样的 profile，应用读到的 YUY2 不带
 * 这一位，与 NV12、P010 的位跟 ProfileCount 走同一道理。 */
inline bool
Yuy2ProfileReported(const ProfilePlan &plan)
{
   for (int i = 0; i < CODEC_COUNT; ++i)
      if (plan.rows[i].reported &&
          ProfileAcceptsOutput(PROFILE_TABLE[i], OUTPUT_FORMAT_YUY2))
         return true;
   return false;
}

/* D3D9 一侧的计划：只保留 ProfileRow::d3d9 为真的行报出，其余行改成不报、原因是
 * d3d9-unsupported。解码组（GUID 表）、配置项计数、压缩缓冲信息与建解码设备都取
 * 这份计划，因此 JPEG 六行在 D3D9 一侧既不进解码组，也建不了解码设备。D3D11 一侧
 * 用 BuildProfilePlan 的原样。 */
inline ProfilePlan
ProfilePlanForD3d9(const ProfilePlan &in)
{
   ProfilePlan out = in;

   out.reportedCount = 0;
   for (int i = 0; i < CODEC_COUNT; ++i) {
      if (in.rows[i].reported && !PROFILE_TABLE[i].d3d9) {
         out.rows[i].reported = false;
         out.rows[i].status = ROW_D3D9_UNSUPPORTED;
         continue;
      }
      if (out.rows[i].reported)
         out.reportedGuids[out.reportedCount++] = in.rows[i].guid;
   }
   return out;
}

/* D3D12 一侧的计划：滤掉 MPEG-1，原因是 d3d12-unsupported，其余行与次序不变。
 * D3D12 的头文件没有定义 MPEG-1 单独的 profile [SDK: um/d3d12video.h]，只有
 * D3D12_VIDEO_DECODE_PROFILE_MPEG1_AND_MPEG2；MPEG-1 的码流在 D3D12 下用后者解。
 * 开发板实测：D3D12Core.dll 10.0.26100.10248 与 Agility 1.620.2 在 profile 清单里
 * 见到 MPEG1_VLD 就不交出 ID3D12VideoDevice（E_NOINTERFACE），解码、处理与编码
 * 因此全部不可用；另外五个旧格式单独报出时都不受影响。能力回答与建解码器、建堆
 * 都取这份计划。D3D11 与 D3D9 两侧照旧报 MPEG-1。 */
inline ProfilePlan
ProfilePlanForD3d12(const ProfilePlan &in)
{
   ProfilePlan out = in;

   out.reportedCount = 0;
   for (int i = 0; i < CODEC_COUNT; ++i) {
      if (in.rows[i].reported && in.rows[i].codec == CODEC_MPEG1) {
         out.rows[i].reported = false;
         out.rows[i].status = ROW_D3D12_UNSUPPORTED;
         continue;
      }
      if (out.rows[i].reported)
         out.reportedGuids[out.reportedCount++] = in.rows[i].guid;
   }
   return out;
}

/* GetVideoDecoderProfile：按序取第 index 个要报的 profile GUID。越界回 0。 */
inline const CapsGuid *
ProfileAt(const ProfilePlan &plan, uint32_t index)
{
   return index < plan.reportedCount ? &plan.reportedGuids[index] : 0;
}

/* 汇总行（每个设备第一次查询写一行，没报的行与原因）用的短词：
 * 一行的状态。库未就绪 = 该编码的寄存器库未就绪；输出未就绪 = 该行的输出路径
 * 未就绪；视频节点不可用 = 不满足 CodecNodeAvailable（汇总行另写 video-enable、
 * running 两个读数与节点映射）；开关关 = 缺省或读数不为 1；d3d9-unsupported =
 * 这一行只在 D3D11 一侧报出（JPEG 六行）；d3d12-unsupported = D3D12 没有定义这个
 * profile（MPEG-1）。 */
inline const char *
ProfileReasonText(RowStatus st)
{
   switch (st) {
   case ROW_REPORTED:          return "reported";
   case ROW_LIB_NOT_READY:     return "lib-not-ready";
   case ROW_OUTPUT_NOT_READY:  return "10bit-output-not-ready";
   case ROW_NODE_UNAVAILABLE:  return "node-unavailable";
   case ROW_D3D9_UNSUPPORTED:  return "d3d9-unsupported";
   case ROW_D3D12_UNSUPPORTED: return "d3d12-unsupported";
   default:                    return "switch-off";
   }
}

/* ------------------------------------------------------------------ */
/* 3. 解码配置                                                         */
/* ------------------------------------------------------------------ */

/* 按格式取 ConfigBitstreamRaw：H.264 的寄存器库只收短片格式，取 2；
 * VP9、HEVC、AV1、VDPU121 的六种旧格式与 JPEG 取 1（DXVA 规范：1 表示码流缓冲是
 * 原始码流，VLD 配置；旧格式的片控制是 DXVA_SliceInfo 或 DXVA_Slice_VPx_Short 的
 * 短片格式，JPEG 没有片控制、码流从 SOI 起交整份文件，缓冲按原样收整份码流。
 * Chromium 选这几种格式的解码配置要求 ConfigBitstreamRaw == 1 [推断：与 VP9 同一
 * 条判定；DXVA AV1 只有一种码流组织（tile 数据加 DXVA_Tile_AV1 表）]；HEVC 的 1
 * 即短片格式 DXVA_Slice_HEVC_Short）。 */
enum {
   CONFIG_BITSTREAM_RAW_H264   = 2,
   CONFIG_BITSTREAM_RAW_VP9    = 1,
   CONFIG_BITSTREAM_RAW_HEVC   = 1,
   CONFIG_BITSTREAM_RAW_LEGACY = 1,
   CONFIG_BITSTREAM_RAW_JPEG   = 1,
};

inline bool
CodecIsHevc(Codec codec)
{
   return codec == CODEC_HEVC_MAIN || codec == CODEC_HEVC_MAIN10;
}

inline uint32_t
ConfigBitstreamRawForCodec(Codec codec)
{
   /* VDPU121 的六种旧格式与 JPEG：原始码流的 VLD 配置。 */
   if (CodecIsVdpu121(codec) || CodecIsJpeg(codec))
      return CONFIG_BITSTREAM_RAW_LEGACY;
   if (codec == CODEC_VP9_PROFILE0 || codec == CODEC_VP9_PROFILE2 || codec == CODEC_AV1_MAIN)
      return CONFIG_BITSTREAM_RAW_VP9;
   if (CodecIsHevc(codec))
      return CONFIG_BITSTREAM_RAW_HEVC;
   return CONFIG_BITSTREAM_RAW_H264;
}

/* 一项配置（GetVideoDecoderConfigCount 恒 1，当且仅当该 profile 在 plan 里被报）。
 * 结构镜像 D3D11_1DDI_VIDEO_DECODER_CONFIG 前四个字段 [SDK: um/d3d10umddi.h
 * D3D11_1DDI_VIDEO_DECODER_CONFIG]，其余字段由 VideoCaps.cpp 填 0；本头只给非零的三项加密 GUID 与 ConfigBitstreamRaw。 */
struct DecoderConfigSpec {
   CapsGuid   guidConfigBitstreamEncryption;
   CapsGuid   guidConfigMBcontrolEncryption;
   CapsGuid   guidConfigResidDiffEncryption;
   uint32_t   configBitstreamRaw;
};

inline DecoderConfigSpec
DecoderConfigSpecForProfile(const CapsGuid &profileGuid, const ProfilePlan &plan)
{
   DecoderConfigSpec spec;
   spec.guidConfigBitstreamEncryption = GUID_NO_ENCRYPT;
   spec.guidConfigMBcontrolEncryption = GUID_NO_ENCRYPT;
   spec.guidConfigResidDiffEncryption = GUID_NO_ENCRYPT;
   const ProfileRow *row = FindProfile(profileGuid);
   spec.configBitstreamRaw = row ? ConfigBitstreamRawForCodec(row->codec)
                                 : CONFIG_BITSTREAM_RAW_H264;
   /* 未被报出的 profile 由入口回 0 个配置；本头只描述配置内容。 */
   (void)plan;
   return spec;
}

inline uint32_t
DecoderConfigCount(const CapsGuid &profileGuid, const ProfilePlan &plan)
{
   for (uint32_t i = 0; i < plan.reportedCount; ++i)
      if (GuidEqual(plan.reportedGuids[i], profileGuid))
         return 1;
   return 0;
}

/* ------------------------------------------------------------------ */
/* 4. 解码缓冲信息（H.264 四类、VP9 三类）                             */
/* ------------------------------------------------------------------ */

/* 缓冲类型取 D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE 的原值，本头只用其中五类
 * [SDK: um/d3d10umddi.h]。霍夫曼表（10）只有 JPEG 交：API 一侧的
 * 编号是 9 [SDK: um/d3d11.h]，运行时换算成 DDI 的 10。 */
enum BufferType {
   BUFFER_PICTURE_PARAMETERS          = 1,
   BUFFER_INVERSE_QUANTIZATION_MATRIX = 5,
   BUFFER_SLICE_CONTROL               = 6,
   BUFFER_BITSTREAM                   = 7,
   BUFFER_HUFFMAN_TABLE               = 10,
};

/* Usage 取 D3D10_DDI_USAGE_STAGING（CPU 读写）[SDK: um/d3d10umddi.h]，
 * [推断]：开发板日志核对运行时实际建出的用法。 */
enum { USAGE_STAGING = 3 };

enum { H264_BUFFER_TYPE_COUNT = 4, VP9_BUFFER_TYPE_COUNT = 3, AV1_BUFFER_TYPE_COUNT = 3 };

/* VDPU121 的六种旧格式：MPEG 系（MPEG-2、MPEG-1、MPEG-2 与 1、MPEG-4 Part 2
 * 两种）四类，VP8 三类（没有量化矩阵，交了由提交路径按 QUANT_MATRIX 拒）。 */
enum { LEGACY_MPEG_BUFFER_TYPE_COUNT = 4, LEGACY_VP8_BUFFER_TYPE_COUNT = 3 };

/* rkjpegd 的六种格式四类：图像参数、量化矩阵、码流、霍夫曼表（没有片控制，
 * 带了由提交路径按类型拒）。 */
enum { JPEG_BUFFER_TYPE_COUNT = 4 };

/* JPEG 的尺寸界（像素）：下限是一个 MCU 的上界 16，上限是 rkjpegd 的 4096，与
 * 寄存器库的 VCODEC_JPEG_MIN_DIM、VCODEC_JPEG_MAX_DIM 同值（本头不包含库的头，
 * 等值由单测 static_assert 锁定）。 */
enum { JPEG_SIZE_MIN_DIM = 16, JPEG_SIZE_MAX_DIM = 4096 };

/* 旧格式的片控制每帧项数上限与尺寸界的常量。片数上限 544 = 68 个宏块行 × 每行
 * 至多 8 片（1920 × 1088 的一幅图），与解码器状态头 LegacyBufferSetRule 的
 * LEGACY_SLICE_MAX_MPEG 同值；VP8 一帧恰 1 项。尺寸界取寄存器库布局层常量的同值
 * （vcodec_vdpu121.h 的 VCODEC_VDPU121_MIN_DIM、VCODEC_VDPU121_MAX_WIDTH、
 * VCODEC_VDPU121_MAX_HEIGHT）：本头不包含寄存器库的头（软件档编不了），等值由
 * 单测 static_assert 锁定。 */
enum {
   LEGACY_MPEG_SLICE_MAX = 544u,
   LEGACY_VP8_SLICE_MAX  = 1u,
   LEGACY_SIZE_MIN_DIM   = 48u,
   LEGACY_SIZE_MAX_WIDTH  = 1920u,
   LEGACY_SIZE_MAX_HEIGHT = 1088u,
};

/* 旧格式的像素率界：1920 × 1088 × 60 帧每秒（VDPU121 的最大幅面与帧率）。 */
enum { LEGACY_MAX_PIXELS_FRAME_RATE = 60 };

/* AV1 一帧的 tile 数上限（与寄存器库的 VCODEC_AV1_MAX_TILES 相同：tile 信息块
 * 128 项，每项 16 字节）。 */
enum { AV1_TILE_MAX = 128 };

struct BufferInfo {
   uint32_t type;
   uint32_t size;
   uint32_t usage;
};

/* 宏块数 = ceil(宽/16) × ceil(高/16)。 */
inline uint32_t
MacroblockCount(uint32_t width, uint32_t height)
{
   return ((width + 15) / 16) * ((height + 15) / 16);
}

/* 片控制上限 = min(宏块数, 4096)。 */
inline uint32_t
SliceControlCap(uint32_t width, uint32_t height)
{
   const uint32_t mb = MacroblockCount(width, height);
   return mb < 4096u ? mb : 4096u;
}

/* HEVC 每帧片段数上限 = min(600, CTB 数)。600 是第 6～6.3 级的
 * MaxSliceSegmentsPerPicture [参考: ext-src/itu-h265/T-REC-H.265-202601-I!!PDF-E.pdf
 * 表 A.8]，本驱动报的最高级（8K）在这一档。MPP 的 MAX_SLICES 600 只是初值，
 * 超出时按片数重新分配，不是上限 [参考: ext-src/rockchip-mpp/mpp/codec/dec/h265/
 * h265d_syntax.c:406-419]。建解码器时还不知道
 * CTB 大小（在 SPS 里），CTB 数按最小的 16 × 16 算，得到的是各种 CTB 大小下
 * 最多的那个。 */
enum { HEVC_SLICE_MAX = 600 };

inline uint32_t
HevcSliceControlCap(uint32_t width, uint32_t height)
{
   const uint32_t ctbs = MacroblockCount(width, height);
   return ctbs < (uint32_t)HEVC_SLICE_MAX ? ctbs : (uint32_t)HEVC_SLICE_MAX;
}

/* 向上取整到 64 KiB。 */
inline uint32_t
RoundUp64KiB(uint64_t bytes)
{
   return (uint32_t)(((bytes + 65535u) / 65536u) * 65536u);
}

/* 码流块：max(ceil(宽 × align16(高) × 152 / 100), 2 MiB) 按 64 KiB 向上取整。
 *
 * 每像素 1.52 字节取自 I_PCM 的上限：一个 16 × 16 宏块全部按 I_PCM 编码为
 * 384 字节（256 个亮度样点加 2 × 64 个色度样点，各 8 位），折合 1.5 字节每像素；
 * 加上片头与宏块头之后，1920 × 1080 实测为 1.51923 字节每像素。高度按 align16
 * 计，与解码读写对齐高度一致：码流块要放下按对齐高度铺开的整帧。整数算术避免
 * 浮点：152 / 100 先乘后除，除法前加 99 实现向上取整。 */
inline uint32_t
BitstreamBufferSize(uint32_t width, uint32_t height)
{
   const uint64_t aligned_height = ((uint64_t)height + 15u) / 16u * 16u;
   const uint64_t native = ((uint64_t)width * aligned_height * 152u + 99u) / 100u;
   const uint64_t floor2mib = 2ull * 1024ull * 1024ull;
   const uint64_t base = native > floor2mib ? native : floor2mib;
   return RoundUp64KiB(base);
}

/* 一种格式交哪几类缓冲、按什么次序报（GetVideoDecoderBufferInfo 的索引）。
 * H.264 与 HEVC：0 图像参数、1 量化矩阵、2 片控制、3 码流。VP9（两个 profile）
 * 与 AV1：0 图像参数、1 片（tile）控制、2 码流（没有量化矩阵）。VDPU121 的六种
 * 旧格式：MPEG 系 0 图像参数、1 量化矩阵、2 片控制、3 码流，VP8 0 图像参数、
 * 1 片控制、2 码流（没有量化矩阵）。rkjpegd 的六种：0 图像参数、1 量化矩阵、
 * 2 码流、3 霍夫曼表（没有片控制）。 */
inline uint32_t
DecoderBufferTypeAt(Codec codec, uint32_t index)
{
   static const uint32_t h264[H264_BUFFER_TYPE_COUNT] = {
      BUFFER_PICTURE_PARAMETERS, BUFFER_INVERSE_QUANTIZATION_MATRIX,
      BUFFER_SLICE_CONTROL, BUFFER_BITSTREAM,
   };
   static const uint32_t vp9[VP9_BUFFER_TYPE_COUNT] = {
      BUFFER_PICTURE_PARAMETERS, BUFFER_SLICE_CONTROL, BUFFER_BITSTREAM,
   };
   static const uint32_t legacy_mpeg[LEGACY_MPEG_BUFFER_TYPE_COUNT] = {
      BUFFER_PICTURE_PARAMETERS, BUFFER_INVERSE_QUANTIZATION_MATRIX,
      BUFFER_SLICE_CONTROL, BUFFER_BITSTREAM,
   };
   static const uint32_t legacy_vp8[LEGACY_VP8_BUFFER_TYPE_COUNT] = {
      BUFFER_PICTURE_PARAMETERS, BUFFER_SLICE_CONTROL, BUFFER_BITSTREAM,
   };
   static const uint32_t jpeg[JPEG_BUFFER_TYPE_COUNT] = {
      BUFFER_PICTURE_PARAMETERS, BUFFER_INVERSE_QUANTIZATION_MATRIX,
      BUFFER_BITSTREAM, BUFFER_HUFFMAN_TABLE,
   };
   switch (codec) {
   case CODEC_H264:
   case CODEC_HEVC_MAIN:
   case CODEC_HEVC_MAIN10:
      return index < H264_BUFFER_TYPE_COUNT ? h264[index] : 0u;
   case CODEC_VP9_PROFILE0:
   case CODEC_VP9_PROFILE2:
   case CODEC_AV1_MAIN:
      return index < VP9_BUFFER_TYPE_COUNT ? vp9[index] : 0u;
   case CODEC_MPEG2:
   case CODEC_MPEG1:
   case CODEC_MPEG2AND1:
   case CODEC_MPEG4_SP:
   case CODEC_MPEG4_ASP:
      return index < LEGACY_MPEG_BUFFER_TYPE_COUNT ? legacy_mpeg[index] : 0u;
   case CODEC_VP8:
      return index < LEGACY_VP8_BUFFER_TYPE_COUNT ? legacy_vp8[index] : 0u;
   case CODEC_MJPEG_420:
   case CODEC_MJPEG_422:
   case CODEC_MJPEG_444:
   case CODEC_JPEG_420:
   case CODEC_JPEG_422:
   case CODEC_JPEG_444:
      return index < JPEG_BUFFER_TYPE_COUNT ? jpeg[index] : 0u;
   default:
      return 0u;
   }
}

/* 一类缓冲的大小：图像参数、量化矩阵与片控制一项是该格式 DXVA 结构的字节数，
 * 片控制按每帧片数上限（H.264 为 SliceControlCap，HEVC 为 HevcSliceControlCap，
 * VP9 恒 1 项，AV1 为 AV1_TILE_MAX 项 DXVA_Tile_AV1）；码流各格式同一算式。
 * VDPU121 的六种旧格式：图像参数与量化矩阵取 DXVA 结构的 sizeof，片控制取
 * 单元大小 × 每帧片数上限（MPEG 系 22 × 544 = 11,968，VP8 10 × 1），码流按
 * 1920 × 1088 的上界给一个固定值——缓冲信息只按 profile 问、应用在建解码器前
 * 就要按它分配，与解码器实际尺寸无关，旧格式的片数上限也不随幅面变（544 已是
 * 1088p 的上限）。JPEG：图像参数、量化矩阵与霍夫曼表取 DXVA 结构的 sizeof
 * （64、512、2,176），码流按 4096 × 4096 的上界给一个固定值（同上：缓冲信息在
 * 建解码器之前问，与解码器实际尺寸无关）。各值与解码器状态头
 * LegacyBufferSetRule 的规则同值，单测逐项核对两者相等。 */
inline uint32_t
DecoderBufferSize(Codec codec, uint32_t type, uint32_t width, uint32_t height)
{
   const bool vp9 = codec == CODEC_VP9_PROFILE0 || codec == CODEC_VP9_PROFILE2;
   if (CodecIsJpeg(codec)) {
      switch (type) {
      case BUFFER_PICTURE_PARAMETERS:
         return (uint32_t)sizeof(DXVA_PicParams_MJPEG);
      case BUFFER_INVERSE_QUANTIZATION_MATRIX:
         return (uint32_t)sizeof(DXVA_QMatrix_MJPEG);
      case BUFFER_HUFFMAN_TABLE:
         return (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG);
      case BUFFER_BITSTREAM:
         return BitstreamBufferSize(JPEG_SIZE_MAX_DIM, JPEG_SIZE_MAX_DIM);
      default:
         return 0u;
      }
   }
   if (CodecIsVdpu121(codec)) {
      const bool is_vp8 = codec == CODEC_VP8;
      const bool is_mpeg4 =
         codec == CODEC_MPEG4_SP || codec == CODEC_MPEG4_ASP;
      switch (type) {
      case BUFFER_PICTURE_PARAMETERS:
         return is_vp8 ? (uint32_t)sizeof(DXVA_PicParams_VP8)
              : is_mpeg4 ? (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2)
                         : (uint32_t)sizeof(DXVA_PictureParameters);
      case BUFFER_INVERSE_QUANTIZATION_MATRIX:
         /* VP8 没有量化矩阵缓冲（缓冲表不报这一类，这里也不给大小）。 */
         return is_vp8 ? 0u : (uint32_t)sizeof(DXVA_QmatrixData);
      case BUFFER_SLICE_CONTROL:
         return is_vp8 ? (uint32_t)sizeof(DXVA_Slice_VPx_Short) * LEGACY_VP8_SLICE_MAX
                       : (uint32_t)sizeof(DXVA_SliceInfo) * LEGACY_MPEG_SLICE_MAX;
      case BUFFER_BITSTREAM:
         return BitstreamBufferSize(LEGACY_SIZE_MAX_WIDTH, LEGACY_SIZE_MAX_HEIGHT);
      default:
         return 0u;
      }
   }
   if (codec == CODEC_AV1_MAIN) {
      switch (type) {
      case BUFFER_PICTURE_PARAMETERS:
         return (uint32_t)sizeof(DXVA_PicParams_AV1);
      case BUFFER_SLICE_CONTROL:
         return (uint32_t)sizeof(DXVA_Tile_AV1) * (uint32_t)AV1_TILE_MAX;
      case BUFFER_BITSTREAM:
         return BitstreamBufferSize(width, height);
      default:
         return 0u;
      }
   }
   if (CodecIsHevc(codec)) {
      switch (type) {
      case BUFFER_PICTURE_PARAMETERS:
         return (uint32_t)sizeof(DXVA_PicParams_HEVC);
      case BUFFER_INVERSE_QUANTIZATION_MATRIX:
         return (uint32_t)sizeof(DXVA_Qmatrix_HEVC);
      case BUFFER_SLICE_CONTROL:
         return (uint32_t)sizeof(DXVA_Slice_HEVC_Short) *
                HevcSliceControlCap(width, height);
      case BUFFER_BITSTREAM:
         return BitstreamBufferSize(width, height);
      default:
         return 0u;
      }
   }
   switch (type) {
   case BUFFER_PICTURE_PARAMETERS:
      return vp9 ? (uint32_t)sizeof(DXVA_PicParams_VP9)
                 : (uint32_t)sizeof(DXVA_PicParams_H264);
   case BUFFER_INVERSE_QUANTIZATION_MATRIX:
      return (uint32_t)sizeof(DXVA_Qmatrix_H264);
   case BUFFER_SLICE_CONTROL:
      return vp9 ? (uint32_t)sizeof(DXVA_Slice_VPx_Short)
                 : (uint32_t)sizeof(DXVA_Slice_H264_Short) * SliceControlCap(width, height);
   case BUFFER_BITSTREAM:
      return BitstreamBufferSize(width, height);
   default:
      return 0u;
   }
}

/* 第 index 项缓冲信息；越界或格式没有缓冲信息时三项都为 0。 */
inline BufferInfo
DecoderBufferInfo(Codec codec, uint32_t index, uint32_t width, uint32_t height)
{
   BufferInfo info;
   info.type = DecoderBufferTypeAt(codec, index);
   info.size = info.type != 0u ? DecoderBufferSize(codec, info.type, width, height) : 0u;
   info.usage = info.type != 0u ? (uint32_t)USAGE_STAGING : 0u;
   return info;
}

inline BufferInfo
H264BufferInfo(uint32_t index, uint32_t width, uint32_t height)
{
   return DecoderBufferInfo(CODEC_H264, index, width, height);
}

inline BufferInfo
Vp9BufferInfo(uint32_t index, uint32_t width, uint32_t height)
{
   return DecoderBufferInfo(CODEC_VP9_PROFILE0, index, width, height);
}

inline BufferInfo
Av1BufferInfo(uint32_t index, uint32_t width, uint32_t height)
{
   return DecoderBufferInfo(CODEC_AV1_MAIN, index, width, height);
}

/* 按编码格式取缓冲类型数：H.264 与 HEVC 四类、VP9 与 AV1 三类。 */
inline uint32_t
DecoderBufferTypeCountForCodec(Codec codec)
{
   uint32_t n = 0u;
   while (DecoderBufferTypeAt(codec, n) != 0u)
      ++n;
   return n;
}

/* ------------------------------------------------------------------ */
/* 5. 尺寸核对与 QueryVideoCapabilities                                */
/* ------------------------------------------------------------------ */

/* 各格式的解码尺寸与像素率界。H.264：宽高 64～16384（纹理上限与库的 65520
 * 取小者）、宽高为偶数，像素率不超过 7680 × 4320 × 30（芯片资料 H.264 8K30）。
 * VP9：宽 64～8192、高 64～4352，不要求偶数（VP9 的编码尺寸在超块边缘可以不是
 * 偶数），像素率不超过 7680 × 4320 × 60（芯片资料 VP9 8K60，MPP 的段图按 8K
 * 分配）。HEVC 与 VP9 同档：宽 64～8192、高 64～4352（寄存器库的界，芯片资料
 * HEVC 8K60 [推断]），不要求偶数，像素率不超过 7680 × 4320 × 60。AV1：宽 64～4096、
 * 高 64～2304（VDPU981 的上限，与寄存器库的 VCODEC_AV1_MIN_DIM、VCODEC_AV1_MAX_WIDTH、
 * VCODEC_AV1_MAX_HEIGHT 相同），不要求偶数，像素率不超过 4096 × 2304 × 60（芯片
 * 资料 AV1 4K60 [推断]）。VDPU121 的六种旧格式：宽 48～1920、高 48～1088（寄存器
 * 库布局层的界，LEGACY_SIZE_* 常量与 VCODEC_VDPU121_MIN_DIM、VCODEC_VDPU121_MAX_WIDTH、
 * VCODEC_VDPU121_MAX_HEIGHT 同值），不要求偶数，像素率不超过 1920 × 1088 × 60。
 * rkjpegd 的六种格式：宽高 16～4096（VCODEC_JPEG_MIN_DIM、VCODEC_JPEG_MAX_DIM
 * 同值），不要求偶数；没有吞吐数据，像素率界不设（三项为 0，判定见
 * DecoderCapsForProfile）。没有界的格式 valid 为假，一律答不支持。 */
struct CodecLimits {
   bool     valid;
   uint32_t minWidth;
   uint32_t maxWidth;
   uint32_t minHeight;
   uint32_t maxHeight;
   bool     evenOnly;
   uint32_t rateWidth;     /* 像素率界 = rateWidth × rateHeight × maxFrameRate */
   uint32_t rateHeight;
   uint32_t maxFrameRate;
};

enum { DECODER_SIZE_MIN = 64, DECODER_SIZE_MAX = 16384 };
enum { VP9_SIZE_MIN = 64, VP9_SIZE_MAX_WIDTH = 8192, VP9_SIZE_MAX_HEIGHT = 4352 };

/* H.264 的真实硬件上界：VDPU381 的 H.264 8K30（docs/external/rk3588-video/
 * README.md 的单元表），8K 的 H.264 level 6.0 MaxFS 139264 宏块 = 512 × 272
 * 宏块 = 8192 × 4352；与下面 H.264 行的像素率界 7680 × 4320 × 30 同一档。
 * DECODER_SIZE_MAX 的 16384 × 16384 是旧的通用占位值（D3D 的
 * DecoderSizeSupported 仍按它判），Vulkan 报出的 maxCodedExtent 按这两个值
 * 收紧（panvk_video_rules.h 的 panvk_video_fill_capabilities）。 */
enum { H264_SIZE_MAX_WIDTH = 8192, H264_SIZE_MAX_HEIGHT = 4352 };

enum { AV1_SIZE_MIN = 64, AV1_SIZE_MAX_WIDTH = 4096, AV1_SIZE_MAX_HEIGHT = 2304 };

/* 像素率界：H.264 为 7680 × 4320 × 30，HEVC 与 VP9 为 7680 × 4320 × 60，AV1 为
 * 4096 × 2304 × 60，VDPU121 的六种旧格式为 1920 × 1088 × 60。 */
enum { MAX_PIXELS_PER_SEC_HI = 7680, MAX_PIXELS_FRAME_RATE = 30, VP9_MAX_PIXELS_FRAME_RATE = 60,
       AV1_MAX_PIXELS_FRAME_RATE = 60 };

inline CodecLimits
LimitsForCodec(Codec codec)
{
   CodecLimits l = { false, 0u, 0u, 0u, 0u, false, 0u, 0u, 0u };
   switch (codec) {
   case CODEC_H264:
      l = { true, DECODER_SIZE_MIN, DECODER_SIZE_MAX, DECODER_SIZE_MIN,
            DECODER_SIZE_MAX, true, 7680u, 4320u, MAX_PIXELS_FRAME_RATE };
      break;
   case CODEC_HEVC_MAIN:
   case CODEC_HEVC_MAIN10:
   case CODEC_VP9_PROFILE0:
   case CODEC_VP9_PROFILE2:
      l = { true, VP9_SIZE_MIN, VP9_SIZE_MAX_WIDTH, VP9_SIZE_MIN,
            VP9_SIZE_MAX_HEIGHT, false, 7680u, 4320u, VP9_MAX_PIXELS_FRAME_RATE };
      break;
   case CODEC_AV1_MAIN:
      l = { true, AV1_SIZE_MIN, AV1_SIZE_MAX_WIDTH, AV1_SIZE_MIN,
            AV1_SIZE_MAX_HEIGHT, false, AV1_SIZE_MAX_WIDTH, AV1_SIZE_MAX_HEIGHT,
            AV1_MAX_PIXELS_FRAME_RATE };
      break;
   case CODEC_MPEG2:
   case CODEC_MPEG1:
   case CODEC_MPEG2AND1:
   case CODEC_MPEG4_SP:
   case CODEC_MPEG4_ASP:
   case CODEC_VP8:
      /* VDPU121 的六种旧格式：48 × 48～1920 × 1088，不要求偶数，像素率界
       * 1920 × 1088 × 60（LEGACY_MAX_PIXELS_FRAME_RATE）。 */
      l = { true, LEGACY_SIZE_MIN_DIM, LEGACY_SIZE_MAX_WIDTH, LEGACY_SIZE_MIN_DIM,
            LEGACY_SIZE_MAX_HEIGHT, false, LEGACY_SIZE_MAX_WIDTH,
            LEGACY_SIZE_MAX_HEIGHT, LEGACY_MAX_PIXELS_FRAME_RATE };
      break;
   case CODEC_MJPEG_420:
   case CODEC_MJPEG_422:
   case CODEC_MJPEG_444:
   case CODEC_JPEG_420:
   case CODEC_JPEG_422:
   case CODEC_JPEG_444:
      /* rkjpegd 的六种格式：16 × 16～4096 × 4096，不要求偶数；像素率界不设，
       * 判定见 DecoderCapsForProfile（一律答 0）。 */
      l = { true, JPEG_SIZE_MIN_DIM, JPEG_SIZE_MAX_DIM, JPEG_SIZE_MIN_DIM,
            JPEG_SIZE_MAX_DIM, false, 0u, 0u, 0u };
      break;
   default:
      break;
   }
   return l;
}

/* 按格式核解码尺寸。没有界的格式回 false。 */
inline bool
DecoderSizeSupportedFor(Codec codec, uint32_t width, uint32_t height)
{
   const CodecLimits l = LimitsForCodec(codec);
   if (!l.valid)
      return false;
   if (width < l.minWidth || width > l.maxWidth)
      return false;
   if (height < l.minHeight || height > l.maxHeight)
      return false;
   if (l.evenOnly && ((width & 1u) != 0 || (height & 1u) != 0))
      return false;
   return true;
}

inline bool
DecoderSizeSupported(uint32_t width, uint32_t height)
{
   return DecoderSizeSupportedFor(CODEC_H264, width, height);
}

inline bool
Vp9DecoderSizeSupported(uint32_t width, uint32_t height)
{
   return DecoderSizeSupportedFor(CODEC_VP9_PROFILE0, width, height);
}

inline bool
Av1DecoderSizeSupported(uint32_t width, uint32_t height)
{
   return DecoderSizeSupportedFor(CODEC_AV1_MAIN, width, height);
}

/* QUERY_DECODER_CAPS 的答复位，取 D3DWDDM2_0DDI_VIDEO_DECODER_CAPS 的原值
 * [SDK: um/d3d10umddi.h]。 */
enum DecoderCapsBit {
   CAPS_DOWNSAMPLE          = 0x01,
   CAPS_NON_REAL_TIME       = 0x02,
   CAPS_DOWNSAMPLE_REQUIRED = 0x04,
   CAPS_UNSUPPORTED         = 0x08,
};

struct Rational {
   uint32_t numerator;
   uint32_t denominator;
};

/* 解码能力查询的加密类型是否允许：没有给出加密类型（pCryptoType 为空），或给出的
 * 类型恰为 DXVA_NoEncrypt 时允许；其余一律不允许。GUID_NULL 也按加密类型处理、
 * 不允许，不当作"没有加密"：参考实现同样只放行空指针与 DXVA_NoEncrypt
 * [参考: ext-src/D3D11On12/src/VideoDevice.cpp:258-259]。crypto_le 是 16 字节的
 * GUID 内存字节（Windows 为小端），与 CapsGuid 同布局；has_crypto 为假时不读它。
 * 本驱动没有硬件内容保护，带加密类型的解码应当在能力查询这一步就答不支持，而不是
 * 让应用选中之后再在建解码器或交帧时失败。 */
inline bool
DecoderCapsCryptoAllowed(bool has_crypto, const uint8_t crypto_le[16])
{
   if (!has_crypto)
      return true;
   CapsGuid g;
   memcpy(&g, crypto_le, sizeof g);
   return GuidEqual(g, GUID_NO_ENCRYPT);
}

/* 按 profile 的格式回答 QUERY_DECODER_CAPS：尺寸超出该格式的界答 UNSUPPORTED；
 * 像素率（宽 × 高 × 帧率，帧率 = numerator/denominator）不超过该格式的
 * rateWidth × rateHeight × maxFrameRate 答 0，超过答 NON_REAL_TIME。用 64 位整数比
 * 宽×高×num 与 rateWidth×rateHeight×界×den，不引浮点。没有界的格式答 UNSUPPORTED。
 * JPEG 的六种格式没有 rkjpegd 的吞吐数据，界内一律答 0（NON_REAL_TIME 只影响应用
 * 是否优先选它 [推断]）；实际耗时由开发板判据在 4096 × 4096 一项上记下。 */
inline uint32_t
DecoderCapsForProfile(Codec codec, uint32_t width, uint32_t height, Rational frameRate)
{
   if (!DecoderSizeSupportedFor(codec, width, height))
      return CAPS_UNSUPPORTED;
   if (CodecIsJpeg(codec))
      return 0u;
   const CodecLimits l = LimitsForCodec(codec);
   const uint64_t lhs = (uint64_t)width * height * (uint64_t)frameRate.numerator;
   const uint64_t rhs = (uint64_t)l.rateWidth * l.rateHeight * (uint64_t)l.maxFrameRate *
                        (uint64_t)frameRate.denominator;
   return lhs > rhs ? CAPS_NON_REAL_TIME : 0u;
}

/* H.264 的答复（DecoderCapsForProfile 按 H.264 的界）。 */
inline uint32_t
DecoderCapsForSizeAndRate(uint32_t width, uint32_t height, Rational frameRate)
{
   return DecoderCapsForProfile(CODEC_H264, width, height, frameRate);
}

/* QueryVideoCapabilities 的各查询类型答复。类型取
 * D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY 的原值 [SDK: um/d3d10umddi.h]。 */
enum CapabilityQuery {
   QUERY_DECODER_DOWNSAMPLING             = 2,
   QUERY_RECOMMEND_DECODER_DOWNSAMPLING   = 3,
   QUERY_DECODER_CAPS                     = 4,
   QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT = 5,
   QUERY_DECODER_HISTOGRAM                = 6,
};

/* 每种查询类型怎样答复。DDI 枚举只有 2～6 [SDK: um/d3d10umddi.h
 * D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY]，表外的取值不当作任何一种结构解释 pData，写原因拒绝。
 *   DECODER_CAPS      解码能力（DecoderCapsForProfile）；
 *   NOT_SUPPORTED     两种下采样核对：Supported 写 FALSE（DOWNSAMPLING 另写
 *                     RealTime = FALSE）；
 *   NO_DOWNSAMPLE     建议下采样：不做下采样，输出描述与色彩空间写回输入的值
 *                     结构把 pOutputDesc 与 OutputColorSpace 标为 out，
 *                     不下采样的建议即输出等于输入；本机没有该查询的文档 [推断]）；
 *   NO_HISTOGRAM      直方图：Components 写 NONE（0），BinCount 与
 *                     CounterBitDepth 写 0 [SDK: um/d3d10umddi.h
 *                     D3DWDDM2_4DDI_VIDEO_CAPABILITY_DECODER_HISTOGRAM]；
 *   UNKNOWN           表外取值。 */
enum QueryAnswer {
   QUERY_ANSWER_DECODER_CAPS = 0,
   QUERY_ANSWER_NOT_SUPPORTED,
   QUERY_ANSWER_NO_DOWNSAMPLE,
   QUERY_ANSWER_NO_HISTOGRAM,
   QUERY_ANSWER_UNKNOWN,
};

inline QueryAnswer
QueryAnswerOf(uint32_t type)
{
   switch (type) {
   case QUERY_DECODER_CAPS:
      return QUERY_ANSWER_DECODER_CAPS;
   case QUERY_DECODER_DOWNSAMPLING:
   case QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT:
      return QUERY_ANSWER_NOT_SUPPORTED;
   case QUERY_RECOMMEND_DECODER_DOWNSAMPLING:
      return QUERY_ANSWER_NO_DOWNSAMPLE;
   case QUERY_DECODER_HISTOGRAM:
      return QUERY_ANSWER_NO_HISTOGRAM;
   default:
      return QUERY_ANSWER_UNKNOWN;
   }
}

/* 是否按解码能力答复（只有 DECODER_CAPS 一种）。 */
inline bool
QuerySupported(CapabilityQuery type)
{
   return QueryAnswerOf((uint32_t)type) == QUERY_ANSWER_DECODER_CAPS;
}

} /* namespace d3d10umd_vidcaps */

#endif /* D3D10UMD_VIDEO_CAPS_H */
