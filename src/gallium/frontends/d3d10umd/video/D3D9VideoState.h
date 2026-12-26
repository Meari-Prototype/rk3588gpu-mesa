/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9VideoState.h --
 *    D3D9 视频格式资源（NV12、P010、YUY2、AYUV）的纯逻辑：用途到对齐高度的
 *    换算、建资源形态与子资源集合的核对、布局与平面换算（全部经
 *    VideoFormatLayout.h 的 vfmtComputeLayout 与 VideoFormat.h 的
 *    vfmtPlaneExtent、vfmtGetMapInfo 取，不另写公式）、共享私有数据与 D3D9
 *    格式值的互换。
 *
 *    布局公式只有 VideoFormatLayout.h 一处（两平面与紧凑区的公式与内核共用
 *    主仓库 driver/rk_yuv420_layout.h）：本头把 D3D9 的格式值、资源标志与子资源
 *    数换成它的入参（VfmtInfo、宽、Height、层数、是否解码绑定），出参原样交给
 *    建资源的文件。D3D11 一侧的视频格式资源（VideoResource.cpp）调同一个函数，
 *    两侧同尺寸资源的行距、色度偏移、层距与分配大小因此逐值相同。
 *
 *    三种用途决定对齐高度（VideoFormatLayout.h 的 vfmtComputeLayout 的 is_decoder）：
 *      · 解码目标（D3DDDI_RESOURCEFLAGS.DecodeRenderTarget）：按 align(Height, 64)
 *        排，P010 另带紧凑区；只收 NV12 与 P010。
 *      · 视频处理的渲染目标（VideoProcessRenderTarget）与离屏表面、纹理：按
 *        Height 排（is_decoder 为假）。
 *
 *    解码一侧的入参核对也在本头：建解码设备时的配置逐项比较与五类拒绝、一帧
 *    的三个入口（BeginFrame、Execute、EndFrame）的核对、解码目标的核对。
 *    D3D9VideoDecode.cpp 按它写原因，日志与返回码在那里。
 *
 *    解码执行的纯逻辑也在这里：缓冲类型换算（D3DDDIFMT 150～158 → DXVA 1～9）、
 *    一条缓冲描述的类型与越界核对、逐条受理（DecodeExecuteAcceptOf，与 D3D11
 *    一侧提交缓冲时逐条做的判定相同；一帧的缓冲集合在结束帧判）、落点容量、
 *    描述内容拷进本帧副本（四种格式
 *    同一入口 DecodeStoreBuffer），以及一帧的库输入（表面号表、布局项与按片表
 *    改排的码流）。缓冲集合的规则、落点容量的算式、表面号表与码流改排直接用
 *    D3D11 一侧 VideoDecoderState.h 的同一组纯函数，不另写一份；单测把同一份
 *    向量分别走两侧并逐字节比较。
 *
 *    HEVC、VP9、AV1 与 VDPU121 六种旧格式的分流也在这里：编码格式归成五类
 *    （DecodeFamilyOfCodec；旧格式一族，族内按 Codec 另分），每类的缓冲集合
 *    规则、落点容量与结束帧的复核取 D3D11 一侧的同一组纯函数
 *    （VideoHevcState.h、VideoVp9State.h 的 HevcBufferSetRule、
 *    HevcSubmitBufferCapacity、HevcFrameBufferCheck、CheckVp9FrameBuffers；
 *    VideoAv1State.h 的 Av1BufferSetRule、CheckAv1FrameBuffers；
 *    VideoLegacyState.h 的 LegacyBufferSetRule），由公共层各格式的结束帧
 *    （src/rockchip/vcore/vcore_decode_<格式>.cpp）调用。
 *
 *    锁与压缩缓冲的纯逻辑也在本头：Lock 走哪条路（直接映射还是经暂存复制）、
 *    暂存的形态、Unlock 时要不要复制回去、压缩缓冲的九种格式与字节数，全部是
 *    只依赖入参的判定，D3D9VideoResource.cpp 按它取指针与做复制。
 *
 *    同步与出错的判定也在本头：3D 读取解码表面之前与 Lock 之前要不要等、等哪个
 *    值（CPU 等到作业完成或设备丢失，不设上限），以及一次视频提交之后要不要写
 *    原因、要不要按设备丢失上报
 *    （VideoSyncBefore3DRead、VideoSyncBeforeCpuLock、VideoSubmitReportOf）。
 *    判定只依赖表面记的栅栏值、栅栏已完成值与设备状态；挂等待与上报在
 *    D3D9VideoDecode.cpp。
 *
 *    视频处理的入参核对与参数换算也在本头末尾：建视频处理设备的四类核对、设渲染
 *    目标的六类核对、一次 VideoProcessBlt 的七类核对、每个子流的四类核对，以及
 *    扩展格式到 11.1 版颜色空间字、ProcAmp 的 16.16 定点到滤镜整数取值、alpha 的
 *    定点到浮点。隔行样本的场序与按场取行也在这里：逐行设备拒绝隔行样本，bob 设备
 *    按样本的时刻选一场，场号与取行交给绘制层的同一份纯逻辑
 *    （VideoProcessorState.h 的 ResolveDeinterlace、BobRowsAt）。自适应设备要的
 *    当前帧、上一帧与下一帧三张输入也在这里选（D3D9PickRefSamples）：主流样本按
 *    时间次序排在数组前部，过去与将来帧各取当前帧的前后一个。绘制层的处理状态
 *    与几何换算直接用 VideoProcessorState.h 的同一份纯逻辑，
 *    D3D9VideoProcess.cpp 只按本头的结论写原因与填状态。
 *
 *    DXVA-HD 的状态核对在本头最后：blt 状态七类与流状态十九类的归类、每个状态
 *    的字段核对（矩形、背景色、两个颜色空间字、alpha 填充、收缩、帧格式、输出
 *    速率、平面 alpha、调色板、亮度键、像素宽高比、旋转、七个滤镜），以及入口
 *    只许回的三种返回码。D3D9VideoProcess.cpp 按它写原因与存状态。核对之后是
 *    状态到绘制层处理状态的换算（HdOutputStateOf、HdStreamStateOf）：blt 状态
 *    换成 OutputState，一路流状态换成 StreamState，与 DXVA2 一侧同一组参数算出
 *    同一份处理状态。
 *
 *    格式值与资源标志按 D3D9VideoCaps.h 的写法写常数并注明出处，
 *    D3D9VideoResource.cpp 用 static_assert 对齐 SDK 头。本头不直接引 windows.h；
 *    VideoDecoderState.h 经 dxva.h 用到它的基本类型，包含本头之前先有
 *    <windows.h>（驱动侧经 State.h，单测先包含 windows.h）。
 * 文档：VID-D9V-DEC
 */

#ifndef D3D10UMD_D3D9_VIDEO_STATE_H
#define D3D10UMD_D3D9_VIDEO_STATE_H

#include <stdint.h>
#include <stddef.h>

#include "VideoFormat.h"
#include "VideoFormatLayout.h"
#include "D3D9VideoCaps.h"
/* 锁标志位（ReadOnly、WriteOnly、NotifyOnly）与 Lock 走哪条路的判定用同一组位值。 */
#include "D3D9Lock.h"
/* 设备状态（DEVICE_OK / LOST / REMOVED）：同步与出错的判定按状态门取不同的
 * 处置，等待计划里带上它。这个头只依赖 stdint/stdio/string，不引 WDK 头。 */
#include "D3D9Lost.h"
/* 共享私有数据的阈值与魔数：与呈现用表面的打开校验同一份常量（D3D9Alloc.h
 * 也是纯逻辑头，不引 WDK 头与 windows.h）。 */
#include "D3D9Alloc.h"
/* 解码执行的缓冲集合核对与表面号表直接用 D3D11 一侧的纯逻辑（VideoDecoderState.h
 * 的 H264BufferSetRule 与 CheckFrameBuffersFor、SurfaceUpdateCurrent、BuildLibrarySurfaces、
 * BuildLibraryLayout、PackSliceData），不另写一份。它经 dxva.h 用到 <windows.h>
 * 的基本类型，包含本头之前先有 <windows.h>（驱动侧经 State.h，单测先包含
 * windows.h）。 */
#include "VideoDecoderState.h"
/* HEVC 与 VP9 的缓冲集合规则、落点容量与结束帧的复核取 D3D11 一侧的纯逻辑
 * （VideoHevcState.h、VideoVp9State.h 各自的规则构造与复核函数）。这两个头要
 * 引寄存器库的公开头，只在有寄存器库的档里有（软件档建不起这三种以外的解码
 * 块，见 DecodeSubmitCapacityOf 的说明）。 */
#ifdef D3D10UMD_HAVE_VCODEC
#include "VideoHevcState.h"
#include "VideoVp9State.h"
/* AV1 的缓冲集合规则、每帧的取舍、CDF 的源与在途作业、组库输入
 * （PrepareAv1Build）与 D3D11 一侧同一份。 */
#include "VideoAv1State.h"
/* VDPU121 六种旧格式的缓冲规则（旧格式一族的落点容量按它的图像参数、量化
 * 矩阵与片单元大小，DecodeSubmitCapacityForCodec 取）。 */
#include "VideoLegacyState.h"
#endif
/* 编码格式的枚举与片数上限（Codec、SliceControlCap、HevcSliceControlCap）。 */
#include "VideoCaps.h"
/* 视频处理的纯逻辑（VideoProcessorState.h）：颜色空间字的位布局与拼装、滤镜的
 * 范围与乘数、帧格式与矩形、alpha 的换算。视频处理的入参核对与参数换算在本头
 * 末尾，绘制层与 D3D11 一侧共用这一份纯逻辑。 */
#include "VideoProcessorState.h"

namespace d3d10umd_d9vstate {

/* 四种视频格式的 D3DDDIFORMAT 值（FOURCC），与 D3D9VideoCaps.h 的四个常量
 * 同值：本头与 D3D9Private.h 的 D3D9_FMT_* 三处由 D3D9VideoResource.cpp 的
 * static_assert 与 D3D9Adapter.cpp 已有的断言一起锁住。 */
static constexpr uint32_t FMT_NV12 = d3d10umd_d9vcaps::FMT_NV12;
static constexpr uint32_t FMT_P010 = d3d10umd_d9vcaps::FMT_P010;
static constexpr uint32_t FMT_YUY2 = d3d10umd_d9vcaps::FMT_YUY2;
static constexpr uint32_t FMT_AYUV = d3d10umd_d9vcaps::FMT_AYUV;

/* D3D10_DDI_BIND_DECODER 的位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_BIND_DECODER]，与
 * UmdPolicy.h 的 DDI_BIND_DECODER 同值；共享私有数据 RKG_SURF_PRIV.BindFlags
 * 里装的就是这一组位，打开方按它认出解码目标。 */
static const uint32_t BIND_DECODER = 0x00000200u;

/* 资源标志 DecodeRenderTarget、VideoProcessRenderTarget [SDK:
 * shared/d3dukmdt.h 的 D3DDDI_RESOURCEFLAGS] 不在这里取位值：形态里的两个布尔
 * 由建资源的入口从 D3DDDI_RESOURCEFLAGS 的对应项填，本头只按布尔换算用途。 */

/* ---------------------------------------------------------------- */
/* 用途                                                             */
/* ---------------------------------------------------------------- */

enum VideoPurpose {
   VP_OFFSCREEN = 0,     /* 离屏表面与纹理 */
   VP_VIDEO_PROCESS,     /* 视频处理的渲染目标 */
   VP_DECODE,            /* 解码目标 */
   VP_PURPOSE_COUNT
};

inline const char *
PurposeName(unsigned purpose)
{
   switch (purpose) {
   case VP_OFFSCREEN:     return "offscreen";
   case VP_VIDEO_PROCESS: return "video-process-target";
   case VP_DECODE:        return "decode-target";
   default:               return "unknown";
   }
}

/* ---------------------------------------------------------------- */
/* 建资源的形态                                                     */
/* ---------------------------------------------------------------- */

/* 一次建资源（或一次打开共享表面）的形态。layers 是子资源数：解码目标的表面
 * 数组按层排列，子资源号即层号（D3D9 的 SurfCount；打开方取
 * RKG_SURF_PRIV.ArraySize）。 */
struct Shape {
   uint32_t format;      /* D3DDDIFORMAT 原值（四种 FOURCC 之一） */
   uint32_t width;       /* 像素；子资源集合里每层相同 */
   uint32_t height;      /* 逻辑高度：别名的 height0 与映射的色度起点口径 */
   uint32_t layers;
   uint32_t mip_levels;
   uint32_t sample_count;
   bool     texture;
   bool     cube;
   bool     volume;
   bool     decode_rt;
   bool     vp_rt;
};

/* 核对结果：0 为受理，其余指出不成立的项。 */
enum ShapeVerdict {
   SHAPE_OK = 0,
   SHAPE_FORMAT,          /* 不是四种视频格式 */
   SHAPE_DECODE_FORMAT,   /* 带解码位的格式不是 NV12 或 P010（YUY2、AYUV） */
   SHAPE_DECODE_VP,       /* 同时置解码位与视频处理渲染目标位 */
   SHAPE_LAYERS,          /* 子资源数为 0 */
   SHAPE_MIP,             /* mip 级数大于 1 */
   SHAPE_MSAA,            /* 多重采样 */
   SHAPE_DIMENSION,       /* 立方体或体纹理 */
   SHAPE_ODD_SIZE,        /* 被下采样的方向上宽或高为奇数（vfmtCheckSize） */
   SHAPE_VERDICT_COUNT
};

inline const char *
ShapeVerdictName(unsigned verdict)
{
   switch (verdict) {
   case SHAPE_OK:            return "ok";
   case SHAPE_FORMAT:        return "format";
   case SHAPE_DECODE_FORMAT: return "decode-format";
   case SHAPE_DECODE_VP:     return "decode-and-video-process";
   case SHAPE_LAYERS:        return "layers";
   case SHAPE_MIP:           return "MipLevels";
   case SHAPE_MSAA:          return "multisample";
   case SHAPE_DIMENSION:     return "dimension";
   case SHAPE_ODD_SIZE:      return "odd-size";
   default:                  return "unknown";
   }
}

/* ---------------------------------------------------------------- */
/* 子资源集合                                                       */
/* ---------------------------------------------------------------- */

/* 一层面的几何。D3D9 的 SurfList 每层给一组；解码目标的表面数组要求每层同尺
 * 寸、都是单面（depth 1），布局按第 0 层的几何算一次并用于所有层。 */
struct SurfaceGeometry {
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

enum CollectionVerdict {
   COLLECT_OK = 0,
   COLLECT_LAYER_GEOMETRY,  /* 该层的宽高与第 0 层不同 */
   COLLECT_LAYER_DEPTH,     /* 该层的 depth 不是 1 */
   COLLECT_VERDICT_COUNT
};

inline const char *
CollectionVerdictName(unsigned verdict)
{
   switch (verdict) {
   case COLLECT_OK:             return "ok";
   case COLLECT_LAYER_GEOMETRY: return "layer-geometry";
   case COLLECT_LAYER_DEPTH:    return "layer-depth";
   default:                     return "unknown";
   }
}

/* 一层的核对：与第 0 层（first）比较。第 0 层自己也过一遍，用来挡住 depth 不
 * 是 1 的单层资源。 */
inline unsigned
CheckCollection(const SurfaceGeometry &first, const SurfaceGeometry &layer)
{
   if (layer.depth != 1)
      return COLLECT_LAYER_DEPTH;
   if (layer.width != first.width || layer.height != first.height)
      return COLLECT_LAYER_GEOMETRY;
   return COLLECT_OK;
}

/* ---------------------------------------------------------------- */
/* 格式换算                                                         */
/* ---------------------------------------------------------------- */

/* D3DDDIFORMAT 值换成 DXGI_FORMAT 值（RKG_SURF_PRIV.Format 装它，与 D3D11
 * 一侧同一组值）；不是四种视频格式时返回 0。 */
inline uint32_t
DxgiFormatOf(uint32_t format)
{
   switch (format) {
   case FMT_NV12: return DXGIF_NV12;
   case FMT_P010: return DXGIF_P010;
   case FMT_YUY2: return DXGIF_YUY2;
   case FMT_AYUV: return DXGIF_AYUV;
   default:       return 0;
   }
}

/* 反向：DXGI_FORMAT 值换成 D3DDDIFORMAT 值；不是四种视频格式时返回 0。打开共享
 * 表面时按私有数据里的 DXGI 值还原格式。 */
inline uint32_t
FormatOfDxgi(uint32_t dxgi_format)
{
   switch (dxgi_format) {
   case DXGIF_NV12: return FMT_NV12;
   case DXGIF_P010: return FMT_P010;
   case DXGIF_YUY2: return FMT_YUY2;
   case DXGIF_AYUV: return FMT_AYUV;
   default:         return 0;
   }
}

/* 格式的元信息（平面构成与每平面别名格式）；不是四种视频格式时返回 NULL。 */
inline const struct VfmtInfo *
InfoOf(uint32_t format)
{
   const uint32_t dxgi = DxgiFormatOf(format);
   return dxgi ? vfmtGetInfo(dxgi) : NULL;
}

/* 核对形态。顺序按日志的读法：先格式，再用途的组合，再几何。解码位只收 NV12
 * 与 P010：VDPU381 只写得出这两种解码输出，YUY2、AYUV 没有解码路径，带解码位
 * 到达时按原因拒绝。奇数宽高按子采样核，与 D3D11 一侧建资源同一个判定
 * （VideoFormat.h 的 vfmtCheckSize：4:2:0 核宽高、4:2:2 只核宽、4:4:4 不核）。 */
inline unsigned
CheckShape(const Shape &s)
{
   if (!d3d10umd_d9vcaps::VideoFormatIs(s.format))
      return SHAPE_FORMAT;
   if (s.decode_rt && s.format != FMT_NV12 && s.format != FMT_P010)
      return SHAPE_DECODE_FORMAT;
   if (s.decode_rt && s.vp_rt)
      return SHAPE_DECODE_VP;
   if (s.layers == 0)
      return SHAPE_LAYERS;
   if (s.mip_levels > 1)
      return SHAPE_MIP;
   if (s.sample_count > 1)
      return SHAPE_MSAA;
   if (s.cube || s.volume)
      return SHAPE_DIMENSION;
   if (vfmtCheckSize(InfoOf(s.format), s.width, s.height) != VFMT_SIZE_OK)
      return SHAPE_ODD_SIZE;
   return SHAPE_OK;
}

/* 用途：解码位优先（CheckShape 已排除两位同时置）。 */
inline unsigned
PurposeOf(const Shape &s)
{
   if (s.decode_rt)
      return VP_DECODE;
   if (s.vp_rt)
      return VP_VIDEO_PROCESS;
   return VP_OFFSCREEN;
}

/* 是否按解码绑定排：决定对齐高度 64 行与 P010 的紧凑区。 */
inline bool
IsDecoder(const Shape &s)
{
   return PurposeOf(s) == VP_DECODE;
}

/* 第 layer 层的起点（层距 × 层号；单层时 0，与 vfmtGetMapInfo 的 base 同口径）。
 * 子资源号即层号。 */
inline uint64_t
LayerOffset(const struct VfmtLayout &layout, uint32_t layer)
{
   return layout.array_stride > 0 ? layout.array_stride * layer : 0;
}

/* 布局：层数当 array_size。入参只取形态里的宽、Height、层数与用途，公式全在
 * VideoFormat.h。 */
inline void
ComputeLayout(const Shape &s, struct VfmtLayout *out)
{
   const struct VfmtInfo *info = InfoOf(s.format);
   vfmtComputeLayout(info, s.width, s.height, s.layers, IsDecoder(s) ? 1 : 0,
                     out);
}

/* 一个平面别名的逻辑尺寸（宽与 Height / 该平面的高度除数）。平面号不小于格式
 * 的平面数时返回 0。 */
inline int
PlaneExtent(const Shape &s, unsigned plane, uint32_t *out_width,
            uint32_t *out_height)
{
   const struct VfmtInfo *info = InfoOf(s.format);
   return info ? vfmtPlaneExtent(info, s.width, s.height, plane, out_width,
                                 out_height) : 0;
}

/* 第 layer 层的映射参数：起点、行距、色度偏移、层大小。解码目标的色度偏移按
 * 对齐高度算（色度起点在 行距 × align(Height, 64)），离屏表面按 Height。 */
inline void
MapInfoOf(const Shape &s, const struct VfmtLayout &layout, uint32_t layer,
          struct VfmtMapInfo *out)
{
   const struct VfmtInfo *info = InfoOf(s.format);
   vfmtGetMapInfo(info, &layout, layer, out);
}

/* ---------------------------------------------------------------- */
/* Lock 的路                                                         */
/* ---------------------------------------------------------------- */

/* 视频格式表面的两条映射路。压缩缓冲另走 CPU 后备（见下方"压缩缓冲"）。
 *   · 直接映射：按逻辑高度排的表面（离屏、纹理、视频处理的渲染目标）本身就在
 *     程序要的口径上，映射平面别名即可，指针是亮度起点、行距是行距，色度平面在
 *     行距 × Height。
 *   · 经暂存复制：解码目标按对齐高度排，色度平面在 行距 × align(Height, 64)，
 *     而程序按 行距 × Height 找色度平面。Lock 时按平面拷进一份逻辑高度排的暂存，
 *     映射暂存；可写锁在 Unlock 时拷回去。 */
enum LockPath {
   LOCK_PATH_DIRECT = 0,
   LOCK_PATH_STAGING,
   LOCK_PATH_COUNT
};

inline const char *
LockPathName(unsigned path)
{
   switch (path) {
   case LOCK_PATH_DIRECT:  return "direct";
   case LOCK_PATH_STAGING: return "staging";
   default:                return "unknown";
   }
}

/* Lock 的路：只有解码目标要复制，其余直接映射。 */
inline unsigned
LockPathOf(const Shape &s)
{
   return PurposeOf(s) == VP_DECODE ? LOCK_PATH_STAGING : LOCK_PATH_DIRECT;
}

/* 暂存的形态：与解码目标同格式、同宽高，单层、按逻辑高度排（不带解码绑定）。
 * 单层是因为一次只锁一个子资源（层）；层号只在解码目标上有，暂存恒为第 0 层。 */
inline Shape
StagingShapeOf(const Shape &s)
{
   Shape st;
   st.format = s.format;
   st.width = s.width;
   st.height = s.height;
   st.layers = 1;
   st.mip_levels = 1;
   st.sample_count = 1;
   st.texture = true;
   st.cube = false;
   st.volume = false;
   st.decode_rt = false;
   st.vp_rt = false;
   return st;
}

/* Unlock 时要不要把暂存复制回解码目标：只读锁不复制（暂存只是给程序看的一份
 * 拷贝），WriteOnly 与两位都不置的缺省锁都要复制。NotifyOnly 既不映射也不复制。 */
inline bool
LockCopiesBack(unsigned lock_flags)
{
   if (lock_flags & d3d10umd_d9lock::LOCK_NOTIFY_ONLY)
      return false;
   return (lock_flags & d3d10umd_d9lock::LOCK_READONLY) == 0;
}

/* 解码目标经暂存的 Lock 映射暂存时 usage 里要去掉的位：
 *   · Discard 一类的丢弃位：暂存的内容是先复制进去的，丢弃位会把这份拷贝丢掉。
 *   · DONTBLOCK：复制刚排进 3D 上下文、还没有 flush，panfrost 的
 *     panfrost_map_would_block 对"有未提交的批写这个资源"的读映射一律回会阻塞，
 *     带着它每次都回"还在画"，轮询的程序永远等不到。DoNotWait 的语义由复制之前
 *     对解码栅栏的等待兑现（D3D9VideoWaitBeforeLock 的 do_not_wait），暂存的
 *     复制是这次 Lock 自己排的，按同步映射等它完成。
 * 其余位（读写、UNSYNCHRONIZED）照旧。 */
inline unsigned
LockUsageKeepContents(unsigned usage)
{
   return usage & ~(d3d10umd_d9lock::MAP_DISCARD_RANGE |
                    d3d10umd_d9lock::MAP_DISCARD_WHOLE_RESOURCE |
                    d3d10umd_d9lock::MAP_DONTBLOCK);
}

/* NotifyOnly 锁的配对：视频格式表面没有 CPU 后备可交，驻留通知既不映射也不
 * 复制，每个子资源各记次数（`D3D9VideoLayerLock::notify_count`），Unlock 按同一
 * 子资源的计数一次一次配对。收下时加一；解锁时没有待配对的次数就拒绝，调用方按
 * E_INVALIDARG 回（D3D9VideoResource.cpp 的 VideoSurfaceLock/VideoSurfaceUnlock）。 */
inline void
NotifyLockTaken(unsigned &depth)
{
   ++depth;
}

inline bool
NotifyUnlockTaken(unsigned &depth)
{
   if (!depth)
      return false;
   --depth;
   return true;
}

/* 视频格式表面一个子资源的 Lock 怎么走。锁状态按子资源记：transferActive 是本
 * 子资源已有映射（D3D9SubResource::transfer 不为空），cpuLocked 是本子资源已被
 * 通用 Lock 路径锁着；两者之一成立时本子资源忙，拒绝（同一子资源重复锁）。别的
 * 子资源锁着不影响本子资源。不忙时 NotifyOnly 只记次数（NotifyLockTaken），其余
 * 映射。 */
enum VideoLayerLockVerdict {
   VIDEO_LOCK_MAP = 0,   /* 映射（直接映射或经暂存复制） */
   VIDEO_LOCK_NOTIFY,    /* 只记驻留通知的次数 */
   VIDEO_LOCK_BUSY,      /* 本子资源已锁着 */
   VIDEO_LOCK_VERDICT_COUNT
};

inline unsigned
VideoLayerLockVerdictOf(bool transferActive, bool cpuLocked, bool notifyOnly)
{
   if (transferActive || cpuLocked)
      return VIDEO_LOCK_BUSY;
   return notifyOnly ? VIDEO_LOCK_NOTIFY : VIDEO_LOCK_MAP;
}

/* 解码目标第 layer 层的一种亮度起点的地址：整份分配的 32 位映射 va + 层距 × 层号
 * + 层内偏移。k 为 DEC_LUMA_PLANE 时取亮度平面，为 DEC_LUMA_COMPACT 时取 P010
 * 的紧凑亮度（只有带紧凑区的布局才有，DecodeSurfaceLumaKinds 为 2）。解码单元
 * 写哪一种起点、表面号表记的就是哪一种：H.264、HEVC、VP9 的 P010 目标写紧凑区，
 * AV1 与 NV12 目标写平面。结束帧取地址与销毁时清表面号表都按本函数算，两处的
 * 地址因此逐项相等。单层资源的层距为 0。 */
enum { DEC_LUMA_PLANE = 0, DEC_LUMA_COMPACT = 1 };

inline uint32_t
DecodeSurfaceLumaKinds(const struct VfmtLayout &l)
{
   return l.compact_pitch != 0 ? 2u : 1u;
}

inline uint64_t
DecodeSurfaceLumaAt(uint64_t va, const struct VfmtLayout &l, uint32_t layer,
                    uint32_t k)
{
   const uint64_t in_layer =
      k == DEC_LUMA_COMPACT ? l.compact_offset[0] : l.plane_offset[0];
   return va + l.array_stride * (uint64_t)layer + in_layer;
}

/* ---------------------------------------------------------------- */
/* 压缩缓冲                                                         */
/* ---------------------------------------------------------------- */

/* 九种压缩缓冲格式 [SDK: shared/d3dukmdt.h 的 D3DDDIFORMAT，150～158]。运行时按
 * 解码配置与帧数据建这些资源，程序 Lock 写入，解码时按 DXVADDI_DECODEBUFFERDESC
 * 的偏移与长度读出。 */
static const uint32_t FMT_PICTUREPARAMSDATA = 150;
static const uint32_t FMT_MACROBLOCKDATA = 151;
static const uint32_t FMT_RESIDUALDIFFERENCEDATA = 152;
static const uint32_t FMT_DEBLOCKINGDATA = 153;
static const uint32_t FMT_INVERSEQUANTIZATIONDATA = 154;
static const uint32_t FMT_SLICECONTROLDATA = 155;
static const uint32_t FMT_BITSTREAMDATA = 156;
static const uint32_t FMT_MOTIONVECTORBUFFER = 157;
static const uint32_t FMT_FILMGRAINBUFFER = 158;

/* 资源的 DecodeCompressedBuffer 位 [SDK: shared/d3dukmdt.h 的 D3DDDI_RESOURCEFLAGS，
 * 0x00400000]。 */
static const uint32_t FLAG_DECODE_COMPRESSED_BUFFER = 0x00400000u;

inline bool
IsCompressedFormat(uint32_t format)
{
   return format >= FMT_PICTUREPARAMSDATA && format <= FMT_FILMGRAINBUFFER;
}

inline const char *
CompressedFormatName(uint32_t format)
{
   switch (format) {
   case FMT_PICTUREPARAMSDATA:      return "PictureParameters";
   case FMT_MACROBLOCKDATA:         return "MacroblockControl";
   case FMT_RESIDUALDIFFERENCEDATA: return "ResidualDifference";
   case FMT_DEBLOCKINGDATA:         return "DeblockingControl";
   case FMT_INVERSEQUANTIZATIONDATA:return "InverseQuantization";
   case FMT_SLICECONTROLDATA:       return "SliceControl";
   case FMT_BITSTREAMDATA:          return "Bitstream";
   case FMT_MOTIONVECTORBUFFER:     return "MotionVector";
   case FMT_FILMGRAINBUFFER:        return "FilmGrain";
   default:                         return "unknown";
   }
}

/* 压缩缓冲的判据：九种格式之一，且资源设有 DecodeCompressedBuffer 位。九种格式
 * 不带这一位、或别的格式带这一位，都不按压缩缓冲建（建资源时写原因拒绝）。 */
inline bool
IsCompressedBuffer(uint32_t format, bool decode_compressed)
{
   return decode_compressed && IsCompressedFormat(format);
}

/* 压缩缓冲只有一个尺寸：D3DDDI_SURFACEINFO.Width 就是字节数。它只由 CPU 读写，
 * 与 Pool 无关，没有行距、层距与平面。 */
inline uint64_t
CompressedBufferBytes(uint32_t width)
{
   return width;
}

/* 带 Pool 的同一判定：D3DDDI_POOL 的任何取值（系统内存、显存、暂存与未定的 0）
 * 都只建 CPU 后备存储，字节数就是宽度。Pool 收进来看一眼，是为了让"每个 Pool
 * 同一处置"成为可单测的判定；建资源时按它的结果分配后备。 */
inline uint64_t
CompressedBufferBytesForPool(uint32_t width, uint32_t pool)
{
   (void)pool;
   return CompressedBufferBytes(width);
}

/* 压缩缓冲的锁区：后备只有一块，`D3DDDIARG_LOCK` 的 `Range` 给了就从 `Offset`
 * 起、长 `Size`（`Size` 为 0 表示到后备末尾），不给就是整块。两个字段都是 32
 * 位 [SDK: um/d3dumddi.h 的 D3DDDIARG_LOCK 与 D3DDDI_RANGE]。
 *
 * 先核偏移再定长度：偏移越过后备时 `backing - offset` 会下溢成一个巨大的长度。
 * 越界返回 false，调用方按 E_INVALIDARG 拒绝。
 *
 * 行距与层距随锁区一起给：调用方（DXVA2 运行时的 `GetBuffer`）按"行距 × 高 1"
 * 得可读写的字节数，压缩缓冲建成的表面高就是 1，行距即本次锁出的字节数。整块锁
 * 是后备的字节数；区间锁是区间长度，不能越过区间报出后备的长度。 */
struct CompressedLockSpan {
   size_t offset;
   size_t size;
   size_t pitch;
   size_t slice_pitch;
};

inline bool
CompressedLockSpanOf(bool range_valid, uint32_t range_offset,
                     uint32_t range_size, size_t backing,
                     struct CompressedLockSpan *out)
{
   out->offset = 0;
   out->size = backing;
   out->pitch = 0;
   out->slice_pitch = 0;
   if (!range_valid) {
      /* 整块锁：可读写的字节数就是后备本身。 */
      out->pitch = backing;
      out->slice_pitch = backing;
      return true;
   }

   const size_t offset = range_offset;
   if (offset > backing)
      return false;
   const size_t size = range_size ? (size_t)range_size : backing - offset;
   if (size > backing - offset)
      return false;

   out->offset = offset;
   out->size = size;
   out->pitch = size;
   out->slice_pitch = size;
   return true;
}

/* 共享表面：建方写进 RKG_SURF_PRIV 的四项（宽、Height、层数、绑定）还原成
 * 形态。解码位从 BindFlags 认（BIND_DECODER）；打开方不写 texture/vp_rt 两
 * 个布尔——绑定只有解码位参与布局，其余用途不改对齐高度。格式不是四种视频格
 * 式时 format 为 0，CheckShape 按 SHAPE_FORMAT 拒绝。 */
inline Shape
ShapeFromShared(uint32_t dxgi_format, uint32_t width, uint32_t height,
                uint32_t array_size, uint32_t bind_flags)
{
   Shape s;
   s.format = FormatOfDxgi(dxgi_format);
   s.width = width;
   s.height = height;
   s.layers = array_size ? array_size : 1;
   s.mip_levels = 1;
   s.sample_count = 1;
   s.texture = false;
   s.cube = false;
   s.volume = false;
   s.decode_rt = (bind_flags & BIND_DECODER) != 0;
   s.vp_rt = false;
   return s;
}

/* 打开的共享私有数据的核对。阈值与 d3d10umd_d9alloc::surf_priv_check 同一套
 * （跨进程来的数据按不可信输入核），唯一不同是层数：视频格式资源的层数按
 * 子资源数收（解码目标的表面数组，ArraySize 可大于 1），那条校验是按呈现用
 * 表面的单层写的。 */
enum SharedVerdict {
   SHARED_OK = 0,
   SHARED_BAD_MAGIC,
   SHARED_BAD_VERSION,
   SHARED_BAD_LAYOUT,
   SHARED_BAD_GEOMETRY,
   SHARED_VERDICT_COUNT
};

inline const char *
SharedVerdictName(unsigned verdict)
{
   switch (verdict) {
   case SHARED_OK:           return "ok";
   case SHARED_BAD_MAGIC:    return "bad-magic";
   case SHARED_BAD_VERSION:  return "bad-version";
   case SHARED_BAD_LAYOUT:   return "bad-layout";
   case SHARED_BAD_GEOMETRY: return "bad-geometry";
   default:                  return "unknown";
   }
}

inline unsigned
CheckSharedPriv(uint32_t struct_size, uint32_t magic, uint16_t version,
                uint32_t width, uint32_t height, uint32_t pitch,
                uint32_t mip_levels, uint32_t array_size,
                uint32_t sample_count, uint64_t modifier)
{
   if (struct_size < d3d10umd_d9alloc::SURF_SIZE ||
       magic != d3d10umd_d9alloc::SURF_MAGIC)
      return SHARED_BAD_MAGIC;
   if (version != d3d10umd_d9alloc::SURF_VERSION)
      return SHARED_BAD_VERSION;
   if (mip_levels != 1 || array_size == 0 || sample_count != 1 ||
       modifier != d3d10umd_d9alloc::MODIFIER_LINEAR)
      return SHARED_BAD_LAYOUT;
   if (!width || !height || width > d3d10umd_d9alloc::MAX_DIM ||
       height > d3d10umd_d9alloc::MAX_DIM || !pitch ||
       pitch > d3d10umd_d9alloc::MAX_PITCH)
      return SHARED_BAD_GEOMETRY;
   return SHARED_OK;
}

/* ---------------------------------------------------------------- */
/* 解码设备的建立与一帧的入参核对                                     */
/* ---------------------------------------------------------------- */

/* DecodeConfig 的十二个 UINT 在结构里是连续的（三个 GUID 之后、两个 USHORT
 * 之前），下面的逐项比较按这一点按下标走。 */
static_assert(offsetof(d3d10umd_d9vcaps::DecodeConfig, config4GroupedCoefs) ==
                 offsetof(d3d10umd_d9vcaps::DecodeConfig, configBitstreamRaw) +
                    11 * sizeof(uint32_t),
              "DecodeConfig words are contiguous");

/* 一份解码配置差在哪一项：0 表示逐项相同，否则是第一个不同的字段名。
 * reported 是能力表报出的配置（D3D9VideoCaps.h 的 DecodeConfig，内容由公共层
 * VideoCaps.h 的 DecoderConfigSpecForProfile 给），given 是运行时在
 * D3DDDIARG_CREATEDECODEDEVICE 里交的 DXVADDI_CONFIGPICTUREDECODE 按同一布局放
 * 下的副本。两者字段次序与宽度相同（D3D9Adapter.cpp 用 sizeof 的 static_assert
 * 锁住 100 字节），逐项比较即可。 */
inline const char *
DecodeConfigFirstDiff(const d3d10umd_d9vcaps::DecodeConfig &reported,
                      const d3d10umd_d9vcaps::DecodeConfig &given)
{
   static const char *const guid_fields[3] = {
      "ConfigBitstreamEncryption", "ConfigMBcontrolEncryption",
      "ConfigResidDiffEncryption"
   };
   static const char *const word_fields[12] = {
      "ConfigBitstreamRaw", "ConfigMBcontrolRasterOrder", "ConfigResidDiffHost",
      "ConfigSpatialResid8", "ConfigResid8Subtraction",
      "ConfigSpatialHost8or9Clipping", "ConfigSpatialResidInterleaved",
      "ConfigIntraResidUnsigned", "ConfigResidDiffAccelerator",
      "ConfigHostInverseScan", "ConfigSpecificIDCT", "Config4GroupedCoefs"
   };
   const uint32_t *rw = &reported.configBitstreamRaw;
   const uint32_t *gw = &given.configBitstreamRaw;

   for (unsigned i = 0; i < 3; ++i)
      for (unsigned b = 0; b < 16; ++b)
         if (reported.encryption[i][b] != given.encryption[i][b])
            return guid_fields[i];
   for (unsigned i = 0; i < 12; ++i)
      if (rw[i] != gw[i])
         return word_fields[i];
   if (reported.configMinRenderTargetBuffCount !=
       given.configMinRenderTargetBuffCount)
      return "ConfigMinRenderTargetBuffCount";
   if (reported.configDecoderSpecific != given.configDecoderSpecific)
      return "ConfigDecoderSpecific";
   return 0;
}

/* 建解码设备的入参核对结果（GUID 的受理、尺寸、解码目标格式、保护级别与配置）。
 * 入参为空（pGuid 或 pConfig 为空）由入口自己判，不在这里。五项都按入口算好的
 * 布尔取第一个不成立的：GUID → 尺寸 → 格式 → 保护级别 → 配置。 */
struct DecodeCreateCheck {
   bool guid_known;    /* GUID 在 profile 表里 */
   bool size_ok;       /* 样本宽高在该格式的界里 */
   bool format_ok;     /* VideoDesc.Format 是该 profile 收的解码目标 */
   bool unprotected;   /* VideoDesc.UABProtectionLevel 为 0 */
   bool config_ok;     /* 配置与能力表报出的逐项相同 */
};

enum DecodeCreateVerdict {
   DEC_CREATE_OK = 0,
   DEC_CREATE_UNKNOWN_GUID,
   DEC_CREATE_BAD_SIZE,
   DEC_CREATE_BAD_FORMAT,
   DEC_CREATE_PROTECTED,
   DEC_CREATE_BAD_CONFIG,
   DEC_CREATE_VERDICT_COUNT
};

inline unsigned
DecodeCreateVerdictOf(const DecodeCreateCheck &c)
{
   if (!c.guid_known)   return DEC_CREATE_UNKNOWN_GUID;
   if (!c.size_ok)      return DEC_CREATE_BAD_SIZE;
   if (!c.format_ok)    return DEC_CREATE_BAD_FORMAT;
   if (!c.unprotected)  return DEC_CREATE_PROTECTED;
   if (!c.config_ok)    return DEC_CREATE_BAD_CONFIG;
   return DEC_CREATE_OK;
}

inline const char *
DecodeCreateVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DEC_CREATE_OK:           return "ok";
   case DEC_CREATE_UNKNOWN_GUID: return "unknown-guid";
   case DEC_CREATE_BAD_SIZE:     return "size";
   case DEC_CREATE_BAD_FORMAT:   return "format";
   case DEC_CREATE_PROTECTED:    return "protected-level";
   case DEC_CREATE_BAD_CONFIG:   return "config";
   default:                      return "unknown";
   }
}

/* 一帧的三个入口的入参核对，按下面的次序取第一个不成立的：
 *   BeginFrame：设备在 → 保护密钥为空 → 上一帧已结束；
 *   Execute：设备在 → 帧已开始 → 缓冲数组非空且个数非零；
 *   EndFrame：设备在 → 帧已开始。
 * 保护密钥非空表示运行时要求加密传输（受保护内容），本驱动不解密，按原因拒绝；
 * 上一帧未结束时又来 BeginFrame 说明运行时的调用次序坏了，不能覆盖上一帧的记账。 */
enum DecodeFrameVerdict {
   DEC_FRAME_OK = 0,
   DEC_FRAME_NO_DEVICE,
   DEC_FRAME_PROTECTED_KEY,
   DEC_FRAME_PREVIOUS_OPEN,
   DEC_FRAME_NOT_OPEN,
   DEC_FRAME_NO_BUFFERS,
   DEC_FRAME_VERDICT_COUNT
};

inline unsigned
DecodeBeginFrameVerdictOf(bool device_present, bool key_present,
                          bool frame_open)
{
   if (!device_present) return DEC_FRAME_NO_DEVICE;
   if (key_present)     return DEC_FRAME_PROTECTED_KEY;
   if (frame_open)      return DEC_FRAME_PREVIOUS_OPEN;
   return DEC_FRAME_OK;
}

inline unsigned
DecodeExecuteVerdictOf(bool device_present, bool frame_open,
                       bool buffers_present, uint32_t buffer_count)
{
   if (!device_present)                 return DEC_FRAME_NO_DEVICE;
   if (!frame_open)                     return DEC_FRAME_NOT_OPEN;
   if (!buffers_present || !buffer_count) return DEC_FRAME_NO_BUFFERS;
   return DEC_FRAME_OK;
}

inline unsigned
DecodeEndFrameVerdictOf(bool device_present, bool frame_open)
{
   if (!device_present) return DEC_FRAME_NO_DEVICE;
   if (!frame_open)     return DEC_FRAME_NOT_OPEN;
   return DEC_FRAME_OK;
}

inline const char *
DecodeFrameVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DEC_FRAME_OK:              return "ok";
   case DEC_FRAME_NO_DEVICE:       return "no-device";
   case DEC_FRAME_PROTECTED_KEY:   return "protected-key";
   case DEC_FRAME_PREVIOUS_OPEN:   return "previous-frame-open";
   case DEC_FRAME_NOT_OPEN:        return "frame-not-open";
   case DEC_FRAME_NO_BUFFERS:      return "no-buffers";
   default:                        return "unknown";
   }
}

/* 解码目标的核对：运行时的 SetDecodeRenderTarget 交一个解码设备、一个资源与
 * 子资源号。解码设备句柄是本设备建的解码设备（与另三个帧入口的判定同一第一
 * 项），资源必须是设有 DecodeRenderTarget 位的视频格式资源（NV12、P010），
 * 子资源号小于它的层数，且这一调用只能发生在一帧之外。五项取第一个不成立的。 */
enum DecodeTargetVerdict {
   DEC_TARGET_OK = 0,
   DEC_TARGET_NO_DEVICE,
   DEC_TARGET_NO_HANDLE,
   DEC_TARGET_NOT_DECODE,
   DEC_TARGET_BAD_SUB,
   DEC_TARGET_IN_FRAME,
   DEC_TARGET_VERDICT_COUNT
};

inline unsigned
DecodeTargetVerdictOf(bool device_present, bool handle_present,
                      bool is_decode_target, uint32_t layers,
                      uint32_t subresource, bool frame_open)
{
   if (!device_present)   return DEC_TARGET_NO_DEVICE;
   if (!handle_present)   return DEC_TARGET_NO_HANDLE;
   if (!is_decode_target) return DEC_TARGET_NOT_DECODE;
   if (subresource >= layers) return DEC_TARGET_BAD_SUB;
   if (frame_open)        return DEC_TARGET_IN_FRAME;
   return DEC_TARGET_OK;
}

inline const char *
DecodeTargetVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DEC_TARGET_OK:          return "ok";
   case DEC_TARGET_NO_DEVICE:   return "no-device";
   case DEC_TARGET_NO_HANDLE:   return "no-handle";
   case DEC_TARGET_NOT_DECODE:  return "not-decode-target";
   case DEC_TARGET_BAD_SUB:     return "subresource";
   case DEC_TARGET_IN_FRAME:    return "in-frame";
   default:                     return "unknown";
   }
}

/* ---------------------------------------------------------------- */
/* 解码执行：缓冲描述、缓冲集合与一帧的库输入                          */
/* ---------------------------------------------------------------- */

/* 一条缓冲描述（DXVADDI_DECODEBUFFERDESC 里本模块用到的三项，见 d3dumddi.h）：
 * CompressedBufferType 是 D3DDDIFMT 的压缩缓冲格式（150～158），DataOffset 与
 * DataSize 是这一份数据在压缩缓冲资源后备存储里的偏移与字节数。资源句柄由调用
 * 方与这份描述并排带着走，本头只按数值判定。 */
struct DecodeExecuteDesc {
   uint32_t format;
   uint32_t offset;
   uint32_t size;
};

/* 类型换算：D3DDDIFMT 的值减 149 等于 DXVA 的编号，150～158 换 1～9
 * [推断：SDK shared/d3dukmdt.h 的 D3DDDIFMT_PICTUREPARAMSDATA（150）起九项与
 * um/dxva.h 的 DXVA_PICTURE_DECODE_BUFFER（1）起逐项同序，D3D9Adapter.cpp 用
 * static_assert 核对]；其余（149、159 及别的格式）返回 0，表示换不出 DXVA 编号、
 * 不受理。 */
inline uint32_t
DecodeBufferTypeOf(uint32_t format)
{
   return format >= FMT_PICTUREPARAMSDATA && format <= FMT_FILMGRAINBUFFER
             ? format - FMT_PICTUREPARAMSDATA + 1u
             : 0u;
}

/* 一条描述的核对：类型换得出 DXVA 编号、数据落在后备存储里。偏移与偏移加长度
 * 都不超过后备的字节数；两个 32 位入参按 64 位相加，不会溢出。 */
enum DecodeDescVerdict {
   DEC_DESC_OK = 0,
   DEC_DESC_BAD_TYPE,     /* CompressedBufferType 不在 150～158 */
   DEC_DESC_BAD_RANGE,    /* DataOffset + DataSize 越过后备存储 */
   DEC_DESC_VERDICT_COUNT
};

inline unsigned
DecodeDescVerdictOf(uint32_t format, uint32_t offset, uint32_t size,
                    size_t backing)
{
   if (DecodeBufferTypeOf(format) == 0u)
      return DEC_DESC_BAD_TYPE;
   const uint64_t end = (uint64_t)offset + (uint64_t)size;
   if ((uint64_t)offset > (uint64_t)backing || end > (uint64_t)backing)
      return DEC_DESC_BAD_RANGE;
   return DEC_DESC_OK;
}

inline const char *
DecodeDescVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DEC_DESC_OK:        return "ok";
   case DEC_DESC_BAD_TYPE:  return "buffer-type";
   case DEC_DESC_BAD_RANGE: return "data-range";
   default:                 return "unknown";
   }
}

/* 执行阶段对一份缓冲的判定，与 D3D11 一侧 VideoSubmit.cpp 的
 * submit_buffers_common 逐条做的判定相同（CheckSubmitDesc 的类型与大小为 0、
 * 落点容量、每帧一份码流）：
 *   · 类型是换算之后的 DXVA 编号，只收图像参数、量化矩阵、片控制与码流四类
 *     （VideoDecoderState.h 的 SubmitBufferTypeAccepted）；
 *   · 大小为 0 的缓冲不收；
 *   · 大小不超过本格式本帧的落点容量（DecodeSubmitCapacityOf）；
 *   · 本帧已经收过一份码流时，第二份不收：作业槽只有一块码流，第二份会覆盖
 *     第一份。bitstreamCount 是本帧到这一份之前已收的码流份数（跨 Execute 调用
 *     累计）。
 * 一帧的缓冲集合（份数与恰好大小）不在这里判：一帧可以分几次 Execute 交齐，
 * 集合在结束帧按本帧的记账判（公共层各格式的结束帧 vcore_decode_<格式>.cpp）。 */
enum DecodeAcceptVerdict {
   DEC_ACCEPT_OK = 0,
   DEC_ACCEPT_TYPE,         /* 不是四类之一 */
   DEC_ACCEPT_SIZE_ZERO,    /* DataSize 为 0 */
   DEC_ACCEPT_PIC_SIZE,     /* 图像参数大于落点容量 */
   DEC_ACCEPT_QUANT_SIZE,   /* 量化矩阵大于落点容量（VP9、AV1 的容量为 0） */
   DEC_ACCEPT_SLICE_SIZE,   /* 片控制大于片数上限乘一项 */
   DEC_ACCEPT_STREAM_SIZE,  /* 码流大于码流块 */
   DEC_ACCEPT_DUP_STREAM,   /* 本帧已有一份码流 */
   DEC_ACCEPT_VERDICT_COUNT
};

inline unsigned
DecodeAcceptVerdictOf(uint32_t type, uint32_t size, uint64_t capacity,
                      uint32_t bitstreamCount)
{
   using namespace d3d10umd_viddec;

   if (!SubmitBufferTypeAccepted(type))
      return DEC_ACCEPT_TYPE;
   if (size == 0u)
      return DEC_ACCEPT_SIZE_ZERO;
   if ((uint64_t)size > capacity) {
      switch (type) {
      case BUFFER_PICTURE_PARAMETERS:          return DEC_ACCEPT_PIC_SIZE;
      case BUFFER_INVERSE_QUANTIZATION_MATRIX: return DEC_ACCEPT_QUANT_SIZE;
      case BUFFER_SLICE_CONTROL:               return DEC_ACCEPT_SLICE_SIZE;
      default:                                 return DEC_ACCEPT_STREAM_SIZE;
      }
   }
   if (type == BUFFER_BITSTREAM && bitstreamCount != 0u)
      return DEC_ACCEPT_DUP_STREAM;
   return DEC_ACCEPT_OK;
}

/* 日志的字段名：类型一项写 BufferType，大小为 0 写 DataSize，其余写落点。 */
inline const char *
DecodeAcceptVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DEC_ACCEPT_OK:          return "ok";
   case DEC_ACCEPT_TYPE:        return "BufferType";
   case DEC_ACCEPT_SIZE_ZERO:   return "DataSize";
   case DEC_ACCEPT_PIC_SIZE:    return "pictureParameters.size";
   case DEC_ACCEPT_QUANT_SIZE:  return "quantMatrix.size";
   case DEC_ACCEPT_SLICE_SIZE:  return "sliceControl.size";
   case DEC_ACCEPT_STREAM_SIZE: return "bitstream.size";
   case DEC_ACCEPT_DUP_STREAM:  return "bitstream.count";
   default:                     return "unknown";
   }
}

/* ---------------------------------------------------------------- */
/* 一帧的编码格式                                                     */
/* ---------------------------------------------------------------- */

/* 本模块接的编码格式：四种主要格式各一族，VDPU121 的六种旧格式合为一族
 * （族内的图像参数有三种结构、片控制有两种，按 Codec 另分，见各 *ForCodec）。
 * 各族的缓冲集合规则、落点容量、块大小、表面号表与组库输入都在 D3D11 一侧的
 * 纯函数里（VideoDecoderState.h 与 VideoHevcState.h、VideoVp9State.h、
 * VideoAv1State.h、VideoLegacyState.h），本头只把编码格式换成它们的规则，
 * 不另写一份算式。 */
enum DecodeFamily {
   DEC_FAMILY_H264 = 0,
   DEC_FAMILY_HEVC,
   DEC_FAMILY_VP9,
   DEC_FAMILY_AV1,
   DEC_FAMILY_LEGACY,
   DEC_FAMILY_COUNT
};

/* 编码格式（D3D9VideoCaps.h 与 VideoCaps.h 的 Codec 值）换成本模块的五类。 */
inline DecodeFamily
DecodeFamilyOfCodec(unsigned codec)
{
   using namespace d3d10umd_vidcaps;

   if (codec == (unsigned)CODEC_H264)
      return DEC_FAMILY_H264;
   if (CodecIsHevc((Codec)codec))
      return DEC_FAMILY_HEVC;
   if (codec == (unsigned)CODEC_VP9_PROFILE0 ||
       codec == (unsigned)CODEC_VP9_PROFILE2)
      return DEC_FAMILY_VP9;
   if (codec == (unsigned)CODEC_AV1_MAIN)
      return DEC_FAMILY_AV1;
   if (CodecIsVdpu121((Codec)codec))
      return DEC_FAMILY_LEGACY;
   return DEC_FAMILY_COUNT;
}

inline const char *
DecodeFamilyName(unsigned family)
{
   switch (family) {
   case DEC_FAMILY_H264:   return "h264";
   case DEC_FAMILY_HEVC:   return "hevc";
   case DEC_FAMILY_VP9:    return "vp9";
   case DEC_FAMILY_AV1:    return "av1";
   case DEC_FAMILY_LEGACY: return "legacy";
   default:                return "unknown";
   }
}

/* 片控制一项的字节数：四种格式的片控制结构各不相同 [SDK: um/dxva.h]。 */
inline uint32_t
DecodeSliceUnitOf(unsigned family)
{
   switch (family) {
   case DEC_FAMILY_H264: return (uint32_t)sizeof(DXVA_Slice_H264_Short);
   case DEC_FAMILY_HEVC: return (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
   case DEC_FAMILY_VP9:  return (uint32_t)sizeof(DXVA_Slice_VPx_Short);
   case DEC_FAMILY_AV1:  return (uint32_t)sizeof(DXVA_Tile_AV1);
   default:              return 0u;
   }
}

/* 每帧片数上限：H.264 与 HEVC 按样本尺寸算（VideoCaps.h 的 SliceControlCap 与
 * HevcSliceControlCap，能力表报的是同一个值），VP9 的片控制恰一项，AV1 的 tile
 * 表 1～128 项（VideoAv1State.h 的 TILE_MAX）。 */
inline uint32_t
DecodeSliceCapOf(unsigned family, uint32_t width, uint32_t height)
{
   switch (family) {
   case DEC_FAMILY_H264: return d3d10umd_vidcaps::SliceControlCap(width, height);
   case DEC_FAMILY_HEVC: return d3d10umd_vidcaps::HevcSliceControlCap(width, height);
   case DEC_FAMILY_VP9:  return 1u;
   case DEC_FAMILY_AV1:  return 128u;
   default:              return 0u;
   }
}

/* 按编码格式（Codec 值）的片控制一项与每帧片数上限：旧格式一族覆盖六种格式，
 * MPEG 系（DXVA_SliceInfo，544 = 68 个宏块行 × 每行至多 8 片）与 VP8
 * （DXVA_Slice_VPx_Short，恰 1 项）在这里按 codec 分开；其余格式按族取
 * （DecodeSliceUnitOf、DecodeSliceCapOf）。表外的取值返回 0。 */
inline uint32_t
DecodeSliceUnitForCodec(unsigned codec)
{
   using namespace d3d10umd_vidcaps;

   if (CodecIsVdpu121((Codec)codec))
      return codec == (unsigned)CODEC_VP8
                ? (uint32_t)sizeof(DXVA_Slice_VPx_Short)
                : (uint32_t)sizeof(DXVA_SliceInfo);
   return DecodeSliceUnitOf(DecodeFamilyOfCodec(codec));
}

inline uint32_t
DecodeSliceCapForCodec(unsigned codec, uint32_t width, uint32_t height)
{
   using namespace d3d10umd_vidcaps;

   if (CodecIsVdpu121((Codec)codec))
      return codec == (unsigned)CODEC_VP8 ? LEGACY_VP8_SLICE_MAX
                                          : LEGACY_MPEG_SLICE_MAX;
   return DecodeSliceCapOf(DecodeFamilyOfCodec(codec), width, height);
}

/* 一个解码设备要用的两份节点上下文：主上下文按格式取（VideoCaps.h 的
 * CodecHomeUnit）——VDPU121 的六种旧格式以本单元（VDPU121）的上下文作主上下文，
 * 主上下文与作业上下文是同一个对象（映射、作业槽环与输出栅栏都在同一处，不需要
 * 每帧接力栅栏，也不要求 VDPU381 的节点）；其余格式在 VDPU381 单元（32 位映射、
 * 作业槽与输出栅栏都按它），作业上下文在该格式所在的单元（CodecUnit；H.264、
 * HEVC、VP9 与主上下文是同一个单元，AV1 在 VDPU981）。节点序取自打开适配器时查到
 * 的节点映射，0 = 映射里没有该单元的节点。 */
struct DecodeNodes {
   uint32_t home_unit;
   uint32_t home_ordinal;
   uint32_t job_unit;      /* 格式不在能力表里时为 0 */
   uint32_t job_ordinal;
};

/* ordinal 是按单元号存的节点序（D3D9Video.h 的 D3D9VideoCaps::node_ordinal，
 * 下标 = 单元号 - 1，八个单元）；没有查过节点映射时传空，两项节点序都为 0。
 * 解码设备只用单元 1～5，单元 6～8 的项不参与。 */
inline DecodeNodes
DecodeNodesOf(const uint32_t *ordinal, unsigned codec)
{
   using namespace d3d10umd_vidcaps;

   VideoNodeMap map = VideoNodeMapEmpty();
   if (ordinal)
      for (int u = 0; u < VIDEO_UNIT_COUNT; ++u)
         map.ordinal[u] = ordinal[u];

   DecodeNodes n;
   n.home_unit = CodecHomeUnit((Codec)codec);
   n.home_ordinal = VideoNodeOrdinal(map, n.home_unit);
   n.job_unit = CodecUnit((Codec)codec);
   n.job_ordinal = CodecNodeOrdinal(map, (Codec)codec);
   return n;
}

/* 本格式本帧每类缓冲的落点容量：各格式取 D3D11 一侧同一组入口
 * （VideoDecoderState.h 的 SubmitBufferCapacity、VideoHevcState.h 的
 * HevcSubmitBufferCapacity），VP9 与 AV1 没有量化矩阵，按同一份算式给结构大小。
 * 软件档没有寄存器库（建不起 HEVC、VP9 与 AV1 的解码块，建解码设备时按原因
 * 拒绝），只剩 H.264 走到这里，另外三种格式按同一份 H.264 算式回答。 */
inline uint64_t
DecodeSubmitCapacityOf(unsigned family, uint32_t type, uint32_t sliceCap,
                       uint64_t streamBytes)
{
   switch (family) {
   case DEC_FAMILY_H264:
      return d3d10umd_viddec::SubmitBufferCapacity(type, sliceCap, streamBytes);
#ifdef D3D10UMD_HAVE_VCODEC
   case DEC_FAMILY_HEVC:
      return d3d10umd_vidhevc::HevcSubmitBufferCapacity(type, sliceCap,
                                                        streamBytes);
   case DEC_FAMILY_VP9:
      return d3d10umd_viddec::SubmitBufferCapacityFor(
         type, (uint32_t)sizeof(DXVA_PicParams_VP9), 0u,
         (uint32_t)sizeof(DXVA_Slice_VPx_Short), sliceCap, streamBytes);
   case DEC_FAMILY_AV1:
      return d3d10umd_viddec::SubmitBufferCapacityFor(
         type, (uint32_t)sizeof(DXVA_PicParams_AV1), 0u,
         (uint32_t)sizeof(DXVA_Tile_AV1), sliceCap, streamBytes);
#endif
   default:
      return d3d10umd_viddec::SubmitBufferCapacity(type, sliceCap, streamBytes);
   }
}

/* 落点容量按编码格式（Codec 值）：旧格式一族里六种格式的图像参数有三种结构
 * （DXVA_PictureParameters、DXVA_PicParams_MPEG4_PART2、DXVA_PicParams_VP8）、
 * 量化矩阵有无与片单元各不同，按 VideoLegacyState.h 的 LegacyBufferSetRule 取
 * （与 D3D11 一侧提交缓冲对旧格式的算法同一份规则；VP8 没有量化矩阵，容量为 0，
 * 交了按 QUANT_MATRIX 拒）；其余格式按族取（DecodeSubmitCapacityOf）。 */
inline uint64_t
DecodeSubmitCapacityForCodec(unsigned codec, uint32_t type, uint32_t sliceCap,
                             uint64_t streamBytes)
{
#ifdef D3D10UMD_HAVE_VCODEC
   if (d3d10umd_vidcaps::CodecIsVdpu121((d3d10umd_vidcaps::Codec)codec)) {
      const d3d10umd_viddec::BufferSetRule rule =
         d3d10umd_vidlegacy::LegacyBufferSetRule((d3d10umd_vidcaps::Codec)codec);
      return d3d10umd_viddec::SubmitBufferCapacityFor(
         type, rule.picSize, rule.qmSize, rule.sliceUnit, sliceCap, streamBytes);
   }
#endif
   return DecodeSubmitCapacityOf(DecodeFamilyOfCodec(codec), type, sliceCap,
                                 streamBytes);
}

/* 一次 Execute 的全部描述按 DecodeAcceptVerdictOf 逐条判定，码流份数从本帧
 * 已有的记账（fb）起算并计入本次前面几条，所以同一次交两份码流与分两次各交
 * 一份都按第二份拒绝。返回第一条不收的描述的下标、判定与落点容量；都收时
 * verdict 为 DEC_ACCEPT_OK。调用方在都收之后才拷贝与记账，一次调用的描述要么
 * 全收、要么一份不收。 */
struct DecodeAcceptCheck {
   unsigned verdict;
   uint32_t index;
   uint64_t capacity;
};

inline DecodeAcceptCheck
DecodeExecuteAcceptOf(unsigned family, const d3d10umd_viddec::BufferItem *items,
                      uint32_t count, const d3d10umd_viddec::FrameBuffers &fb,
                      uint32_t sliceCap, uint64_t streamBytes)
{
   using namespace d3d10umd_viddec;

   DecodeAcceptCheck c;
   c.verdict = DEC_ACCEPT_OK;
   c.index = 0u;
   c.capacity = 0u;
   uint32_t streams = fb.count[FRAME_BUF_BITSTREAM];
   for (uint32_t i = 0; i < count; ++i) {
      const uint64_t capacity =
         DecodeSubmitCapacityOf(family, items[i].type, sliceCap, streamBytes);
      const unsigned v =
         DecodeAcceptVerdictOf(items[i].type, items[i].size, capacity, streams);
      if (v != DEC_ACCEPT_OK) {
         c.verdict = v;
         c.index = i;
         c.capacity = capacity;
         return c;
      }
      if (items[i].type == BUFFER_BITSTREAM)
         ++streams;
   }
   return c;
}

/* 逐条受理按编码格式（Codec 值）：与 DecodeExecuteAcceptOf 同一组判定，落点
 * 容量按 codec 取（旧格式一族的六种格式各自的结构大小，见
 * DecodeSubmitCapacityForCodec）。 */
inline DecodeAcceptCheck
DecodeExecuteAcceptForCodec(unsigned codec, const d3d10umd_viddec::BufferItem *items,
                            uint32_t count, const d3d10umd_viddec::FrameBuffers &fb,
                            uint32_t sliceCap, uint64_t streamBytes)
{
   using namespace d3d10umd_viddec;

   DecodeAcceptCheck c;
   c.verdict = DEC_ACCEPT_OK;
   c.index = 0u;
   c.capacity = 0u;
   uint32_t streams = fb.count[FRAME_BUF_BITSTREAM];
   for (uint32_t i = 0; i < count; ++i) {
      const uint64_t capacity =
         DecodeSubmitCapacityForCodec(codec, items[i].type, sliceCap, streamBytes);
      const unsigned v =
         DecodeAcceptVerdictOf(items[i].type, items[i].size, capacity, streams);
      if (v != DEC_ACCEPT_OK) {
         c.verdict = v;
         c.index = i;
         c.capacity = capacity;
         return c;
      }
      if (items[i].type == BUFFER_BITSTREAM)
         ++streams;
   }
   return c;
}

/* 执行阶段逐条描述拷进的落点：四种主要格式的图像参数与量化矩阵各一份副本、
 * H.264、HEVC 与 AV1 的片表副本、VP9 那一项片控制，加 VDPU121 旧格式的三种
 * 图像参数与量化矩阵（MPEG 系与 MPEG-4 共用 DXVA_QmatrixData）。调用方按编码
 * 格式填结构大小与指针，结束帧按同一组字段取用（H.264、HEVC 与 AV1 读 slices，
 * VP9 读 vp9Slice，旧格式读 slices）。 */
struct DecodeFrameCopies {
   DXVA_PicParams_H264    *pic;
   DXVA_Qmatrix_H264      *qm;
   DXVA_PicParams_HEVC    *hevcPic;
   DXVA_Qmatrix_HEVC      *hevcQm;
   DXVA_PicParams_VP9     *vp9Pic;
   DXVA_Slice_VPx_Short   *vp9Slice;
   DXVA_PicParams_AV1     *av1Pic;
   DXVA_PictureParameters *mpegPic;   /* MPEG-1/2 与 MPEG-2 and 1 */
   DXVA_QmatrixData       *mpegQm;    /* MPEG 系与 MPEG-4 共用 */
   DXVA_PicParams_MPEG4_PART2 *mpeg4Pic;
   DXVA_PicParams_VP8     *vp8Pic;
   uint8_t                *slices;     /* 片表副本 */
   uint64_t                sliceBytes; /* 片表副本的字节数 */
};

enum DecodeStoreVerdict {
   DEC_STORE_OK = 0,
   DEC_STORE_SLICE_TRUNCATED,  /* 片控制放不进片表副本 */
   DEC_STORE_VERDICT_COUNT
};

inline const char *
DecodeStoreVerdictName(unsigned verdict)
{
   switch (verdict) {
   case DEC_STORE_OK:              return "ok";
   case DEC_STORE_SLICE_TRUNCATED: return "sliceControl.size";
   default:                        return "unknown";
   }
}

/* 拷进目的结构与交来的字节数中较小的那一份：HEVC 的图像参数可能按范围扩展的
 * 大小交来（执行阶段按范围扩展结构的容量收下，结束帧按"范围扩展不支持"拒绝，
 * 与 D3D11 一侧相同），拷进的是公共结构的大小。 */
inline void
DecodeStoreInto(void *dst, size_t cap, const void *src, uint32_t size)
{
   memcpy(dst, src, (uint64_t)size < (uint64_t)cap ? size : cap);
}

/* 一条描述的内容拷进本帧的副本：执行阶段只有这一处拷贝，四种格式在这里分流，
 * 结束帧从同一组副本取用。
 *   · 图像参数与量化矩阵按目的结构的大小拷（四种格式各一份图像参数结构，量化
 *     矩阵 H.264 与 HEVC 各一份）；
 *   · 片控制按交来的字节数拷进片表副本；VP9 的片控制恰一项，直接进 vp9Slice，
 *     结束帧组库输入读的就是它（片表副本在 VP9 上不用）；
 *   · 码流由调用方拷进本帧作业槽的码流块，其余类型不进本函数。
 * 片控制放不进片表副本时返回 DEC_STORE_SLICE_TRUNCATED 并且不拷：调用方已按落点
 * 容量核过，正常走不到。 */
inline unsigned
DecodeStoreBuffer(const DecodeFrameCopies &to, unsigned family, uint32_t type,
                  const void *src, uint32_t size)
{
   switch (type) {
   case d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS:
      if (family == DEC_FAMILY_HEVC)
         DecodeStoreInto(to.hevcPic, sizeof *to.hevcPic, src, size);
      else if (family == DEC_FAMILY_VP9)
         DecodeStoreInto(to.vp9Pic, sizeof *to.vp9Pic, src, size);
      else if (family == DEC_FAMILY_AV1)
         DecodeStoreInto(to.av1Pic, sizeof *to.av1Pic, src, size);
      else
         DecodeStoreInto(to.pic, sizeof *to.pic, src, size);
      return DEC_STORE_OK;
   case d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX:
      if (family == DEC_FAMILY_HEVC)
         DecodeStoreInto(to.hevcQm, sizeof *to.hevcQm, src, size);
      else
         DecodeStoreInto(to.qm, sizeof *to.qm, src, size);
      return DEC_STORE_OK;
   case d3d10umd_viddec::BUFFER_SLICE_CONTROL:
      if (family == DEC_FAMILY_VP9) {
         DecodeStoreInto(to.vp9Slice, sizeof *to.vp9Slice, src, size);
         return DEC_STORE_OK;
      }
      if ((uint64_t)size > to.sliceBytes)
         return DEC_STORE_SLICE_TRUNCATED;
      memcpy(to.slices, src, size);
      return DEC_STORE_OK;
   default:
      return DEC_STORE_OK;
   }
}

/* 拷贝按编码格式（Codec 值）：旧格式一族里图像参数有三种结构（MPEG 系的
 * DXVA_PictureParameters、MPEG-4 的 DXVA_PicParams_MPEG4_PART2、VP8 的
 * DXVA_PicParams_VP8），量化矩阵 MPEG 系与 MPEG-4 共用 DXVA_QmatrixData（VP8
 * 没有量化矩阵，受理阶段已按容量 0 拒，走不到这里），片控制 MPEG 系与 VP8 都
 * 进片表副本（VP8 的容量恰一项）。其余格式按族取（DecodeStoreBuffer）。 */
inline unsigned
DecodeStoreBufferForCodec(const DecodeFrameCopies &to, unsigned codec,
                          uint32_t type, const void *src, uint32_t size)
{
   using namespace d3d10umd_vidcaps;

   if (CodecIsVdpu121((Codec)codec)) {
      switch (type) {
      case d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS:
         if (codec == (unsigned)CODEC_MPEG4_SP || codec == (unsigned)CODEC_MPEG4_ASP)
            DecodeStoreInto(to.mpeg4Pic, sizeof *to.mpeg4Pic, src, size);
         else if (codec == (unsigned)CODEC_VP8)
            DecodeStoreInto(to.vp8Pic, sizeof *to.vp8Pic, src, size);
         else
            DecodeStoreInto(to.mpegPic, sizeof *to.mpegPic, src, size);
         return DEC_STORE_OK;
      case d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX:
         DecodeStoreInto(to.mpegQm, sizeof *to.mpegQm, src, size);
         return DEC_STORE_OK;
      case d3d10umd_viddec::BUFFER_SLICE_CONTROL:
         if ((uint64_t)size > to.sliceBytes)
            return DEC_STORE_SLICE_TRUNCATED;
         memcpy(to.slices, src, size);
         return DEC_STORE_OK;
      default:
         return DEC_STORE_OK;
      }
   }
   return DecodeStoreBuffer(to, DecodeFamilyOfCodec(codec), type, src, size);
}

/* H.264 一帧的组库输入（表面号表、布局项与按片表改排的码流）是 D3D11 与 D3D9
 * 两侧共用的纯函数，在 VideoDecoderState.h；这里引名字，单测与调用方照旧按本命名
 * 空间取用。 */
using d3d10umd_viddec::H264BuildVerdict;
using d3d10umd_viddec::H264_BUILD_OK;
using d3d10umd_viddec::H264_BUILD_EMPTY_CURR;
using d3d10umd_viddec::H264_BUILD_SURFACE;
using d3d10umd_viddec::H264_BUILD_LAYOUT;
using d3d10umd_viddec::H264_BUILD_VERDICT_COUNT;
using d3d10umd_viddec::H264BuildVerdictName;
using d3d10umd_viddec::H264FrameBuild;
using d3d10umd_viddec::BuildH264FrameInput;

/* ---------------------------------------------------------------- */
/* 同步与出错                                                       */
/* ---------------------------------------------------------------- */

/* 一次等待的计划。wait 为真时 value 是要等的视频栅栏值；deviceLost 为真表示
 * 视频栅栏读回了 TDR 饱和值，这个点永远不会到，不等、由调用方按 D3D9 现行的
 * 设备丢失处理上报。GPU 等待与 CPU 等待都不设上限（CPU 等待经公共层的
 * VideoCoreCpuWait：等到完成或设备丢失）。 */
struct VideoWaitPlan
{
   bool     wait;
   bool     deviceLost;
   uint64_t value;
};

inline VideoWaitPlan
VideoWaitPlanOf(bool wait, uint64_t value)
{
   VideoWaitPlan plan;

   plan.wait = wait;
   plan.deviceLost = false;
   plan.value = wait ? value : 0u;
   return plan;
}

inline VideoWaitPlan
VideoWaitLost(void)
{
   VideoWaitPlan plan;

   plan.wait = false;
   plan.deviceLost = true;
   plan.value = 0u;
   return plan;
}

/* 3D 读取解码表面之前的等待（`Blt` 与拷贝的提交、`Present`，以及后续的视频
 * 处理）。submit_point 是这块表面最后一次解码的视频栅栏值（0 = 没有解码写过
 * 它），video_now 是本设备节点 1 的视频栅栏已完成值，waited_value 是这块表面
 * 上一次已经在 3D 上下文上排过等待的值（0 = 没排过）。四种情形不等：设备状态
 * 不是 OK（入口已被状态门挡下，不在这里重复上报）、解码没写过它、已完成值已到
 * 点、这个值已经排过等待（之后排进 3D 上下文的工作都在那次等待之后）。 */
inline VideoWaitPlan
VideoSyncBefore3DRead(uint64_t surface_fence, uint64_t video_now,
                      unsigned device_state, uint64_t waited_value)
{
   if (device_state != d3d10umd_d9lost::DEVICE_OK)
      return VideoWaitPlanOf(false, 0u);
   if (surface_fence == 0u)
      return VideoWaitPlanOf(false, 0u);
   if (surface_fence == UINT64_MAX || video_now == UINT64_MAX)
      return VideoWaitLost();
   if (video_now >= surface_fence)
      return VideoWaitPlanOf(false, 0u);
   if (waited_value == surface_fence)
      return VideoWaitPlanOf(false, 0u);
   return VideoWaitPlanOf(true, surface_fence);
}

/* Lock 之前 CPU 等待同一个值。每次锁前都判（没有"排过等待"的短路：CPU 等的
 * 是当前值，不是已排上的队列）。等到完成或设备丢失才放行，不设上限：到点照旧
 * 访问会读到解码之前的数据。DoNotWait 的锁遇到未满足的点由调用方回"还在画"，
 * 不阻塞。 */
inline VideoWaitPlan
VideoSyncBeforeCpuLock(uint64_t surface_fence, uint64_t video_now,
                       unsigned device_state)
{
   if (device_state != d3d10umd_d9lost::DEVICE_OK)
      return VideoWaitPlanOf(false, 0u);
   if (surface_fence == 0u)
      return VideoWaitPlanOf(false, 0u);
   if (surface_fence == UINT64_MAX || video_now == UINT64_MAX)
      return VideoWaitLost();
   if (video_now >= surface_fence)
      return VideoWaitPlanOf(false, 0u);
   return VideoWaitPlanOf(true, surface_fence);
}

/* 视频提交的结果，与公共层 VideoCore.h 的 VideoSubmitOutcome 逐值相同
 * （D3D9VideoDecode.cpp 用 static_assert 对齐）。 */
enum VideoOutcome {
   VIDEO_OUTCOME_OK = 0,
   VIDEO_OUTCOME_FAILED,
   VIDEO_OUTCOME_DEVICE_LOST,
};

inline const char *
VideoOutcomeName(unsigned outcome)
{
   switch (outcome) {
   case VIDEO_OUTCOME_OK:          return "ok";
   case VIDEO_OUTCOME_FAILED:      return "failed";
   case VIDEO_OUTCOME_DEVICE_LOST: return "device-lost";
   default:                        return "unknown";
   }
}

/* 提交之后要做的事。已提交不写；提交失败写一行、入口返回 E_FAIL；设备丢失写一行
 * 并按 D3D9 现行的设备丢失处理推进状态。设备状态不是 OK 时不再写（进入
 * LOST/REMOVED 的那一次已经写过一行，之后由状态门的计数回答）。 */
enum VideoSubmitReport {
   VIDEO_REPORT_NONE = 0,
   VIDEO_REPORT_FAILED,
   VIDEO_REPORT_DEVICE_LOST,
};

inline unsigned
VideoSubmitReportOf(unsigned outcome, unsigned device_state)
{
   if (outcome == VIDEO_OUTCOME_OK)
      return VIDEO_REPORT_NONE;
   if (device_state != d3d10umd_d9lost::DEVICE_OK)
      return VIDEO_REPORT_NONE;
   if (outcome == VIDEO_OUTCOME_FAILED)
      return VIDEO_REPORT_FAILED;
   return VIDEO_REPORT_DEVICE_LOST;
}

/* 设备丢失的发现路径（公共层 VideoCoreLostSink 的 reason 短词，见 VideoCore.h
 * 的几个回调点），位值即限频位的位。同一路只写第一次，之后只计数。 */
enum VideoLostPath {
   VIDEO_LOST_VM_FENCE = 1u << 0,         /* "vm-fence"：3D 的 VM 栅栏读回饱和值 */
   VIDEO_LOST_VM_FENCE_WAIT = 1u << 1,    /* "vm-fence-wait"：视频上下文等 3D 回 -ENODEV */
   VIDEO_LOST_VIDEO_FENCE = 1u << 2,      /* "video-fence"：视频栅栏读回饱和值 */
   VIDEO_LOST_VIDEO_FENCE_WAIT = 1u << 3, /* "video-fence-wait"：3D 等视频回 -ENODEV */
   VIDEO_LOST_SUBMIT = 1u << 4,           /* "submit"：提交回设备已移除的 NT 码 */
   VIDEO_LOST_OTHER = 1u << 5,            /* 认不出的短词（公共层新增回调点） */
   VIDEO_LOST_PATH_BITS = 6,
};

inline unsigned
VideoLostPathOf(const char *reason)
{
   if (!reason)
      return VIDEO_LOST_OTHER;
   if (strcmp(reason, "vm-fence") == 0)
      return VIDEO_LOST_VM_FENCE;
   if (strcmp(reason, "vm-fence-wait") == 0)
      return VIDEO_LOST_VM_FENCE_WAIT;
   if (strcmp(reason, "video-fence") == 0)
      return VIDEO_LOST_VIDEO_FENCE;
   if (strcmp(reason, "video-fence-wait") == 0)
      return VIDEO_LOST_VIDEO_FENCE_WAIT;
   if (strcmp(reason, "submit") == 0)
      return VIDEO_LOST_SUBMIT;
   return VIDEO_LOST_OTHER;
}

inline const char *
VideoLostPathName(unsigned path)
{
   switch (path) {
   case VIDEO_LOST_VM_FENCE:         return "vm-fence";
   case VIDEO_LOST_VM_FENCE_WAIT:    return "vm-fence-wait";
   case VIDEO_LOST_VIDEO_FENCE:      return "video-fence";
   case VIDEO_LOST_VIDEO_FENCE_WAIT: return "video-fence-wait";
   case VIDEO_LOST_SUBMIT:           return "submit";
   default:                          return "other";
   }
}

/* ---------------------------------------------------------------- */
/* 视频处理：建设备、设目标、一帧的核对与参数换算                   */
/* ---------------------------------------------------------------- */

/* 本节的判定与换算只依赖入参，D3D9VideoProcess.cpp 按它写原因、填绘制层的
 * 处理状态（VideoProcessorState.h 的 OutputState、StreamState 与几何换算）。
 * 绘制本身在公共层（VideoCore.h 的 VideoCoreVpBlt），与 D3D11 的视频处理器
 * 同一份实现。 */

/* DXVA2 的扩展格式（DXVADDI_EXTENDEDFORMAT 的 Value 字）的字段位置
 * [SDK: um/d3dumddi.h 的 DXVADDI_EXTENDEDFORMAT]：SampleFormat 8 位、VideoChromaSubsampling
 * 4 位、NominalRange 3 位、VideoTransferMatrix 3 位、VideoLighting 4 位、
 * VideoPrimaries 5 位、VideoTransferFunction 5 位，低位在前。 */
inline uint32_t
VpExtSampleFormat(uint32_t value)
{
   return value & 0xFFu;
}

inline uint32_t
VpExtChromaSubsampling(uint32_t value)
{
   return (value >> 8) & 0x0Fu;
}

inline uint32_t
VpExtNominalRange(uint32_t value)
{
   return (value >> 12) & 0x07u;
}

inline uint32_t
VpExtTransferMatrix(uint32_t value)
{
   return (value >> 15) & 0x07u;
}

inline uint32_t
VpExtLighting(uint32_t value)
{
   return (value >> 18) & 0x0Fu;
}

inline uint32_t
VpExtPrimaries(uint32_t value)
{
   return (value >> 22) & 0x1Fu;
}

inline uint32_t
VpExtTransferFunction(uint32_t value)
{
   return (value >> 27) & 0x1Fu;
}

/* 主流样本的格式 [SDK: um/d3dumddi.h 的 DXVADDI_SampleFormat]：0 未定、2 逐行帧、3 隔行帧顶场
 * 在前、4 隔行帧底场在前、5 单场（偶场）、6 单场（奇场）、7 子流。逐行设备不做
 * 去隔行，隔行的四种由 bob 设备按场取行（见下面的 VpFieldOf）；7 是子流，主流
 * 不收；其余取值不在枚举里。 */
enum VpSampleVerdict {
   VP_SAMPLE_OK = 0,
   VP_SAMPLE_UNKNOWN_VALUE,
   VP_SAMPLE_SUBSTREAM,
   VP_SAMPLE_VERDICT_COUNT
};

inline unsigned
VpSampleVerdictOf(uint32_t sample_format)
{
   switch (sample_format) {
   case 0:  /* DXVADDI_SampleUnknown：按逐行处理 */
   case 2:  /* DXVADDI_SampleProgressiveFrame */
   case 3:  /* DXVADDI_SampleFieldInterleavedEvenFirst */
   case 4:  /* DXVADDI_SampleFieldInterleavedOddFirst */
   case 5:  /* DXVADDI_SampleFieldSingleEven */
   case 6:  /* DXVADDI_SampleFieldSingleOdd */
      return VP_SAMPLE_OK;
   case 7:  /* DXVADDI_SampleSubStream */
      return VP_SAMPLE_SUBSTREAM;
   default:
      return VP_SAMPLE_UNKNOWN_VALUE;
   }
}

inline const char *
VpSampleVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_SAMPLE_OK:            return "ok";
   case VP_SAMPLE_SUBSTREAM:     return "substream";
   default:                      return "sample-format";
   }
}

/* 样本格式换成绘制层的帧格式（VideoProcessorState.h 的 FrameFormat）：
 * 0 与 2 逐行，3 与 5 顶场在前，4 与 6 底场在前。 */
inline uint32_t
VpFrameFormatOf(uint32_t sample_format)
{
   switch (sample_format) {
   case 3:
   case 5:
      return d3d10umd_vidvp::kFrameFormatInterlacedTopFieldFirst;
   case 4:
   case 6:
      return d3d10umd_vidvp::kFrameFormatInterlacedBottomFieldFirst;
   default:
      return d3d10umd_vidvp::kFrameFormatProgressive;
   }
}

/* 子流样本的格式：只有 7（DXVADDI_SampleSubStream）收。 */
inline bool
VpSubStreamSampleOk(uint32_t sample_format)
{
   return sample_format == 7u;
}

/* 建视频处理设备收下的声明上限：DXVA2 一次处理最多 16 个样本，主流一个加
 * 子流最多 15 个。声明的上限只是"最多可能
 * 送来多少个子流"，每次处理的子流数可以不同，
 * 不是拒绝建立的条件；实际能合成的子流数在每次处理时按能力上限核对。 */
static const uint32_t VP_CREATE_MAX_SUBSTREAMS = 15u;

/* 驱动能合成的子流上限：主流加子流共 8 路，与绘制层的 kMaxStreams 同值
 * （DXVA-HD 能力的 MaxInputStreams 报同一上限）。 */
static const uint32_t VP_CAP_SUBSTREAMS = 7u;

/* 建立时核对声明的子流上限：0～15 收下，超过按 substreams 拒绝。 */
inline bool
VpCreateMaxSubStreamsOk(uint32_t max_substreams)
{
   return max_substreams <= VP_CREATE_MAX_SUBSTREAMS;
}

/* 源样本数与子流上限：主流一个，其余是子流，即样本数不超过上限加一。处理时
 * 上限给能力上限（VP_CAP_SUBSTREAMS），不给应用声明的值。 */
inline bool
VpSubStreamCountOk(uint32_t num_src_surfaces, uint32_t max_substreams)
{
   return num_src_surfaces >= 1u && num_src_surfaces <= max_substreams + 1u;
}

/* 子流的格式：能力表报的九种（D3D9VideoCaps.h 的 VpSubStreamFormatAt，由 D3D11
 * 的输入格式表生成：四种视频格式与五种 RGB）。子流是叠加的一层，绘制路径与主流
 * 相同。 */
inline bool
VpSubStreamFormatAccepted(uint32_t format)
{
   for (unsigned i = 0; i < d3d10umd_d9vcaps::VpSubStreamFormatCount(); ++i)
      if (d3d10umd_d9vcaps::VpSubStreamFormatAt(i) == format)
         return true;
   return false;
}

/* 一个子流样本的核对：资源非空、格式是九种之一、子资源号在层数之内、样本格式
 * 是 7。日志带流号，原因短词按第一次不成立的一项写。 */
struct VpSubStreamCheck
{
   bool resource;
   bool format_ok;
   bool sub_ok;
   bool sample_ok;
};

enum VpSubStreamVerdict {
   VP_SUBSTREAM_OK = 0,
   VP_SUBSTREAM_NO_RESOURCE,
   VP_SUBSTREAM_BAD_FORMAT,
   VP_SUBSTREAM_BAD_SUB,
   VP_SUBSTREAM_BAD_SAMPLE,
   VP_SUBSTREAM_VERDICT_COUNT
};

inline unsigned
VpSubStreamVerdictOf(const VpSubStreamCheck &check)
{
   if (!check.resource)
      return VP_SUBSTREAM_NO_RESOURCE;
   if (!check.format_ok)
      return VP_SUBSTREAM_BAD_FORMAT;
   if (!check.sub_ok)
      return VP_SUBSTREAM_BAD_SUB;
   if (!check.sample_ok)
      return VP_SUBSTREAM_BAD_SAMPLE;
   return VP_SUBSTREAM_OK;
}

inline const char *
VpSubStreamVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_SUBSTREAM_OK:            return "ok";
   case VP_SUBSTREAM_NO_RESOURCE:   return "no-resource";
   case VP_SUBSTREAM_BAD_FORMAT:    return "format";
   case VP_SUBSTREAM_BAD_SUB:       return "SrcSubResourceIndex";
   default:                         return "sample-format";
   }
}

/* 样本的场序提示：DXVADDI_VIDEOSAMPLEFLAGS 的 SampleData 高 16 位
 * [SDK: um/d3dumddi.h 的 DXVADDI_VIDEOSAMPLEFLAGS]。RFF_TFF_PRESENT 为 0 时 RFF 与 TFF 无效
 * [推断]（SDK 头只定义这三个常量，未写这条规则）；为 1 时 RFF 要求重复第一
 * 场，TFF 表示顶场在时间上在前。本驱动一个输入帧产生一个输出帧（bob），不
 * 重复场；TFF 与样本格式给出的场序不一致时以样本格式为准，两者各写一次未
 * 生效。 */
static const uint32_t VP_SAMPLEDATA_RFF = 0x0001u;
static const uint32_t VP_SAMPLEDATA_TFF = 0x0002u;
static const uint32_t VP_SAMPLEDATA_RFF_TFF_PRESENT = 0x0004u;

inline uint32_t
VpSampleData(uint32_t flags_value)
{
   return (flags_value >> 16) & 0xFFFFu;
}

/* RFF 与 TFF 是否有效：RFF_TFF_PRESENT 为 1 时这两位才有意义。 */
inline bool
VpSampleDataPresent(uint32_t sample_data)
{
   return (sample_data & VP_SAMPLEDATA_RFF_TFF_PRESENT) != 0;
}

inline bool
VpSampleDataRepeat(uint32_t sample_data)
{
   return (sample_data & VP_SAMPLEDATA_RFF) != 0;
}

/* TFF 与帧格式的场序一致：顶场在前要求 TFF 置位，底场在前要求 TFF 为 0；
 * 逐行的帧格式不看这一位。 */
inline bool
VpSampleDataAgrees(uint32_t sample_data, uint32_t frame_format)
{
   if (frame_format == d3d10umd_vidvp::kFrameFormatInterlacedTopFieldFirst)
      return (sample_data & VP_SAMPLEDATA_TFF) != 0;
   if (frame_format == d3d10umd_vidvp::kFrameFormatInterlacedBottomFieldFirst)
      return (sample_data & VP_SAMPLEDATA_TFF) == 0;
   return true;
}

/* 一场的选择。逐行设备（DXVADDI_VideoProcProgressiveDevice）不做去隔行，收到
 * 隔行的样本按原因拒绝；bob 设备（DXVADDI_VideoProcBobDevice）按场取行：
 *   · 交错的帧（3、4）一帧含两场，按输出帧的时刻 TargetFrame 选一场：它早于
 *     样本的中点（Start 与 End 之间）取第一场，否则取第二场；时长不大于 0 时
 *     取第一场并记下（no_duration）。
 *   · 单场样本（5、6）只有一场，直接取它。
 *   · 逐行样本（0、2）不取场。
 * frame_format 与 output_index 交给绘制层的 ResolveDeinterlace（与 D3D11 一侧
 * 同一份规则）：顶场在前时第一场是顶场，底场在前时第一场是底场。 */
enum VpFieldVerdict {
   VP_FIELD_OK = 0,
   VP_FIELD_BAD_SAMPLE_FORMAT,
   VP_FIELD_PROGRESSIVE_DEVICE,
   VP_FIELD_VERDICT_COUNT
};

struct VpFieldPlan
{
   bool     valid;
   unsigned verdict;
   uint32_t frame_format;   /* VideoProcessorState.h 的 FrameFormat */
   uint32_t output_index;   /* 0 第一场，1 第二场 */
   bool     interlaced;     /* 隔行样本：绘制层按场取行 */
   bool     interleaved;    /* 交错的帧：一帧含两场 */
   bool     no_duration;    /* 交错的帧时长不大于 0，取第一场 */
};

inline const char *
VpFieldVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_FIELD_OK:                 return "ok";
   case VP_FIELD_BAD_SAMPLE_FORMAT:  return "sample-format";
   default:                          return "interlaced";
   }
}

inline VpFieldPlan
VpFieldOf(uint32_t sample_format, bool bob_device, int64_t start, int64_t end,
          int64_t target_frame)
{
   VpFieldPlan plan;

   plan.valid = true;
   plan.verdict = VP_FIELD_OK;
   plan.frame_format = VpFrameFormatOf(sample_format);
   plan.output_index = 0;
   plan.interlaced = false;
   plan.interleaved = false;
   plan.no_duration = false;

   if (sample_format != 0u && sample_format != 2u &&
       (sample_format < 3u || sample_format > 6u)) {
      plan.valid = false;
      plan.verdict = VP_FIELD_BAD_SAMPLE_FORMAT;
      return plan;
   }
   if (sample_format == 0u || sample_format == 2u)
      return plan;

   plan.interlaced = true;
   if (!bob_device) {
      plan.valid = false;
      plan.verdict = VP_FIELD_PROGRESSIVE_DEVICE;
      return plan;
   }
   if (sample_format == 3u || sample_format == 4u) {
      plan.interleaved = true;
      if (end > start) {
         const int64_t middle = start + (end - start) / 2;
         plan.output_index = target_frame >= middle ? 1u : 0u;
      } else {
         plan.no_duration = true;
      }
   }
   return plan;
}

/* 一次处理里的三帧：自适应去隔行要当前帧、上一帧与下一帧三张输入，它们在样本
 * 数组里的下标由下面两个函数选。下标 -1 表示这一帧取不到。 */
struct D3D9SampleView
{
   uint32_t sample_format;   /* DXVADDI_EXTENDEDFORMAT 的低 8 位 SampleFormat */
   int64_t  start;           /* DXVADDI_VIDEOSAMPLE::Start */
   int64_t  end;             /* DXVADDI_VIDEOSAMPLE::End */
};

struct D3D9DeintPick
{
   int cur;      /* 当前帧 */
   int past;     /* 上一帧 */
   int future;   /* 下一帧 */
};

/* 主流样本数：数组前部连续的非子流样本（SampleFormat 7 是子流，排在主流之后
 * [参考: ext-src/ms-win32-medfound/desktop-src/medfound/dxva-video-processing.md:521]），
 * 一个也没有时返回 0。 */
inline uint32_t
D3D9MainStreamCount(const D3D9SampleView *s, uint32_t n)
{
   uint32_t count = 0;

   while (count < n && s[count].sample_format != 7u)
      count++;
   return count;
}

/* 按输出帧的时刻（D3DDDIARG_VIDEOPROCESSBLT 的 TargetFrame）在样本数组里选当前
 * 帧与过去、将来帧 [参考: ext-src/ms-win32-medfound/desktop-src/medfound/
 * dxva-video-processing.md:521-584（主流样本按时间次序排在数组前部，示例 3 与
 * 示例 4 的次序）]：
 *   · 当前帧：主流样本里覆盖 target 的那一个（Start ≤ target < End，与按样本时刻
 *     选场号的同一口径；边界归后一个样本）。序列开头的 Unknown 样本 Start 与 End
 *     都写 0，覆盖不到 target；此时取起点不晚于 target 的最后一个，全部晚于 target
 *     时取第 0 个。
 *   · 过去帧取当前帧前一个主流样本、将来帧取后一个。没有、下标越界或那一个的样本
 *     格式是 DXVA2_SampleUnknown（0，缺的参考样本仍要占数组位置 [参考: 同文件:528]）
 *     时记 -1：调用方按参考帧不够退返回 bob。
 * 子流样本不参与（DXVA2 的参考帧只取自主流）。数组里一个主流样本都没有时三项都
 * 记 -1。 */
inline D3D9DeintPick
D3D9PickRefSamples(const D3D9SampleView *s, uint32_t n, int64_t target)
{
   D3D9DeintPick pick;
   uint32_t main, cur, i;

   pick.cur = -1;
   pick.past = -1;
   pick.future = -1;
   if (s == NULL || n == 0u)
      return pick;
   main = D3D9MainStreamCount(s, n);
   if (main == 0u)
      return pick;

   /* 覆盖 target 的样本优先，边界归后一个样本。 */
   cur = 0u;
   for (i = 0; i < main; i++) {
      if (s[i].start <= target && target < s[i].end) {
         cur = i;
         break;
      }
   }
   if (i == main) {
      /* 没有样本覆盖 target（序列开头）：取起点不晚于 target 的最后一个。 */
      cur = 0u;
      for (i = 0; i < main; i++)
         if (s[i].start <= target)
            cur = i;
   }

   pick.cur = (int)cur;
   if (cur > 0u && s[cur - 1u].sample_format != 0u)
      pick.past = (int)(cur - 1u);
   if (cur + 1u < main && s[cur + 1u].sample_format != 0u)
      pick.future = (int)(cur + 1u);
   return pick;
}

/* DXVA-HD 的参考帧下标：一路流的过去与将来帧数组按时间次序排，过去取最后一项
 * （PastFrames − 1）、将来取第一项（0）。帧数为 0 时那一项记缺失
 * （kHdRefMissing），引用它之前先判；两边都有时回真。 */
enum { kHdRefMissing = 0xFFFFFFFFu };

inline bool
HdPickRefFrames(uint32_t past_frames, uint32_t future_frames,
                uint32_t *past_index, uint32_t *future_index)
{
   *past_index = past_frames != 0u ? past_frames - 1u : (uint32_t)kHdRefMissing;
   *future_index = future_frames != 0u ? 0u : (uint32_t)kHdRefMissing;
   return past_frames != 0u && future_frames != 0u;
}

/* 扩展格式的矩阵与标称范围换成 11.1 版颜色空间字（VideoProcessorState.h 的
 * ColorSpace11 位布局），交给绘制层算颜色矩阵。DXVA2 只有矩阵与范围两项能
 * 表达：11.1 版的结构没有原色、传输特性、光照与色度采样位置字段，这四项
 * 记下但不参与换算（原色与传输特性由矩阵决定，采样位置按 11.1 版的
 * "水平左、垂直居中"）。
 *
 * is_rgb 为真时（RGB 子流）范围按 DXVA2 的标称范围折成 RGB 范围：1（0～255）
 * 与 0（未定）取全范围，2（16～235）取限范围；矩阵位不参与（11.1 版的 RGB
 * 颜色空间没有矩阵，MapColorSpace11 按格式取 RGB 矩阵），因此 SMPTE240M 在
 * RGB 子流上照收。is_rgb 为假时（YUV 格式）按矩阵与标称范围换算。
 *
 * 矩阵 [SDK: um/d3dumddi.h 的 DXVADDI_VideoTransferMatrix]：0 未定与 2 BT.601 取 BT.601（位 0），
 * 1 BT.709 取 BT.709（位 1），3 SMPTE240M 没有对应的一档。范围
 * [SDK: um/d3dumddi.h 的 DXVADDI_NominalRange]：0 未定与 2（16～235）取限范围，1（0～255）
 * 取全范围，3（48～208）没有对应的一档。 */
enum VpExtVerdict {
   VP_EXT_OK = 0,
   VP_EXT_BAD_MATRIX,
   VP_EXT_BAD_RANGE,
   VP_EXT_VERDICT_COUNT
};

struct VpExtColorSpace
{
   bool     valid;
   unsigned verdict;
   uint32_t color_space11;
};

inline VpExtColorSpace
VpExtColorSpaceOf(uint32_t value, bool is_rgb = false)
{
   VpExtColorSpace out;

   out.valid = false;
   out.verdict = VP_EXT_OK;
   out.color_space11 = 0;
   const uint32_t matrix = VpExtTransferMatrix(value);
   const uint32_t range = VpExtNominalRange(value);
   if (!is_rgb && matrix == 3u) {
      out.verdict = VP_EXT_BAD_MATRIX;
      return out;
   }
   if (range == 3u) {
      out.verdict = VP_EXT_BAD_RANGE;
      return out;
   }
   if (is_rgb) {
      const uint32_t rgb_reduced = range == 2u ? 1u : 0u;
      out.color_space11 =
         d3d10umd_vidvp::MakeColorSpace11(0u, rgb_reduced, 0u, 0u, 0u).bits;
   } else {
      const uint32_t matrix_bit = matrix == 1u ? 1u : 0u;
      const uint32_t nominal = range == 1u ? 2u : 1u;
      out.color_space11 =
         d3d10umd_vidvp::MakeColorSpace11(0u, 0u, matrix_bit, 0u, nominal).bits;
   }
   out.valid = true;
   return out;
}

inline const char *
VpExtVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_EXT_OK:         return "ok";
   case VP_EXT_BAD_MATRIX: return "matrix";
   default:                return "range";
   }
}

/* D3DDDIFORMAT 值换成绘制层的 DXGI 格式值（VideoProcessorState.h 的格式表）：
 * 四种视频格式与五种 RGB 格式；不是这九种时返回 0。主流只收四种视频格式，
 * RGB 只作子流，两种用途共用 D3D9VideoCaps.h 的同一张配对表
 * （VP_FORMAT_PAIRS）。 */
inline uint32_t
VpDxgiFormatOf(uint32_t format)
{
   return d3d10umd_d9vcaps::VpDxgiOfD3d9(format);
}

/* 16.16 定点（DXVADDI_FIXED32 [SDK: um/d3dumddi.h 的 DXVADDI_FIXED32]）换成浮点。 */
inline float
VpFixedToFloat(int32_t fixed)
{
   return (float)fixed / 65536.0f;
}

/* RECT 的四个边换成绘制层的矩形（同布局：四个 int32，单位像素）。 */
inline d3d10umd_vidvp::Rect
VpRectOf(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
   return d3d10umd_vidvp::MakeRect(left, top, right, bottom);
}

/* DXVA2 一次 blt 的逐 blt 字段与逐样本字段换成绘制层的处理状态。
 * DDI 结构 D3DDDIARG_VIDEOPROCESSBLT 与 DXVADDI_VIDEOSAMPLE 每次都带完整的
 * TargetRect、BackgroundColor、Alpha 与 SrcRect、DstRect、PlanarAlpha
 * [SDK: um/d3dumddi.h 的 D3DDDIARG_VIDEOPROCESSBLT 与 DXVADDI_VIDEOSAMPLE]，运行时由应用层每次给的全量取值
 * 填写 [SDK: um/dxva2api.h 的 DXVA2 结构]；*Changed 位只说明与上一次相比
 * 是否变化，不说明字段是否有效。两个函数因此一律取本次的字段，不看 Changed
 * 位，也不跨 blt 保存。 */
struct VpBltOutputFields {
   uint32_t             colorSpace;  /* 目标扩展格式换出的 11.1 版颜色空间字 */
   d3d10umd_vidvp::Rect targetRect;
   uint16_t             backgroundY; /* DXVADDI_AYUVSAMPLE16 的三个分量 */
   uint16_t             backgroundCb;
   uint16_t             backgroundCr;
   int32_t              alpha;       /* Alpha 的 16.16 定点 */
};

/* 输出状态：目标矩形启用；背景色是 AYUV 的 16 位样本，三个分量都按满量程
 * 65535 归一化 （SDK 头未写 8 位内容的放大方式，按 16 位样本的满量程取）[推断]；
 * blt 的 alpha 是整个输出表面的平面 alpha，由背景层写进输出的 alpha 通道（绘制
 * 层只让背景层写 alpha），按 alpha 填充的"取背景 alpha"一档表达 [推断：DXVA2
 * 没有 alpha 填充模式，SDK 头只写这是输出的平面 alpha]。alpha 裁到 [0, 1]，
 * 裁过时回真（调用方写一次未生效）。out 先由调用方按 InitOutputState 填缺省。 */
inline bool
VpOutputStateOf(const VpBltOutputFields &in, d3d10umd_vidvp::OutputState *out)
{
   out->color_space = in.colorSpace;
   out->target_rect_enable = true;
   out->target_rect = in.targetRect;
   out->background_valid = true;
   out->background_ycbcr = true;
   out->background_color.r = (float)in.backgroundY / 65535.0f;
   out->background_color.g = (float)in.backgroundCb / 65535.0f;
   out->background_color.b = (float)in.backgroundCr / 65535.0f;
   out->alpha_fill_mode = d3d10umd_vidvp::kAlphaFillBackground;
   const float alpha = VpFixedToFloat(in.alpha);
   out->background_color.a = d3d10umd_vidvp::ClampAlpha(alpha);
   return d3d10umd_vidvp::CheckAlpha(alpha) != d3d10umd_vidvp::kAlphaInRange;
}

/* 一路样本（主流或子流）的流状态：帧格式与颜色空间由调用方核过后给出，源矩形、
 * 目标矩形与平面 alpha 一律启用、取本次的字段。平面 alpha 裁到 [0, 1]，裁过时
 * 回真。ss 先由调用方按 InitStreamState 填缺省（主流的滤镜由调用方另填）。 */
inline bool
VpSampleStreamStateOf(uint32_t frameFormat, uint32_t colorSpace,
                      const d3d10umd_vidvp::Rect &srcRect,
                      const d3d10umd_vidvp::Rect &dstRect, int32_t planarAlpha,
                      d3d10umd_vidvp::StreamState *ss)
{
   ss->frame_format = frameFormat;
   ss->color_space = colorSpace;
   ss->source_rect_enable = true;
   ss->source_rect = srcRect;
   ss->dest_rect_enable = true;
   ss->dest_rect = dstRect;
   ss->alpha_enable = true;
   const float alpha = VpFixedToFloat(planarAlpha);
   ss->alpha = d3d10umd_vidvp::ClampAlpha(alpha);
   return d3d10umd_vidvp::CheckAlpha(alpha) != d3d10umd_vidvp::kAlphaInRange;
}

/* 一项 ProcAmp 的 16.16 取值换成绘制层的滤镜整数取值：滤镜的范围与乘数取
 * VideoProcessorState.h 的 GetFilterRange（亮度 -100～100、对比度 0～200、
 * 色调 -180～180、饱和度 0～200，乘数依次 0.01、0.01、1、0.01）。越界的
 * 取值裁到范围，*clamped 记下裁过；绘制层按范围裁，日志写原值。 */
inline int32_t
VpFixedToLevel(int32_t fixed, unsigned filter, bool *clamped)
{
   const d3d10umd_vidvp::FilterRange range =
      d3d10umd_vidvp::GetFilterRange(filter);
   const double unit = 65536.0 * (double)range.multiplier;
   const double value = (double)fixed / unit;
   int32_t level = (int32_t)(value >= 0.0 ? value + 0.5 : value - 0.5);

   if (level < range.minimum) {
      level = range.minimum;
      *clamped = true;
   } else if (level > range.maximum) {
      level = range.maximum;
      *clamped = true;
   }
   return level;
}

/* DXVADDI_PROCAMPVALUES 的四项 16.16 定点 [SDK: um/d3dumddi.h 的 DXVADDI_PROCAMPVALUES]。
 * 字段次序与 SDK 结构相同，D3D9VideoProcess.cpp 按字节拷进来。 */
struct ProcAmpFixed
{
   int32_t brightness;
   int32_t contrast;
   int32_t hue;
   int32_t saturation;
};

/* 四项 ProcAmp 换成绘制层的滤镜取值。 */
struct VpProcAmp
{
   int32_t brightness;
   int32_t contrast;
   int32_t hue;
   int32_t saturation;
   bool    clamped;
};

inline VpProcAmp
VpProcAmpOf(const ProcAmpFixed &fixed)
{
   VpProcAmp out;

   out.clamped = false;
   out.brightness = VpFixedToLevel(fixed.brightness,
                                   d3d10umd_vidvp::kFilterIndexBrightness,
                                   &out.clamped);
   out.contrast = VpFixedToLevel(fixed.contrast,
                                 d3d10umd_vidvp::kFilterIndexContrast,
                                 &out.clamped);
   out.hue = VpFixedToLevel(fixed.hue, d3d10umd_vidvp::kFilterIndexHue,
                            &out.clamped);
   out.saturation = VpFixedToLevel(fixed.saturation,
                                   d3d10umd_vidvp::kFilterIndexSaturation,
                                   &out.clamped);
   return out;
}

/* 建视频处理设备的核对。guid_known 是设备 GUID 是两个之一，format_ok 是
 * 主流格式是四种视频格式之一，rt_ok 是渲染目标格式是六种输出格式之一，
 * substreams_ok 是声明的子流上限在 0～15（DXVA2 一次处理最多主流一个加子流
 * 15 个；驱动能合成的子流数是能力上限 7，在每次处理时核对）。 */
struct VpDeviceCheck
{
   bool guid_known;
   bool format_ok;
   bool rt_ok;
   bool substreams_ok;
};

enum VpDeviceVerdict {
   VP_DEVICE_OK = 0,
   VP_DEVICE_UNKNOWN_GUID,
   VP_DEVICE_BAD_FORMAT,
   VP_DEVICE_BAD_RT_FORMAT,
   VP_DEVICE_TOO_MANY_SUBSTREAMS,
   VP_DEVICE_VERDICT_COUNT
};

inline unsigned
VpDeviceVerdictOf(const VpDeviceCheck &check)
{
   if (!check.guid_known)
      return VP_DEVICE_UNKNOWN_GUID;
   if (!check.format_ok)
      return VP_DEVICE_BAD_FORMAT;
   if (!check.rt_ok)
      return VP_DEVICE_BAD_RT_FORMAT;
   if (!check.substreams_ok)
      return VP_DEVICE_TOO_MANY_SUBSTREAMS;
   return VP_DEVICE_OK;
}

inline const char *
VpDeviceVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_DEVICE_OK:                  return "ok";
   case VP_DEVICE_UNKNOWN_GUID:        return "unknown-guid";
   case VP_DEVICE_BAD_FORMAT:          return "format";
   case VP_DEVICE_BAD_RT_FORMAT:       return "rt-format";
   default:                            return "substreams";
   }
}

/* 设视频处理渲染目标的核对。device 是 hVideoProcess 是本类对象（设备存在）；
 * frame_open 是已经进了 BeginFrame（运行时的规则：设目标只能在 BeginFrame 与
 * EndFrame 之外）；resource 是目标资源句柄
 * 非空，format_ok 是它的格式是六种输出格式之一，usage_ok 是资源带
 * VideoProcessRenderTarget 或 RenderTarget 位（驱动文档列出的三种可用输出表面），sub_ok 是
 * 子资源号在层数之内。 */
struct VpTargetCheck
{
   bool device;
   bool frame_open;
   bool resource;
   bool format_ok;
   bool usage_ok;
   bool sub_ok;
};

enum VpTargetVerdict {
   VP_TARGET_OK = 0,
   VP_TARGET_NO_DEVICE,
   VP_TARGET_IN_FRAME,
   VP_TARGET_NO_RESOURCE,
   VP_TARGET_BAD_FORMAT,
   VP_TARGET_BAD_USAGE,
   VP_TARGET_BAD_SUB,
   VP_TARGET_VERDICT_COUNT
};

inline unsigned
VpTargetVerdictOf(const VpTargetCheck &check)
{
   if (!check.device)
      return VP_TARGET_NO_DEVICE;
   if (check.frame_open)
      return VP_TARGET_IN_FRAME;
   if (!check.resource)
      return VP_TARGET_NO_RESOURCE;
   if (!check.format_ok)
      return VP_TARGET_BAD_FORMAT;
   if (!check.usage_ok)
      return VP_TARGET_BAD_USAGE;
   if (!check.sub_ok)
      return VP_TARGET_BAD_SUB;
   return VP_TARGET_OK;
}

inline const char *
VpTargetVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_TARGET_OK:          return "ok";
   case VP_TARGET_NO_DEVICE:   return "no-device";
   case VP_TARGET_IN_FRAME:    return "frame-open";
   case VP_TARGET_NO_RESOURCE: return "no-resource";
   case VP_TARGET_BAD_FORMAT:  return "rt-format";
   case VP_TARGET_BAD_USAGE:   return "surface-usage";
   default:                    return "SubResourceIndex";
   }
}

/* 一次 VideoProcessBlt 的核对。device 是 hVideoProcess 为本设备的 DXVA2 视频处理
 * 设备（与设目标、开始帧与结束帧同一第一项）；frame_open 是在 BeginFrame 与 EndFrame 之间
 * （运行时的规则：处理帧只在这段里 ）；
 * target 是已经设过渲染目标；sources 是源样本数非 0；source_ok 是主流样本的
 * 资源是视频格式表面（主流只收四种视频格式）；source_sub_ok 是它的子资源号在
 * 层数之内；substreams 是本次子流数（样本数减一）不超过能力上限（主流加子流
 * 共 8 路；应用声明的上限不参与，每次处理的子流数可以不同）。子流样本本身的
 * 核对在 VpSubStreamVerdictOf。 */
struct VpBltCheck
{
   bool device;
   bool frame_open;
   bool target;
   bool sources;
   bool source_ok;
   bool source_sub_ok;
   bool substreams;
};

enum VpBltVerdict {
   VP_BLT_OK = 0,
   VP_BLT_NO_DEVICE,
   VP_BLT_NO_FRAME,
   VP_BLT_NO_TARGET,
   VP_BLT_NO_SOURCE,
   VP_BLT_SOURCE,
   VP_BLT_SOURCE_SUB,
   VP_BLT_SUBSTREAMS,
   VP_BLT_VERDICT_COUNT
};

inline unsigned
VpBltVerdictOf(const VpBltCheck &check)
{
   if (!check.device)
      return VP_BLT_NO_DEVICE;
   if (!check.frame_open)
      return VP_BLT_NO_FRAME;
   if (!check.target)
      return VP_BLT_NO_TARGET;
   if (!check.sources)
      return VP_BLT_NO_SOURCE;
   if (!check.source_ok)
      return VP_BLT_SOURCE;
   if (!check.source_sub_ok)
      return VP_BLT_SOURCE_SUB;
   if (!check.substreams)
      return VP_BLT_SUBSTREAMS;
   return VP_BLT_OK;
}

inline const char *
VpBltVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VP_BLT_OK:            return "ok";
   case VP_BLT_NO_DEVICE:     return "no-device";
   case VP_BLT_NO_FRAME:      return "frame-closed";
   case VP_BLT_NO_TARGET:     return "no-render-target";
   case VP_BLT_NO_SOURCE:     return "NumSrcSurfaces";
   case VP_BLT_SOURCE:        return "source-surface";
   case VP_BLT_SOURCE_SUB:    return "SrcSubResourceIndex";
   default:                   return "substreams";
   }
}

/* ---------------------------------------------------------------- */
/* DXVA-HD：处理器与状态                                             */
/* ---------------------------------------------------------------- */

/* DXVA-HD 的处理器 GUID 与视频处理设备的两个 GUID 相同（D3D9VideoCaps.h 的
 * VpGuidIndex 按同一对 16 字节比对）：DXVA-HD 的处理器 GUID 由驱动自定，取
 * 同一对之后 CreateVideoProcessor 与 GETVPCUSTOMRATES 都按同一对核。最多 8 路
 * 输入流（主流加 7 个子流），与能力表的 MaxInputStreams、MaxStreamStates 同值。 */
static const uint32_t HD_MAX_STREAMS = 8u;

/* 矩形与尺寸的上限：D3D9 的渲染目标不超过驱动报的 MaxTextureWidth 与
 * MaxTextureHeight（16384，D3D9Adapter.cpp 的 D3D9FillCaps）。设状态时输出表面
 * 还没有给出，按这个上限先核一遍；越过的矩形在绘制时也不可能落在表面内。 */
static const int32_t HD_MAX_EXTENT = 16384;

/* blt 状态的值 [SDK: um/d3dumddi.h 的 DXVAHDDDI_BLT_STATE]（DXVAHDDDI_BLT_STATE），与应用层
 * um/dxvahd.h 的同名枚举同值。 */
static const uint32_t HD_BLT_STATE_TARGET_RECT = 0u;
static const uint32_t HD_BLT_STATE_BACKGROUND_COLOR = 1u;
static const uint32_t HD_BLT_STATE_OUTPUT_COLOR_SPACE = 2u;
static const uint32_t HD_BLT_STATE_ALPHA_FILL = 3u;
static const uint32_t HD_BLT_STATE_CONSTRICTION = 4u;
static const uint32_t HD_BLT_STATE_PRIVATE = 1000u;

/* 流状态的值 [SDK: um/d3dumddi.h 的 DXVAHDDDI_STREAM_STATE]（DXVAHDDDI_STREAM_STATE）。应用层的
 * DXVAHD_STREAM_STATE_D3DFORMAT（0）在 DDI 里没有对应值，本驱动不接。 */
static const uint32_t HD_STREAM_STATE_FRAME_FORMAT = 1u;
static const uint32_t HD_STREAM_STATE_INPUT_COLOR_SPACE = 2u;
static const uint32_t HD_STREAM_STATE_OUTPUT_RATE = 3u;
static const uint32_t HD_STREAM_STATE_SOURCE_RECT = 4u;
static const uint32_t HD_STREAM_STATE_DESTINATION_RECT = 5u;
static const uint32_t HD_STREAM_STATE_ALPHA = 6u;
static const uint32_t HD_STREAM_STATE_PALETTE = 7u;
static const uint32_t HD_STREAM_STATE_LUMA_KEY = 8u;
static const uint32_t HD_STREAM_STATE_ASPECT_RATIO = 9u;
static const uint32_t HD_STREAM_STATE_ROTATION = 10u;
static const uint32_t HD_STREAM_STATE_FILTER_BRIGHTNESS = 100u;
static const uint32_t HD_STREAM_STATE_FILTER_CONTRAST = 101u;
static const uint32_t HD_STREAM_STATE_FILTER_HUE = 102u;
static const uint32_t HD_STREAM_STATE_FILTER_SATURATION = 103u;
static const uint32_t HD_STREAM_STATE_FILTER_NOISE_REDUCTION = 104u;
static const uint32_t HD_STREAM_STATE_FILTER_EDGE_ENHANCEMENT = 105u;
static const uint32_t HD_STREAM_STATE_FILTER_ANAMORPHIC_SCALING = 106u;
static const uint32_t HD_STREAM_STATE_PRIVATE = 1000u;

/* blt 状态的七类：五个枚举值、Private、枚举以外的值。 */
enum HdBltStateClass {
   HD_BLT_TARGET_RECT = 0,
   HD_BLT_BACKGROUND_COLOR,
   HD_BLT_OUTPUT_COLOR_SPACE,
   HD_BLT_ALPHA_FILL,
   HD_BLT_CONSTRICTION,
   HD_BLT_PRIVATE,
   HD_BLT_UNKNOWN,
   HD_BLT_CLASS_COUNT
};

/* 流状态的十九类：十七个枚举值、Private、枚举以外的值。 */
enum HdStreamStateClass {
   HD_STREAM_FRAME_FORMAT = 0,
   HD_STREAM_INPUT_COLOR_SPACE,
   HD_STREAM_OUTPUT_RATE,
   HD_STREAM_SOURCE_RECT,
   HD_STREAM_DESTINATION_RECT,
   HD_STREAM_ALPHA,
   HD_STREAM_PALETTE,
   HD_STREAM_LUMA_KEY,
   HD_STREAM_ASPECT_RATIO,
   HD_STREAM_ROTATION,
   HD_STREAM_FILTER_BRIGHTNESS,
   HD_STREAM_FILTER_CONTRAST,
   HD_STREAM_FILTER_HUE,
   HD_STREAM_FILTER_SATURATION,
   HD_STREAM_FILTER_NOISE_REDUCTION,
   HD_STREAM_FILTER_EDGE_ENHANCEMENT,
   HD_STREAM_FILTER_ANAMORPHIC_SCALING,
   HD_STREAM_PRIVATE,
   HD_STREAM_UNKNOWN,
   HD_STREAM_CLASS_COUNT
};

/* 入参的状态值归到哪一类。 */
inline unsigned
HdBltStateClassOf(uint32_t state)
{
   switch (state) {
   case HD_BLT_STATE_TARGET_RECT:        return HD_BLT_TARGET_RECT;
   case HD_BLT_STATE_BACKGROUND_COLOR:   return HD_BLT_BACKGROUND_COLOR;
   case HD_BLT_STATE_OUTPUT_COLOR_SPACE: return HD_BLT_OUTPUT_COLOR_SPACE;
   case HD_BLT_STATE_ALPHA_FILL:         return HD_BLT_ALPHA_FILL;
   case HD_BLT_STATE_CONSTRICTION:       return HD_BLT_CONSTRICTION;
   case HD_BLT_STATE_PRIVATE:            return HD_BLT_PRIVATE;
   default:                              return HD_BLT_UNKNOWN;
   }
}

inline unsigned
HdStreamStateClassOf(uint32_t state)
{
   if (state >= HD_STREAM_STATE_FRAME_FORMAT &&
       state <= HD_STREAM_STATE_ROTATION)
      return HD_STREAM_FRAME_FORMAT + (state - HD_STREAM_STATE_FRAME_FORMAT);
   if (state >= HD_STREAM_STATE_FILTER_BRIGHTNESS &&
       state <= HD_STREAM_STATE_FILTER_ANAMORPHIC_SCALING)
      return HD_STREAM_FILTER_BRIGHTNESS +
         (state - HD_STREAM_STATE_FILTER_BRIGHTNESS);
   if (state == HD_STREAM_STATE_PRIVATE)
      return HD_STREAM_PRIVATE;
   return HD_STREAM_UNKNOWN;
}

/* 类别的名字（日志行用）。 */
inline const char *
HdBltStateName(unsigned cls)
{
   switch (cls) {
   case HD_BLT_TARGET_RECT:        return "target-rect";
   case HD_BLT_BACKGROUND_COLOR:   return "background-color";
   case HD_BLT_OUTPUT_COLOR_SPACE: return "output-color-space";
   case HD_BLT_ALPHA_FILL:         return "alpha-fill";
   case HD_BLT_CONSTRICTION:       return "constriction";
   case HD_BLT_PRIVATE:            return "private";
   default:                        return "unknown";
   }
}

inline const char *
HdStreamStateName(unsigned cls)
{
   switch (cls) {
   case HD_STREAM_FRAME_FORMAT:              return "frame-format";
   case HD_STREAM_INPUT_COLOR_SPACE:         return "input-color-space";
   case HD_STREAM_OUTPUT_RATE:               return "output-rate";
   case HD_STREAM_SOURCE_RECT:               return "source-rect";
   case HD_STREAM_DESTINATION_RECT:          return "destination-rect";
   case HD_STREAM_ALPHA:                     return "alpha";
   case HD_STREAM_PALETTE:                   return "palette";
   case HD_STREAM_LUMA_KEY:                  return "luma-key";
   case HD_STREAM_ASPECT_RATIO:              return "aspect-ratio";
   case HD_STREAM_ROTATION:                  return "rotation";
   case HD_STREAM_FILTER_BRIGHTNESS:         return "filter-brightness";
   case HD_STREAM_FILTER_CONTRAST:           return "filter-contrast";
   case HD_STREAM_FILTER_HUE:                return "filter-hue";
   case HD_STREAM_FILTER_SATURATION:         return "filter-saturation";
   case HD_STREAM_FILTER_NOISE_REDUCTION:    return "filter-noise-reduction";
   case HD_STREAM_FILTER_EDGE_ENHANCEMENT:   return "filter-edge-enhancement";
   case HD_STREAM_FILTER_ANAMORPHIC_SCALING:
      return "filter-anamorphic-scaling";
   case HD_STREAM_PRIVATE:                   return "private";
   default:                                  return "unknown";
   }
}

/* 一次状态核对的结论。 */
enum HdStateVerdict {
   HD_STATE_OK = 0,
   HD_STATE_BAD_SIZE,       /* DataSize 小于该状态的结构 */
   HD_STATE_BAD_VALUE,      /* 状态的一个字段不在受理范围 */
   HD_STATE_PRIVATE,        /* 私有状态：一律不受理 */
   HD_STATE_UNKNOWN_STATE,  /* 状态值不在枚举里 */
   HD_STATE_NOT_REPORTED,   /* 要用能力表不报的功能（启用收缩、亮度键等） */
   HD_STATE_VERDICT_COUNT
};

inline const char *
HdStateVerdictName(unsigned verdict)
{
   switch (verdict) {
   case HD_STATE_OK:            return "ok";
   case HD_STATE_BAD_SIZE:      return "bad-size";
   case HD_STATE_BAD_VALUE:     return "value";
   case HD_STATE_PRIVATE:       return "private";
   case HD_STATE_NOT_REPORTED:  return "not-reported";
   default:                     return "state";
   }
}

/* DXVA-HD 的入口只回这三种。
 * 值按数值写（本头不引 windows.h），D3D9VideoProcess.cpp 用 static_assert 对齐
 * SDK 的 S_OK、E_INVALIDARG、E_OUTOFMEMORY。 */
enum HdHr {
   HD_HR_OK = 0,
   HD_HR_INVALIDARG,
   HD_HR_OUTOFMEMORY,
   HD_HR_COUNT
};

constexpr uint32_t
HdHrValue(unsigned hr)
{
   switch (hr) {
   case HD_HR_OK:         return 0x00000000u;
   case HD_HR_INVALIDARG: return 0x80070057u;
   default:               return 0x8007000Eu;
   }
}

/* 一次状态核对要回的码：通过返回 S_OK，其余一律 E_INVALIDARG。 */
inline unsigned
HdStateHrOf(unsigned verdict)
{
   return verdict == HD_STATE_OK ? (unsigned)HD_HR_OK
                                 : (unsigned)HD_HR_INVALIDARG;
}

/* 一个矩形状态（blt 的目标矩形、流的源矩形与目标矩形）：不启用时收；启用时
 * 四个边非负、非空、不超过 HD_MAX_EXTENT。 */
inline unsigned
HdRectVerdictOf(bool enable, int32_t left, int32_t top, int32_t right,
                int32_t bottom)
{
   if (!enable)
      return HD_STATE_OK;
   if (left < 0 || top < 0 || right <= left || bottom <= top)
      return HD_STATE_BAD_VALUE;
   if (right > HD_MAX_EXTENT || bottom > HD_MAX_EXTENT)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 一个分量在闭区间内。NaN 与两个比较都不成立，因此按越界处理。 */
inline bool
HdComponentInRange(float value, float minimum, float maximum)
{
   return value >= minimum && value <= maximum;
}

/* 背景色：YCbCr 为真时四个分量是 Y、Cb、Cr、A，为假时是 R、G、B、A，四个
 * 分量都在 0～1，非有限值一律不受理。YCbCr 的 Cb、Cr 也按 0～1 收（色度中点
 * 0.5；参考黑是 (0.0625, 0.5, 0.5)），与 D3D11 一侧（D3D11_VIDEO_COLOR_YCbCrA
 * 原样交给绘制层）和 DXVA2 一侧（AYUV16 的 0x8000 换成 0.5）同一口径 [网页:
 * https://learn.microsoft.com/en-us/windows/win32/api/dxvahd/
 * ns-dxvahd-dxvahd_color_ycbcra，"Values have a nominal range of [0...1]"]。 */
inline unsigned
HdBackgroundColorVerdictOf(float c0, float c1, float c2, float a)
{
   if (!HdComponentInRange(c0, 0.0f, 1.0f) ||
       !HdComponentInRange(c1, 0.0f, 1.0f) ||
       !HdComponentInRange(c2, 0.0f, 1.0f) ||
       !HdComponentInRange(a, 0.0f, 1.0f))
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 两个颜色空间字 [SDK: um/d3dumddi.h 的 DXVA-HD 颜色空间字]：第 0 位是 Usage
 * （输出）或 Type（输入），第 1 位 RGB_Range，第 2 位 YCbCr_Matrix，第 3 位
 * YCbCr_xvYCC，第 4～5 位 Nominal_Range，第 6 位起保留。xvYCC 不报能力（11.1
 * 版颜色空间没有这一项），Nominal_Range 的 3 是保留值，保留位必须为 0。 */
static const uint32_t HD_COLOR_SPACE_XVYCC = 0x00000008u;
static const uint32_t HD_COLOR_SPACE_NOMINAL_MASK = 0x00000030u;
static const uint32_t HD_COLOR_SPACE_RESERVED_MASK = 0xFFFFFFC0u;

inline unsigned
HdColorSpaceVerdictOf(uint32_t value)
{
   if ((value & HD_COLOR_SPACE_XVYCC) != 0u)
      return HD_STATE_BAD_VALUE;
   if ((value & HD_COLOR_SPACE_NOMINAL_MASK) == HD_COLOR_SPACE_NOMINAL_MASK)
      return HD_STATE_BAD_VALUE;
   if ((value & HD_COLOR_SPACE_RESERVED_MASK) != 0u)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* alpha 填充的四种模式 [SDK: um/d3dumddi.h 的 DXVAHDDDI_ALPHA_FILL_MODE]；取某一路流的 alpha 时
 * 流号要在 8 路之内。feature_caps 是设备报的 FeatureCaps：不报 ALPHA_FILL 时只收
 * 不透明（0），"the alpha fill mode must be set to DXVAHD_ALPHA_FILL_MODE_OPAQUE"
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/dxvahd/
 * ns-dxvahd-dxvahd_blt_state_alpha_fill_data]。 */
inline unsigned
HdAlphaFillVerdictOf(uint32_t feature_caps, uint32_t mode, uint32_t stream)
{
   if (mode > 3u)
      return HD_STATE_BAD_VALUE;
   if (mode != 0u && !(feature_caps & d3d10umd_d9vcaps::HD_FEATURE_ALPHA_FILL))
      return HD_STATE_NOT_REPORTED;
   if (mode == 3u && stream >= HD_MAX_STREAMS)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 收缩：不启用时收。启用时设备要报 CONSTRICTION，"If the device does not support
 * downsampling, the IDXVAHD_VideoProcessor::SetVideoProcessBltState method fails
 * for this state" [网页: https://learn.microsoft.com/en-us/windows/win32/api/dxvahd/
 * ns-dxvahd-dxvahd_blt_state_constriction_data]；报了时尺寸要非空且不超过上限。
 * feature_caps 是设备报的 FeatureCaps（本驱动不报 CONSTRICTION）。 */
inline unsigned
HdConstrictionVerdictOf(uint32_t feature_caps, bool enable, int32_t width,
                        int32_t height)
{
   if (!enable)
      return HD_STATE_OK;
   if (!(feature_caps & d3d10umd_d9vcaps::HD_FEATURE_CONSTRICTION))
      return HD_STATE_NOT_REPORTED;
   if (width <= 0 || height <= 0)
      return HD_STATE_BAD_VALUE;
   if (width > HD_MAX_EXTENT || height > HD_MAX_EXTENT)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 帧格式 [SDK: um/d3dumddi.h 的 DXVAHDDDI_FRAME_FORMAT]：0 逐行、1 隔行顶场在前、2 隔行底场
 * 在前。 */
inline unsigned
HdFrameFormatVerdictOf(uint32_t frame_format)
{
   return frame_format <= 2u ? HD_STATE_OK : HD_STATE_BAD_VALUE;
}

/* 输出速率 [SDK: um/d3dumddi.h 的 DXVAHDDDI_OUTPUT_RATE]：0 正常、1 一半、2 自定。自定时
 * 帧率的两个项都要非 0。帧率转换不报能力，非正常速率收下、不参与绘制。 */
inline unsigned
HdOutputRateVerdictOf(uint32_t rate, uint32_t numerator, uint32_t denominator)
{
   if (rate > 2u)
      return HD_STATE_BAD_VALUE;
   if (rate == 2u && (numerator == 0u || denominator == 0u))
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 平面 alpha：不启用时收；启用时在 0～1。 */
inline unsigned
HdAlphaVerdictOf(bool enable, float alpha)
{
   if (!enable)
      return HD_STATE_OK;
   return HdComponentInRange(alpha, 0.0f, 1.0f) ? HD_STATE_OK
                                                : HD_STATE_BAD_VALUE;
}

/* 调色板的项数上限取 256（与 D3D11 视频处理器同一上限）；项数为 0 时不看
 * 指针。 */
static const uint32_t HD_PALETTE_ENTRIES = 256u;

inline unsigned
HdPaletteVerdictOf(uint32_t count, bool entries)
{
   if (count > HD_PALETTE_ENTRIES)
      return HD_STATE_BAD_VALUE;
   if (count != 0u && !entries)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 调色板各项的 alpha：设备不报 ALPHA_PALETTE 时每一项都要不透明（D3DCOLOR 的
 * 高 8 位为 0xFF），否则设状态失败 [网页: https://learn.microsoft.com/en-us/
 * windows/win32/api/dxvahd/ns-dxvahd-dxvahd_stream_state_palette_data]；调色板
 * 状态本身不要能力位。返回 HD_STATE_OK，或 HD_STATE_NOT_REPORTED 并在 *index 写第
 * 一个不透明以外的项号。entries 为 NULL 时按 count 为 0 处理。 */
inline unsigned
HdPaletteAlphaVerdictOf(uint32_t feature_caps, const uint32_t *entries,
                        uint32_t count, uint32_t *index)
{
   *index = 0u;
   if ((feature_caps & d3d10umd_d9vcaps::HD_FEATURE_ALPHA_PALETTE) || !entries)
      return HD_STATE_OK;
   for (uint32_t i = 0; i < count; ++i) {
      if ((entries[i] >> 24) != 0xFFu) {
         *index = i;
         return HD_STATE_NOT_REPORTED;
      }
   }
   return HD_STATE_OK;
}

/* 亮度键：不启用时收。启用时设备要报 LUMA_KEY，"If the device does not support
 * luma keying, the IDXVAHD_VideoProcessor::SetVideoProcessStreamState method fails
 * for this state" [网页: https://learn.microsoft.com/en-us/windows/win32/api/dxvahd/
 * ns-dxvahd-dxvahd_stream_state_luma_key_data]；报了时下界不大于上界、两者都在
 * 0～1（NaN 与两个比较都不成立，按越界处理）。feature_caps 是设备报的
 * FeatureCaps（本驱动不报 LUMA_KEY）。 */
inline unsigned
HdLumaKeyVerdictOf(uint32_t feature_caps, bool enable, float lower, float upper)
{
   if (!enable)
      return HD_STATE_OK;
   if (!(feature_caps & d3d10umd_d9vcaps::HD_FEATURE_LUMA_KEY))
      return HD_STATE_NOT_REPORTED;
   if (!(lower <= upper))
      return HD_STATE_BAD_VALUE;
   if (!HdComponentInRange(lower, 0.0f, 1.0f) ||
       !HdComponentInRange(upper, 0.0f, 1.0f))
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 像素宽高比：不启用时收；启用时两个比式的分子与分母都非 0。 */
inline unsigned
HdAspectRatioVerdictOf(bool enable, uint32_t source_num, uint32_t source_den,
                       uint32_t dest_num, uint32_t dest_den)
{
   if (!enable)
      return HD_STATE_OK;
   if (source_num == 0u || source_den == 0u || dest_num == 0u ||
       dest_den == 0u)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* 旋转 [SDK: um/d3dumddi.h 的 DXVAHDDDI_ROTATION]：0、90、180、270 四档。能力报旋转，
 * 启用时四档都收。 */
inline unsigned
HdRotationVerdictOf(bool enable, uint32_t rotation)
{
   if (!enable)
      return HD_STATE_OK;
   return rotation <= 3u ? HD_STATE_OK : HD_STATE_BAD_VALUE;
}

/* 一个滤镜状态：前四个（亮度、对比度、色调、饱和度）按能力表报的范围核取值；
 * 后三个（降噪、边缘增强、变形缩放）不报，取值照收、不参与绘制。原文只要求查询
 * 范围的入口对不报的滤镜返回 E_INVALIDARG，滤镜状态的说明没有"不支持时设状态失败"
 * 一句（亮度键一项有）[网页: https://learn.microsoft.com/en-us/windows/win32/api/
 * dxvahd/ne-dxvahd-dxvahd_stream_state]。 */
inline unsigned
HdFilterVerdictOf(uint32_t filter, bool enable, int32_t level)
{
   if (!enable || filter >= 4u)
      return HD_STATE_OK;
   const d3d10umd_d9vcaps::HdFilterRange range =
      d3d10umd_d9vcaps::HdFilterRangeOf(filter);
   if (level < range.minimum || level > range.maximum)
      return HD_STATE_BAD_VALUE;
   return HD_STATE_OK;
}

/* ---------------------------------------------------------------- */
/* DXVA-HD：状态到绘制层处理状态的换算                               */
/* ---------------------------------------------------------------- */

/* 一次 VideoProcessBltHD 的输入与输出格式：能力表报的六种输入（四种视频格式与
 * 两种 32 位 RGB）与六种输出（五种 RGB 与 NV12），由 D3D9VideoCaps.h 的
 * HdInputFormatAt、HdOutputFormatAt 生成。输出表面另要是三种视频处理目标之一
 * （带 VideoProcessRenderTarget 或 RenderTarget 位），由入口核。 */
inline bool
HdInputFormatAccepted(uint32_t format)
{
   for (unsigned i = 0; i < d3d10umd_d9vcaps::HdInputFormatCount(); ++i)
      if (d3d10umd_d9vcaps::HdInputFormatAt(i) == format)
         return true;
   return false;
}

inline bool
HdOutputFormatAccepted(uint32_t format)
{
   for (unsigned i = 0; i < d3d10umd_d9vcaps::HdOutputFormatCount(); ++i)
      if (d3d10umd_d9vcaps::HdOutputFormatAt(i) == format)
         return true;
   return false;
}

/* 一个 DXVA-HD 处理器的 blt 状态：SetVideoProcessBltState 存下的六类（五个枚举
 * 值与 Private，Private 不存）。字段与入参一一对应，绘制在 VideoProcessBltHD 里
 * 按它换绘制层的输出状态。 */
struct HdBltState
{
   bool     target_rect_enable;
   d3d10umd_vidvp::Rect target_rect;
   bool     background_ycbcr;    /* 假时背景色按 RGBA 解释 */
   float    background[4];       /* Y/R、Cb/G、Cr/B、A */
   uint32_t output_color_space;  /* DXVAHDDDI_BLT_STATE_OUTPUT_COLOR_SPACE_DATA */
   uint32_t alpha_fill_mode;
   uint32_t alpha_fill_stream;
   bool     constriction_enable;
   uint32_t constriction_width;
   uint32_t constriction_height;
};

/* blt 状态的缺省值，与 D3D11 视频处理器的 InitOutputState 同一组：目标矩形不
 * 启用、背景色黑色不透明、输出颜色空间全 0、alpha 填充不透明、收缩不启用。应用
 * 未设 BACKGROUND_COLOR 时背景因此不透明。 */
inline void
HdInitBltState(HdBltState *b)
{
   memset(b, 0, sizeof *b);
   b->background[3] = 1.0f;
   b->alpha_fill_mode = d3d10umd_vidvp::kAlphaFillOpaque;
}

/* 一路 DXVA-HD 的流状态：SetVideoProcessStreamState 存下的十九类（十七个枚举值
 * 与 Private，Private 不存）。字段与入参一一对应；不参与绘制的四项（输出速率、
 * 调色板、亮度键、像素宽高比）也存下来，换算时不写进处理状态。 */
struct HdStreamState
{
   uint32_t frame_format;
   uint32_t input_color_space;   /* DXVAHDDDI_STREAM_STATE_INPUT_COLOR_SPACE_DATA */
   bool     output_rate_repeat;
   uint32_t output_rate;
   uint32_t custom_rate_num;
   uint32_t custom_rate_den;
   bool     source_rect_enable;
   d3d10umd_vidvp::Rect source_rect;
   bool     dest_rect_enable;
   d3d10umd_vidvp::Rect dest_rect;
   bool     alpha_enable;
   float    alpha;
   uint32_t palette_count;
   bool     luma_key_enable;
   float    luma_lower;
   float    luma_upper;
   bool     aspect_ratio_enable;
   uint32_t source_aspect_num;
   uint32_t source_aspect_den;
   uint32_t dest_aspect_num;
   uint32_t dest_aspect_den;
   bool     rotation_enable;
   uint32_t rotation;
   bool     filter_enable[4];    /* 亮度、对比度、色调、饱和度 */
   int32_t  filter_level[4];
};

/* 流状态的缺省值，与 D3D11 视频处理器的 InitStreamState 同一组：逐行、颜色空间
 * 全 0、两个矩形与平面 alpha 不启用、四个滤镜取范围的缺省值、旋转恒等。 */
inline void
HdInitStreamState(HdStreamState *s)
{
   memset(s, 0, sizeof *s);
   s->frame_format = d3d10umd_vidvp::kFrameFormatProgressive;
   s->output_rate = d3d10umd_vidvp::kOutputRateNormal;
   s->alpha = 1.0f;
   s->luma_upper = 1.0f;
   s->rotation = d3d10umd_vidvp::kRotationIdentity;
   s->source_aspect_num = 1u;
   s->source_aspect_den = 1u;
   s->dest_aspect_num = 1u;
   s->dest_aspect_den = 1u;
   for (uint32_t f = 0; f < 4u; ++f)
      s->filter_level[f] = d3d10umd_d9vcaps::HdFilterRangeOf(f).default_value;
}

/* DXVA-HD 一个滤镜的级数换成绘制层的级数：两边的级数乘各自的乘数是同一个实际
 * 取值（DXVA-HD 的乘数见 D3D9VideoCaps.h 的 HdFilterRangeOf，绘制层的见
 * VideoProcessorState.h 的 GetFilterRange），按最近的整数取。亮度 128 级（1.0）
 * 换成 100 级，对比度与饱和度的缺省 128（1.0）换成 100，色调两边都是 1，不变。
 * 序号不是前四个时原样返回。 */
inline int32_t
HdFilterLevelToDraw(uint32_t filter, int32_t level)
{
   if (filter >= 4u)
      return level;
   const uint32_t bits = d3d10umd_d9vcaps::HdFilterRangeOf(filter).multiplier_bits;
   float hd = 0.0f;
   memcpy(&hd, &bits, sizeof hd);
   const double v = (double)level * (double)hd /
                    (double)d3d10umd_vidvp::GetFilterRange(filter).multiplier;
   return (int32_t)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

/* blt 状态换成绘制层的输出状态。调用方先用 InitOutputState 填缺省值，本函数只
 * 写 blt 状态对应的字段：
 *   · 目标矩形：启用位与四个边原样交给绘制层，越界部分按输出表面裁；
 *   · 背景色：YCbCr 与 RGB 的四个分量都按 0～1 原样交给绘制层（与 D3D11 一侧
 *     同一口径，色度中点 0.5）。blt 状态的缺省
 *     是黑色不透明，因此这里总是"有背景色"，与 D3D11 一侧未设背景色时的黑色
 *     不透明同值；
 *   · 输出颜色空间：DXVA-HD 的字与 11.1 版的 ColorSpace11 同布局（第 0 位
 *     Usage、第 1 位 RGB_Range、第 2 位 YCbCr_Matrix、第 3 位 xvYCC、第 4～5 位
 *     Nominal_Range），原样交给绘制层；
 *   · alpha 填充：四种模式与 11.1 版的 AlphaFillMode 同值，流号原样；
 *   · 收缩：能力不报，照存、不参与绘制。 */
inline void
HdOutputStateOf(const HdBltState &blt, d3d10umd_vidvp::OutputState *out)
{
   out->target_rect_enable = blt.target_rect_enable;
   out->target_rect = blt.target_rect;
   out->background_valid = true;
   out->background_ycbcr = blt.background_ycbcr;
   out->background_color.r = blt.background[0];
   out->background_color.g = blt.background[1];
   out->background_color.b = blt.background[2];
   out->background_color.a = blt.background[3];
   out->color_space = blt.output_color_space;
   out->alpha_fill_mode = blt.alpha_fill_mode;
   out->alpha_fill_stream = blt.alpha_fill_stream;
   out->constriction_enable = blt.constriction_enable;
   out->constriction_width = blt.constriction_width;
   out->constriction_height = blt.constriction_height;
}

/* 一路流状态换成绘制层的输入状态。调用方先用 InitStreamState 填缺省值，本函数
 * 只写参与绘制的字段：帧格式、输入颜色空间（与输出同一套字，原样交给绘制层）、
 * 源与目标矩形、平面 alpha、四项滤镜与旋转。输出速率、调色板、亮度键与像素宽高
 * 比不参与绘制，不写进处理状态（能力不报这四项，见 reference.md 第 11 节）。 */
inline void
HdStreamStateOf(const HdStreamState &s, d3d10umd_vidvp::StreamState *out)
{
   out->frame_format = s.frame_format;
   out->color_space = s.input_color_space;
   out->source_rect_enable = s.source_rect_enable;
   out->source_rect = s.source_rect;
   out->dest_rect_enable = s.dest_rect_enable;
   out->dest_rect = s.dest_rect;
   out->alpha_enable = s.alpha_enable;
   out->alpha = s.alpha;
   for (uint32_t f = 0; f < 4u; ++f) {
      out->filters[f].enable = s.filter_enable[f];
      out->filters[f].level = HdFilterLevelToDraw(f, s.filter_level[f]);
   }
   out->rotation_enable = s.rotation_enable;
   out->rotation = s.rotation;
}

/* ---------------------------------------------------------------- */
/* 视频格式表面的通用 Blt 与 ColorFill                               */
/* ---------------------------------------------------------------- */

/* 四种视频格式都报 FORMATOP_OFFSCREENPLAIN，即"The driver can stretch to and from
 * and color fill surfaces of this format" [网页: https://learn.microsoft.com/en-us/
 * windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_formatop]：D3D9Resource.cpp
 * 的 D3D9Blt 与 D3D9ColorFill 对视频格式表面按平面处理（平面别名与子采样见
 * VideoFormat.h）。 */

/* ColorFill 的填充值：D3DCOLOR 是 A8R8G8B8 [网页: https://learn.microsoft.com/
 * en-us/windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_d3dddiarg_colorfill]，
 * 按全范围 RGB 换成 BT.601 限范围的 Y、Cb、Cr（与视频处理的 YCbCr 缺省颜色空间、
 * RGB 背景的换算同一套，VideoProcessorState.h 的 BackgroundTargetColor）[推断：
 * 原文没有写 YUV 表面的换算，各家驱动的结果不同，见 Wine 的 visual.c
 * color_fill_test 的注释]。一个平面的一个纹素按格式的通道次序写进 out（小端），
 * 回字节数：
 *   NV12  平面 0 一个 Y（1 字节），平面 1 是 Cb、Cr（2 字节）；
 *   P010  同上，每个分量 16 位、10 位数据在高位（低 6 位为 0）；
 *   YUY2  一个纹素是一对像素 Y0、U、Y1、V（4 字节，两个 Y 相同）；
 *   AYUV  内存 V、U、Y、A（4 字节，A 取 D3DCOLOR 的 alpha）。
 * 不是这四种格式或平面号越界时返回 0。format 是 D3DDDIFORMAT 原值。 */
inline unsigned
VideoFillPattern(uint32_t format, unsigned plane, uint32_t argb, uint8_t out[8])
{
   const uint32_t dxgi = d3d10umd_d9vcaps::VpDxgiOfD3d9(format);
   const struct VfmtInfo *info = vfmtGetInfo(dxgi);
   if (!info || plane >= info->num_planes)
      return 0u;

   d3d10umd_vidvp::Color rgb;
   rgb.a = (float)((argb >> 24) & 0xFFu) / 255.0f;
   rgb.r = (float)((argb >> 16) & 0xFFu) / 255.0f;
   rgb.g = (float)((argb >> 8) & 0xFFu) / 255.0f;
   rgb.b = (float)(argb & 0xFFu) / 255.0f;
   d3d10umd_vidvp::ColorSpace11 zero;
   zero.bits = 0;
   const d3d10umd_vidvp::VlColorSpace ycbcr =
      d3d10umd_vidvp::MapColorSpace11(zero, d3d10umd_vidvp::DxgiNv12);
   const uint32_t bpc = d3d10umd_vidvp::FormatBitsPerChannel(dxgi);
   const d3d10umd_vidvp::Color yuv =
      d3d10umd_vidvp::BackgroundTargetColor(rgb, false, ycbcr, ycbcr, bpc);

   /* 取样值（0～1，按 2^bpc − 1 满幅）换成整数；P010 再取 10 位。 */
   const float full = bpc == 16u ? 65535.0f : 255.0f;
   uint32_t q[4];
   const float v[4] = { yuv.r, yuv.g, yuv.b, yuv.a };
   for (unsigned i = 0; i < 4; ++i) {
      const float c = v[i] < 0.0f ? 0.0f : (v[i] > 1.0f ? 1.0f : v[i]);
      q[i] = (uint32_t)(c * full + 0.5f);
   }
   q[3] = (argb >> 24) & 0xFFu;
   if (dxgi == d3d10umd_vidvp::DxgiP010) {
      for (unsigned i = 0; i < 3; ++i)
         q[i] = ((q[i] + 32u) >> 6) > 1023u ? 0xFFC0u : ((q[i] + 32u) >> 6) << 6;
   }

   switch (dxgi) {
   case d3d10umd_vidvp::DxgiNv12:
      if (plane == 0u) {
         out[0] = (uint8_t)q[0];
         return 1u;
      }
      out[0] = (uint8_t)q[1];
      out[1] = (uint8_t)q[2];
      return 2u;
   case d3d10umd_vidvp::DxgiP010:
      if (plane == 0u) {
         out[0] = (uint8_t)(q[0] & 0xFFu);
         out[1] = (uint8_t)(q[0] >> 8);
         return 2u;
      }
      out[0] = (uint8_t)(q[1] & 0xFFu);
      out[1] = (uint8_t)(q[1] >> 8);
      out[2] = (uint8_t)(q[2] & 0xFFu);
      out[3] = (uint8_t)(q[2] >> 8);
      return 4u;
   case d3d10umd_vidvp::DxgiYuy2:
      out[0] = (uint8_t)q[0];
      out[1] = (uint8_t)q[1];
      out[2] = (uint8_t)q[0];
      out[3] = (uint8_t)q[2];
      return 4u;
   default: /* AYUV */
      out[0] = (uint8_t)q[2];
      out[1] = (uint8_t)q[1];
      out[2] = (uint8_t)q[0];
      out[3] = (uint8_t)q[3];
      return 4u;
   }
}

/* 一次涉及视频格式表面的通用 Blt 的判定。受理的只有"两端都是同一种视频格式的
 * 表面、不缩放"：按平面拷贝。其余组合按原因拒绝：
 *   PAIR     一端不是视频格式表面（YUV 到 RGB 的换算属于 StretchRect 里报了
 *            FORMATOP_CONVERT_TO_ARGB 才承诺的组合 [网页: https://learn.microsoft.com/
 *            en-us/windows/win32/api/d3d9/nf-d3d9-idirect3ddevice9-stretchrect]，
 *            本驱动不报；与系统内存表面之间的拷贝走视频格式表面的 Lock）；
 *   FORMAT   两端是不同的视频格式；
 *   STRETCH  源与目标矩形的宽高不同（视频的缩放在视频处理入口）；
 *   RECT     矩形越出表面，或不对齐子采样（4:2:0 的 x、y、宽、高与 4:2:2 的 x、宽
 *            须为偶数，VideoFormat.h 的 vfmtSplitCopyBox）。 */
enum VideoBltVerdict {
   VIDEO_BLT_OK = 0,
   VIDEO_BLT_PAIR,
   VIDEO_BLT_FORMAT,
   VIDEO_BLT_STRETCH,
   VIDEO_BLT_RECT,
};

inline const char *
VideoBltVerdictName(unsigned verdict)
{
   switch (verdict) {
   case VIDEO_BLT_OK:      return "ok";
   case VIDEO_BLT_PAIR:    return "not-a-video-pair";
   case VIDEO_BLT_FORMAT:  return "format";
   case VIDEO_BLT_STRETCH: return "stretch";
   default:                return "rect";
   }
}

/* 一端的读数：是不是视频格式表面、D3DDDIFORMAT、表面的逻辑宽高与矩形（左、上、
 * 右、下，右与下不含）。 */
struct VideoBltSide
{
   bool     video;
   uint32_t format;
   uint32_t width;
   uint32_t height;
   int32_t  rect[4];
};

/* 一端的矩形换成拷贝框并核越界与子采样对齐；通过时 *box 是像素框。 */
inline bool
VideoBltSideBox(const VideoBltSide &s, struct VfmtCopyBox *box)
{
   const struct VfmtInfo *info =
      vfmtGetInfo(d3d10umd_d9vcaps::VpDxgiOfD3d9(s.format));
   if (!info || s.rect[0] < 0 || s.rect[1] < 0 || s.rect[2] <= s.rect[0] ||
       s.rect[3] <= s.rect[1])
      return false;
   box->x = (uint32_t)s.rect[0];
   box->y = (uint32_t)s.rect[1];
   box->w = (uint32_t)(s.rect[2] - s.rect[0]);
   box->h = (uint32_t)(s.rect[3] - s.rect[1]);
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;
   return vfmtSplitCopyBox(info, box, s.width, s.height, planes, &rej) != 0u &&
          !rej.rejected;
}

inline unsigned
VideoBltVerdictOf(const VideoBltSide &src, const VideoBltSide &dst)
{
   if (!src.video || !dst.video)
      return VIDEO_BLT_PAIR;
   if (src.format != dst.format)
      return VIDEO_BLT_FORMAT;
   if (src.rect[2] - src.rect[0] != dst.rect[2] - dst.rect[0] ||
       src.rect[3] - src.rect[1] != dst.rect[3] - dst.rect[1])
      return VIDEO_BLT_STRETCH;
   struct VfmtCopyBox box;
   if (!VideoBltSideBox(src, &box) || !VideoBltSideBox(dst, &box))
      return VIDEO_BLT_RECT;
   return VIDEO_BLT_OK;
}

} /* namespace d3d10umd_d9vstate */

#endif /* D3D10UMD_D3D9_VIDEO_STATE_H */
