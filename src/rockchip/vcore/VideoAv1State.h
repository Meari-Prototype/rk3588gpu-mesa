/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoAv1State.h --
 *    AV1 解码器状态的纯逻辑。解码器公共层（D3D11 与 D3D9 两侧共用）的建块
 *    （vcore_decode.cpp）与结束帧（vcore_decode_av1.cpp）用本头做七件事：
 *      1. 一帧的缓冲集合规则：图像参数一份（DXVA_PicParams_AV1）、tile 控制一份
 *         （n 项 DXVA_Tile_AV1，n 取 1～128）、码流一份；量化矩阵与其它类型拒绝。
 *         判定是各格式共用的一份（VideoDecoderState.h 的 CheckFrameBuffersFor）。
 *      2. 帧的取舍：位深与输出纹理的格式相符（8 位写 NV12、10 位写 P010，都由
 *         后处理器直接写纹理的两个平面），当前帧的纹理号要在 0～127，本帧的宽高
 *         不超过建解码器时的布局。
 *      3. "等关键帧"：提交失败或设备丢失后置位；此后非关键帧拒绝，关键帧到来时
 *         清除，并要求调用方把表面表各项的 Valid 清 0（跨帧的参考与 CDF 副本随失败
 *         的作业作废）。
 *      4. CDF 的源：primary ref 那一帧的纹理号，取寄存器库的
 *         vcodec_av1_primary_ref_texture（primary_ref_frame 为 7、槽号或纹理号
 *         越界、该表面无效时用默认表）。
 *      5. 在途作业：AV1 的 CDF 输出表要在作业完成之后才能取回到本帧表面的副本，下
 *         一帧组装 CDF 输入表之前必须先取回；本头给出"要不要先等、等到哪个值"。
 *      6. 解码器级布局的入参：tile 列数上限、按输出格式定的位深与后处理器格式、
 *         后处理器输出的行距与对齐高度取输出表面的布局，交给库之前先核对。
 *      7. 结束帧的组库输入：把图像参数、tile 表、表面表（各纹理号的内部参考地址
 *         与 CDF 副本指针）、码流、解码器级块与它的布局、两张 CDF 表与输出目标组装成
 *         VCODEC_AV1_BUILD_IN，并清好这一帧的写表。设备侧（取内部参考面、CDF
 *         副本、节点 2 上下文）在 vcore_decode_av1.cpp。
 *
 *    依赖：标准头、<windows.h>、<dxva.h>、主仓库 driver/ 的 rk3588gpu_wddm.h 与
 *    寄存器库的公开头 vcodec_av1.h（纯 C，头不带 extern "C"）。包含次序照
 *    VideoVp9State.h：先 <windows.h> 与 dxva.h，再契约头，最后把库的头包进
 *    extern "C"。本头不分配、不写日志、没有全局可写状态，可重入；判定只在成功时
 *    改调用方给的状态，出错时出参给出字段名与取值。
 */
// 文档：VID-D11V-DEC
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <windows.h>

/* 解码段（__DIRECTX_VA_DECODER__）保留，其余三段跳过（写法照 VideoCaps.h）。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#ifdef __cplusplus
extern "C" {
#endif
#include "vcodec_av1.h"
#ifdef __cplusplus
}
#endif

/* 各格式共用的缓冲集合规则与恢复点等待（纯逻辑，同一组包含次序）。 */
#include "VideoDecoderState.h"
/* 后处理器输出行距的取整（vfmtAlignUp）。 */
#include "VideoFormat.h"

namespace d3d10umd_vidav1 {

/* ------------------------------------------------------------------ */
/* 1. 常量                                                             */
/* ------------------------------------------------------------------ */

enum {
   SURFACE_COUNT   = VCODEC_AV1_SURFACE_COUNT,   /* 纹理号 0～127 */
   TILE_MAX        = VCODEC_AV1_MAX_TILES,       /* 一帧最多 128 个 tile */
   TILE_COLS_MAX   = VCODEC_AV1_MAX_TILE_COLS,   /* 64 */
   SUPERBLOCK_SIZE = 64u,                        /* tile 列数上限按 64×64 超块算 */
   INVALID_TEXTURE = VCODEC_AV1_INVALID_TEXTURE, /* 0xFF */
};

/* ------------------------------------------------------------------ */
/* 2. 缓冲集合                                                         */
/* ------------------------------------------------------------------ */

/* AV1 一帧的缓冲规则（判定是各格式共用的 CheckBufferSet，见 VideoDecoderState.h）：
 * 图像参数一份 912 字节（DXVA_PicParams_AV1）、tile 控制一份 n × 16 字节
 * （DXVA_Tile_AV1，n 取 1～128）、码流一份且非空；AV1 没有量化矩阵（带了按
 * QUANT_MATRIX 拒绝），其它类型同样拒绝。tile 控制交了多份按份数报。tile 数是否
 * 等于 tiles.cols × tiles.rows 由寄存器库核对（它有图像参数）。 */
inline d3d10umd_viddec::BufferSetRule
Av1BufferSetRule()
{
   d3d10umd_viddec::BufferSetRule r;
   r.picSize = (uint32_t)sizeof(DXVA_PicParams_AV1);
   r.qmSize = 0u;
   r.sliceUnit = (uint32_t)sizeof(DXVA_Tile_AV1);
   r.sliceMax = (uint32_t)TILE_MAX;
   r.sliceManyIsCount = false;
   return r;
}

/* 按类记账复核一帧；通过时 check.sliceCount 是这一帧的 tile 数。拒绝时字段名取
 * d3d10umd_viddec::BufferSetFieldText，取值是 value。 */
inline d3d10umd_viddec::FrameBufferCheck
CheckAv1FrameBuffers(const d3d10umd_viddec::FrameBuffers &f)
{
   return d3d10umd_viddec::CheckFrameBuffersFor(f, Av1BufferSetRule());
}

/* ------------------------------------------------------------------ */
/* 3. 帧的取舍                                                         */
/* ------------------------------------------------------------------ */

enum FrameCheckStatus {
   FRAME_OK,
   FRAME_BIT_DEPTH,   /* bitdepth 与输出纹理的格式不符（8 位要 NV12、10 位要 P010） */
   FRAME_CUR_PIC,     /* CurrPicTextureIndex 不在 0～127 */
};

/* DXGI 输出格式的原值 [SDK: shared/dxgiformat.h]。 */
enum { DXGI_NV12 = 103u, DXGI_P010 = 104u };

/* 输出格式对应的码流位深：NV12 为 8、P010 为 10，其它格式回 0。 */
inline uint32_t
BitDepthForOutput(uint32_t dxgiFormat)
{
   if (dxgiFormat == DXGI_NV12)
      return VCODEC_AV1_BIT_DEPTH_8;
   if (dxgiFormat == DXGI_P010)
      return VCODEC_AV1_BIT_DEPTH_10;
   return 0u;
}

/* 输出格式对应的后处理器格式（vcodec_av1.h 的 VCODEC_AV1_PP_FORMAT_*）。 */
inline uint32_t
PpFormatForOutput(uint32_t dxgiFormat)
{
   return dxgiFormat == DXGI_P010 ? VCODEC_AV1_PP_FORMAT_P010 : VCODEC_AV1_PP_FORMAT_NV12;
}

struct FrameCheck {
   FrameCheckStatus status;
   const char      *field;
   uint32_t         value;
};

/* 后处理器按输出纹理的格式写：NV12 纹理收 8 位码流，P010 纹理收 10 位码流。
 * 位深与格式不符时写原因拒绝（应用按码流的位深选输出格式，位深变化要重建
 * 解码器）。profile、单色、子采样与 12 位等其余取值由寄存器库核对。 */
inline FrameCheck
CheckFrame(const DXVA_PicParams_AV1 &pic, uint32_t outputFormat)
{
   FrameCheck c;
   c.status = FRAME_OK;
   c.field = "";
   c.value = 0;
   if (BitDepthForOutput(outputFormat) == 0u ||
       pic.bitdepth != BitDepthForOutput(outputFormat)) {
      c.status = FRAME_BIT_DEPTH;
      c.field = "bitdepth";
      c.value = pic.bitdepth;
   } else if (pic.CurrPicTextureIndex >= (uint32_t)SURFACE_COUNT) {
      c.status = FRAME_CUR_PIC;
      c.field = "CurrPicTextureIndex";
      c.value = pic.CurrPicTextureIndex;
   }
   return c;
}

/* 本帧的尺寸能否放进解码器级的块。AV1 的解码器级块、每作业块与内部参考面都按建
 * 解码器时的布局（vcodec_av1_layout 按样本宽高算，不另取整）建，寄存器库按这份布局
 * 的偏移 CPU 写解码器级块、硬件写行缓冲与内部参考面，本帧更大时都会越界。界取
 * 布局的 Width、Height：宽比的是放大后的宽（DXVA 的 width；超分辨率时编码宽不大于
 * 它），高比 height，与库内 check_decoder_fit 的判定同一口径，前端先判是为了在取回
 * 上一帧 CDF、选内部参考面之前拒绝并写出解码器的尺寸。等于界时收；先比宽，再比高。 */
using d3d10umd_viddec::CodedSizeCheck;

inline CodedSizeCheck
CheckCodedSize(const DXVA_PicParams_AV1 &pic, uint32_t layoutWidth,
               uint32_t layoutHeight)
{
   CodedSizeCheck c;
   c.ok = true;
   c.field = 0;
   c.value = 0u;
   c.limit = 0u;
   if (pic.width > layoutWidth) {
      c.ok = false;
      c.field = "width";
      c.value = pic.width;
      c.limit = layoutWidth;
   } else if (pic.height > layoutHeight) {
      c.ok = false;
      c.field = "height";
      c.value = pic.height;
      c.limit = layoutHeight;
   }
   return c;
}

/* ------------------------------------------------------------------ */
/* 4. 等关键帧                                                         */
/* ------------------------------------------------------------------ */

/* 提交失败、取回 CDF 的等待失败或设备丢失后置位，等待用 VideoDecoderState.h 的
 * 公共状态机（RecoveryWait），AV1 的恢复点是关键帧。 */
using d3d10umd_viddec::RecoveryWait;
using d3d10umd_viddec::RecoveryWaitInit;
using d3d10umd_viddec::RecoveryWaitMarkFailed;

enum FrameAdmitStatus {
   ADMIT_OK,               /* 不在等待中，照收 */
   ADMIT_KEYFRAME_RECOVER, /* 等待中且本帧是关键帧：清除等待，调用方先作废表面表 */
   ADMIT_NOT_KEYFRAME,     /* 等待中而本帧不是关键帧：拒绝 */
};

/* 关键帧（frame_type = KEY）刷新全部 8 个参考槽，不读任何参考与源 CDF，所以
 * 可以在作废的表面表上解；intra-only 帧不刷新全部槽，后续帧间帧仍可能读到作废
 * 的参考，不算恢复点。恢复时清除等待；恢复帧再失败由调用方重新置位。 */
inline FrameAdmitStatus
AdmitFrame(RecoveryWait &w, const DXVA_PicParams_AV1 &pic)
{
   const d3d10umd_viddec::RecoveryAdmit r = d3d10umd_viddec::RecoveryWaitAdmit(
      w, pic.format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY);
   return r == d3d10umd_viddec::RECOVERY_ADMIT_OK      ? ADMIT_OK
        : r == d3d10umd_viddec::RECOVERY_ADMIT_RECOVER ? ADMIT_KEYFRAME_RECOVER
                                                       : ADMIT_NOT_KEYFRAME;
}

/* 恢复：表面表各项的 Valid 清 0，地址与 CDF 副本的指针保留（它们随解码器存活，
 * 下一次用作当前帧时照用）。 */
inline void
InvalidateSurfaces(VCODEC_AV1_SURFACE *surfaces)
{
   for (uint32_t i = 0; i < (uint32_t)SURFACE_COUNT; ++i)
      surfaces[i].Valid = 0u;
}

/* ------------------------------------------------------------------ */
/* 5. CDF 的源                                                         */
/* ------------------------------------------------------------------ */

/* primary ref 那一帧的纹理号（用默认表时为 INVALID_TEXTURE）取寄存器库的
 * vcodec_av1_primary_ref_texture：库的出参 PrimaryRefTexture 与调用方取 CDF 副本
 * 用同一个判定，本头不另写一份。 */

/* ------------------------------------------------------------------ */
/* 6. 在途作业                                                         */
/* ------------------------------------------------------------------ */

/* 一个已提交、CDF 输出表还没取回的作业。fence 是 AV1 节点视频栅栏上本作业的
 * 信号值；texture 是它的当前帧纹理号。图像参数与源 CDF 的快照由调用方另存
 * （体积大，不放进本结构）。 */
struct PendingJob {
   bool     active;
   uint64_t fence;
   uint32_t texture;
};

inline void
PendingInit(PendingJob &p)
{
   p.active = false;
   p.fence = 0;
   p.texture = (uint32_t)INVALID_TEXTURE;
}

enum PendingStep {
   PENDING_NONE,         /* 没有在途作业 */
   PENDING_READY,        /* 已完成：直接取回 */
   PENDING_WAIT,         /* 未完成：CPU 等到 fence 再取回 */
   PENDING_DEVICE_LOST,  /* 栅栏读到饱和值：设备丢失，不取回 */
};

/* completed 是 AV1 节点视频栅栏的当前值。 */
inline PendingStep
PendingNext(const PendingJob &p, uint64_t completed)
{
   if (!p.active)
      return PENDING_NONE;
   if (completed == UINT64_MAX)
      return PENDING_DEVICE_LOST;
   return completed >= p.fence ? PENDING_READY : PENDING_WAIT;
}

/* ------------------------------------------------------------------ */
/* 7. 解码器级布局的入参                                               */
/* ------------------------------------------------------------------ */

/* 解码器配置的最大 tile 列数：按 64×64 超块数 ceil(宽 / 64)，不超过 64。行缓冲按
 * 它放大，任何一帧的 tile 列数都不超过这一值（规范的 MAX_TILE_COLS 为 64，tile 至少
 * 一个超块宽；128×128 超块时列数只会更少）。 */
inline uint32_t
MaxTileCols(uint32_t width)
{
   uint32_t cols = (width + SUPERBLOCK_SIZE - 1u) / SUPERBLOCK_SIZE;
   if (cols == 0u)
      cols = 1u;
   return cols > (uint32_t)TILE_COLS_MAX ? (uint32_t)TILE_COLS_MAX : cols;
}

enum OutputLayoutStatus {
   OUTPUT_OK,
   OUTPUT_STRIDE,        /* 行距超过 32 位或不是 16 的倍数 */
   OUTPUT_HEIGHT_ALIGN,  /* 对齐高度不是 8 的倍数 */
   OUTPUT_HEIGHT_SMALL,  /* 对齐高度小于 align(帧高, 8) */
   OUTPUT_FORMAT,        /* 输出表面不是 NV12 或 P010 */
   OUTPUT_STRIDE_SMALL,  /* 行距小于亮度一行的字节宽（NV12 为宽、P010 为宽 × 2） */
};

struct OutputLayout {
   OutputLayoutStatus status;
   uint32_t           stride;
   uint32_t           heightAligned;
   uint32_t           ppFormat;   /* 通过时是后处理器格式 */
   const char        *field;
   uint64_t           value;
};

/* 后处理器写进应用的 NV12 或 P010 解码表面自己的两个平面（P010 解码纹理的紧凑区
 * 不用）：行距取表面的行距、对齐高度取表面的对齐高度（带 BIND_DECODER 时按 64 行
 * 对齐），色度起点 = 行距 × 对齐高度，与表面布局的色度平面偏移同一公式。寄存器库
 * 要求行距是 16 的倍数且不小于亮度一行的字节宽（NV12 为宽、P010 为宽 × 2）、对齐
 * 高度是 8 的倍数且不小于 align(帧高, 8)。dxgiFormat 取 DXGI 的原值。 */
inline OutputLayout
OutputLayoutFor(uint32_t dxgiFormat, uint64_t rowPitch, uint32_t alignedHeight,
                uint32_t frameWidth, uint32_t frameHeight)
{
   OutputLayout o;
   o.status = OUTPUT_OK;
   o.stride = 0;
   o.heightAligned = 0;
   o.ppFormat = 0;
   o.field = "";
   o.value = 0;
   const uint64_t rowBytes = (uint64_t)frameWidth * (dxgiFormat == DXGI_P010 ? 2u : 1u);
   if (dxgiFormat != DXGI_NV12 && dxgiFormat != DXGI_P010) {
      o.status = OUTPUT_FORMAT;
      o.field = "output.Format";
      o.value = dxgiFormat;
   } else if (rowPitch > 0xFFFFFFFFull || rowPitch == 0u ||
              (rowPitch % VCODEC_AV1_PP_STRIDE_ALIGN) != 0u) {
      o.status = OUTPUT_STRIDE;
      o.field = "output.RowPitch";
      o.value = rowPitch;
   } else if (rowPitch < rowBytes) {
      o.status = OUTPUT_STRIDE_SMALL;
      o.field = "output.RowPitch";
      o.value = rowPitch;
   } else if ((alignedHeight % VCODEC_AV1_PP_HEIGHT_ALIGN) != 0u) {
      o.status = OUTPUT_HEIGHT_ALIGN;
      o.field = "output.AlignedHeight";
      o.value = alignedHeight;
   } else if (alignedHeight <
              ((frameHeight + VCODEC_AV1_PP_HEIGHT_ALIGN - 1u) &
               ~(VCODEC_AV1_PP_HEIGHT_ALIGN - 1u))) {
      o.status = OUTPUT_HEIGHT_SMALL;
      o.field = "output.AlignedHeight";
      o.value = alignedHeight;
   } else {
      o.stride = (uint32_t)rowPitch;
      o.heightAligned = alignedHeight;
      o.ppFormat = PpFormatForOutput(dxgiFormat);
   }
   return o;
}

/* ------------------------------------------------------------------ */
/* 8. 结束帧的组库输入                                                 */
/* ------------------------------------------------------------------ */

/* 组库输入要的地址与 CPU 指针：调用方从作业槽、解码器级块、每作业块与输出目标
 * 取来（与 D3D 无关）。streamGpu 是码流块在视频单元一侧的 32 位地址（调用方已核对
 * 不超过 4 GiB）；streamLength 是应用交来的本帧字节数，streamCapacity 是码流块的
 * 容量；decGpu/decCpu 是解码器级块；cdfInGpu/cdfOutGpu 是每作业块的 CDF 输入表与
 * 输出表的地址；output 四项取输出目标与 OutputLayoutFor 的结果；decoderLayout 是
 * 建解码器时算的布局（解码器级块、每作业块与内部参考面都按它建），库按它核对本帧
 * 装得下并取各段偏移，不能为空。 */
struct BuildResources {
   uint32_t streamGpu;
   uint8_t *streamCpu;
   uint32_t streamLength;
   uint32_t streamCapacity;
   uint32_t av1_tile_size_bytes;
   uint64_t decGpu;
   uint8_t *decCpu;
   uint64_t cdfInGpu;
   uint64_t cdfOutGpu;
   uint64_t outputAddr;
   uint32_t outputStride;
   uint32_t outputHeightAligned;
   uint32_t outputFormat;
   const VCODEC_AV1_LAYOUT *decoderLayout;
};

/* 一帧的组库输入与写表。bin.Priv 指向本结构的 table；bin 里的指针指向调用方的
 * 图像参数、tile 表与表面表，本结构在调用期间不动。table 由库按可写表逐条写，
 * 提交时交给视频上下文。 */
struct FrameBuild {
   VCODEC_AV1_BUILD_IN bin;
   RKG_VID_SUB_PRIV    table;
};

/* 结束帧的组库输入：把图像参数、tile 表、表面表（各纹理号的内部参考地址与 CDF
 * 副本指针随它进库）、码流、解码器级块与它的布局、两张 CDF 表与输出目标填进 bin；
 * 写表清零后交给 Priv。预留区两项写 0（用户态读不到预留区），超时阈值 0 表示库取
 * 固定的周期数。前提：out、tiles、surfaces 与 r 里的 streamCpu、decCpu、
 * decoderLayout 非空（调用方在此之前已核对缓冲集合、位深、布局与映射，缺一项时在
 * 调用方拒绝，本函数不判定）。 */
inline void
PrepareAv1Build(const DXVA_PicParams_AV1 &pic, const DXVA_Tile_AV1 *tiles,
                uint32_t tileCount, const VCODEC_AV1_SURFACE *surfaces,
                const BuildResources &r, FrameBuild *out)
{
   memset(&out->bin, 0, sizeof out->bin);
   out->bin.Pp = &pic;
   out->bin.Tiles = tiles;
   out->bin.TileCount = tileCount;
   out->bin.TileSizeBytes = r.av1_tile_size_bytes;
   out->bin.StreamGpu = r.streamGpu;
   out->bin.StreamCpu = r.streamCpu;
   out->bin.StreamLength = r.streamLength;
   out->bin.StreamCapacity = r.streamCapacity;
   out->bin.Surfaces = surfaces;
   out->bin.OutputAddr = r.outputAddr;
   out->bin.OutputStride = r.outputStride;
   out->bin.OutputHeightAligned = r.outputHeightAligned;
   out->bin.OutputFormat = r.outputFormat;
   out->bin.DecGpu = r.decGpu;
   out->bin.DecCpu = r.decCpu;
   out->bin.CdfInGpu = r.cdfInGpu;
   out->bin.CdfOutGpu = r.cdfOutGpu;
   memset(&out->table, 0, sizeof out->table);
   out->bin.Priv = &out->table;
   out->bin.ResvStart = 0u;
   out->bin.ResvSize = 0u;
   out->bin.TimeoutThreshold = 0u;
   out->bin.DecoderLayout = r.decoderLayout;
}

} /* namespace d3d10umd_vidav1 */
