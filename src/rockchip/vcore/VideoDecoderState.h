/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoDecoderState.h --
 *    H.264 解码器状态的纯逻辑（D3D11 与 D3D9 两侧的解码器公共层
 *    vcore_decode.cpp 与 vcore_decode_h264.cpp 共用；表面号表、缓冲集合规则与
 *    恢复点等待另给 HEVC、VP9、AV1 的状态头用）。本头做这几件事：
 *      1. 表面号表：DXVA_PicEntry_H264.Index7Bits 是应用给表面的号，驱动不假定
 *         它等于纹理层号。每帧把输出目标（资源、层折算成亮度与 colmv 的 GPU 地址）
 *         记到 CurrPic.Index7Bits 一项；参考帧按号查表；同号换表面按新表面覆盖；
 *         清项供输出视图与资源销毁。
 *      2. 由表与本帧图像参数构造库的 128 项表面表：项与 rockchip/vcodec/
 *         vcodec_h264.h 的 VCODEC_H264_SURFACE 逐字段镜像（本头不引寄存器库的头，
 *         解码器公共层用 static_assert 对齐）。FieldCoded 取记入时的
 *         field_pic_flag；ColmvValid 为该号最近一次解码已提交且帧尺寸与本帧相同。
 *         表里没有的号带出原因（写原因一次在日志层）；其中被本帧当参考的号按库的
 *         规则当无效参考——该项填当前帧，库读它即取到当前帧。
 *      3. 作业槽环：4 个槽，每槽一块码流与一份私有表、至多一个在途作业（每个视频
 *         上下文另有一块 64 KiB 命令缓冲，见 VideoKmod.h）。
 *         选槽从环形游标起找空闲；四槽都忙时选栅栏值最小（最早完成）的一槽并要求
 *         CPU 等它。栅栏信号值单调递增；UINT64_MAX 是设备丢失哨兵，不作作业号。
 *      4. 一帧缓冲集合的核对：图像参数、片控制、码流各一份；片控制大小为
 *         n × sizeof(DXVA_Slice_H264_Short) 且 n 不超过每帧片数上限（VideoCaps.h
 *         的 SliceControlCap）；量化矩阵可缺（至多一份）；其它类型写原因拒绝。
 *         两种可按格式开关的项在 BufferSetRule 里：霍夫曼表（只有 rkjpegd 的
 *         JPEG 类格式有，可缺、至多一份）与"本格式没有片控制"（JPEG 带了片控制
 *         按不收的类型拒绝，也不要求片控制）。
 *      5. 提交缓冲的描述归一与核对：11.1、2.0 的 DESC1、2.4 的 DESC2 三种提交
 *         描述换成同一份内部描述；类型、加密字段（IV、子样本映射、部分加密）
 *         与数据大小的判定；源缓冲的越界核对与每类缓冲在驱动内部的容量。
 *      6. 一帧已收到的各类缓冲的记账，按上面第 4 项的口径复核（结束帧用）。
 *         JPEG 类格式的霍夫曼表另记一类。
 *      7. 结束帧构造库输入时的布局项：行距与对齐高度从资源布局取来，
 *         预留区（ResvStart、ResvSize）固定写 0——用户态读不到预留区，
 *         库看到 0 就不做预留区核对。本头不引 VideoFormat.h，两个值由
 *         调用方给出，本头只核库要求的两条对齐（行距与高的 16 字节倍数）。
 *      8. 结束帧的编码尺寸核对（CheckCodedSize）：编码宽高不超过解码器
 *         样本宽高按 64 取整的值，否则解码单元写出行缓冲与 colmv 块的末尾。
 *         按宽高比的一份三种格式共用，VP9 与 HEVC 的状态头只从本格式的图像
 *         参数取编码尺寸；H.264 场编码另比 colmv 的字节数。H.264 解码器每号
 *         colmv 块的大小取帧编码与场编码两种布局中较大的一份
 *         （H264ColmvBlockBytes）。
 *
 *    其中表面号表的模板（SurfaceTableOf 与查、清、按亮度清项）、缓冲类型与
 *    按规则的缓冲集合核对（BufferSetRule、CheckBufferSet、CheckFrameBuffersRule）
 *    与落点容量（SubmitBufferCapacityFor）是 H.264、VP9 与 HEVC 共用的，VP9 与
 *    HEVC 的状态头只给本格式的项类型与规则。
 *
 *    表面号到纹理层与槽到具体缓冲的映射在解码器与提交路径的运行时里，本头只做
 *    判定与数据结构，不碰运行时。纹理数组与多个单层纹理两种组织对表面号表是
 *    同一路径：记入的都是折算后的亮度与 colmv 的 GPU 地址，两种组织只在地址
 *    来源上不同。
 *
 *    依赖：标准头与 dxva.h（取 DXVA_PicParams_H264 / DXVA_PicEntry_H264 /
 *    DXVA_Slice_H264_Short 的真实字节与字段）。dxva.h 用到 <windows.h> 的基本
 *    类型，包含本头前先有 <windows.h>（驱动侧经 DriverIncludes.h、单测侧自己
 *    包含）。不引 WDK 的 d3d10umddi.h：DDI 的缓冲类型枚举按原值写出并注明
 *    出处，驱动侧（VideoCaps.cpp、VideoSubmit.cpp）用 static_assert 对齐。
 */
// 文档：VID-D11V-DEC
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* dxva.h 里本头只用 H.264 解码结构。先定义 SAMPLEFORMAT、DEINTERLACE、
 * PROCAMPCONTROL、CERTOUTPUTPROTECT 四段的内部包含宏把这三段跳过：其中
 * DXVAColorMask 用负值左移，clang-cl 在 C++ 下判为非常量表达式（写法照
 * VideoCaps.h）。解码段（__DIRECTX_VA_DECODER__）保留。 */
#define __DIRECTX_VA_SAMPLEFORMAT__
#define __DIRECTX_VA_DEINTERLACE__
#define __DIRECTX_VA_PROCAMPCONTROL__
#define __DIRECTX_VA_CERTOUTPUTPROTECT__
#include <dxva.h>

/* 按格式分派的片数上限与片单元大小（第 6 节末）取 Codec 枚举与各格式的上限：
 * VideoCaps.h 与本头一样只依赖 <windows.h>（包含本头前先有）与 dxva.h 的解码段，
 * 先包含后包含都成立。 */
#include "VideoCaps.h"

/* 提交路径的取数结构里只出现这两个不透明指针：码流块（CPU 写它用）与视频
 * 监视栅栏（读当前值、等待用）。二者的定义都不需要拉进本头。 */
struct pipe_resource;
struct pan_wddm_fence;    /* kmod 的视频监视栅栏（pan_wddm_fence.h） */
struct pan_kmod_dev;      /* kmod 设备，只当不透明句柄 */

namespace d3d10umd_viddec {

/* ------------------------------------------------------------------ */
/* 1. DXVA_PicEntry_H264 与表面号                                      */
/* ------------------------------------------------------------------ */

/* Index7Bits 是 7 位，号取 0～127，与库的 VCODEC_H264_SURFACE_COUNT（128）
 * 一致；bPicEntry = 0xFF 是空项。[SDK: um/dxva.h DXVA_PicEntry_H264] */
enum {
   SURFACE_COUNT         = 128u,
   SURFACE_INDEX_MAX     = 127u,
   PIC_ENTRY_EMPTY       = 0xFFu,
   PIC_ENTRY_INDEX_MASK  = 0x7Fu,
};

/* 空项判定按整字节：0xFF 即 Index7Bits = 127 且 AssociatedFlag = 1，
 * DXVA 约定它表示"未使用"，号本身不取。 */
inline bool
PicEntryEmpty(uint8_t bPicEntry)
{
   return bPicEntry == PIC_ENTRY_EMPTY;
}

inline uint32_t
PicEntryIndex(uint8_t bPicEntry)
{
   return (uint32_t)(bPicEntry & PIC_ENTRY_INDEX_MASK);
}

/* 图像参数给出的解码帧尺寸，宏块数（wFrame*InMbsMinus1 是减一值）。
 * "帧尺寸相同"按它比。 */
struct FrameSize {
   uint32_t widthMbs;
   uint32_t heightMbs;
};

inline FrameSize
PictureSizeInMbs(const DXVA_PicParams_H264 &pic)
{
   FrameSize s;
   s.widthMbs = (uint32_t)pic.wFrameWidthInMbsMinus1 + 1u;
   s.heightMbs = (uint32_t)pic.wFrameHeightInMbsMinus1 + 1u;
   return s;
}

/* field_pic_flag 是 wBitFields 的 bit0 [SDK: um/dxva.h DXVA_PicParams_H264]。 */
inline uint8_t
PictureFieldPicFlag(const DXVA_PicParams_H264 &pic)
{
   return (uint8_t)(pic.wBitFields & 0x1u);
}

/* ------------------------------------------------------------------ */
/* 2. 表面号表                                                         */
/* ------------------------------------------------------------------ */

/* 三种格式共用的表面号表：按号（0～127）一项，项的内容由格式定（H.264 是下面的
 * SurfaceEntry，VP9 与 HEVC 的项在各自的状态头里，都带 used 位）。查、清与按亮度
 * 地址清项只在这里写一次。按亮度地址清项要取项的亮度地址，各格式为自己的项类型
 * 提供 SurfaceEntryLuma(const 项 &)，经实参相关查找取到。 */
template <typename Entry>
struct SurfaceTableOf {
   Entry entry[SURFACE_COUNT];
};

template <typename Entry>
inline void
SurfaceTableInit(SurfaceTableOf<Entry> &t)
{
   memset(&t, 0, sizeof(t));
}

template <typename Entry>
inline const Entry *
SurfaceFind(const SurfaceTableOf<Entry> &t, uint32_t index)
{
   if (index > SURFACE_INDEX_MAX || !t.entry[index].used)
      return 0;
   return &t.entry[index];
}

template <typename Entry>
inline Entry *
SurfaceFind(SurfaceTableOf<Entry> &t, uint32_t index)
{
   if (index > SURFACE_INDEX_MAX || !t.entry[index].used)
      return 0;
   return &t.entry[index];
}

/* 清项：资源销毁或输出视图失效时把这号从表里去掉。回 false 表示本来没有。 */
template <typename Entry>
inline bool
SurfaceClear(SurfaceTableOf<Entry> &t, uint32_t index)
{
   if (index > SURFACE_INDEX_MAX || !t.entry[index].used)
      return false;
   memset(&t.entry[index], 0, sizeof(t.entry[index]));
   return true;
}

/* 把亮度地址等于 luma 的项全部清掉，清掉的号依次写进 cleared（容量
 * SURFACE_COUNT），回清掉的项数。输出视图或资源销毁时按地址清：同一表面可能
 * 以多个号记在表里。 */
template <typename Entry>
inline uint32_t
SurfaceClearLuma(SurfaceTableOf<Entry> &t, uint64_t luma, uint32_t *cleared)
{
   uint32_t n = 0u;
   for (uint32_t i = 0; i < SURFACE_COUNT; ++i) {
      if (!t.entry[i].used || SurfaceEntryLuma(t.entry[i]) != luma)
         continue;
      (void)SurfaceClear(t, i);
      cleared[n++] = i;
   }
   return n;
}

/* 一号一项。lumaGpu 是开始帧的输出视图折算出的亮度 GPU 地址（纹理数组是层
 * 起点、单层纹理是资源起点，两种组织在表里等价）；colmvGpu 是这一号的 colmv
 * 块地址，结束帧把它作为 CurrPic 首次用到时建并记入，0 表示还没有块；参考帧
 * 的 colmv 地址由表面号表在 BuildLibrarySurfaces 填入。widthMbs / heightMbs 与
 * fieldCoded 记入时取本帧图像参数；committed 由结束帧提交置位。 */
struct SurfaceEntry {
   bool     used;
   uint32_t lumaGpu;
   uint32_t colmvGpu;
   uint32_t widthMbs;
   uint32_t heightMbs;
   uint8_t  fieldCoded;
   bool     committed;
};

inline uint64_t
SurfaceEntryLuma(const SurfaceEntry &e)
{
   return e.lumaGpu;
}

typedef SurfaceTableOf<SurfaceEntry> SurfaceTable;

enum SurfaceUpdateResult {
   SURFACE_UPDATE_OK,
   SURFACE_UPDATE_EMPTY_CURRPIC, /* CurrPic.bPicEntry = 0xFF：没有号可记 */
};

struct SurfaceUpdate {
   SurfaceUpdateResult result;
   uint32_t            index;    /* 记入（或试图记入）的号 */
   bool                replaced; /* 同号已有别的表面：换表面覆盖 */
   uint32_t            keptColmvGpu; /* 最终生效的 colmv 块地址 */
};

/* 结束帧把输出目标记到 CurrPic.Index7Bits 一项。
 * colmvGpu 给 0 表示调用方没有新的块地址：这号已有块则沿用（colmv 每号一块，
 * 不随换表面重建），这号没有块则保持没有。尺寸与 field_pic_flag 取本帧图像
 * 参数；committed 清零，等结束帧提交。 */
inline SurfaceUpdate
SurfaceUpdateCurrent(SurfaceTable &t, const DXVA_PicParams_H264 &pic,
                     uint32_t lumaGpu, uint32_t colmvGpu)
{
   SurfaceUpdate r;
   r.result = SURFACE_UPDATE_OK;
   r.replaced = false;
   r.keptColmvGpu = 0u;

   if (PicEntryEmpty(pic.CurrPic.bPicEntry)) {
      r.index = PicEntryIndex(pic.CurrPic.bPicEntry);
      r.result = SURFACE_UPDATE_EMPTY_CURRPIC;
      return r;
   }

   const uint32_t index = PicEntryIndex(pic.CurrPic.bPicEntry);
   SurfaceEntry &e = t.entry[index];
   r.index = index;
   r.replaced = e.used;

   const uint32_t keepColmv = (colmvGpu != 0u) ? colmvGpu : e.colmvGpu;
   const FrameSize s = PictureSizeInMbs(pic);
   e.used = true;
   e.lumaGpu = lumaGpu;
   e.colmvGpu = keepColmv;
   e.widthMbs = s.widthMbs;
   e.heightMbs = s.heightMbs;
   e.fieldCoded = PictureFieldPicFlag(pic);
   e.committed = false;
   r.keptColmvGpu = keepColmv;
   return r;
}

/* 结束帧提交成功后记一次提交：ColmvValid 的"已提交"由此而来。
 * 号不在表里回 false（BeginFrame 与 EndFrame 配平）。 */
inline bool
SurfaceMarkCommitted(SurfaceTable &t, uint32_t index)
{
   SurfaceEntry *e = SurfaceFind(t, index);
   if (e == 0)
      return false;
   e->committed = true;
   return true;
}

/* ColmvValid：该号有 colmv 块、最近一次解码已提交、且记入的帧尺寸与本帧相同。
 * 尺寸变了，旧块里的运动矢量按旧尺寸排列，不可用。 */
inline bool
SurfaceColmvValid(const SurfaceEntry &e, const FrameSize &cur)
{
   return e.used && e.colmvGpu != 0u && e.committed &&
          e.widthMbs == cur.widthMbs && e.heightMbs == cur.heightMbs;
}

/* ------------------------------------------------------------------ */
/* 3. 库的 128 项表面表                                                */
/* ------------------------------------------------------------------ */

/* VCODEC_H264_SURFACE 的镜像：四字段同序同宽（uint32、uint32、uint8、uint8，
 * 12 字节），来源 rockchip/vcodec/vcodec_h264.h。本头不引寄存器库的头，
 * 驱动侧 vcore_decode.cpp 用 static_assert 逐字段对齐。 */
struct LibSurfaceEntry {
   uint32_t lumaGpu;
   uint32_t colmvGpu;
   uint8_t  fieldCoded;
   uint8_t  colmvValid;
};

/* 组表结果。ok 为假表示当前帧的号不在表里：BeginFrame 没记或已被清，组不出
 * 有输出地址的表，badIndex 带出那个号。缺项两种都列出（升序、去重）：
 * missing 是表里没有的号，写原因一次在日志层；missingRef 是其中被本帧
 * RefFrameList 引用的号——按库的规则当无效参考，这些号在表里填当前帧
 * （库按 Surfaces[Index7Bits] 取参考地址，填了当前帧就等于退回当前帧）。 */
struct LibSurfaceBuild {
   LibSurfaceEntry surfaces[SURFACE_COUNT];
   uint32_t        missing[SURFACE_COUNT];
   uint32_t        missingCount;
   uint32_t        missingRef[SURFACE_COUNT];
   uint32_t        missingRefCount;
   bool            ok;
   uint32_t        badIndex;
};

inline LibSurfaceBuild
BuildLibrarySurfaces(const SurfaceTable &t, const DXVA_PicParams_H264 &pic)
{
   LibSurfaceBuild b;
   memset(&b, 0, sizeof(b));

   const bool curEmpty = PicEntryEmpty(pic.CurrPic.bPicEntry);
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   const SurfaceEntry *ce = curEmpty ? 0 : SurfaceFind(t, cur);
   if (ce == 0) {
      b.badIndex = cur; /* 空项时是 127 与标志位；日志层按 (empty / 不在表) 分开写 */
      return b;         /* ok = false */
   }

   const FrameSize sz = PictureSizeInMbs(pic);

   /* 表里有的号逐项填；没有的号先留 0 并进缺项表。 */
   for (uint32_t i = 0; i < SURFACE_COUNT; ++i) {
      const SurfaceEntry &e = t.entry[i];
      if (!e.used) {
         b.missing[b.missingCount++] = i;
         continue;
      }
      b.surfaces[i].lumaGpu = e.lumaGpu;
      b.surfaces[i].colmvGpu = e.colmvGpu;
      b.surfaces[i].fieldCoded = e.fieldCoded;
      b.surfaces[i].colmvValid = SurfaceColmvValid(e, sz) ? 1u : 0u;
   }

   /* 当前帧那项的 FieldCoded 取本帧的 field_pic_flag（开始帧记入时就是同一
    * 来源，这里不另判）。 */
   b.surfaces[cur].fieldCoded = PictureFieldPicFlag(pic);

   /* 被本帧引用但表里没有的号：填当前帧。 */
   bool seen[SURFACE_COUNT] = { false };
   for (uint32_t i = 0; i < 16u; ++i) {
      const uint8_t be = pic.RefFrameList[i].bPicEntry;
      if (PicEntryEmpty(be))
         continue;
      const uint32_t r = PicEntryIndex(be);
      if (t.entry[r].used || seen[r])
         continue;
      seen[r] = true;
      b.missingRef[b.missingRefCount++] = r;
      b.surfaces[r] = b.surfaces[cur];
   }

   b.ok = true;
   return b;
}

/* 缺项原因短词（日志按它写"表里没有的号"与"无效参考填当前帧"）。 */
inline const char *
LibSurfaceMissingText(bool referenced)
{
   return referenced ? "missing-ref-current-frame" : "missing-not-in-table";
}

/* ------------------------------------------------------------------ */
/* 4. 作业槽环                                                         */
/* ------------------------------------------------------------------ */

/* 作业槽 4 个。每槽一块码流与一份私有表；码流块与私有表的分配由解码器公共层
 * （vcore_decode.cpp 的建块）做，本头只管选槽
 * 与回收。fence 是该槽在途作业的栅栏信号值：信号值从 1 起单调递增（kmod 的
 * signal_value_next），0 表示没有作业。UINT64_MAX 是设备丢失哨兵，不作作业号。 */
enum {
   JOB_SLOT_COUNT = 4,
};

struct JobSlot {
   bool     busy;
   uint64_t fence;
};

struct JobSlotRing {
   JobSlot  slot[JOB_SLOT_COUNT];
   uint32_t next; /* 环形游标：选槽从这一格起找空闲 */
};

inline void
JobSlotRingInit(JobSlotRing &r)
{
   memset(&r, 0, sizeof(r));
}

struct JobSlotPick {
   int      slot;      /* 选中的槽号 0～3 */
   bool     needWait;  /* 四槽都忙：true，提交前先 CPU 等 waitFence */
   uint64_t waitFence; /* needWait 时要等的栅栏值：最早完成（最小）的一槽 */
};

/* 选槽：从游标起找第一个空闲槽；四槽都忙时选栅栏值最小的一槽并要求等待。
 * 纯判定，不改游标；提交成功后由 JobSlotCommit 记账。 */
inline JobSlotPick
JobSlotSelect(const JobSlotRing &r)
{
   JobSlotPick p;
   p.slot = -1;
   p.needWait = false;
   p.waitFence = 0u;

   for (uint32_t k = 0; k < JOB_SLOT_COUNT; ++k) {
      const uint32_t i = (r.next + k) % JOB_SLOT_COUNT;
      if (!r.slot[i].busy) {
         p.slot = (int)i;
         return p;
      }
   }

   /* 都忙：最早的一槽 = 栅栏值最小（同值取槽号小者）。 */
   uint32_t earliest = 0;
   for (uint32_t k = 1; k < JOB_SLOT_COUNT; ++k) {
      if (r.slot[k].fence < r.slot[earliest].fence)
         earliest = k;
   }
   p.slot = (int)earliest;
   p.needWait = true;
   p.waitFence = r.slot[earliest].fence;
   return p;
}

/* 提交成功后记账：该槽转忙、记栅栏信号值，游标移向下一槽（环）。
 * 值必须是从 1 起的正常值；0 与 UINT64_MAX（设备丢失哨兵）都拒。 */
inline bool
JobSlotCommit(JobSlotRing &r, uint32_t slot, uint64_t fence)
{
   if (slot >= JOB_SLOT_COUNT || fence == 0u || fence == UINT64_MAX)
      return false;
   r.slot[slot].busy = true;
   r.slot[slot].fence = fence;
   r.next = (slot + 1u) % JOB_SLOT_COUNT;
   return true;
}

/* 回收：把 fence <= doneFence 的忙槽置闲（doneFence 是 CPU 已等到的栅栏值），
 * 回收集数。doneFence = UINT64_MAX（饱和值）时全部回收。 */
inline uint32_t
JobSlotRetire(JobSlotRing &r, uint64_t doneFence)
{
   uint32_t retired = 0u;
   for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
      if (r.slot[i].busy && r.slot[i].fence <= doneFence) {
         r.slot[i].busy = false;
         r.slot[i].fence = 0u;
         ++retired;
      }
   }
   return retired;
}

/* ------------------------------------------------------------------ */
/* 5. 一帧缓冲集合的核对                                               */
/* ------------------------------------------------------------------ */

/* 缓冲类型取 D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE 的原值 0～10
 * [SDK: um/d3d10umddi.h（WDK）]，本头镜像、不引 DDI 头，驱动侧（VideoCaps.cpp、
 * VideoSubmit.cpp）用 static_assert 对齐。 */
enum DecoderBufferType {
   BUFFER_UNKNOWN                     = 0,
   BUFFER_PICTURE_PARAMETERS          = 1,
   BUFFER_MACROBLOCK_CONTROL          = 2,
   BUFFER_RESIDUAL_DIFFERENCE         = 3,
   BUFFER_DEBLOCKING_CONTROL          = 4,
   BUFFER_INVERSE_QUANTIZATION_MATRIX = 5,
   BUFFER_SLICE_CONTROL               = 6,
   BUFFER_BITSTREAM                   = 7,
   BUFFER_MOTION_VECTOR               = 8,
   BUFFER_FILM_GRAIN                  = 9,
   BUFFER_HUFFMAN_TABLE               = 10,
};

/* D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC 里本核对用到的两项：BufferType 与
 * DataSize [SDK: um/d3d10umddi.h]。 */
struct BufferItem {
   uint32_t type;
   uint32_t size;
};

enum BufferSetStatus {
   BUFFERSET_OK,
   BUFFERSET_PIC_PARAMS_MISSING,      /* 图像参数不是恰好一份 */
   BUFFERSET_PIC_PARAMS_SIZE,         /* 大小不等于本格式的图像参数结构 */
   BUFFERSET_SLICE_CONTROL_MISSING,   /* 片控制不是恰好一份 */
   BUFFERSET_SLICE_CONTROL_SIZE,      /* 不是 n × 片控制一项的字节数 */
   BUFFERSET_SLICE_CONTROL_COUNT,     /* n 为 0 或超过每帧片数上限 */
   BUFFERSET_BITSTREAM_MISSING,       /* 码流不是恰好一份 */
   BUFFERSET_BITSTREAM_EMPTY,         /* 码流大小为 0 */
   BUFFERSET_QUANT_MATRIX_MANY,       /* 量化矩阵多于一份（可缺，不可重） */
   BUFFERSET_QUANT_MATRIX_SIZE,       /* 带了量化矩阵但大小不等于本格式的量化矩阵结构 */
   BUFFERSET_HUFFMAN_MANY,            /* 霍夫曼表多于一份（可缺，不可重） */
   BUFFERSET_HUFFMAN_SIZE,            /* 带了霍夫曼表但大小不等于本格式的霍夫曼表结构 */
   BUFFERSET_TYPE_UNSUPPORTED,        /* 其它类型：offendingType 带出类型值 */
   BUFFERSET_QUANT_MATRIX,            /* 带量化矩阵，而本格式没有这一类缓冲（VP9） */
};

struct BufferSetCheck {
   BufferSetStatus status;
   uint32_t        offendingType; /* TYPE_UNSUPPORTED 与 QUANT_MATRIX 时的类型值 */
   uint32_t        offendingSize; /* 尺寸类原因时给定的大小 */
   uint32_t        sliceCount;    /* OK 时：片控制项数 n */
};

/* 一种格式一帧的缓冲规则。picSize 是图像参数结构的字节数；qmSize 是量化矩阵
 * 结构的字节数，0 表示本格式没有量化矩阵（带了按 QUANT_MATRIX 拒绝）；sliceUnit
 * 是片控制一项的字节数，sliceMax 是每帧项数上限；sliceManyIsCount 为真时片控制
 * 交了多份按 SLICE_CONTROL_COUNT 报（VP9 的口径），否则按 SLICE_CONTROL_MISSING。
 *
 * JPEG 类格式（rkjpegd）另有两项：huffSize 是霍夫曼表结构的字节数，0 表示本格式
 * 没有这一类缓冲（带了按 TYPE_UNSUPPORTED 拒绝）；noSlice 为真表示本格式没有片
 * 控制（带了按 TYPE_UNSUPPORTED 拒绝，也不要求片控制、不判片数）。两项给缺省值，
 * 其余格式的规则构造处（只填前五项）不用逐处加这两项。 */
struct BufferSetRule {
   uint32_t picSize;
   uint32_t qmSize;
   uint32_t sliceUnit;
   uint32_t sliceMax;
   bool     sliceManyIsCount;
   uint32_t huffSize = 0u;
   bool     noSlice = false;
};

/* 一帧的缓冲集合核对：图像参数、码流各恰好一份；片控制（本格式有时）大小 =
 * n × sliceUnit 且 1 ≤ n ≤ sliceMax；量化矩阵与霍夫曼表可缺、至多一份（本格式有
 * 这一类时）；其它类型写原因拒绝。判定顺序：先逐项拒不收的类型（含本格式没有的
 * 量化矩阵、霍夫曼表与片控制），再按图像参数、量化矩阵、霍夫曼表、片控制、码流
 * 核份数与大小。 */
inline BufferSetCheck
CheckBufferSet(const BufferItem *items, uint32_t count, const BufferSetRule &rule)
{
   BufferSetCheck c;
   c.status = BUFFERSET_OK;
   c.offendingType = 0u;
   c.offendingSize = 0u;
   c.sliceCount = 0u;

   for (uint32_t i = 0; i < count; ++i) {
      switch (items[i].type) {
      case BUFFER_INVERSE_QUANTIZATION_MATRIX:
         if (rule.qmSize != 0u)
            break;
         c.status = BUFFERSET_QUANT_MATRIX;
         c.offendingType = items[i].type;
         c.offendingSize = items[i].size;
         return c;
      case BUFFER_HUFFMAN_TABLE:
         if (rule.huffSize != 0u)
            break;
         c.status = BUFFERSET_TYPE_UNSUPPORTED;
         c.offendingType = items[i].type;
         c.offendingSize = items[i].size;
         return c;
      case BUFFER_SLICE_CONTROL:
         if (!rule.noSlice)
            break;
         c.status = BUFFERSET_TYPE_UNSUPPORTED;
         c.offendingType = items[i].type;
         c.offendingSize = items[i].size;
         return c;
      case BUFFER_PICTURE_PARAMETERS:
      case BUFFER_BITSTREAM:
         break;
      default:
         c.status = BUFFERSET_TYPE_UNSUPPORTED;
         c.offendingType = items[i].type;
         c.offendingSize = items[i].size;
         return c;
      }
   }

   uint32_t nPic = 0, nQm = 0, nHuff = 0, nSlice = 0, nStream = 0;
   const BufferItem *pic = 0, *qm = 0, *huff = 0, *slice = 0, *stream = 0;

   for (uint32_t i = 0; i < count; ++i) {
      switch (items[i].type) {
      case BUFFER_PICTURE_PARAMETERS:
          ++nPic;    pic = &items[i];    break;
      case BUFFER_INVERSE_QUANTIZATION_MATRIX:
          ++nQm;     qm = &items[i];     break;
      case BUFFER_HUFFMAN_TABLE:
          ++nHuff;   huff = &items[i];   break;
      case BUFFER_SLICE_CONTROL:
          ++nSlice;  slice = &items[i];  break;
      default: /* BITSTREAM */
          ++nStream; stream = &items[i]; break;
      }
   }

   if (nPic != 1u) {
      c.status = BUFFERSET_PIC_PARAMS_MISSING;
      return c;
   }
   if (pic->size != rule.picSize) {
      c.status = BUFFERSET_PIC_PARAMS_SIZE;
      c.offendingSize = pic->size;
      return c;
   }
   if (nQm > 1u) {
      c.status = BUFFERSET_QUANT_MATRIX_MANY;
      return c;
   }
   if (qm != 0 && qm->size != rule.qmSize) {
      c.status = BUFFERSET_QUANT_MATRIX_SIZE;
      c.offendingSize = qm->size;
      return c;
   }
   if (nHuff > 1u) {
      c.status = BUFFERSET_HUFFMAN_MANY;
      return c;
   }
   if (huff != 0 && huff->size != rule.huffSize) {
      c.status = BUFFERSET_HUFFMAN_SIZE;
      c.offendingSize = huff->size;
      return c;
   }
   if (!rule.noSlice) {
      if (nSlice != 1u) {
         c.status = (nSlice > 1u && rule.sliceManyIsCount)
                       ? BUFFERSET_SLICE_CONTROL_COUNT
                       : BUFFERSET_SLICE_CONTROL_MISSING;
         return c;
      }
      {
         const uint32_t unit = rule.sliceUnit;
         if (slice->size == 0u || unit == 0u || (slice->size % unit) != 0u) {
            c.status = BUFFERSET_SLICE_CONTROL_SIZE;
            c.offendingSize = slice->size;
            return c;
         }
         const uint32_t n = slice->size / unit;
         if (n < 1u || n > rule.sliceMax) {
            c.status = BUFFERSET_SLICE_CONTROL_COUNT;
            c.offendingSize = slice->size;
            return c;
         }
         c.sliceCount = n;
      }
   }
   if (nStream != 1u) {
      c.status = BUFFERSET_BITSTREAM_MISSING;
      return c;
   }
   if (stream->size == 0u) {
      c.status = BUFFERSET_BITSTREAM_EMPTY;
      c.offendingSize = 0u;
      return c;
   }
   return c;
}

/* H.264 的规则：图像参数 DXVA_PicParams_H264，量化矩阵 DXVA_Qmatrix_H264 可缺，
 * 片控制 n × DXVA_Slice_H264_Short，sliceMax 取 VideoCaps.h 的 SliceControlCap。 */
inline BufferSetRule
H264BufferSetRule(uint32_t sliceMax)
{
   BufferSetRule r;
   r.picSize = (uint32_t)sizeof(DXVA_PicParams_H264);
   r.qmSize = (uint32_t)sizeof(DXVA_Qmatrix_H264);
   r.sliceUnit = (uint32_t)sizeof(DXVA_Slice_H264_Short);
   r.sliceMax = sliceMax;
   r.sliceManyIsCount = false;
   r.huffSize = 0u;
   r.noSlice = false;
   return r;
}

/* 原因短词（日志按"对象、字段、取值"写，字段名用这些）。 */
inline const char *
BufferSetFieldText(BufferSetStatus st)
{
   switch (st) {
   case BUFFERSET_PIC_PARAMS_MISSING:    return "pictureParameters.count";
   case BUFFERSET_PIC_PARAMS_SIZE:       return "pictureParameters.size";
   case BUFFERSET_SLICE_CONTROL_MISSING: return "sliceControl.count";
   case BUFFERSET_SLICE_CONTROL_SIZE:    return "sliceControl.size";
   case BUFFERSET_SLICE_CONTROL_COUNT:   return "sliceControl.sliceCount";
   case BUFFERSET_BITSTREAM_MISSING:     return "bitstream.count";
   case BUFFERSET_BITSTREAM_EMPTY:       return "bitstream.size";
   case BUFFERSET_QUANT_MATRIX_MANY:     return "quantMatrix.count";
   case BUFFERSET_QUANT_MATRIX_SIZE:     return "quantMatrix.size";
   case BUFFERSET_HUFFMAN_MANY:          return "huffmanTable.count";
   case BUFFERSET_HUFFMAN_SIZE:          return "huffmanTable.size";
   case BUFFERSET_QUANT_MATRIX:          return "quantMatrix";
   default:                              return "bufferType";
   }
}

/* ------------------------------------------------------------------ */
/* 6. 提交缓冲的描述归一与核对                                         */
/* ------------------------------------------------------------------ */

/* 三种提交描述（11.1、2.0 的 DESC1、2.4 的 DESC2）字段繁简不同，归一成这一份
 * 供判定与搬运使用。11.1 的额外字段（BufferIndex、宏块范围、宽高与行距）与
 * 2.4 的两个条带块计数里，只有条带块数与加密判定有关，其余不进判定。
 * 源缓冲的句柄是 DDI 类型，由调用方与这份描述并排带着走。 */
struct SubmitDesc {
   uint32_t bufferType;
   uint32_t dataOffset;
   uint32_t dataSize;
   uint32_t ivSize;
   uint32_t hasIV;              /* 1 = pIV 非空 */
   uint32_t subSampleCount;     /* 子样本映射条数（2.0 起） */
   uint32_t partialEncryption;  /* 1 = 部分加密（11.1 的布尔字段） */
   uint32_t stripeEncrypted;    /* 2.4 的 cBlocksStripeEncrypted */
   uint32_t stripeClear;        /* 2.4 的 cBlocksStripeClear */
};

/* 只收十种格式共用的四类（图像参数、量化矩阵、片控制、码流）：H.264、HEVC、
 * VP9、AV1 与 VDPU121 的六种旧格式交的都是这四类，结构按各自的缓冲规则解释
 * （各格式的 BufferSetRule）。UNKNOWN（0）与 2、3、4、8、9、10 都是别的编码
 * 格式的缓冲，提交时拒绝（JPEG 类格式另收霍夫曼表，按 SubmitBufferTypeAcceptedFor）。 */
inline bool
SubmitBufferTypeAccepted(uint32_t type)
{
   return type == BUFFER_PICTURE_PARAMETERS ||
          type == BUFFER_INVERSE_QUANTIZATION_MATRIX ||
          type == BUFFER_SLICE_CONTROL || type == BUFFER_BITSTREAM;
}

/* 按解码器的编码格式判定提交缓冲的类型。rkjpegd 的六个 JPEG 类 profile 收图像
 * 参数、量化矩阵、码流与霍夫曼表（类型 10），没有片控制（带了按不收拒绝）；其余
 * 格式与 SubmitBufferTypeAccepted 相同。D3D11 的提交入口按解码器的格式调本函数；
 * 类型值取自 DDI（霍夫曼表 10 [SDK: um/d3d10umddi.h]），API 一侧的 9 由运行时换算。 */
inline bool
SubmitBufferTypeAcceptedFor(d3d10umd_vidcaps::Codec codec, uint32_t type)
{
   if (d3d10umd_vidcaps::CodecIsJpeg(codec))
      return type == BUFFER_PICTURE_PARAMETERS ||
             type == BUFFER_INVERSE_QUANTIZATION_MATRIX ||
             type == BUFFER_BITSTREAM || type == BUFFER_HUFFMAN_TABLE;
   return SubmitBufferTypeAccepted(type);
}

enum SubmitDescStatus {
   SUBMITDESC_OK,
   SUBMITDESC_TYPE_UNSUPPORTED,   /* offendingValue = 类型 */
   SUBMITDESC_IV,                 /* offendingValue = IVSize */
   SUBMITDESC_SUBSAMPLE,          /* offendingValue = 子样本映射条数 */
   SUBMITDESC_PARTIAL_ENCRYPTION, /* offendingValue = 两个条带块计数之和 */
   SUBMITDESC_SIZE_ZERO,          /* 数据大小为 0 */
};

struct SubmitDescCheck {
   SubmitDescStatus status;
   uint32_t         offendingValue;
};

/* 判定顺序：类型 → 加密通路（IV、子样本映射、部分加密） → 数据大小。类型按本
 * 帧解码器的格式判（SubmitBufferTypeAcceptedFor）：JPEG 类格式收霍夫曼表（类型
 * 10）、不收片控制，其余格式收共用的四类。本驱动只收明文的 VLD 配置
 * （ConfigBitstreamRaw 为 1 或 2：H.264 是 2，其余格式是 1，见 VideoCaps.h 的
 * ConfigBitstreamRawForCodec），加密通路一律拒绝并写原因；子样本映射只出现在加密
 * 流里，与 IV 一样归"加密通路"。 */
inline SubmitDescCheck
CheckSubmitDesc(d3d10umd_vidcaps::Codec codec, const SubmitDesc &d)
{
   SubmitDescCheck c;
   c.status = SUBMITDESC_OK;
   c.offendingValue = 0u;

   if (!SubmitBufferTypeAcceptedFor(codec, d.bufferType)) {
      c.status = SUBMITDESC_TYPE_UNSUPPORTED;
      c.offendingValue = d.bufferType;
      return c;
   }
   if (d.hasIV || d.ivSize != 0u) {
      c.status = SUBMITDESC_IV;
      c.offendingValue = d.ivSize;
      return c;
   }
   if (d.subSampleCount != 0u) {
      c.status = SUBMITDESC_SUBSAMPLE;
      c.offendingValue = d.subSampleCount;
      return c;
   }
   if (d.partialEncryption || d.stripeEncrypted != 0u || d.stripeClear != 0u) {
      c.status = SUBMITDESC_PARTIAL_ENCRYPTION;
      c.offendingValue = d.stripeEncrypted + d.stripeClear;
      return c;
   }
   if (d.dataSize == 0u) {
      c.status = SUBMITDESC_SIZE_ZERO;
      c.offendingValue = 0u;
      return c;
   }
   return c;
}

/* 不认编码格式的调用方（纯逻辑单测）按共用四类判定。JPEG 类是唯一多收霍夫曼表、
 * 不收片控制的格式，传一个不是 JPEG 的格式即得旧的判定结果。 */
inline SubmitDescCheck
CheckSubmitDesc(const SubmitDesc &d)
{
   return CheckSubmitDesc(d3d10umd_vidcaps::CODEC_H264, d);
}

/* 原因短词（日志按"对象、字段、取值"写，字段名用这些）。 */
inline const char *
SubmitDescFieldText(SubmitDescStatus st)
{
   switch (st) {
   case SUBMITDESC_TYPE_UNSUPPORTED:   return "BufferType";
   case SUBMITDESC_IV:                 return "pIV";
   case SUBMITDESC_SUBSAMPLE:          return "pSubSampleMappingBlock";
   case SUBMITDESC_PARTIAL_ENCRYPTION: return "PartialEncryption";
   case SUBMITDESC_SIZE_ZERO:          return "DataSize";
   default:                            return "bufferDesc";
   }
}

enum BufferRangeStatus {
   BUFFER_RANGE_OK,
   BUFFER_RANGE_OVERFLOW,  /* dataOffset + dataSize 越过资源字节数 */
};

struct BufferRangeCheck {
   BufferRangeStatus status;
   uint64_t          end;     /* dataOffset + dataSize */
};

/* 描述给的偏移与大小是否落在源缓冲里。用 64 位相加，两个 32 位值不会溢出。 */
inline BufferRangeCheck
CheckBufferRange(uint32_t dataOffset, uint32_t dataSize, uint64_t bytes)
{
   BufferRangeCheck r;
   r.end = (uint64_t)dataOffset + (uint64_t)dataSize;
   r.status = r.end <= bytes ? BUFFER_RANGE_OK : BUFFER_RANGE_OVERFLOW;
   return r;
}

/* 每帧片数上限的硬界：与 VideoCaps.h 的 SliceControlCap 取小者一致。 */
enum { SLICE_CONTROL_MAX = 4096 };

/* 每类缓冲在驱动内部的落点容量：图像参数与量化矩阵是解码库结构的字节数；
 * 片控制按本帧片数上限；码流由调用方给（作业槽码流块的字节数）。类型不在
 * 四类里回 0。 */
inline uint64_t
SubmitBufferCapacityFor(uint32_t bufferType, uint32_t picBytes, uint32_t qmBytes,
                        uint32_t sliceUnit, uint32_t sliceCap,
                        uint64_t streamBytes)
{
   switch (bufferType) {
   case BUFFER_PICTURE_PARAMETERS:
      return (uint64_t)picBytes;
   case BUFFER_INVERSE_QUANTIZATION_MATRIX:
      return (uint64_t)qmBytes;
   case BUFFER_SLICE_CONTROL: {
      const uint32_t n = sliceCap < (uint32_t)SLICE_CONTROL_MAX
         ? sliceCap : (uint32_t)SLICE_CONTROL_MAX;
      return (uint64_t)sliceUnit * (uint64_t)n;
   }
   case BUFFER_BITSTREAM:
      return streamBytes;
   default:
      return 0u;
   }
}

/* H.264 的落点容量（VP9 的结构都比它小，沿用同一组上限）。 */
inline uint64_t
SubmitBufferCapacity(uint32_t bufferType, uint32_t sliceCap, uint64_t streamBytes)
{
   return SubmitBufferCapacityFor(bufferType, (uint32_t)sizeof(DXVA_PicParams_H264),
                                  (uint32_t)sizeof(DXVA_Qmatrix_H264),
                                  (uint32_t)sizeof(DXVA_Slice_H264_Short),
                                  sliceCap, streamBytes);
}

/* ------------------------------------------------------------------ */
/* 6a. 按格式的片数上限与片单元大小                                     */
/* ------------------------------------------------------------------ */

/* 一种格式一帧的片控制项数上限（开始帧记进提交状态：落点容量与 H.264、HEVC
 * 的缓冲规则用）。VDPU121 的六种旧格式上限不随幅面变：MPEG 系 544（68 个宏块
 * 行 × 每行至多 8 片，1920 × 1088 的一幅图）、VP8 恰 1 项，与 VideoCaps.h 的
 * LEGACY_MPEG_SLICE_MAX / LEGACY_VP8_SLICE_MAX 同值（解码器状态头
 * LegacyBufferSetRule 的 sliceMax 也是同一对值）。其余格式沿用起点的上限：
 * HEVC 按 CTB 数与 600 取小（HevcSliceControlCap），H.264 按宏块数与 4096 取小
 * （SliceControlCap）——VP9 与 AV1 的片控制各恰一项（tile 表），规则的
 * sliceMax 在各自的状态头里，落点容量沿用 H.264 的宽裕上限，与起点一致。 */
inline uint32_t
SliceControlCapForCodec(d3d10umd_vidcaps::Codec codec, uint32_t width,
                        uint32_t height)
{
   if (d3d10umd_vidcaps::CodecIsVdpu121(codec))
      return codec == d3d10umd_vidcaps::CODEC_VP8
                ? d3d10umd_vidcaps::LEGACY_VP8_SLICE_MAX
                : d3d10umd_vidcaps::LEGACY_MPEG_SLICE_MAX;
   if (d3d10umd_vidcaps::CodecIsHevc(codec))
      return d3d10umd_vidcaps::HevcSliceControlCap(width, height);
   return d3d10umd_vidcaps::SliceControlCap(width, height);
}

/* 一种格式片控制一项的字节数（落点容量按它乘片数上限；各格式的缓冲信息里
 * 片控制一项也是同一算式，VideoCaps.h 的 DecoderBufferSize）。MPEG 系
 * DXVA_SliceInfo，VP8 与 VP9 DXVA_Slice_VPx_Short，AV1 DXVA_Tile_AV1，HEVC
 * DXVA_Slice_HEVC_Short，H.264 DXVA_Slice_H264_Short [SDK: um/dxva.h 各结构]。
 * 表外的取值回 0。 */
inline uint32_t
SliceControlUnitForCodec(d3d10umd_vidcaps::Codec codec)
{
   if (d3d10umd_vidcaps::CodecIsVdpu121(codec))
      return codec == d3d10umd_vidcaps::CODEC_VP8
                ? (uint32_t)sizeof(DXVA_Slice_VPx_Short)
                : (uint32_t)sizeof(DXVA_SliceInfo);
   if (codec == d3d10umd_vidcaps::CODEC_VP9_PROFILE0 ||
       codec == d3d10umd_vidcaps::CODEC_VP9_PROFILE2)
      return (uint32_t)sizeof(DXVA_Slice_VPx_Short);
   if (codec == d3d10umd_vidcaps::CODEC_AV1_MAIN)
      return (uint32_t)sizeof(DXVA_Tile_AV1);
   if (d3d10umd_vidcaps::CodecIsHevc(codec))
      return (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
   return (uint32_t)sizeof(DXVA_Slice_H264_Short);
}

/* ------------------------------------------------------------------ */
/* 7. 一帧已收到的缓冲的记账                                           */
/* ------------------------------------------------------------------ */

enum {
   FRAME_BUF_PICTURE_PARAMETERS = 0,
   FRAME_BUF_QUANT_MATRIX       = 1,
   FRAME_BUF_SLICE_CONTROL      = 2,
   FRAME_BUF_BITSTREAM          = 3,
   FRAME_BUF_HUFFMAN            = 4,
   FRAME_BUF_KINDS              = 5,
};

/* 份数与最近一次的大小。份数用来发现同一类在一帧里交了多次；大小用来在
 * 结束帧按第 5 节的规则复核。 */
struct FrameBuffers {
   uint32_t count[FRAME_BUF_KINDS];
   uint32_t size[FRAME_BUF_KINDS];
};

inline void
FrameBuffersInit(FrameBuffers &f)
{
   memset(&f, 0, sizeof(f));
}

/* 类型到记账下标的换算；不在上面几类里回 -1。片控制与霍夫曼表本格式不收时由
 * 提交入口按类型先拒，不会记账。 */
inline int
FrameBufferKind(uint32_t bufferType)
{
   switch (bufferType) {
   case BUFFER_PICTURE_PARAMETERS:          return FRAME_BUF_PICTURE_PARAMETERS;
   case BUFFER_INVERSE_QUANTIZATION_MATRIX: return FRAME_BUF_QUANT_MATRIX;
   case BUFFER_SLICE_CONTROL:               return FRAME_BUF_SLICE_CONTROL;
   case BUFFER_BITSTREAM:                   return FRAME_BUF_BITSTREAM;
   case BUFFER_HUFFMAN_TABLE:               return FRAME_BUF_HUFFMAN;
   default:                                 return -1;
   }
}

inline bool
FrameBuffersRecord(FrameBuffers &f, uint32_t bufferType, uint32_t size)
{
   const int k = FrameBufferKind(bufferType);
   if (k < 0)
      return false;
   ++f.count[k];
   f.size[k] = size;
   return true;
}

/* 结束帧按第 5 节的口径复核这一帧收到的缓冲集合：按记账拼出逐描述的清单，
 * 交 CheckBufferSet 按本格式的规则判（不另写一份）。 */
inline BufferSetCheck
CheckFrameBuffersRule(const FrameBuffers &f, const BufferSetRule &rule)
{
   static const uint32_t type[FRAME_BUF_KINDS] = {
      BUFFER_PICTURE_PARAMETERS, BUFFER_INVERSE_QUANTIZATION_MATRIX,
      BUFFER_SLICE_CONTROL, BUFFER_BITSTREAM, BUFFER_HUFFMAN_TABLE,
   };
   BufferItem items[FRAME_BUF_KINDS * 2];
   uint32_t n = 0u;
   for (uint32_t k = 0; k < FRAME_BUF_KINDS; ++k) {
      /* 记账只区分"恰好一份"与"不止一份"，两份以上截到 2 就够判。 */
      const uint32_t c = f.count[k] > 2u ? 2u : f.count[k];
      for (uint32_t j = 0; j < c; ++j) {
         items[n].type = type[k];
         items[n].size = f.size[k];
         ++n;
      }
   }
   return CheckBufferSet(items, n, rule);
}

/* 一帧缓冲集合的复核结果与写日志的取值：三种"缺份数"的原因（图像参数、片控制、
 * 码流）与量化矩阵、霍夫曼表多于一份给该类的份数，不收的类型（含本格式没有的
 * 量化矩阵）给类型值，其余给 offending 的大小。各格式的结束帧共用（H.264 的规则是
 * H264BufferSetRule）。 */
struct FrameBufferCheck {
   BufferSetCheck check;
   uint32_t       value;
};

inline FrameBufferCheck
CheckFrameBuffersFor(const FrameBuffers &f, const BufferSetRule &rule)
{
   FrameBufferCheck r;
   r.check = CheckFrameBuffersRule(f, rule);
   switch (r.check.status) {
   case BUFFERSET_PIC_PARAMS_MISSING:    r.value = f.count[FRAME_BUF_PICTURE_PARAMETERS]; break;
   case BUFFERSET_SLICE_CONTROL_MISSING: r.value = f.count[FRAME_BUF_SLICE_CONTROL]; break;
   case BUFFERSET_BITSTREAM_MISSING:     r.value = f.count[FRAME_BUF_BITSTREAM]; break;
   case BUFFERSET_QUANT_MATRIX_MANY:     r.value = f.count[FRAME_BUF_QUANT_MATRIX]; break;
   case BUFFERSET_HUFFMAN_MANY:          r.value = f.count[FRAME_BUF_HUFFMAN]; break;
   case BUFFERSET_QUANT_MATRIX:
   case BUFFERSET_TYPE_UNSUPPORTED:      r.value = r.check.offendingType; break;
   default:                              r.value = r.check.offendingSize; break;
   }
   return r;
}

/* ------------------------------------------------------------------ */
/* 8. 提交路径从解码器取的值                                           */
/* ------------------------------------------------------------------ */

/* 解码器私有区在解码器一侧定义，提交路径没有它的定义。本结构由解码器一侧的
 * 取数入口填，字段全是帧提交与缓冲搬运要用的事实：帧尺寸（片控制上限）、
 * 作业槽的码流块与私有表在视频单元一侧的 32 位地址、行缓冲地址、作业槽环、
 * 视频上下文与监视栅栏。bitstream_res 给 CPU 写码流用；state 是提交路径挂
 * 每解码器状态的槽——解码器一侧只存这个指针，不解释内容。 */
struct SubmitBindings {
   uint32_t codec;     /* 解码器的编码格式（VideoCaps.h 的 Codec 值） */
   uint32_t width;
   uint32_t height;
   uint64_t rowbuf_va;
   uint64_t colmv_size;
   uint32_t slot_count;
   uint64_t cmd_buf_va;             /* 视频上下文的命令缓冲（kmod 建）的 GPU 地址 */
   uint32_t cmd_buf_bytes;          /* 同一块命令缓冲的字节数（pan_wddm_kmod_video_cmdbuf::size） */
   struct pan_kmod_dev *kmod_dev;   /* kmod 设备（kmod 入口第一参） */
   uint64_t hcontext;               /* 视频上下文句柄 */
   struct pan_wddm_fence *video_fence;
   /* 视频上下文上已提交作业的最高栅栏值（0 = 还没提交过）。同一设备的各个
    * 解码器共用一个视频上下文与一个栅栏，这个值因此记在上下文里；提交路径
    * 读它定下一个值，提交成功后写回。 */
   uint64_t *last_submitted;

   JobSlotRing *ring;
   void       **state;

   struct {
      struct pipe_resource *bitstream_res;
      uint64_t              bitstream_va;
      uint64_t              bitstream_size;
      struct pipe_resource *priv_res;   /* 私有表的 CPU 写入口（结束帧写 SPS/PPS 等段） */
      uint64_t              priv_va;
      uint64_t              priv_size;
   } slot[JOB_SLOT_COUNT];
};

/* ------------------------------------------------------------------ */
/* 结束帧的库输入布局项                                             */
/* ------------------------------------------------------------------ */

/* 结束帧交给 vcodec_h264_build 的四项布局参数：输出行距、对齐高度与预留区的
 * 起点和大小。行距与对齐高度一律取输出表面的资源布局（VideoFormat.h 的公式：
 * 解码表面的行距是 256 的倍数，带解码用途的表面对齐高度按 64 行取整），两侧
 * （D3D11 的输出视图、D3D9 的解码目标）同一口径；库的 reg020（色度起点）按
 * 行距 × 对齐高度算，必须与表面布局里色度平面的偏移一致。预留区两项固定为 0。
 * 库要求行距是 16 的倍数、对齐高度非 0 且是 16 的倍数，不满足时整帧解不了，
 * 由调用方写原因拒绝。 */
struct LibBuildLayout {
   uint32_t output_stride;
   uint32_t output_height;
   uint64_t resv_start;
   uint64_t resv_size;
};

enum LibBuildLayoutStatus {
   LIBBUILD_OK,
   LIBBUILD_STRIDE,   /* 行距为 0、超过 32 位或不是 16 的倍数 */
   LIBBUILD_HEIGHT,   /* 对齐高度为 0 或不是 16 的倍数 */
};

inline LibBuildLayoutStatus
BuildLibraryLayout(uint64_t row_pitch, uint32_t aligned_height,
                   LibBuildLayout &out)
{
   out.output_stride = 0u;
   out.output_height = 0u;
   out.resv_start = 0u;
   out.resv_size = 0u;

   if (row_pitch == 0u || (row_pitch & 15u) != 0u ||
       row_pitch > (uint64_t)UINT32_MAX)
      return LIBBUILD_STRIDE;
   if (aligned_height == 0u || (aligned_height & 15u) != 0u)
      return LIBBUILD_HEIGHT;

   out.output_stride = (uint32_t)row_pitch;
   out.output_height = aligned_height;
   return LIBBUILD_OK;
}

inline const char *
LibBuildLayoutFieldText(LibBuildLayoutStatus st)
{
   switch (st) {
   case LIBBUILD_STRIDE: return "OutputStride";
   case LIBBUILD_HEIGHT: return "OutputHeight";
   default:              return "layout";
   }
}

/* ------------------------------------------------------------------ */
/* 码流块里片数据的紧排                                            */
/* ------------------------------------------------------------------ */

/* 解码单元从码流起点按起始码逐个解析片，不读片表；它要的排法是各片以三字节
 * 起始码 00 00 01 开头、首尾相接。DXVA 只规定每片在缓冲里的位置与字节数
 * （BSNALunitDataLocation、SliceBytesInBuffer），片与片之间可以有别的字节：
 * 系统的 H.264 解码器把每一片各自用零补到 128 字节的倍数，一帧多片时片与片
 * 之间因此隔着零；有的应用把补的零计进 SliceBytesInBuffer，有的不计；起始码
 * 之前也可以多出零。本节按片表把码流块就地改排成解码单元要的排法，片表的
 * 位置与字节数同时改成新排法里的值。
 *
 * 规则：
 *   - 一片占 [位置, 位置 + 字节数)，终点截到码流末尾。
 *   - 片头：从位置起跳过零，直到 01；01 之前至少两个零。写出时一律是三字节
 *     起始码。
 *   - 片尾：去掉末尾的零。NAL 的最后一个字节不会是零（RBSP 以停止位结束，
 *     其后的 cabac_zero_words 经防竞争字节转义后以 03 结束），去掉的只有
 *     补的零。
 *   - 片表之外的字节（第一片之前、片与片之间、最后一片之后）不进新排法。
 *   - 新排法之后直到原码流末尾、以及到 16 字节对齐处（库把码流长度向上
 *     对齐到 16 交给单元）的字节清零：这一段里不能留下旧帧的起始码。
 *
 * 片表不能照此改排时（见状态）片表与码流内容都不动，由调用方原样交给库：库对
 * 它自己能判的情形另有拒绝。这时码流之后到 16 字节对齐处的填充段同样清零
 * （库核对填充段为 0，单元会读到这里）。
 *
 * 清零以 capacity（调用方映射的、单元可读的码流块字节数）为界，不越过映射写。
 * 对齐处超出容量时填充段放不下：调用方把同一个容量交给库的 StreamCapacity，
 * 库按 REJ_STREAM_CAP 拒绝这一帧，单元不会读出码流块。就地前移要求片按位置
 * 递增且互不重叠。 */
enum SlicePackStatus {
   SLICE_PACK_OK,          /* 已是或已改成解码单元要的排法 */
   SLICE_PACK_EMPTY,       /* 没有片，或码流长度为 0、超过容量 */
   SLICE_PACK_RANGE,       /* 某片的位置不在码流内 */
   SLICE_PACK_ORDER,       /* 某片的位置在前一片的终点之前 */
   SLICE_PACK_START_CODE,  /* 某片不以起始码开头，或起始码之后没有 NAL */
};

struct SlicePack {
   SlicePackStatus status;
   uint32_t bytes;    /* 交给库的码流字节数；未改排时等于原长度 */
   uint32_t index;    /* 状态不是 OK 时：不成立的那一片 */
   uint32_t value;    /* 状态不是 OK 时：那一片的位置（EMPTY 时是码流长度） */
};

/* 一片在原缓冲里的 NAL 范围：[nal, nal + nalBytes)，不含起始码与末尾的零。
 * end 是这一片截到码流末尾之后的终点。 */
struct SliceSpan {
   SlicePackStatus status;
   uint32_t end;
   uint32_t nal;
   uint32_t nalBytes;
};

inline SliceSpan
SliceLocate(const uint8_t *stream, uint32_t length,
            const DXVA_Slice_H264_Short &s)
{
   SliceSpan r;
   r.status = SLICE_PACK_RANGE;
   r.end = 0u;
   r.nal = 0u;
   r.nalBytes = 0u;

   const uint32_t loc = s.BSNALunitDataLocation;
   if (loc >= length)
      return r;
   const uint64_t end64 = (uint64_t)loc + (uint64_t)s.SliceBytesInBuffer;
   uint32_t end = end64 < (uint64_t)length ? (uint32_t)end64 : length;
   r.end = end;

   r.status = SLICE_PACK_START_CODE;
   uint32_t p = loc;
   while (p < end && stream[p] == 0u)
      ++p;
   if (p >= end || stream[p] != 1u || p - loc < 2u)
      return r;
   ++p;
   while (end > p && stream[end - 1u] == 0u)
      --end;
   if (end <= p)
      return r;

   r.status = SLICE_PACK_OK;
   r.nal = p;
   r.nalBytes = end - p;
   return r;
}

/* 码流 [from, align(to, 16)) 清零，以 capacity 为界（见上）。 */
inline void
SliceClearPad(uint8_t *stream, uint32_t from, uint32_t to, uint64_t capacity)
{
   uint64_t clearEnd = ((uint64_t)to + 15u) & ~(uint64_t)15u;
   if (clearEnd > capacity)
      clearEnd = capacity;
   if (clearEnd > (uint64_t)from)
      memset(stream + from, 0, (size_t)(clearEnd - from));
}

inline SlicePack
PackSliceData(uint8_t *stream, uint32_t length, uint64_t capacity,
              DXVA_Slice_H264_Short *slices, uint32_t count)
{
   SlicePack r;
   r.status = SLICE_PACK_EMPTY;
   r.bytes = length;
   r.index = 0u;
   r.value = length;

   if (!stream || !slices || count == 0u || length == 0u ||
       (uint64_t)length > capacity)
      return r;

   /* 先整张核一遍，任何一片不成立就不动缓冲。 */
   uint32_t prevEnd = 0u;
   for (uint32_t i = 0; i < count; ++i) {
      const SliceSpan s = SliceLocate(stream, length, slices[i]);
      SlicePackStatus st = s.status;
      if (st != SLICE_PACK_RANGE && slices[i].BSNALunitDataLocation < prevEnd)
         st = SLICE_PACK_ORDER;
      if (st != SLICE_PACK_OK) {
         r.status = st;
         r.index = i;
         r.value = slices[i].BSNALunitDataLocation;
         /* 原样交给库：码流之后的填充段清零。 */
         SliceClearPad(stream, length, length, capacity);
         return r;
      }
      prevEnd = s.end;
   }

   /* 写入点不超过当前片的位置（它不超过前一片的终点），NAL 的起点在位置之后
    * 至少 3 字节：先写起始码不会盖住还没搬的 NAL，memmove 只向前搬。 */
   uint32_t write = 0u;
   for (uint32_t i = 0; i < count; ++i) {
      const SliceSpan s = SliceLocate(stream, length, slices[i]);
      const uint32_t at = write;
      stream[write++] = 0u;
      stream[write++] = 0u;
      stream[write++] = 1u;
      if (s.nal != write)
         memmove(stream + write, stream + s.nal, s.nalBytes);
      write += s.nalBytes;
      slices[i].BSNALunitDataLocation = at;
      slices[i].SliceBytesInBuffer = write - at;
   }

   /* 新排法之后到原码流末尾与 16 字节对齐处清零。 */
   SliceClearPad(stream, write, write > length ? write : length, capacity);

   r.status = SLICE_PACK_OK;
   r.bytes = write;
   r.index = 0u;
   r.value = 0u;
   return r;
}

inline const char *
SlicePackFieldText(SlicePackStatus st)
{
   switch (st) {
   case SLICE_PACK_EMPTY:      return "bitstream.size";
   case SLICE_PACK_RANGE:      return "slice.BSNALunitDataLocation(range)";
   case SLICE_PACK_ORDER:      return "slice.BSNALunitDataLocation(order)";
   case SLICE_PACK_START_CODE: return "slice.start_code";
   default:                    return "slice";
   }
}

/* 一帧组库输入的结果与原因。 */
enum H264BuildVerdict {
   H264_BUILD_OK = 0,
   H264_BUILD_EMPTY_CURR,     /* CurrPic.bPicEntry 是空项 0xFF */
   H264_BUILD_SURFACE,        /* 当前帧的号不在表面号表里 */
   H264_BUILD_LAYOUT,         /* 行距或对齐高度不合库的要求 */
   H264_BUILD_VERDICT_COUNT
};

inline const char *
H264BuildVerdictName(unsigned verdict)
{
   switch (verdict) {
   case H264_BUILD_OK:         return "ok";
   case H264_BUILD_EMPTY_CURR: return "curr-pic-empty";
   case H264_BUILD_SURFACE:    return "surface-not-in-table";
   case H264_BUILD_LAYOUT:     return "layout";
   default:                    return "unknown";
   }
}

/* 一帧交给库的输入里由缓冲内容与表面号决定的部分：128 项表面表、布局项、改排
 * 的结果与改排之后的码流字节数。surfaces 是记入当前帧之后的表（提交成功后由
 * 调用方写回，失败帧不被后续帧当参考）。pack 只在 verdict 为 OK 时有效：不是
 * OK 时码流原样交给库，调用方按它写一次原因。 */
struct H264FrameBuild {
   unsigned verdict;
   uint32_t badIndex;        /* SURFACE：组不出表的号 */
   unsigned layoutField;     /* LAYOUT：LibBuildLayoutStatus */
   uint32_t packedBytes;     /* 改排之后的码流字节数，失败时等于原来的字节数 */
   uint32_t missingRefCount;
   uint32_t missingRef0;
   SlicePack       pack;
   SurfaceTable     surfaces;
   LibBuildLayout   layout;
   LibSurfaceEntry  entries[SURFACE_COUNT];
};

/* 组一帧的库输入（D3D11 与 D3D9 两侧的结束帧都调它）。当前帧的表面号取
 * pic.CurrPic.Index7Bits（参考表 RefFrameList 里的每一项也是同号制的引用），
 * luma_gpu 与 colmv_gpu 是这一帧解进的那一层的地址，row_pitch 与 aligned_height
 * 是输出目标的行距与对齐高度。slices 是片表的副本（就地改排位置与长度），stream
 * 是码流块的 CPU 指针（可读可写，容量
 * capacity），stream_bytes 是本帧交来的字节数。纯函数：只改 slices 与 stream
 * 两块缓冲与出参，不分配、不写日志。 */
inline H264FrameBuild
BuildH264FrameInput(const DXVA_PicParams_H264 &pic,
                    DXVA_Slice_H264_Short *slices, uint32_t slice_count,
                    uint8_t *stream, uint32_t stream_bytes, uint64_t capacity,
                    uint32_t luma_gpu, uint32_t colmv_gpu,
                    const SurfaceTable &surfaces,
                    uint64_t row_pitch, uint32_t aligned_height)
{
   H264FrameBuild out;
   memset(&out, 0, sizeof out);
   out.packedBytes = stream_bytes;

   if (PicEntryEmpty(pic.CurrPic.bPicEntry)) {
      out.verdict = H264_BUILD_EMPTY_CURR;
      out.badIndex = PicEntryIndex(pic.CurrPic.bPicEntry);
      return out;
   }

   /* 表面号表在副本上更新：提交成功才由调用方写回。当前帧的号就是这一帧解进的
    * 那层的号。 */
   out.surfaces = surfaces;
   (void)SurfaceUpdateCurrent(out.surfaces, pic, luma_gpu,
                                               colmv_gpu);
   const LibSurfaceBuild sb =
      BuildLibrarySurfaces(out.surfaces, pic);
   if (!sb.ok) {
      out.verdict = H264_BUILD_SURFACE;
      out.badIndex = sb.badIndex;
      return out;
   }
   memcpy(out.entries, sb.surfaces, sizeof out.entries);
   out.missingRefCount = sb.missingRefCount;
   out.missingRef0 = sb.missingRefCount ? sb.missingRef[0] : 0u;

   if (BuildLibraryLayout(row_pitch, aligned_height,
                                           out.layout) !=
       LIBBUILD_OK) {
      out.verdict = H264_BUILD_LAYOUT;
      out.layoutField = BuildLibraryLayout(row_pitch,
                                                            aligned_height,
                                                            out.layout);
      return out;
   }

   /* 片数据按片表改排成解码单元要的排法；改排不成立时原样交给库。结果留给
    * 调用方：不是 OK 时调用方按它写一次原因。 */
   out.pack = PackSliceData(stream, stream_bytes, capacity,
                                             slices, slice_count);
   if (out.pack.status == SLICE_PACK_OK)
      out.packedBytes = out.pack.bytes;

   out.verdict = H264_BUILD_OK;
   return out;
}

/* ------------------------------------------------------------------ */
/* 三个方向的同步判定                                             */
/* ------------------------------------------------------------------ */

/* 一次等待的判定结果。wait = 有一个尚未满足的点要等；deviceLost = 在输入里
 * 读到了 TDR 饱和值 UINT64_MAX（设备已丢失，不再等）。两者不会同时为真：
 * 饱和值表示这个点永远不会到，等下去只会拖到下一次 TDR。 */
struct VideoSyncStep {
   bool wait;
   bool deviceLost;
};

inline VideoSyncStep
VideoSyncMakeStep(bool wait, bool deviceLost)
{
   VideoSyncStep s;
   s.wait = wait;
   s.deviceLost = deviceLost;
   return s;
}

/* 下一次提交的栅栏值从哪个值往上加一：取栅栏已完成值（completed）与已提交
 * 作业的最高值（last_submitted）中较大的一个。只按已完成值加一时，前一个
 * 作业还没完成就提交下一个，两个作业会得到同一个值；等这个值只等到前一个
 * 作业，后一个作业还在访问它的缓冲。调用前已排除饱和值。 */
inline uint64_t
VideoSubmitFenceBase(uint64_t completed, uint64_t last_submitted)
{
   return completed > last_submitted ? completed : last_submitted;
}

/* 3D → 视频：提交解码之前，以 3D 上下文最后一次提交点（submit_point）与 VM
 * 栅栏已完成值（completed）判定。点 0 表示该上下文还没提交过，没有待等的值；
 * 已完成值到了提交点，说明 3D 的工作都已完成，不必再等；否则视频上下文要
 * GPU 等 VM 栅栏到提交点。任一值饱和即设备丢失。 */
inline VideoSyncStep
VideoSyncBeforeDecode(uint64_t submit_point, uint64_t completed)
{
   if (submit_point == UINT64_MAX || completed == UINT64_MAX)
      return VideoSyncMakeStep(false, true);
   if (submit_point == 0u || completed >= submit_point)
      return VideoSyncMakeStep(false, false);
   return VideoSyncMakeStep(true, false);
}

/* 视频 → 3D：提交之后以本帧的视频栅栏值（frame_value）判定。0 表示这次没有
 * 信号值（没有待等的值）；饱和值表示设备丢失；其余在 3D 上下文上 GPU 等视频
 * 栅栏到该值。 */
inline VideoSyncStep
VideoSyncAfterSubmit(uint64_t frame_value)
{
   if (frame_value == UINT64_MAX)
      return VideoSyncMakeStep(false, true);
   if (frame_value == 0u)
      return VideoSyncMakeStep(false, false);
   return VideoSyncMakeStep(true, false);
}

/* 视频 → CPU：CPU 访问之前，以资源记的最后一次写它的视频栅栏值（last_write）
 * 与栅栏当前值（completed）判定。0 表示没有视频作业写过它，不必等；当前值
 * 已到 last_write 也不必等；饱和值即设备丢失。 */
inline VideoSyncStep
VideoSyncBeforeCpu(uint64_t last_write, uint64_t completed)
{
   if (completed == UINT64_MAX || last_write == UINT64_MAX)
      return VideoSyncMakeStep(false, true);
   if (last_write == 0u || completed >= last_write)
      return VideoSyncMakeStep(false, false);
   return VideoSyncMakeStep(true, false);
}

/* ------------------------------------------------------------------ */
/* 11. 编码尺寸与解码器级块的界                                         */
/* ------------------------------------------------------------------ */

/* 宽高按 64 向上取整。三种格式的布局函数（vcodec_layout、vcodec_vp9_layout、
 * vcodec_hevc_layout）都先把宽高按 64 取整，再算行缓冲块与 colmv 块（VP9 另有
 * 段图块），各块大小随取整后的宽高单调增。 */
inline uint32_t
AlignUp64(uint32_t v)
{
   return (uint32_t)(((uint64_t)v + 63u) / 64u * 64u);
}

/* 编码尺寸核对的结果。ok 为假时 field 是 "coded width"、"coded height" 或
 * "colmv bytes"（静态字符串），value 是这一帧要的值，limit 是解码器块给的界。 */
struct CodedSizeCheck {
   bool        ok;
   const char *field;
   uint32_t    value;
   uint32_t    limit;
};

/* 一帧的编码尺寸能否放进解码器级的块（三种格式共用）。行缓冲块、每号 colmv 块
 * 与 VP9 的段图块在建解码器时按描述的样本宽高建，布局函数把宽高按 64 取整；
 * 编码宽或高超过取整后的值时，解码单元会写出这些块的末尾，调用方写原因拒绝
 * 这一帧。等于界时收。先比宽，再比高。 */
inline CodedSizeCheck
CheckCodedSize(uint32_t codedWidth, uint32_t codedHeight, uint32_t decoderWidth,
               uint32_t decoderHeight)
{
   CodedSizeCheck c;
   c.ok = true;
   c.field = 0;
   c.value = 0u;
   c.limit = 0u;
   const uint32_t w = AlignUp64(decoderWidth);
   const uint32_t h = AlignUp64(decoderHeight);
   if (codedWidth > w) {
      c.ok = false;
      c.field = "coded width";
      c.value = codedWidth;
      c.limit = w;
   } else if (codedHeight > h) {
      c.ok = false;
      c.field = "coded height";
      c.value = codedHeight;
      c.limit = h;
   }
   return c;
}

/* H.264 解码器每号 colmv 块的字节数：frameBytes 与 fieldBytes 是按解码器样本
 * 宽高算的帧编码（压缩布局）与场编码或 MBAFF（块布局再乘 2）两份 colmv
 * 字节数，取较大的一份。建解码器时还不知道码流用哪种编码；按较大的建，编码
 * 尺寸在解码器宽高按 64 取整的界以内时，两种编码都放得下。1920×1080 的
 * 解码器两份是 2,091,136 与 2,211,840 字节，取 2,211,840。 */
inline uint64_t
H264ColmvBlockBytes(uint64_t frameBytes, uint64_t fieldBytes)
{
   return frameBytes > fieldBytes ? frameBytes : fieldBytes;
}

/* H.264 的编码尺寸取 (wFrameWidthInMbsMinus1 + 1) × 16 与
 * (wFrameHeightInMbsMinus1 + 1) × 16。高是整帧的宏块行数，场图（field_pic_flag
 * 为 1）也是整帧的高，不按场减半或加倍：寄存器库（vcodec_h264.c 的 vcodec_layout
 * 调用与超时分档）同样按整帧的高算。
 *
 * frame_mbs_only_flag 为 0（场编码或 MBAFF）时寄存器库关掉 colmv 压缩
 * （vcodec_h264.c 的 COLMV_COMPRESS_EN），一帧的 colmv 按场高的块布局再乘 2，
 * 比帧编码略大（1920×1080 大约 6%）；解码器的每号 colmv 块按两种布局中较大的一份建（VideoDecoder.cpp
 * 的 vd_build_buffers_h264 调 H264ColmvBlockBytes），编码尺寸过了宽高一关时
 * 这一份总放得下。字节数仍另比一次，作为最后的检查，防止块大小与库的算式日后
 * 不一致：fieldColmvBytes 是调用方按编码尺寸用 vcodec_layout_colmv_size(宽, 高,
 * 16, 0) 算出的字节数（本头不引寄存器库），
 * colmvBlockBytes 是解码器每号 colmv 块的字节数（SubmitBindings 的 colmv_size）。
 * 帧编码时不看这两个参数。 */
inline CodedSizeCheck
CheckCodedSize(const DXVA_PicParams_H264 &pic, uint32_t decoderWidth,
               uint32_t decoderHeight, uint64_t fieldColmvBytes,
               uint64_t colmvBlockBytes)
{
   const FrameSize mbs = PictureSizeInMbs(pic);
   CodedSizeCheck c = CheckCodedSize(mbs.widthMbs * 16u, mbs.heightMbs * 16u,
                                     decoderWidth, decoderHeight);
   if (c.ok && pic.frame_mbs_only_flag == 0u &&
       fieldColmvBytes > colmvBlockBytes) {
      c.ok = false;
      c.field = "colmv bytes";
      c.value = fieldColmvBytes > UINT32_MAX ? UINT32_MAX : (uint32_t)fieldColmvBytes;
      c.limit = colmvBlockBytes > UINT32_MAX ? UINT32_MAX : (uint32_t)colmvBlockBytes;
   }
   return c;
}

/* ------------------------------------------------------------------ */
/* 失败之后等恢复点                                                 */
/* ------------------------------------------------------------------ */

/* 提交失败或设备丢失之后，失败那一帧没有解出来，引用它的后续帧与跨帧状态都不
 * 可信；解码器等到一个恢复点（不依赖之前任何帧的帧：VP9 与 AV1 的关键帧、HEVC
 * 的 IRAP 帧、H.264 的 IDR 帧）再接着解。四种格式共用这一份状态机，各格式只给
 * "本帧是不是恢复点"与恢复时要做的动作。 */
struct RecoveryWait {
   bool waiting; /* 置位后只收恢复点 */
};

inline void
RecoveryWaitInit(RecoveryWait &w)
{
   w.waiting = false;
}

/* 提交失败、等待失败或设备丢失后置位；几种原因走同一条恢复路径，原因由调用方
 * 另写日志。 */
inline void
RecoveryWaitMarkFailed(RecoveryWait &w)
{
   w.waiting = true;
}

enum RecoveryAdmit {
   RECOVERY_ADMIT_OK,      /* 不在等待中，照收 */
   RECOVERY_ADMIT_RECOVER, /* 等待中且本帧是恢复点：清除等待，本帧是恢复帧 */
   RECOVERY_ADMIT_REJECT,  /* 等待中而本帧不是恢复点：拒绝 */
};

/* 收帧判定。恢复帧随后若再失败，调用方重新置位。 */
inline RecoveryAdmit
RecoveryWaitAdmit(RecoveryWait &w, bool recoveryPoint)
{
   if (!w.waiting)
      return RECOVERY_ADMIT_OK;
   if (!recoveryPoint)
      return RECOVERY_ADMIT_REJECT;
   w.waiting = false;
   return RECOVERY_ADMIT_RECOVER;
}

/* H.264 的恢复点是 IDR 图像（nal_unit_type 5 [参考: ext-src/itu-h264 表 7-1]）：
 * IDR 之后的图像不引用 IDR 之前的任何图像。DXVA_PicParams_H264 没有 IDR 标志，
 * nal_unit_type 取第一片的 NAL 头：短格式片控制的位置指向带起始码的 NAL（SliceLocate
 * 取 NAL 的起点），NAL 头第一个字节的低 5 位是 nal_unit_type。位置
 * 越界或不是起始码时取不到，回 0（不是 IDR）。
 * 只认 IDR 是有意的取舍：只在码流开头有 IDR、之后靠 I 帧加恢复点 SEI 恢复的码流
 * 在一次失败之后会一直被拒，直到下一个 IDR；拒绝行写出 nal_unit_type 与已拒帧数，
 * 便于从日志认出这种码流。 */
enum { H264_NAL_UNIT_IDR = 5u };

inline uint32_t
H264FirstSliceNalType(const uint8_t *stream, uint32_t length,
                      const DXVA_Slice_H264_Short &first)
{
   if (!stream)
      return 0u;
   const SliceSpan s = SliceLocate(stream, length, first);
   if (s.status != SLICE_PACK_OK)
      return 0u;
   return (uint32_t)stream[s.nal] & 0x1Fu;
}

} /* namespace d3d10umd_viddec */
