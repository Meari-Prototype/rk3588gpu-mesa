/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoVp9State.h --
 *    VP9 解码器状态的纯逻辑。入口（解码器公共层 vcore_decode.cpp 的建块与
 *    vcore_decode_vp9.cpp 的结束帧，D3D11 与 D3D9 两侧共用）用本头做六件事：
 *      1. 一帧的缓冲集合核对：图像参数一份、片控制恰 1 项、码流一份；量化矩阵
 *         与其它类型拒绝；片控制多于 1 项拒绝。判定是三种格式共用的
 *         CheckBufferSet（VideoDecoderState.h），本头只给 VP9 的规则。
 *      2. 取帧：从片控制取出这一帧的码流区间（起点与字节数）。片内的位置与
 *         字节数越出码流缓冲、wBadSliceChopping 非 0 在此拒绝；原因带字段名
 *         与取值。D3D11 一侧把这段复制到作业槽码流块的偏移 0——寄存器库只收
 *         BSNALunitDataLocation 为 0 的片。
 *      3. 表面号表：CurrPic 与 ref_frame_map[8] 的 Index7Bits 是应用给表面的号，
 *         驱动不假定它等于纹理层号（同 H.264 的表面号规则）。每帧把开始帧的
 *         输出视图（亮度与 colmv 的 32 位地址、资源的行距与对齐高度、位深）记到
 *         CurrPic.Index7Bits 一项；同号换表面按新表面覆盖；清项供资源销毁。
 *         Index7Bits 为 127（bPicEntry 为 0xFF 或 0x7F）是 DXVA 约定的无效号。
 *      4. 库的 128 项表面表：由表面号表与本帧图像参数构造 VCODEC_VP9_SURFACE
 *         （寄存器库的公开结构，不在本头另立镜像）；项里的行距、对齐高度、
 *         位深、最近一次解码的宽高都取记入时的资源布局。当前帧的号不在表里时
 *         组不出有输出地址的表，带出那个号由提交路径拒绝；被本帧 frame_refs
 *         引用而表里没有的号按库的规则当无效参考，该项填当前帧的地址。
 *      5. 各块大小：上下文块、段图两块、每帧块与行缓冲块全部调
 *         vcodec_vp9_layout 取它的出参，不在本头另写算式；布局层的拒绝原因
 *         原样透传（字段名与取值）。结束帧的编码尺寸核对（CheckCodedSize）
 *         调三种格式共用的一份，本头只取本帧的 width 与 height。
 *      6. "等关键帧"：提交失败或设备丢失后置位；此后非关键帧拒绝并写原因，
 *         关键帧到来时清除，并要求调用方重写缺省表（vcodec_vp9_ctx_init）与
 *         把跨帧状态清成初值（vcodec_vp9_state_init）。
 *
 *    依赖：标准头、<windows.h>、<dxva.h>、主仓库 driver/ 的 rk3588gpu_wddm.h
 *    与寄存器库的公开头（vcodec_vp9.h，纯 C，头不带 extern "C"）。dxva.h 与
 *    库的头都用到 <windows.h> 的基本类型，故本头自己先包含 <windows.h>，避免
 *    extern "C" 把 windows.h 包进 C 链接；dxva.h 的包含宏照 VideoCaps.h，跳过
 *    本头用不到的三段。不引 WDK 的 d3d10umddi.h：DDI 的缓冲类型按原值写出并
 *    注明出处，接线时用 static_assert 对齐（先例 VideoCaps.cpp）。
 *
 *    本头不分配、不写日志、没有全局可写状态，可重入；判定只在成功时改调用方
 *    给的表面号表与"等关键帧"状态，出错时出参给出字段名与取值。
 */
// 文档：VID-D11V-DEC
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
#include "vcodec_vp9.h"
#ifdef __cplusplus
}
#endif

/* 三种格式共用的表面号表模板、缓冲类型与缓冲集合核对。 */
#include "VideoDecoderState.h"

namespace d3d10umd_vidvp9 {

/* ------------------------------------------------------------------ */
/* 1. 表面号与无效号                                                   */
/* ------------------------------------------------------------------ */

/* Index7Bits 是 7 位，号取 0～127，与库的表面表容量一致（库的
 * VCODEC_VP9_STATE 按 128 项记各表面的帧号）；127 是 DXVA 约定的无效号
 * （bPicEntry 为 0xFF 或 0x7F，两种写法同判）。表面号的个数与上限是三种格式
 * 共用的那一对（VideoDecoderState.h），这里只引名字。 */
using d3d10umd_viddec::SURFACE_COUNT;
using d3d10umd_viddec::SURFACE_INDEX_MAX;

enum {
   REF_FRAME_MAP_COUNT = 8u,
   FRAME_REFS_COUNT    = 3u,
};

inline bool
PicEntryInvalid(const DXVA_PicEntry_VPx &e)
{
   return e.Index7Bits == SURFACE_INDEX_MAX;
}

inline uint32_t
PicEntryIndex(const DXVA_PicEntry_VPx &e)
{
   return (uint32_t)e.Index7Bits;
}

/* 关键帧的判定：frame_type 为 0 即关键帧（DXVA 的位域，与 VP9 规范同义）。
 * 恢复路径只收关键帧：intra_only 帧不能是码流的第一帧，不能用来重建解码器。 */
inline bool
FrameIsKeyframe(const DXVA_PicParams_VP9 &pic)
{
   return pic.frame_type == 0u;
}

/* 码流的位深：BitDepthMinus8Luma + 8。profile 0 恒为 8；profile 2 为 10 或 12
 * （12 由寄存器库按位深拒绝）。 */
inline uint32_t
FrameBitDepth(const DXVA_PicParams_VP9 &pic)
{
   return (uint32_t)pic.BitDepthMinus8Luma + 8u;
}

/* 输出目标放得下这一位深：NV12 解码纹理（没有紧凑区）只收 8 位；P010 解码纹理的
 * 紧凑区收 8 位与 10 位（结束帧之后按同一位深转成 P010）。 */
inline bool
OutputTargetAcceptsDepth(uint32_t bitDepth, bool compact)
{
   return bitDepth <= 8u || compact;
}

/* ------------------------------------------------------------------ */
/* 2. 表面号表                                                         */
/* ------------------------------------------------------------------ */

/* 一号一项。used = 这一号记过表面；surface 就是库要的表面结构（亮度地址、
 * colmv 地址、行距、对齐高度、位深、最近一次解码的宽高），组库表时原样交出，
 * 不在这里换一种布局。 */
struct SurfaceEntry {
   bool                 used;
   VCODEC_VP9_SURFACE   surface;
};

inline uint64_t
SurfaceEntryLuma(const SurfaceEntry &e)
{
   return e.surface.YAddress;
}

/* 表的查、清与按亮度清项用公共模板（VideoDecoderState.h）。 */
typedef d3d10umd_viddec::SurfaceTableOf<SurfaceEntry> SurfaceTable;
using d3d10umd_viddec::SurfaceTableInit;
using d3d10umd_viddec::SurfaceFind;
using d3d10umd_viddec::SurfaceClear;

enum SurfaceRecordResult {
   SURFACE_RECORD_OK,
   SURFACE_RECORD_INVALID_CURRPIC, /* CurrPic 无效（Index7Bits 为 127）：没有号可记 */
};

struct SurfaceRecord {
   SurfaceRecordResult result;
   uint32_t            index;    /* 记入（或试图记入）的号 */
   bool                replaced; /* 同号已有别的表面：换表面覆盖 */
};

/* 开始帧把输出视图记到 CurrPic.Index7Bits 一项。lumaGpu 是输出视图折算出的
 * 亮度 32 位地址，colmvGpu 是这一号的 colmv 块地址；stride、heightAligned 与
 * bitDepth 取资源布局（bitDepth 为 8 或 10），width、height 取本帧图像参数，
 * 是这一表面最近一次解码的尺寸。colmvGpu 给 0 表示调用方没有新的块地址：这号
 * 已有块则沿用（colmv 每号一块，不随换表面重建），这号没有块则保持没有。 */
inline SurfaceRecord
RecordCurrentSurface(SurfaceTable &t, const DXVA_PicParams_VP9 &pic,
                     uint32_t lumaGpu, uint32_t colmvGpu, uint32_t stride,
                     uint32_t heightAligned, uint32_t bitDepth)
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
   const uint64_t keepColmv = (colmvGpu != 0u) ? (uint64_t)colmvGpu
                                               : e.surface.ColmvAddress;
   r.replaced = e.used;
   e.used = true;
   e.surface.YAddress      = (uint64_t)lumaGpu;
   e.surface.ColmvAddress  = keepColmv;
   e.surface.Stride        = stride;
   e.surface.HeightAligned = heightAligned;
   e.surface.BitDepth      = bitDepth;
   e.surface.Width         = pic.width;
   e.surface.Height        = pic.height;
   return r;
}

/* ------------------------------------------------------------------ */
/* 3. 库的 128 项表面表                                                */
/* ------------------------------------------------------------------ */

/* 组表结果。ok 为假表示当前帧的号不在表里：开始帧没记或已被清，组不出有输出
 * 地址的表，badIndex 带出那个号。missing 是表里没有、但被本帧的
 * frame_refs[3] 或 ref_frame_map[8] 点名的号（升序、去重），日志层对每个号只写
 * 一次原因；missingRef 是其中被 frame_refs 引用的号——按库的规则当无效参考，
 * 这些号在表里填当前帧（库读不到表面时的地址回退）。ref_frame_map 只点名的号
 * 不进 missingRef：库用它们匹配参考槽的编码宽高，不读它们的地址。 */
struct LibSurfaceBuild {
   VCODEC_VP9_SURFACE surfaces[SURFACE_COUNT];
   uint32_t           missing[SURFACE_COUNT];
   uint32_t           missingCount;
   uint32_t           missingRef[FRAME_REFS_COUNT + REF_FRAME_MAP_COUNT];
   uint32_t           missingRefCount;
   bool               ok;
   uint32_t           badIndex;
};

inline LibSurfaceBuild
BuildLibrarySurfaces(const SurfaceTable &t, const DXVA_PicParams_VP9 &pic)
{
   LibSurfaceBuild b;
   memset(&b, 0, sizeof(b));

   const uint32_t cur = PicEntryIndex(pic.CurrPic);
   if (PicEntryInvalid(pic.CurrPic) || !t.entry[cur].used) {
      b.badIndex = cur; /* 无效 CurrPic 时是 127；日志层按 (无效 / 不在表) 分开写 */
      return b;         /* ok = false */
   }

   /* 表里有的号逐项填。 */
   for (uint32_t i = 0; i < SURFACE_COUNT; ++i)
      if (t.entry[i].used)
         b.surfaces[i] = t.entry[i].surface;

   /* 本帧点名的号：frame_refs[3] 与 ref_frame_map[8]，无效号跳过。按号从小到
    * 大收集，缺项表因而是升序、去重的。 */
   bool named[SURFACE_COUNT] = { false };
   bool referenced[SURFACE_COUNT] = { false };
   for (uint32_t k = 0; k < FRAME_REFS_COUNT; ++k) {
      if (PicEntryInvalid(pic.frame_refs[k]))
         continue;
      const uint32_t r = PicEntryIndex(pic.frame_refs[k]);
      named[r] = true;
      referenced[r] = true;
   }
   for (uint32_t j = 0; j < REF_FRAME_MAP_COUNT; ++j) {
      if (PicEntryInvalid(pic.ref_frame_map[j]))
         continue;
      named[PicEntryIndex(pic.ref_frame_map[j])] = true;
   }

   for (uint32_t r = 0; r < SURFACE_COUNT; ++r) {
      if (!named[r] || t.entry[r].used)
         continue;
      b.missing[b.missingCount++] = r;
      if (referenced[r]) {
         b.missingRef[b.missingRefCount++] = r;
         b.surfaces[r] = b.surfaces[cur]; /* 无效参考：地址按当前帧 */
      }
   }

   b.ok = true;
   return b;
}

using d3d10umd_viddec::LibSurfaceMissingText;

/* ------------------------------------------------------------------ */
/* 4. 一帧的缓冲集合核对                                               */
/* ------------------------------------------------------------------ */

/* 缓冲类型、BufferItem、BufferSetStatus 与 BufferSetCheck 是三种格式共用的
 * （VideoDecoderState.h）；VP9 只收图像参数、片控制与码流三类，没有量化矩阵。 */
using d3d10umd_viddec::DecoderBufferType;
using d3d10umd_viddec::BUFFER_UNKNOWN;
using d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS;
using d3d10umd_viddec::BUFFER_MACROBLOCK_CONTROL;
using d3d10umd_viddec::BUFFER_RESIDUAL_DIFFERENCE;
using d3d10umd_viddec::BUFFER_DEBLOCKING_CONTROL;
using d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX;
using d3d10umd_viddec::BUFFER_SLICE_CONTROL;
using d3d10umd_viddec::BUFFER_BITSTREAM;
using d3d10umd_viddec::BUFFER_MOTION_VECTOR;
using d3d10umd_viddec::BUFFER_FILM_GRAIN;
using d3d10umd_viddec::BUFFER_HUFFMAN_TABLE;
using d3d10umd_viddec::BufferItem;
using d3d10umd_viddec::BufferSetStatus;
using d3d10umd_viddec::BUFFERSET_OK;
using d3d10umd_viddec::BUFFERSET_PIC_PARAMS_MISSING;
using d3d10umd_viddec::BUFFERSET_PIC_PARAMS_SIZE;
using d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_MISSING;
using d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_SIZE;
using d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_COUNT;
using d3d10umd_viddec::BUFFERSET_BITSTREAM_MISSING;
using d3d10umd_viddec::BUFFERSET_BITSTREAM_EMPTY;
using d3d10umd_viddec::BUFFERSET_QUANT_MATRIX;
using d3d10umd_viddec::BUFFERSET_TYPE_UNSUPPORTED;
using d3d10umd_viddec::BufferSetCheck;
using d3d10umd_viddec::BufferSetFieldText;

/* VP9 的规则：图像参数 DXVA_PicParams_VP9，没有量化矩阵，片控制恰 1 项
 * DXVA_Slice_VPx_Short；片控制交了多份按项数报。 */
inline d3d10umd_viddec::BufferSetRule
Vp9BufferSetRule()
{
   d3d10umd_viddec::BufferSetRule r;
   r.picSize = (uint32_t)sizeof(DXVA_PicParams_VP9);
   r.qmSize = 0u;
   r.sliceUnit = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
   r.sliceMax = 1u;
   r.sliceManyIsCount = true;
   return r;
}

/* VP9 一帧的缓冲集合核对：图像参数、片控制、
 * 码流各恰好一份；图像参数大小等于 sizeof(DXVA_PicParams_VP9)，片控制大小恰是
 * 一项 DXVA_Slice_VPx_Short，码流非空。量化矩阵与其它类型一律拒绝。判定顺序：
 * 先拒不支持的类型，再按图像参数、片控制、码流核份数与大小。片内的位置与字节
 * 数在下面的取帧里核（那里才有片内容）。 */
inline BufferSetCheck
CheckVp9BufferSet(const BufferItem *items, uint32_t count)
{
   return d3d10umd_viddec::CheckBufferSet(items, count, Vp9BufferSetRule());
}

/* ------------------------------------------------------------------ */
/* 5. 取帧                                                             */
/* ------------------------------------------------------------------ */

enum FrameRangeStatus {
   FRAME_RANGE_OK,
   FRAME_RANGE_CHOP,           /* wBadSliceChopping 不是 0（1～3 都拒绝） */
   FRAME_RANGE_OUT_OF_BUFFER,  /* 位置加字节数越过码流缓冲 */
};

struct FrameRange {
   FrameRangeStatus status;
   uint32_t         offset; /* 这一帧在码流缓冲里的起点 */
   uint32_t         bytes;  /* 这一帧的字节数（SliceBytesInBuffer） */
   uint64_t         value;  /* 拒绝时带出的取值：chopping 值或位置加字节数 */
};

/* 从片控制取出这一帧的码流区间。bitstreamBytes 是码流缓冲的字节数（这一帧
 * 在源缓冲里的可读范围，由提交路径按描述与资源的实际大小给出）。成功时
 * [offset, offset + bytes) 落在缓冲内；调用方把这段复制到作业槽码流块的偏移 0
 * 再交给寄存器库。 */
inline FrameRange
TakeFrame(const DXVA_Slice_VPx_Short &slice, uint64_t bitstreamBytes)
{
   FrameRange r;
   r.offset = slice.BSNALunitDataLocation;
   r.bytes = slice.SliceBytesInBuffer;
   r.value = (uint64_t)r.offset + (uint64_t)r.bytes;
   r.status = FRAME_RANGE_OK;

   if (slice.wBadSliceChopping != 0u) {
      r.status = FRAME_RANGE_CHOP;
      r.value = slice.wBadSliceChopping;
      return r;
   }
   if (r.value > bitstreamBytes)
      r.status = FRAME_RANGE_OUT_OF_BUFFER;
   return r;
}

/* 原因短词（字段名）。 */
inline const char *
FrameRangeFieldText(FrameRangeStatus st)
{
   switch (st) {
   case FRAME_RANGE_CHOP:          return "wBadSliceChopping";
   case FRAME_RANGE_OUT_OF_BUFFER: return "BSNALunitDataLocation + SliceBytesInBuffer";
   default:                        return "slice";
   }
}

/* ------------------------------------------------------------------ */
/* 6. 各块大小                                                         */
/* ------------------------------------------------------------------ */

/* 解码器级与每帧块的大小。全部来自 vcodec_vp9_layout 的出参：上下文块是缺省
 * 表加四个帧上下文，段图块按 64×64 超块 32 字节再按 4 KiB 取整，每帧块是差分
 * 表加计数区，行缓冲块按宽高各 64 对齐后的十类系数排。本头不另写算式。 */
struct BlockSizes {
   uint32_t ctxSize;         /* 上下文块 */
   uint32_t segMapBlockSize; /* 一块段图（两块轮换，各这么长） */
   uint32_t segMapSize;      /* 段图两块的总长 */
   uint32_t perFrameSize;    /* 每帧块 */
   uint64_t rcbSize;         /* 行缓冲块 */
};

enum BlockSizesStatus {
   BLOCKS_OK,
   BLOCKS_LAYOUT_REJECTED, /* 布局层拒绝：布局码、字段名与取值原样透传 */
};

struct BlockSizesResult {
   BlockSizesStatus status;
   BlockSizes       sizes;
   uint32_t         layoutCode; /* 布局层的 VCODEC_VP9_LAYOUT_REJ_* 值 */
   const char      *field;      /* 布局层的字段名（如 "stride"） */
   uint32_t         value;      /* 字段取值 */
};

/* 算 VP9 的四类块。width、height 是这一帧的像素尺寸；bitDepth 取 8 或 10；
 * stride、heightAligned 是输出表面的资源布局（由调用方从布局函数取得）。
 * 块大小与码流长度无关，布局调用按长度 0 做。布局拒绝时 status 为
 * BLOCKS_LAYOUT_REJECTED，layoutCode、field、value 来自布局层，调用方原样写
 * 日志拒绝这一帧。 */
inline BlockSizesResult
ComputeBlockSizes(uint32_t width, uint32_t height, uint32_t bitDepth,
                  uint32_t stride, uint32_t heightAligned)
{
   BlockSizesResult r;
   memset(&r, 0, sizeof(r));
   r.status = BLOCKS_OK;
   r.layoutCode = VCODEC_VP9_LAYOUT_OK;

   VCODEC_VP9_LAYOUT layout;
   VCODEC_LAYOUT_ERROR err;
   const uint32_t code = vcodec_vp9_layout(width, height, bitDepth, stride,
                                           heightAligned, 0u, &layout, &err);
   if (code != VCODEC_VP9_LAYOUT_OK) {
      r.status = BLOCKS_LAYOUT_REJECTED;
      r.layoutCode = code;
      r.field = err.Field;
      r.value = err.Value;
      return r;
   }

   r.sizes.ctxSize = layout.CtxSize;
   r.sizes.segMapBlockSize = layout.SegMapBlockSize;
   r.sizes.segMapSize = layout.SegMapSize;
   r.sizes.perFrameSize = layout.PerFrameSize;
   r.sizes.rcbSize = layout.RcbSize;
   return r;
}

/* 一帧的编码尺寸能否放进解码器级的块（VideoDecoderState.h 的 CheckCodedSize，
 * 三种格式共用）。行缓冲块、每号 colmv 块与两块段图在建解码器时按描述的样本
 * 宽高调 vcodec_vp9_layout 建，布局函数把宽高按 64 取整；编码尺寸取本帧图像
 * 参数的 width 与 height，逐帧核对。 */
using d3d10umd_viddec::CodedSizeCheck;

inline CodedSizeCheck
CheckCodedSize(const DXVA_PicParams_VP9 &pic, uint32_t decoderWidth,
               uint32_t decoderHeight)
{
   return d3d10umd_viddec::CheckCodedSize(pic.width, pic.height, decoderWidth,
                                          decoderHeight);
}

/* ------------------------------------------------------------------ */
/* 7. 等关键帧                                                         */
/* ------------------------------------------------------------------ */

/* 提交失败或设备丢失之后，解码器的上下文块与跨帧状态都不能沿用（帧上下文与
 * 段图跟着旧分配一起没了）。等待用 VideoDecoderState.h 的公共状态机
 * （RecoveryWait），VP9 的恢复点是关键帧；关键帧到来时清除等待，并要求调用方
 * 先重写缺省表、再把状态清成初值，然后才出这一帧的写表。 */
using d3d10umd_viddec::RecoveryWait;
using d3d10umd_viddec::RecoveryWaitInit;
using d3d10umd_viddec::RecoveryWaitMarkFailed;

enum FrameAdmitStatus {
   FRAME_ADMIT_OK,               /* 不用恢复，仍然出表 */
   FRAME_ADMIT_KEYFRAME_RECOVER, /* 等关键帧中且本帧是关键帧：清除等待，先重写缺省表、状态清初值 */
   FRAME_ADMIT_NOT_KEYFRAME,     /* 等关键帧中但本帧不是关键帧：拒绝 */
};

struct FrameAdmit {
   FrameAdmitStatus status;
   bool             rewriteDefaults; /* 提交前重写上下文块的缺省表 */
   bool             resetState;      /* 提交前把跨帧状态清成初值 */
};

/* 收帧判定。未等待时照收；等待时只收关键帧，收到后清除等待并给出两个恢复
 * 动作（重写缺省表、状态清初值）。本帧若随后提交失败，提交路径再调
 * RecoveryWaitMarkFailed 置位。 */
inline FrameAdmit
AdmitFrame(RecoveryWait &w, const DXVA_PicParams_VP9 &pic)
{
   FrameAdmit a;
   const d3d10umd_viddec::RecoveryAdmit r =
      d3d10umd_viddec::RecoveryWaitAdmit(w, FrameIsKeyframe(pic));
   a.status = r == d3d10umd_viddec::RECOVERY_ADMIT_OK      ? FRAME_ADMIT_OK
            : r == d3d10umd_viddec::RECOVERY_ADMIT_RECOVER ? FRAME_ADMIT_KEYFRAME_RECOVER
                                                           : FRAME_ADMIT_NOT_KEYFRAME;
   a.rewriteDefaults = a.status == FRAME_ADMIT_KEYFRAME_RECOVER;
   a.resetState = a.rewriteDefaults;
   return a;
}

/* 原因短词：被拒的非关键帧写 frame_type 的取值。 */
inline const char *
FrameAdmitFieldText(FrameAdmitStatus st)
{
   return st == FRAME_ADMIT_NOT_KEYFRAME ? "frame_type" : "recovery";
}

/* ------------------------------------------------------------------ */
/* 8. 结束帧：一帧的缓冲、等关键帧与组库输入                           */
/* ------------------------------------------------------------------ */

/* 一帧收到的缓冲按类的记账，次序与提交路径的 FRAME_BUF_* 相同：0 图像参数、
 * 1 量化矩阵、2 片控制、3 码流。size 是这一类最近一次描述的字节数。提交路径
 * 的记账只有份数与最近一次的大小，逐描述的内容仍在别的落点，本结构只用于
 * 集合核对。 */
typedef d3d10umd_viddec::FrameBuffers FrameBufferTotals;

using d3d10umd_viddec::FrameBufferCheck;

/* 按类记账按 VP9 的规则复核（拼逐描述清单与写日志的取值在 VideoDecoderState.h
 * 的 CheckFrameBuffersFor，与 H.264、HEVC、AV1 共用）。 */
inline FrameBufferCheck
CheckVp9FrameBuffers(const FrameBufferTotals &t)
{
   return d3d10umd_viddec::CheckFrameBuffersFor(t, Vp9BufferSetRule());
}

/* 组库输入要的地址、尺寸与 CPU 指针：调用方从解码器对象、作业槽与资源布局
 * 取来。预留区两项写 0（用户态读不到预留区）；超时阈值 0 表示按像素数分档。 */
struct BuildResources {
   uint8_t *streamCpu;
   uint32_t streamGpu;
   uint32_t streamCapacity;
   uint8_t *perFrameCpu;
   uint32_t perFrameGpu;
   uint32_t ctxGpu;
   uint32_t segMapGpu;
   uint32_t rcbGpu;
   uint32_t outputStride;
   uint32_t outputHeight;
};

enum FramePrepareStatus {
   FRAME_PREPARE_OK,
   FRAME_PREPARE_ARGUMENT,  /* out 为空：调用方的编程错误 */
   FRAME_PREPARE_BUFFERS,   /* 缓冲集合不通过：field 与 value 带出 */
   FRAME_PREPARE_STREAM,    /* 本帧字节数超过作业槽码流块的容量 */
   FRAME_PREPARE_NOT_KEYFRAME, /* 等关键帧中而本帧不是关键帧：value 是 frame_type */
   FRAME_PREPARE_RANGE,     /* 取帧不通过：field 与 value 带出 */
   FRAME_PREPARE_SURFACE,   /* CurrPic 无效，或当前帧的号不在表面号表里 */
};

/* 一帧组库输入的中间结果与失败原因。
 *
 * in 里的指针指向本结构的 pic、slice 与 lib.surfaces：本结构与它的地址在调用
 * 期间不变，调用方按 out 参数传入，返回后直接交给 vcodec_vp9_build。
 * tableAfter 是记入当前帧之后的表面号表副本：提交成功才写回调用方的表，失败
 * 帧的表面不留作后续帧的参考。 */
struct FramePrepare {
   FramePrepareStatus    status;
   const char           *field;            /* 拒绝时的字段名（静态字符串） */
   uint32_t              value;            /* 拒绝时的取值 */
   bool                  recovered;        /* 等关键帧中收到关键帧：本帧是恢复帧 */
   bool                  rewriteDefaults;  /* 提交前重写上下文块的缺省表 */
   bool                  resetState;       /* 提交前把跨帧状态清成初值 */
   uint32_t              surfaceIndex;     /* CurrPic 的表面号 */
   uint32_t              frameOffset;      /* 这一帧在码流块里的原起点 */
   uint32_t              frameBytes;       /* 这一帧的字节数 */
   DXVA_PicParams_VP9    pic;              /* 图像参数的副本 */
   DXVA_Slice_VPx_Short  slice;            /* 位置改成 0、chopping 清 0 的片控制 */
   LibSurfaceBuild       lib;              /* 缺项表与库的 128 项表面表 */
   SurfaceTable          tableAfter;       /* 记入当前帧之后的表 */
   VCODEC_VP9_BUILD_IN   in;               /* 交给 vcodec_vp9_build 的输入 */
};

/* 结束帧组库输入：缓冲集合核对 → 等关键帧的判定 → 取帧 → 表面号表记入 →
 * 组的表 → 填库的输入。任一判定不通过时 status 与 field、value 给出原因，表
 * 与等待状态都不改（等关键帧的判定先记下原状态，后续失败时恢复）。调用方在
 * status 为 OK 时按 rewriteDefaults、resetState 先做恢复动作，再调库；帧在原
 * 码流块里的起点不是 0 时，先把 [frameOffset, frameOffset + frameBytes) 搬到
 * 块起点（寄存器库只收位置为 0 的片）。 */
inline FramePrepareStatus
PrepareFrame(RecoveryWait &wait, const SurfaceTable &table,
             const DXVA_PicParams_VP9 &pic, const DXVA_Slice_VPx_Short &slice,
             const FrameBufferTotals &buffers, uint32_t streamBytes,
             const BuildResources &r, uint32_t lumaGpu, uint32_t colmvGpu,
             uint32_t stride, uint32_t heightAligned, uint32_t bitDepth,
             FramePrepare *out)
{
   if (!out)
      return FRAME_PREPARE_ARGUMENT;
   memset(out, 0, sizeof(*out));
   out->status = FRAME_PREPARE_OK;

   const FrameBufferCheck bc = CheckVp9FrameBuffers(buffers);
   if (bc.check.status != BUFFERSET_OK) {
      out->status = FRAME_PREPARE_BUFFERS;
      out->field = BufferSetFieldText(bc.check.status);
      out->value = bc.value;
      return out->status;
   }

   if (streamBytes > r.streamCapacity) {
      out->status = FRAME_PREPARE_STREAM;
      out->field = "stream.bytes";
      out->value = streamBytes;
      return out->status;
   }

   /* 等关键帧的判定：等待中只收关键帧。判定会清掉等待，后面的步骤失败时把
    * 它恢复，避免恢复动作没做成等待却已清掉。 */
   const RecoveryWait waitBefore = wait;
   const FrameAdmit admit = AdmitFrame(wait, pic);
   if (admit.status == FRAME_ADMIT_NOT_KEYFRAME) {
      out->status = FRAME_PREPARE_NOT_KEYFRAME;
      out->field = FrameAdmitFieldText(admit.status);
      out->value = pic.frame_type;
      return out->status;
   }

   const FrameRange range = TakeFrame(slice, (uint64_t)streamBytes);
   if (range.status != FRAME_RANGE_OK) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_RANGE;
      out->field = FrameRangeFieldText(range.status);
      out->value = (uint32_t)range.value;
      return out->status;
   }

   /* 表面号表在副本上记入当前帧；当前帧的号无效或不在表里时组不出有输出地址
    * 的表，拒绝这一帧。 */
   SurfaceTable t = table;
   const SurfaceRecord rec = RecordCurrentSurface(t, pic, lumaGpu, colmvGpu,
                                                  stride, heightAligned, bitDepth);
   if (rec.result == SURFACE_RECORD_INVALID_CURRPIC) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_SURFACE;
      out->field = "CurrPic.bPicEntry";
      out->value = (uint32_t)pic.CurrPic.bPicEntry;
      return out->status;
   }

   const LibSurfaceBuild lib = BuildLibrarySurfaces(t, pic);
   if (!lib.ok) {
      wait = waitBefore;
      out->status = FRAME_PREPARE_SURFACE;
      out->field = "CurrPic.Index7Bits";
      out->value = lib.badIndex;
      return out->status;
   }

   out->recovered = (admit.status == FRAME_ADMIT_KEYFRAME_RECOVER);
   out->rewriteDefaults = admit.rewriteDefaults;
   out->resetState = admit.resetState;
   out->surfaceIndex = rec.index;
   out->frameOffset = range.offset;
   out->frameBytes = range.bytes;
   out->pic = pic;
   out->slice = slice;
   out->slice.BSNALunitDataLocation = 0u;
   out->slice.wBadSliceChopping = 0u;
   out->lib = lib;
   out->tableAfter = t;

   out->in.Pic = &out->pic;
   out->in.Slices = &out->slice;
   out->in.SliceCount = 1u;
   out->in.StreamGpu = r.streamGpu;
   out->in.StreamCpu = r.streamCpu;
   out->in.StreamCapacity = r.streamCapacity;
   out->in.Surfaces = &out->lib.surfaces[0];
   out->in.OutputStride = r.outputStride;
   out->in.OutputHeight = r.outputHeight;
   out->in.CtxGpu = r.ctxGpu;
   out->in.SegMapGpu = r.segMapGpu;
   out->in.RcbGpu = r.rcbGpu;
   out->in.PerFrameGpu = r.perFrameGpu;
   out->in.PerFrameCpu = r.perFrameCpu;
   out->in.ResvStart = 0u;
   out->in.ResvSize = 0u;
   out->in.TimeoutThreshold = 0u;
   return out->status;
}

/* 组库输入失败原因的短名（日志按对象、字段、取值写）。 */
inline const char *
FramePrepareFieldText(FramePrepareStatus st)
{
   switch (st) {
   case FRAME_PREPARE_STREAM:       return "stream.bytes";
   case FRAME_PREPARE_BUFFERS:      return "buffers";
   case FRAME_PREPARE_NOT_KEYFRAME: return "frame_type";
   case FRAME_PREPARE_SURFACE:      return "CurrPic";
   case FRAME_PREPARE_ARGUMENT:     return "caller";
   default:                         return "frame";
   }
}

} /* namespace d3d10umd_vidvp9 */
