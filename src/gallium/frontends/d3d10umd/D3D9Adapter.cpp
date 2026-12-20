/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * 文档：D9-DEV-CREAT
 */
#include "D3D9Private.h"
#include "D3D9HeapCheck.h"

#include <stddef.h>

extern "C" {
#include "D3D9Platform.h"
}

/* OpenAdapter 入口的两道门（进程名单、接口版本档；名单是拒绝名单）。
 * d3d10umd_process_allowed 在 X3Smoke.cpp（D3D10/11 的 OpenAdapter10(_2) 用
 * 同一个入口），判定在 D3D9Open.h（纯逻辑，单测 D3D9Open_test.cpp）。 */
#include "D3D9Open.h"
#include "UmdPolicy.h"
#include "X3Smoke.h"

/* D3D9Open.h 写死的档位区间对齐 shared/d3dukmdt.h（单测不要
 * WDK 头；做法同 Adapter.cpp 对 UmdPolicy.h 值的 static_assert）。
 * 编译档定 WDDM1_3（0x4002），处置表与 D3D9Private.h 的档值同它对齐。 */
static_assert(d3d10umd_d9open::VERSION_MIN == D3D_UMD_INTERFACE_VERSION_WIN7,
              "D3D9 version ladder drift");
static_assert(d3d10umd_d9open::VERSION_MAX == D3D_UMD_INTERFACE_VERSION_WDDM3_2_1,
              "D3D9 version ladder drift");
static_assert(d3d10umd_d9open::VERSION_COMPILED ==
                 D3D_UMD_INTERFACE_VERSION_WDDM1_3,
              "D3D9 compiled version drift");
static_assert(D3D9_UMD_COMPILED_VERSION == D3D_UMD_INTERFACE_VERSION,
              "D3D9FuncTable.h compiled version and D3D9Private.h drift");

/* 能力与格式表的判定在 D3D9Caps.h（纯逻辑，单测
 * D3D9Caps_test.cpp）。static_assert 把写死的类型值与格式值对齐 SDK 头。 */
#include "D3D9Caps.h"

/* 视频类能力的回答与打开适配器时取 LUID 用到的头：d3dkmthk.h 的 D3DKMT 类型；
 * 主仓库共享头 rk3588gpu_wddm.h 的适配器信息私有头（driver/ 在 meson 的 include
 * 路径里）；纯逻辑 D3D9VideoCaps.h 与入口声明 D3D9Video.h；公共层 VideoCore.h 与
 * VideoCaps.h 的能力门槛。适配器层读数本身在 D3D9VideoCaps.cpp。 */
#include <d3dkmthk.h>

#include "rk3588gpu_wddm.h"
#include "rk3588gpu_uapi.h"  /* struct rkgpu_adapter_hw 与 RKGPU_ADAPTER_HW_F_LUID（打开适配器时取 LUID） */

#include "D3D9Video.h"
#include "D3D9VideoCaps.h"
#include "VideoCore.h"
#include "AdapterPvQuery.h"  /* 一次适配器读数（与 Adapter.cpp 同一份） */

/* UmdPolicy.h 的 ParsePvQaiLuid 按应答缓冲的字节偏移取 LUID，与契约头逐项对齐。 */
static_assert(d3d10umd_policy::PV_QAI_LUID_REPLY_BYTES ==
                 RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES,
              "QAI reply buffer for the LUID");
static_assert(d3d10umd_policy::PV_QAI_PAYLOAD_SIZE_AT ==
                 offsetof(RKG_QAI_PRIV_HDR, PayloadSize),
              "QAI PayloadSize offset");
static_assert(d3d10umd_policy::PV_QAI_PAYLOAD_LUID == RKG_QAI_VERSION_BYTES &&
                 RKG_QAI_VERSION_BYTES == sizeof(struct rkgpu_qai_version),
              "QAI payload size that carries the LUID");
static_assert(d3d10umd_policy::PV_QAI_HW_FLAGS_AT ==
                 RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_HW_OFFSET +
                    offsetof(struct rkgpu_adapter_hw, flags),
              "QAI hardware flags offset");
static_assert(d3d10umd_policy::PV_QAI_LUID_LOW_AT ==
                 RKG_QAI_PRIV_PAYLOAD_OFFSET + offsetof(struct rkgpu_qai_version, luid_low) &&
                 d3d10umd_policy::PV_QAI_LUID_LOW_AT ==
                    RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_LUID_OFFSET,
              "QAI luid_low offset");
static_assert(d3d10umd_policy::PV_QAI_LUID_HIGH_AT ==
                 RKG_QAI_PRIV_PAYLOAD_OFFSET + offsetof(struct rkgpu_qai_version, luid_high),
              "QAI luid_high offset");
static_assert(d3d10umd_policy::PV_QAI_HW_F_LUID == RKGPU_ADAPTER_HW_F_LUID,
              "QAI LUID flag");

/* 建设备的建屏门槛在 D3D9FuncTable.h（纯逻辑，单测
 * D3D9FuncTable_test.cpp）。static_assert 把写死的版本档对齐 SDK 头。 */
static_assert(d3d10umd_d9funcs::SCREEN_VERSION_MIN ==
                 D3D_UMD_INTERFACE_VERSION_WDDM2_1_2,
              "D3D9 screen callback version drift");
static_assert(d3d10umd_d9funcs::RT_CALLBACK_COUNT == 53, "callback prefix drift");
static_assert(d3d10umd_d9funcs::RT_CALLBACK_HWQ_VERSION_MIN ==
                 D3D_UMD_INTERFACE_VERSION_WDDM2_2_1,
              "hardware queue callback version drift");
static_assert(d3d10umd_d9funcs::RT_CALLBACK_HWQ_COUNT == 62 &&
                 d3d10umd_d9funcs::RT_CALLBACK_CAP == 64,
              "hardware queue callback prefix drift");

/* HAVE_PANFROST 档读 panfrost 支持位要问格式的块大小与浮点（D3D9PanSupport），
 * 声明在这里（D3D9Resource.cpp 同一口径）。 */
#include "util/format/u_format.h"
#include "util/u_upload_mgr.h"

#define D3D9_CAPS_ASSERT(name) \
   static_assert(d3d10umd_d9caps::CAPS_##name == D3DDDICAPS_##name, "caps type drift")

D3D9_CAPS_ASSERT(DDRAW);
D3D9_CAPS_ASSERT(DDRAW_MODE_SPECIFIC);
D3D9_CAPS_ASSERT(GETFORMATCOUNT);
D3D9_CAPS_ASSERT(GETFORMATDATA);
D3D9_CAPS_ASSERT(GETMULTISAMPLEQUALITYLEVELS);
D3D9_CAPS_ASSERT(GETD3DQUERYCOUNT);
D3D9_CAPS_ASSERT(GETD3DQUERYDATA);
D3D9_CAPS_ASSERT(GETD3D3CAPS);
D3D9_CAPS_ASSERT(GETD3D7CAPS);
D3D9_CAPS_ASSERT(GETD3D9CAPS);
D3D9_CAPS_ASSERT(GETGAMMARAMPCAPS);
/* TYPE_MAX（51，D3DDDICAPS_GET_MARKER_CAPS）：本 TU 按 WDDM1_3 档
 * 编，d3dumddi.h 的枚举把 45～48（WIN8 块）与 49～51（WDDM1_3 块）编进来
 * 了，上界与 45、46、50、51 四个类型值、四个出参结构的大小与两处取值都对 SDK
 * 断言（D3D9Caps.h 的 WordCapsAnswerOf 按字写出参）。47～49（多平面叠加）
 * 不回答，落到未知类型。旧档（0x2003）编译时枚举里没有这些名字，断言随档
 * 收起。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
static_assert(d3d10umd_d9caps::TYPE_MAX == D3DDDICAPS_GET_MARKER_CAPS,
              "caps type max drift");
D3D9_CAPS_ASSERT(GET_ARCHITECTURE_INFO);
D3D9_CAPS_ASSERT(GET_SHADER_MIN_PRECISION_SUPPORT);
D3D9_CAPS_ASSERT(GET_SIMPLE_INSTANCING_SUPPORT);
D3D9_CAPS_ASSERT(GET_MARKER_CAPS);
static_assert(sizeof(D3DDDICAPS_ARCHITECTURE_INFO) ==
                 4 * d3d10umd_d9caps::ARCHITECTURE_INFO_WORDS &&
              sizeof(D3DDDICAPS_SHADER_MIN_PRECISION_SUPPORT) ==
                 4 * d3d10umd_d9caps::SHADER_MIN_PRECISION_WORDS &&
              sizeof(D3DDDICAPS_SIMPLE_INSTANCING_SUPPORT) ==
                 4 * d3d10umd_d9caps::SIMPLE_INSTANCING_WORDS &&
              sizeof(D3DDDI_MARKERTYPE) ==
                 4 * d3d10umd_d9caps::MARKER_CAPS_WORDS,
              "word caps layout drift");
static_assert(offsetof(D3DDDICAPS_SHADER_MIN_PRECISION_SUPPORT,
                       VertexShaderMinPrecision) == 0 &&
              offsetof(D3DDDICAPS_SHADER_MIN_PRECISION_SUPPORT,
                       PixelShaderMinPrecision) == 4,
              "min precision field order drift");
static_assert(d3d10umd_arch::SHADER_MIN_PRECISION ==
                 (unsigned)D3DDDICAPS_SHADER_MIN_PRECISION_16_BIT,
              "min precision drift");
static_assert(d3d10umd_arch::MARKER_TYPE == (unsigned)D3DDDIMT_NONE,
              "marker type drift");
#endif

#define D3D9_FMT_ASSERT(name, value) \
   static_assert((unsigned)d3d10umd_d9caps::name == (value), "format drift")

D3D9_FMT_ASSERT(FMT_A8R8G8B8, D3DDDIFMT_A8R8G8B8);
D3D9_FMT_ASSERT(FMT_X8R8G8B8, D3DDDIFMT_X8R8G8B8);
D3D9_FMT_ASSERT(FMT_R5G6B5, D3DDDIFMT_R5G6B5);
D3D9_FMT_ASSERT(FMT_X1R5G5B5, D3DDDIFMT_X1R5G5B5);
D3D9_FMT_ASSERT(FMT_A1R5G5B5, D3DDDIFMT_A1R5G5B5);
D3D9_FMT_ASSERT(FMT_A4R4G4B4, D3DDDIFMT_A4R4G4B4);
D3D9_FMT_ASSERT(FMT_A8, D3DDDIFMT_A8);
D3D9_FMT_ASSERT(FMT_X4R4G4B4, D3D9_FMT_X4R4G4B4);
D3D9_FMT_ASSERT(FMT_A2B10G10R10, D3D9_FMT_A2B10G10R10);
D3D9_FMT_ASSERT(FMT_A8B8G8R8, D3DDDIFMT_A8B8G8R8);
D3D9_FMT_ASSERT(FMT_G16R16, D3D9_FMT_G16R16);
D3D9_FMT_ASSERT(FMT_A2R10G10B10, D3DDDIFMT_A2R10G10B10);
D3D9_FMT_ASSERT(FMT_A16B16G16R16, D3D9_FMT_A16B16G16R16);
D3D9_FMT_ASSERT(FMT_A8P8, D3D9_FMT_A8P8);
D3D9_FMT_ASSERT(FMT_P8, D3D9_FMT_P8);
D3D9_FMT_ASSERT(FMT_L8, D3D9_FMT_L8);
D3D9_FMT_ASSERT(FMT_A8L8, D3D9_FMT_A8L8);
D3D9_FMT_ASSERT(FMT_V8U8, D3D9_FMT_V8U8);
D3D9_FMT_ASSERT(FMT_Q8W8V8U8, D3D9_FMT_Q8W8V8U8);
D3D9_FMT_ASSERT(FMT_V16U16, D3D9_FMT_V16U16);
D3D9_FMT_ASSERT(FMT_D16_LOCKABLE, D3D9_FMT_D16_LOCKABLE);
D3D9_FMT_ASSERT(FMT_D24S8, D3DDDIFMT_D24S8);
D3D9_FMT_ASSERT(FMT_D24X8, D3DDDIFMT_D24X8);
D3D9_FMT_ASSERT(FMT_D16, D3DDDIFMT_D16);
D3D9_FMT_ASSERT(FMT_L16, D3D9_FMT_L16);
D3D9_FMT_ASSERT(FMT_D32F_LOCKABLE, D3D9_FMT_D32F_LOCKABLE);
D3D9_FMT_ASSERT(FMT_G8R8, D3D9_FMT_G8R8);
D3D9_FMT_ASSERT(FMT_R8, D3D9_FMT_R8);
D3D9_FMT_ASSERT(FMT_Q16W16V16U16, D3D9_FMT_Q16W16V16U16);
D3D9_FMT_ASSERT(FMT_R16F, D3D9_FMT_R16F);
D3D9_FMT_ASSERT(FMT_G16R16F, D3D9_FMT_G16R16F);
D3D9_FMT_ASSERT(FMT_A16B16G16R16F, D3D9_FMT_A16B16G16R16F);
D3D9_FMT_ASSERT(FMT_R32F, D3D9_FMT_R32F);
D3D9_FMT_ASSERT(FMT_G32R32F, D3D9_FMT_G32R32F);
D3D9_FMT_ASSERT(FMT_A32B32G32R32F, D3D9_FMT_A32B32G32R32F);
D3D9_FMT_ASSERT(FMT_DXT1, D3D9_FMT_DXT1);
D3D9_FMT_ASSERT(FMT_DXT2, D3D9_FMT_DXT2);
D3D9_FMT_ASSERT(FMT_DXT3, D3D9_FMT_DXT3);
D3D9_FMT_ASSERT(FMT_DXT4, D3D9_FMT_DXT4);
D3D9_FMT_ASSERT(FMT_DXT5, D3D9_FMT_DXT5);
D3D9_FMT_ASSERT(FMT_ATI1, D3D9_FMT_ATI1);
D3D9_FMT_ASSERT(FMT_DF16, D3D9_FMT_DF16);
D3D9_FMT_ASSERT(FMT_DF24, D3D9_FMT_DF24);
D3D9_FMT_ASSERT(FMT_INTZ, D3D9_FMT_INTZ);
D3D9_FMT_ASSERT(FMT_AYUV, D3D9_FMT_AYUV);
D3D9_FMT_ASSERT(FMT_YUY2, D3D9_FMT_YUY2);

/* 视频的 26 个能力类型值与四种视频格式值：与 SDK 头逐个对齐。NV12、P010 在
 * D3DDDIFORMAT 里没有名字，按 FOURCC 宏核。 */
#define D3D9_VID_TYPE_ASSERT(name) \
   static_assert(d3d10umd_d9vcaps::VID_##name == D3DDDICAPS_##name, \
                 "video caps type drift")

D3D9_VID_TYPE_ASSERT(GETDECODEGUIDCOUNT);
D3D9_VID_TYPE_ASSERT(GETDECODEGUIDS);
D3D9_VID_TYPE_ASSERT(GETDECODERTFORMATCOUNT);
D3D9_VID_TYPE_ASSERT(GETDECODERTFORMATS);
D3D9_VID_TYPE_ASSERT(GETDECODECOMPRESSEDBUFFERINFOCOUNT);
D3D9_VID_TYPE_ASSERT(GETDECODECOMPRESSEDBUFFERINFO);
D3D9_VID_TYPE_ASSERT(GETDECODECONFIGURATIONCOUNT);
D3D9_VID_TYPE_ASSERT(GETDECODECONFIGURATIONS);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORDEVICEGUIDCOUNT);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORDEVICEGUIDS);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORRTFORMATCOUNT);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORRTFORMATS);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORRTSUBSTREAMFORMATS);
D3D9_VID_TYPE_ASSERT(GETVIDEOPROCESSORCAPS);
D3D9_VID_TYPE_ASSERT(GETPROCAMPRANGE);
D3D9_VID_TYPE_ASSERT(FILTERPROPERTYRANGE);
D3D9_VID_TYPE_ASSERT(GETEXTENSIONGUIDCOUNT);
D3D9_VID_TYPE_ASSERT(GETEXTENSIONGUIDS);
D3D9_VID_TYPE_ASSERT(GETEXTENSIONCAPS);
D3D9_VID_TYPE_ASSERT(DXVAHD_GETVPDEVCAPS);
D3D9_VID_TYPE_ASSERT(DXVAHD_GETVPOUTPUTFORMATS);
D3D9_VID_TYPE_ASSERT(DXVAHD_GETVPINPUTFORMATS);
D3D9_VID_TYPE_ASSERT(DXVAHD_GETVPCAPS);
D3D9_VID_TYPE_ASSERT(DXVAHD_GETVPCUSTOMRATES);
D3D9_VID_TYPE_ASSERT(DXVAHD_GETVPFILTERRANGE);

static_assert((unsigned)d3d10umd_d9vcaps::FMT_YUY2 == (unsigned)D3DDDIFMT_YUY2,
              "video format drift");
static_assert((unsigned)d3d10umd_d9vcaps::FMT_AYUV == (unsigned)D3D9_FMT_AYUV,
              "video format drift");
static_assert((unsigned)d3d10umd_d9vcaps::FMT_NV12 ==
                 (unsigned)MAKEFOURCC('N', 'V', '1', '2'),
              "video format drift");
static_assert((unsigned)d3d10umd_d9vcaps::FMT_P010 ==
                 (unsigned)MAKEFOURCC('P', '0', '1', '0'),
              "video format drift");
/* D3D9Private.h 的两个枚举常量与纯逻辑头的四个值同一份：资源路径的 switch 标签
 * 用前者，格式表行与单测用后者。 */
static_assert((unsigned)D3D9_FMT_NV12 == (unsigned)d3d10umd_d9vcaps::FMT_NV12,
              "video format drift");
static_assert((unsigned)D3D9_FMT_P010 == (unsigned)d3d10umd_d9vcaps::FMT_P010,
              "video format drift");
static_assert((unsigned)D3D9_FMT_AYUV == (unsigned)d3d10umd_d9vcaps::FMT_AYUV,
              "video format drift");
static_assert((unsigned)D3D9_FMT_YUY2 == (unsigned)d3d10umd_d9vcaps::FMT_YUY2,
              "video format drift");

/* 解码八类的出参与入参布局：每个元素的字节数、配置
 * 结构的字段偏移、压缩缓冲的四个字段、Pool 与压缩缓冲格式值都与 SDK 头逐项
 * 对齐。写死这些数的是纯逻辑头（它不引 WDK 头），对 SDK 头的核对在这里。 */
static_assert(d3d10umd_vidcaps::CODEC_COUNT == d3d10umd_d9vcaps::DECODE_PROFILE_MAX,
              "decode profile count drift");
static_assert(sizeof(GUID) == d3d10umd_d9vcaps::DECODE_ELEM_GUID,
              "GUID size drift");
static_assert(sizeof(d3d10umd_vidcaps::CapsGuid) ==
                 d3d10umd_d9vcaps::DECODE_ELEM_GUID,
              "CapsGuid size drift");
static_assert(sizeof(D3DDDIFORMAT) == d3d10umd_d9vcaps::DECODE_ELEM_FORMAT,
              "D3DDDIFORMAT size drift");
static_assert((unsigned)d3d10umd_d9vcaps::DXGI_OUTPUT_NV12 ==
                 (unsigned)DXGI_FORMAT_NV12 &&
              (unsigned)d3d10umd_d9vcaps::DXGI_OUTPUT_P010 ==
                 (unsigned)DXGI_FORMAT_P010,
              "decode target format drift");
static_assert(offsetof(DXVADDI_DECODEINPUT, pGuid) == 0,
              "DXVADDI_DECODEINPUT layout drift");
static_assert(sizeof(DXVADDI_DECODEBUFFERINFO) ==
                 d3d10umd_d9vcaps::DECODE_ELEM_BUFFER_INFO &&
              offsetof(DXVADDI_DECODEBUFFERINFO, CreationWidth) == 4 &&
              offsetof(DXVADDI_DECODEBUFFERINFO, CreationHeight) == 8 &&
              offsetof(DXVADDI_DECODEBUFFERINFO, CreationPool) == 12,
              "DXVADDI_DECODEBUFFERINFO layout drift");
static_assert(sizeof(DXVADDI_CONFIGPICTUREDECODE) ==
                 d3d10umd_d9vcaps::DECODE_ELEM_CONFIG &&
              offsetof(DXVADDI_CONFIGPICTUREDECODE, guidConfigBitstreamEncryption) == 0 &&
              offsetof(DXVADDI_CONFIGPICTUREDECODE, guidConfigMBcontrolEncryption) == 16 &&
              offsetof(DXVADDI_CONFIGPICTUREDECODE, guidConfigResidDiffEncryption) == 32 &&
              offsetof(DXVADDI_CONFIGPICTUREDECODE, ConfigBitstreamRaw) == 48 &&
              offsetof(DXVADDI_CONFIGPICTUREDECODE, ConfigMinRenderTargetBuffCount) == 96 &&
              offsetof(DXVADDI_CONFIGPICTUREDECODE, ConfigDecoderSpecific) == 98,
              "DXVADDI_CONFIGPICTUREDECODE layout drift");
static_assert((unsigned)D3DDDIPOOL_STAGINGMEM ==
                 d3d10umd_d9vcaps::D3D9_POOL_STAGINGMEM,
              "pool value drift");
/* 压缩缓冲的两套编号逐项对齐：DXVA 编号 1、5、6、7 对 D3DDDIFMT 的 150、154、
 * 155、156（两个 SDK 头逐项同序的推断，这里落成编译期核对）。 */
static_assert((unsigned)D3DDDIFMT_PICTUREPARAMSDATA ==
                 d3d10umd_d9vcaps::CompressedFormatOfDxvaType(1) &&
              (unsigned)D3DDDIFMT_INVERSEQUANTIZATIONDATA ==
                 d3d10umd_d9vcaps::CompressedFormatOfDxvaType(5) &&
              (unsigned)D3DDDIFMT_SLICECONTROLDATA ==
                 d3d10umd_d9vcaps::CompressedFormatOfDxvaType(6) &&
              (unsigned)D3DDDIFMT_BITSTREAMDATA ==
                 d3d10umd_d9vcaps::CompressedFormatOfDxvaType(7),
              "compressed buffer format drift");
static_assert((unsigned)D3DDDIFMT_DXVACOMPBUFFER_BASE ==
                 d3d10umd_d9vcaps::D3D9_COMPBUFFER_BASE,
              "compressed buffer base drift");

/* 退回表与纯判定头的格式行按字节拷进 FORMATOP，两边布局必须一致；查询类型
 * 与 Gamma 的写死值对齐 SDK。D3DCAPS9 的退回表按 32 位字写，大小对齐 SDK。 */
#include "D3D9CapsR1.h"

static_assert(sizeof(FORMATOP) == sizeof(d3d10umd_d9caps::FormatOpRow) &&
              offsetof(FORMATOP, Format) ==
                 offsetof(d3d10umd_d9caps::FormatOpRow, format) &&
              offsetof(FORMATOP, Operations) ==
                 offsetof(d3d10umd_d9caps::FormatOpRow, operations) &&
              offsetof(FORMATOP, FlipMsTypes) ==
                 offsetof(d3d10umd_d9caps::FormatOpRow, flip_ms) &&
              offsetof(FORMATOP, BltMsTypes) ==
                 offsetof(d3d10umd_d9caps::FormatOpRow, blt_ms) &&
              offsetof(FORMATOP, PrivateFormatBitCount) ==
                 offsetof(d3d10umd_d9caps::FormatOpRow, priv_bits),
              "FORMATOP layout drift");
static_assert(sizeof(D3DDDIQUERYTYPE) == sizeof(unsigned),
              "query type width drift");
static_assert(d3d10umd_d9caps::QUERY_TYPE_COUNT == 5 &&
              d3d10umd_d9caps::QUERY_TYPES[0] == D3DDDIQUERYTYPE_EVENT &&
              d3d10umd_d9caps::QUERY_TYPES[1] == D3DDDIQUERYTYPE_OCCLUSION &&
              d3d10umd_d9caps::QUERY_TYPES[2] == D3DDDIQUERYTYPE_TIMESTAMP &&
              d3d10umd_d9caps::QUERY_TYPES[3] ==
                 D3DDDIQUERYTYPE_TIMESTAMPDISJOINT &&
              d3d10umd_d9caps::QUERY_TYPES[4] == D3DDDIQUERYTYPE_TIMESTAMPFREQ,
              "query type drift");
static_assert(d3d10umd_d9caps::R1_QUERY_TYPE_COUNT == 2 &&
              d3d10umd_d9caps::R1_QUERY_TYPES[0] == D3DDDIQUERYTYPE_EVENT &&
              d3d10umd_d9caps::R1_QUERY_TYPES[1] == D3DDDIQUERYTYPE_OCCLUSION,
              "round-1 query type drift");
static_assert(d3d10umd_d9caps::GAMMA_CAPS == GAMMA_CAP_RGB256x3x16 &&
              d3d10umd_d9caps::R1_GAMMA_CAPS == GAMMA_CAP_RGB256x3x16,
              "gamma caps drift");
static_assert(sizeof(D3DCAPS9) ==
                 d3d10umd_d9caps::R1_D3DCAPS9_DWORDS * sizeof(uint32_t) &&
              offsetof(D3DCAPS9, Caps) ==
                 d3d10umd_d9caps::R1_CAPS9_CAPS * sizeof(uint32_t) &&
              offsetof(D3DCAPS9, Caps2) ==
                 d3d10umd_d9caps::R1_CAPS9_CAPS2 * sizeof(uint32_t) &&
              offsetof(D3DCAPS9, DevCaps) ==
                 d3d10umd_d9caps::R1_CAPS9_DEVCAPS * sizeof(uint32_t) &&
              offsetof(D3DCAPS9, VertexShaderVersion) ==
                 d3d10umd_d9caps::R1_CAPS9_VS_VERSION * sizeof(uint32_t) &&
              offsetof(D3DCAPS9, PixelShaderVersion) ==
                 d3d10umd_d9caps::R1_CAPS9_PS_VERSION * sizeof(uint32_t) &&
              offsetof(D3DCAPS9, DevCaps2) ==
                 d3d10umd_d9caps::R1_CAPS9_DEVCAPS2 * sizeof(uint32_t),
              "D3DCAPS9 layout drift");

/* panfrost v10 的格式支持表（Mali-G610）。pan_format.c 按
 * PAN_ARCH 实例化，这两个符号已随 panfrost 链进 DLL（Device.cpp 的 PC 测试
 * 钩子用同一对表）。结构照抄 pan_format.h（libd3d10umd 的 include 面只在
 * panthor-win 档给 panfrost 头，这里照 Device.cpp 的做法自己写布局）。 */
#if defined(HAVE_PANFROST)
extern "C" {
struct d3d9_pan_format {
   uint32_t hw          : 21;
   uint32_t texfeat_bit : 5;
   uint32_t bind        : 6;
};
struct d3d9_pan_blendable_format {
   uint16_t internal;
   uint16_t writeback;
   uint32_t bifrost[2];
};
extern const struct d3d9_pan_format pan_pipe_format_v10[PIPE_FORMAT_COUNT];
extern const struct d3d9_pan_blendable_format pan_blendable_formats_v10[PIPE_FORMAT_COUNT];
}
#endif

/* 接口档关闭开关 RK_UMD_D3D9_WIN7 的读取。取值与读法照 D3D10/11 前端的
 * 测试开关 d3d10umd_fl11_enabled：环境变量的值恰好 "1"、每次打开适配器现读；
 * 开着时本次 DriverVersion 退返回 Win7 档（0x2003），运行时对后续 DDI 按 Win7
 * 档布局解释，逐项与 Win7 档编译相同（函数表只填前 121 项也无妨：运行时按
 * Win7 档不认识后面的成员，不会调）。缺省不设 = 报编译档 0x4002。判定
 * （字符串恰为 "1"）在 D3D9Open.h 的 Win7SwitchOn（单测 D3D9Open_test.cpp）。
 * 关着时一个字不打（ACCEPT 行的 DriverVersion 已写出这次用的档）；开着时前
 * 3 次全打、之后按采样口径，从关变开的那一次行尾带 [changed]。 */
#define D3D9_WIN7_SWITCH_ENV "RK_UMD_D3D9_WIN7"

static bool
D3D9Win7SwitchRead(void)
{
   static LONG last = -1;      /* -1 = 还没判过；之后 0 / 1 = 上次的答案 */
   static unsigned log_cnt;
   char v[8];
   const DWORD n = GetEnvironmentVariableA(D3D9_WIN7_SWITCH_ENV, v, sizeof v);
   const char *env = (n > 0 && n < sizeof v) ? v : NULL;   /* 未设 / 超长 = 没有这一路 */
   const bool on = d3d10umd_d9open::Win7SwitchOn(env);
   LONG now = on ? 1 : 0;
   LONG prev = InterlockedExchange(&last, now);

   if (on && (prev != now || d3d10umd_log_slot(&log_cnt))) {
      DebugPrintf("OpenAdapter: d3d9 win7 switch: on -> report the Win7 DDI "
                  "0x%04x (env " D3D9_WIN7_SWITCH_ENV "=1)%s\n",
                  d3d10umd_d9open::VERSION_MIN,
                  prev >= 0 && prev != now ? " [changed]" : "");
   }
   return on;
}

/* DriverVersion 出参定运行时对后续 DDI 用的结构布局：报哪档，函数表与入参
 * 结构就得是哪档的（本驱动按 D3D9_UMD_COMPILED_VERSION 编，WDDM1_3）。
 * 开关退返回 Win7 档时两边的档不一致没关系：运行时按 Win7 档只认函数表前
 * 121 项，我们多填的 19 项它不会调 [推断: 运行时按 DriverVersion 选布局，
 * 开发板实收见 rk3588gpu-win/docs/d3d9/loading/open-adapter/]。 */
static UINT
D3D9DriverVersion(const D3DDDIARG_OPENADAPTER *open_data)
{
   (void)open_data;
   return d3d10umd_d9open::DriverVersionFor(D3D9Win7SwitchRead(),
                                            D3D9_UMD_COMPILED_VERSION);
}

static float
D3D9FloatFromBits(uint32_t bits)
{
   float value;

   static_assert(sizeof(value) == sizeof(bits));
   memcpy(&value, &bits, sizeof(value));
   return value;
}

/* WARP 是 D3D9 运行时校验适配器路径的参照。本驱动尽量按它的 DDI 能力、
 * 格式与查询口径回答，再补上旧虚拟 WDDM 驱动里对老 D3D9 程序有帮助的兼容位。
 *
 * 满配格式表搬进 D3D9Caps.h（带 pipe_format 映射，单测逐行
 * 对照 panfrost 的 v10 表）；适配器在打开时按 panfrost 支持裁剪（见
 * D3D9BuildFormatTable），这里不再放表。
 */

/* panfrost v10 屏会报的最大各向异性档（pan_screen.c）。
 * GetCaps 在建设备之前、本项目每设备才建一屏，没有屏
 * 对象可问，按 v10 屏的参数回答；换算与上限在 D3D9Caps.h 的纯函数里。 */

/* 查询类型表在 D3D9Caps.h 的 QUERY_TYPES（五种，值与 SDK 的对齐在文件头的
 * static_assert）。能力表决定运行时放行程序建哪些查询，不列的程序建不了；
 * 五种的实现在 D3D9Query.cpp。其余 SDK 类型（VCACHE、RESOURCEMANAGER、
 * VERTEXSTATS、DDISTATS、六种计时、MEMORYPRESSURE）不列，CreateQuery 回
 * E_NOTIMPL 并记原因。 */

/* 退回开关 RK_UMD_D3D9_CAPS_R1：列出的 GetCaps 组按 D3D9CapsR1.h 的退回表
 * 应答。读法照 RK_UMD_D3D9_WIN7：只认进程环境变量，每次打开适配器现读；值
 * 的解析是纯函数 ParseR1Groups（单测 D3D9Caps_test.cpp）。设了就每次打开写
 * 一行，写明认出的组、认不出的段数与退回表和缺省应答差几项，对照
 * 开发板结果时不用再猜开关有没有生效；没设时一个字不打。 */
#define D3D9_CAPS_R1_ENV "RK_UMD_D3D9_CAPS_R1"

/* 读开关。raw 收原值（没设、空串与超长时写空串，调用方据此不写开关行）。 */
static d3d10umd_d9caps::R1Groups
D3D9CapsR1SwitchRead(char *raw, DWORD raw_size)
{
   const d3d10umd_d9caps::R1Groups off = { 0u, 0u };
   const DWORD n = GetEnvironmentVariableA(D3D9_CAPS_R1_ENV, raw, raw_size);
   if (n == 0) {
      raw[0] = '\0';
      return off;
   }
   if (n >= raw_size) {
      raw[0] = '\0';
      DebugPrintf("OpenAdapter: d3d9 caps r1 switch: env " D3D9_CAPS_R1_ENV
                  " is %lu chars, longer than %lu -> ignored, all groups "
                  "answer the default tables\n",
                  (unsigned long)n, (unsigned long)(raw_size - 1));
      return off;
   }
   return d3d10umd_d9caps::ParseR1Groups(raw);
}

static void
D3D9FillCaps(D3DCAPS9 *caps)
{
   /* D3D9 删掉了旧 D3DPTEXTURECAPS 位的公开名字，但 DDI 能力字段的数值布局不变。 */
   const DWORD texture_transparency_cap = 0x00000008u;

   memset(caps, 0, sizeof(*caps));

   caps->DeviceType = D3DDEVTYPE_HAL;
   caps->AdapterOrdinal = 0;
   caps->Caps = 0x00020000;
   caps->Caps2 = 0xe0020000;
   caps->Caps3 =
      d3d10umd_d9vcaps::VideoCaps3WithDxvaHd(
         0x000003a0 & ~D3DCAPS3_LINEAR_TO_SRGB_PRESENTATION);
   caps->PresentationIntervals = 0x8000000f;
   caps->CursorCaps = 0x00000001;
   caps->DevCaps = 0x061bbff0;
   /* POSITIONT 的深度只钳位、不裁剪，所以不报 CLIPTLVERTS。 */
   caps->PrimitiveMiscCaps =
      0x002eeff2 &
      ~(D3DPMISCCAPS_CLIPTLVERTS |
        D3DPMISCCAPS_CLIPPLANESCALEDPOINTS);
   caps->RasterCaps =
      0x0f732190 &
      ~D3DPRASTERCAPS_MULTISAMPLE_TOGGLE;
   caps->ZCmpCaps = 0x000000ff;
   /* 双源混合的 SRCCOLOR2、INVSRCCOLOR2 两位在源与目的两项都报：四个混合因子
    * 状态都收这两个取值（D3D9StateConvert.h 的 RenderStateValueCheck 与
    * BlendFactorToPipe）。BOTHSRCALPHA 族只对 SRCBLEND 有效，目的一项不报。 */
   caps->SrcBlendCaps = 0x0000ffff;
   caps->DestBlendCaps =
      0x0000ffff &
      ~(D3DPBLENDCAPS_BOTHSRCALPHA | D3DPBLENDCAPS_BOTHINVSRCALPHA);
   caps->AlphaCmpCaps = 0x000000ff;
   caps->ShadeCaps = 0x00084208;
   caps->TextureCaps =
      0x0001ecdd & ~texture_transparency_cap;
   caps->TextureFilterCaps = 0x07030700;
   caps->CubeTextureFilterCaps = 0x07030700;
   caps->VolumeTextureFilterCaps = 0x07030700;
   /* 当 BORDER 与 MIRRORONCE 之一或两者被去掉时，Windows 10 的 D3D9 运行时
    * 会在调用 UMD 之前拒绝 CreateDevice。因此保留运行时要求的这两位。
    * SetTextureStageState 接受这两个取值，采样器换算按真正的 D3D9 语义处理：
    * BORDER 用边界色，MIRRORONCE 用镜像 clamp，不做近似。
    */
   caps->TextureAddressCaps = 0x0000003f;
   caps->VolumeTextureAddressCaps = 0x0000003f;
   caps->LineCaps = 0x0000003f & ~D3DLINECAPS_ANTIALIAS;
   caps->MaxTextureWidth = 0x00004000;
   caps->MaxTextureHeight = 0x00004000;
   caps->MaxVolumeExtent = 0x00004000;
   caps->MaxTextureRepeat = 0x00002000;
   caps->MaxTextureAspectRatio = 0x00002000;
   /* 各向异性按 panfrost 屏能力（v10 报 16，
    * 见上面的注释与 D3D9Caps.h）。 */
   const UINT max_anisotropy =
      d3d10umd_d9caps::ClampMaxAnisotropy(
         d3d10umd_d9caps::PAN10_MAX_TEXTURE_ANISOTROPY);
   caps->MaxAnisotropy = max_anisotropy;
   if (max_anisotropy <= 1) {
      const DWORD anisotropic_filter_caps =
         D3DPTFILTERCAPS_MINFANISOTROPIC |
         D3DPTFILTERCAPS_MAGFANISOTROPIC;
      caps->RasterCaps &= ~D3DPRASTERCAPS_ANISOTROPY;
      caps->TextureFilterCaps &= ~anisotropic_filter_caps;
      caps->CubeTextureFilterCaps &= ~anisotropic_filter_caps;
      caps->VolumeTextureFilterCaps &= ~anisotropic_filter_caps;
   }
   caps->MaxVertexW = D3D9FloatFromBits(0x501502f9);
   caps->GuardBandLeft = D3D9FloatFromBits(0xccbebc20);
   caps->GuardBandTop = D3D9FloatFromBits(0xccbebc20);
   caps->GuardBandRight = D3D9FloatFromBits(0x4cbebc20);
   caps->GuardBandBottom = D3D9FloatFromBits(0x4cbebc20);
   caps->ExtentsAdjust = 0.0f;
   caps->StencilCaps = 0x000001ff;
   caps->FVFCaps = 0x00100008;
   caps->TextureOpCaps = 0x03ffffff;
   caps->MaxTextureBlendStages = 0x00000008;
   caps->MaxSimultaneousTextures = 0x00000008;
   caps->VertexProcessingCaps = 0x0000017b;
   caps->MaxActiveLights = 0x00000008;
   caps->MaxUserClipPlanes = 0x00000008;
   caps->MaxVertexBlendMatrices = 0x00000004;
   caps->MaxVertexBlendMatrixIndex = 0x00000000;
   caps->MaxPointSize = D3D9FloatFromBits(0x46000000);
   caps->MaxPrimitiveCount = 0x007fffff;
   caps->MaxVertexIndex = 0x00ffffff;
   caps->MaxStreams = 0x00000010;
   caps->MaxStreamStride = 0x000000ff;
   caps->VertexShaderVersion = 0xfffe0300;
   caps->MaxVertexShaderConst = 0x00000100;
   caps->PixelShaderVersion = 0xffff0300;
   caps->PixelShader1xMaxValue = D3D9FloatFromBits(0x7f7fffff);
   caps->DevCaps2 =
      0x0000006f &
      ~(D3DDEVCAPS2_DMAPNPATCH |
        D3DDEVCAPS2_ADAPTIVETESSRTPATCH |
        D3DDEVCAPS2_ADAPTIVETESSNPATCH |
        D3DDEVCAPS2_PRESAMPLEDDMAPNPATCH);
   /* 即使补丁能力缺失，Windows 也把这一项校验为至少 1.0。 */
   caps->MaxNpatchTessellationLevel = 1.0f;
   caps->Reserved5 = 0;
   caps->MasterAdapterOrdinal = 0;
   caps->AdapterOrdinalInGroup = 0;
   caps->NumberOfAdaptersInGroup = 0;
   caps->DeclTypes =
      0x000003ff & ~(D3DDTCAPS_UDEC3 | D3DDTCAPS_DEC3N);
   caps->NumSimultaneousRTs = 0x00000004;
   caps->StretchRectFilterCaps = 0x03000300;
   caps->VS20Caps.Caps = 0x00000001;
   caps->VS20Caps.DynamicFlowControlDepth = 0x00000018;
   caps->VS20Caps.NumTemps = 0x00000020;
   caps->VS20Caps.StaticFlowControlDepth = 0x00000004;
   caps->PS20Caps.Caps = 0x0000001f;
   caps->PS20Caps.DynamicFlowControlDepth = 0x00000018;
   caps->PS20Caps.NumTemps = 0x00000020;
   caps->PS20Caps.StaticFlowControlDepth = 0x00000004;
   caps->PS20Caps.NumInstructionSlots = 0x00000200;
   caps->VertexTextureFilterCaps = 0x03030300;
   caps->MaxVShaderInstructionsExecuted = 0xffffffff;
   caps->MaxPShaderInstructionsExecuted = 0xffffffff;
   caps->MaxVertexShader30InstructionSlots = 0x00008000;
   caps->MaxPixelShader30InstructionSlots = 0x00008000;

}

/* D3DDDICAPS_GETD3D3CAPS 用文档规定的 D3DHAL_GLOBALDRIVERDATA 布局。
 * 这里保留一份私有的 ABI 定义，因为旧的 d3dhal.h 在部分受支持的工具链上
 * 与 D3D9 头冲突。 */
struct D3D9LegacyTransformCaps {
   DWORD dwSize;
   DWORD dwCaps;
};

struct D3D9LegacyLightingCaps {
   DWORD dwSize;
   DWORD dwCaps;
   DWORD dwLightingModel;
   DWORD dwNumLights;
};

struct D3D9LegacyPrimitiveCaps {
   DWORD dwSize;
   DWORD dwMiscCaps;
   DWORD dwRasterCaps;
   DWORD dwZCmpCaps;
   DWORD dwSrcBlendCaps;
   DWORD dwDestBlendCaps;
   DWORD dwAlphaCmpCaps;
   DWORD dwShadeCaps;
   DWORD dwTextureCaps;
   DWORD dwTextureFilterCaps;
   DWORD dwTextureBlendCaps;
   DWORD dwTextureAddressCaps;
   DWORD dwStippleWidth;
   DWORD dwStippleHeight;
};

struct D3D9LegacyDeviceDesc {
   DWORD dwSize;
   DWORD dwFlags;
   DWORD dcmColorModel;
   DWORD dwDevCaps;
   D3D9LegacyTransformCaps dtcTransformCaps;
   BOOL bClipping;
   D3D9LegacyLightingCaps dlcLightingCaps;
   D3D9LegacyPrimitiveCaps dpcLineCaps;
   D3D9LegacyPrimitiveCaps dpcTriCaps;
   DWORD dwDeviceRenderBitDepth;
   DWORD dwDeviceZBufferBitDepth;
   DWORD dwMaxBufferSize;
   DWORD dwMaxVertexCount;
};

struct D3D9LegacyGlobalDriverData {
   DWORD dwSize;
   D3D9LegacyDeviceDesc hwCaps;
   DWORD dwNumVertices;
   DWORD dwNumClipVertices;
   DWORD dwNumTextureFormats;
   void *lpTextureFormats;
};

static_assert(sizeof(D3D9LegacyTransformCaps) == 8);
static_assert(sizeof(D3D9LegacyLightingCaps) == 16);
static_assert(sizeof(D3D9LegacyPrimitiveCaps) == 56);
static_assert(sizeof(D3D9LegacyDeviceDesc) == 172);
static_assert(offsetof(D3D9LegacyGlobalDriverData, dwNumTextureFormats) == 184);
static_assert(sizeof(D3D9LegacyGlobalDriverData) ==
              (sizeof(void *) == 8 ? 200 : 192));

static constexpr DWORD d3d9_legacy_valid_color_model = 0x00000001u;
static constexpr DWORD d3d9_legacy_valid_dev_caps = 0x00000002u;
static constexpr DWORD d3d9_legacy_valid_render_bit_depth = 0x00000080u;
static constexpr DWORD d3d9_legacy_valid_z_bit_depth = 0x00000100u;
static constexpr DWORD d3d9_legacy_color_rgb = 2u;
static constexpr DWORD d3d9_legacy_depth_16 = 0x00000400u;
static constexpr DWORD d3d9_legacy_depth_24 = 0x00000200u;
static constexpr DWORD d3d9_legacy_depth_32 = 0x00000100u;

static constexpr DWORD d3d9_legacy_dev_float_tl_vertex = 0x00000001u;
static constexpr DWORD d3d9_legacy_dev_execute_system_memory = 0x00000010u;
static constexpr DWORD d3d9_legacy_dev_execute_video_memory = 0x00000020u;
static constexpr DWORD d3d9_legacy_dev_tl_vertex_system_memory = 0x00000040u;
static constexpr DWORD d3d9_legacy_dev_tl_vertex_video_memory = 0x00000080u;
static constexpr DWORD d3d9_legacy_dev_texture_system_memory = 0x00000100u;
static constexpr DWORD d3d9_legacy_dev_texture_video_memory = 0x00000200u;
static constexpr DWORD d3d9_legacy_dev_draw_prim_tl_vertex = 0x00000400u;
static constexpr DWORD d3d9_legacy_dev_render_after_flip = 0x00000800u;
static constexpr DWORD d3d9_legacy_dev_texture_nonlocal = 0x00001000u;
static constexpr DWORD d3d9_legacy_dev_draw_primitives2 = 0x00002000u;
static constexpr DWORD d3d9_legacy_dev_draw_primitives2_ex = 0x00008000u;
static constexpr DWORD d3d9_legacy_dev_hw_transform_light = 0x00010000u;
static constexpr DWORD d3d9_legacy_dev_blit_sys_to_nonlocal = 0x00020000u;
static constexpr DWORD d3d9_legacy_dev_hw_rasterization = 0x00080000u;

static void
D3D9FillLegacyCaps(D3D9LegacyGlobalDriverData *caps)
{
   D3DCAPS9 d3d9_caps;
   D3D9FillCaps(&d3d9_caps);

   memset(caps, 0, sizeof(*caps));
   caps->dwSize = sizeof(*caps);

   D3D9LegacyDeviceDesc *hw = &caps->hwCaps;
   hw->dwSize = sizeof(*hw);
   hw->dwFlags = d3d9_legacy_valid_color_model |
                 d3d9_legacy_valid_dev_caps |
                 d3d9_legacy_valid_render_bit_depth |
                 d3d9_legacy_valid_z_bit_depth;
   hw->dcmColorModel = d3d9_legacy_color_rgb;

   const DWORD legacy_dev_caps =
      d3d9_legacy_dev_float_tl_vertex |
      d3d9_legacy_dev_execute_system_memory |
      d3d9_legacy_dev_tl_vertex_system_memory |
      d3d9_legacy_dev_texture_system_memory |
      d3d9_legacy_dev_texture_video_memory |
      d3d9_legacy_dev_draw_prim_tl_vertex |
      d3d9_legacy_dev_render_after_flip |
      d3d9_legacy_dev_texture_nonlocal |
      d3d9_legacy_dev_draw_primitives2 |
      d3d9_legacy_dev_draw_primitives2_ex |
      d3d9_legacy_dev_hw_transform_light |
      d3d9_legacy_dev_blit_sys_to_nonlocal |
      d3d9_legacy_dev_hw_rasterization;
   hw->dwDevCaps = d3d9_caps.DevCaps & legacy_dev_caps;

   /* 这些过时的标志对旧运行时是强制取值。 */
   hw->dwDevCaps |= d3d9_legacy_dev_float_tl_vertex |
                    d3d9_legacy_dev_execute_system_memory |
                    d3d9_legacy_dev_tl_vertex_system_memory |
                    d3d9_legacy_dev_draw_prim_tl_vertex |
                    d3d9_legacy_dev_render_after_flip;
   hw->dwDevCaps &= ~(d3d9_legacy_dev_execute_video_memory |
                      d3d9_legacy_dev_tl_vertex_video_memory);

   hw->dtcTransformCaps.dwSize = sizeof(hw->dtcTransformCaps);
   hw->dlcLightingCaps.dwSize = sizeof(hw->dlcLightingCaps);
   hw->dpcLineCaps.dwSize = sizeof(hw->dpcLineCaps);
   hw->dpcTriCaps.dwSize = sizeof(hw->dpcTriCaps);
   hw->dwDeviceRenderBitDepth = d3d9_legacy_depth_16 |
                                d3d9_legacy_depth_32;
   hw->dwDeviceZBufferBitDepth = d3d9_legacy_depth_16 |
                                 d3d9_legacy_depth_24 |
                                 d3d9_legacy_depth_32;
}

static HRESULT
D3D9ValidateData(const D3DDDIARG_GETCAPS *data, UINT size)
{
   return data && data->pData && data->DataSize >= size ? S_OK : E_INVALIDARG;
}

/* 一行满配格式条目的 panfrost 支持位（panfrost 头不在
 * include 面时全部按"支持"回答，退回满配口径）。 */
static bool
D3D9PanSupport(enum pipe_format pipe, d3d10umd_d9caps::PanFormatSupport *out)
{
#if defined(HAVE_PANFROST)
   if (pipe == PIPE_FORMAT_NONE)
      return false;
   const unsigned hw = d3d10umd_d9caps::MaliExtractIndex(
      pan_pipe_format_v10[pipe].hw);
   const unsigned bind = pan_pipe_format_v10[pipe].bind;
   const bool blendable = pan_blendable_formats_v10[pipe].internal != 0;
   const bool is_float = util_format_is_float(pipe);
   const unsigned block = util_format_get_blocksize(pipe);
   *out = d3d10umd_d9caps::MakePanSupport(
      hw, bind, blendable,
      d3d10umd_d9caps::PanTibSize(block, blendable, is_float));
   return true;
#else
   (void)pipe;
   (void)out;
   return false;
#endif
}

/* 打开适配器时把满配格式表按 panfrost v10 的支持裁一遍：
 * Operations 按绑定收窄、MsTypes 按格式的 tile buffer 收窄，裁完 Operations
 * 为 0 的整行去掉（panfrost 无法表示或没有对应 gallium 格式：AYUV、YUY2 一类）。
 * 报了的位必须真能用；D3D9FormatSupportsMultisample 与
 * GETFORMATCOUNT/GETFORMATDATA 都从这张表回答。
 *
 * 退回开关列了 format 组时，裁好的表再整张换成 D3D9CapsR1.h 的退回表；
 * *r1_diff_rows 写裁好的表与退回表差几行、*default_rows 写裁好的表的行数
 * （开关行用）。最后按 D3D9 运行时的整表规则（D3D9Caps.h 的
 * RuntimeFormatRule）自查一遍：运行时停用 HAL 时不调驱动、也不说原因，
 * 这一行是开发板唯一能看到的原因。 */
static_assert(d3d10umd_d9caps::R1_FORMAT_COUNT <= d3d10umd_d9caps::FORMAT_COUNT,
              "round-1 format table larger than the allocation");

static volatile LONG g_d3d9_format_rule_logged;

static bool
D3D9BuildFormatTable(D3D9Adapter *adapter, bool r1_format,
                     unsigned *r1_diff_rows, unsigned *default_rows)
{
   /* 满配表的行数再加四种视频格式（D3D9VideoCaps.h 的 VideoFormats）：这两批
    * 行都在调用方的分配里，退回表只占前一批。 */
   const unsigned total =
      d3d10umd_d9caps::FORMAT_COUNT + d3d10umd_d9vcaps::VIDEO_FORMAT_COUNT;
   FORMATOP *table = (FORMATOP *)calloc(total, sizeof(*table));
   if (!table)
      return false;

   UINT count = 0;
   for (unsigned i = 0; i < d3d10umd_d9caps::FORMAT_COUNT; ++i) {
      const d3d10umd_d9caps::D3D9CapsFormat *row = &d3d10umd_d9caps::Formats[i];
      /* gallium 没有对应格式的行（AYUV、YUY2，视频一类）整行不报；四种视频
       * 格式改由表尾的 VideoFormats 报（见下）。 */
      if (row->pipe == PIPE_FORMAT_NONE)
         continue;

      d3d10umd_d9caps::PanFormatSupport support = {};
      if (!D3D9PanSupport(row->pipe, &support)) {
         support.hw = true;
         support.sampler = true;
         support.render_target = true;
         support.blendable = true;
         support.depth_stencil = true;
         support.max_msaa = 16;
      }

      /* 显示模式的 DISPLAYMODE 与 3DACCELERATION 按满配表成对报，
       * TrimOperations 只会两位一起清（见 D3D9Caps.h 的说明）。 */
      const unsigned operations =
         d3d10umd_d9caps::TrimOperations(row->operations, support);
      if (!operations)
         continue;

      const unsigned ms =
         d3d10umd_d9caps::TrimMsTypes(support) & d3d10umd_d9caps::D3D9_MS_ENVELOPE;

      FORMATOP *op = &table[count++];
      op->Format = (D3DDDIFORMAT)row->d3d9;
      op->Operations = operations;
      op->FlipMsTypes = row->flip_ms_types & ms;
      op->BltMsTypes = row->blt_ms_types & ms;
      op->PrivateFormatBitCount = row->private_bit_count;
   }

   const unsigned trimmed = count;
   *r1_diff_rows = d3d10umd_d9caps::FormatRowsDiffer(
      (const d3d10umd_d9caps::FormatOpRow *)table, count,
      d3d10umd_d9caps::R1_FORMATS, d3d10umd_d9caps::R1_FORMAT_COUNT);
   if (r1_format) {
      memcpy(table, d3d10umd_d9caps::R1_FORMATS,
             sizeof(d3d10umd_d9caps::R1_FORMATS));
      count = d3d10umd_d9caps::R1_FORMAT_COUNT;
      /* 缺省应答的行数（开关行用）：裁剪后的行数加四种视频格式。 */
      *default_rows = trimmed + d3d10umd_d9vcaps::VIDEO_FORMAT_COUNT;
   } else {
      /* 四种视频格式接在裁好的表尾（退回表保持原样：退回开关是给那一版
       * 留的后路，视频格式随视频能力一起上线，不跟退回表走）。
       *
       * 这四行直接来自 VIDEO_FORMAT_BITS（D3D9VideoCaps.h），不走 Formats 的
       * 裁剪：位的依据逐条写在那张表里。四种都不做多重采样，两个 MsTypes 掩码
       * 为 0，私有位数为 0。 */
      for (unsigned i = 0; i < d3d10umd_d9vcaps::VIDEO_FORMAT_COUNT; ++i) {
         const d3d10umd_d9vcaps::VideoFormatRow *row =
            &d3d10umd_d9vcaps::VideoFormats[i];
         const unsigned operations =
            d3d10umd_d9vcaps::VideoFormatOperations(row->d3d9);

         if (!operations)
            continue;
         FORMATOP *op = &table[count++];
         op->Format = (D3DDDIFORMAT)row->d3d9;
         op->Operations = operations;
         op->FlipMsTypes = 0;
         op->BltMsTypes = 0;
         op->PrivateFormatBitCount = 0;
      }
      *default_rows = count;
   }

   unsigned bad = 0;
   const d3d10umd_d9caps::FormatRule rule = d3d10umd_d9caps::RuntimeFormatRule(
      (const d3d10umd_d9caps::FormatOpRow *)table, count, &bad);
   if (rule != d3d10umd_d9caps::FORMAT_RULE_OK) {
      D3D9WarnOncef(&g_d3d9_format_rule_logged,
                    "OpenAdapter: format table breaks a D3D9 runtime rule "
                    "rule=%s row=%u format=%u ops=0x%08x table=%s -> the "
                    "runtime disables the HAL (GetDeviceCaps and CreateDevice "
                    "return D3DERR_NOTAVAILABLE without calling the driver)\n",
                    d3d10umd_d9caps::FormatRuleName(rule), bad,
                    (unsigned)table[bad].Format, table[bad].Operations,
                    r1_format ? "round-1" : "default");
   }

   adapter->caps_formats = table;
   adapter->caps_format_count = count;
   return true;
}

static bool
D3D9FormatSupportsMultisample(const D3D9Adapter *adapter,
                              D3DDDIFORMAT format, BOOL flip,
                              D3DDDIMULTISAMPLE_TYPE ms_type)
{
   if (ms_type != D3DDDIMULTISAMPLE_NONE &&
       (ms_type < D3DDDIMULTISAMPLE_NONMASKABLE ||
        ms_type > D3DDDIMULTISAMPLE_16_SAMPLES))
      return false;

   for (UINT i = 0; i < adapter->caps_format_count; ++i) {
      if (adapter->caps_formats[i].Format != format)
         continue;

      if (ms_type == D3DDDIMULTISAMPLE_NONE)
         return true;

      const UINT ms_mask = 1u << (ms_type - 1);
      const UINT supported =
         flip ? adapter->caps_formats[i].FlipMsTypes
              : adapter->caps_formats[i].BltMsTypes;
      return (supported & ms_mask) != 0;
   }

   return false;
}

/* ------------------------------------------------------------------ */
/* 运行时回调的诊断包装。                                               */
/*                                                                    */
/* panfrost 的提交经回调传输调运行时的 GPU 等待、GPU 信号与提交回调；   */
/* 运行时回的失败到了 kmod 那一层只剩一个折算后的 NTSTATUS（"D3DKMT     */
/* call failed: nt=0xC000000D"），看不到是哪个对象、哪个取值。建屏前把  */
/* 设备回调副本里这几项换成包装：先调运行时原函数，失败时写一行原因    */
/* （回调名、HRESULT、上下文、每个对象句柄与等待值、它是不是分页队列的  */
/* 栅栏及其当前值、参数结构在本进程里的大小与偏移），前几次成功也各写   */
/* 一行作对照。运行时的回调函数在一个进程里地址不变，原函数记在进程级   */
/* 变量里；同一槽位遇到不同的原函数时不包，写一次原因。                  */
/* 回调传输自己在调运行时之前也会返回 0xC000000D（组句柄查不到上下文），   */
/* 那种失败不经过这里：kmod 报了失败而这里没有失败行，就是那一种。       */
/* 包装只做诊断，不改参数与返回值；同一进程先建过别的运行时（DirectDraw）*/
/* 的设备时，D3D9 设备的槽位不包，见 D3D9RtWrapSlot。                    */
/* ------------------------------------------------------------------ */

static_assert(offsetof(D3DDDI_DEVICECALLBACKS, pfnLogUMDMarkerCb) ==
                 d3d10umd_d9funcs::RT_CB_LOG_UMD_MARKER * sizeof(void *),
              "runtime callback slot anchor drift");
static_assert(sizeof(d3d10umd_d9funcs::RtCbFenceFromGpu) ==
                 d3d10umd_d9funcs::RtCbFenceFromGpuSize(sizeof(void *)),
              "D3DDDICB_*SYNCHRONIZATIONOBJECTFROMGPU mirror size drift");
static_assert(sizeof(d3d10umd_d9funcs::RtCbCreatePagingQueue) ==
                 d3d10umd_d9funcs::RtCbCreatePagingQueueSize(sizeof(void *)),
              "D3DDDICB_CREATEPAGINGQUEUE mirror size drift");

typedef HRESULT(APIENTRY *D3D9RtFenceFromGpuCb)(
   HANDLE, const d3d10umd_d9funcs::RtCbFenceFromGpu *);
typedef HRESULT(APIENTRY *D3D9RtCreatePagingQueueCb)(
   HANDLE, d3d10umd_d9funcs::RtCbCreatePagingQueue *);
typedef HRESULT(APIENTRY *D3D9RtSubmitCommandCb)(HANDLE, const void *);

static void *volatile g_rt_wait_from_gpu;
static void *volatile g_rt_signal_from_gpu;
static void *volatile g_rt_create_paging_queue;
static void *volatile g_rt_submit_command;

/* 建过的分页队列栅栏（句柄与 CPU 只读映射），失败行据此标出等待对象里哪个
 * 是分页栅栏并读它的当前值。一个设备一个分页队列，记前 8 个足够。 */
struct D3D9RtPagingFence
{
   volatile LONG handle;
   const volatile UINT64 *cpu_value;
};
static D3D9RtPagingFence g_rt_paging_fences[8];
static volatile LONG g_rt_paging_fence_count;

static const D3D9RtPagingFence *
D3D9RtFindPagingFence(UINT handle)
{
   const LONG n = MIN2(g_rt_paging_fence_count,
                       (LONG)ARRAYSIZE(g_rt_paging_fences));
   for (LONG i = 0; i < n; ++i) {
      if ((UINT)g_rt_paging_fences[i].handle == handle)
         return &g_rt_paging_fences[i];
   }
   return NULL;
}

/* 一次 GPU 等待或信号的参数写成一行：每个对象的句柄、值，是分页栅栏时再写
 * 它的当前值；结构大小与偏移按本进程的位数。 */
static void
D3D9RtLogFenceFromGpu(const char *name, const char *verdict, LONG n,
                      HRESULT hr, HANDLE hDevice,
                      const d3d10umd_d9funcs::RtCbFenceFromGpu *args)
{
   char objects[512];
   int used = 0;
   objects[0] = 0;
   const UINT count = args ? args->ObjectCount : 0;
   for (UINT i = 0; args && i < count && i < 4 &&
                    used < (int)sizeof(objects) - 96; ++i) {
      const UINT handle =
         args->ObjectHandleArray ? args->ObjectHandleArray[i] : 0;
      const unsigned long long value =
         args->MonitoredFenceValueArray ?
            args->MonitoredFenceValueArray[i] : 0;
      const D3D9RtPagingFence *paging = D3D9RtFindPagingFence(handle);
      if (paging && paging->cpu_value) {
         used += snprintf(objects + used, sizeof(objects) - used,
                          " [%u]=0x%x value=%llu paging-fence current=%llu",
                          i, handle, value,
                          (unsigned long long)*paging->cpu_value);
      } else {
         used += snprintf(objects + used, sizeof(objects) - used,
                          " [%u]=0x%x value=%llu%s", i, handle, value,
                          paging ? " paging-fence" : "");
      }
   }
   DebugPrintf("d3d9ddi: runtime callback %s %s #%ld hr=0x%08lx "
               "hRTDevice=%p hContext=%p objects=%u handles=%p values=%p%s; "
               "struct %u B (count@%u handles@%u values@%u, %u-bit)\n",
               name, verdict, n, (unsigned long)hr, hDevice,
               args ? args->hContext : NULL, count,
               args ? (const void *)args->ObjectHandleArray : NULL,
               args ? (const void *)args->MonitoredFenceValueArray : NULL,
               objects,
               (unsigned)sizeof(d3d10umd_d9funcs::RtCbFenceFromGpu),
               (unsigned)offsetof(d3d10umd_d9funcs::RtCbFenceFromGpu,
                                  ObjectCount),
               (unsigned)offsetof(d3d10umd_d9funcs::RtCbFenceFromGpu,
                                  ObjectHandleArray),
               (unsigned)offsetof(d3d10umd_d9funcs::RtCbFenceFromGpu,
                                  MonitoredFenceValueArray),
               (unsigned)(sizeof(void *) * 8));
}

/* 失败：前 4 次各写一行（对象可能不同），之后每 256 次写一行带累计数。
 * 成功：带两个以上对象（含分页栅栏）的前 3 次各写一行作对照。 */
static void
D3D9RtNoteFenceFromGpu(const char *name, volatile LONG *failures,
                       volatile LONG *multi_ok, HRESULT hr, HANDLE hDevice,
                       const d3d10umd_d9funcs::RtCbFenceFromGpu *args)
{
   if (FAILED(hr)) {
      const LONG f = InterlockedIncrement(failures);
      if (f <= 4 || (f % 256) == 0)
         D3D9RtLogFenceFromGpu(name, "failed", f, hr, hDevice, args);
      return;
   }
   if (args && args->ObjectCount >= 2) {
      const LONG ok = InterlockedIncrement(multi_ok);
      if (ok <= 3)
         D3D9RtLogFenceFromGpu(name, "ok", ok, hr, hDevice, args);
   }
}

static HRESULT APIENTRY
D3D9RtWaitFromGpu(HANDLE hDevice,
                  const d3d10umd_d9funcs::RtCbFenceFromGpu *args)
{
   static volatile LONG failures, multi_ok;
   const HRESULT hr =
      ((D3D9RtFenceFromGpuCb)g_rt_wait_from_gpu)(hDevice, args);
   D3D9RtNoteFenceFromGpu("WaitForSynchronizationObjectFromGpu", &failures,
                          &multi_ok, hr, hDevice, args);
   return hr;
}

static HRESULT APIENTRY
D3D9RtSignalFromGpu(HANDLE hDevice,
                    const d3d10umd_d9funcs::RtCbFenceFromGpu *args)
{
   static volatile LONG failures, multi_ok;
   const HRESULT hr =
      ((D3D9RtFenceFromGpuCb)g_rt_signal_from_gpu)(hDevice, args);
   D3D9RtNoteFenceFromGpu("SignalSynchronizationObjectFromGpu", &failures,
                          &multi_ok, hr, hDevice, args);
   return hr;
}

static HRESULT APIENTRY
D3D9RtCreatePagingQueue(HANDLE hDevice,
                        d3d10umd_d9funcs::RtCbCreatePagingQueue *args)
{
   static volatile LONG calls;
   const HRESULT hr =
      ((D3D9RtCreatePagingQueueCb)g_rt_create_paging_queue)(hDevice, args);
   const LONG n = InterlockedIncrement(&calls);
   if (SUCCEEDED(hr) && args) {
      const LONG slot = InterlockedIncrement(&g_rt_paging_fence_count) - 1;
      if (slot < (LONG)ARRAYSIZE(g_rt_paging_fences)) {
         g_rt_paging_fences[slot].cpu_value =
            (const volatile UINT64 *)args->FenceValueCPUVirtualAddress;
         InterlockedExchange(&g_rt_paging_fences[slot].handle,
                             (LONG)args->hSyncObject);
      }
   }
   if (n <= 4 || FAILED(hr)) {
      DebugPrintf("d3d9ddi: runtime callback CreatePagingQueue #%ld "
                  "hr=0x%08lx hRTDevice=%p priority=%u hPagingQueue=0x%x "
                  "hSyncObject=0x%x fence_cpu=%p adapter_index=%u; "
                  "struct %u B (sync@%u fence_cpu@%u, %u-bit)\n",
                  n, (unsigned long)hr, hDevice,
                  args ? args->Priority : 0, args ? args->hPagingQueue : 0,
                  args ? args->hSyncObject : 0,
                  args ? args->FenceValueCPUVirtualAddress : NULL,
                  args ? args->PhysicalAdapterIndex : 0,
                  (unsigned)sizeof(d3d10umd_d9funcs::RtCbCreatePagingQueue),
                  (unsigned)offsetof(d3d10umd_d9funcs::RtCbCreatePagingQueue,
                                     hSyncObject),
                  (unsigned)offsetof(d3d10umd_d9funcs::RtCbCreatePagingQueue,
                                     FenceValueCPUVirtualAddress),
                  (unsigned)(sizeof(void *) * 8));
   }
   return hr;
}

static HRESULT APIENTRY
D3D9RtSubmitCommand(HANDLE hDevice, const void *args)
{
   static volatile LONG failures;
   const HRESULT hr =
      ((D3D9RtSubmitCommandCb)g_rt_submit_command)(hDevice, args);
   if (FAILED(hr)) {
      const LONG f = InterlockedIncrement(&failures);
      if (f <= 4 || (f % 256) == 0)
         DebugPrintf("d3d9ddi: runtime callback SubmitCommand failed #%ld "
                     "hr=0x%08lx hRTDevice=%p args=%p\n",
                     f, (unsigned long)hr, hDevice, args);
   }
   return hr;
}

/* 把设备回调副本的一个槽换成包装。原函数第一次记进进程级变量；之后的设备
 * 给的原函数与记下的不同（不是同一个运行时，例如先建过 DirectDraw 的设备）
 * 时不包，写一次原因。不包只少诊断行，不影响行为。 */
static void
D3D9RtWrapSlot(void **slot, void *volatile *orig, void *wrapper,
               const char *name)
{
   void *real = *slot;
   if (!real)
      return;
   void *prev = InterlockedCompareExchangePointer((PVOID volatile *)orig,
                                                  real, NULL);
   if (prev && prev != real) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "runtime callback probe skipped owner=d3d9-adapter "
                    "reason=different-runtime-function callback=%s "
                    "first=%p now=%p\n", name, prev, real);
      return;
   }
   *slot = wrapper;
}

static void
D3D9WrapRuntimeCallbacks(D3D9Device *device)
{
   D3D9RtWrapSlot(&device->rt_callbacks[d3d10umd_d9funcs::RT_CB_WAIT_FROM_GPU],
                  &g_rt_wait_from_gpu, (void *)D3D9RtWaitFromGpu,
                  "WaitForSynchronizationObjectFromGpu");
   D3D9RtWrapSlot(
      &device->rt_callbacks[d3d10umd_d9funcs::RT_CB_SIGNAL_FROM_GPU],
      &g_rt_signal_from_gpu, (void *)D3D9RtSignalFromGpu,
      "SignalSynchronizationObjectFromGpu");
   D3D9RtWrapSlot(
      &device->rt_callbacks[d3d10umd_d9funcs::RT_CB_CREATE_PAGING_QUEUE],
      &g_rt_create_paging_queue, (void *)D3D9RtCreatePagingQueue,
      "CreatePagingQueue");
   D3D9RtWrapSlot(
      &device->rt_callbacks[d3d10umd_d9funcs::RT_CB_SUBMIT_COMMAND],
      &g_rt_submit_command, (void *)D3D9RtSubmitCommand, "SubmitCommand");
}

static HRESULT APIENTRY
D3D9CloseAdapter(HANDLE hAdapter)
{
   D3D9Adapter *adapter = (D3D9Adapter *)hAdapter;
   if (adapter) {
      /* 视频读数按适配器记在进程级的槽位里（D3D9Video.h），关适配器时释放。 */
      D3D9VideoCapsRelease(adapter->hRTAdapter);
      /* 本适配器各设备的 IEP2 去隔行合计行（作业数、复用数、退回原因各计数），
       * 写完释放登记。每台设备的条目已在 D3D9DestroyDevice 里写过并释放，这里只剩
       * 设备没有走 DestroyDevice 的作为最后的处理条目。 */
      D3D9VideoDeintDeviceRelease(adapter->hRTAdapter);
      free(adapter->caps_formats);
      free(adapter);
   }
   return S_OK;
}

static HRESULT APIENTRY
D3D9CreateDevice(HANDLE hAdapter, D3DDDIARG_CREATEDEVICE *data)
{
   D3D9Tracef("CreateDevice hAdapter=%p data=%p pDeviceFuncs=%p hRTDevice=%p "
              "interface=0x%08x version=0x%08x flags=0x%08x "
              "cmd=%p/%u alloc=%p/%u patch=%p/%u\n",
              hAdapter, data, data ? data->pDeviceFuncs : NULL,
              data ? data->hDevice : NULL, data ? data->Interface : 0,
              data ? data->Version : 0, data ? data->Flags.Value : 0,
              data ? data->pCommandBuffer : NULL,
              data ? data->CommandBufferSize : 0,
              data ? data->pAllocationList : NULL,
              data ? data->AllocationListSize : 0,
              data ? data->pPatchLocationList : NULL,
              data ? data->PatchLocationListSize : 0);

   if (!hAdapter || !data || !data->pDeviceFuncs) {
      /* 入参不全：写是哪一项。 */
      DebugPrintf("CreateDevice: REJECT reason=%s hAdapter=%p data=%p "
                  "pDeviceFuncs=%p -> E_INVALIDARG\n",
                  !hAdapter ? "null-adapter"
                            : (!data ? "null-args" : "null-device-funcs"),
                  hAdapter, data, data ? (void *)data->pDeviceFuncs : NULL);
      return E_INVALIDARG;
   }

   D3D9Adapter *adapter = (D3D9Adapter *)hAdapter;
   D3D9Device *device = (D3D9Device *)calloc(1, sizeof(*device));
   if (!device) {
      /* 失败写对象与原因。 */
      DebugPrintf("CreateDevice: device alloc failed bytes=%u\n",
                  (unsigned)sizeof(*device));
      return E_OUTOFMEMORY;
   }

   device->hRTDevice = data->hDevice;
   /* 登记拷贝程序的 Escape 以运行时适配器句柄为首参（D3D10/11
    * 前端同样取 OpenAdapter 存下的 hRTAdapter）。拷贝程序本身在第一次交 Blt
    * 帧时才建（D3D9Resource.cpp），建设备时不建。 */
   device->hRTAdapter = adapter->hRTAdapter;
   /* 视频读数的另一半键：设备一侧经 D3D9VideoCapsOfDevice 按这台适配器的 LUID
    * 取读数，多台本驱动的适配器时不会落到枚举次序的第一台。 */
   device->luid_valid = adapter->luid_valid;
   device->luid_high = adapter->luid_high;
   device->luid_low = adapter->luid_low;
   if (data->pCallbacks)
      device->callbacks = *data->pCallbacks;

   /* 本设备的 IEP2 去隔行执行状态（每台设备一份，按设备指针登记，见 D3D9Video.h 的
    * D3D9VideoDeintDeviceCreate）：清零、用户序号从 1 起。拆设备时由
    * D3D9State.cpp 的 D3D9DestroyDevice 调 D3D9VideoDeintDeviceDestroy 写合计并
    * 释放；下面四条失败路径在登记之后同样要释放。 */
   D3D9VideoDeintDeviceCreate(device);

   /* 建设备采用本项目建屏幕与上下文的路径。运行时信息：
    * hRTAdapter 与 AdapterCallbacks 是 OpenAdapter 存下的，hRTDevice 与
    * pCallbacks 是本次给的；同进程多设备各建各的屏（Device.cpp 的
    * CreateDevice 同口径）。
    * 回调表先收副本再传：回调传输（pan_wddm_xport_d3dddi.c）把传入指针记进
    * xctx 用到拆屏，运行时的表活多久文档没写；副本收在设备里，设备先于屏拆。
    * 前缀长度与版本门槛见 D3D9FuncTable.h——运行时报的 Version 低于
    * WDDM2_1_2 时它的表里没有回调传输要读的槽位，在这里拒绝。 */
   if (!data->pCallbacks ||
       !d3d10umd_d9funcs::ScreenCallbacksAccepted(data->Version)) {
      DebugPrintf("CreateDevice: REJECT Version=0x%08x pCallbacks=%p "
                  "(screen path reads runtime callbacks up to WDDM2_1_2, "
                  "accept 0x%04x-0x%08x)\n",
                  data ? data->Version : 0, data ? data->pCallbacks : NULL,
                  d3d10umd_d9funcs::SCREEN_VERSION_MIN,
                  d3d10umd_d9open::VERSION_MAX);
      D3D9VideoDeintDeviceDestroy(device);
      free(device);
      return E_FAIL;
   }
   memset(device->rt_callbacks, 0, sizeof(device->rt_callbacks));
   memcpy(device->rt_callbacks, data->pCallbacks,
          d3d10umd_d9funcs::RtCallbackCopyCount(data->Version) *
             sizeof(device->rt_callbacks[0]));
   /* 建屏会建分页队列，包装要在建屏之前装上。 */
   D3D9WrapRuntimeCallbacks(device);

   /* D3D9 没有运行时的着色器缓存接口（d3dumddi.h 没有对应回调），编译结果进
    * mesa 的盘上缓存：建 panfrost 屏时在调试包装之前打开（open_disk_cache 传
    * true），软件屏不打开。打开失败时按"不缓存"处理，不影响建设备。 */
   void *screen_cookie = NULL;
   device->screen = d3d10_create_device_screen(
      adapter->hRTAdapter, &adapter->callbacks, data->hDevice,
      device->rt_callbacks, true, &screen_cookie);
   if (!device->screen) {
      /* E_FAIL：无法创建屏 = 适配器 / KMD 级失败（回调缺、escape 拒、driconf
       * 或建屏败），照拒不可用适配器的既有口径，非内存不够。 */
      DebugPrintf("CreateDevice: d3d10_create_device_screen failed "
                  "hRTAdapter=%p hRTDevice=%p\n",
                  adapter->hRTAdapter, data->hDevice);
      D3D9VideoDeintDeviceDestroy(device);
      free(device);
      return E_FAIL;
   }
   device->screen_cookie = screen_cookie;

   device->pipe = device->screen->context_create(device->screen, NULL, 0);
   if (!device->pipe) {
      /* E_OUTOFMEMORY：context_create 只以 NULL 报失败（分组 / tiler heap /
       * 分配都折成 NULL），MSDN 列它为 CreateDevice 合法返回值。 */
      DebugPrintf("CreateDevice: context_create failed screen=%p\n",
                  device->screen);
      D3D9VideoDeintDeviceDestroy(device);
      d3d10_destroy_device_screen(device->screen, device->screen_cookie);
      free(device);
      return E_OUTOFMEMORY;
   }

   /* rk3588gpu-win：Unlock 的顶点缓冲快照用独立的上传管理器，不借绘制那条
    * stream_uploader（原因见 D3D9Private.h 的字段说明）。无法创建的处理与
    * context_create 失败相同，按内存不足报。 */
   device->worker_upload = u_upload_create_default(device->pipe);
   if (!device->worker_upload) {
      DebugPrintf("CreateDevice: worker upload manager create failed "
                  "pipe=%p\n",
                  device->pipe);
      D3D9VideoDeintDeviceDestroy(device);
      device->pipe->destroy(device->pipe);
      d3d10_destroy_device_screen(device->screen, device->screen_cookie);
      free(device);
      return E_OUTOFMEMORY;
   }
   InitializeCriticalSection(&device->worker_upload_lock);
   /* pipe 访问锁（用途见 D3D9Private.h 的字段说明）。设备整块 calloc，
    * ready 起在 0；建在这里保证所有入口都已能用守卫。 */
   InitializeCriticalSection(&device->pipe_lock);
   device->pipe_lock_ready = true;

   for (UINT i = 0; i < ARRAYSIZE(device->transforms); ++i)
      D3D9SetIdentityMatrix(&device->transforms[i]);
   union {
      float f;
      UINT u;
   } default_float = {1.0f};
   device->render_states[D3DDDIRS_LIGHTING] = TRUE;
   device->render_states[D3DDDIRS_LOCALVIEWER] = TRUE;
   device->render_states[D3DRS_FOGDENSITY] = default_float.u;
   device->render_states[D3DRS_POINTSIZE] = default_float.u;
   device->render_states[D3DRS_POINTSIZE_MIN] = default_float.u;
   default_float.f = 8192.0f;
   device->render_states[D3DRS_POINTSIZE_MAX] = default_float.u;
   default_float.f = 1.0f;
   device->render_states[D3DRS_POINTSCALE_A] = default_float.u;
   device->render_states[D3DRS_LASTPIXEL] = TRUE;
   device->render_states[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
   device->render_states[D3DRS_MULTISAMPLEMASK] = ~0u;
   device->render_states[D3DRS_BLENDFACTOR] = 0xffffffffu;
   device->render_states[D3DRS_STENCILMASK] = 0xffffffffu;
   device->render_states[D3DRS_STENCILWRITEMASK] = 0xffffffffu;
   device->render_states[D3DRS_FILLMODE] = D3DFILL_SOLID;
   const UINT default_color_write_mask =
      D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
      D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA;
   device->render_states[D3DRS_COLORWRITEENABLE] = default_color_write_mask;
   device->render_states[D3DRS_COLORWRITEENABLE1] = default_color_write_mask;
   device->render_states[D3DRS_COLORWRITEENABLE2] = default_color_write_mask;
   device->render_states[D3DRS_COLORWRITEENABLE3] = default_color_write_mask;
   for (UINT stage = 0; stage < ARRAYSIZE(device->texture_stage_states);
        ++stage) {
      device->texture_stage_states[stage][D3DDDITSS_ADDRESSU] =
         D3DTADDRESS_WRAP;
      device->texture_stage_states[stage][D3DDDITSS_ADDRESSV] =
         D3DTADDRESS_WRAP;
      device->texture_stage_states[stage][D3DDDITSS_ADDRESSW] =
         D3DTADDRESS_WRAP;
      device->texture_stage_states[stage][D3DDDITSS_MINFILTER] =
         D3DTEXF_POINT;
      device->texture_stage_states[stage][D3DDDITSS_MAGFILTER] =
         D3DTEXF_POINT;
      device->texture_stage_states[stage][D3DDDITSS_MIPFILTER] =
         D3DTEXF_NONE;
      device->texture_stage_states[stage][D3DDDITSS_MAXANISOTROPY] = 1;
      device->texture_stage_states[stage]
                                  [D3DDDITSS_DISABLETEXTURECOLORKEY] = TRUE;
   }
   device->zrange.MinZ = 0.0f;
   device->zrange.MaxZ = 1.0f;

   /* 函数表按报给运行时的 DriverVersion 填，并按运行时的整表规则自查
    * （D3D9FuncTable.h）。运行时在本函数返回 S_OK 之后才查表，不合规时它
    * 销毁设备、返回 D3DERR_NOTAVAILABLE，不告诉驱动原因，所以这里每次都写
    * 一行表的形状；违规时另写违规的规则（违规照样返回 S_OK，由运行时定）。 */
   const unsigned funcs_bad =
      D3D9FillDeviceFuncs(data->pDeviceFuncs, adapter->driver_version);
   static volatile LONG create_ok_count;
   const LONG create_n = InterlockedIncrement(&create_ok_count);
   if (create_n <= 3 || funcs_bad) {
      const D3DDDI_DEVICEFUNCS *f = data->pDeviceFuncs;
      DebugPrintf("CreateDevice #%ld: ok device=%p screen=%p pipe=%p "
                  "DriverVersion=0x%04x runtime Version=0x%08x funcs: "
                  "VolBlt/BufBlt/TexBlt/CreateResource/Flush/Present=%d%d%d%d%d%d "
                  "(1 = set) runtime-rule=%s (0x%02x)\n",
                  create_n, device, device->screen, device->pipe,
                  adapter->driver_version, data->Version,
                  f->pfnVolBlt != NULL, f->pfnBufBlt != NULL,
                  f->pfnTexBlt != NULL, f->pfnCreateResource != NULL,
                  f->pfnFlush != NULL, f->pfnPresent != NULL,
                  d3d10umd_d9funcs::FuncsRuleName(funcs_bad), funcs_bad);
   }
   data->hDevice = device;
   return S_OK;
}

/* 未知 D3DDDICAPS_TYPE 的记号位（0 号位留给越界值共用，
 * 类型值 1..51 各一位；D3D9GetCaps 的 default 分支按位只记一次，之后只
 * 返回 E_NOTIMPL）。位图按进程共享，竞争无害（最多多打一行，D3D10/11 前端
 * FormatLogFirst 同口径）。 */
static volatile LONG
   g_d3d9_unsupported_caps[d3d10umd_d9caps::TYPE_LOG_SLOTS];

/* 类型 45、46、50、51 的记号位（下标同 TypeLogSlot）：应答行与拒绝行各一组，
 * 每类每进程各只写第一次。 */
static volatile LONG
   g_d3d9_word_caps_answered[d3d10umd_d9caps::TYPE_LOG_SLOTS];
static volatile LONG
   g_d3d9_word_caps_rejected[d3d10umd_d9caps::TYPE_LOG_SLOTS];

/* 视频类能力的适配器层读数（D3D9VideoCapsAcquire、D3D9VideoCapsRelease、
 * D3D9VideoProfilePlanOf）在 D3D9VideoCaps.cpp：解码一侧也调用这几个入口，放在
 * 只含视频代码的文件里，链接解码一侧时不带进本文件。本文件只经 D3D9Video.h 的
 * 声明调用它们。 */

/* 打开适配器时取 LUID 的失败原因（D3D9VideoLogOncef 的 reason，按
 * PvQaiLuidReason 编号），各写第一次。 */
static volatile LONG
   g_d3d9_luid_logged[D3D9_VIDEO_LOG_WORDS(d3d10umd_policy::PV_LUID_REASON_COUNT)];

/* 读运行时打开的这台适配器的 LUID 进 adapter->luid_*：经适配器回调
 * pfnQueryAdapterInfoCb 发 UMDRIVERPRIVATE 的 VERSION 子类型，缓冲 196 字节，
 * 解析见 UmdPolicy.h 的 ParsePvQaiLuid。读到时写一行 LUID；读不到时按原因写一次
 * （对象、字段与取值），视频读数按枚举次序取第一台本驱动的渲染侧。 */
static void
D3D9AdapterReadLuid(D3D9Adapter *adapter)
{
   using namespace d3d10umd_policy;
   unsigned char reply[PV_QAI_LUID_REPLY_BYTES];
   RKG_QAI_PRIV_HDR h;
   PvQaiLuid r;
   long hr = 0;

   adapter->luid_valid = false;
   adapter->luid_high = 0u;
   adapter->luid_low = 0u;
   if (!adapter->callbacks.pfnQueryAdapterInfoCb) {
      r = ParsePvQaiLuid(-1, NULL, 0);
      r.reason = PV_LUID_NO_CALLBACK;
   } else {
      memset(reply, 0, sizeof reply);
      memset(&h, 0, sizeof h);
      h.Magic = RKG_QAI_PRIV_MAGIC;
      h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
      h.Type = (uint16_t)RKG_QAI_VERSION;
      memcpy(reply, &h, sizeof h);

      D3DDDICB_QUERYADAPTERINFO q;
      q.pPrivateDriverData = reply;
      q.PrivateDriverDataSize = (UINT)sizeof reply;
      hr = (long)adapter->callbacks.pfnQueryAdapterInfoCb(adapter->hRTAdapter, &q);
      r = ParsePvQaiLuid(hr, reply, sizeof reply);
   }
   if (r.valid) {
      adapter->luid_valid = true;
      adapter->luid_high = r.high;
      adapter->luid_low = r.low;
      DebugPrintf("OpenAdapter: adapter LUID %08x:%08x (UMDRIVERPRIVATE VERSION "
                  "payload=%u flags=0x%08x)\n", r.high, r.low, r.payload, r.flags);
      return;
   }
   D3D9VideoLogOncef(g_d3d9_luid_logged, r.reason, true,
                     "OpenAdapter: adapter LUID not read: object=UMDRIVERPRIVATE "
                     "VERSION reply hr=0x%08lx field=%s magic=0x%08x payload=%u "
                     "flags=0x%08x (want 0x514B4752, payload >= %u, flags & 0x%x) -> "
                     "D3D9 video caps read the first render adapter of this driver "
                     "in enumeration order\n",
                     (unsigned long)hr, PvQaiLuidReasonName(r.reason), r.magic,
                     r.payload, r.flags, PV_QAI_PAYLOAD_LUID, PV_QAI_HW_F_LUID);
}

/* GUID 的短文本（日志行用）：a-b-c 与尾段的前两个字节，六个解码 profile 靠它
 * 分辨。g 为空时写 "(none)"。 */
static void
D3D9GuidText(const GUID *g, char *buf, size_t cap)
{
   if (!g) {
      snprintf(buf, cap, "(none)");
      return;
   }
   snprintf(buf, cap, "%08lx-%04x-%04x-%02x%02x",
            (unsigned long)g->Data1, (unsigned)g->Data2, (unsigned)g->Data3,
            (unsigned)g->Data4[0], (unsigned)g->Data4[1]);
}

/* 视频类能力查询的原因（D3D9VideoLogOncef 的 reason）。每个类型一个位图：一个
 * 类型只属于一组，同一类型的不同原因各写第一次，回答成功占 0 号位，不与拒绝
 * 共用。入参判定的原因按 CAPS_LOG_VERDICT + 判定值取位（DecodeVerdict、
 * VpVerdict、HdFilterVerdict 三组，各组只用在本组的类型上）。 */
enum VideoCapsLogReason {
   CAPS_LOG_OK = 0,           /* 回答成功（每个类型一行关键行） */
   CAPS_LOG_BAD_ARGS,         /* 出参为空或小于最小长度 */
   CAPS_LOG_SHORT_OUTPUT,     /* 出参放不下要写的项数 */
   CAPS_LOG_NO_EXTENSIONS,    /* 扩展设备组：没有扩展设备 */
   CAPS_LOG_FORMAT,           /* 设备 GUID 两类：输入格式不受理，返回 0 项 */
   CAPS_LOG_NO_GUID,          /* 自定帧率：pInfo 为空 */
   CAPS_LOG_UNKNOWN_GUID,     /* 自定帧率：处理器 GUID 不是报出的两个之一 */
   CAPS_LOG_NO_INFO,          /* 滤镜范围：pInfo 为空 */
   CAPS_LOG_VERDICT,          /* 入参判定的第一个原因位 */
   CAPS_LOG_REASON_LIMIT = 32
};
static_assert(CAPS_LOG_VERDICT + d3d10umd_d9vcaps::VP_FILTER_UNSUPPORTED + 1u <=
                 CAPS_LOG_REASON_LIMIT &&
              CAPS_LOG_VERDICT + d3d10umd_d9vcaps::DECODE_BAD_GEOMETRY + 1u <=
                 CAPS_LOG_REASON_LIMIT,
              "video caps log reasons fit one LONG per type");

static volatile LONG
   g_d3d9_video_caps_logged[d3d10umd_d9caps::TYPE_LOG_SLOTS];

/* 一个视频类类型的原因位图。 */
static volatile LONG *
D3D9VideoCapsLogged(unsigned type)
{
   return &g_d3d9_video_caps_logged[d3d10umd_d9caps::TypeLogSlot(type)];
}

/* 这一台适配器上 IEP2 能不能用于自适应去隔行：读数取 D3D9VideoCapsAcquire 的那
 * 一份（0xE08、节点映射与 VideoVpHw 开关），判定在 D3D9VideoProcess.cpp 的
 * D3D9VideoIep2Available。视频处理组的设备 GUID 列表、两份能力答复与 DXVA-HD 组
 * 的三个计数都取这一处，四处因此结论相同。读不到时按不可用（三张表与起点逐字段
 * 相同）。 */
static bool
D3D9VideoIep2Ok(const D3D9Adapter *adapter)
{
   return D3D9VideoIep2Available(
      D3D9VideoCapsAcquire(adapter ? adapter->hRTAdapter : NULL,
                           adapter ? adapter->luid_valid : false,
                           adapter ? adapter->luid_high : 0u,
                           adapter ? adapter->luid_low : 0u));
}

/* 解码组的八个类型（14～21）的回答。读数、门槛与要报哪些 profile 取 D3D11 一侧
 * 同一份（D3D9VideoCapsAcquire 的读数、D3D9VideoProfilePlanOf 的计划、同一张
 * PROFILE_TABLE），出参的字节布局取 D3D9VideoCaps.h
 * 第 5 节；本函数只做入参的拆包、核对与填写。
 *
 * 视频不可用、专利开关关、格式所在单元没有节点时相应的 profile 不报：14、15 两类回
 * 0 项、返回值仍是 S_OK；16～21 六类对没报出的 profile 返回 E_INVALIDARG，原因
 * 写 "not-reported"。原因不在这里重复写——第一次读数时写的那行
 * "video: caps summary" 的 not-reported=[...] 已逐行给出（验收要点：视频不可用时
 * 报告 0 个 GUID 并写一行原因）。
 *
 * 入参写不出出参、带 GUID 的六类的 GUID 不在表里 / 该 profile 没报出 / 视频描述
 * 的格式不受理（四类）、18、19 两类的宽或高为 0 时返回 E_INVALIDARG，并按类型写
 * 一行原因（对象是 GUID，字段是格式、尺寸或长度，值是原值；同一个类型只写第一
 * 次）。 */
static HRESULT
D3D9VideoDecodeCapsQuery(const D3D9Adapter *adapter,
                         const d3d10umd_d9vcaps::VideoTypeRow *row,
                         const D3DDDIARG_GETCAPS *data)
{
   using namespace d3d10umd_d9vcaps;
   using namespace d3d10umd_vidcaps;

   volatile LONG *logged = D3D9VideoCapsLogged(row->type);
   const unsigned type = row->type;

   if (!data || !data->pData || data->DataSize < DECODE_ELEM_COUNT) {
      D3D9VideoLogOncef(logged, CAPS_LOG_BAD_ARGS, true,
                        "GetCaps video decode type=%u (%s) size=%u pData=%p -> "
                        "hr=0x%08lx reason=bad-args (needed-at-least=%u)\n",
                        type, row->name, data ? data->DataSize : 0,
                        data ? (const void *)data->pData : NULL,
                        (unsigned long)VID_E_INVALIDARG,
                        (unsigned)DECODE_ELEM_COUNT);
      return (HRESULT)VID_E_INVALIDARG;
   }

   const D3D9VideoCaps *caps =
      D3D9VideoCapsAcquire(adapter ? adapter->hRTAdapter : NULL,
                           adapter ? adapter->luid_valid : false,
                           adapter ? adapter->luid_high : 0u,
                           adapter ? adapter->luid_low : 0u);
   /* 读不到时不另判：两个开关按关、读数全 0 进门槛，计划为空。 */
   const ProfilePlan plan = D3D9VideoProfilePlanOf(caps);

   /* 16、17 两类的入参只有一个 GUID（pInfo 指向它）；18～21 四类是一个
    * DXVADDI_DECODEINPUT（GUID 指针加视频描述）[网页:
    * providing-capabilities-for-video-decoding.md 的各类型一段]。 */
   const bool with_guid = type >= VID_GETDECODERTFORMATCOUNT;
   const GUID *guid = NULL;
   const DXVADDI_VIDEODESC *desc = NULL;
   if (with_guid && data->pInfo) {
      if (type <= VID_GETDECODERTFORMATS) {
         guid = (const GUID *)data->pInfo;
      } else {
         const DXVADDI_DECODEINPUT *in = (const DXVADDI_DECODEINPUT *)data->pInfo;

         guid = in->pGuid;
         desc = &in->VideoDesc;
      }
   }

   const ProfileRow *profile = NULL;
   if (guid) {
      CapsGuid g;

      memcpy(&g, guid, sizeof g);
      profile = FindProfile(g);
   }

   DecodeInputCheck chk;
   memset(&chk, 0, sizeof chk);
   /* 14、15 两类没有入参，chk 的其余项不参与判定。 */
   chk.info = data->pInfo != NULL;
   chk.guid = guid != NULL;
   chk.known = profile != NULL;
   chk.reported = profile != NULL && DecoderConfigCount(profile->guid, plan) == 1u;
   chk.format_ok = true;
   chk.geometry_ok = true;
   /* 几何只有 18、19 两类用到：CreationWidth 按宽高算出字节数；20、21 两类的
    * 配置不用尺寸，宽高为 0 也放行。 */
   chk.check_geometry = type == VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT ||
                        type == VID_GETDECODECOMPRESSEDBUFFERINFO;
   if (profile && desc) {
      chk.format_ok =
         ProfileAcceptsOutput(*profile, DecodeTargetDxgiOf(desc->Format));
      chk.geometry_ok = desc->SampleWidth != 0u && desc->SampleHeight != 0u;
   }
   const unsigned verdict = with_guid ? DecodeInputVerdict(chk) : DECODE_OK;

   if (verdict != DECODE_OK) {
      char gtext[48];

      D3D9GuidText(guid, gtext, sizeof gtext);
      D3D9VideoLogOncef(logged, CAPS_LOG_VERDICT + verdict, true,
                        "GetCaps video decode type=%u (%s) guid=%s format=%u "
                        "sample=%ux%u size=%u -> hr=0x%08lx reason=%s\n",
                        type, row->name, gtext,
                        desc ? (unsigned)desc->Format : 0u,
                        desc ? (unsigned)desc->SampleWidth : 0u,
                        desc ? (unsigned)desc->SampleHeight : 0u,
                        data->DataSize, (unsigned long)VID_E_INVALIDARG,
                        DecodeVerdictName(verdict));
      return (HRESULT)VID_E_INVALIDARG;
   }

   /* 该 profile 的输出格式：与 D3D11 一侧 ProfileAcceptsOutput 同一个判定。 */
   DecodeProfileRow profile_row;
   memset(&profile_row, 0, sizeof profile_row);
   if (profile) {
      memcpy(profile_row.guid, &profile->guid, sizeof profile_row.guid);
      profile_row.nv12 =
         ProfileAcceptsOutput(*profile, (uint32_t)DXGI_FORMAT_NV12);
      profile_row.p010 =
         ProfileAcceptsOutput(*profile, (uint32_t)DXGI_FORMAT_P010);
   }

   uint32_t count = 0u;
   switch (type) {
   case VID_GETDECODEGUIDCOUNT:
   case VID_GETDECODEGUIDS:
      count = ProfileCount(plan);
      break;
   case VID_GETDECODERTFORMATCOUNT:
   case VID_GETDECODERTFORMATS:
      count = DecodeRowFormatCount(profile_row);
      break;
   case VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT:
   case VID_GETDECODECOMPRESSEDBUFFERINFO:
      count = DecoderBufferTypeCountForCodec(profile->codec);
      break;
   default:  /* GETDECODECONFIGURATIONCOUNT 与 GETDECODECONFIGURATIONS */
      count = DecoderConfigCount(profile->guid, plan);
      break;
   }

   if (data->DataSize < DecodeOutSize(type, count)) {
      D3D9VideoLogOncef(logged, CAPS_LOG_SHORT_OUTPUT, true,
                        "GetCaps video decode type=%u (%s) size=%u count=%u -> "
                        "hr=0x%08lx reason=bad-args (needed=%u)\n",
                        type, row->name, data->DataSize, count,
                        (unsigned long)VID_E_INVALIDARG,
                        DecodeOutSize(type, count));
      return (HRESULT)VID_E_INVALIDARG;
   }

   switch (type) {
   case VID_GETDECODEGUIDCOUNT:
   case VID_GETDECODERTFORMATCOUNT:
   case VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT:
   case VID_GETDECODECONFIGURATIONCOUNT:
      *(UINT *)data->pData = count;
      break;
   case VID_GETDECODEGUIDS:
      memcpy(data->pData, plan.reportedGuids, (size_t)count * DECODE_ELEM_GUID);
      break;
   case VID_GETDECODERTFORMATS:
      DecodeRowWriteFormats(profile_row, data->pData);
      break;
   case VID_GETDECODECOMPRESSEDBUFFERINFO:
      for (uint32_t i = 0; i < count; ++i) {
         const BufferInfo info = DecoderBufferInfo(profile->codec, i,
                                                   desc->SampleWidth,
                                                   desc->SampleHeight);
         const DecodeBufferDesc buffer = DecodeBufferDescOf(info.type, info.size);

         DecodeWriteBufferDesc(buffer,
                               (uint8_t *)data->pData +
                                  (size_t)i * DECODE_ELEM_BUFFER_INFO);
      }
      break;
   default: {  /* GETDECODECONFIGURATIONS */
      const DecoderConfigSpec spec = DecoderConfigSpecForProfile(profile->guid,
                                                                 plan);
      uint8_t guid_bytes[3][16];
      DecodeConfig conf;

      memcpy(guid_bytes[0], &spec.guidConfigBitstreamEncryption,
             sizeof guid_bytes[0]);
      memcpy(guid_bytes[1], &spec.guidConfigMBcontrolEncryption,
             sizeof guid_bytes[1]);
      memcpy(guid_bytes[2], &spec.guidConfigResidDiffEncryption,
             sizeof guid_bytes[2]);
      conf = DecodeConfigOf(guid_bytes, spec.configBitstreamRaw);
      DecodeWriteConfig(conf, data->pData);
      break;
   }
   }

   /* 关键行（每个类型一次，用回答行自己的记号位）：开发板据它核对运行时问到的
    * GUID 与报出的项数。 */
   {
      char gtext[48];

      D3D9GuidText(guid, gtext, sizeof gtext);
      D3D9VideoLogOncef(
         logged, CAPS_LOG_OK, false,
         "GetCaps video decode type=%u (%s) guid=%s format=%u "
         "sample=%ux%u size=%u state=%s nt=0x%08x status=0x%08x -> "
         "hr=0x0 reason=ok (count=%u written=%u)\n",
         type, row->name, gtext,
         desc ? (unsigned)desc->Format : 0u,
         desc ? (unsigned)desc->SampleWidth : 0u,
         desc ? (unsigned)desc->SampleHeight : 0u, data->DataSize,
         (caps && caps->e08_ok) ? "read" : "read-failed",
         caps ? (unsigned)caps->e08_nt : 0u,
         caps ? (unsigned)caps->e08_status : 0u, count,
         DecodeOutSize(type, count));
   }
   return S_OK;
}

/* 视频处理组（22～30）与扩展设备组（31～33）的回答。判定与出参字节在
 * D3D9VideoCaps.h 第 6 节；本函数只拆包、核对、填写与写日志。
 *
 * 视频处理能力是设备级常量，与解码的 VIDEO_STATE 无关：绘制走设备的 3D
 * pipe，不占视频节点，视频不可用时同样可用。本函数因此不读适配器的视频
 * 读数，也不写汇总行（汇总行由解码类型的第一次查询写）。
 *
 * 扩展设备三项不实现（D3D11 一侧的扩展设备同样不支持）：GUID 数返回 0；列表与
 * 能力按原因拒绝（没有扩展 GUID 可报，运行时只会先查询计数，查询到后两项说明
 * 计数与它不一致）。
 *
 * 拒绝一律写原因：对象是设备 GUID（没有 GUID 的类型写视频描述）、字段是
 * 格式、目标格式、ProcAmp 位或滤镜序号，值是原值；同一类型只写第一次。 */

/* 出参与入参的布局：D3D9VideoCaps.h 写死的字节数、字段偏移与位值在这里对
 * SDK 头逐项核对。两个设备 GUID 的 16 字节按 GUID 的内存布局写死，这里只核
 * 大小（GUID 的取值来自 SDK 头，纯逻辑头不引 windows.h）。 */
static_assert(sizeof(GUID) == d3d10umd_d9vcaps::VP_ELEM_GUID,
              "GUID size drift");
static_assert(sizeof(D3DDDIFORMAT) == d3d10umd_d9vcaps::VP_ELEM_FORMAT,
              "D3DDDIFORMAT size drift");
static_assert(sizeof(DXVADDI_FIXED32) == 4 &&
              sizeof(DXVADDI_VALUERANGE) ==
                 d3d10umd_d9vcaps::VP_ELEM_RANGE &&
              offsetof(DXVADDI_VALUERANGE, MinValue) == 0 &&
              offsetof(DXVADDI_VALUERANGE, MaxValue) == 4 &&
              offsetof(DXVADDI_VALUERANGE, DefaultValue) == 8 &&
              offsetof(DXVADDI_VALUERANGE, StepSize) == 12,
              "DXVADDI_VALUERANGE layout drift");
static_assert(sizeof(DXVADDI_VIDEOPROCESSORCAPS) ==
                 d3d10umd_d9vcaps::VP_ELEM_CAPS &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, InputPool) == 0 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, NumForwardRefSamples) == 4 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, NumBackwardRefSamples) == 8 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, OutputFormat) == 12 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, DeinterlaceTechnology) == 16 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, ProcAmpControlCaps) == 20 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, VideoProcessorOperations) == 24 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, NoiseFilterTechnology) == 28 &&
              offsetof(DXVADDI_VIDEOPROCESSORCAPS, DetailFilterTechnology) == 32,
              "DXVADDI_VIDEOPROCESSORCAPS layout drift");
static_assert(offsetof(DXVADDI_VIDEOPROCESSORINPUT, pVideoProcGuid) == 0 &&
              offsetof(DXVADDI_VIDEOPROCESSORINPUT, VideoDesc) ==
                 sizeof(void *) &&
              offsetof(DXVADDI_VIDEOPROCESSORINPUT, RenderTargetFormat) ==
                 sizeof(void *) + sizeof(DXVADDI_VIDEODESC),
              "DXVADDI_VIDEOPROCESSORINPUT layout drift");
static_assert(offsetof(DXVADDI_QUERYPROCAMPINPUT, ProcAmpCap) ==
                 sizeof(void *) + sizeof(DXVADDI_VIDEODESC) +
                    sizeof(D3DDDIFORMAT),
              "DXVADDI_QUERYPROCAMPINPUT layout drift");
static_assert(offsetof(DXVADDI_QUERYFILTERPROPERTYRANGEINPUT, FilterSetting) ==
                 sizeof(void *) + sizeof(DXVADDI_VIDEODESC) +
                    sizeof(D3DDDIFORMAT),
              "DXVADDI_QUERYFILTERPROPERTYRANGEINPUT layout drift");
static_assert((unsigned)d3d10umd_d9vcaps::VP_OP_YUV2RGB ==
                 (unsigned)DXVADDI_VIDEOPROCESS_YUV2RGB &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_STRETCHX ==
                 (unsigned)DXVADDI_VIDEOPROCESS_STRETCHX &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_STRETCHY ==
                 (unsigned)DXVADDI_VIDEOPROCESS_STRETCHY &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_ALPHABLEND ==
                 (unsigned)DXVADDI_VIDEOPROCESS_ALPHABLEND &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_SUBRECTS ==
                 (unsigned)DXVADDI_VIDEOPROCESS_SUBRECTS &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_SUBSTREAMS ==
                 (unsigned)DXVADDI_VIDEOPROCESS_SUBSTREAMS &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_SUBSTREAMSEXTENDED ==
                 (unsigned)DXVADDI_VIDEOPROCESS_SUBSTREAMSEXTENDED &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_YUV2RGBEXTENDED ==
                 (unsigned)DXVADDI_VIDEOPROCESS_YUV2RGBEXTENDED &&
              (unsigned)d3d10umd_d9vcaps::VP_OP_ALPHABLENDEXTENDED ==
                 (unsigned)DXVADDI_VIDEOPROCESS_ALPHABLENDEXTENDED,
              "video process operation drift");
static_assert((unsigned)d3d10umd_d9vcaps::VP_PROCAMP_BRIGHTNESS ==
                 (unsigned)DXVADDI_PROCAMP_BRIGHTNESS &&
              (unsigned)d3d10umd_d9vcaps::VP_PROCAMP_CONTRAST ==
                 (unsigned)DXVADDI_PROCAMP_CONTRAST &&
              (unsigned)d3d10umd_d9vcaps::VP_PROCAMP_HUE ==
                 (unsigned)DXVADDI_PROCAMP_HUE &&
              (unsigned)d3d10umd_d9vcaps::VP_PROCAMP_SATURATION ==
                 (unsigned)DXVADDI_PROCAMP_SATURATION,
              "procamp bit drift");
static_assert((unsigned)d3d10umd_d9vcaps::VP_DEINTERLACE_BOBVERTICALSTRETCH ==
                 (unsigned)DXVADDI_DEINTERLACETECH_BOBVERTICALSTRETCH,
              "deinterlace technology drift");
static_assert((unsigned)d3d10umd_d9vcaps::D3D9_POOL_VIDEOMEMORY ==
                 (unsigned)D3DDDIPOOL_VIDEOMEMORY,
              "pool value drift");
static_assert((unsigned)d3d10umd_d9vcaps::VP_FILTER_SETTING_MIN ==
                 (unsigned)DXVADDI_NOISEFILTER_LUMALEVEL &&
              (unsigned)d3d10umd_d9vcaps::VP_FILTER_SETTING_MAX ==
                 (unsigned)DXVADDI_DETAILFILTER_CHROMARADIUS,
              "filter setting range drift");

/* DXVA-HD 六类的 Caps3 位、三个结构的大小与字段
 * 偏移、设备能力与滤镜序号的位值，都与 SDK 头逐项对齐。 */
static_assert(d3d10umd_d9vcaps::VID_CAPS3_DXVAHD == D3DCAPS3_DXVAHD,
              "caps3 dxvahd bit drift");
static_assert(sizeof(DXVAHDDDI_VPDEVCAPS) ==
                 d3d10umd_d9vcaps::HD_ELEM_DEVICE_CAPS &&
              offsetof(DXVAHDDDI_VPDEVCAPS, DeviceCaps) == 4 &&
              offsetof(DXVAHDDDI_VPDEVCAPS, InputPool) == 20 &&
              offsetof(DXVAHDDDI_VPDEVCAPS, OutputFormatCount) == 24 &&
              offsetof(DXVAHDDDI_VPDEVCAPS, MaxStreamStates) == 40,
              "DXVAHDDDI_VPDEVCAPS layout drift");
static_assert(sizeof(DXVAHDDDI_VPCAPS) == d3d10umd_d9vcaps::HD_ELEM_VP_CAPS &&
              offsetof(DXVAHDDDI_VPCAPS, PastFrames) == 16 &&
              offsetof(DXVAHDDDI_VPCAPS, CustomRateCount) == 32,
              "DXVAHDDDI_VPCAPS layout drift");
static_assert(sizeof(DXVAHDDDI_CUSTOM_RATE_DATA) ==
                 d3d10umd_d9vcaps::HD_ELEM_CUSTOM_RATE,
              "DXVAHDDDI_CUSTOM_RATE_DATA layout drift");
static_assert(sizeof(DXVAHDDDI_FILTER_RANGE_DATA) ==
                 d3d10umd_d9vcaps::HD_ELEM_FILTER_RANGE &&
              offsetof(DXVAHDDDI_FILTER_RANGE_DATA, Multiplier) == 12,
              "DXVAHDDDI_FILTER_RANGE_DATA layout drift");
static_assert((unsigned)d3d10umd_d9vcaps::HD_DEVICE_RGB_RANGE ==
                 (unsigned)DXVAHDDDI_DEVICE_CAPS_RGB_RANGE_CONVERSION &&
              (unsigned)d3d10umd_d9vcaps::HD_DEVICE_YCBCR_MATRIX ==
                 (unsigned)DXVAHDDDI_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION &&
              (unsigned)d3d10umd_d9vcaps::HD_DEVICE_NOMINAL_RANGE ==
                 (unsigned)DXVAHDDDI_DEVICE_CAPS_NOMINAL_RANGE &&
              (unsigned)d3d10umd_d9vcaps::HD_FEATURE_ALPHA_FILL ==
                 (unsigned)DXVAHDDDI_FEATURE_CAPS_ALPHA_FILL &&
              (unsigned)d3d10umd_d9vcaps::HD_FEATURE_ROTATION ==
                 (unsigned)DXVAHDDDI_FEATURE_CAPS_ROTATION &&
              (unsigned)d3d10umd_d9vcaps::HD_FILTER_CAPS ==
                 (unsigned)(DXVAHDDDI_FILTER_CAPS_BRIGHTNESS |
                            DXVAHDDDI_FILTER_CAPS_CONTRAST |
                            DXVAHDDDI_FILTER_CAPS_HUE |
                            DXVAHDDDI_FILTER_CAPS_SATURATION) &&
              (unsigned)d3d10umd_d9vcaps::HD_PROC_DEINTERLACE_BOB ==
                 (unsigned)DXVAHDDDI_PROCESSOR_CAPS_DEINTERLACE_BOB,
              "dxvahd caps bit drift");
static_assert((unsigned)d3d10umd_d9vcaps::HD_FILTER_BRIGHTNESS ==
                 (unsigned)DXVAHDDDI_FILTER_BRIGHTNESS &&
              (unsigned)d3d10umd_d9vcaps::HD_FILTER_CONTRAST ==
                 (unsigned)DXVAHDDDI_FILTER_CONTRAST &&
              (unsigned)d3d10umd_d9vcaps::HD_FILTER_HUE ==
                 (unsigned)DXVAHDDDI_FILTER_HUE &&
              (unsigned)d3d10umd_d9vcaps::HD_FILTER_SATURATION ==
                 (unsigned)DXVAHDDDI_FILTER_SATURATION &&
              (unsigned)d3d10umd_d9vcaps::HD_FILTER_COUNT ==
                 (unsigned)DXVAHDDDI_FILTER_ANAMORPHIC_SCALING + 1u,
              "dxvahd filter index drift");

static HRESULT
D3D9VideoProcessCapsQuery(const D3D9Adapter *adapter,
                          const d3d10umd_d9vcaps::VideoTypeRow *row,
                          const D3DDDIARG_GETCAPS *data)
{
   using namespace d3d10umd_d9vcaps;

   const unsigned type = row->type;
   volatile LONG *logged = D3D9VideoCapsLogged(type);
   const bool iep2 = D3D9VideoIep2Ok(adapter);

   if (!data || !data->pData || data->DataSize < VIDEO_MIN_OUT_SIZE) {
      D3D9VideoLogOncef(logged, CAPS_LOG_BAD_ARGS, true,
                        "GetCaps video type=%u (%s) group=%s size=%u pData=%p -> "
                        "hr=0x%08lx reason=bad-args (needed-at-least=%u)\n",
                        type, row->name, VideoGroupName(row->group),
                        data ? data->DataSize : 0,
                        data ? (const void *)data->pData : NULL,
                        (unsigned long)VID_E_INVALIDARG,
                        (unsigned)VIDEO_MIN_OUT_SIZE);
      return (HRESULT)VID_E_INVALIDARG;
   }

   /* 扩展设备三项：D3D11 一侧的扩展设备同样不支持，GUID 数为 0，列表与能力按
    * 原因拒绝。 */
   if (row->group == VGROUP_EXTENSION) {
      if (VpExtensionAnswerFor(type) == VP_EXTENSION_COUNT_ZERO) {
         *(UINT *)data->pData = 0u;
         D3D9VideoLogOncef(
            logged, CAPS_LOG_OK, false,
            "GetCaps video type=%u (%s) group=extension size=%u pData=%p -> "
            "hr=0x0 reason=ok (count=0, no extension modes)\n",
            type, row->name, data->DataSize, (const void *)data->pData);
         return S_OK;
      }

      char gtext[48];
      const GUID *ext_guid = NULL;
      unsigned cap_type = 0u;

      if (type == VID_GETEXTENSIONCAPS && data->pInfo) {
         const DXVADDI_QUERYEXTENSIONCAPSINPUT *in =
            (const DXVADDI_QUERYEXTENSIONCAPSINPUT *)data->pInfo;

         ext_guid = in->pGuid;
         cap_type = in->CapType;
      }
      D3D9GuidText(ext_guid, gtext, sizeof gtext);
      D3D9VideoLogOncef(logged, CAPS_LOG_NO_EXTENSIONS, true,
                        "GetCaps video type=%u (%s) group=extension guid=%s "
                        "captype=%u size=%u pData=%p -> hr=0x%08lx "
                        "reason=no-extensions (the extension GUID count is 0; "
                        "DXVA2 extension devices are not implemented)\n",
                        type, row->name, gtext, cap_type, data->DataSize,
                        (const void *)data->pData, (unsigned long)VID_E_INVALIDARG);
      return (HRESULT)VID_E_INVALIDARG;
   }

   /* 视频处理九类：按类型拆入参。22、23 两类的 pInfo 是 DXVADDI_VIDEODESC，
    * 其余是带设备 GUID 的三个结构 [网页:
    * providing-capabilities-for-video-processing.md 的各类型一段]。 */
   const GUID *guid = NULL;
   uint32_t src_format = 0u;
   uint32_t rt_format = 0u;
   uint32_t procamp_cap = 0u;
   uint32_t filter_setting = 0u;
   uint32_t sample_format = 0u;
   bool has_desc = false;

   switch (type) {
   case VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT:
   case VID_GETVIDEOPROCESSORDEVICEGUIDS:
      if (data->pInfo) {
         const DXVADDI_VIDEODESC *desc =
            (const DXVADDI_VIDEODESC *)data->pInfo;

         src_format = (uint32_t)desc->Format;
         /* DXVADDI_EXTENDEDFORMAT 的低 8 位是 SampleFormat [SDK: um/d3dumddi.h DXVADDI_EXTENDEDFORMAT]。 */
         sample_format = (uint32_t)desc->SampleFormat.Value & 0xFFu;
         has_desc = true;
      }
      break;
   case VID_GETVIDEOPROCESSORRTFORMATCOUNT:
   case VID_GETVIDEOPROCESSORRTFORMATS:
   case VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT:
   case VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS:
   case VID_GETVIDEOPROCESSORCAPS:
      if (data->pInfo) {
         const DXVADDI_VIDEOPROCESSORINPUT *in =
            (const DXVADDI_VIDEOPROCESSORINPUT *)data->pInfo;

         guid = in->pVideoProcGuid;
         src_format = (uint32_t)in->VideoDesc.Format;
         rt_format = (uint32_t)in->RenderTargetFormat;
         has_desc = true;
      }
      break;
   case VID_GETPROCAMPRANGE:
      if (data->pInfo) {
         const DXVADDI_QUERYPROCAMPINPUT *in =
            (const DXVADDI_QUERYPROCAMPINPUT *)data->pInfo;

         guid = in->pVideoProcGuid;
         src_format = (uint32_t)in->VideoDesc.Format;
         rt_format = (uint32_t)in->RenderTargetFormat;
         procamp_cap = in->ProcAmpCap;
         has_desc = true;
      }
      break;
   default:  /* FILTERPROPERTYRANGE */
      if (data->pInfo) {
         const DXVADDI_QUERYFILTERPROPERTYRANGEINPUT *in =
            (const DXVADDI_QUERYFILTERPROPERTYRANGEINPUT *)data->pInfo;

         guid = in->pVideoProcGuid;
         src_format = (uint32_t)in->VideoDesc.Format;
         rt_format = (uint32_t)in->RenderTargetFormat;
         filter_setting = in->FilterSetting;
         has_desc = true;
      }
      break;
   }

   /* 设备 GUID 的两类：格式不受理时返回 0 项（计数 0、列表不写），返回值仍是
    * S_OK——这与解码的 14、15 两类同一口径，运行时据 0 项判定这个格式没有
    * 视频处理设备。pInfo 为空时不带格式地查询，按两种格式都收回答。 */
   if (type <= VID_GETVIDEOPROCESSORDEVICEGUIDS) {
      const bool format_ok = !has_desc || VpFormatAccepted(src_format);
      /* 隔行的视频描述不列逐行设备；IEP2 可用时列自适应与 bob（VpDeviceListFor）。 */
      unsigned devices[VP_DEVICE_COUNT];
      const unsigned listed = VpDeviceListFor(sample_format, devices, iep2);
      const uint32_t count = format_ok ? (uint32_t)listed : 0u;

      if (data->DataSize < VpOutSize(type, count)) {
         D3D9VideoLogOncef(logged, CAPS_LOG_SHORT_OUTPUT, true,
                           "GetCaps video type=%u (%s) group=video-process "
                           "format=%u size=%u count=%u -> hr=0x%08lx "
                           "reason=bad-args (needed=%u)\n",
                           type, row->name, src_format, data->DataSize, count,
                           (unsigned long)VID_E_INVALIDARG,
                           VpOutSize(type, count));
         return (HRESULT)VID_E_INVALIDARG;
      }
      if (count == 0u) {
         D3D9VideoLogOncef(logged, CAPS_LOG_FORMAT, true,
                           "GetCaps video type=%u (%s) group=video-process "
                           "format=%u -> hr=0x0 reason=format (the accepted input "
                           "formats are NV12, P010, YUY2 and AYUV; reporting 0 "
                           "devices)\n",
                           type, row->name, src_format);
         return S_OK;
      }
      if (type == VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT) {
         *(UINT *)data->pData = count;
      } else {
         for (uint32_t i = 0; i < count; ++i)
            memcpy((uint8_t *)data->pData + (size_t)i * VP_ELEM_GUID,
                   VpDeviceGuidAt(devices[i]), VP_ELEM_GUID);
      }
      D3D9VideoLogOncef(
         logged, CAPS_LOG_OK, false,
         "GetCaps video type=%u (%s) group=video-process format=%u "
         "sample-format=%u size=%u -> hr=0x0 reason=ok (count=%u: %s)\n",
         type, row->name, src_format, sample_format, data->DataSize, count,
         count == 1u ? "bob"
                     : (devices[0] == 2u ? "adaptive, bob" : "progressive, bob"));
      return S_OK;
   }

   /* 其余七类：入参核对按 D3D9VideoCaps.h 的次序取第一个不成立的。 */
   VpInputCheck chk;

   memset(&chk, 0, sizeof chk);
   chk.info = data->pInfo != NULL;
   chk.guid = guid != NULL;
   chk.known = guid != NULL && VpGuidIndex((const uint8_t *)guid) >= 0;
   chk.format_ok = has_desc && VpFormatAccepted(src_format);
   chk.check_rt = type == VID_GETVIDEOPROCESSORCAPS ||
                  type == VID_GETPROCAMPRANGE ||
                  type == VID_FILTERPROPERTYRANGE;
   chk.rt_ok = VpRtFormatIndex(rt_format) >= 0;
   chk.check_procamp = type == VID_GETPROCAMPRANGE;
   chk.procamp_ok = VpProcAmpIndex(procamp_cap) >= 0;
   chk.check_filter = type == VID_FILTERPROPERTYRANGE;
   chk.filter_ok = VpFilterSettingIndex(filter_setting) >= 0;

   const unsigned verdict = VpInputVerdict(chk);
   const int device = chk.known ? VpGuidIndex((const uint8_t *)guid) : -1;

   if (verdict != VP_OK) {
      char gtext[48];
      const char *note =
         verdict == VP_FILTER_UNSUPPORTED
            ? " (the noise-reduction and detail-enhancement filters are not "
              "reported, so FILTERPROPERTYRANGE rejects all 12 settings)"
            : "";

      D3D9GuidText(guid, gtext, sizeof gtext);
      D3D9VideoLogOncef(logged, CAPS_LOG_VERDICT + verdict, true,
                        "GetCaps video type=%u (%s) group=video-process guid=%s "
                        "device=%d format=%u rt=%u procamp=0x%x filter=%u (%s) "
                        "size=%u -> hr=0x%08lx reason=%s%s\n",
                        type, row->name, gtext, device, src_format, rt_format,
                        procamp_cap, filter_setting,
                        VpFilterSettingName(filter_setting), data->DataSize,
                        (unsigned long)VID_E_INVALIDARG, VpVerdictName(verdict),
                        note);
      return (HRESULT)VID_E_INVALIDARG;
   }

   uint32_t count = 1u;

   if (type == VID_GETVIDEOPROCESSORRTFORMATCOUNT ||
       type == VID_GETVIDEOPROCESSORRTFORMATS)
      count = VpRtFormatCount();
   else if (type == VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT ||
            type == VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS)
      count = VpSubStreamFormatCountFor(rt_format);

   if (data->DataSize < VpOutSize(type, count)) {
      D3D9VideoLogOncef(logged, CAPS_LOG_SHORT_OUTPUT, true,
                        "GetCaps video type=%u (%s) group=video-process "
                        "format=%u rt=%u size=%u count=%u -> hr=0x%08lx "
                        "reason=bad-args (needed=%u)\n",
                        type, row->name, src_format, rt_format, data->DataSize,
                        count, (unsigned long)VID_E_INVALIDARG,
                        VpOutSize(type, count));
      return (HRESULT)VID_E_INVALIDARG;
   }

   switch (type) {
   case VID_GETVIDEOPROCESSORRTFORMATCOUNT:
   case VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT:
      *(UINT *)data->pData = count;
      break;
   case VID_GETVIDEOPROCESSORRTFORMATS:
      for (uint32_t i = 0; i < count; ++i)
         ((uint32_t *)data->pData)[i] = VpRtFormatAt(i);
      break;
   case VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS:
      for (uint32_t i = 0; i < count; ++i)
         ((uint32_t *)data->pData)[i] = VpSubStreamFormatAt(i);
      break;
   case VID_GETVIDEOPROCESSORCAPS: {
      const VpCaps caps = VpCapsOf((unsigned)device, rt_format, iep2);

      VpWriteCaps(caps, data->pData);
      break;
   }
   default: {  /* GETPROCAMPRANGE */
      const VpValueRange range =
         VpProcAmpRange((unsigned)VpProcAmpIndex(procamp_cap));

      VpWriteRange(range, data->pData);
      break;
   }
   }

   /* 关键行（每个类型一次）：开发板据它核对运行时查询到的设备、格式与报出的项
    * 数。GUID 的取值见 D3D9VideoCaps.h 第 6 节。 */
   {
      char gtext[48];

      D3D9GuidText(guid, gtext, sizeof gtext);
      D3D9VideoLogOncef(
         logged, CAPS_LOG_OK, false,
         "GetCaps video type=%u (%s) group=video-process guid=%s device=%s "
         "format=%u rt=%u procamp=0x%x filter=%u (%s) size=%u -> hr=0x0 "
         "reason=ok (count=%u written=%u)\n",
         type, row->name, gtext,
         device == 2 ? "adaptive" : (device == 1 ? "bob" : "progressive"),
         src_format, rt_format,
         procamp_cap, filter_setting, VpFilterSettingName(filter_setting),
         data->DataSize, count, VpOutSize(type, count));
   }
   return S_OK;
}

/* DXVA-HD 组六个类型的回答。入参与出参
 * ：
 *   36 GETVPDEVCAPS        pInfo = DXVAHDDDI_DEVICE_DESC（可空），出参 44 字节
 *   37 GETVPOUTPUTFORMATS  同上，出参 2 个 D3DDDIFORMAT
 *   38 GETVPINPUTFORMATS   同上，出参 6 个 D3DDDIFORMAT
 *   39 GETVPCAPS           同上，出参 2 或 3 个 DXVAHDDDI_VPCAPS
 *   40 GETVPCUSTOMRATES    pInfo = 处理器 GUID，出参 0 项
 *   41 GETVPFILTERRANGE    pInfo = DXVAHDDDI_FILTER 值，出参 16 字节
 * 36～39 的入参不参与回答：内容描述只给帧格式、帧率与尺寸，本驱动按输入表面
 * 的实际尺寸绘制（与视频处理能力同一口径）。回答不读解码用的视频状态、不随
 * VideoEnable 变：DXVA-HD 的绘制走设备的 3D pipe，与 DXVA2 视频处理同一份实现，
 * 两组同一口径（D3D9VideoProcessCapsQuery 同样不读）；Caps3 的 DXVAHD 位因此
 * 无条件置位。
 * 处理器项数取 IEP2 的可用性（D3D9VideoIep2Ok）：可用时三个（多一个自适应去
 * 隔行），否则两个，与起点逐字段相同。这个读数只判单元 8 的节点与 VideoVpHw
 * 开关，不看 VideoEnable 与 Running（IEP2 的上电链有自己的开关）。 */
static HRESULT
D3D9VideoHdCapsQuery(const D3D9Adapter *adapter,
                     const d3d10umd_d9vcaps::VideoTypeRow *row,
                     const D3DDDIARG_GETCAPS *data)
{
   using namespace d3d10umd_d9vcaps;

   const unsigned type = row->type;
   volatile LONG *logged = D3D9VideoCapsLogged(type);
   const bool iep2 = D3D9VideoIep2Ok(adapter);

   if (!data || !data->pData || data->DataSize < VIDEO_MIN_OUT_SIZE) {
      D3D9VideoLogOncef(logged, CAPS_LOG_BAD_ARGS, true,
                        "GetCaps video type=%u (%s) group=dxvahd size=%u pData=%p "
                        "-> hr=0x%08lx reason=bad-args (needed-at-least=%u)\n",
                        type, row->name, data ? data->DataSize : 0,
                        data ? (const void *)data->pData : NULL,
                        (unsigned long)VID_E_INVALIDARG,
                        (unsigned)VIDEO_MIN_OUT_SIZE);
      return (HRESULT)VID_E_INVALIDARG;
   }

   /* 40：自定帧率。入参是处理器 GUID；两个处理器的自定帧率数都是 0，运行时
    * 不会在计数为 0 时取列表，取到时返回 0 项。 */
   if (type == VID_DXVAHD_GETVPCUSTOMRATES) {
      char gtext[48];
      const GUID *guid = (const GUID *)data->pInfo;

      if (!guid) {
         D3D9VideoLogOncef(logged, CAPS_LOG_NO_GUID, true,
                           "GetCaps video type=%u (%s) group=dxvahd guid=NULL "
                           "size=%u -> hr=0x%08lx reason=no-guid (pInfo must point "
                           "to a processor GUID)\n",
                           type, row->name, data->DataSize,
                           (unsigned long)VID_E_INVALIDARG);
         return (HRESULT)VID_E_INVALIDARG;
      }
      const int device = VpGuidIndex((const uint8_t *)guid);

      if (device < 0) {
         D3D9GuidText(guid, gtext, sizeof gtext);
         D3D9VideoLogOncef(logged, CAPS_LOG_UNKNOWN_GUID, true,
                           "GetCaps video type=%u (%s) group=dxvahd guid=%s "
                           "size=%u -> hr=0x%08lx reason=unknown-guid (the two "
                           "processor GUIDs are the progressive and bob ones "
                           "reported by DXVAHD_GETVPCAPS)\n",
                           type, row->name, gtext, data->DataSize,
                           (unsigned long)VID_E_INVALIDARG);
         return (HRESULT)VID_E_INVALIDARG;
      }
      D3D9GuidText(guid, gtext, sizeof gtext);
      D3D9VideoLogOncef(logged, CAPS_LOG_OK, false,
                               "GetCaps video type=%u (%s) group=dxvahd guid=%s "
                               "device=%s size=%u -> hr=0x0 reason=ok (count=0, no "
                               "custom rates)\n",
                               type, row->name, gtext,
                               device == 2 ? "adaptive"
                                           : (device == 1 ? "bob" : "progressive"),
                               data->DataSize);
      return S_OK;
   }

   /* 41：滤镜范围。入参是 DXVAHDDDI_FILTER 值（一个 UINT）。 */
   if (type == VID_DXVAHD_GETVPFILTERRANGE) {
      if (!data->pInfo) {
         D3D9VideoLogOncef(logged, CAPS_LOG_NO_INFO, true,
                           "GetCaps video type=%u (%s) group=dxvahd size=%u -> "
                           "hr=0x%08lx reason=no-info (pInfo must point to a "
                           "DXVAHDDDI_FILTER value)\n",
                           type, row->name, data->DataSize,
                           (unsigned long)VID_E_INVALIDARG);
         return (HRESULT)VID_E_INVALIDARG;
      }
      const uint32_t filter = *(const uint32_t *)data->pInfo;
      const unsigned verdict = HdFilterVerdictOf(filter);

      if (verdict != HD_FILTER_OK) {
         D3D9VideoLogOncef(logged, CAPS_LOG_VERDICT + verdict, true,
                           "GetCaps video type=%u (%s) group=dxvahd filter=%u (%s) "
                           "size=%u -> hr=0x%08lx reason=%s%s\n",
                           type, row->name, filter, HdFilterName(filter),
                           data->DataSize, (unsigned long)VID_E_INVALIDARG,
                           HdFilterVerdictName(verdict),
                           verdict == HD_FILTER_UNSUPPORTED
                              ? " (the noise-reduction, edge-enhancement and "
                                "anamorphic-scaling filters are not reported)"
                              : "");
         return (HRESULT)VID_E_INVALIDARG;
      }
      if (data->DataSize < HdOutSize(type, 1u)) {
         D3D9VideoLogOncef(logged, CAPS_LOG_SHORT_OUTPUT, true,
                           "GetCaps video type=%u (%s) group=dxvahd filter=%u (%s) "
                           "size=%u -> hr=0x%08lx reason=bad-args (needed=%u)\n",
                           type, row->name, filter, HdFilterName(filter),
                           data->DataSize, (unsigned long)VID_E_INVALIDARG,
                           HdOutSize(type, 1u));
         return (HRESULT)VID_E_INVALIDARG;
      }
      HdWriteFilterRange(HdFilterRangeOf(filter), data->pData);
      D3D9VideoLogOncef(logged, CAPS_LOG_OK, false,
                               "GetCaps video type=%u (%s) group=dxvahd filter=%u "
                               "(%s) size=%u -> hr=0x0 reason=ok (count=1 "
                               "written=%u)\n",
                               type, row->name, filter, HdFilterName(filter),
                               data->DataSize, HdOutSize(type, 1u));
      return S_OK;
   }

   /* 36～39：按项数写出参。项数与 36 回答的三个计数同源（D3D9VideoCaps.h 的
    * HdItemCount 与 HdDeviceCapsOf）。 */
   const uint32_t count = HdItemCount(type, iep2);
   const uint32_t needed = HdOutSize(type, count);

   if (data->DataSize < needed) {
      D3D9VideoLogOncef(logged, CAPS_LOG_SHORT_OUTPUT, true,
                        "GetCaps video type=%u (%s) group=dxvahd size=%u pData=%p "
                        "count=%u -> hr=0x%08lx reason=bad-args (needed=%u)\n",
                        type, row->name, data->DataSize,
                        (const void *)data->pData, count,
                        (unsigned long)VID_E_INVALIDARG, needed);
      return (HRESULT)VID_E_INVALIDARG;
   }

   switch (type) {
   case VID_DXVAHD_GETVPDEVCAPS:
      HdWriteDeviceCaps(HdDeviceCapsOf(iep2), data->pData);
      break;
   case VID_DXVAHD_GETVPOUTPUTFORMATS:
      for (uint32_t i = 0; i < count; ++i)
         HdWriteFormat(HdOutputFormatAt(i),
                       (uint8_t *)data->pData + (size_t)i * HD_ELEM_FORMAT);
      break;
   case VID_DXVAHD_GETVPINPUTFORMATS:
      for (uint32_t i = 0; i < count; ++i)
         HdWriteFormat(HdInputFormatAt(i),
                       (uint8_t *)data->pData + (size_t)i * HD_ELEM_FORMAT);
      break;
   default:  /* GETVPCAPS */
      for (uint32_t i = 0; i < count; ++i)
         HdWriteVpCaps(HdVpCapsOf(i, iep2),
                       (uint8_t *)data->pData + (size_t)i * HD_ELEM_VP_CAPS);
      break;
   }

   /* 关键行（每个类型一次）：开发板据它核对运行时查到的处理器、输入与输出
    * 格式的项数。 */
   D3D9VideoLogOncef(logged, CAPS_LOG_OK, false,
                            "GetCaps video type=%u (%s) group=dxvahd size=%u "
                            "pData=%p -> hr=0x0 reason=ok (count=%u written=%u)\n",
                            type, row->name, data->DataSize,
                            (const void *)data->pData, count, needed);
   return S_OK;
}

/* 视频类类型的回答：解码组的八个类型走上一条，视频处理与扩展设备两组走上
 * 一条（D3D9VideoProcessCapsQuery），DXVA-HD 六类上一条
 * （D3D9VideoHdCapsQuery）。入参写不出一个出参时返回 E_INVALIDARG。日志按（类型，
 * 原因）只写第一次（D3D9VideoCapsLogged 与 VideoCapsLogReason）：同一类型的
 * 成功行与各种拒绝各写一次。 */
static HRESULT
D3D9VideoCapsQuery(const D3D9Adapter *adapter,
                   const d3d10umd_d9vcaps::VideoTypeRow *row,
                   const D3DDDIARG_GETCAPS *data)
{
   if (row->group == d3d10umd_d9vcaps::VGROUP_DECODE)
      return D3D9VideoDecodeCapsQuery(adapter, row, data);
   if (row->group == d3d10umd_d9vcaps::VGROUP_VP ||
       row->group == d3d10umd_d9vcaps::VGROUP_EXTENSION)
      return D3D9VideoProcessCapsQuery(adapter, row, data);
   return D3D9VideoHdCapsQuery(adapter, row, data);
}

/* 类型 45、46、50、51：取值与判定在 D3D9Caps.h 的 WordCapsFill，这里只写日志。
 * 返回 false 表示不是这四类，调用方继续原来的路由。 */
static bool
D3D9WordCapsQuery(const D3DDDIARG_GETCAPS *data, HRESULT *hr)
{
   const unsigned type = (unsigned)data->Type;
   d3d10umd_d9caps::WordCapsAnswer answer;

   switch (d3d10umd_d9caps::WordCapsFill(type, data->pData, data->DataSize,
                                         &answer)) {
   case d3d10umd_d9caps::WORD_CAPS_NOT_THIS_TYPE:
      return false;
   case d3d10umd_d9caps::WORD_CAPS_BAD_DATA:
      D3D9WarnOncef(&g_d3d9_word_caps_rejected[
                       d3d10umd_d9caps::TypeLogSlot(type)],
                    "GetCaps: type=%u (%s) rejected pData=%p size=%u "
                    "required=%u -> E_INVALIDARG\n",
                    type, answer.type_name, data->pData, data->DataSize,
                    answer.count * 4u);
      *hr = E_INVALIDARG;
      return true;
   case d3d10umd_d9caps::WORD_CAPS_ANSWERED:
      break;
   }

   if (InterlockedCompareExchange(
          &g_d3d9_word_caps_answered[d3d10umd_d9caps::TypeLogSlot(type)],
          1, 0) == 0) {
      if (answer.count > 1)
         DebugPrintf("d3d9ddi: GetCaps type=%u (%s) answered size=%u "
                     "%s=%u %s=%u\n",
                     type, answer.type_name, data->DataSize,
                     answer.word_names[0], answer.words[0],
                     answer.word_names[1], answer.words[1]);
      else
         DebugPrintf("d3d9ddi: GetCaps type=%u (%s) answered size=%u %s=%u\n",
                     type, answer.type_name, data->DataSize,
                     answer.word_names[0], answer.words[0]);
   }
   *hr = S_OK;
   return true;
}

/* 类型 42～44（内容保护的能力、证书大小与证书）的系统一侧在
 * D3D9Crypto.cpp：判定与常量在 D3D9Crypto.h（纯头，不引 WDK 头）。这里只声明
 * 三个查询，转调处见 D3D9GetCaps 的三个 case。 */
HRESULT D3D9ContentProtectionCapsQuery(const D3DDDIARG_GETCAPS *data);
HRESULT D3D9CertificateSizeQuery(const D3DDDIARG_GETCAPS *data);
HRESULT D3D9CertificateQuery(const D3DDDIARG_GETCAPS *data);

static HRESULT APIENTRY
D3D9GetCaps(HANDLE hAdapter, const D3DDDIARG_GETCAPS *data)
{
   D3D9Tracef("GetCaps enter hAdapter=%p data=%p type=%u pInfo=%p pData=%p size=%u\n",
              hAdapter, data, data ? data->Type : 0, data ? data->pInfo : NULL,
              data ? data->pData : NULL, data ? data->DataSize : 0);

   if (!hAdapter || !data)
      return E_INVALIDARG;

   const D3D9Adapter *adapter = (const D3D9Adapter *)hAdapter;

   switch (data->Type) {
   case D3DDDICAPS_DDRAW:
      if (FAILED(D3D9ValidateData(data, sizeof(DDRAW_CAPS))))
         return E_INVALIDARG;
      memset(data->pData, 0, data->DataSize);
      ((DDRAW_CAPS *)data->pData)->Caps = DDRAW_CAPS_ZBLTS |
                                          DDRAW_CAPS_BLTDEPTHFILL;
      ((DDRAW_CAPS *)data->pData)->Caps2 = DDRAW_CAPS2_DYNAMICTEXTURES;
      ((DDRAW_CAPS *)data->pData)->CKeyCaps = 0;
      ((DDRAW_CAPS *)data->pData)->FxCaps = 0;
      D3D9Tracef("GetCaps DDRAW caps=0x%08x caps2=0x%08x\n",
                 ((DDRAW_CAPS *)data->pData)->Caps,
                 ((DDRAW_CAPS *)data->pData)->Caps2);
      return S_OK;
   case D3DDDICAPS_DDRAW_MODE_SPECIFIC:
      if (FAILED(D3D9ValidateData(data, sizeof(DDRAW_MODE_SPECIFIC_CAPS))))
         return E_INVALIDARG;
      {
         /* Head 是入参（问哪个显示头的模式能力），其余是
          * 出参 [SDK: um/d3dumddi.h 的 DDRAW_MODE_SPECIFIC_CAPS]。整块清零会把
          * Head 也清掉，多头的第二台显示器问过来会回成头 0。因此这里先读
          * 再清，Head 原样回。本驱动没有叠加平面与颜色键，能力位全 0；换
          * 模式后这些位不会变（文档写明能力可能随显示模式变化，本驱动没有
          * 可变的项）。 */
         DDRAW_MODE_SPECIFIC_CAPS *mode_caps =
            (DDRAW_MODE_SPECIFIC_CAPS *)data->pData;
         const UINT head = mode_caps->Head;

         memset(data->pData, 0, data->DataSize);
         mode_caps->Head = head;
         D3D9Tracef("GetCaps DDRAW_MODE_SPECIFIC head=%u caps=0 ckey=0 "
                    "fx=0 overlays=0\n", head);
      }
      return S_OK;
   case D3DDDICAPS_GETFORMATCOUNT:
      if (FAILED(D3D9ValidateData(data, sizeof(UINT))))
         return E_INVALIDARG;
      *(UINT *)data->pData = adapter->caps_format_count;
      D3D9Tracef("GetCaps FORMATCOUNT count=%u\n", *(UINT *)data->pData);
      return S_OK;
   case D3DDDICAPS_GETFORMATDATA:
      if (FAILED(D3D9ValidateData(data,
                                  adapter->caps_format_count *
                                     sizeof(FORMATOP))))
         return E_INVALIDARG;
      memcpy(data->pData, adapter->caps_formats,
             adapter->caps_format_count * sizeof(FORMATOP));
      D3D9Tracef("GetCaps FORMATDATA bytes=%u count=%u ms=0x%08x%s\n",
                 data->DataSize, adapter->caps_format_count,
                 adapter->ms_types,
                 (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_FORMAT)
                    ? " (round-1)" : "");
      return S_OK;
   case D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS:
      if (FAILED(D3D9ValidateData(data, sizeof(DDIMULTISAMPLEQUALITYLEVELSDATA))))
         return E_INVALIDARG;
      {
         DDIMULTISAMPLEQUALITYLEVELSDATA *ms =
            (DDIMULTISAMPLEQUALITYLEVELSDATA *)data->pData;
         ms->QualityLevels =
            D3D9FormatSupportsMultisample(adapter, ms->Format, ms->Flip,
                                          ms->MsType) ? 1 : 0;
         D3D9Tracef("GetCaps MSAA format=%u flip=%u type=%u quality=%u\n",
                    ms->Format, ms->Flip, ms->MsType, ms->QualityLevels);
      }
      return S_OK;
   case D3DDDICAPS_GETD3DQUERYCOUNT:
   case D3DDDICAPS_GETD3DQUERYDATA: {
      /* 出参每项是 4 字节的 D3DDDIQUERYTYPE（文件头 static_assert）。 */
      const bool r1 = (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_QUERY) != 0;
      const unsigned *types = r1 ? d3d10umd_d9caps::R1_QUERY_TYPES
                                 : d3d10umd_d9caps::QUERY_TYPES;
      const UINT count = r1 ? d3d10umd_d9caps::R1_QUERY_TYPE_COUNT
                            : d3d10umd_d9caps::QUERY_TYPE_COUNT;
      if (data->Type == D3DDDICAPS_GETD3DQUERYCOUNT) {
         if (FAILED(D3D9ValidateData(data, sizeof(UINT))))
            return E_INVALIDARG;
         *(UINT *)data->pData = count;
         D3D9Tracef("GetCaps QUERYCOUNT count=%u%s\n", count,
                    r1 ? " (round-1)" : "");
         return S_OK;
      }
      if (FAILED(D3D9ValidateData(data, count * sizeof(D3DDDIQUERYTYPE))))
         return E_INVALIDARG;
      memcpy(data->pData, types, count * sizeof(D3DDDIQUERYTYPE));
      D3D9Tracef("GetCaps QUERYDATA bytes=%u count=%u%s\n", data->DataSize,
                 count, r1 ? " (round-1)" : "");
      return S_OK;
   }
   case D3DDDICAPS_GETD3D3CAPS:
      if (FAILED(D3D9ValidateData(data,
                                 sizeof(D3D9LegacyGlobalDriverData))))
         return E_INVALIDARG;
      D3D9FillLegacyCaps((D3D9LegacyGlobalDriverData *)data->pData);
      D3D9Tracef("GetCaps D3D3 size=%lu dev=0x%08lx render=0x%08lx "
                 "z=0x%08lx\n",
                 ((D3D9LegacyGlobalDriverData *)data->pData)->dwSize,
                 ((D3D9LegacyGlobalDriverData *)data->pData)
                    ->hwCaps.dwDevCaps,
                 ((D3D9LegacyGlobalDriverData *)data->pData)
                    ->hwCaps.dwDeviceRenderBitDepth,
                 ((D3D9LegacyGlobalDriverData *)data->pData)
                    ->hwCaps.dwDeviceZBufferBitDepth);
      return S_OK;
   case D3DDDICAPS_GETD3D7CAPS: {
      /* D3D7 的扩展能力从同一份 D3DCAPS9 投影（D3D9Caps.h 的
       * MakeD3D7ExtendedCaps），与 GETD3D9CAPS 用同一个来源，退回开关打开
       * D3D9 组时也跟着退回。 */
      if (FAILED(D3D9ValidateData(data,
                                 sizeof(d3d10umd_d9caps::D3D7ExtendedCaps))))
         return E_INVALIDARG;
      D3DCAPS9 caps9;
      if (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_D3D9)
         memcpy(&caps9, d3d10umd_d9caps::R1_D3DCAPS9, sizeof(caps9));
      else
         D3D9FillCaps(&caps9);
      d3d10umd_d9caps::D3D9CapsForD3D7 src;
      src.max_texture_width = caps9.MaxTextureWidth;
      src.max_texture_height = caps9.MaxTextureHeight;
      src.max_texture_repeat = caps9.MaxTextureRepeat;
      src.max_texture_aspect_ratio = caps9.MaxTextureAspectRatio;
      src.max_anisotropy = caps9.MaxAnisotropy;
      src.guard_band_left = caps9.GuardBandLeft;
      src.guard_band_top = caps9.GuardBandTop;
      src.guard_band_right = caps9.GuardBandRight;
      src.guard_band_bottom = caps9.GuardBandBottom;
      src.extents_adjust = caps9.ExtentsAdjust;
      src.stencil_caps = caps9.StencilCaps;
      src.fvf_caps = caps9.FVFCaps;
      src.texture_op_caps = caps9.TextureOpCaps;
      src.max_texture_blend_stages = caps9.MaxTextureBlendStages;
      src.max_simultaneous_textures = caps9.MaxSimultaneousTextures;
      src.max_active_lights = caps9.MaxActiveLights;
      src.max_vertex_w = caps9.MaxVertexW;
      src.max_user_clip_planes = caps9.MaxUserClipPlanes;
      src.max_vertex_blend_matrices = caps9.MaxVertexBlendMatrices;
      src.vertex_processing_caps = caps9.VertexProcessingCaps;
      const d3d10umd_d9caps::D3D7ExtendedCaps caps7 =
         d3d10umd_d9caps::MakeD3D7ExtendedCaps(src);
      memset(data->pData, 0, data->DataSize);
      memcpy(data->pData, &caps7, sizeof(caps7));
      /* 关键行只写第一次：开发板据此确认 D3D7 的探测设备拿到了应答。 */
      static volatile LONG d3d7_logged;
      if (InterlockedCompareExchange(&d3d7_logged, 1, 0) == 0)
         DebugPrintf("d3d9ddi: GetCaps D3D7 extended caps answered size=%u "
                     "max_texture=%ux%u stencil=0x%08x fvf=0x%08x "
                     "texop=0x%08x vtxp=0x%08x lights=%u clip_planes=%u%s\n",
                     data->DataSize, caps7.dwMaxTextureWidth,
                     caps7.dwMaxTextureHeight, caps7.dwStencilCaps,
                     caps7.dwFVFCaps, caps7.dwTextureOpCaps,
                     caps7.dwVertexProcessingCaps, caps7.dwMaxActiveLights,
                     (unsigned)caps7.wMaxUserClipPlanes,
                     (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_D3D9)
                        ? " (round-1)" : "");
      return S_OK;
   }
   case D3DDDICAPS_GETD3D9CAPS:
      if (FAILED(D3D9ValidateData(data, sizeof(D3DCAPS9))))
         return E_INVALIDARG;
      if (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_D3D9)
         memcpy(data->pData, d3d10umd_d9caps::R1_D3DCAPS9, sizeof(D3DCAPS9));
      else
         D3D9FillCaps((D3DCAPS9 *)data->pData);
      D3D9Tracef("GetCaps D3D9 caps=0x%08lx caps2=0x%08lx "
                 "dev=0x%08lx dev2=0x%08lx vs=0x%08lx ps=0x%08lx%s\n",
                 ((D3DCAPS9 *)data->pData)->Caps,
                 ((D3DCAPS9 *)data->pData)->Caps2,
                 ((D3DCAPS9 *)data->pData)->DevCaps,
                 ((D3DCAPS9 *)data->pData)->DevCaps2,
                 ((D3DCAPS9 *)data->pData)->VertexShaderVersion,
                 ((D3DCAPS9 *)data->pData)->PixelShaderVersion,
                 (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_D3D9)
                    ? " (round-1)" : "");
      return S_OK;
   case D3DDDICAPS_GETGAMMARAMPCAPS:
      if (FAILED(D3D9ValidateData(data, sizeof(DDIGAMMACAPS))))
         return E_INVALIDARG;
      memset(data->pData, 0, data->DataSize);
      ((DDIGAMMACAPS *)data->pData)->GammaCaps =
         (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_GAMMA)
            ? d3d10umd_d9caps::R1_GAMMA_CAPS : d3d10umd_d9caps::GAMMA_CAPS;
      D3D9Tracef("GetCaps GAMMA caps=0x%08x%s\n",
                 ((DDIGAMMACAPS *)data->pData)->GammaCaps,
                 (adapter->caps_r1 & d3d10umd_d9caps::R1_GROUP_GAMMA)
                    ? " (round-1)" : "");
      return S_OK;
   case D3DDDICAPS_GETCONTENTPROTECTIONCAPS:
      /* 类型 42：能力查询。本驱动没有硬件内容保护，能力全 0；出参是
       * D3DCONTENTPROTECTIONCAPS，pData 与 DataSize 的核对在
       * D3D9Crypto.cpp。 */
      return D3D9ContentProtectionCapsQuery(data);
   case D3DDDICAPS_GETCERTIFICATESIZE:
      /* 类型 43：证书大小。没有证书，出参写 0 后返回 E_NOTIMPL。 */
      return D3D9CertificateSizeQuery(data);
   case D3DDDICAPS_GETCERTIFICATE:
      /* 类型 44：证书本身。没有证书，不写出参，返回 E_NOTIMPL。 */
      return D3D9CertificateQuery(data);
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
   case D3DDDICAPS_GET_MULTIPLANE_OVERLAY_CAPS:
      /* 每源叠加能力（类型 47）：开关、内核查询与折算在 D3D9Mpo.cpp 的
       * D3D9MpoCapsQuery，判定在。 */
      return D3D9MpoCapsQuery(data);
   case D3DDDICAPS_GET_MULTIPLANE_OVERLAY_FILTER_RANGE:
      /* 类型 48 是系统保留的类型（"Reserved for system use"），驱动不应实现
       * [参考: ext-src/ms-ddi-d3d9-mpo-opt/
       * ne-d3dumddi-_d3dddicaps_type.md]。写一行原因后按未知类型回
       * E_NOTIMPL，记号位与 default 分支共用。 */
      D3D9WarnOncef(
         &g_d3d9_unsupported_caps[d3d10umd_d9caps::TypeLogSlot(
            (unsigned)data->Type)],
         "GetCaps: type=%u (D3DDDICAPS_GET_MULTIPLANE_OVERLAY_FILTER_RANGE) "
         "is reserved for system use size=%u pData=%p -> E_NOTIMPL\n",
         data->Type, data->DataSize, (const void *)data->pData);
      return E_NOTIMPL;
#endif
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
   case D3DDDICAPS_GET_MULTIPLANE_OVERLAY_GROUP_CAPS:
      /* 组能力（类型 49）：与类型 47 同一组函数，判定在。 */
      return D3D9MpoGroupCapsQuery(data);
#endif
   default:
      /* 类型 45、46、50、51 按 D3D9Caps.h 的定长应答回答（应答值与依据见
       * WordCapsAnswerOf）。放在 default 里而不是各写一个 case：类型值与
       * 结构名只在 0x4002 档的 SDK 枚举里有，旧档编译时没有这些名字。 */
      {
         HRESULT word_hr;
         if (D3D9WordCapsQuery(data, &word_hr))
            return word_hr;
      }
      /* 视频类类型（解码、视频处理、扩展设备与 DXVA-HD 四组）先交给视频分流：
       * 第一次查询读视频状态与两个专利开关、写一行汇总，再按组的答案表回答，
       * 日志按（类型，原因）只写第一次（D3D9VideoCapsQuery）。其余类型按下面的
       * 未知类型处理。 */
      {
         const d3d10umd_d9vcaps::VideoTypeRow *video =
            d3d10umd_d9vcaps::VideoTypeRowOf((unsigned)data->Type);

         if (video)
            return D3D9VideoCapsQuery(adapter, video, data);
      }
      /* 未知 D3DDDICAPS_TYPE 按类型只记一次（记号位在
       * D3D9Adapter.cpp 文件底部；越界值共用 0 号位，之后只返回 E_NOTIMPL）。 */
      if (d3d10umd_d9caps::TypeInRange((unsigned)data->Type)) {
         D3D9WarnOncef(
            &g_d3d9_unsupported_caps[d3d10umd_d9caps::TypeLogSlot(
               (unsigned)data->Type)],
            "GetCaps: unsupported type=%u size=%u -> E_NOTIMPL\n",
            data->Type, data->DataSize);
      } else {
         D3D9WarnOncef(
            &g_d3d9_unsupported_caps[0],
            "GetCaps: unsupported type out of range type=%u size=%u -> "
            "E_NOTIMPL\n",
            data->Type, data->DataSize);
      }
      return E_NOTIMPL;
   }
}

/* 日志开关的现值，每个进程第一次放行时写一行关键行。日志文件头的
 * "log mode: key lines only" 只说缺省口径，不说开关开没开；进程环境变量
 * 拼错名字（例如带引号）时开关不生效，日志里也没有别的痕迹。有这一行，开发板
 * 一眼看出本进程里 D3D9 的逐入口行会不会写、按哪种行写（D3D9Tracef）。
 * rk3588gpu-win：进程堆校验的开关也在这里读一次（RK_UMD_HEAPCHECK，缺省关）并写
 * 进同一行。 */
static void
D3D9LogSwitchesOnce(void)
{
   static volatile LONG logged;
   if (InterlockedCompareExchange(&logged, 1, 0) != 0)
      return;
   d3d10umd_d9heap::InitFromEnv();
   const bool trace = debug_get_bool_option("D3D10UMD_D3D9_TRACE", false);
   const bool verbose = d3d10umd_log_verbose() != 0;
   const bool heapcheck = d3d10umd_d9heap::Enabled();
   DebugPrintf("OpenAdapter: d3d9 log switches: trace=%d (env "
               "D3D10UMD_D3D9_TRACE=1, D3D9 DDI entries as key lines) "
               "verbose=%d (env RK_UMD_VERBOSE=1 or file %s, the same entries "
               "as verbose lines); trace=0 verbose=0 -> no D3D9 entry lines; "
               "heapcheck=%d (env RK_UMD_HEAPCHECK=1, every D3D9 device DDI "
               "entry and exit validates the process heap)\n",
               trace ? 1 : 0, verbose ? 1 : 0, D3D10UMD_VERBOSE_SWITCH_PATH,
               heapcheck ? 1 : 0);
}

EXTERN_C HRESULT APIENTRY
OpenAdapter(D3DDDIARG_OPENADAPTER *open_data)
{
   const UINT driver_version = D3D9DriverVersion(open_data);

   D3D9Tracef("OpenAdapter data=%p hAdapter=%p funcs=%p callbacks=%p version=0x%08x runtimeInterface=0x%08x runtimeVersion=0x%08x\n",
              open_data, open_data ? open_data->hAdapter : NULL,
              open_data ? open_data->pAdapterFuncs : NULL,
              open_data ? open_data->pAdapterCallbacks : NULL,
              driver_version, open_data ? open_data->Interface : 0,
              open_data ? open_data->Version : 0);

   if (!open_data || !open_data->pAdapterFuncs) {
      DebugPrintf("OpenAdapter: REJECT reason=%s open_data=%p "
                  "pAdapterFuncs=%p -> E_INVALIDARG\n",
                  !open_data ? "null-args" : "null-adapter-funcs", open_data,
                  open_data ? (void *)open_data->pAdapterFuncs : NULL);
      return E_INVALIDARG;
   }

   /* 开关链从这里开始可以读适配器键（X3Smoke.h 的挂钩）：其它开关在环境变量
    * 之后、旧版本的固定路径文件之前读它。总开关不读：它的判定点在进程放行门，
    * 那里适配器键查询返回 0x88760873（D3DDDIERR_INVALIDHANDLE），不构成来源。 */
   d3d10umd_set_adapter_reg_query(d3d10umd_query_adapter_reg_dword,
                                  open_data->hAdapter,
                                  open_data->pAdapterCallbacks);

   /* 两道门都在适配器分配之前——任一拒绝都不建适配器，运行时
    * 换下一档或下一个驱动（判定矩阵进单测 D3D9Open_test.cpp）。
    *   第一道：进程放行门。D3D9 进程照 D3D10/11 的同一份拒绝名单判断
    *   （缺省放行，拒绝名单里的进程或 `*` 才拦）；名单读取、判定次序与
    *   ACCEPT/REFUSE 原因行（对象 = 进程名、取值 = 名单来源）都在
    *   d3d10umd_process_allowed，这里不重复写。
    *   第二道：接口版本档。d3d9.dll 从 0x11000（WDDM 3.2）往下试到 0x2003
    *   （Win7），失败换低一档；档外的值返回 E_FAIL 让运行时换下一档。 */
   const d3d10umd_d9open::OpenDecision open =
      d3d10umd_d9open::DecideOpen(d3d10umd_process_allowed(__func__),
                                  open_data->Version);
   if (!open.ok) {
      if (open.reject == d3d10umd_d9open::OPEN_REJECT_VERSION) {
         DebugPrintf("OpenAdapter: REJECT Version=0x%08x (%s; accept 0x%x-0x%x) "
                     "DriverVersion=0x%08x\n",
                     open_data->Version,
                     d3d10umd_d9open::OpenRejectName(open.reject),
                     d3d10umd_d9open::VERSION_MIN,
                     d3d10umd_d9open::VERSION_MAX,
                     driver_version);
      }
      return E_FAIL;
   }
   /* 接受的档与 DriverVersion 成对记日志（上板判据：UMD 日志有 Interface=9
    * 与接受的 Version）。 */
   DebugPrintf("OpenAdapter: ACCEPT Interface=%u Version=0x%08x DriverVersion=0x%08x\n",
               open_data->Interface, open_data->Version, driver_version);
   D3D9LogSwitchesOnce();

   D3D9Adapter *adapter = (D3D9Adapter *)calloc(1, sizeof(*adapter));
   if (!adapter) {
      /* 失败写对象与原因。 */
      DebugPrintf("OpenAdapter: adapter alloc failed bytes=%u\n",
                  (unsigned)sizeof(*adapter));
      return E_OUTOFMEMORY;
   }

   adapter->hRTAdapter = open_data->hAdapter;
   adapter->driver_version = driver_version;
   if (open_data->pAdapterCallbacks)
      adapter->callbacks = *open_data->pAdapterCallbacks;
   D3D9AdapterReadLuid(adapter);
   /* 多重采样与格式表按 panfrost v10 的屏能力
    * （panfrost 收 4x/8x/16x，2x 到 v12 才收；信封仍按 WARP 口径收窄）。
    * 格式表在打开时按 panfrost 的支持裁好；裁失败返回 E_OUTOFMEMORY，适配器
    * 还没交给运行时。 */
   adapter->ms_types = d3d10umd_d9caps::Pan10AdapterMsTypes() &
                       d3d10umd_d9caps::D3D9_MS_ENVELOPE;
   char r1_raw[64];
   const d3d10umd_d9caps::R1Groups r1 =
      D3D9CapsR1SwitchRead(r1_raw, sizeof(r1_raw));
   adapter->caps_r1 = r1.mask;
   unsigned r1_format_diff = 0, default_format_rows = 0;
   if (!D3D9BuildFormatTable(adapter,
                             (r1.mask & d3d10umd_d9caps::R1_GROUP_FORMAT) != 0,
                             &r1_format_diff, &default_format_rows)) {
      /* 失败写对象与原因——
       * D3D9BuildFormatTable 只在表分配处失败。 */
      DebugPrintf("OpenAdapter: format table alloc failed bytes=%u\n",
                  (unsigned)((d3d10umd_d9caps::FORMAT_COUNT +
                              d3d10umd_d9vcaps::VIDEO_FORMAT_COUNT) *
                             sizeof(FORMATOP)));
      free(adapter);
      return E_OUTOFMEMORY;
   }
   if (r1_raw[0] != '\0') {
      /* 开关行：四组都写出退回表与缺省应答差多少，没列的组也写，开发板一次
       * 看全哪一组真的换了值。 */
      D3DCAPS9 now_caps;
      D3D9FillCaps(&now_caps);
      char groups[40];
      d3d10umd_d9caps::R1GroupList(r1.mask, groups, sizeof(groups));
      DebugPrintf("OpenAdapter: d3d9 caps r1 switch: groups=%s unknown=%u "
                  "(env " D3D9_CAPS_R1_ENV "=%s) -> listed GetCaps groups "
                  "answer the round-1 tables; round-1 vs default: d3d9 %u/%u "
                  "dwords differ, format %u rows differ (round-1 %u, "
                  "default %u), query %u vs %u types, gamma 0x%x vs 0x%x\n",
                  groups, r1.unknown, r1_raw,
                  d3d10umd_d9caps::DwordsDiffer(
                     d3d10umd_d9caps::R1_D3DCAPS9,
                     (const uint32_t *)&now_caps,
                     d3d10umd_d9caps::R1_D3DCAPS9_DWORDS),
                  d3d10umd_d9caps::R1_D3DCAPS9_DWORDS, r1_format_diff,
                  d3d10umd_d9caps::R1_FORMAT_COUNT, default_format_rows,
                  d3d10umd_d9caps::R1_QUERY_TYPE_COUNT,
                  d3d10umd_d9caps::QUERY_TYPE_COUNT,
                  d3d10umd_d9caps::R1_GAMMA_CAPS, d3d10umd_d9caps::GAMMA_CAPS);
   }

   open_data->hAdapter = adapter;
   open_data->pAdapterFuncs->pfnGetCaps = D3D9GetCaps;
   open_data->pAdapterFuncs->pfnCreateDevice = D3D9CreateDevice;
   open_data->pAdapterFuncs->pfnCloseAdapter = D3D9CloseAdapter;
   open_data->DriverVersion = driver_version;
   return S_OK;
}
