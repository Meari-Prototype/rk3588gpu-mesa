/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoHevcState.h --
 *    HEVC 解码器状态的纯逻辑。入口（解码器公共层 vcore_decode.cpp 的建块与
 *    vcore_decode_hevc.cpp 的结束帧、VideoSubmit.cpp 与 D3D9VideoDecode.cpp 的
 *    提交缓冲）用本头做这几件事：
 *      1. 一帧的缓冲集合：图像参数 1 份（DXVA_PicParams_HEVC；范围扩展的大小
 *         写原因拒绝）、量化矩阵 0 或 1 份、片控制 N 项（1 ≤ N ≤ 每帧片段数
 *         上限）、码流 1 份；其它类型拒绝。判定用三种格式共用的 CheckBufferSet
 *         （VideoDecoderState.h），本头只给 HEVC 的规则与落点容量。
 *      2. 片的复制计划：DXVA 只规定每个片段在码流缓冲里的位置与字节数，片段
 *         之间、首个片段之前可以有别的字节；寄存器库要求片段首尾相接、从偏移 0
 *         起、覆盖整个码流长度。计划按片表把各片段依次前移到偏移 0 起首尾相接，
 *         并重算片表；片段按位置递增且互不重叠时才能就地前移。
 *      3. 表面号表：CurrPic 与 RefPicList[15] 的 Index7Bits 是应用给表面的号
 *         （Index7Bits 为 127，即 bPicEntry 为 0xFF 或 0x7F，是无效号）。每帧把
 *         开始帧的输出目标（亮度与 colmv 的 32 位地址、行距、对齐高度、位深）记到
 *         CurrPic 一项；P010 目标给的是紧凑区。由表组库的 128 项表面表
 *         （VCODEC_HEVC_SURFACE）：ColmvValid 为"该号最近一次解码已提交、且编码
 *         尺寸与本帧相同"；表里没有的参考号由库按错误参考处理，本头只列出来写日志。
 *      4. 各块大小：行缓冲块、colmv 块、码流块与私有表都取 vcodec_hevc_layout，
 *         不另写算式。建解码器时还不知道编码尺寸与 CTB 大小（都在 SPS 里），
 *         宽高按 64 向上取整（编码尺寸不会超过它），colmv 取三种 CTB 中最大的。
 *      5. "等 IRAP 帧"：提交失败或设备丢失后置位；此后非 IRAP 帧拒绝，IRAP 帧
 *         （IrapPicFlag 为 1）到来时清除。
 *      6. 结束帧组库输入（PrepareHevcFrame）：上面几项依次判定，全部通过后才把
 *         片段前移到码流块偏移 0 起首尾相接，填好交给 vcodec_hevc_build 的输入。
 *
 *    依赖：标准头、<windows.h>、<dxva.h>、主仓库 driver/ 的 rk3588gpu_wddm.h、
 *    寄存器库的公开头 vcodec_hevc.h（纯 C，按 C 链接包含）与 VideoDecoderState.h。
 *    本头不分配、不写日志、没有全局可写状态；判定只在成功时改调用方给的表与
 *    状态，出错时出参给出字段名与取值。
 */
// 文档：VID-D11V-DEC
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <windows.h>

/* 解码段保留，其余三段跳过（写法照 VideoCaps.h）。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__
#include <dxva.h>

/* 契约头按 C++ 处理，库的头按 C 链接包含（库是纯 C，头不带 extern "C"）。 */
#include "rk3588gpu_wddm.h"
#ifdef __cplusplus
extern "C" {
#endif
#include "vcodec_hevc.h"
#ifdef __cplusplus
}
#endif

#include "VideoDecoderState.h"

namespace d3d10umd_vidhevc {

using d3d10umd_viddec::SURFACE_COUNT;
using d3d10umd_viddec::SURFACE_INDEX_MAX;

/* ------------------------------------------------------------------ */
/* 1. 图像参数里要用的几项                                             */
/* ------------------------------------------------------------------ */

enum {
   REF_LIST_COUNT = 15u,   /* RefPicList 的项数 */
   SLICE_MAX      = 600u,  /* 每帧片段数的硬界（与 VideoCaps.h 的 HEVC_SLICE_MAX 相同） */
};

/* Index7Bits 为 127 是无效号（bPicEntry 为 0xFF 或 0x7F 两种写法同判）。 */
inline bool
PicEntryInvalid(const DXVA_PicEntry_HEVC &e)
{
   return e.Index7Bits == SURFACE_INDEX_MAX;
}

inline uint32_t
PicEntryIndex(const DXVA_PicEntry_HEVC &e)
{
   return (uint32_t)e.Index7Bits;
}

/* 编码尺寸（像素）：PicWidthInMinCbsY × MinCbSizeY，MinCbSizeY =
 * 1 << (log2_min_luma_coding_block_size_minus3 + 3)。 */
struct CodedSize {
   uint32_t width;
   uint32_t height;
};

inline CodedSize
PictureCodedSize(const DXVA_PicParams_HEVC &pic)
{
   const uint32_t log2min = (uint32_t)pic.log2_min_luma_coding_block_size_minus3 + 3u;
   CodedSize s;
   s.width = (uint32_t)pic.PicWidthInMinCbsY << (log2min & 31u);
   s.height = (uint32_t)pic.PicHeightInMinCbsY << (log2min & 31u);
   return s;
}

/* 码流的位深：bit_depth_luma_minus8 + 8（两个位深不同或不是 8、10 由库拒绝）。 */
inline uint32_t
PictureBitDepth(const DXVA_PicParams_HEVC &pic)
{
   return (uint32_t)pic.bit_depth_luma_minus8 + 8u;
}

/* ------------------------------------------------------------------ */
/* 2. 缓冲集合与落点容量                                               */
/* ------------------------------------------------------------------ */

/* HEVC 的规则：图像参数 DXVA_PicParams_HEVC，量化矩阵 DXVA_Qmatrix_HEVC 可缺，
 * 片控制 n × DXVA_Slice_HEVC_Short（1 ≤ n ≤ sliceMax）。sliceMax 取 VideoCaps.h
 * 的 HevcSliceControlCap。 */
inline d3d10umd_viddec::BufferSetRule
HevcBufferSetRule(uint32_t sliceMax)
{
   d3d10umd_viddec::BufferSetRule r;
   r.picSize = (uint32_t)sizeof(DXVA_PicParams_HEVC);
   r.qmSize = (uint32_t)sizeof(DXVA_Qmatrix_HEVC);
   r.sliceUnit = (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
   r.sliceMax = sliceMax < (uint32_t)SLICE_MAX ? sliceMax : (uint32_t)SLICE_MAX;
   r.sliceManyIsCount = false;
   return r;
}

/* 一帧缓冲集合的复核结果。value 是写日志的取值：三种"缺份数"的原因给该类的
 * 份数，其余给 offending 的类型值或大小。rangeExt 为真表示图像参数的大小正是
 * DXVA_PicParams_HEVC_RangeExt（范围扩展不支持，日志另写这一句）。 */
struct HevcFrameBufferCheck {
   d3d10umd_viddec::BufferSetCheck check;
   uint32_t                        value;
   bool                            rangeExt;
};

inline HevcFrameBufferCheck
CheckHevcFrameBuffers(const d3d10umd_viddec::FrameBuffers &f, uint32_t sliceMax)
{
   using namespace d3d10umd_viddec;
   const d3d10umd_viddec::FrameBufferCheck c = CheckFrameBuffersFor(f, HevcBufferSetRule(sliceMax));
   HevcFrameBufferCheck r;
   r.check = c.check;
   r.value = c.value;
   r.rangeExt = r.check.status == BUFFERSET_PIC_PARAMS_SIZE &&
                r.check.offendingSize == (uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt);
   return r;
}

/* 提交缓冲阶段每类缓冲的落点容量。图像参数按范围扩展的大小收（再大才在提交
 * 缓冲时拒绝），好让结束帧按"范围扩展不支持"写出原因；量化矩阵与片控制按
 * HEVC 的结构；码流是作业槽码流块的字节数。 */
inline uint64_t
HevcSubmitBufferCapacity(uint32_t bufferType, uint32_t sliceCap, uint64_t streamBytes)
{
   return d3d10umd_viddec::SubmitBufferCapacityFor(
      bufferType, (uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt),
      (uint32_t)sizeof(DXVA_Qmatrix_HEVC), (uint32_t)sizeof(DXVA_Slice_HEVC_Short),
      sliceCap, streamBytes);
}

/* ------------------------------------------------------------------ */
/* 3. 片的复制计划                                                     */
/* ------------------------------------------------------------------ */

enum SliceCopyStatus {
   SLICE_COPY_OK,
   SLICE_COPY_EMPTY,  /* 没有片段，或码流长度为 0 */
   SLICE_COPY_CHOP,   /* wBadSliceChopping 不是 0（1～3 都拒绝：片段不完整） */
   SLICE_COPY_RANGE,  /* 片段为空，或位置加字节数越出码流 */
   SLICE_COPY_ORDER,  /* 片段的位置在前一片段的终点之前（乱序或重叠） */
};

/* 计划的结果。bytes 是首尾相接之后的码流长度；moved 为真表示至少有一个片段
 * 要前移（片段之间或之前有别的字节）。不成立时 index 是那一项，value 是它的
 * 位置（CHOP 时是 wBadSliceChopping，EMPTY 时是码流长度）。 */
struct SliceCopyPlan {
   SliceCopyStatus status;
   uint32_t        bytes;
   bool            moved;
   uint32_t        index;
   uint32_t        value;
};

/* 由片表定复制计划，新片表写进 out（与 in 同长，可以与 in 是同一个数组）：
 * 片段 i 的新位置是前面各片段字节数之和，字节数与 chopping 不变。片段内的字节
 * 原样保留（起始码与末尾的零都不动），只去掉片段之外的字节。 */
inline SliceCopyPlan
PlanSliceCopy(const DXVA_Slice_HEVC_Short *in, uint32_t count,
              uint32_t streamBytes, DXVA_Slice_HEVC_Short *out)
{
   SliceCopyPlan p;
   p.status = SLICE_COPY_EMPTY;
   p.bytes = 0u;
   p.moved = false;
   p.index = 0u;
   p.value = streamBytes;
   if (!in || !out || count == 0u || streamBytes == 0u)
      return p;

   uint64_t prevEnd = 0u;
   for (uint32_t i = 0; i < count; ++i) {
      const uint64_t loc = in[i].BSNALunitDataLocation;
      const uint64_t end = loc + (uint64_t)in[i].SliceBytesInBuffer;
      p.index = i;
      p.value = in[i].BSNALunitDataLocation;
      if (in[i].wBadSliceChopping != 0u) {
         p.status = SLICE_COPY_CHOP;
         p.value = in[i].wBadSliceChopping;
         return p;
      }
      if (in[i].SliceBytesInBuffer == 0u || end > (uint64_t)streamBytes) {
         p.status = SLICE_COPY_RANGE;
         return p;
      }
      if (loc < prevEnd) {
         p.status = SLICE_COPY_ORDER;
         return p;
      }
      prevEnd = end;
   }

   uint32_t write = 0u;
   for (uint32_t i = 0; i < count; ++i) {
      const uint32_t loc = in[i].BSNALunitDataLocation;
      const uint32_t bytes = in[i].SliceBytesInBuffer;
      const uint16_t chop = in[i].wBadSliceChopping;
      if (loc != write)
         p.moved = true;
      out[i].BSNALunitDataLocation = write;
      out[i].SliceBytesInBuffer = bytes;
      out[i].wBadSliceChopping = chop;
      write += bytes;
   }
   p.status = SLICE_COPY_OK;
   p.bytes = write;
   p.index = 0u;
   p.value = 0u;
   return p;
}

/* 按计划就地前移：from 是原片表，to 是 PlanSliceCopy 出的新片表。新位置不大于
 * 原位置（前面的片段只会变短），依次 memmove 不会盖住还没搬的片段。 */
inline void
ApplySliceCopy(uint8_t *stream, const DXVA_Slice_HEVC_Short *from,
               const DXVA_Slice_HEVC_Short *to, uint32_t count)
{
   for (uint32_t i = 0; i < count; ++i) {
      if (from[i].BSNALunitDataLocation != to[i].BSNALunitDataLocation)
         memmove(stream + to[i].BSNALunitDataLocation,
                 stream + from[i].BSNALunitDataLocation, to[i].SliceBytesInBuffer);
   }
}

inline const char *
SliceCopyFieldText(SliceCopyStatus st)
{
   switch (st) {
   case SLICE_COPY_EMPTY: return "bitstream.size";
   case SLICE_COPY_CHOP:  return "slice.wBadSliceChopping";
   case SLICE_COPY_RANGE: return "slice.BSNALunitDataLocation+SliceBytesInBuffer";
   case SLICE_COPY_ORDER: return "slice.BSNALunitDataLocation(order)";
   default:               return "slice";
   }
}

/* ------------------------------------------------------------------ */
/* 4. 表面号表                                                         */
/* ------------------------------------------------------------------ */

/* 一号一项。surface 是库要的表面结构（亮度与 colmv 地址、行距、对齐高度、
 * 位深）；width、height 是这一号最近一次解码的编码尺寸，committed 是那一次解码
 * 已提交（ColmvValid 由这三项与本帧的编码尺寸定，组表时算）。 */
struct SurfaceEntry {
   bool                used;
   VCODEC_HEVC_SURFACE surface;
   uint32_t            width;
   uint32_t            height;
   bool                committed;
};

inline uint64_t
SurfaceEntryLuma(const SurfaceEntry &e)
{
   return (uint64_t)e.surface.LumaGpu;
}

typedef d3d10umd_viddec::SurfaceTableOf<SurfaceEntry> SurfaceTable;
using d3d10umd_viddec::SurfaceTableInit;
using d3d10umd_viddec::SurfaceFind;
using d3d10umd_viddec::SurfaceClear;

/* 解码单元在当前层的输出目标（vcore_decode.h 的 VideoCoreTarget 的纯值）。 */
struct OutputTarget {
   uint32_t lumaGpu;
   uint32_t colmvGpu;
   uint32_t stride;
   uint32_t heightAligned;
   uint32_t bitDepth;
};

enum SurfaceRecordResult {
   SURFACE_RECORD_OK,
   SURFACE_RECORD_INVALID_CURRPIC, /* CurrPic 的 Index7Bits 为 127 */
};

struct SurfaceRecord {
   SurfaceRecordResult result;
   uint32_t            index;
   bool                replaced; /* 同号原来记着别的表面 */
};

/* 把输出目标记到 CurrPic 一项。colmvGpu 给 0 时沿用这号已有的 colmv 块。
 * 编码尺寸取本帧图像参数；committed 清零，等提交成功后 SurfaceMarkCommitted。 */
inline SurfaceRecord
RecordCurrentSurface(SurfaceTable &t, const DXVA_PicParams_HEVC &pic,
                     const OutputTarget &target)
{
   SurfaceRecord r;
   r.result = SURFACE_RECORD_OK;
   r.replaced = false;
   r.index = PicEntryIndex(pic.CurrPic);
   if (PicEntryInvalid(pic.CurrPic)) {
      r.result = SURFACE_RECORD_INVALID_CURRPIC;
      return r;
   }
   SurfaceEntry &e = t.entry[r.index];
   const uint32_t colmv = target.colmvGpu != 0u ? target.colmvGpu : e.surface.ColmvGpu;
   const CodedSize sz = PictureCodedSize(pic);
   r.replaced = e.used && e.surface.LumaGpu != target.lumaGpu;
   e.used = true;
   e.surface.LumaGpu = target.lumaGpu;
   e.surface.ColmvGpu = colmv;
   e.surface.Stride = target.stride;
   e.surface.HeightAligned = target.heightAligned;
   e.surface.BitDepth = target.bitDepth;
   e.surface.ColmvValid = 0u;
   e.width = sz.width;
   e.height = sz.height;
   e.committed = false;
   return r;
}

/* 提交成功后记一次提交。号不在表里回 false。 */
inline bool
SurfaceMarkCommitted(SurfaceTable &t, uint32_t index)
{
   SurfaceEntry *e = SurfaceFind(t, index);
   if (!e)
      return false;
   e->committed = true;
   return true;
}

/* 组表结果。ok 为假表示当前帧的号无效或不在表里（badIndex 带出那个号）。
 * missing 是 RefPicList 里有效、但表里没有的号（升序、去重），日志每个号写一次；
 * 库把这些参考换成错误参考（POC 最近的可用参考，没有时是当前帧）。 */
struct LibSurfaceBuild {
   VCODEC_HEVC_SURFACE surfaces[SURFACE_COUNT];
   uint32_t            missing[REF_LIST_COUNT];
   uint32_t            missingCount;
   bool                ok;
   uint32_t            badIndex;
};

inline LibSurfaceBuild
BuildLibrarySurfaces(const SurfaceTable &t, const DXVA_PicParams_HEVC &pic)
{
   LibSurfaceBuild b;
   memset(&b, 0, sizeof(b));

   const uint32_t cur = PicEntryIndex(pic.CurrPic);
   if (PicEntryInvalid(pic.CurrPic) || !t.entry[cur].used) {
      b.badIndex = cur;
      return b;
   }

   const CodedSize sz = PictureCodedSize(pic);
   for (uint32_t i = 0; i < SURFACE_COUNT; ++i) {
      const SurfaceEntry &e = t.entry[i];
      if (!e.used)
         continue;
      b.surfaces[i] = e.surface;
      b.surfaces[i].ColmvValid =
         (e.committed && e.surface.ColmvGpu != 0u && e.width == sz.width &&
          e.height == sz.height) ? 1u : 0u;
   }

   bool named[SURFACE_COUNT] = { false };
   for (uint32_t k = 0; k < REF_LIST_COUNT; ++k) {
      if (!PicEntryInvalid(pic.RefPicList[k]))
         named[PicEntryIndex(pic.RefPicList[k])] = true;
   }
   for (uint32_t i = 0; i < SURFACE_COUNT; ++i) {
      if (named[i] && !t.entry[i].used && b.missingCount < (uint32_t)REF_LIST_COUNT)
         b.missing[b.missingCount++] = i;
   }
   b.ok = true;
   return b;
}

/* ------------------------------------------------------------------ */
/* 5. 各块大小                                                         */
/* ------------------------------------------------------------------ */

struct BlockSizes {
   uint64_t rcbSize;     /* 行缓冲块 */
   uint64_t colmvSize;   /* 一个表面号的 colmv 块 */
   uint64_t streamSize;  /* 一个作业槽的码流块 */
   uint32_t privSize;    /* 一个作业槽的私有表 */
};

enum BlockSizesStatus {
   BLOCKS_OK,
   BLOCKS_LAYOUT_REJECTED, /* 布局层拒绝：布局码、字段名与取值原样透传 */
};

struct BlockSizesResult {
   BlockSizesStatus status;
   BlockSizes       sizes;
   uint32_t         layoutCode;
   const char      *field;
   uint32_t         value;
};

/* 宽高按 64 向上取整（VideoDecoderState.h 的公共函数）：编码尺寸是最小 CB 的
 * 整数倍，最小 CB 不超过最大 CTB（64），解码器描述的宽高按 64 取整后不会小于
 * 合规码流的编码尺寸。8192 与 4352 都是 64 的倍数，取整不会越过库的上界。 */
using d3d10umd_viddec::AlignUp64;

/* 算建解码器时的各块大小。width、height 是解码器描述的样本尺寸；bitDepth 是
 * profile 的位深（Main 为 8，Main10 为 10）；streamLength 是码流缓冲的字节数
 * （VideoCaps.h 的 BitstreamBufferSize）。行距按 align(字节宽, 64)、对齐高度按
 * 取整后的高给布局函数（只用于核对与块大小，不是输出表面的布局）。colmv 取
 * CTB 16、32、64 三种布局中最大的一份。 */
inline BlockSizesResult
ComputeBlockSizes(uint32_t width, uint32_t height, uint32_t bitDepth,
                  uint32_t streamLength)
{
   BlockSizesResult r;
   memset(&r, 0, sizeof(r));
   r.status = BLOCKS_OK;
   r.layoutCode = VCODEC_HEVC_LAYOUT_OK;

   const uint32_t w = AlignUp64(width);
   const uint32_t h = AlignUp64(height);
   const uint32_t byteWidth = bitDepth == 10u ? (uint32_t)(((uint64_t)w * 10u + 7u) / 8u) : w;
   const uint32_t stride = AlignUp64(byteWidth);
   static const uint32_t ctbs[3] = { VCODEC_HEVC_CTB_16, VCODEC_HEVC_CTB_32,
                                     VCODEC_HEVC_CTB_64 };
   for (uint32_t k = 0; k < 3u; ++k) {
      VCODEC_HEVC_LAYOUT layout;
      VCODEC_LAYOUT_ERROR err;
      memset(&err, 0, sizeof(err));
      const uint32_t code = vcodec_hevc_layout(w, h, bitDepth, ctbs[k], stride, h,
                                               streamLength, &layout, &err);
      if (code != VCODEC_HEVC_LAYOUT_OK) {
         r.status = BLOCKS_LAYOUT_REJECTED;
         r.layoutCode = code;
         r.field = err.Field;
         r.value = err.Value;
         return r;
      }
      if (layout.ColmvSize > r.sizes.colmvSize)
         r.sizes.colmvSize = layout.ColmvSize;
      r.sizes.rcbSize = layout.RcbSize;
      r.sizes.streamSize = layout.StreamSize;
      r.sizes.privSize = layout.Priv.Size;
   }
   return r;
}

/* 一帧的编码尺寸能否放进解码器级的块（VideoDecoderState.h 的 CheckCodedSize，
 * 三种格式共用）。行缓冲块与每号 colmv 块按建解码器时的样本宽高向上取整到 64
 * 算（ComputeBlockSizes），编码尺寸取 PictureCodedSize。 */
using d3d10umd_viddec::CodedSizeCheck;

inline CodedSizeCheck
CheckCodedSize(const DXVA_PicParams_HEVC &pic, uint32_t decoderWidth,
               uint32_t decoderHeight)
{
   const CodedSize sz = PictureCodedSize(pic);
   return d3d10umd_viddec::CheckCodedSize(sz.width, sz.height, decoderWidth,
                                          decoderHeight);
}

/* ------------------------------------------------------------------ */
/* 6. 等 IRAP 帧                                                       */
/* ------------------------------------------------------------------ */

/* 提交失败或设备丢失之后，失败那一帧的表面没有解出来，后面引用它的帧会解错；
 * 等到 IRAP 帧（它不引用之前的帧）再接着解。等待用 VideoDecoderState.h 的公共
 * 状态机（RecoveryWait），HEVC 的恢复点是 IrapPicFlag 为 1 的帧。 */
using d3d10umd_viddec::RecoveryWait;
using d3d10umd_viddec::RecoveryWaitInit;
using d3d10umd_viddec::RecoveryWaitMarkFailed;

enum FrameAdmitStatus {
   FRAME_ADMIT_OK,        /* 不在等待，照收 */
   FRAME_ADMIT_RECOVER,   /* 等待中收到 IRAP 帧：清除等待，本帧是恢复帧 */
   FRAME_ADMIT_NOT_IRAP,  /* 等待中而本帧不是 IRAP 帧：拒绝 */
};

inline FrameAdmitStatus
AdmitFrame(RecoveryWait &w, const DXVA_PicParams_HEVC &pic)
{
   const d3d10umd_viddec::RecoveryAdmit r =
      d3d10umd_viddec::RecoveryWaitAdmit(w, pic.IrapPicFlag != 0);
   return r == d3d10umd_viddec::RECOVERY_ADMIT_OK      ? FRAME_ADMIT_OK
        : r == d3d10umd_viddec::RECOVERY_ADMIT_RECOVER ? FRAME_ADMIT_RECOVER
                                                       : FRAME_ADMIT_NOT_IRAP;
}

/* 恢复帧是 CRA 或 BLA（IRAP 而不是 IDR）时，按解码次序在它之后、POC 在它之前的
 * 图像是前导图像：RASL 引用恢复点之前的图像（等待期间没有解出），RADL 虽然可解，
 * 但与 RASL 无法从 DXVA 的入参区分。照 MPP 的出错处理分支，记下恢复帧的 POC，此后
 * POC 小于它的非 IRAP 图像一律不解；第一个 POC 大于它的图像，或者下一个 IDR，结束
 * 这一段 [参考: ext-src/rockchip-mpp/mpp/codec/dec/h265/h265d_flow.c:1085-1107]。
 * DXVA 不带 nal_unit_type 与 NoRaslOutputFlag，只有 IrapPicFlag、IdrPicFlag 与
 * CurrPicOrderCntVal [SDK: um/dxva.h]，判定只用这三项。恢复帧是 IDR 时
 * 没有前导图像要跳过。skipped 是这一段跳过的图像数（拒绝行写出）。 */
struct LeadingSkip {
   bool     active;
   int32_t  poc;
   uint32_t skipped;
};

inline void
LeadingSkipInit(LeadingSkip &l)
{
   l.active = false;
   l.poc = 0;
   l.skipped = 0u;
}

enum LeadingVerdict {
   LEADING_OK,    /* 照收 */
   LEADING_SKIP,  /* 恢复帧的前导图像：写原因拒绝，不置等待 */
};

/* PrepareHevcFrame 收下这一帧之后调；recovered 是它给出的"本帧是恢复帧"。 */
inline LeadingVerdict
LeadingSkipAdmit(LeadingSkip &l, const DXVA_PicParams_HEVC &pic, bool recovered)
{
   if (recovered) {
      l.active = pic.IdrPicFlag == 0;
      l.poc = pic.CurrPicOrderCntVal;
      l.skipped = 0u;
      return LEADING_OK;
   }
   if (!l.active)
      return LEADING_OK;
   if (pic.IrapPicFlag != 0) {
      if (pic.IdrPicFlag != 0 || pic.CurrPicOrderCntVal > l.poc)
         l.active = false;
      return LEADING_OK;
   }
   if (pic.CurrPicOrderCntVal < l.poc) {
      ++l.skipped;
      return LEADING_SKIP;
   }
   l.active = false;
   return LEADING_OK;
}

/* ------------------------------------------------------------------ */
/* 7. 结束帧：一帧的缓冲、等 IRAP 帧与组库输入                         */
/* ------------------------------------------------------------------ */

/* 组库输入要的地址与 CPU 指针：调用方从作业槽与解码器取来。码流块的 CPU 指针
 * 可写：片段在这里前移成首尾相接，库再把补齐处清零。 */
struct BuildResources {
   uint8_t *streamCpu;
   uint32_t streamGpu;
   uint32_t streamCapacity;
   uint8_t *privCpu;
   uint32_t privGpu;
   uint32_t rcbGpu;
};

enum FramePrepareStatus {
   FRAME_PREPARE_OK,
   FRAME_PREPARE_ARGUMENT,  /* out、码流或私有表的 CPU 指针为空：调用方的编程错误 */
   FRAME_PREPARE_BUFFERS,   /* 缓冲集合不通过：field 与 value 带出，rangeExt 标出范围扩展 */
   FRAME_PREPARE_STREAM,    /* 本帧字节数超过作业槽码流块的容量 */
   FRAME_PREPARE_NOT_IRAP,  /* 等 IRAP 帧中而本帧不是 IRAP 帧 */
   FRAME_PREPARE_BIT_DEPTH, /* 10 位码流而输出目标是 NV12（没有紧凑区，放不下 10 位） */
   FRAME_PREPARE_SLICES,    /* 片的复制计划不成立：field 与 value 带出 */
   FRAME_PREPARE_SURFACE,   /* CurrPic 无效，或当前帧的号不在表面号表里 */
};

/* 一帧组库输入的中间结果与失败原因。in 里的指针指向本结构的 pic、qm、slices
 * 与 lib.surfaces，本结构在调用期间不动，返回后直接交给 vcodec_hevc_build。
 * tableAfter 是记入当前帧之后的表面号表副本：提交成功才写回调用方的表（并
 * SurfaceMarkCommitted），失败帧的表面不留作后续帧的参考。bitDepth 是交给库的
 * 位深（码流的位深），P010 目标的转换按它拆包。 */
struct FramePrepare {
   FramePrepareStatus     status;
   const char            *field;
   uint32_t               value;
   bool                   rangeExt;
   bool                   recovered;    /* 等 IRAP 帧中收到 IRAP 帧：本帧是恢复帧 */
   bool                   moved;        /* 片段在码流块里前移过 */
   uint32_t               surfaceIndex; /* CurrPic 的号 */
   uint32_t               bitDepth;
   uint32_t               streamBytes;  /* 首尾相接之后的码流长度 */
   uint32_t               sliceCount;
   DXVA_PicParams_HEVC    pic;
   DXVA_Qmatrix_HEVC      qm;
   DXVA_Slice_HEVC_Short  slices[SLICE_MAX];
   LibSurfaceBuild        lib;
   SurfaceTable           tableAfter;
   VCODEC_HEVC_BUILD_IN   in;
};

/* 结束帧组库输入：缓冲集合核对 → 码流容量 → 等 IRAP 帧 → 位深与输出目标 →
 * 片的复制计划 → 表面号表记入 → 组库的表 → 片段前移 → 填库的输入。任一判定
 * 不通过时 status、field 与 value 给出原因，码流块、表与等待状态都不改（等
 * IRAP 帧的判定先记下原状态，后续失败时恢复）。qm 在本帧没交量化矩阵时为空；
 * slices 有 buffers 记的项数。target 的 lumaGpu、colmvGpu、stride 与
 * heightAligned 取输出目标（P010 目标是紧凑区），bitDepth 由本函数按码流填；
 * compact 为真表示输出目标是紧凑区。预留区两项写 0（用户态读不到预留区），超时
 * 阈值 0 表示按像素数分档。 */
inline FramePrepareStatus
PrepareHevcFrame(RecoveryWait &wait, const SurfaceTable &table,
                 const DXVA_PicParams_HEVC &pic, const DXVA_Qmatrix_HEVC *qm,
                 const DXVA_Slice_HEVC_Short *slices,
                 const d3d10umd_viddec::FrameBuffers &buffers, uint32_t sliceMax,
                 uint32_t streamBytes, const BuildResources &r,
                 const OutputTarget &target, bool compact, FramePrepare *out)
{
   if (!out)
      return FRAME_PREPARE_ARGUMENT;
   memset(out, 0, sizeof(*out));
   out->status = FRAME_PREPARE_OK;
   if (!r.streamCpu || !r.privCpu || !slices) {
      out->status = FRAME_PREPARE_ARGUMENT;
      out->field = !r.streamCpu ? "stream.cpu" : (!r.privCpu ? "priv.cpu" : "slices");
      return out->status;
   }

   const HevcFrameBufferCheck bc = CheckHevcFrameBuffers(buffers, sliceMax);
   if (bc.check.status != d3d10umd_viddec::BUFFERSET_OK) {
      out->status = FRAME_PREPARE_BUFFERS;
      out->field = d3d10umd_viddec::BufferSetFieldText(bc.check.status);
      out->value = bc.value;
      out->rangeExt = bc.rangeExt;
      return out->status;
   }
   const uint32_t count = bc.check.sliceCount;

   if (streamBytes > r.streamCapacity) {
      out->status = FRAME_PREPARE_STREAM;
      out->field = "stream.bytes";
      out->value = streamBytes;
      return out->status;
   }

   const RecoveryWait waitBefore = wait;
   const FrameAdmitStatus admit = AdmitFrame(wait, pic);
   if (admit == FRAME_ADMIT_NOT_IRAP) {
      out->status = FRAME_PREPARE_NOT_IRAP;
      out->field = "IrapPicFlag";
      out->value = pic.IrapPicFlag;
      return out->status;
   }

   const uint32_t bitDepth = PictureBitDepth(pic);
   if (bitDepth > 8u && !compact) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_BIT_DEPTH;
      out->field = "bit_depth_luma_minus8";
      out->value = pic.bit_depth_luma_minus8;
      return out->status;
   }

   const SliceCopyPlan plan = PlanSliceCopy(slices, count, streamBytes, out->slices);
   if (plan.status != SLICE_COPY_OK) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_SLICES;
      out->field = SliceCopyFieldText(plan.status);
      out->value = plan.value;
      return out->status;
   }

   OutputTarget t = target;
   t.bitDepth = bitDepth;
   out->tableAfter = table;
   const SurfaceRecord rec = RecordCurrentSurface(out->tableAfter, pic, t);
   if (rec.result != SURFACE_RECORD_OK) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_SURFACE;
      out->field = "CurrPic.bPicEntry";
      out->value = pic.CurrPic.bPicEntry;
      return out->status;
   }
   out->lib = BuildLibrarySurfaces(out->tableAfter, pic);
   if (!out->lib.ok) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_SURFACE;
      out->field = "CurrPic.Index7Bits";
      out->value = out->lib.badIndex;
      return out->status;
   }

   /* 全部判定通过：这时才动码流块。 */
   ApplySliceCopy(r.streamCpu, slices, out->slices, count);

   out->recovered = admit == FRAME_ADMIT_RECOVER;
   out->moved = plan.moved;
   out->surfaceIndex = rec.index;
   out->bitDepth = bitDepth;
   out->streamBytes = plan.bytes;
   out->sliceCount = count;
   out->pic = pic;
   if (qm)
      out->qm = *qm;

   out->in.Pic = &out->pic;
   out->in.Qm = qm ? &out->qm : 0;
   out->in.Slices = out->slices;
   out->in.SliceCount = count;
   out->in.StreamGpu = r.streamGpu;
   out->in.StreamCpu = r.streamCpu;
   out->in.StreamLength = plan.bytes;
   out->in.StreamCapacity = r.streamCapacity;
   out->in.Surfaces = out->lib.surfaces;
   out->in.OutputStride = t.stride;
   out->in.OutputHeight = t.heightAligned;
   out->in.PrivGpu = r.privGpu;
   out->in.PrivCpu = r.privCpu;
   out->in.RcbGpu = r.rcbGpu;
   out->in.ResvStart = 0u;
   out->in.ResvSize = 0u;
   out->in.TimeoutThreshold = 0u;
   return out->status;
}

} /* namespace d3d10umd_vidhevc */
