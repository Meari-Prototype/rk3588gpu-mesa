/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoCaps.h --
 *    D3D9 视频能力的纯逻辑（D3D9Adapter.cpp、D3D9VideoCaps.cpp 与
 *    D3D9VideoCaps_test.cpp 调用）。
 *    八块：
 *      1. 视频类 D3DDDICAPS_TYPE 的分流表：哪 26 个类型属于哪一组（解码、
 *         视频处理、扩展设备、DXVA-HD）。四组都已接线：解码组八个类型在第 5
 *         节，视频处理九类与扩展设备三类在第 6 节，DXVA-HD 六类在第 7 节
 *         （D3D9Adapter.cpp 的 D3D9VideoCapsQuery 按组分流）。
 *      2. 一次读数的汇总行：拼法在公共层 VideoCore.h（两侧同一份），本节只留
 *         说明。
 *      3. 四种视频格式（NV12、P010、YUY2、AYUV）的格式表行：这些行接在
 *         D3D9Caps.h 的 Formats 裁好的表尾（D3D9Adapter.cpp 的
 *         D3D9BuildFormatTable），不并进 Formats——那张表的行数与 AYUV、YUY2
 *         两行映射为空是它自己与单测锁着的样子。
 *      4. 四种格式的平面别名：D3D9FormatToPipe 取第 0 个平面（D3D9Resource.cpp
 *         的一处分流），与 D3D11 一侧 VideoResource.cpp 的 video_plane_format
 *         同一套。
 *      5. 解码组八个类型的出参字节：D3D9 的解码目标格式与压缩缓冲格式值、
 *         压缩缓冲的建法、一份解码配置的镜像、每个类型的出参长度、带 GUID 的
 *         入参的核对次序。报哪些 profile、每个 profile 用哪几类缓冲与多大、
 *         ConfigBitstreamRaw 取几，全取 D3D11 一侧同一张表与同一组函数
 *         （VideoCaps.h 的 BuildProfilePlan、ProfilePlanForD3d9、
 *         DecoderBufferInfo、DecoderConfigSpecForProfile），本头只把它们换成
 *         D3D9 的字节布局；ProfilePlanForD3d9 把表里 d3d9 为假的行（JPEG 六行）
 *         滤掉，因此解码组、配置项计数、压缩缓冲信息与建解码设备都不含它们。
 *         本头不引 VideoCaps.h（它会拉进 dxva.h）：本头的单测不引
 *         windows.h，D3D9VideoState.h 的纯逻辑单测先包含 windows.h（该头自己
 *         引 VideoDecoderState.h）；D3D9Adapter.cpp 两侧都引，用 static_assert
 *         锁住同一个值。
 *      6. 视频处理九类与扩展设备三类的出参字节：三个设备 GUID、九个操作位、
 *         四项 ProcAmp 的 16.16 范围、六种输出与九种子流格式、滤镜序号的
 *         拒绝、扩展设备的 0 项。
 *      7. DXVA-HD 六个类型的出参字节：`Caps3` 的 DXVAHD 位、设备能力、六种
 *         输入与两种输出格式、三个处理器、0 项自定帧率、四个 ProcAmp 滤镜的
 *         整数范围与乘数。
 *      8. 两个专利开关的 D3DKMT 读数换算（D3D9VideoCaps.cpp 的
 *         D3D9VideoRegSwitch 调用）：D3DKMTQueryAdapterInfo 的 NTSTATUS 与
 *         D3DDDI_QUERYREGISTRY_INFO 回执换成 UmdPolicy.h 的 RegSwitchRead。
 *    门槛（视频状态够不够、报哪些 profile）不在这里：判定在公共层
 *    VideoCaps.h 的 VideoStateFromE08、CodecNodeAvailable 与 BuildProfilePlan，
 *    本头只带读数与文本。
 *
 *    不引 WDK 头、windows.h 与 panfrost 头（与 D3D9Caps.h 同一口径）：类型值、
 *    格式值与 FORMATOP 位写死并注明出处，D3D9Adapter.cpp 用 static_assert 对齐
 *    SDK 头。引 D3D9Caps.h 只为 FORMATOP 位、FourCC 与格式表行的结构；引
 *    util/format/u_formats.h 的路径随它进来，只为 enum pipe_format；引
 *    UmdPolicy.h 只为开关读数的类型与解析（第 8 节），那份头只含标准头与本
 *    目录的 TileLayout.h，与 VideoCaps.h 引它同一口径。
 * 文档：VID-D9V-DEC
 */

#ifndef D3D10UMD_D3D9_VIDEO_CAPS_H
#define D3D10UMD_D3D9_VIDEO_CAPS_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#include "D3D9Caps.h"
#include "VideoProcessorState.h"
#include "UmdPolicy.h"   /* 开关读数的 RegSwitchRead 与解析 */

namespace d3d10umd_d9vcaps {

/* ------------------------------------------------------------------ */
/* 1. 视频类 D3DDDICAPS_TYPE 的分流表                                   */
/* ------------------------------------------------------------------ */

/* 视频类类型值 [SDK: um/d3dumddi.h 的 D3DDDICAPS_TYPE 视频类取值]。分四组：解码 8 个（14～21）、
 * 视频处理 9 个（22～30）、扩展设备 3 个（31～33）、DXVA-HD 6 个（36～41）。
 * 34（Gamma）与 35（叠加支持）不是视频类：前者已由 D3D9Caps.h 回答，后者按
 * 未知类型记一次日志。 */
static const unsigned VID_GETDECODEGUIDCOUNT = 14;
static const unsigned VID_GETDECODEGUIDS = 15;
static const unsigned VID_GETDECODERTFORMATCOUNT = 16;
static const unsigned VID_GETDECODERTFORMATS = 17;
static const unsigned VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT = 18;
static const unsigned VID_GETDECODECOMPRESSEDBUFFERINFO = 19;
static const unsigned VID_GETDECODECONFIGURATIONCOUNT = 20;
static const unsigned VID_GETDECODECONFIGURATIONS = 21;
static const unsigned VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT = 22;
static const unsigned VID_GETVIDEOPROCESSORDEVICEGUIDS = 23;
static const unsigned VID_GETVIDEOPROCESSORRTFORMATCOUNT = 24;
static const unsigned VID_GETVIDEOPROCESSORRTFORMATS = 25;
static const unsigned VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT = 26;
static const unsigned VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS = 27;
static const unsigned VID_GETVIDEOPROCESSORCAPS = 28;
static const unsigned VID_GETPROCAMPRANGE = 29;
static const unsigned VID_FILTERPROPERTYRANGE = 30;
static const unsigned VID_GETEXTENSIONGUIDCOUNT = 31;
static const unsigned VID_GETEXTENSIONGUIDS = 32;
static const unsigned VID_GETEXTENSIONCAPS = 33;
static const unsigned VID_DXVAHD_GETVPDEVCAPS = 36;
static const unsigned VID_DXVAHD_GETVPOUTPUTFORMATS = 37;
static const unsigned VID_DXVAHD_GETVPINPUTFORMATS = 38;
static const unsigned VID_DXVAHD_GETVPCAPS = 39;
static const unsigned VID_DXVAHD_GETVPCUSTOMRATES = 40;
static const unsigned VID_DXVAHD_GETVPFILTERRANGE = 41;

/* 一组视频能力。答案表按组接，一组一张。 */
enum VideoGroup {
   VGROUP_DECODE,
   VGROUP_VP,          /* 视频处理 */
   VGROUP_EXTENSION,   /* 扩展设备 */
   VGROUP_HD,          /* DXVA-HD */
   VGROUP_NONE,        /* 不是视频类 */
};

struct VideoTypeRow {
   unsigned    type;    /* D3DDDICAPS_TYPE 的值 */
   const char *name;    /* 名字去掉 D3DDDICAPS_ 前缀（日志行用） */
   unsigned    group;   /* VideoGroup */
};

/* 26 个视频类型，按类型值升序。名字与 SDK 的枚举逐字对应（不含前缀）。 */
static const VideoTypeRow VIDEO_TYPES[] = {
   { VID_GETDECODEGUIDCOUNT, "GETDECODEGUIDCOUNT", VGROUP_DECODE },
   { VID_GETDECODEGUIDS, "GETDECODEGUIDS", VGROUP_DECODE },
   { VID_GETDECODERTFORMATCOUNT, "GETDECODERTFORMATCOUNT", VGROUP_DECODE },
   { VID_GETDECODERTFORMATS, "GETDECODERTFORMATS", VGROUP_DECODE },
   { VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT,
     "GETDECODECOMPRESSEDBUFFERINFOCOUNT", VGROUP_DECODE },
   { VID_GETDECODECOMPRESSEDBUFFERINFO,
     "GETDECODECOMPRESSEDBUFFERINFO", VGROUP_DECODE },
   { VID_GETDECODECONFIGURATIONCOUNT, "GETDECODECONFIGURATIONCOUNT",
     VGROUP_DECODE },
   { VID_GETDECODECONFIGURATIONS, "GETDECODECONFIGURATIONS", VGROUP_DECODE },
   { VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT,
     "GETVIDEOPROCESSORDEVICEGUIDCOUNT", VGROUP_VP },
   { VID_GETVIDEOPROCESSORDEVICEGUIDS, "GETVIDEOPROCESSORDEVICEGUIDS",
     VGROUP_VP },
   { VID_GETVIDEOPROCESSORRTFORMATCOUNT, "GETVIDEOPROCESSORRTFORMATCOUNT",
     VGROUP_VP },
   { VID_GETVIDEOPROCESSORRTFORMATS, "GETVIDEOPROCESSORRTFORMATS", VGROUP_VP },
   { VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT,
     "GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT", VGROUP_VP },
   { VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS,
     "GETVIDEOPROCESSORRTSUBSTREAMFORMATS", VGROUP_VP },
   { VID_GETVIDEOPROCESSORCAPS, "GETVIDEOPROCESSORCAPS", VGROUP_VP },
   { VID_GETPROCAMPRANGE, "GETPROCAMPRANGE", VGROUP_VP },
   { VID_FILTERPROPERTYRANGE, "FILTERPROPERTYRANGE", VGROUP_VP },
   { VID_GETEXTENSIONGUIDCOUNT, "GETEXTENSIONGUIDCOUNT", VGROUP_EXTENSION },
   { VID_GETEXTENSIONGUIDS, "GETEXTENSIONGUIDS", VGROUP_EXTENSION },
   { VID_GETEXTENSIONCAPS, "GETEXTENSIONCAPS", VGROUP_EXTENSION },
   { VID_DXVAHD_GETVPDEVCAPS, "DXVAHD_GETVPDEVCAPS", VGROUP_HD },
   { VID_DXVAHD_GETVPOUTPUTFORMATS, "DXVAHD_GETVPOUTPUTFORMATS", VGROUP_HD },
   { VID_DXVAHD_GETVPINPUTFORMATS, "DXVAHD_GETVPINPUTFORMATS", VGROUP_HD },
   { VID_DXVAHD_GETVPCAPS, "DXVAHD_GETVPCAPS", VGROUP_HD },
   { VID_DXVAHD_GETVPCUSTOMRATES, "DXVAHD_GETVPCUSTOMRATES", VGROUP_HD },
   { VID_DXVAHD_GETVPFILTERRANGE, "DXVAHD_GETVPFILTERRANGE", VGROUP_HD },
};

static const unsigned VIDEO_TYPE_COUNT =
   sizeof(VIDEO_TYPES) / sizeof(VIDEO_TYPES[0]);

/* 该类型值属于视频类时返回它那一行，否则返回 0。 */
inline const VideoTypeRow *
VideoTypeRowOf(unsigned type)
{
   for (unsigned i = 0; i < VIDEO_TYPE_COUNT; ++i)
      if (VIDEO_TYPES[i].type == type)
         return &VIDEO_TYPES[i];
   return 0;
}

/* 组名（日志行用）。 */
inline const char *
VideoGroupName(unsigned group)
{
   switch (group) {
   case VGROUP_DECODE:    return "decode";
   case VGROUP_VP:        return "video-process";
   case VGROUP_EXTENSION: return "extension";
   case VGROUP_HD:        return "dxvahd";
   default:               return "none";
   }
}

/* 每个视频类型的最小出参：种类（COUNT）一类是一个 UINT，列表一类的第一项也是
 * 4 字节对齐的。
 * 入参写不出一个出参时按这个下限拒绝。 */
static const unsigned VIDEO_MIN_OUT_SIZE = 4u;

/* 返回值：E_NOTIMPL 与 E_INVALIDARG 的数值 [SDK: shared/winerror.h]；本头不引
 * windows.h，按数值写并注明（与 D3D9Caps.h 写死类型值同一口径）。 */
static const long VID_E_NOTIMPL = (long)0x80004001L;
static const long VID_E_INVALIDARG = (long)0x80070057L;

/* ------------------------------------------------------------------ */
/* 2. 一次读数的汇总行                                                 */
/* ------------------------------------------------------------------ */

/* 汇总行的拼法（两个列表与整行）不在本头：D3D11 与 D3D9 共用公共层 VideoCore.h
 * 的 VideoCoreCapsLists 与 VideoCoreCapsSummaryLine，D3D9VideoCaps.cpp 只填读数并在
 * 行首加 "d3d9ddi: "。 */

/* ------------------------------------------------------------------ */
/* 3. 四种视频格式的格式表行                                           */
/* ------------------------------------------------------------------ */

/* 四个格式值：FourCC 字面量。SDK 的 D3DDDIFORMAT 只带 YUY2 的名字
 * （D3DDDIFMT_YUY2）；NV12、P010、AYUV 在 D3D9 的运行时里是应用按 FOURCC 写的
 * 值，SDK 头不另给名字 [SDK: shared/d3dukmdt.h 的 D3DDDIFORMAT 一带]。写法与
 * D3D9Caps.h 的 AYUV、YUY2 两行相同，字节序一致。 */
static constexpr unsigned FMT_AYUV = d3d10umd_d9caps::FourCC('A', 'Y', 'U', 'V');
static constexpr unsigned FMT_YUY2 = d3d10umd_d9caps::FourCC('Y', 'U', 'Y', '2');
static constexpr unsigned FMT_NV12 = d3d10umd_d9caps::FourCC('N', 'V', '1', '2');
static constexpr unsigned FMT_P010 = d3d10umd_d9caps::FourCC('P', '0', '1', '0');

/* 视频格式的 FORMATOP 位依据：一位一行，四个格式各一列。报了的位必须真能用
 * （D3D9Caps.h 的 TrimOperations 同一口径）；每一位报或不报都写依据。依据的
 * 两组来源是 D3D11 一侧同类格式的能力位（VideoFormat.h 的 format_support_bits）
 * 与 D3D9 运行时对这些位的用法（离屏表面、渲染目标、纹理）。
 *
 * 这四种格式在本驱动里一律按离屏表面建，程序 Lock 它们、对它们做 Blt 与
 * ColorFill：DXVA2 的解码目标、视频处理的输入与输出都是离屏表面。解码目标不算渲染目标——NV12、P010 的解码
 * 目标按 CreateResource 的 DecodeRenderTarget 资源标志建（D3D9VideoResource.cpp），
 * SetDecodeRenderTarget 只选目标，不靠 OFFSCREEN_RENDERTARGET 与
 * SAME_FORMAT_RENDERTARGET 两位。因此四种格式
 * 只报像素尺寸与离屏表面（0x00005000，与 D3D9Caps.h 的 WARP 口径 AYUV、YUY2
 * 两行相同）。 */
struct VideoFormatBitWhy {
   unsigned    bit;      /* FORMATOP_* */
   const char *name;     /* 位名（文档与日志用） */
   bool        nv12;
   bool        p010;
   bool        yuy2;
   bool        ayuv;
   const char *why;
};

static const VideoFormatBitWhy VIDEO_FORMAT_BITS[] = {
   { d3d10umd_d9caps::OP_TEXTURE, "TEXTURE", false, false, false, false,
     "纹理：四种格式都按离屏表面建（解码目标、视频处理的输入与输出），程序只 "
     "Lock 它们，不经 D3D9 的纹理接口创建与采样" },
   { d3d10umd_d9caps::OP_OFFSCREEN_RENDERTARGET, "OFFSCREEN_RENDERTARGET",
     false, false, false, false,
     "渲染目标：这一位是 3D 渲染目标，视频格式不建；解码目标靠 "
     "CreateResource 的 DecodeRenderTarget 资源标志，不靠这一位" },
   { d3d10umd_d9caps::OP_SAME_FORMAT_RENDERTARGET, "SAME_FORMAT_RENDERTARGET",
     false, false, false, false,
     "同格式渲染目标：与上一行成对报，没有 3D 渲染目标就没有这一位" },
   { d3d10umd_d9caps::OP_DISPLAYMODE, "DISPLAYMODE", false, false, false, false,
     "显示模式：视频格式不作扫描输出（内核的换模式只收 32 位 RGB 两档）" },
   { d3d10umd_d9caps::OP_3DACCELERATION, "3DACCELERATION",
     false, false, false, false,
     "3D 加速：D3D9 的固定功能与着色器路径不做 YUV 到 RGB 的换算，视频的"
     "换算在视频处理入口；这一位与 DISPLAYMODE 成对报或成对不报（运行时的"
     "整表规则 3daccel-without-displaymode）" },
   { d3d10umd_d9caps::OP_PIXELSIZE, "PIXELSIZE", true, true, true, true,
     "像素尺寸：格式的像素布局固定，Lock 返回指针与行距；WARP 口径的 AYUV、"
     "YUY2 两行也带这一位" },
   { d3d10umd_d9caps::OP_OFFSCREENPLAIN, "OFFSCREENPLAIN", true, true, true, true,
     "离屏表面：这一位的定义是驱动能对这种格式的表面做 stretch 进出与 color "
     "fill（_formatop.md 的 FORMATOP_OFFSCREENPLAIN），D3D9Resource.cpp 的 Blt "
     "与 ColorFill 按平面处理视频格式表面来兑现（Blt 收同格式、不缩放的拷贝）；"
     "DXVA2 的解码目标、视频处理输入与输出也都按离屏表面建" },
   { 0x00002000u, "CONVERT_TO_ARGB", false, false, false, false,
     "换到 ARGB：这一位声明这种格式的源能换到带 MEMBEROFGROUP_ARGB 的 RGB 目标"
     "（_formatop.md）；通用 Blt 不做 YUV 到 RGB 的换算，StretchRect 页写明这种"
     "换算要由 CheckDeviceFormatConversion 确认，视频的换算在视频处理入口，不报" },
   { 0x02000000u, "PLANAR", false, false, false, false,
     "平面：D3D9Ex 的平面格式接口本驱动不实现，平面布局只经视频入口与"
     "视频格式资源路径；这一位在运行时里的读法在本地资料里未查到，不报" },
};

static const unsigned VIDEO_FORMAT_BIT_COUNT =
   sizeof(VIDEO_FORMAT_BITS) / sizeof(VIDEO_FORMAT_BITS[0]);

/* 该格式在 VIDEO_FORMAT_BITS 里的那一列。 */
inline bool
VideoFormatBitSet(const VideoFormatBitWhy &row, unsigned format)
{
   switch (format) {
   case FMT_NV12: return row.nv12;
   case FMT_P010: return row.p010;
   case FMT_YUY2: return row.yuy2;
   case FMT_AYUV: return row.ayuv;
   default:       return false;
   }
}

inline bool
VideoFormatIs(unsigned format)
{
   return format == FMT_NV12 || format == FMT_P010 ||
          format == FMT_YUY2 || format == FMT_AYUV;
}

/* 该格式的 FORMATOP Operations，由 VIDEO_FORMAT_BITS 的四列拼出（位依据只有
 * 一处来源；格式表行与单测都取它）。不是这四种格式时返回 0。 */
inline unsigned
VideoFormatOperations(unsigned format)
{
   unsigned ops = 0;

   for (unsigned i = 0; i < VIDEO_FORMAT_BIT_COUNT; ++i)
      if (VideoFormatBitSet(VIDEO_FORMAT_BITS[i], format))
         ops |= VIDEO_FORMAT_BITS[i].bit;
   return ops;
}

/* 四种视频格式的格式表行：打开适配器时接在 D3D9Caps.h 的 Formats 裁好的表尾。
 * 行里只有格式值与第 0 个平面的 pipe 别名（panfrost 的裁剪按它取支持位，与
 * Formats 的其余行同一套）；FORMATOP 位一律由上面的 VIDEO_FORMAT_BITS 拼出
 * （VideoFormatOperations），位依据只有一处。 */
struct VideoFormatRow {
   unsigned          d3d9;
   enum pipe_format  pipe;
};

static const VideoFormatRow VideoFormats[] = {
   { FMT_NV12, PIPE_FORMAT_R8_UNORM },
   { FMT_P010, PIPE_FORMAT_R16_UNORM },
   { FMT_YUY2, PIPE_FORMAT_R8G8B8A8_UNORM },
   { FMT_AYUV, PIPE_FORMAT_R8G8B8A8_UNORM },
};

static const unsigned VIDEO_FORMAT_COUNT =
   sizeof(VideoFormats) / sizeof(VideoFormats[0]);

/* ------------------------------------------------------------------ */
/* 4. 四种格式的平面别名                                               */
/* ------------------------------------------------------------------ */

/* 第 plane 个平面在分配里的 pipe 别名，与 D3D11 一侧 VideoResource.cpp 的
 * video_plane_format 同一套：NV12 亮度 R8、色度 R8G8；P010 亮度 R16、色度
 * R16G16；YUY2、AYUV 打包成一个 R8G8B8A8（只有一个平面）。不是这四种格式或
 * 平面号越界时返回 PIPE_FORMAT_NONE。
 *
 * D3D9FormatToPipe 只取第 0 个平面：一个 D3DDDIFORMAT 只能对一个 pipe 格式，
 * 两个平面的完整别名由视频格式资源的建法按布局取（VideoFormat.h 的
 * vfmtPlaneExtent）。 */
inline enum pipe_format
VideoFormatPlanePipe(unsigned format, unsigned plane)
{
   switch (format) {
   case FMT_NV12:
      if (plane == 0) return PIPE_FORMAT_R8_UNORM;
      if (plane == 1) return PIPE_FORMAT_R8G8_UNORM;
      return PIPE_FORMAT_NONE;
   case FMT_P010:
      if (plane == 0) return PIPE_FORMAT_R16_UNORM;
      if (plane == 1) return PIPE_FORMAT_R16G16_UNORM;
      return PIPE_FORMAT_NONE;
   case FMT_YUY2:
   case FMT_AYUV:
      return plane == 0 ? PIPE_FORMAT_R8G8B8A8_UNORM : PIPE_FORMAT_NONE;
   default:
      return PIPE_FORMAT_NONE;
   }
}

/* ------------------------------------------------------------------ */
/* 5. 解码组八个类型的出参字节                                         */
/* ------------------------------------------------------------------ */

/* 解码目标格式：D3D11 一侧按 DXGI 格式号报（NV12 = 103、P010 = 104
 * [SDK: shared/dxgiformat.h 的 DXGI_FORMAT]），D3D9 一侧按 D3DDDIFORMAT 的 FOURCC 值报
 * （第 3 节的 FMT_NV12、FMT_P010）。两套值一一对应，两个方向各一个函数：
 *   · DecodeTargetDxgiOf：D3D9 值 → DXGI 值。接线处用它把入参
 *     DXVADDI_DECODEINPUT 的 VideoDesc.Format 交 D3D11 一侧同一个判定
 *     （VideoCaps.h 的 ProfileAcceptsOutput）；
 *   · DecodeTargetFormatOf：DXGI 值 → D3D9 值，写 GETDECODERTFORMATS 的出参。
 * 不是这两种格式时都返回 0。解码目标只收 NV12 与 P010：VDPU381 只写得出这两种
 * 解码输出，rkjpegd 的 YUY2 输出只在 D3D11 一侧（D3D9 不报 JPEG），YUY2、AYUV
 * 在 D3D9 没有解码路径（与 D3D9VideoState.h 的 CheckShape 同一组格式），也与
 * D3D11 一侧 CheckFormatSupport 的 DECODER_OUTPUT 位同一组。 */
static const uint32_t DXGI_OUTPUT_NV12 = 103;
static const uint32_t DXGI_OUTPUT_P010 = 104;

constexpr uint32_t
DecodeTargetDxgiOf(uint32_t format)
{
   switch (format) {
   case FMT_NV12: return DXGI_OUTPUT_NV12;
   case FMT_P010: return DXGI_OUTPUT_P010;
   default:       return 0u;
   }
}

constexpr uint32_t
DecodeTargetFormatOf(uint32_t dxgi)
{
   switch (dxgi) {
   case DXGI_OUTPUT_NV12: return FMT_NV12;
   case DXGI_OUTPUT_P010: return FMT_P010;
   default:               return 0u;
   }
}

/* 报出的解码 profile 最多几行：与 D3D11 一侧的 CODEC_COUNT 同值（D3D9Adapter.cpp
 * static_assert）。本头不引 VideoCaps.h，这个数在这里独立写一份，只用作定长表的
 * 上界。计划里 18 行都在（D3D9 按 ProfileRow::d3d9 过滤之后报出的最多 12 行，数组
 * 要装得下全部行）。 */
enum { DECODE_PROFILE_MAX = 18 };

/* 一个报出的解码 profile 在 D3D9 一侧的两项：GUID 的 16 字节与它收的输出格式。
 * 两项都由接线处从 D3D11 一侧同一份表取（PROFILE_TABLE 的 guid、
 * ProfileAcceptsOutput 对 NV12 与 P010 的回答），本头只按 D3D9 的字节布局写出：
 * 8 位的 profile 报 NV12、10 位的 profile 报 P010、AV1 两种都报——报出的次序
 * NV12 在前（与 D3D11 一侧 ProfileRow 的 outputFormat 在前一致）。 */
struct DecodeProfileRow {
   uint8_t guid[16];
   bool    nv12;
   bool    p010;
};

constexpr uint32_t
DecodeRowFormatCount(const DecodeProfileRow &r)
{
   return (r.nv12 ? 1u : 0u) + (r.p010 ? 1u : 0u);
}

/* 第 index 个解码目标格式的 D3DDDIFORMAT 值；越界或该 profile 不收时返回 0。 */
constexpr uint32_t
DecodeRowFormatAt(const DecodeProfileRow &r, uint32_t index)
{
   if (index == 0u) {
      if (r.nv12) return FMT_NV12;
      if (r.p010) return FMT_P010;
      return 0u;
   }
   return index == 1u && r.nv12 && r.p010 ? FMT_P010 : 0u;
}

/* 写 GETDECODERTFORMATS 的出参：DecodeRowFormatCount 个 D3DDDIFORMAT（每个 4
 * 字节）[SDK: um/d3dumddi.h 的 D3DDDIFORMAT]。 */
inline void
DecodeRowWriteFormats(const DecodeProfileRow &r, void *out)
{
   uint32_t *dst = (uint32_t *)out;
   const uint32_t n = DecodeRowFormatCount(r);

   for (uint32_t i = 0; i < n; ++i)
      dst[i] = DecodeRowFormatAt(r, i);
}

/* 压缩缓冲格式的两套编号：D3D11 一侧按 DXVA 缓冲编号报（1 图像参数、5 量化
 * 矩阵、6 片控制、7 码流 [SDK: um/dxva.h 的 DXVA 缓冲类型]），D3D9 一侧按 D3DDDIFORMAT
 * 报（150～158 [SDK: shared/d3dukmdt.h 的 D3DDDIFMT_* 压缩缓冲]）。两套相差 D3D9 的起点减 1，
 * 即 149：
 *   150 D3DDDIFMT_PICTUREPARAMSDATA        ← 1 PICTURE_PARAMETERS
 *   154 D3DDDIFMT_INVERSEQUANTIZATIONDATA  ← 5 INVERSE_QUANTIZATION_MATRIX
 *   155 D3DDDIFMT_SLICECONTROLDATA         ← 6 SLICE_CONTROL
 *   156 D3DDDIFMT_BITSTREAMDATA            ← 7 BITSTREAM
 * 这个差值是与两处常量对照推出的 [推断]，D3D9Adapter.cpp 用四个 static_assert
 * 对 SDK 头的 D3DDDIFMT 名锁住。JPEG 的霍夫曼表（DXVA 编号 10）没有对应的
 * D3DDDIFORMAT：D3DDDIFMT 的压缩缓冲止于 158，DXVA_COMPBUFFER_MAX 因此取 9，
 * CompressedFormatOfDxvaType(10) 返回 0（提交路径按不支持的缓冲格式拒）。 */
static const uint32_t D3D9_COMPBUFFER_BASE = 150;
static const uint32_t DXVA_COMPBUFFER_MAX = 9;

constexpr uint32_t
CompressedFormatOfDxvaType(uint32_t type)
{
   return type >= 1u && type <= DXVA_COMPBUFFER_MAX
             ? D3D9_COMPBUFFER_BASE + type - 1u
             : 0u;
}

constexpr uint32_t
DxvaTypeOfCompressedFormat(uint32_t format)
{
   return format >= D3D9_COMPBUFFER_BASE &&
                  format < D3D9_COMPBUFFER_BASE + DXVA_COMPBUFFER_MAX
             ? format - D3D9_COMPBUFFER_BASE + 1u
             : 0u;
}

/* 压缩缓冲的建法（DXVADDI_DECODEBUFFERINFO 的四个字段
 * [SDK: um/d3dumddi.h 的 DXVADDI_DECODEBUFFERINFO]）：
 *   · CompressedBufferType 是上面换出的 D3DDDIFORMAT（150～158）；
 *   · CreationWidth 是字节数、CreationHeight 是 1——本驱动把压缩缓冲建成宽度即
 *     字节数、高 1 的表面（D3D9VideoState.h 的压缩缓冲一条同一口径：字节数就是
 *     宽度），D3D11 一侧解码缓冲的字节数（VideoCaps.h 的 DecoderBufferSize）
 *     原样落在宽度上；
 *   · CreationPool 取 D3DDDIPOOL_STAGINGMEM（5）[SDK: shared/d3dukmdt.h 的 D3DDDIPOOL_STAGINGMEM]：
 *     只建 CPU 后备、不做 GPU 访问，与 D3D11 一侧解码缓冲的 D3D10_DDI_USAGE_STAGING
 *     （3）同一用途；本驱动对任何 Pool 的处置相同（D3D9VideoState.h）。 */
static const uint32_t D3D9_POOL_STAGINGMEM = 5;

struct DecodeBufferDesc {
   uint32_t format;   /* D3DDDIFORMAT，150～158 */
   uint32_t width;    /* 字节数 */
   uint32_t height;   /* 恒 1 */
   uint32_t pool;     /* D3DDDI_POOL */
};

inline DecodeBufferDesc
DecodeBufferDescOf(uint32_t dxva_type, uint32_t size)
{
   DecodeBufferDesc d;

   d.format = CompressedFormatOfDxvaType(dxva_type);
   d.width = d.format ? size : 0u;
   d.height = d.format ? 1u : 0u;
   d.pool = d.format ? D3D9_POOL_STAGINGMEM : 0u;
   return d;
}

/* 写 GETDECODECOMPRESSEDBUFFERINFO 的一项出参：四个 UINT。 */
inline void
DecodeWriteBufferDesc(const DecodeBufferDesc &d, void *out)
{
   uint32_t *dst = (uint32_t *)out;

   dst[0] = d.format;
   dst[1] = d.width;
   dst[2] = d.height;
   dst[3] = d.pool;
}

/* 一项解码配置（DXVADDI_CONFIGPICTUREDECODE [SDK: um/d3dumddi.h 的 DXVADDI_CONFIGPICTUREDECODE]）的
 * 镜像：三个加密 GUID、十二个 UINT、两个 USHORT，字段次序与结构逐项相同。三个
 * GUID 由接线处从 D3D11 一侧同一个 DecoderConfigSpec 拷入（DXVA_NoEncrypt），
 * ConfigBitstreamRaw 取同一个函数给的值（H.264 为 2，HEVC、VP9 与 AV1 为 1），
 * 其余十一项与两个 USHORT 恒 0——与 D3D11 一侧 D3D11_1DDI_VIDEO_DECODER_CONFIG
 * 的填法同一份取值、同一份清零。 */
struct DecodeConfig {
   uint8_t  encryption[3][16];
   uint32_t configBitstreamRaw;
   uint32_t configMBcontrolRasterOrder;
   uint32_t configResidDiffHost;
   uint32_t configSpatialResid8;
   uint32_t configResid8Subtraction;
   uint32_t configSpatialHost8or9Clipping;
   uint32_t configSpatialResidInterleaved;
   uint32_t configIntraResidUnsigned;
   uint32_t configResidDiffAccelerator;
   uint32_t configHostInverseScan;
   uint32_t configSpecificIDCT;
   uint32_t config4GroupedCoefs;
   uint16_t configMinRenderTargetBuffCount;
   uint16_t configDecoderSpecific;
};

/* 填一份配置：三个加密 GUID 原样拷入（每项 16 字节），ConfigBitstreamRaw 取参数，
 * 其余十一项与两个 USHORT 清零。 */
inline DecodeConfig
DecodeConfigOf(const uint8_t guid[3][16], uint32_t config_bitstream_raw)
{
   DecodeConfig c;

   for (unsigned i = 0; i < 3; ++i)
      for (unsigned b = 0; b < 16; ++b)
         c.encryption[i][b] = guid[i][b];
   c.configBitstreamRaw = config_bitstream_raw;
   c.configMBcontrolRasterOrder = 0u;
   c.configResidDiffHost = 0u;
   c.configSpatialResid8 = 0u;
   c.configResid8Subtraction = 0u;
   c.configSpatialHost8or9Clipping = 0u;
   c.configSpatialResidInterleaved = 0u;
   c.configIntraResidUnsigned = 0u;
   c.configResidDiffAccelerator = 0u;
   c.configHostInverseScan = 0u;
   c.configSpecificIDCT = 0u;
   c.config4GroupedCoefs = 0u;
   c.configMinRenderTargetBuffCount = 0u;
   c.configDecoderSpecific = 0u;
   return c;
}

/* 写 GETDECODECONFIGURATIONS 的一项出参：整个结构，100 字节。 */
inline void
DecodeWriteConfig(const DecodeConfig &c, void *out)
{
   uint8_t *dst = (uint8_t *)out;

   for (unsigned i = 0; i < 3; ++i)
      for (unsigned b = 0; b < 16; ++b)
         dst[i * 16u + b] = c.encryption[i][b];
   uint32_t *words = (uint32_t *)(dst + 48);
   words[0] = c.configBitstreamRaw;
   words[1] = c.configMBcontrolRasterOrder;
   words[2] = c.configResidDiffHost;
   words[3] = c.configSpatialResid8;
   words[4] = c.configResid8Subtraction;
   words[5] = c.configSpatialHost8or9Clipping;
   words[6] = c.configSpatialResidInterleaved;
   words[7] = c.configIntraResidUnsigned;
   words[8] = c.configResidDiffAccelerator;
   words[9] = c.configHostInverseScan;
   words[10] = c.configSpecificIDCT;
   words[11] = c.config4GroupedCoefs;
   uint16_t *halves = (uint16_t *)(dst + 96);
   halves[0] = c.configMinRenderTargetBuffCount;
   halves[1] = c.configDecoderSpecific;
}

/* 八个类型出参的元素字节数与计数一项的长度：GUID 16、D3DDDIFORMAT 4、
 * DXVADDI_DECODEBUFFERINFO 16（四个 UINT）、DXVADDI_CONFIGPICTUREDECODE 100
 * （3 × 16 + 12 × 4 + 2 × 2）；计数一类（COUNT）的出参是一个 UINT，4 字节。
 * 元素的字节数由 D3D9Adapter.cpp 对 SDK 结构 sizeof 的 static_assert 锁住。 */
enum {
   DECODE_ELEM_COUNT = 4,
   DECODE_ELEM_GUID = 16,
   DECODE_ELEM_FORMAT = 4,
   DECODE_ELEM_BUFFER_INFO = 16,
   DECODE_ELEM_CONFIG = 100,
};

/* 该类型的出参需要的字节数：计数一类是 DECODE_ELEM_COUNT，列表一类是行数 ×
 * 元素字节数。不是解码组的八个类型之一时返回 0。 */
constexpr uint32_t
DecodeOutSize(unsigned type, uint32_t count)
{
   switch (type) {
   case VID_GETDECODEGUIDCOUNT:
   case VID_GETDECODERTFORMATCOUNT:
   case VID_GETDECODECOMPRESSEDBUFFERINFOCOUNT:
   case VID_GETDECODECONFIGURATIONCOUNT:
      return DECODE_ELEM_COUNT;
   case VID_GETDECODEGUIDS:
      return count * DECODE_ELEM_GUID;
   case VID_GETDECODERTFORMATS:
      return count * DECODE_ELEM_FORMAT;
   case VID_GETDECODECOMPRESSEDBUFFERINFO:
      return count * DECODE_ELEM_BUFFER_INFO;
   case VID_GETDECODECONFIGURATIONS:
      return count * DECODE_ELEM_CONFIG;
   default:
      return 0u;
   }
}

/* 带 GUID 的六类（16～21）的入参核对结果。接线处按 D3D11 一侧的 profile 表与
 * 本次的能力计划逐项判好这几项，本函数只按下面的次序取第一个不成立的：
 *   info → guid → known → reported → format → geometry。
 * 16、17 两类的入参只有一个 GUID，不查格式与几何：format_ok 与 geometry_ok 传真、
 * check_geometry 为假。
 *
 * 格式与几何为什么要查：18～21 四类的 VideoDesc 给出解码目标的格式与尺寸，
 * 格式不是该 profile 收的解码目标时，这四类问的缓冲或配置都对不上，写原因拒绝。
 * 几何只有 18、19 两类查（check_geometry）：CreationWidth 是 VideoCaps.h 的
 * DecoderBufferSize 按宽高算出的字节数，宽或高为 0 时缓冲无法创建；20、21 两类
 * 的配置不用尺寸，不查。 */
struct DecodeInputCheck {
   bool info;           /* pInfo 非空 */
   bool guid;           /* pInfo 里的 GUID 指针非空（16、17 类是 pInfo 本身） */
   bool known;          /* GUID 在 D3D11 一侧的 profile 表里 */
   bool reported;       /* 该 profile 本次被报出 */
   bool format_ok;      /* VideoDesc.Format 是该 profile 收的解码目标 */
   bool check_geometry; /* 该类型核几何（只有 18、19 两类） */
   bool geometry_ok;    /* 宽与高都非零 */
};

enum DecodeVerdict {
   DECODE_OK,
   DECODE_NO_INFO,
   DECODE_NO_GUID,
   DECODE_UNKNOWN_GUID,
   DECODE_NOT_REPORTED,
   DECODE_BAD_FORMAT,
   DECODE_BAD_GEOMETRY,
};

constexpr unsigned
DecodeInputVerdict(const DecodeInputCheck &c)
{
   if (!c.info)      return DECODE_NO_INFO;
   if (!c.guid)      return DECODE_NO_GUID;
   if (!c.known)     return DECODE_UNKNOWN_GUID;
   if (!c.reported)  return DECODE_NOT_REPORTED;
   if (!c.format_ok) return DECODE_BAD_FORMAT;
   if (c.check_geometry && !c.geometry_ok) return DECODE_BAD_GEOMETRY;
   return DECODE_OK;
}

/* 原因短词（日志行用）。 */
inline const char *
DecodeVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DECODE_OK:           return "ok";
   case DECODE_NO_INFO:      return "no-info";
   case DECODE_NO_GUID:      return "no-guid";
   case DECODE_UNKNOWN_GUID: return "unknown-guid";
   case DECODE_NOT_REPORTED: return "not-reported";
   case DECODE_BAD_FORMAT:   return "format";
   default:                  return "geometry";
   }
}

/* 读数的版本与大小是否相符不在这里判：公共层 VideoCaps.h 的
 * VideoStateFromE08 与 VideoStateAbiOk 一处判定，本头不另写一份。 */

/* ------------------------------------------------------------------ */
/* 6. 视频处理九类与扩展设备三类的出参                                 */
/* ------------------------------------------------------------------ */

/* 三个视频处理设备 GUID，第 0 个逐行、第 1 个 bob、第 2 个自适应去隔行，按 GUID
 * 的内存布局写成 16 字节（Data1 低字节在前，Data2、Data3 各 2 字节低字节在前，
 * Data4 原样）[SDK: um/d3dumddi.h 的 DXVADDI_VideoProcProgressiveDevice 与 DXVADDI_VideoProcBobDevice]：
 *   DXVADDI_VideoProcProgressiveDevice 0x5a54a0c9-0xc7ec-0x4bd9-8ede-f3c75dc4393b
 *   DXVADDI_VideoProcBobDevice         0x335aa36e-0x7884-0x43a4-9c91-7f87faf3e37e
 * 自适应设备没有预定义的 GUID，由驱动自定 [网页:
 * dxva-video-processing.md 的 "The graphics driver may also provide other
 * devices, which are identified by driver-specific GUIDs"]：
 *   本驱动的自适应去隔行设备          0x6b32540e-9374-4d2d-8282-b2131946187e
 * 本头不引 windows.h，值在这里按字节写死；D3D9Adapter.cpp 核对 GUID 是 16
 * 字节。入参的设备 GUID 由运行时原样传回：它取自本驱动报出的这几个值，因此
 * 比对就是逐字节相同。第三个设备只在 IEP2 可用时列进设备 GUID 列表。 */
static const uint8_t VP_DEVICE_GUID[3][16] = {
   { 0xc9, 0xa0, 0x54, 0x5a, 0xec, 0xc7, 0xd9, 0x4b,
     0x8e, 0xde, 0xf3, 0xc7, 0x5d, 0xc4, 0x39, 0x3b },
   { 0x6e, 0xa3, 0x5a, 0x33, 0x84, 0x78, 0xa4, 0x43,
     0x9c, 0x91, 0x7f, 0x87, 0xfa, 0xf3, 0xe3, 0x7e },
   { 0x0e, 0x54, 0x32, 0x6b, 0x74, 0x93, 0x2d, 0x4d,
     0x82, 0x82, 0xb2, 0x13, 0x19, 0x46, 0x18, 0x7e },
};
enum { VP_DEVICE_COUNT = 3 };

/* 第 index 个设备 GUID 的 16 字节；越界返回 0。 */
inline const uint8_t *
VpDeviceGuidAt(unsigned index)
{
   return index < (unsigned)VP_DEVICE_COUNT ? VP_DEVICE_GUID[index] : 0;
}

/* 按视频描述的样本格式（DXVADDI_EXTENDEDFORMAT 的低 8 位 SampleFormat）回答的
 * 设备 GUID 列表，按质量从高到低：逐行设备只用于全是逐行帧的内容，隔行（交错的
 * 帧 3、4 与单场 5、6）的内容要去隔行，不列逐行设备 [参考: ext-src/ms-learn-dxva-api/
 * nf-dxva2api-idirectxvideoprocessorservice-getvideoprocessordeviceguids.md 的
 * Remarks；ext-src/ms-learn-dxva-concepts/dxva-video-processing.md:64]。逐行与
 * 未定（0、1、2）列逐行、bob 两个。隔行的内容在 IEP2 可用时列自适应与 bob
 * 两个（自适应在前：它按运动检测与运动补偿去隔行，参考帧不够时退返回 bob），
 * 不可用时只列 bob（与起点相同）。逐行内容不列自适应设备：它不需要去隔行，
 * 列出只会让运行时多选一个不起作用的设备。out 收设备序号（0 逐行、1 bob、
 * 2 自适应），回项数。 */
inline unsigned
VpDeviceListFor(uint32_t sample_format, unsigned out[VP_DEVICE_COUNT],
                bool iep2 = false)
{
   if (sample_format >= 3u && sample_format <= 6u) {
      if (iep2) {
         out[0] = 2u;
         out[1] = 1u;
         return 2u;
      }
      out[0] = 1u;
      return 1u;
   }
   out[0] = 0u;
   out[1] = 1u;
   return 2u;
}

/* 16 字节的 GUID 是不是第 index 个设备 GUID。 */
inline bool
VpGuidIs(const uint8_t *guid, unsigned index)
{
   const uint8_t *want = VpDeviceGuidAt(index);

   if (!guid || !want)
      return false;
   for (unsigned i = 0; i < 16; ++i)
      if (guid[i] != want[i])
         return false;
   return true;
}

/* 入参的设备 GUID 是第几个；不是三个之一时回 -1（含空指针与未定的全 0）。 */
inline int
VpGuidIndex(const uint8_t *guid)
{
   for (unsigned i = 0; i < (unsigned)VP_DEVICE_COUNT; ++i)
      if (VpGuidIs(guid, i))
         return (int)i;
   return -1;
}

/* 九个操作位 [SDK: um/d3dumddi.h 的 DXVADDI_VIDEOPROCESSORCAPS 操作位]。本驱动报这九个，与 D3D11 视频
 * 处理器的能力相同，渲染目标是 RGB 还是 NV12 都一样（绘制层在 NV12 输出上先
 * 合成到 RGB 中间表面，多路与 alpha 混合同样生效）。收缩、降噪、细节增强、
 * 平面 alpha、线性缩放、gamma 补偿与保持原始场数据（0x0200～0x8000）不报：
 * 绘制层没有这些处理。 */
static const uint32_t VP_OP_YUV2RGB = 0x0001u;
static const uint32_t VP_OP_STRETCHX = 0x0002u;
static const uint32_t VP_OP_STRETCHY = 0x0004u;
static const uint32_t VP_OP_ALPHABLEND = 0x0008u;
static const uint32_t VP_OP_SUBRECTS = 0x0010u;
static const uint32_t VP_OP_SUBSTREAMS = 0x0020u;
static const uint32_t VP_OP_SUBSTREAMSEXTENDED = 0x0040u;
static const uint32_t VP_OP_YUV2RGBEXTENDED = 0x0080u;
static const uint32_t VP_OP_ALPHABLENDEXTENDED = 0x0100u;
static const uint32_t VP_OPERATIONS =
   VP_OP_YUV2RGB | VP_OP_STRETCHX | VP_OP_STRETCHY | VP_OP_ALPHABLEND |
   VP_OP_SUBRECTS | VP_OP_SUBSTREAMS | VP_OP_SUBSTREAMSEXTENDED |
   VP_OP_YUV2RGBEXTENDED | VP_OP_ALPHABLENDEXTENDED;

/* ProcAmp 的四项 [SDK: um/d3dumddi.h 的 DXVADDI_VIDEOPROCESSORCAPS.ProcAmpControlCaps]。 */
static const uint32_t VP_PROCAMP_BRIGHTNESS = 0x0001u;
static const uint32_t VP_PROCAMP_CONTRAST = 0x0002u;
static const uint32_t VP_PROCAMP_HUE = 0x0004u;
static const uint32_t VP_PROCAMP_SATURATION = 0x0008u;
static const uint32_t VP_PROCAMP_CAPS =
   VP_PROCAMP_BRIGHTNESS | VP_PROCAMP_CONTRAST | VP_PROCAMP_HUE |
   VP_PROCAMP_SATURATION;

/* 去隔行技术：逐行设备不报（0 = UNKNOWN），bob 设备报按行垂直拉伸
 * （DXVADDI_DEINTERLACETECH_BOBVERTICALSTRETCH [SDK: um/d3dumddi.h 的 DXVADDI_DEINTERLACETECH_BOBVERTICALSTRETCH]）。
 * 绘制层按场取上下两行插值，正是这一种。自适应设备报逐像素自适应与按运动矢量
 * 引导两项（DXVADDI_DEINTERLACETECH_PIXELADAPTIVE 与
 * DXVADDI_DEINTERLACETECH_MOTIONVECTORSTEERED [SDK: um/d3dumddi.h]）：IEP2 逐像素做
 * 运动检测（MD 缓冲），I5O2 按全局运动矢量表做运动补偿。BOB 位不报：参考帧不够时
 * 退返回 bob 由驱动内部做，运行时不据此选设备。 */
static const uint32_t VP_DEINTERLACE_NONE = 0x0000u;
static const uint32_t VP_DEINTERLACE_BOBVERTICALSTRETCH = 0x0002u;
static const uint32_t VP_DEINTERLACE_PIXELADAPTIVE = 0x0040u;
static const uint32_t VP_DEINTERLACE_MOTIONVECTORSTEERED = 0x0080u;
static const uint32_t VP_DEINTERLACE_ADAPTIVE =
   VP_DEINTERLACE_PIXELADAPTIVE | VP_DEINTERLACE_MOTIONVECTORSTEERED;

/* 降噪与细节增强不报告 [SDK: um/d3dumddi.h 的 DXVADDI_VIDEOPROCESSORCAPS 降噪与细节字段]。 */
static const uint32_t VP_NOISE_UNSUPPORTED = 0x0000u;
static const uint32_t VP_DETAIL_UNSUPPORTED = 0x0000u;

/* 视频处理的输入样本在显存池里建：本驱动的视频格式资源一律记这个 Pool
 * （D3D9VideoResource.cpp 建资源时写 D3DDDIPOOL_VIDEOMEMORY，
 * [SDK: shared/d3dukmdt.h 的 D3DDDIPOOL_VIDEOMEMORY]）。 */
static const uint32_t D3D9_POOL_VIDEOMEMORY = 2u;

/* 视频处理的输入（主流）格式：与 D3D11 视频处理器同一组。四种视频格式作
 * 主流，RGB 输入只作子流（见下）。不是这四种时九类里带视频描述的都拒绝，
 * 设备 GUID 的计数与列表返回 0 项。 */
inline bool
VpFormatAccepted(uint32_t format)
{
   return format == FMT_NV12 || format == FMT_P010 ||
          format == FMT_YUY2 || format == FMT_AYUV;
}

/* D3DDDIFORMAT 与绘制层的 DXGI 格式值（VideoProcessorState.h 的格式表）一一
 * 对应的九项：五种 RGB（A8R8G8B8 = 21、X8R8G8B8 = 22、A8B8G8R8 = 32、
 * A2B10G10R10 = 31、A16B16G16R16F = 113 [SDK: shared/d3dukmdt.h D3DDDIFORMAT]）与
 * 四种视频格式（FOURCC）。渲染目标与子流格式表都从这张表与 D3D11 的格式表
 * 生成，不另抄取值。presentable 是 D3D9 的后备缓冲能收的两档 32 位 RGB：
 * DXVA-HD 的 RGB 输入只报这两档（见 HdInputFormatAt）。 */
struct VpFormatPair {
   uint32_t d3d9;
   uint32_t dxgi;
   bool     presentable;
};

static const VpFormatPair VP_FORMAT_PAIRS[] = {
   { d3d10umd_d9caps::FMT_A8R8G8B8, d3d10umd_vidvp::DxgiB8G8R8A8Unorm, true },
   { d3d10umd_d9caps::FMT_X8R8G8B8, d3d10umd_vidvp::DxgiB8G8R8X8Unorm, true },
   { d3d10umd_d9caps::FMT_A8B8G8R8, d3d10umd_vidvp::DxgiR8G8B8A8Unorm, false },
   { d3d10umd_d9caps::FMT_A2B10G10R10, d3d10umd_vidvp::DxgiR10G10B10A2Unorm, false },
   { d3d10umd_d9caps::FMT_A16B16G16R16F, d3d10umd_vidvp::DxgiR16G16B16A16Float, false },
   { FMT_NV12, d3d10umd_vidvp::DxgiNv12, false },
   { FMT_P010, d3d10umd_vidvp::DxgiP010, false },
   { FMT_YUY2, d3d10umd_vidvp::DxgiYuy2, false },
   { FMT_AYUV, d3d10umd_vidvp::DxgiAyuv, false },
};

static const unsigned VP_FORMAT_PAIR_COUNT =
   sizeof(VP_FORMAT_PAIRS) / sizeof(VP_FORMAT_PAIRS[0]);

/* D3DDDIFORMAT 换成绘制层的 DXGI 格式值；不是九种之一时返回 0。 */
inline uint32_t
VpDxgiOfD3d9(uint32_t format)
{
   for (unsigned i = 0; i < VP_FORMAT_PAIR_COUNT; ++i)
      if (VP_FORMAT_PAIRS[i].d3d9 == format)
         return VP_FORMAT_PAIRS[i].dxgi;
   return 0u;
}

/* 绘制层的 DXGI 格式值换成 D3DDDIFORMAT 的那一项；没有时返回 NULL。 */
inline const VpFormatPair *
VpPairOfDxgi(uint32_t dxgi)
{
   for (unsigned i = 0; i < VP_FORMAT_PAIR_COUNT; ++i)
      if (VP_FORMAT_PAIRS[i].dxgi == dxgi)
         return &VP_FORMAT_PAIRS[i];
   return NULL;
}

/* 渲染目标格式：D3D11 视频处理器的输出格式（格式表里带 kFormatOutput 的项），
 * 次序按上面配对表的次序：A8R8G8B8、X8R8G8B8、A8B8G8R8、A2B10G10R10、
 * A16B16G16R16F、NV12。第 index 个；越界返回 0（D3DDDIFMT_UNKNOWN）。 */
inline uint32_t
VpRtFormatAt(unsigned index)
{
   unsigned n = 0;
   for (unsigned i = 0; i < VP_FORMAT_PAIR_COUNT; ++i) {
      if (!(d3d10umd_vidvp::FormatSupportBits(VP_FORMAT_PAIRS[i].dxgi) &
            d3d10umd_vidvp::kFormatOutput))
         continue;
      if (n++ == index)
         return VP_FORMAT_PAIRS[i].d3d9;
   }
   return 0u;
}

inline unsigned
VpRtFormatCount(void)
{
   unsigned n = 0;
   while (VpRtFormatAt(n) != 0u)
      ++n;
   return n;
}

/* 该格式是第几个渲染目标格式；不是之一时回 -1。 */
inline int
VpRtFormatIndex(uint32_t format)
{
   for (unsigned i = 0; i < VpRtFormatCount(); ++i)
      if (VpRtFormatAt(i) == format)
         return (int)i;
   return -1;
}

/* 子流格式：D3D11 视频处理器的输入格式（格式表里带 kFormatInput 的项），次序
 * 按 D3D11 格式表的次序（R16G16B16A16_FLOAT、R10G10B10A2、R8G8B8A8、B8G8R8A8、
 * B8G8R8X8、AYUV、NV12、P010、YUY2）。子流是叠加的一层，绘制路径与主流相同，
 * 因此可用的输入格式就是这九种。第 index 个；越界返回 0。 */
inline uint32_t
VpSubStreamFormatAt(unsigned index)
{
   unsigned n = 0;
   for (size_t i = 0; d3d10umd_vidvp::FormatTableAt(i) != NULL; ++i) {
      const d3d10umd_vidvp::FormatInfo *f = d3d10umd_vidvp::FormatTableAt(i);
      const VpFormatPair *pair = VpPairOfDxgi(f->dxgi);
      if (!(f->support & d3d10umd_vidvp::kFormatInput) || pair == NULL)
         continue;
      if (n++ == index)
         return pair->d3d9;
   }
   return 0u;
}

inline unsigned
VpSubStreamFormatCount(void)
{
   unsigned n = 0;
   while (VpSubStreamFormatAt(n) != 0u)
      ++n;
   return n;
}

/* 这个渲染目标格式下报的子流格式项数（GETVIDEOPROCESSORRTSUBSTREAMFORMAT*）。
 * NV12 目标与 RGB 目标相同：绘制层把各层先合成到 RGB 中间表面再写两个平面，
 * 多路与平面 alpha 在 NV12 输出上同样生效。 */
inline unsigned
VpSubStreamFormatCountFor(uint32_t rt_format)
{
   (void)rt_format;
   return VpSubStreamFormatCount();
}

/* 与 DXVADDI_VIDEOPROCESSORCAPS 同字段、同次序 [SDK: um/d3dumddi.h 的 DXVADDI_VIDEOPROCESSORCAPS]。
 * 36 字节（九个 UINT），出参按字节写。 */
struct VpCaps {
   uint32_t input_pool;
   uint32_t forward_ref_samples;
   uint32_t backward_ref_samples;
   uint32_t output_format;
   uint32_t deinterlace_technology;
   uint32_t procamp_control_caps;
   uint32_t video_processor_operations;
   uint32_t noise_filter_technology;
   uint32_t detail_filter_technology;
};

/* 一台视频处理设备的回答：逐行与 bob 设备的参考帧数为 0（与 D3D11 视频处理器的
 * bob 项相同），ProcAmp 四项，九个操作位；输出格式原样回入参的目标格式（运行时
 * 按它查询这一档）。逐行设备的去隔行技术为 0，bob 设备报按行垂直拉伸。自适应
 * 设备（IEP2 可用时才有）报过去 1 帧、将来 1 帧与 0xC0；IEP2 不可用时它不在
 * 设备列表里，运行时不按这个 GUID 查能力，仍按没有参考帧回答，避免报出做不到的
 * 参考帧数。 */
inline VpCaps
VpCapsOf(unsigned device, uint32_t rt_format, bool iep2 = false)
{
   VpCaps c;

   c.input_pool = D3D9_POOL_VIDEOMEMORY;
   c.forward_ref_samples = 0u;
   c.backward_ref_samples = 0u;
   c.output_format = rt_format;
   c.deinterlace_technology =
      device == 1u ? VP_DEINTERLACE_BOBVERTICALSTRETCH : VP_DEINTERLACE_NONE;
   c.procamp_control_caps = VP_PROCAMP_CAPS;
   c.video_processor_operations = VP_OPERATIONS;
   c.noise_filter_technology = VP_NOISE_UNSUPPORTED;
   c.detail_filter_technology = VP_DETAIL_UNSUPPORTED;
   if (device == 2u && iep2) {
      c.forward_ref_samples = 1u;
      c.backward_ref_samples = 1u;
      c.deinterlace_technology = VP_DEINTERLACE_ADAPTIVE;
   }
   return c;
}

/* 写 GETVIDEOPROCESSORCAPS 的出参：九个 UINT。 */
inline void
VpWriteCaps(const VpCaps &c, void *out)
{
   uint32_t *dst = (uint32_t *)out;

   dst[0] = c.input_pool;
   dst[1] = c.forward_ref_samples;
   dst[2] = c.backward_ref_samples;
   dst[3] = c.output_format;
   dst[4] = c.deinterlace_technology;
   dst[5] = c.procamp_control_caps;
   dst[6] = c.video_processor_operations;
   dst[7] = c.noise_filter_technology;
   dst[8] = c.detail_filter_technology;
}

/* 与 DXVADDI_VALUERANGE 同字段、同次序 [SDK: um/d3dumddi.h 的 DXVADDI_VALUERANGE]：四个
 * 16.16 定点数（DXVADDI_FIXED32，低 16 位是小数、高 16 位是有符号整数
 * [SDK: um/d3dumddi.h 的 DXVADDI_FIXED32]）。16 字节。 */
struct VpValueRange {
   int32_t min_value;
   int32_t max_value;
   int32_t default_value;
   int32_t step_size;
};

/* 16.16 定点：fraction 以 1/65536 为单位。 */
constexpr int32_t
VpFixed(int whole, int fraction)
{
   return (int32_t)((int64_t)whole * 65536 + fraction);
}

/* ProcAmp 位换成 0～3 的序号；不是单个位（含 0 = NONE 与多位）时回 -1。 */
inline int
VpProcAmpIndex(uint32_t cap)
{
   switch (cap) {
   case VP_PROCAMP_BRIGHTNESS: return 0;
   case VP_PROCAMP_CONTRAST:   return 1;
   case VP_PROCAMP_HUE:        return 2;
   case VP_PROCAMP_SATURATION: return 3;
   default:                    return -1;
   }
}

/* 一个实际取值换成 16.16 定点（四舍五入）。 */
inline int32_t
VpFixedOf(float value)
{
   const float scaled = value * 65536.0f;
   return (int32_t)(scaled < 0.0f ? scaled - 0.5f : scaled + 0.5f);
}

/* 四项 ProcAmp 的范围由 D3D11 视频处理器的滤镜范围生成
 * （VideoProcessorState.h 的 GetFilterRange：ProcAmp 的序号 0～3 与滤镜序号
 * 亮度、对比度、色调、饱和度同序）：最小、最大、缺省值是整数取值乘乘数，
 * 步长是乘数，都换成 16.16 定点。现在的取值：
 *   亮度 -1.0～1.0，缺省 0，步长 0.01；
 *   对比度 0～2.0，缺省 1.0，步长 0.01；
 *   色调 -180～180，缺省 0，步长 1；
 *   饱和度 0～2.0，缺省 1.0，步长 0.01。
 * 0.01 的 16.16 表示取最近的整数 655（0.0099945）。序号越界时四个值全 0。 */
inline VpValueRange
VpProcAmpRange(unsigned index)
{
   VpValueRange r;

   r.min_value = 0;
   r.max_value = 0;
   r.default_value = 0;
   r.step_size = 0;
   if (index > 3u)
      return r;
   const d3d10umd_vidvp::FilterRange f = d3d10umd_vidvp::GetFilterRange(index);
   r.min_value = VpFixedOf((float)f.minimum * f.multiplier);
   r.max_value = VpFixedOf((float)f.maximum * f.multiplier);
   r.default_value = VpFixedOf((float)f.def * f.multiplier);
   r.step_size = VpFixedOf(f.multiplier);
   return r;
}

/* 写 GETPROCAMPRANGE 的出参：四个 16.16 定点数。 */
inline void
VpWriteRange(const VpValueRange &r, void *out)
{
   uint32_t *dst = (uint32_t *)out;

   dst[0] = (uint32_t)r.min_value;
   dst[1] = (uint32_t)r.max_value;
   dst[2] = (uint32_t)r.default_value;
   dst[3] = (uint32_t)r.step_size;
}

/* 滤镜属性：12 个序号 [SDK: um/d3dumddi.h 的 DXVADDI_FilterProperty]。前六个属降噪、后六个
 * 属细节增强，D3D11 视频处理器已在开发板通过的能力不含这两项，本驱动同样
 * 不报告，每个序号都按原因拒绝。 */
static const uint32_t VP_FILTER_SETTING_MIN = 1u;
static const uint32_t VP_FILTER_SETTING_MAX = 12u;

static const char *const VP_FILTER_SETTING_NAMES[12] = {
   "noise-luma-level", "noise-luma-threshold", "noise-luma-radius",
   "noise-chroma-level", "noise-chroma-threshold", "noise-chroma-radius",
   "detail-luma-level", "detail-luma-threshold", "detail-luma-radius",
   "detail-chroma-level", "detail-chroma-threshold", "detail-chroma-radius",
};

/* 滤镜序号换成 0～11 的表下标；越界回 -1。 */
inline int
VpFilterSettingIndex(uint32_t setting)
{
   return setting >= VP_FILTER_SETTING_MIN && setting <= VP_FILTER_SETTING_MAX
             ? (int)setting - 1
             : -1;
}

/* 滤镜序号的名字（日志行用）；越界回 "out-of-range"。 */
inline const char *
VpFilterSettingName(uint32_t setting)
{
   const int i = VpFilterSettingIndex(setting);

   return i >= 0 ? VP_FILTER_SETTING_NAMES[i] : "out-of-range";
}

/* 扩展设备三项的回答：D3D11 一侧的扩展设备同样不支持，GUID 数回一个 0；列表
 * 与能力没有可报的内容，按原因拒绝。运行时只会先查计数，查到后两项说明计数
 * 与它不一致。 */
enum VpExtensionAnswer {
   VP_EXTENSION_COUNT_ZERO,   /* GETEXTENSIONGUIDCOUNT：返回 0 项 */
   VP_EXTENSION_REJECT,       /* GETEXTENSIONGUIDS、GETEXTENSIONCAPS */
};

constexpr unsigned
VpExtensionAnswerFor(unsigned type)
{
   return type == VID_GETEXTENSIONGUIDCOUNT ? VP_EXTENSION_COUNT_ZERO
                                            : VP_EXTENSION_REJECT;
}

/* 一个视频处理类型的入参核对。接线处按结构拆包后填这几项，本函数按下面的
 * 次序取第一个不成立的：
 *   info → guid → known → format → rt-format → procamp → filter-index →
 *   filter-unsupported。
 * check_* 为假的一项不参与判定（例如 RTFORMATS 两类不看目标格式）。滤镜
 * 一项全部不报告：序号在 1～12 内时结论是 filter-unsupported，越界才是
 * filter-index。 */
struct VpInputCheck {
   bool info;           /* pInfo 非空 */
   bool guid;           /* pVideoProcGuid 非空 */
   bool known;          /* GUID 是三个设备 GUID 之一 */
   bool format_ok;      /* VideoDesc.Format 是四种输入格式之一 */
   bool check_rt;       /* 该类型核渲染目标格式 */
   bool rt_ok;          /* RenderTargetFormat 在六个 RT 格式里 */
   bool check_procamp;  /* 该类型核 ProcAmp 位 */
   bool procamp_ok;     /* ProcAmpCap 是四项之一 */
   bool check_filter;   /* 该类型核滤镜序号 */
   bool filter_ok;      /* FilterSetting 在 1～12 内 */
};

enum VpVerdict {
   VP_OK,
   VP_NO_INFO,
   VP_NO_GUID,
   VP_UNKNOWN_GUID,
   VP_BAD_FORMAT,
   VP_BAD_RT_FORMAT,
   VP_BAD_PROCAMP,
   VP_BAD_FILTER,
   VP_FILTER_UNSUPPORTED,
};

constexpr unsigned
VpInputVerdict(const VpInputCheck &c)
{
   if (!c.info)          return VP_NO_INFO;
   if (!c.guid)          return VP_NO_GUID;
   if (!c.known)         return VP_UNKNOWN_GUID;
   if (!c.format_ok)     return VP_BAD_FORMAT;
   if (c.check_rt && !c.rt_ok)             return VP_BAD_RT_FORMAT;
   if (c.check_procamp && !c.procamp_ok)   return VP_BAD_PROCAMP;
   if (c.check_filter && !c.filter_ok)     return VP_BAD_FILTER;
   if (c.check_filter)                     return VP_FILTER_UNSUPPORTED;
   return VP_OK;
}

/* 原因短词（日志行用）。 */
inline const char *
VpVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_OK:                  return "ok";
   case VP_NO_INFO:             return "no-info";
   case VP_NO_GUID:             return "no-guid";
   case VP_UNKNOWN_GUID:        return "unknown-guid";
   case VP_BAD_FORMAT:          return "format";
   case VP_BAD_RT_FORMAT:       return "rt-format";
   case VP_BAD_PROCAMP:         return "procamp";
   case VP_BAD_FILTER:          return "filter-index";
   default:                     return "filter-unsupported";
   }
}

/* 十二个类型的出参元素字节数与计数一项的长度：GUID 16、D3DDDIFORMAT 4、
 * DXVADDI_VIDEOPROCESSORCAPS 36、DXVADDI_VALUERANGE 16；计数一类是 4 字节。
 * 元素的字节数由 D3D9Adapter.cpp 对 SDK 结构 sizeof 的 static_assert 锁住。 */
enum {
   VP_ELEM_COUNT = 4,
   VP_ELEM_GUID = 16,
   VP_ELEM_FORMAT = 4,
   VP_ELEM_CAPS = 36,
   VP_ELEM_RANGE = 16,
};

/* 该类型的出参需要的字节数：计数一类是 VP_ELEM_COUNT，列表一类是行数 ×
 * 元素字节数。扩展设备的 GUIDS 与 CAPS 两类没有出参（没有扩展 GUID，按原因
 * 拒绝），返回 0。不是这十二个类型之一时返回 0。 */
constexpr uint32_t
VpOutSize(unsigned type, uint32_t count)
{
   switch (type) {
   case VID_GETVIDEOPROCESSORDEVICEGUIDCOUNT:
   case VID_GETVIDEOPROCESSORRTFORMATCOUNT:
   case VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT:
   case VID_GETEXTENSIONGUIDCOUNT:
      return VP_ELEM_COUNT;
   case VID_GETVIDEOPROCESSORDEVICEGUIDS:
      return count * VP_ELEM_GUID;
   case VID_GETVIDEOPROCESSORRTFORMATS:
   case VID_GETVIDEOPROCESSORRTSUBSTREAMFORMATS:
      return count * VP_ELEM_FORMAT;
   case VID_GETVIDEOPROCESSORCAPS:
      return VP_ELEM_CAPS;
   case VID_GETPROCAMPRANGE:
   case VID_FILTERPROPERTYRANGE:
      return VP_ELEM_RANGE;
   default:
      return 0u;
   }
}

/* ------------------------------------------------------------------ */
/* 7. DXVA-HD 六个类型的出参                                           */
/* ------------------------------------------------------------------ */

/* D3DCAPS3_DXVAHD [SDK: shared/d3d9caps.h 的 D3DCAPS3_DXVAHD]：置这一位，运行时才调
 * CreateVideoProcessor 起的七个 DXVA-HD 入口。
 * D3D9FillCaps 的 Caps3 原值是 0x3a0 去掉 LINEAR_TO_SRGB（0x80）= 0x320，
 * 加这一位后是 0x720：与置位之前只差这一位。本头不引 windows.h，值按数值写；
 * D3D9Adapter.cpp 用 static_assert 对齐 SDK。 */
static const unsigned VID_CAPS3_DXVAHD = 0x00000400u;

inline unsigned
VideoCaps3WithDxvaHd(unsigned caps3)
{
   return caps3 | VID_CAPS3_DXVAHD;
}

/* DXVAHDDDI_DEVICE_CAPS [SDK: um/d3dumddi.h 的 DXVAHDDDI_DEVICE_CAPS]。报与 D3D11 视频处理器
 * 同一组三位：RGB 范围换算、YCbCr 矩阵换算、标称范围换算（绘制层的颜色矩阵
 * 按输入与输出的矩阵与范围取系数，见 video-processor/design.md）。线性空间与
 * xvYCC 不报：11.1 版颜色空间没有这两项，绘制层不做。 */
static const uint32_t HD_DEVICE_RGB_RANGE = 0x0004u;
static const uint32_t HD_DEVICE_YCBCR_MATRIX = 0x0008u;
static const uint32_t HD_DEVICE_NOMINAL_RANGE = 0x0010u;
static const uint32_t HD_DEVICE_CAPS =
   HD_DEVICE_RGB_RANGE | HD_DEVICE_YCBCR_MATRIX | HD_DEVICE_NOMINAL_RANGE;

/* DXVAHDDDI_FEATURE_CAPS [SDK: um/d3dumddi.h 的 DXVAHDDDI_FEATURE_CAPS]。alpha 填充的四种模式
 * （不透明、取背景 alpha、取目标 alpha、取某一路流的 alpha）与旋转，与 D3D11
 * 视频处理器报的 alpha 填充、流 alpha、旋转同一组能力（镜像在 DXVA-HD 的枚举
 * 里没有对应位）。收缩、亮度键、调色板不报：设状态的入口据此拒绝启用的收缩与
 * 亮度键、有不透明以外项的调色板，不报 alpha 填充时只收不透明一种模式
 * （D3D9VideoState.h 的 Hd*VerdictOf）。 */
static const uint32_t HD_FEATURE_ALPHA_FILL = 0x0001u;
static const uint32_t HD_FEATURE_CONSTRICTION = 0x0002u;
static const uint32_t HD_FEATURE_LUMA_KEY = 0x0004u;
static const uint32_t HD_FEATURE_ALPHA_PALETTE = 0x0008u;
static const uint32_t HD_FEATURE_ROTATION = 0x0010u;
static const uint32_t HD_FEATURE_CAPS =
   HD_FEATURE_ALPHA_FILL | HD_FEATURE_ROTATION;

/* DXVAHDDDI_FILTER_CAPS [SDK: um/d3dumddi.h 的 DXVAHDDDI_FILTER_CAPS]：只报 ProcAmp 四项，
 * 与视频处理能力里的 ProcAmp 位同四个值（0x000F）。降噪、边缘增强与变形缩放
 * 不报：绘制层没有这三种处理。 */
static const uint32_t HD_FILTER_CAPS = 0x0000000fu;

/* DXVAHDDDI_INPUT_FORMAT_CAPS [SDK: um/d3dumddi.h 的 DXVAHDDDI_INPUT_FORMAT_CAPS]：不报。RGB 输入的
 * 隔行、ProcAmp、亮度键与调色板四项都没有实现（RGB 只作子流，按逐行样本画）。 */
static const uint32_t HD_INPUT_FORMAT_CAPS = 0x00000000u;

/* DXVAHDDDI_PROCESSOR_CAPS [SDK: um/d3dumddi.h 的 DXVAHDDDI_PROCESSOR_CAPS]：逐行处理器不做去
 * 隔行（0），bob 处理器报按行垂直拉伸（0x2），自适应处理器报 bob、自适应与运动
 * 补偿三项（0xE：参考帧不够时用 bob，逐像素自适应，按运动矢量做运动补偿），与
 * 视频处理能力的去隔行技术同一组取值。逆电视电影与帧率转换都不报。 */
static const uint32_t HD_PROC_DEINTERLACE_NONE = 0x0000u;
static const uint32_t HD_PROC_DEINTERLACE_BOB = 0x0002u;
static const uint32_t HD_PROC_DEINTERLACE_ADAPTIVE = 0x000Eu;

/* DXVA-HD 的输入与输出格式由同一张配对表与 D3D11 的格式表生成：
 *   输入：D3D11 输入表里的四种视频格式（主流，按 NV12、P010、YUY2、AYUV 的
 *         次序），再加配对表里 presentable 的 RGB（A8R8G8B8、X8R8G8B8）；
 *   输出：D3D11 输出表的六种（A8R8G8B8、X8R8G8B8、A8B8G8R8、A2B10G10R10、
 *         A16B16G16R16F、NV12，次序按配对表），与 DXVA2 视频处理的渲染目标格式
 *         （VpRtFormatAt）同一组：绘制层对这六种同一做法（NV12 输出经 RGB 中间
 *         表面写两个平面）。
 * 输入的 RGB 只取 D3D9 的后备缓冲能收的两档（presentable）。 */
static const uint32_t HD_VIDEO_ORDER[] = { FMT_NV12, FMT_P010, FMT_YUY2, FMT_AYUV };

inline uint32_t
HdInputFormatAt(unsigned index)
{
   unsigned n = 0;
   for (unsigned i = 0; i < 4u; ++i) {
      const uint32_t dxgi = VpDxgiOfD3d9(HD_VIDEO_ORDER[i]);
      if (!(d3d10umd_vidvp::FormatSupportBits(dxgi) & d3d10umd_vidvp::kFormatInput))
         continue;
      if (n++ == index)
         return HD_VIDEO_ORDER[i];
   }
   for (unsigned i = 0; i < VP_FORMAT_PAIR_COUNT; ++i) {
      const VpFormatPair &pair = VP_FORMAT_PAIRS[i];
      if (!pair.presentable ||
          !(d3d10umd_vidvp::FormatSupportBits(pair.dxgi) & d3d10umd_vidvp::kFormatInput))
         continue;
      if (n++ == index)
         return pair.d3d9;
   }
   return 0u;
}

inline unsigned
HdInputFormatCount(void)
{
   unsigned n = 0;
   while (HdInputFormatAt(n) != 0u)
      ++n;
   return n;
}

/* 第 index 个输出格式；越界返回 0。与渲染目标格式同一张表。 */
inline uint32_t
HdOutputFormatAt(unsigned index)
{
   return VpRtFormatAt(index);
}

inline unsigned
HdOutputFormatCount(void)
{
   unsigned n = 0;
   while (HdOutputFormatAt(n) != 0u)
      ++n;
   return n;
}

/* 写 37、38 两类的一项：一个 D3DDDIFORMAT（4 字节）
 * [SDK: um/d3dumddi.h 的 D3DDDIFORMAT]。 */
inline void
HdWriteFormat(uint32_t format, void *out)
{
   *(uint32_t *)out = format;
}

/* 视频处理器：第 0 个逐行、第 1 个 bob，IEP2 可用时多一个第 2 个自适应去隔行。
 * GUID 取视频处理设备同一组（DXVAHDDDI_VPCAPS 的 VPGuid 由驱动自定，运行时原样
 * 传返回 CreateVideoProcessor 与 GETVPCUSTOMRATES）。 */
static const unsigned HD_PROCESSOR_COUNT = 2;
static const unsigned HD_PROCESSOR_COUNT_MAX = 3;

/* 这一台适配器上处理器的项数：IEP2 可用时三个，否则两个（与起点逐字段相同）。 */
inline unsigned
HdProcessorCount(bool iep2 = false)
{
   return iep2 ? (unsigned)HD_PROCESSOR_COUNT_MAX : (unsigned)HD_PROCESSOR_COUNT;
}

/* 最多 8 路输入流（主流加 7 个子流）与 8 项流状态，与 D3D11 视频处理器的
 * kMaxStreams 同值。 */
static const uint32_t HD_MAX_INPUT_STREAMS = 8u;
static const uint32_t HD_MAX_STREAM_STATES = 8u;

/* 与 DXVAHDDDI_VPDEVCAPS 同字段、同次序 [SDK: um/d3dumddi.h 的 DXVAHDDDI_VPDEVCAPS]：
 * 十一个 UINT，44 字节。 */
struct HdDeviceCaps {
   uint32_t reserved;
   uint32_t device_caps;
   uint32_t feature_caps;
   uint32_t filter_caps;
   uint32_t input_format_caps;
   uint32_t input_pool;
   uint32_t output_format_count;
   uint32_t input_format_count;
   uint32_t video_processor_count;
   uint32_t max_input_streams;
   uint32_t max_stream_states;
};

/* 设备能力的回答：三个换算位、alpha 填充与旋转、四个滤镜；输入格式的额外
 * 能力不报；输入样本在显存池里建（与视频处理能力同一个 Pool）；处理器计数按
 * IEP2 可用与否取 3 或 2；8 路输入、8 项流状态。Reserved 恒 0。 */
inline HdDeviceCaps
HdDeviceCapsOf(bool iep2 = false)
{
   HdDeviceCaps c;

   c.reserved = 0u;
   c.device_caps = HD_DEVICE_CAPS;
   c.feature_caps = HD_FEATURE_CAPS;
   c.filter_caps = HD_FILTER_CAPS;
   c.input_format_caps = HD_INPUT_FORMAT_CAPS;
   c.input_pool = D3D9_POOL_VIDEOMEMORY;
   c.output_format_count = HdOutputFormatCount();
   c.input_format_count = HdInputFormatCount();
   c.video_processor_count = HdProcessorCount(iep2);
   c.max_input_streams = HD_MAX_INPUT_STREAMS;
   c.max_stream_states = HD_MAX_STREAM_STATES;
   return c;
}

/* 写 GETVPDEVCAPS 的出参：十一个 UINT。 */
inline void
HdWriteDeviceCaps(const HdDeviceCaps &c, void *out)
{
   uint32_t *dst = (uint32_t *)out;

   dst[0] = c.reserved;
   dst[1] = c.device_caps;
   dst[2] = c.feature_caps;
   dst[3] = c.filter_caps;
   dst[4] = c.input_format_caps;
   dst[5] = c.input_pool;
   dst[6] = c.output_format_count;
   dst[7] = c.input_format_count;
   dst[8] = c.video_processor_count;
   dst[9] = c.max_input_streams;
   dst[10] = c.max_stream_states;
}

/* 与 DXVAHDDDI_VPCAPS 同字段、同次序 [SDK: um/d3dumddi.h 的 DXVAHDDDI_VPCAPS]：GUID 16
 * 字节加五个 UINT，36 字节。逐行与 bob 处理器的过去帧与将来帧数为 0（绘制不用
 * 参考帧），逆电视电影为 0，自定帧率为 0（不报自定帧率）。自适应处理器（IEP2
 * 可用时才有）过去 1、将来 1、ProcessorCaps 0xE。 */
struct HdVpCaps {
   uint8_t  guid[16];
   uint32_t past_frames;
   uint32_t future_frames;
   uint32_t processor_caps;
   uint32_t itelecine_caps;
   uint32_t custom_rate_count;
};

/* 第 index 个处理器的能力（0 逐行、1 bob、2 自适应）；越界时 GUID 全 0、其余
 * 为 0。IEP2 不可用时只有两个，index 2 就是越界。 */
inline HdVpCaps
HdVpCapsOf(unsigned index, bool iep2 = false)
{
   HdVpCaps c;

   for (unsigned i = 0; i < 16; ++i)
      c.guid[i] = 0u;
   c.past_frames = 0u;
   c.future_frames = 0u;
   c.processor_caps = HD_PROC_DEINTERLACE_NONE;
   c.itelecine_caps = 0u;
   c.custom_rate_count = 0u;
   if (index < HdProcessorCount(iep2)) {
      const uint8_t *guid = VpDeviceGuidAt(index);

      for (unsigned i = 0; i < 16; ++i)
         c.guid[i] = guid[i];
      if (index == 1u)
         c.processor_caps = HD_PROC_DEINTERLACE_BOB;
      if (index == 2u) {
         c.past_frames = 1u;
         c.future_frames = 1u;
         c.processor_caps = HD_PROC_DEINTERLACE_ADAPTIVE;
      }
   }
   return c;
}

/* 已建 DXVA-HD 处理器（guid_index 0 逐行、1 bob、2 自适应）的 ProcessorCaps：
 * 绘制入口按已建处理器的序号查能力（例如 VideoProcessBltHD 判定 DeinterlaceBeyondCaps），
 * 不受枚举期 iep2 默认值 false 截断，避免自适应处理器退返回 bob 时被当成逐行处理器
 * （ProcessorCaps=0）误记 NOT-APPLIED。越界序号仍返回 0。 */
inline uint32_t
HdProcessorCapsOf(unsigned guid_index)
{
   return HdVpCapsOf(guid_index, true).processor_caps;
}

/* 写 GETVPCAPS 的一项：GUID 16 字节，其后五个 UINT。 */
inline void
HdWriteVpCaps(const HdVpCaps &c, void *out)
{
   uint8_t *dst = (uint8_t *)out;

   for (unsigned i = 0; i < 16; ++i)
      dst[i] = c.guid[i];
   uint32_t *words = (uint32_t *)(dst + 16);
   words[0] = c.past_frames;
   words[1] = c.future_frames;
   words[2] = c.processor_caps;
   words[3] = c.itelecine_caps;
   words[4] = c.custom_rate_count;
}

/* 与 DXVAHDDDI_FILTER_RANGE_DATA 同字段、同次序 [SDK: um/d3dumddi.h 的 DXVAHDDDI_FILTER_RANGE_DATA]：
 * 三个 INT 加一个 FLOAT，16 字节。乘数按 FLOAT 的位型写（1/128 是 0x3c000000、
 * 1.0 是 0x3f800000）。DDI 文档要求乘数能按 2 的幂分数精确表示，并举 0.1 为
 * 不可的例子，乘数因此不取
 * 0.01。 */
struct HdFilterRange {
   int32_t  minimum;
   int32_t  maximum;
   int32_t  default_value;
   uint32_t multiplier_bits;
};

static const uint32_t HD_MULT_1_128 = 0x3c000000u;  /* 1/128 = 0.0078125f */
static const uint32_t HD_MULT_1 = 0x3f800000u;      /* 1.0f */

/* DXVAHDDDI_FILTER 的七个序号 [SDK: um/d3dumddi.h 的 DXVAHDDDI_FILTER]。前四个是
 * ProcAmp（报），后三个是降噪、边缘增强与变形缩放（不报）。 */
static const uint32_t HD_FILTER_BRIGHTNESS = 0u;
static const uint32_t HD_FILTER_CONTRAST = 1u;
static const uint32_t HD_FILTER_HUE = 2u;
static const uint32_t HD_FILTER_SATURATION = 3u;
static const uint32_t HD_FILTER_COUNT = 7u;

static const char *const HD_FILTER_NAMES[7] = {
   "brightness", "contrast", "hue", "saturation",
   "noise-reduction", "edge-enhancement", "anamorphic-scaling",
};

/* 滤镜序号的名字（日志行用）；越界回 "out-of-range"。 */
inline const char *
HdFilterName(uint32_t filter)
{
   return filter < HD_FILTER_COUNT ? HD_FILTER_NAMES[filter] : "out-of-range";
}

/* 一个实际取值按乘数换成整数级数（四舍五入）。 */
inline int32_t
HdLevelOf(float value, float multiplier)
{
   const float level = value / multiplier;
   return (int32_t)(level < 0.0f ? level - 0.5f : level + 0.5f);
}

/* 四个 ProcAmp 滤镜的范围由 D3D11 视频处理器的滤镜范围生成
 * （VideoProcessorState.h 的 GetFilterRange，DXVA-HD 的滤镜序号 0～3 与它同序）：
 * 实际取值相同，乘数换成能精确表示的二进制分数 [参考: windows-driver-docs-pr/
 * display/dxva-hd-ddi-programming-considerations.md:36]——D3D11 一侧的乘数是 1
 * 时照用 1，否则用 1/128；级数 = 实际取值 / 乘数。现在的取值：
 *   亮度 -128～128，缺省 0，乘数 1/128；
 *   对比度 0～256，缺省 128，乘数 1/128；
 *   色调 -180～180，缺省 0，乘数 1；
 *   饱和度 0～256，缺省 128，乘数 1/128。
 * 程序设的级数在交给绘制层时按两边的乘数换算（D3D9VideoState.h 的
 * HdFilterLevelToDraw）。序号越界或属于不报的三种滤镜时四个值全 0。 */
inline HdFilterRange
HdFilterRangeOf(uint32_t filter)
{
   HdFilterRange r;

   r.minimum = 0;
   r.maximum = 0;
   r.default_value = 0;
   r.multiplier_bits = 0u;
   if (filter > HD_FILTER_SATURATION)
      return r;
   const d3d10umd_vidvp::FilterRange f = d3d10umd_vidvp::GetFilterRange(filter);
   const bool unit = f.multiplier == 1.0f;
   const float hd_mult = unit ? 1.0f : 1.0f / 128.0f;
   r.minimum = HdLevelOf((float)f.minimum * f.multiplier, hd_mult);
   r.maximum = HdLevelOf((float)f.maximum * f.multiplier, hd_mult);
   r.default_value = HdLevelOf((float)f.def * f.multiplier, hd_mult);
   r.multiplier_bits = unit ? HD_MULT_1 : HD_MULT_1_128;
   return r;
}

/* 写 GETVPFILTERRANGE 的出参：三个 INT 加乘数的位型。 */
inline void
HdWriteFilterRange(const HdFilterRange &r, void *out)
{
   uint32_t *dst = (uint32_t *)out;

   dst[0] = (uint32_t)r.minimum;
   dst[1] = (uint32_t)r.maximum;
   dst[2] = (uint32_t)r.default_value;
   dst[3] = r.multiplier_bits;
}

/* 滤镜序号的核对结果（GETVPFILTERRANGE）：FilterCaps 报了的滤镜（第 n 个滤镜对应
 * 第 n 位）回范围；七个之内不报的按不支持、七个以外按序号越界，两者都回
 * E_INVALIDARG："The Filter parameter is invalid or the device does not support
 * the specified filter." [网页: https://learn.microsoft.com/en-us/windows/win32/
 * api/dxvahd/nf-dxvahd-idxvahd_device-getvideoprocessorfilterrange]。 */
enum HdFilterVerdict {
   HD_FILTER_OK,
   HD_FILTER_INDEX,
   HD_FILTER_UNSUPPORTED,
};

constexpr unsigned
HdFilterVerdictOf(uint32_t filter)
{
   if (filter >= HD_FILTER_COUNT)
      return HD_FILTER_INDEX;
   return (HD_FILTER_CAPS >> filter) & 1u ? HD_FILTER_OK : HD_FILTER_UNSUPPORTED;
}

/* 原因短词（日志行用）。 */
inline const char *
HdFilterVerdictName(unsigned verdict)
{
   switch (verdict) {
   case HD_FILTER_OK:          return "ok";
   case HD_FILTER_INDEX:       return "filter-index";
   default:                    return "filter-unsupported";
   }
}

/* 六个类型的出参元素字节数：D3DDDIFORMAT 4、DXVAHDDDI_VPDEVCAPS 44、
 * DXVAHDDDI_VPCAPS 36、DXVAHDDDI_CUSTOM_RATE_DATA 20（两个 UINT 的帧率加三个
 * UINT）、DXVAHDDDI_FILTER_RANGE_DATA 16。元素的字节数由 D3D9Adapter.cpp 对
 * SDK 结构 sizeof 的 static_assert 锁住。 */
enum {
   HD_ELEM_FORMAT = 4,
   HD_ELEM_DEVICE_CAPS = 44,
   HD_ELEM_VP_CAPS = 36,
   HD_ELEM_CUSTOM_RATE = 20,
   HD_ELEM_FILTER_RANGE = 16,
};

/* 该类型的项数：36 与 41 各一项，37、38、39 取 36 回答的三个计数，40 取该
 * 处理器的自定帧率数（处理器都是 0）。不是这六个类型之一时返回 0。 */
constexpr uint32_t
HdItemCount(unsigned type, bool iep2 = false)
{
   switch (type) {
   case VID_DXVAHD_GETVPDEVCAPS:      return 1u;
   case VID_DXVAHD_GETVPOUTPUTFORMATS: return HdOutputFormatCount();
   case VID_DXVAHD_GETVPINPUTFORMATS:  return HdInputFormatCount();
   case VID_DXVAHD_GETVPCAPS:
      return iep2 ? (uint32_t)HD_PROCESSOR_COUNT_MAX
                  : (uint32_t)HD_PROCESSOR_COUNT;
   case VID_DXVAHD_GETVPCUSTOMRATES:   return 0u;
   case VID_DXVAHD_GETVPFILTERRANGE:   return 1u;
   default:                            return 0u;
   }
}

/* 该类型的出参需要的字节数：36 与 41 是结构的大小，37～39 是项数 × 元素
 * 字节数，40 是 0 项（自定帧率为 0，不写出参）。不是这六个类型之一时返回 0。 */
constexpr uint32_t
HdOutSize(unsigned type, uint32_t count)
{
   switch (type) {
   case VID_DXVAHD_GETVPDEVCAPS:
      return HD_ELEM_DEVICE_CAPS;
   case VID_DXVAHD_GETVPOUTPUTFORMATS:
   case VID_DXVAHD_GETVPINPUTFORMATS:
      return count * HD_ELEM_FORMAT;
   case VID_DXVAHD_GETVPCAPS:
      return count * HD_ELEM_VP_CAPS;
   case VID_DXVAHD_GETVPCUSTOMRATES:
      return count * HD_ELEM_CUSTOM_RATE;
   case VID_DXVAHD_GETVPFILTERRANGE:
      return HD_ELEM_FILTER_RANGE;
   default:
      return 0u;
   }
}

/* ------------------------------------------------------------------ */
/* 8. 两个专利开关的 D3DKMT 读数换算                                    */
/* ------------------------------------------------------------------ */

/* D3D9 一侧读适配器键的两个专利开关（VideoDecodeH264、VideoDecodeHevc）走内核
 * 的适配器键查询：D3D9 在 WDDM1_3 档编，D3DDDI_ADAPTERCALLBACKS 里没有
 * pfnQueryAdapterInfoCb2（那个成员随 WDDM2_4 档编进来），同一件事只能调
 * D3DKMTQueryAdapterInfo（KMTQAITYPE_QUERYREGISTRY，私有数据是
 * D3DDDI_QUERYREGISTRY_INFO），返回值是 NTSTATUS 不是 HRESULT。回执结构与状态
 * 取值 [SDK: shared/d3dukmdt.h 的 D3DDDI_QUERYREGISTRY_INFO]：QueryType 填
 * D3DDDI_QUERYREGISTRY_ADAPTERKEY（1），Status 是出参（0 成功、1 缓冲不够、
 * 2 失败，3 起是 SDK 之外的取值）。
 *
 * 解析（UmdPolicy.h 的 ParseAdapterRegistrySwitch）的输入是"回调的 HRESULT +
 * 回执"，对最高位为 1 的 HRESULT 只特判 0x88760873（D3D11 一侧运行时回调的
 * D3DDDIERR_INVALIDHANDLE [SDK: um/d3dumddi.h 的 D3DDDIERR_INVALIDHANDLE]），其余一律归调用失败——
 * D3DKMT 的失败码直接填进去时，键里没有值（0xC0000034）与类型不符（0xC000000D）
 * 也成了 call-failed，汇总行不再写 missing。本函数按下面的次序把 D3DKMT 的结果
 * 换成 RegSwitchRead：
 *   1. nt == 0：调用成功，cb_hr 记 0，回执照抄，交 ParseAdapterRegistrySwitch
 *      按 Status 判（与 D3D11 一侧同一份解析）。
 *   2. nt == 0xC0000034（STATUS_OBJECT_NAME_NOT_FOUND）：键里没有这个值，why
 *      = NOT_FOUND，汇总行 missing。开发板实测：适配器键里没有
 *      VideoDecodeH264 时 KMTQAITYPE_QUERYREGISTRY 回这个码（vkregprobe 读到
 *      nt=0xC0000034、status=SUCCESS(0)、output_size=0，REG_SZ 与
 *      REG_MULTI_SZ 两种请求相同）。
 *   3. nt == 0xC000000D（STATUS_INVALID_PARAMETER）：值的类型与请求的
 *      REG_DWORD 不符，why = NOT_DWORD，汇总行 wrong-type。电脑实测：按
 *      REG_MULTI_SZ 查一个 REG_SZ 值回这个码；开发板实测：值是 REG_DWORD、
 *      按字符串类型查时 vkregprobe 读到的码。
 *   4. 其余非 0 的 nt：调用本身失败，why = CALL_FAILED，hr 带原值。最高位为 1
 *      的失败与告警码都在此列；最高位为 0 的成功级码 D3DKMTQueryAdapterInfo
 *      不会随失败回 [推断]，防御起见同列。
 * 第 2、3、4 条直接构造 RegSwitchRead（state 记 0 = REG_SWITCH_UNSET，size、
 * dword、status 带回执原值，hr 带 nt 原值），不经 ParseAdapterRegistrySwitch：
 * 那份解析判不出这两条 NTSTATUS。 */
inline d3d10umd_policy::RegSwitchRead
RegSwitchReadFromKmt(long nt, unsigned status, unsigned size, unsigned dword)
{
   if (nt == 0) {
      d3d10umd_policy::RegSwitchQuery q = {};

      q.query_type = d3d10umd_policy::QUERY_REG_TYPE_ADAPTERKEY;
      q.adapter_query_type = d3d10umd_policy::QUERY_ADAPTER_TYPE_REGISTRY;
      q.cb_present = true;   /* 查询已发出，成败看 nt 与回执 */
      q.after_open = true;   /* 这条读发生在打开适配器返回之后 */
      q.cb_hr = 0;
      q.status = status;
      q.size = size;
      q.dword = dword;
      return d3d10umd_policy::ParseAdapterRegistrySwitch(q);
   }

   d3d10umd_policy::RegSwitchRead r = {};

   r.size = size;
   r.dword = dword;
   r.status = status;
   r.hr = (unsigned)nt;
   if (nt == (long)0xC0000034L)
      r.why = d3d10umd_policy::REG_SWITCH_WHY_NOT_FOUND;
   else if (nt == (long)0xC000000DL)
      r.why = d3d10umd_policy::REG_SWITCH_WHY_NOT_DWORD;
   else
      r.why = d3d10umd_policy::REG_SWITCH_WHY_CALL_FAILED;
   return r;
}

} /* namespace d3d10umd_d9vcaps */

#endif /* D3D10UMD_D3D9_VIDEO_CAPS_H */
