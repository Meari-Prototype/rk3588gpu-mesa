/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Caps.h --
 *    D3D9 GetCaps 的纯判定（D3D9Adapter.cpp 调用，单测
 *    D3D9Caps_test.cpp）。三块：
 *      1. D3DDDICAPS_TYPE 路由：本项目回答的类型（15 个）与未知类型"按类型
 *         只记一次"的记号位。类型值 1～51 [SDK: um/d3dumddi.h]。
 *         查询类型表与 Gamma 能力的应答值、类型 45、46、50、51 的定长应答
 *         （WordCapsFill）也在这一节。
 *      2. 格式表：WARP 口径的满配 FORMATOP 行加每行的 pipe_format 映射，
 *         panfrost 的支持位进来后按绑定裁剪 Operations、按 tile buffer 算
 *         每格式的 MSAA 掩码；D3D9 运行时停用 HAL 的整表规则
 *         （RuntimeFormatRule）。
 *      3. 多重采样与各向异性：panfrost v10（Mali-G610）的屏能力参数——tib
 *         大小、最大采样数公式、最大各向异性档。
 *    GetCaps 在建设备之前（适配器级 DDI），本项目每设备才建一屏，这里没有
 *    屏对象可问；回答用的是编进 DLL 的 panfrost v10
 *    静态能力数据（pan_format.c 的 v10 表 + panfrost 屏会报的参数），开发板
 *    v10 屏的 is_format_supported / caps 就从同一批表与公式来。D3D9Adapter.cpp
 *    负责读表与建屏路径，本头只做不依赖 WDK 头与 panfrost 头的判定。
 *
 *    不引 WDK 头：D3DDDIFORMAT / D3DDDICAPS_TYPE 的值写死并注明出处，
 *    D3D9Adapter.cpp 用 static_assert 对齐（做法同 D3D9Open.h）。引
 *    util/format/u_formats.h 只为 enum pipe_format（表头，无符号依赖）。
 * 文档：D9-LOAD-CAPS
 */

#ifndef D3D10UMD_D3D9_CAPS_H
#define D3D10UMD_D3D9_CAPS_H

#include <stdint.h>
#include <string.h>

#include "util/format/u_formats.h"

/* 类型 45、46、51 的取值与 D3D11 一侧共用（同目录纯头）。 */
#include "ArchCaps.h"
/* panfrost 格式表绑定位的中性名字 D3D10UMD_PAN_BIND_*（同目录，只依赖 u_formats.h）。 */
#include "PanFormatBridge.h"

namespace d3d10umd_d9caps {

/* ------------------------------------------------------------------ */
/* 1. D3DDDICAPS_TYPE 路由与未知类型的记号位                            */
/* ------------------------------------------------------------------ */

/* 本项目回答的类型（D3D9Adapter.cpp 的 switch 与 default 分支里的
 * WordCapsFill；值与名字对照 [SDK: um/d3dumddi.h]）。其余 36 个类型不在下表：
 * 多平面叠加的类型 47、49 在 D3D9Mpo.cpp 里按 SDK 的枚举名回答，类型 48 保留
 * 给系统、返回 E_NOTIMPL；视频类交视频分流；保护内容与 D3D5/6/8 的旧式能力一类
 * 本驱动不报（见 rk3588gpu-win/docs/d3d9/loading/caps/README.md）。 */
static const unsigned CAPS_DDRAW = 1;                        /* D3DDDICAPS_DDRAW */
static const unsigned CAPS_DDRAW_MODE_SPECIFIC = 2;          /* D3DDDICAPS_DDRAW_MODE_SPECIFIC */
static const unsigned CAPS_GETFORMATCOUNT = 3;               /* D3DDDICAPS_GETFORMATCOUNT */
static const unsigned CAPS_GETFORMATDATA = 4;                /* D3DDDICAPS_GETFORMATDATA */
static const unsigned CAPS_GETMULTISAMPLEQUALITYLEVELS = 5;  /* D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS */
static const unsigned CAPS_GETD3DQUERYCOUNT = 6;             /* D3DDDICAPS_GETD3DQUERYCOUNT */
static const unsigned CAPS_GETD3DQUERYDATA = 7;              /* D3DDDICAPS_GETD3DQUERYDATA */
static const unsigned CAPS_GETD3D3CAPS = 8;                  /* D3DDDICAPS_GETD3D3CAPS */
static const unsigned CAPS_GETD3D7CAPS = 11;                 /* D3DDDICAPS_GETD3D7CAPS */
static const unsigned CAPS_GETD3D9CAPS = 13;                 /* D3DDDICAPS_GETD3D9CAPS */
static const unsigned CAPS_GETGAMMARAMPCAPS = 34;            /* D3DDDICAPS_GETGAMMARAMPCAPS */
static const unsigned CAPS_GET_ARCHITECTURE_INFO = 45;       /* D3DDDICAPS_GET_ARCHITECTURE_INFO */
static const unsigned CAPS_GET_SHADER_MIN_PRECISION_SUPPORT = 46; /* D3DDDICAPS_GET_SHADER_MIN_PRECISION_SUPPORT */
static const unsigned CAPS_GET_SIMPLE_INSTANCING_SUPPORT = 50; /* D3DDDICAPS_GET_SIMPLE_INSTANCING_SUPPORT */
static const unsigned CAPS_GET_MARKER_CAPS = 51;             /* D3DDDICAPS_GET_MARKER_CAPS */

/* SDK 头里 D3DDDICAPS_TYPE 的最大值（D3DDDICAPS_GET_MARKER_CAPS，
 * [SDK: um/d3dumddi.h]）。 */
static const unsigned TYPE_MAX = 51;

inline bool
TypeInRange(unsigned type)
{
   return type >= CAPS_DDRAW && type <= TYPE_MAX;
}

/* 下表这 15 个类型有本文件里的常量。多平面叠加的两类（47、49）与保留的类型
 * 48 不在下表：它们的 switch 分支直接用 SDK 的枚举名，回答在 D3D9Mpo.cpp
 * （D3D9Adapter.cpp 的 D3D9GetCaps）。 */
inline bool
TypeKnown(unsigned type)
{
   switch (type) {
   case CAPS_DDRAW:
   case CAPS_DDRAW_MODE_SPECIFIC:
   case CAPS_GETFORMATCOUNT:
   case CAPS_GETFORMATDATA:
   case CAPS_GETMULTISAMPLEQUALITYLEVELS:
   case CAPS_GETD3DQUERYCOUNT:
   case CAPS_GETD3DQUERYDATA:
   case CAPS_GETD3D3CAPS:
   case CAPS_GETD3D7CAPS:
   case CAPS_GETD3D9CAPS:
   case CAPS_GETGAMMARAMPCAPS:
   case CAPS_GET_ARCHITECTURE_INFO:
   case CAPS_GET_SHADER_MIN_PRECISION_SUPPORT:
   case CAPS_GET_SIMPLE_INSTANCING_SUPPORT:
   case CAPS_GET_MARKER_CAPS:
      return true;
   default:
      return false;
   }
}

/* 类型 45、46、50、51 的应答：出参都是 32 位字组成的定长结构
 * [SDK: um/d3dumddi.h]：
 *   45 D3DDDICAPS_ARCHITECTURE_INFO：BOOL TileBasedDeferredRenderer；
 *   46 D3DDDICAPS_SHADER_MIN_PRECISION_SUPPORT：UINT VertexShaderMinPrecision、
 *      UINT PixelShaderMinPrecision（先顶点后像素，与 D3D11 的
 *      D3D11_DDI_SHADER_MIN_PRECISION_SUPPORT_DATA 先像素后其余阶段不同）；
 *   50 D3DDDICAPS_SIMPLE_INSTANCING_SUPPORT：BOOL SimpleInstancingSupported；
 *   51 D3DDDI_MARKERTYPE（枚举，4 字节）。
 * D3D9Adapter.cpp 用 static_assert 核对 sizeof(结构) == 字数 × 4。 */
static const unsigned ARCHITECTURE_INFO_WORDS = 1;
static const unsigned SHADER_MIN_PRECISION_WORDS = 2;
static const unsigned SIMPLE_INSTANCING_WORDS = 1;
static const unsigned MARKER_CAPS_WORDS = 1;
static const unsigned WORD_CAPS_MAX_WORDS = 2;

/* 简单实例化：TRUE。应用一侧的文档把它定为"InstanceDataStepRate 只能是 1 的
 * 实例化"，供 9.1、9.2 功能等级的硬件报出
 * [网页: https://learn.microsoft.com/windows/win32/api/d3d11/ns-d3d11-d3d11_feature_data_d3d9_simple_instancing_support]。本驱动的流频率实例化
 * 对全部着色器模型与功能等级可用：SetStreamSourceFreq 照存 Divider，绘制时
 * 所有路径（翻译的顶点着色器与固定功能生成的顶点着色器）都经
 * D3D9Draw.cpp 的 D3D9FillTranslatedVsVertexElements 把实例流的分频写进
 * instance_divisor，实例数由 stream 0 的 INDEXEDDATA 值给出，没有按着色器
 * 模型或功能等级拒绝的分支。分频不限于 1，比"简单实例化"要求的更宽。 */
static const unsigned SIMPLE_INSTANCING_SUPPORTED = 1u;

struct WordCapsAnswer {
   const char *type_name;                         /* 日志用的类型名 */
   unsigned count;                                /* 32 位字数 */
   const char *word_names[WORD_CAPS_MAX_WORDS];   /* 日志用的字段名 */
   uint32_t words[WORD_CAPS_MAX_WORDS];
};

/* 类型是 45、46、50、51 之一时填 *out 并返回 true；其余类型返回 false，调用方
 * 按原来的路由处理（视频分流或未知类型）。 */
inline bool
WordCapsAnswerOf(unsigned type, WordCapsAnswer *out)
{
   memset(out, 0, sizeof(*out));
   switch (type) {
   case CAPS_GET_ARCHITECTURE_INFO:
      out->type_name = "ARCHITECTURE_INFO";
      out->count = ARCHITECTURE_INFO_WORDS;
      out->word_names[0] = "TileBasedDeferredRenderer";
      out->words[0] = d3d10umd_arch::TILE_BASED_DEFERRED_RENDERER;
      return true;
   case CAPS_GET_SHADER_MIN_PRECISION_SUPPORT:
      out->type_name = "SHADER_MIN_PRECISION_SUPPORT";
      out->count = SHADER_MIN_PRECISION_WORDS;
      out->word_names[0] = "VertexShaderMinPrecision";
      out->words[0] = d3d10umd_arch::SHADER_MIN_PRECISION;
      out->word_names[1] = "PixelShaderMinPrecision";
      out->words[1] = d3d10umd_arch::SHADER_MIN_PRECISION;
      return true;
   case CAPS_GET_SIMPLE_INSTANCING_SUPPORT:
      out->type_name = "SIMPLE_INSTANCING_SUPPORT";
      out->count = SIMPLE_INSTANCING_WORDS;
      out->word_names[0] = "SimpleInstancingSupported";
      out->words[0] = SIMPLE_INSTANCING_SUPPORTED;
      return true;
   case CAPS_GET_MARKER_CAPS:
      out->type_name = "MARKER_CAPS";
      out->count = MARKER_CAPS_WORDS;
      out->word_names[0] = "MarkerType";
      out->words[0] = d3d10umd_arch::MARKER_TYPE;
      return true;
   default:
      return false;
   }
}

enum WordCapsResult {
   WORD_CAPS_NOT_THIS_TYPE,   /* 不是 45、46、50、51，出参未动 */
   WORD_CAPS_BAD_DATA,        /* 出参指针为空或 DataSize 放不下，出参未动 */
   WORD_CAPS_ANSWERED,        /* 整块 DataSize 清零后写入应答 */
};

/* 写出参。DataSize 大于结构时多出的字节清零：运行时按它自己的结构大小分配，
 * 不留未初始化的内容。 */
inline WordCapsResult
WordCapsFill(unsigned type, void *data, unsigned data_size,
             WordCapsAnswer *answer)
{
   if (!WordCapsAnswerOf(type, answer))
      return WORD_CAPS_NOT_THIS_TYPE;
   if (!data || data_size < answer->count * 4u)
      return WORD_CAPS_BAD_DATA;
   memset(data, 0, data_size);
   memcpy(data, answer->words, answer->count * 4u);
   return WORD_CAPS_ANSWERED;
}

/* GETD3D7CAPS 的应答：D3DHAL_D3DEXTENDEDCAPS 的 DX7 版。SDK 的 d3dumddi.h 只
 * 列类型名、不写出参结构 [SDK: um/d3dumddi.h]，结构在 d3dhal.h
 * [SDK: um/d3dhal.h]；d3dhal.h 与 D3D9 的头一起包含时会冲突（见
 * D3D9Adapter.cpp 对 D3D3 能力的同类处理），这里按字段写死布局。大小 116
 * 字节，与开发板实测运行时传入的 DataSize（TrackMania 按 Interface=7 建的
 * 探测设备，`GetCaps: unsupported type=11 size=116`）相同。
 * 运行时（d3d9.dll 的 DirectDraw/Direct3D 7 接口）用它判 D3D7 HAL 的能力；
 * 返回 E_NOTIMPL 时那台探测设备随即被销毁（开发板实测）。 */
struct D3D7ExtendedCaps {
   uint32_t dwSize;
   uint32_t dwMinTextureWidth, dwMaxTextureWidth;
   uint32_t dwMinTextureHeight, dwMaxTextureHeight;
   uint32_t dwMinStippleWidth, dwMaxStippleWidth;
   uint32_t dwMinStippleHeight, dwMaxStippleHeight;
   uint32_t dwMaxTextureRepeat;
   uint32_t dwMaxTextureAspectRatio;
   uint32_t dwMaxAnisotropy;
   float dvGuardBandLeft;
   float dvGuardBandTop;
   float dvGuardBandRight;
   float dvGuardBandBottom;
   float dvExtentsAdjust;
   uint32_t dwStencilCaps;
   uint32_t dwFVFCaps;
   uint32_t dwTextureOpCaps;
   uint16_t wMaxTextureBlendStages;
   uint16_t wMaxSimultaneousTextures;
   uint32_t dwMaxActiveLights;
   float dvMaxVertexW;
   uint16_t wMaxUserClipPlanes;
   uint16_t wMaxVertexBlendMatrices;
   uint32_t dwVertexProcessingCaps;
   uint32_t dwReserved1;
   uint32_t dwReserved2;
   uint32_t dwReserved3;
   uint32_t dwReserved4;
};

static_assert(sizeof(D3D7ExtendedCaps) == 116,
              "D3DHAL_D3DEXTENDEDCAPS (DX7) is 116 bytes");

/* 投影的来源：D3DCAPS9 里同名的字段（D3D9Adapter.cpp 从 D3D9FillCaps 的结果
 * 取值填进来）。 */
struct D3D9CapsForD3D7 {
   uint32_t max_texture_width;
   uint32_t max_texture_height;
   uint32_t max_texture_repeat;
   uint32_t max_texture_aspect_ratio;
   uint32_t max_anisotropy;
   float guard_band_left;
   float guard_band_top;
   float guard_band_right;
   float guard_band_bottom;
   float extents_adjust;
   uint32_t stencil_caps;
   uint32_t fvf_caps;
   uint32_t texture_op_caps;
   uint32_t max_texture_blend_stages;
   uint32_t max_simultaneous_textures;
   uint32_t max_active_lights;
   float max_vertex_w;
   uint32_t max_user_clip_planes;
   uint32_t max_vertex_blend_matrices;
   uint32_t vertex_processing_caps;
};

/* DX7 定义过的位 [SDK: um/d3dcaps.h]：模板操作 KEEP～DECR（0x01～0x80；
 * D3D9 加的 TWOSIDED 0x100 不在 DX7 里）；纹理操作到 DOTPRODUCT3 为止
 * （MULTIPLYADD 与 LERP 是 DX8 加的）；FVF 能力是纹理坐标个数与
 * DONOTSTRIPELEMENTS（D3D9 的 PSIZE 0x100000 不在 DX7 里）；顶点处理
 * TEXGEN～LOCALVIEWER（0x01～0x20；TWEENING 与 TEXGEN_SPHEREMAP 是 DX8 起的位）。 */
static const uint32_t D3D7_STENCILCAPS_MASK = 0x000000ffu;
static const uint32_t D3D7_TEXOPCAPS_MASK = 0x00ffffffu;
static const uint32_t D3D7_FVFCAPS_MASK = 0x0008ffffu;
static const uint32_t D3D7_VTXPCAPS_MASK = 0x0000003fu;
/* D3DVTXPCAPS_VERTEXFOG：DX7 的位，D3D9 去掉了它（顶点雾恒可用）；本驱动
 * 经运行时的固定功能转换支持顶点雾，DX7 的应答报它。 */
static const uint32_t D3D7_VTXPCAPS_VERTEXFOG = 0x00000004u;

/* D3DCAPS9 投影到 D3D7 的扩展能力。纹理最小边长 1、点画（stipple）不支持
 * 记 0；DX7 的 WORD 字段按 0xffff 截断。 */
inline D3D7ExtendedCaps
MakeD3D7ExtendedCaps(const D3D9CapsForD3D7 &c)
{
   D3D7ExtendedCaps out;
   memset(&out, 0, sizeof(out));
   out.dwSize = (uint32_t)sizeof(out);
   out.dwMinTextureWidth = 1;
   out.dwMaxTextureWidth = c.max_texture_width;
   out.dwMinTextureHeight = 1;
   out.dwMaxTextureHeight = c.max_texture_height;
   out.dwMaxTextureRepeat = c.max_texture_repeat;
   out.dwMaxTextureAspectRatio = c.max_texture_aspect_ratio;
   out.dwMaxAnisotropy = c.max_anisotropy;
   out.dvGuardBandLeft = c.guard_band_left;
   out.dvGuardBandTop = c.guard_band_top;
   out.dvGuardBandRight = c.guard_band_right;
   out.dvGuardBandBottom = c.guard_band_bottom;
   out.dvExtentsAdjust = c.extents_adjust;
   out.dwStencilCaps = c.stencil_caps & D3D7_STENCILCAPS_MASK;
   out.dwFVFCaps = c.fvf_caps & D3D7_FVFCAPS_MASK;
   out.dwTextureOpCaps = c.texture_op_caps & D3D7_TEXOPCAPS_MASK;
   out.wMaxTextureBlendStages = (uint16_t)(c.max_texture_blend_stages > 0xffffu ?
      0xffffu : c.max_texture_blend_stages);
   out.wMaxSimultaneousTextures =
      (uint16_t)(c.max_simultaneous_textures > 0xffffu ?
                 0xffffu : c.max_simultaneous_textures);
   out.dwMaxActiveLights = c.max_active_lights;
   out.dvMaxVertexW = c.max_vertex_w;
   out.wMaxUserClipPlanes = (uint16_t)(c.max_user_clip_planes > 0xffffu ?
      0xffffu : c.max_user_clip_planes);
   out.wMaxVertexBlendMatrices =
      (uint16_t)(c.max_vertex_blend_matrices > 0xffffu ?
                 0xffffu : c.max_vertex_blend_matrices);
   out.dwVertexProcessingCaps =
      (c.vertex_processing_caps & D3D7_VTXPCAPS_MASK) | D3D7_VTXPCAPS_VERTEXFOG;
   return out;
}

/* "按类型只记一次"的记号位数组：0 号位留给越界值共用，类型值 1..51 各占
 * 一位（调用方 D3D9Adapter.cpp 给 1 + TYPE_MAX 个 volatile LONG，传入
 * D3D9WarnOncef）。越界值不能按下标取，共用 0 号位记一次。 */
static const unsigned TYPE_LOG_SLOTS = 1 + TYPE_MAX;

inline unsigned
TypeLogSlot(unsigned type)
{
   return TypeInRange(type) ? type : 0;
}

/* GETD3DQUERYCOUNT / GETD3DQUERYDATA 的应答：D3DDDIQUERYTYPE 的值，出参每项
 * 4 字节（枚举）。EVENT 8、OCCLUSION 9、TIMESTAMP 10、TIMESTAMPDISJOINT 11、
 * TIMESTAMPFREQ 12 [SDK: um/d3dumddi.h]，与 API 的 D3DQUERYTYPE 同值
 * [SDK: shared/d3d9types.h]。WARP 在 0x4002 档报的正是这五种
 * （电脑上 d3d10warp.dll 实测）。能力表决定运行时放行程序建哪些查询，五种的
 * 实现在 D3D9Query.cpp。D3D9Adapter.cpp 用 static_assert 对齐 SDK 值。 */
static constexpr unsigned QUERY_TYPES[] = { 8u, 9u, 10u, 11u, 12u };
static constexpr unsigned QUERY_TYPE_COUNT =
   sizeof(QUERY_TYPES) / sizeof(QUERY_TYPES[0]);

/* GETGAMMARAMPCAPS 的应答：GAMMA_CAP_RGB256x3x16 [SDK: um/d3dumddi.h]。 */
static const unsigned GAMMA_CAPS = 0x00000001u;

/* ------------------------------------------------------------------ */
/* 2. 格式表与 panfrost 裁剪                                            */
/* ------------------------------------------------------------------ */

/* FORMATOP Operations 的位 [SDK: um/d3dumddi.h]。 */
static const unsigned OP_TEXTURE = 0x00000001u;
static const unsigned OP_VOLUMETEXTURE = 0x00000002u;
static const unsigned OP_CUBETEXTURE = 0x00000004u;
static const unsigned OP_OFFSCREEN_RENDERTARGET = 0x00000008u;
static const unsigned OP_SAME_FORMAT_RENDERTARGET = 0x00000010u;
static const unsigned OP_ZSTENCIL = 0x00000040u;
static const unsigned OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH = 0x00000080u;
static const unsigned OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET = 0x00000100u;
static const unsigned OP_DISPLAYMODE = 0x00000400u;
static const unsigned OP_3DACCELERATION = 0x00000800u;
static const unsigned OP_PIXELSIZE = 0x00001000u;
static const unsigned OP_OFFSCREENPLAIN = 0x00004000u;
static const unsigned OP_SRGBREAD = 0x00008000u;
static const unsigned OP_BUMPMAP = 0x00010000u;
static const unsigned OP_DMAP = 0x00020000u;
static const unsigned OP_NOFILTER = 0x00040000u;
static const unsigned OP_MEMBEROFGROUP_ARGB = 0x00080000u;
static const unsigned OP_SRGBWRITE = 0x00100000u;
static const unsigned OP_NOALPHABLEND = 0x00200000u;
static const unsigned OP_AUTOGENMIPMAP = 0x00400000u;
static const unsigned OP_VERTEXTEXTURE = 0x00800000u;
static const unsigned OP_NOTEXCOORDWRAPNORMIP = 0x01000000u;

/* D3DDDIFORMAT 值（[SDK: shared/d3dukmdt.h]；FOURCC 用
 * D3D9Private.h 的 D3D9FourCC，字节序一致）。 */
static const unsigned FMT_A8R8G8B8 = 21;
static const unsigned FMT_X8R8G8B8 = 22;
static const unsigned FMT_R5G6B5 = 23;
static const unsigned FMT_X1R5G5B5 = 24;
static const unsigned FMT_A1R5G5B5 = 25;
static const unsigned FMT_A4R4G4B4 = 26;
static const unsigned FMT_A8 = 28;
static const unsigned FMT_X4R4G4B4 = 30;
static const unsigned FMT_A2B10G10R10 = 31;
static const unsigned FMT_A8B8G8R8 = 32;
static const unsigned FMT_G16R16 = 34;
static const unsigned FMT_A2R10G10B10 = 35;
static const unsigned FMT_A16B16G16R16 = 36;
static const unsigned FMT_A8P8 = 40;
static const unsigned FMT_P8 = 41;
static const unsigned FMT_L8 = 50;
static const unsigned FMT_A8L8 = 51;
static const unsigned FMT_V8U8 = 60;
static const unsigned FMT_Q8W8V8U8 = 63;
static const unsigned FMT_V16U16 = 64;
static const unsigned FMT_D16_LOCKABLE = 70;
static const unsigned FMT_D24S8 = 75;
static const unsigned FMT_D24X8 = 77;
static const unsigned FMT_D16 = 80;
static const unsigned FMT_L16 = 81;
static const unsigned FMT_D32F_LOCKABLE = 82;
static const unsigned FMT_G8R8 = 91;
static const unsigned FMT_R8 = 92;
static const unsigned FMT_Q16W16V16U16 = 110;
static const unsigned FMT_R16F = 111;
static const unsigned FMT_G16R16F = 112;
static const unsigned FMT_A16B16G16R16F = 113;
static const unsigned FMT_R32F = 114;
static const unsigned FMT_G32R32F = 115;
static const unsigned FMT_A32B32G32R32F = 116;

inline constexpr unsigned
FourCC(char a, char b, char c, char d)
{
   return (unsigned)(uint8_t)a | ((unsigned)(uint8_t)b << 8) |
          ((unsigned)(uint8_t)c << 16) | ((unsigned)(uint8_t)d << 24);
}

static constexpr unsigned FMT_DXT1 = FourCC('D', 'X', 'T', '1');
static constexpr unsigned FMT_DXT2 = FourCC('D', 'X', 'T', '2');
static constexpr unsigned FMT_DXT3 = FourCC('D', 'X', 'T', '3');
static constexpr unsigned FMT_DXT4 = FourCC('D', 'X', 'T', '4');
static constexpr unsigned FMT_DXT5 = FourCC('D', 'X', 'T', '5');
static constexpr unsigned FMT_ATI1 = FourCC('A', 'T', 'I', '1');
static constexpr unsigned FMT_DF16 = FourCC('D', 'F', '1', '6');
static constexpr unsigned FMT_DF24 = FourCC('D', 'F', '2', '4');
static constexpr unsigned FMT_INTZ = FourCC('I', 'N', 'T', 'Z');
static constexpr unsigned FMT_AYUV = FourCC('A', 'Y', 'U', 'V');
static constexpr unsigned FMT_YUY2 = FourCC('Y', 'U', 'Y', '2');

/* WARP 口径的多重采样信封：NONMASKABLE + 2/4/8（D3DDDIMULTISAMPLE_TYPE 的
 * 值即采样数，位 = 值 - 1 [SDK: shared/d3dukmdt.h]：4x 是位 3、
 * 8x 是位 7；原 D3D9Adapter.cpp 的 d3d9_ms_types 随表搬到这里）。 */
static const unsigned D3D9_MS_ENVELOPE =
   (1u << 0) | (1u << 1) | (1u << 3) | (1u << 7);

/* 满配格式表（D3D9Adapter.cpp 的 g_format_ops，一行一列照搬，另加
 * pipe_format 映射）。Operations/MsTypes 是 WARP 的回答口径；panfrost 的
 * 支持位进来后由 TrimOperations / TrimMsTypes 收窄。pipe 为
 * PIPE_FORMAT_NONE 的行（AYUV、YUY2：gallium 没有这两种打包 YUV 格式，
 * 本驱动也不报视频能力）整行裁掉。 */
struct D3D9CapsFormat {
   unsigned d3d9;              /* D3DDDIFORMAT 值 */
   enum pipe_format pipe;      /* panfrost 表与资源路径用的格式 */
   unsigned operations;        /* FORMATOP Operations（满配） */
   unsigned flip_ms_types;     /* 满配 FlipMsTypes */
   unsigned blt_ms_types;      /* 满配 BltMsTypes */
   unsigned private_bit_count; /* FORMATOP.PrivateFormatBitCount */
};

static const D3D9CapsFormat Formats[] = {
   { FMT_X8R8G8B8,        PIPE_FORMAT_B8G8R8X8_UNORM,
     0x009aec1fu & ~OP_SRGBWRITE, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_R5G6B5,          PIPE_FORMAT_B5G6R5_UNORM,
     0x008a6c1fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A8R8G8B8,        PIPE_FORMAT_B8G8R8A8_UNORM,
     0x00dae01fu, D3D9_MS_ENVELOPE, D3D9_MS_ENVELOPE, 0 },
   { FMT_A8B8G8R8,        PIPE_FORMAT_R8G8B8A8_UNORM,
     0x00dae01fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A1R5G5B5,        PIPE_FORMAT_B5G5R5A1_UNORM,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_X1R5G5B5,        PIPE_FORMAT_B5G5R5X1_UNORM,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A4R4G4B4,        PIPE_FORMAT_B4G4R4A4_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_X4R4G4B4,        PIPE_FORMAT_B4G4R4X4_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A16B16G16R16,    PIPE_FORMAT_R16G16B16A16_UNORM,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_G16R16,          PIPE_FORMAT_R16G16_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A2B10G10R10,     PIPE_FORMAT_R10G10B10A2_UNORM,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A16B16G16R16F,   PIPE_FORMAT_R16G16B16A16_FLOAT,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_R16F,            PIPE_FORMAT_R16_FLOAT,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_G16R16F,         PIPE_FORMAT_R16G16_FLOAT,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_R32F,            PIPE_FORMAT_R32_FLOAT,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_G32R32F,         PIPE_FORMAT_R32G32_FLOAT,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A32B32G32R32F,   PIPE_FORMAT_R32G32B32A32_FLOAT,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_V8U8,            PIPE_FORMAT_R8G8_SNORM,
     0x0083401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_Q8W8V8U8,        PIPE_FORMAT_R8G8B8A8_SNORM,
     0x0083401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_V16U16,          PIPE_FORMAT_R16G16_SNORM,
     0x0083401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_Q16W16V16U16,    PIPE_FORMAT_R16G16B16A16_SNORM,
     0x0083401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_L8,              PIPE_FORMAT_R8_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_L16,             PIPE_FORMAT_R16_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A8,              PIPE_FORMAT_A8_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A8L8,            PIPE_FORMAT_R8G8_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_A2R10G10B10,     PIPE_FORMAT_B10G10R10A2_UNORM,
     0x00ca601fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_DXT1,            PIPE_FORMAT_DXT1_RGBA,
     0x00828007u, 0, 0, 0 },
   { FMT_DXT2,            PIPE_FORMAT_DXT3_RGBA,
     0x00828007u, 0, 0, 0 },
   { FMT_DXT3,            PIPE_FORMAT_DXT3_RGBA,
     0x00828007u, 0, 0, 0 },
   { FMT_DXT4,            PIPE_FORMAT_DXT5_RGBA,
     0x00828007u, 0, 0, 0 },
   { FMT_DXT5,            PIPE_FORMAT_DXT5_RGBA,
     0x00828007u, 0, 0, 0 },
   { FMT_ATI1,            PIPE_FORMAT_RGTC1_UNORM,
     0x0082d007u, 0, 0, 8 },
   { FMT_P8,              PIPE_FORMAT_R8_UNORM,
     0x00824007u, 0, 0, 0 },
   { FMT_A8P8,            PIPE_FORMAT_R8G8_UNORM,
     0x00820007u, 0, 0, 0 },
   /* 自动创建深度模板时，全屏交换链也会校验 blt 的 MSAA 掩码。两个掩码都
    * 只描述可渲染的采样数，都不报告支持深度模板 StretchRect。
    */
   { FMT_D24S8,           PIPE_FORMAT_Z24_UNORM_S8_UINT,
     0x000000c0u, D3D9_MS_ENVELOPE, D3D9_MS_ENVELOPE, 0 },
   { FMT_D24X8,           PIPE_FORMAT_Z24X8_UNORM,
     0x000000c0u, 0, 0, 0 },
   { FMT_D16,             PIPE_FORMAT_Z16_UNORM,
     0x000000c0u, 0, 0, 0 },
   { FMT_D16_LOCKABLE,    PIPE_FORMAT_Z16_UNORM,
     0x000000c0u, 0, 0, 0 },
   { FMT_D32F_LOCKABLE,   PIPE_FORMAT_Z32_FLOAT,
     0x000000c0u, 0, 0, 0 },
   { FMT_DF16,            PIPE_FORMAT_Z16_UNORM,
     0x000410c1u, 0, 0, 0 },
   { FMT_DF24,            PIPE_FORMAT_Z24X8_UNORM,
     0x000410c1u, 0, 0, 0 },
   { FMT_INTZ,            PIPE_FORMAT_Z24X8_UNORM,
     0x000410c1u, 0, 0, 0 },
   { FMT_AYUV,            PIPE_FORMAT_NONE,
     0x00005000u, 0, 0, 32 },
   { FMT_YUY2,            PIPE_FORMAT_NONE,
     0x00005000u, 0, 0, 16 },
   { FMT_R8,              PIPE_FORMAT_R8_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
   { FMT_G8R8,            PIPE_FORMAT_R8G8_UNORM,
     0x00c2401fu, D3D9_MS_ENVELOPE, 0, 0 },
};

static const unsigned FORMAT_COUNT = sizeof(Formats) / sizeof(Formats[0]);

/* panfrost 的格式支持位（调用方经 PanFormatBridge.h 的 d3d10umd_pan10_format_row
 * 从 pan_pipe_format_v10 / pan_blendable_formats_v10 取值；字段含义见
 * MakePanSupport）。max_msaa 按格式的 tile buffer 占用算。
 *
 * "能当渲染目标"与"能固定功能混色"是两件事，分开记：Mali 的渲染目标能力看
 * pan_pipe_format_v10 的 PAN_BIND_RENDER_TARGET 位，混合单元的固定功能混色看
 * pan_blendable_formats_v10 的 internal（`R32_FLOAT` 一类的浮点格式只有前者）。
 * 合并成一个判据时，`R32F`、`R16G16_UNORM` 这类能画不能混色的格式会被报成
 * 不能当渲染目标，程序在枚举适配器时就找不到可用设备（D3D9 的
 * CheckDeviceFormat 归为失败），建不了设备。两张表逐格式对不上的只有
 * `B5G5R5X1_UNORM`：bind 没有渲染目标位、blendable 表给得出固定功能混色的
 * 内部格式（[参考: src/panfrost/lib/pan_format.c:307、111]），能混色的目标
 * 一定是渲染目标，所以渲染目标能力取两者的并集。 */
struct PanFormatSupport {
   bool hw;             /* pan_pipe_format_v10[f].hw 的索引位非 0（硬件能表示） */
   bool sampler;        /* bind 含 PAN_BIND_SAMPLER_VIEW（pan_format.h） */
   bool render_target;  /* bind 含 PAN_BIND_RENDER_TARGET，或者能固定功能混色 */
   bool blendable;      /* pan_blendable_formats_v10[f].internal 非 0（固定功能混色） */
   bool depth_stencil;  /* bind 含 PAN_BIND_DEPTH_STENCIL（pan_format.h） */
   unsigned max_msaa;   /* 该格式 tile buffer 放得下的最大采样数 */
};

/* PAN_BIND_* 的三位，取 PanFormatBridge.h 的 D3D10UMD_PAN_BIND_*（数值由桥文件
 * PanFormatBridge.c 的 static_assert 锁住）；名字加 10 后缀，pan_format.h 的
 * 同名宏别展开到这里。 */
static const unsigned PAN10_BIND_DEPTH_STENCIL = D3D10UMD_PAN_BIND_DEPTH_STENCIL;
static const unsigned PAN10_BIND_RENDER_TARGET = D3D10UMD_PAN_BIND_RENDER_TARGET;
static const unsigned PAN10_BIND_SAMPLER_VIEW = D3D10UMD_PAN_BIND_SAMPLER_VIEW;

inline unsigned
NextPow2(unsigned v)
{
   unsigned p = 1;
   while (p < v)
      p <<= 1;
   return p;
}

/* pan_format_tib_size（[参考: src/panfrost/lib/pan_format.h]）：
 * 可混色的非浮点格式在 tile buffer 里恒占 4 字节（UNORM/sRGB 补位到 32），
 * 其余按块大小向上取 2 的幂。block_size 是 util_format_get_blocksize 的值，
 * 由调用方给（本头不依赖 mesautil）。 */
inline unsigned
PanTibSize(unsigned block_size, bool blendable_internal, bool is_float)
{
   if (blendable_internal && !is_float)
      return 4;
   return NextPow2(block_size ? block_size : 1);
}

/* pan_get_max_msaa 套 Mali-G610（v10）的参数：tile buffer 32 KiB
 * （[参考: src/panfrost/model/pan_model.c] G610 行 MODEL_TB_SIZES(32768,
 * 16384)），色缓冲个数 pan_get_max_cbufs(10, 32768) = 8（[参考:
 * src/panfrost/lib/pan_props.h]，min_msaa 4、R32G32B32A32 4 字节、
 * tile 4x4），min_tile_size 16（pan_props.h），上限 16（pan_props.h）。
 * 公式 [参考: src/panfrost/lib/pan_props.h]。 */
inline unsigned
Pan10MaxMsaa(unsigned tib_size)
{
   const unsigned tib_size_max = 32768u;
   const unsigned max_cbufs = 8u;
   const unsigned min_tile = 16u;
   unsigned msaa = tib_size_max / (max_cbufs * (tib_size ? tib_size : 1) * min_tile);
   return msaa > 16u ? 16u : msaa;
}

inline PanFormatSupport
MakePanSupport(unsigned hw_index, unsigned pan_bind, bool blendable_internal,
               unsigned tib_size)
{
   PanFormatSupport s;
   s.hw = hw_index != 0;
   s.sampler = (pan_bind & PAN10_BIND_SAMPLER_VIEW) != 0;
   s.render_target = (pan_bind & PAN10_BIND_RENDER_TARGET) != 0 ||
                     blendable_internal;
   s.blendable = blendable_internal;
   s.depth_stencil = (pan_bind & PAN10_BIND_DEPTH_STENCIL) != 0;
   s.max_msaa = Pan10MaxMsaa(tib_size);
   return s;
}

/* MALI_EXTRACT_INDEX（[参考: src/panfrost/lib/pan_format.h]）：
 * hw 字段的高位是硬件格式索引，低 12 位是 swizzle。 */
inline unsigned
MaliExtractIndex(uint32_t hw)
{
   return (hw >> 12) & 0xffu;
}

/* 按绑定收窄 Operations：硬件不能表示的行裁成 0（整行不要）；不能采样的
 * 清纹理类位；不能当渲染目标清渲染目标类位；不能当深度模板清 Z 类位。裁完为 0
 * 的行调用方整行去掉——报了的位必须真能用。
 *
 * 渲染目标类位跟 PAN_BIND_RENDER_TARGET 走，不跟"可混色"走：浮点格式
 * （`R32F` 等）与 16 位 UNORM 格式能画、混合单元不做固定功能混色，panfrost 对
 * 这类格式改用混色着色器（panfrost_get_blend 在 blendable_formats 的 internal
 * 为 0 时取着色器路径，[参考: src/gallium/drivers/panfrost/pan_context.c:206-215]），
 * 所以位报出去真能用。反过来按"可混色"收窄会把这些格式的渲染目标位一起清掉，
 * 程序的 CheckDeviceFormat 归为失败。 */
inline unsigned
TrimOperations(unsigned operations, const PanFormatSupport &s)
{
   if (!s.hw)
      return 0;
   unsigned ops = operations;
   if (!s.sampler)
      ops &= ~(OP_TEXTURE | OP_VOLUMETEXTURE | OP_CUBETEXTURE |
               OP_AUTOGENMIPMAP | OP_BUMPMAP | OP_DMAP | OP_VERTEXTEXTURE |
               OP_NOFILTER);
   if (!s.render_target)
      ops &= ~(OP_OFFSCREEN_RENDERTARGET | OP_SAME_FORMAT_RENDERTARGET |
               OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET | OP_DISPLAYMODE |
               OP_3DACCELERATION | OP_SRGBWRITE);
   if (!s.depth_stencil)
      ops &= ~(OP_ZSTENCIL | OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH);
   return ops;
}

/* 显示模式位：FORMATOP_DISPLAYMODE（0x400）与 FORMATOP_3DACCELERATION
 * （0x800）[SDK: um/d3dumddi.h] 按满配表成对报，不单独改写。满配表
 * 只有 X8R8G8B8 与 R5G6B5 两行带这一对（与 WARP 的回答相同，电脑上
 * d3d10warp.dll 实测）；TrimOperations 对不能当渲染目标的格式把两位一起清掉。
 *
 * 只改其中一位会让运行时停用整个 HAL（见下面的 RuntimeFormatRule）：
 *   - 只留 3DACCELERATION、清掉 DISPLAYMODE：运行时判为驱动错误；
 *   - 给 A8R8G8B8 或 A1R5G5B5 加 3DACCELERATION：同样判为驱动错误。
 * 所以 A8R8G8B8 不报显示模式。内核能扫 A8R8G8B8 的主表面，但带 alpha 的格式
 * 不能是有 3D 加速的显示模式，32 位桌面上 HAL 用的显示格式是 X8R8G8B8
 * （由上面第二条规则）[推断]。R5G6B5 照 WARP 报显示模式：运行时真按 16 位
 * 模式建主表面并换模式时，D3D9Present.h 的 DisplayModeFormatOk 判为不可
 * 扫描，换模式照交并写一次原因（内核按格式不符降级）。 */

/* FORMATOP 一行的布局（[SDK: um/d3dumddi.h]，5 个 32 位成员）。
 * 本头不引 WDK 头，D3D9Adapter.cpp 用 static_assert 核对与 FORMATOP 的大小和
 * 偏移一致，两边可以按字节拷贝。 */
struct FormatOpRow {
   unsigned format;      /* D3DDDIFORMAT */
   unsigned operations;  /* FORMATOP_* 位 */
   unsigned flip_ms;     /* FlipMsTypes */
   unsigned blt_ms;      /* BltMsTypes */
   unsigned priv_bits;   /* PrivateFormatBitCount */
};

/* D3D9 运行时读完格式表后的整表校验。任一条不过，运行时停用这个驱动的
 * HAL：GetDeviceCaps(HAL) 与建设备都返回 D3DERR_NOTAVAILABLE，之后不再调驱动
 * 的任何入口，也不告诉驱动原因。条目取自电脑上 x64 d3d9.dll 10.0.26100.9549
 * 的校验循环（每条对一个调试串 "***Driver disabled because ..."）
 * [推断]。开发板的 ARM64X 版没有逐条核对 [推断: 同版本
 * 号，同一份源码]。 */
enum FormatRule {
   FORMAT_RULE_OK = 0,
   /* Operations 有 3DACCELERATION 而没有 DISPLAYMODE（and 0xc00 == 0x800）。 */
   FORMAT_RULE_3DACCEL_WITHOUT_DISPLAYMODE,
   /* A8R8G8B8（21）或 A1R5G5B5（25）带 3DACCELERATION。 */
   FORMAT_RULE_ALPHA_FORMAT_3DACCEL,
   /* R5G6B5 与 X1R5G5B5 都带 DISPLAYMODE。 */
   FORMAT_RULE_R5G6B5_AND_X1R5G5B5_DISPLAYMODE,
   /* MEMBEROFGROUP_ARGB 报在运行时名单以外的格式上。 */
   FORMAT_RULE_ARGB_GROUP_FORMAT,
   /* 同一种深度格式报了两种分量次序（D15S1/S1D15、D24S8/S8D24、
    * D24X8/X8D24、D24X4S4/X4S4D24）。 */
   FORMAT_RULE_DEPTH_ORDER_PAIR,
};

inline const char *
FormatRuleName(FormatRule r)
{
   switch (r) {
   case FORMAT_RULE_OK: return "ok";
   case FORMAT_RULE_3DACCEL_WITHOUT_DISPLAYMODE: return "3daccel-without-displaymode";
   case FORMAT_RULE_ALPHA_FORMAT_3DACCEL: return "alpha-format-with-3daccel";
   case FORMAT_RULE_R5G6B5_AND_X1R5G5B5_DISPLAYMODE: return "r5g6b5-and-x1r5g5b5-displaymode";
   case FORMAT_RULE_ARGB_GROUP_FORMAT: return "memberofgroup-argb-on-invalid-format";
   case FORMAT_RULE_DEPTH_ORDER_PAIR: return "depth-format-and-reversed-order";
   }
   return "?";
}

/* 运行时收 MEMBEROFGROUP_ARGB 的格式：R8G8B8（20）到 A1R5G5B5（25）、
 * A2B10G10R10（31）、A8B8G8R8（32）、X8B8G8R8（33）、A2R10G10B10（35）、
 * A16B16G16R16（36）、A16B16G16R16F（113）、A32B32G32R32F（116）
 * [推断]。 */
inline bool
RuntimeArgbGroupFormat(unsigned format)
{
   switch (format) {
   case 20: case 21: case 22: case 23: case 24: case 25:
   case 31: case 32: case 33: case 35: case 36:
   case 113: case 116:
      return true;
   default:
      return false;
   }
}

inline bool
RowsHaveFormat(const FormatOpRow *rows, unsigned count, unsigned format,
               unsigned operations)
{
   for (unsigned i = 0; i < count; ++i) {
      if (rows[i].format == format &&
          (rows[i].operations & operations) == operations)
         return true;
   }
   return false;
}

/* 深度格式与它反次序的那一种（D3DDDIFMT_D15S1 73 / S1D15 72、D24S8 75 /
 * S8D24 74、D24X8 77 / X8D24 76、D24X4S4 79 / X4S4D24 78
 * [SDK: shared/d3dukmdt.h]）。不是这四种时返回 0。 */
inline unsigned
ReversedDepthFormat(unsigned format)
{
   switch (format) {
   case 73: return 72;
   case 75: return 74;
   case 77: return 76;
   case 79: return 78;
   default: return 0;
   }
}

/* 按运行时的次序逐行校验，回第一条不过的规则，*bad_index 写那一行的下标。 */
inline FormatRule
RuntimeFormatRule(const FormatOpRow *rows, unsigned count, unsigned *bad_index)
{
   for (unsigned i = 0; i < count; ++i) {
      const unsigned f = rows[i].format;
      const unsigned ops = rows[i].operations;
      const unsigned reversed = ReversedDepthFormat(f);
      FormatRule r = FORMAT_RULE_OK;

      if ((ops & (OP_DISPLAYMODE | OP_3DACCELERATION)) == OP_3DACCELERATION)
         r = FORMAT_RULE_3DACCEL_WITHOUT_DISPLAYMODE;
      else if ((ops & OP_3DACCELERATION) &&
               (f == FMT_A8R8G8B8 || f == FMT_A1R5G5B5))
         r = FORMAT_RULE_ALPHA_FORMAT_3DACCEL;
      else if ((ops & OP_DISPLAYMODE) && f == FMT_R5G6B5 &&
               RowsHaveFormat(rows, count, FMT_X1R5G5B5, OP_DISPLAYMODE))
         r = FORMAT_RULE_R5G6B5_AND_X1R5G5B5_DISPLAYMODE;
      else if (reversed && RowsHaveFormat(rows, count, reversed, 0))
         r = FORMAT_RULE_DEPTH_ORDER_PAIR;
      else if ((ops & OP_MEMBEROFGROUP_ARGB) && !RuntimeArgbGroupFormat(f))
         r = FORMAT_RULE_ARGB_GROUP_FORMAT;

      if (r != FORMAT_RULE_OK) {
         if (bad_index)
            *bad_index = i;
         return r;
      }
   }
   return FORMAT_RULE_OK;
}

/* panfrost v10 收得下的采样数位：4x/8x/16x。2x 到 v12 才收（panfrost 的
 * is_format_supported 对 sample_count == 2 且 arch < 12 返回 false，
 * [参考: src/gallium/drivers/panfrost/pan_screen.c:176-177]；G610 是 v10）。
 * 有采样才给 NONMASKABLE。max_msaa 之上不报。 */
inline unsigned
TrimMsTypes(const PanFormatSupport &s)
{
   unsigned ms = 0;
   for (unsigned samples = 2u; samples <= 16u; samples <<= 1) {
      if (samples == 2u)
         continue; /* v10 不收 2x */
      if (samples > s.max_msaa)
         break;
      ms |= 1u << (samples - 1u);
   }
   if (ms)
      ms |= 1u << 0; /* D3DDDIMULTISAMPLE_NONMASKABLE */
   return ms;
}

/* 适配器级的多重采样位：颜色缓冲路径（可混色的 UNORM 在 tile buffer 里占
 * 4 字节 → 最大采样数顶格 16）。这个值与 panfrost v10 屏的同名能力一致。 */
inline unsigned
Pan10AdapterMsTypes(void)
{
   PanFormatSupport s = {};
   s.hw = true;
   s.max_msaa = Pan10MaxMsaa(PanTibSize(4, true, false));
   return TrimMsTypes(s);
}

/* ------------------------------------------------------------------ */
/* 3. 各向异性                                                          */
/* ------------------------------------------------------------------ */

/* panfrost 屏会报的 max_texture_anisotropy = 16
 * （[参考: src/gallium/drivers/panfrost/pan_screen.c:1000]）。屏尚未创建时
 * 按这个值回答；上限 16 与下限 1 按 panfrost v10 屏的取值换算。 */
static const float PAN10_MAX_TEXTURE_ANISOTROPY = 16.0f;

inline unsigned
ClampMaxAnisotropy(float screen_max_anisotropy)
{
   unsigned v = (unsigned)screen_max_anisotropy;
   if (v < 1u)
      v = 1u;
   if (v > 16u)
      v = 16u;
   return v;
}

} /* namespace d3d10umd_d9caps */

#endif /* D3D10UMD_D3D9_CAPS_H */
