/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoHevcState_test.cpp --
 *    VideoHevcState.h 纯逻辑的 PC 单测。
 *      1. 真实输入（
 *         vcodec_hevc_vectors_data.h 的三段向量（本机两家硬件编码器出的
 *         hevc-main-320x240、hevc-main-1280x720、hevc-main10-320x240）的逐帧
 *         DXVA 图像参数与片控制原样输入：编码尺寸、位深、IRAP 标志、缓冲集合、
 *         片的复制计划（片表已首尾相接，计划不搬）、表面号表与库表面表；各块
 *         大小与数据文件的常数核对。
 *      2. HEVC 还没有在开发板上运行过，没有开发板的 DXVA 原文；按 SDK 把"未定、
 *         未指定"一类的取值逐个输入：CurrPic.bPicEntry 为 0xFF 与 0x7F（拒绝）；
 *         RefPicList[i].bPicEntry 为 0xFF 与 0x7F（跳过）；wBadSliceChopping
 *         0～3（1～3 拒绝）；片控制 0、1、2、600 与 601 项；BSNALunitDataLocation
 *         有空隙与重叠；ReservedBits1～7 与 StatusReportFeedbackNumber 取非 0
 *         （输出不变）；图像参数按范围扩展的大小交来（拒绝并标出范围扩展）。
 *      3. 尺寸边界：64×64、72×64、320×240、1280×720、1920×1080、3840×2160、
 *         8192×4352 与超上限一档；8 位与 10 位。
 *      4. "等 IRAP 帧"的状态迁移。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_hevc_state
 *    （仅 x64 host）。各块大小调 vcodec_hevc_layout、结束帧的组输入调
 *    vcodec_hevc_build，故链 idep_rkvcodec；-I 指向主仓库 driver/（契约头）。
 * 文档：VID-D11V-DEC
 */
#include <windows.h>

#include "VideoHevcState.h"

/* 真实输入：三段向量的逐帧 DXVA、码流、表面假地址、写表与库的出参（生成物，不改）。 */
#include "../../../rockchip/vcodec/vcodec_hevc_vectors_data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_vidhevc;
using d3d10umd_viddec::BufferItem;
using d3d10umd_viddec::FrameBuffers;
using d3d10umd_viddec::FrameBuffersInit;
using d3d10umd_viddec::SurfaceClearLuma;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 一段向量在数据文件里的位置（只取本单测要用的几项）。 */
struct Seg {
   const char     *name;
   uint32_t        frames;
   uint32_t        maxSlices;
   uint32_t        width;
   uint32_t        height;
   uint32_t        codedWidth;
   uint32_t        codedHeight;
   uint32_t        bitDepth;
   uint32_t        stride;
   uint32_t        heightAligned;
   uint32_t        rcbSize;
   uint32_t        colmvSize;
   uint32_t        privSize;
   uint32_t        surfaceCount;
   const uint32_t *lumaGpu;
   const uint32_t *colmvGpu;
   const uint32_t *streamBytes;
   const uint8_t (*pic)[sizeof(DXVA_PicParams_HEVC)];
   const uint32_t *qmPresent;
   const uint32_t *sliceCounts;
   const uint8_t  *slices;
   const uint32_t *outMissing;
};

#define SEG(p, n, f, s)                                                        \
   { n, f, s, p##_width, p##_height, p##_coded_width, p##_coded_height,       \
     p##_bit_depth, p##_stride, p##_height_aligned, p##_rcb_size,             \
     p##_colmv_size, p##_priv_size, p##_surface_count, p##_luma_gpu,          \
     p##_colmv_gpu, p##_stream_bytes, p##_pic, p##_qm_present,                \
     p##_slice_count, (const uint8_t *)p##_slices, p##_out_missing_refs }

static const Seg SEGS[] = {
   SEG(k_dump_hevc_main_320x240, "hevc-main-320x240", 8u, 1u),
   SEG(k_dump_hevc_main_1280x720, "hevc-main-1280x720", 8u, 2u),
   SEG(k_dump_hevc_main10_320x240, "hevc-main10-320x240", 6u, 1u),
};

static DXVA_PicParams_HEVC
SegPic(const Seg &s, uint32_t f)
{
   DXVA_PicParams_HEVC p;
   memcpy(&p, s.pic[f], sizeof(p));
   return p;
}

static uint32_t
SegSlices(const Seg &s, uint32_t f, DXVA_Slice_HEVC_Short *out)
{
   const uint32_t n = s.sliceCounts[f];
   memcpy(out, s.slices + (size_t)f * s.maxSlices * sizeof(DXVA_Slice_HEVC_Short),
          n * sizeof(DXVA_Slice_HEVC_Short));
   return n;
}

/* 一帧四类缓冲的记账：图像参数、量化矩阵（有时）、片控制、码流各一份。 */
static FrameBuffers
FrameOf(uint32_t picSize, uint32_t qmCount, uint32_t sliceBytes, uint32_t streamBytes)
{
   FrameBuffers f;
   FrameBuffersInit(f);
   f.count[0] = 1u; f.size[0] = picSize;
   f.count[1] = qmCount; f.size[1] = qmCount ? (uint32_t)sizeof(DXVA_Qmatrix_HEVC) : 0u;
   f.count[2] = 1u; f.size[2] = sliceBytes;
   f.count[3] = 1u; f.size[3] = streamBytes;
   return f;
}

/* ---- 1. 真实输入：编码尺寸、位深、IRAP、缓冲集合与复制计划 ---- */
static void
test_vectors_picture(void)
{
   for (const Seg &s : SEGS) {
      for (uint32_t f = 0; f < s.frames; ++f) {
         const DXVA_PicParams_HEVC pic = SegPic(s, f);
         const CodedSize sz = PictureCodedSize(pic);
         CHECK(sz.width == s.codedWidth && sz.height == s.codedHeight);
         CHECK(PictureBitDepth(pic) == s.bitDepth);
         if (f == 0u)
            CHECK(pic.IrapPicFlag == 1u && pic.IdrPicFlag == 1u);

         DXVA_Slice_HEVC_Short in[2], out[2];
         const uint32_t n = SegSlices(s, f, in);
         const FrameBuffers fb = FrameOf((uint32_t)sizeof(DXVA_PicParams_HEVC),
                                         s.qmPresent[f], n * 10u, s.streamBytes[f]);
         const HevcFrameBufferCheck c = CheckHevcFrameBuffers(fb, 600u);
         CHECK(c.check.status == d3d10umd_viddec::BUFFERSET_OK && c.check.sliceCount == n);

         /* 探针按 SDK 交来的片表从 0 起首尾相接：计划不搬，长度等于帧长。 */
         const SliceCopyPlan p = PlanSliceCopy(in, n, s.streamBytes[f], out);
         CHECK(p.status == SLICE_COPY_OK && !p.moved && p.bytes == s.streamBytes[f]);
         for (uint32_t i = 0; i < n; ++i)
            CHECK(memcmp(&in[i], &out[i], sizeof(in[i])) == 0);
      }
   }
   /* 1280×720 那一段每帧两片（多片的计划）。 */
   CHECK(SEGS[1].sliceCounts[0] == 2u);
}

/* ---- 2. 缓冲集合的拒绝 ---- */
static void
test_buffer_set(void)
{
   using namespace d3d10umd_viddec;
   const uint32_t pic = (uint32_t)sizeof(DXVA_PicParams_HEVC);
   HevcFrameBufferCheck c;

   c = CheckHevcFrameBuffers(FrameOf(pic, 0u, 10u, 100u), 1u);
   CHECK(c.check.status == BUFFERSET_OK && c.check.sliceCount == 1u);
   c = CheckHevcFrameBuffers(FrameOf(pic, 1u, 20u, 100u), 2u);
   CHECK(c.check.status == BUFFERSET_OK && c.check.sliceCount == 2u);
   c = CheckHevcFrameBuffers(FrameOf(pic, 1u, 6000u, 100u), 600u);
   CHECK(c.check.status == BUFFERSET_OK && c.check.sliceCount == 600u);

   /* 片控制 601 项：上限按 600 截（即使调用方给更大的上限）。 */
   c = CheckHevcFrameBuffers(FrameOf(pic, 0u, 6010u, 100u), 4096u);
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_COUNT && c.value == 6010u);
   /* 片控制 2 项而上限 1。 */
   c = CheckHevcFrameBuffers(FrameOf(pic, 0u, 20u, 100u), 1u);
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_COUNT);
   /* 片控制 0 字节与非整倍数。 */
   c = CheckHevcFrameBuffers(FrameOf(pic, 0u, 0u, 100u), 600u);
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_SIZE && c.value == 0u);
   c = CheckHevcFrameBuffers(FrameOf(pic, 0u, 15u, 100u), 600u);
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_SIZE && c.value == 15u);

   /* 范围扩展的图像参数：大小不符，并标出范围扩展。 */
   c = CheckHevcFrameBuffers(FrameOf((uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt), 0u,
                                     10u, 100u), 600u);
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_SIZE && c.rangeExt &&
         c.value == (uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt));
   c = CheckHevcFrameBuffers(FrameOf(pic - 2u, 0u, 10u, 100u), 600u);
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_SIZE && !c.rangeExt);
   CHECK((uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt) > pic);

   /* 量化矩阵大小不符、多于一份。 */
   FrameBuffers f = FrameOf(pic, 1u, 10u, 100u);
   f.size[1] = 224u; /* H.264 的量化矩阵 */
   c = CheckHevcFrameBuffers(f, 600u);
   CHECK(c.check.status == BUFFERSET_QUANT_MATRIX_SIZE && c.value == 224u);
   f = FrameOf(pic, 2u, 10u, 100u);
   c = CheckHevcFrameBuffers(f, 600u);
   CHECK(c.check.status == BUFFERSET_QUANT_MATRIX_MANY && c.value == 2u);

   /* 缺份数与码流为空。 */
   f = FrameOf(pic, 0u, 10u, 100u); f.count[0] = 0u;
   c = CheckHevcFrameBuffers(f, 600u);
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_MISSING && c.value == 0u);
   f = FrameOf(pic, 0u, 10u, 100u); f.count[2] = 2u;
   c = CheckHevcFrameBuffers(f, 600u);
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_MISSING && c.value == 2u);
   f = FrameOf(pic, 0u, 10u, 100u); f.count[3] = 0u;
   c = CheckHevcFrameBuffers(f, 600u);
   CHECK(c.check.status == BUFFERSET_BITSTREAM_MISSING && c.value == 0u);
   f = FrameOf(pic, 0u, 10u, 0u);
   c = CheckHevcFrameBuffers(f, 600u);
   CHECK(c.check.status == BUFFERSET_BITSTREAM_EMPTY);

   /* 其它类型（宏块控制、残差、去块、运动矢量、胶片颗粒、哈夫曼）拒绝。 */
   static const uint32_t others[] = { 0u, 2u, 3u, 4u, 8u, 9u, 10u };
   for (uint32_t t : others) {
      BufferItem items[4] = { { 1u, pic }, { 6u, 10u }, { 7u, 100u }, { t, 4u } };
      const BufferSetCheck bc = CheckBufferSet(items, 4u, HevcBufferSetRule(600u));
      CHECK(bc.status == BUFFERSET_TYPE_UNSUPPORTED && bc.offendingType == t);
   }

   /* 落点容量：图像参数按范围扩展收、量化矩阵 1000、片控制 10 × 上限。 */
   CHECK(HevcSubmitBufferCapacity(1u, 600u, 0u) ==
         (uint64_t)sizeof(DXVA_PicParams_HEVC_RangeExt));
   CHECK(HevcSubmitBufferCapacity(5u, 600u, 0u) == 1000u);
   CHECK(HevcSubmitBufferCapacity(6u, 600u, 0u) == 6000u);
   CHECK(HevcSubmitBufferCapacity(7u, 600u, 2097152u) == 2097152u);
   CHECK(HevcSubmitBufferCapacity(2u, 600u, 0u) == 0u);
}

/* ---- 3. 片的复制计划 ---- */
static DXVA_Slice_HEVC_Short
Sl(uint32_t loc, uint32_t bytes, uint16_t chop)
{
   DXVA_Slice_HEVC_Short s;
   s.BSNALunitDataLocation = loc;
   s.SliceBytesInBuffer = bytes;
   s.wBadSliceChopping = chop;
   return s;
}

static void
test_slice_copy(void)
{
   DXVA_Slice_HEVC_Short in[3], out[3];
   SliceCopyPlan p;

   /* 0 项、长度 0。 */
   p = PlanSliceCopy(in, 0u, 100u, out);
   CHECK(p.status == SLICE_COPY_EMPTY);
   in[0] = Sl(0u, 10u, 0u);
   p = PlanSliceCopy(in, 1u, 0u, out);
   CHECK(p.status == SLICE_COPY_EMPTY);

   /* wBadSliceChopping 1～3 拒绝，取值带出。 */
   for (uint16_t chop = 1u; chop <= 3u; ++chop) {
      in[0] = Sl(0u, 10u, chop);
      p = PlanSliceCopy(in, 1u, 100u, out);
      CHECK(p.status == SLICE_COPY_CHOP && p.value == chop && p.index == 0u);
   }

   /* 越出码流、字节数为 0。 */
   in[0] = Sl(95u, 10u, 0u);
   p = PlanSliceCopy(in, 1u, 100u, out);
   CHECK(p.status == SLICE_COPY_RANGE && p.value == 95u);
   in[0] = Sl(0u, 0u, 0u);
   p = PlanSliceCopy(in, 1u, 100u, out);
   CHECK(p.status == SLICE_COPY_RANGE);
   in[0] = Sl(0xFFFFFFF0u, 0x20u, 0u); /* 位置加字节数超过 32 位 */
   p = PlanSliceCopy(in, 1u, 100u, out);
   CHECK(p.status == SLICE_COPY_RANGE);

   /* 重叠与乱序。 */
   in[0] = Sl(0u, 20u, 0u);
   in[1] = Sl(10u, 20u, 0u);
   p = PlanSliceCopy(in, 2u, 100u, out);
   CHECK(p.status == SLICE_COPY_ORDER && p.index == 1u && p.value == 10u);
   in[0] = Sl(50u, 20u, 0u);
   in[1] = Sl(0u, 20u, 0u);
   p = PlanSliceCopy(in, 2u, 100u, out);
   CHECK(p.status == SLICE_COPY_ORDER && p.index == 1u);

   /* 首片之前与片间有空隙：前移首尾相接，并真的搬字节。 */
   uint8_t buf[64];
   memset(buf, 0xEE, sizeof(buf));
   const uint8_t a[6] = { 0, 0, 1, 0x26, 0x01, 0xA1 };
   const uint8_t b[5] = { 0, 0, 1, 0x02, 0xB2 };
   const uint8_t c[7] = { 0, 0, 0, 1, 0x02, 0xC3, 0xC4 };
   memcpy(buf + 4, a, sizeof(a));
   memcpy(buf + 16, b, sizeof(b));
   memcpy(buf + 21, c, sizeof(c)); /* 紧接着 b：这一片不搬距离只等于前面的空隙 */
   in[0] = Sl(4u, 6u, 0u);
   in[1] = Sl(16u, 5u, 0u);
   in[2] = Sl(21u, 7u, 0u);
   p = PlanSliceCopy(in, 3u, 40u, out);
   CHECK(p.status == SLICE_COPY_OK && p.moved && p.bytes == 18u);
   CHECK(out[0].BSNALunitDataLocation == 0u && out[0].SliceBytesInBuffer == 6u);
   CHECK(out[1].BSNALunitDataLocation == 6u && out[1].SliceBytesInBuffer == 5u);
   CHECK(out[2].BSNALunitDataLocation == 11u && out[2].SliceBytesInBuffer == 7u);
   ApplySliceCopy(buf, in, out, 3u);
   CHECK(memcmp(buf, a, 6) == 0 && memcmp(buf + 6, b, 5) == 0 &&
         memcmp(buf + 11, c, 7) == 0); /* 四字节起始码原样保留 */

   /* 原地计划（out 与 in 同一数组）。 */
   in[0] = Sl(8u, 4u, 0u);
   p = PlanSliceCopy(in, 1u, 12u, in);
   CHECK(p.status == SLICE_COPY_OK && p.moved && in[0].BSNALunitDataLocation == 0u);

   CHECK(strcmp(SliceCopyFieldText(SLICE_COPY_CHOP), "slice.wBadSliceChopping") == 0);
}

/* ---- 4. 表面号表到库表面表 ---- */
static OutputTarget
Tgt(uint32_t luma, uint32_t colmv)
{
   OutputTarget t;
   t.lumaGpu = luma;
   t.colmvGpu = colmv;
   t.stride = 512u;
   t.heightAligned = 256u;
   t.bitDepth = 8u;
   return t;
}

static void
test_surfaces(void)
{
   const Seg &s = SEGS[0];
   DXVA_PicParams_HEVC pic0 = SegPic(s, 0u); /* IDR，CurrPic 0 */
   DXVA_PicParams_HEVC pic1 = SegPic(s, 1u); /* P，CurrPic 1，参考 0 */
   SurfaceTable t;
   SurfaceTableInit(t);

   /* CurrPic 无效（0xFF 与 0x7F）：不记，组不出表。 */
   DXVA_PicParams_HEVC bad = pic0;
   bad.CurrPic.bPicEntry = 0xFFu;
   CHECK(RecordCurrentSurface(t, bad, Tgt(0x1000u, 0x2000u)).result ==
         SURFACE_RECORD_INVALID_CURRPIC);
   CHECK(!BuildLibrarySurfaces(t, bad).ok);
   bad.CurrPic.bPicEntry = 0x7Fu;
   CHECK(RecordCurrentSurface(t, bad, Tgt(0x1000u, 0x2000u)).result ==
         SURFACE_RECORD_INVALID_CURRPIC);
   CHECK(!BuildLibrarySurfaces(t, bad).ok && BuildLibrarySurfaces(t, bad).badIndex == 127u);

   /* 当前帧不在表里：拒绝，带出号。 */
   LibSurfaceBuild lb = BuildLibrarySurfaces(t, pic0);
   CHECK(!lb.ok && lb.badIndex == PicEntryIndex(pic0.CurrPic));

   const uint32_t c0 = PicEntryIndex(pic0.CurrPic);
   const uint32_t c1 = PicEntryIndex(pic1.CurrPic);
   CHECK(c0 != c1);
   CHECK(RecordCurrentSurface(t, pic0, Tgt(s.lumaGpu[c0], s.colmvGpu[c0])).result ==
         SURFACE_RECORD_OK);
   lb = BuildLibrarySurfaces(t, pic0);
   CHECK(lb.ok && lb.surfaces[c0].LumaGpu == s.lumaGpu[c0] &&
         lb.surfaces[c0].ColmvGpu == s.colmvGpu[c0] && lb.surfaces[c0].Stride == 512u &&
         lb.surfaces[c0].HeightAligned == 256u && lb.surfaces[c0].BitDepth == 8u);
   CHECK(lb.surfaces[c0].ColmvValid == 0u); /* 还没提交 */
   CHECK(lb.missingCount == 0u);            /* IDR 没有参考 */
   CHECK(SurfaceMarkCommitted(t, c0));
   CHECK(!SurfaceMarkCommitted(t, 100u));

   /* 第一个 P 帧：参考 c0 已提交、编码尺寸相同 → ColmvValid = 1。 */
   CHECK(RecordCurrentSurface(t, pic1, Tgt(s.lumaGpu[c1], s.colmvGpu[c1])).result ==
         SURFACE_RECORD_OK);
   lb = BuildLibrarySurfaces(t, pic1);
   CHECK(lb.ok && lb.surfaces[c0].ColmvValid == 1u && lb.missingCount == 0u);

   /* 保留位与反馈号取非 0：组表不变。 */
   DXVA_PicParams_HEVC rsv = pic1;
   rsv.ReservedBits1 = 1u; rsv.ReservedBits2 = 0xFFFFu; rsv.ReservedBits3 = 31u;
   rsv.ReservedBits4 = 0x1FFFu; rsv.ReservedBits5 = 0xFFu; rsv.ReservedBits6 = 0xFFFFu;
   rsv.ReservedBits7 = 0xFFFFu; rsv.StatusReportFeedbackNumber = 0xFFFFFFFFu;
   LibSurfaceBuild lr = BuildLibrarySurfaces(t, rsv);
   CHECK(lr.ok && memcmp(lr.surfaces, lb.surfaces, sizeof(lb.surfaces)) == 0);

   /* 编码尺寸变了：参考的 colmv 不能用。 */
   DXVA_PicParams_HEVC big = pic1;
   big.PicWidthInMinCbsY = (USHORT)(big.PicWidthInMinCbsY + 8u);
   lb = BuildLibrarySurfaces(t, big);
   CHECK(lb.ok && lb.surfaces[c0].ColmvValid == 0u);

   /* RefPicList 里有效而表里没有的号列出；0xFF 与 0x7F 跳过。 */
   DXVA_PicParams_HEVC miss = pic1;
   for (uint32_t i = 0; i < 15u; ++i)
      miss.RefPicList[i].bPicEntry = (i & 1u) ? 0x7Fu : 0xFFu;
   miss.RefPicList[3].bPicEntry = 40u;
   miss.RefPicList[5].bPicEntry = (UCHAR)(0x80u | 41u); /* 长期参考标志 */
   miss.RefPicList[6].bPicEntry = 40u;                   /* 重复的号只列一次 */
   miss.RefPicList[7].bPicEntry = (UCHAR)c0;              /* 表里有 */
   lb = BuildLibrarySurfaces(t, miss);
   CHECK(lb.ok && lb.missingCount == 2u && lb.missing[0] == 40u && lb.missing[1] == 41u);

   /* 同号换表面：覆盖，colmv 给 0 时沿用；按亮度清项。 */
   SurfaceRecord rr = RecordCurrentSurface(t, pic1, Tgt(0x7000u, 0u));
   CHECK(rr.replaced && t.entry[c1].surface.ColmvGpu == s.colmvGpu[c1]);
   uint32_t cleared[SURFACE_COUNT];
   CHECK(SurfaceClearLuma(t, 0x7000u, cleared) == 1u && cleared[0] == c1);
   CHECK(SurfaceFind(t, c1) == 0 && SurfaceFind(t, c0) != 0);
   CHECK(SurfaceClear(t, c0) && !SurfaceClear(t, c0));
}

/* ---- 5. 各块大小 ---- */
static void
test_block_sizes(void)
{
   /* 数据文件的三段：行缓冲按编码尺寸算，这里按 64 取整的样本尺寸算，不小于它；
    * colmv 取三种 CTB 中最大的，也不小于数据文件那一种 CTB 的值；私有表 45056。 */
   for (const Seg &s : SEGS) {
      const BlockSizesResult r = ComputeBlockSizes(s.width, s.height, s.bitDepth, 2097152u);
      CHECK(r.status == BLOCKS_OK);
      CHECK(r.sizes.rcbSize >= s.rcbSize && r.sizes.colmvSize >= s.colmvSize);
      CHECK(r.sizes.privSize == s.privSize && r.sizes.privSize == 45056u);
      CHECK(r.sizes.streamSize == 2097152u + 64u);
   }
   /* 320×240 按 64 取整是 320×256，与编码尺寸相同：行缓冲与数据文件逐值相同。 */
   CHECK(ComputeBlockSizes(320u, 240u, 8u, 2097152u).sizes.rcbSize == 35776u);

   static const uint32_t ok[][2] = {
      { 64u, 64u }, { 72u, 64u }, { 320u, 240u }, { 1280u, 720u },
      { 1920u, 1080u }, { 3840u, 2160u }, { 8192u, 4352u },
   };
   for (const auto &d : ok) {
      for (uint32_t bits = 8u; bits <= 10u; bits += 2u) {
         const BlockSizesResult r = ComputeBlockSizes(d[0], d[1], bits, 2097152u);
         CHECK(r.status == BLOCKS_OK && r.sizes.rcbSize != 0u && r.sizes.colmvSize != 0u);
      }
   }
   /* 1920×1080 的 colmv 不小于按 1920×1088、CTB 16 算的那一份。 */
   CHECK(ComputeBlockSizes(1920u, 1080u, 8u, 2097152u).sizes.colmvSize >=
         ComputeBlockSizes(1920u, 1088u, 8u, 2097152u).sizes.colmvSize);

   BlockSizesResult r = ComputeBlockSizes(8193u, 4352u, 8u, 2097152u);
   CHECK(r.status == BLOCKS_LAYOUT_REJECTED && r.layoutCode == VCODEC_HEVC_LAYOUT_REJ_SIZE_MAX &&
         strcmp(r.field, "width") == 0);
   r = ComputeBlockSizes(8192u, 4353u, 8u, 2097152u);
   CHECK(r.status == BLOCKS_LAYOUT_REJECTED && strcmp(r.field, "height") == 0);
   r = ComputeBlockSizes(63u, 64u, 8u, 2097152u); /* 取整到 64：库收 */
   CHECK(r.status == BLOCKS_OK);
   r = ComputeBlockSizes(320u, 240u, 12u, 2097152u);
   CHECK(r.status == BLOCKS_LAYOUT_REJECTED && r.layoutCode == VCODEC_HEVC_LAYOUT_REJ_BIT_DEPTH);

   /* 编码尺寸与解码器级块的界：三段向量的编码尺寸都放得进按样本尺寸建的解码器；
    * 比按 64 取整的界多一个最小 CB 的宽或高拒绝，并带出字段、取值与界。 */
   for (const Seg &s : SEGS) {
      for (uint32_t f = 0; f < s.frames; ++f) {
         DXVA_PicParams_HEVC pic = SegPic(s, f);
         CHECK(CheckCodedSize(pic, s.width, s.height).ok);
         const uint32_t log2min = (uint32_t)pic.log2_min_luma_coding_block_size_minus3 + 3u;
         const uint32_t w64 = AlignUp64(s.width), h64 = AlignUp64(s.height);
         pic.PicWidthInMinCbsY = (USHORT)((w64 >> log2min) + 1u);
         CodedSizeCheck c = CheckCodedSize(pic, s.width, s.height);
         CHECK(!c.ok && strcmp(c.field, "coded width") == 0 && c.limit == w64 &&
               c.value == ((w64 >> log2min) + 1u) << log2min);
         pic = SegPic(s, f);
         pic.PicHeightInMinCbsY = (USHORT)((h64 >> log2min) + 1u);
         c = CheckCodedSize(pic, s.width, s.height);
         CHECK(!c.ok && strcmp(c.field, "coded height") == 0 && c.limit == h64);
         pic = SegPic(s, f);
         pic.PicWidthInMinCbsY = (USHORT)(w64 >> log2min);
         pic.PicHeightInMinCbsY = (USHORT)(h64 >> log2min);
         CHECK(CheckCodedSize(pic, s.width, s.height).ok); /* 恰好等于界：收 */
      }
   }
   /* 1920×1080 的解码器收 1920×1088 的编码尺寸（CTB 64 时 SPS 的常见取值）。 */
   {
      DXVA_PicParams_HEVC pic = SegPic(SEGS[0], 0u);
      pic.log2_min_luma_coding_block_size_minus3 = 0u;
      pic.PicWidthInMinCbsY = 240u;
      pic.PicHeightInMinCbsY = 136u;
      CHECK(CheckCodedSize(pic, 1920u, 1080u).ok);
      pic.PicHeightInMinCbsY = 137u;
      CHECK(!CheckCodedSize(pic, 1920u, 1080u).ok);
   }
}

/* ---- 6. 等 IRAP 帧 ---- */
static void
test_irap_wait(void)
{
   const DXVA_PicParams_HEVC idr = SegPic(SEGS[0], 0u);
   const DXVA_PicParams_HEVC p = SegPic(SEGS[0], 1u);
   CHECK(idr.IrapPicFlag == 1u && p.IrapPicFlag == 0u);

   RecoveryWait w;
   RecoveryWaitInit(w);
   CHECK(AdmitFrame(w, p) == FRAME_ADMIT_OK);
   RecoveryWaitMarkFailed(w);
   CHECK(AdmitFrame(w, p) == FRAME_ADMIT_NOT_IRAP && w.waiting);
   CHECK(AdmitFrame(w, p) == FRAME_ADMIT_NOT_IRAP && w.waiting);
   CHECK(AdmitFrame(w, idr) == FRAME_ADMIT_RECOVER && !w.waiting);
   CHECK(AdmitFrame(w, p) == FRAME_ADMIT_OK);
   /* IrapPicFlag 与 IdrPicFlag、IntraPicFlag 的组合：只看 IrapPicFlag
    * （CRA 是 IRAP 而不是 IDR；只有帧内片的非 IRAP 帧不算恢复点）。 */
   DXVA_PicParams_HEVC cra = p;
   cra.IrapPicFlag = 1u; cra.IdrPicFlag = 0u; cra.IntraPicFlag = 1u;
   DXVA_PicParams_HEVC intra = p;
   intra.IrapPicFlag = 0u; intra.IdrPicFlag = 0u; intra.IntraPicFlag = 1u;
   RecoveryWaitMarkFailed(w);
   CHECK(AdmitFrame(w, intra) == FRAME_ADMIT_NOT_IRAP);
   CHECK(AdmitFrame(w, cra) == FRAME_ADMIT_RECOVER);

   /* CRA 恢复后的前导图像（MPP 出错处理分支的规则）。图像参数取向量的非 IRAP
    * 帧，只改 IRAP 两位与 POC：CRA 的 POC 是 16，随后按解码次序到来的 POC 12、
    * 8（前导图像）跳过，POC 20 结束这一段，之后 POC 14 照收。 */
   LeadingSkip l;
   LeadingSkipInit(l);
   CHECK(LeadingSkipAdmit(l, p, false) == LEADING_OK && !l.active);
   cra.CurrPicOrderCntVal = 16;
   CHECK(LeadingSkipAdmit(l, cra, true) == LEADING_OK && l.active && l.poc == 16);
   DXVA_PicParams_HEVC lead = p;
   lead.CurrPicOrderCntVal = 12;
   CHECK(LeadingSkipAdmit(l, lead, false) == LEADING_SKIP && l.skipped == 1u);
   lead.CurrPicOrderCntVal = 8;
   CHECK(LeadingSkipAdmit(l, lead, false) == LEADING_SKIP && l.skipped == 2u);
   DXVA_PicParams_HEVC trail = p;
   trail.CurrPicOrderCntVal = 20;
   CHECK(LeadingSkipAdmit(l, trail, false) == LEADING_OK && !l.active);
   lead.CurrPicOrderCntVal = 14;
   CHECK(LeadingSkipAdmit(l, lead, false) == LEADING_OK);

   /* IDR 作恢复帧：没有前导图像要跳过（向量第一帧是 IDR）。 */
   CHECK(idr.IdrPicFlag == 1u);
   CHECK(LeadingSkipAdmit(l, idr, true) == LEADING_OK && !l.active);
   CHECK(LeadingSkipAdmit(l, lead, false) == LEADING_OK);

   /* 跳过的一段里来了 IDR 或 POC 更大的 CRA：结束这一段，不跳过它。 */
   CHECK(LeadingSkipAdmit(l, cra, true) == LEADING_OK && l.active);
   DXVA_PicParams_HEVC idr2 = idr;
   idr2.CurrPicOrderCntVal = 0;
   CHECK(LeadingSkipAdmit(l, idr2, false) == LEADING_OK && !l.active);
   CHECK(LeadingSkipAdmit(l, cra, true) == LEADING_OK && l.active);
   DXVA_PicParams_HEVC cra2 = cra;
   cra2.CurrPicOrderCntVal = 32;
   CHECK(LeadingSkipAdmit(l, cra2, false) == LEADING_OK && !l.active);
}

/* ---- 7. 结束帧组出的库输入：三段向量逐帧重放，写表与数据文件逐字节相同 ---- */

/* 数据文件里本单测要的、按段取的其余几项（写表、私有表三段、出参与假地址）。 */
struct SegOut {
   uint32_t streamGpu;
   uint32_t privGpu;
   uint32_t rcbGpu;
   uint32_t streamSize;
   const uint32_t *streamOff;
   const uint8_t  *streamData;
   const uint8_t (*qm)[sizeof(DXVA_Qmatrix_HEVC)];
   const uint8_t (*table)[RKG_VID_SUB_PRIV_SIZE];
   const uint8_t (*spspps)[VCODEC_HEVC_PRIV_SPSPPS_SIZE];
   const uint8_t (*rps)[VCODEC_HEVC_PRIV_RPS_SIZE];
   const uint8_t (*scaling)[VCODEC_HEVC_SCL_SIZE];
   const uint32_t *outPpsId;
   const uint32_t *outStWritten;
};

#define SEGOUT(p)                                                              \
   { p##_stream_gpu, p##_priv_gpu, p##_rcb_gpu, p##_stream_size,               \
     p##_stream_off, p##_stream_data, p##_qm, p##_table, p##_spspps, p##_rps,  \
     p##_scaling, p##_out_pps_id, p##_out_st_written }

static const SegOut SEGOUTS[] = {
   SEGOUT(k_dump_hevc_main_320x240),
   SEGOUT(k_dump_hevc_main_1280x720),
   SEGOUT(k_dump_hevc_main10_320x240),
};

/* 一帧重放：码流按数据文件放进码流块（gap 非 0 时在首片之前与每片之后各插
 * gap 个 0xAA，片表跟着挪），调 PrepareHevcFrame 与 vcodec_hevc_build，与数据
 * 文件比。成功时把表写回并记已提交（与结束帧提交成功后的收尾相同）。 */
static void
replay_frame(const Seg &s, const SegOut &o, uint32_t f, uint32_t gap, RecoveryWait &wait,
             SurfaceTable &table, uint8_t *stream, uint8_t *priv, FramePrepare *prep)
{
   const DXVA_PicParams_HEVC pic = SegPic(s, f);
   DXVA_Qmatrix_HEVC qm;
   memcpy(&qm, o.qm[f], sizeof(qm));
   DXVA_Slice_HEVC_Short sl[2];
   const uint32_t n = SegSlices(s, f, sl);

   /* 码流：按片段放，片段之间插 gap 字节。 */
   const uint8_t *src = o.streamData + o.streamOff[f];
   memset(stream, 0, o.streamSize);
   uint32_t pos = gap;
   memset(stream, 0xAA, gap);
   for (uint32_t i = 0; i < n; ++i) {
      memcpy(stream + pos, src + sl[i].BSNALunitDataLocation, sl[i].SliceBytesInBuffer);
      sl[i].BSNALunitDataLocation = pos;
      pos += sl[i].SliceBytesInBuffer;
      memset(stream + pos, 0xAA, gap);
      pos += gap;
   }
   const uint32_t bytes = pos;

   const uint32_t cur = PicEntryIndex(pic.CurrPic);
   OutputTarget t;
   t.lumaGpu = s.lumaGpu[cur];
   t.colmvGpu = s.colmvGpu[cur];
   t.stride = s.stride;
   t.heightAligned = s.heightAligned;
   t.bitDepth = 0u;
   BuildResources r;
   r.streamCpu = stream;
   r.streamGpu = o.streamGpu;
   r.streamCapacity = o.streamSize;
   r.privCpu = priv;
   r.privGpu = o.privGpu;
   r.rcbGpu = o.rcbGpu;

   const FrameBuffers fb = FrameOf((uint32_t)sizeof(DXVA_PicParams_HEVC), s.qmPresent[f],
                                   n * 10u, bytes);
   const FramePrepareStatus ps =
      PrepareHevcFrame(wait, table, pic, s.qmPresent[f] ? &qm : 0, sl, fb, 600u, bytes, r,
                       t, s.bitDepth == 10u, prep);
   CHECK(ps == FRAME_PREPARE_OK);
   if (ps != FRAME_PREPARE_OK) {
      fprintf(stderr, "  %s frame %u: prepare %d field=%s value=%u\n", s.name, f,
              (int)ps, prep->field ? prep->field : "?", prep->value);
      return;
   }
   CHECK(prep->streamBytes == s.streamBytes[f] && prep->moved == (gap != 0u));
   CHECK(prep->bitDepth == s.bitDepth && prep->surfaceIndex == cur);
   CHECK(memcmp(stream, src, s.streamBytes[f]) == 0); /* 前移后与原码流相同 */

   RKG_VID_SUB_PRIV wt;
   VCODEC_HEVC_BUILD_OUT out;
   VCODEC_HEVC_ERROR err;
   memset(&wt, 0, sizeof(wt));
   memset(&out, 0, sizeof(out));
   memset(&err, 0, sizeof(err));
   const uint32_t ret = vcodec_hevc_build(&prep->in, &wt, &out, &err);
   CHECK(ret == VCODEC_HEVC_OK);
   if (ret != VCODEC_HEVC_OK) {
      fprintf(stderr, "  %s frame %u: build %u field=%s value=%u\n", s.name, f, ret,
              err.Field ? err.Field : "?", err.Value);
      return;
   }
   CHECK(memcmp(&wt, o.table[f], RKG_VID_SUB_PRIV_SIZE) == 0);
   CHECK(memcmp(priv + VCODEC_HEVC_PRIV_SPSPPS_OFFSET, o.spspps[f],
                VCODEC_HEVC_PRIV_SPSPPS_SIZE) == 0);
   CHECK(memcmp(priv + VCODEC_HEVC_PRIV_RPS_OFFSET, o.rps[f], VCODEC_HEVC_PRIV_RPS_SIZE) == 0);
   CHECK(memcmp(priv + VCODEC_HEVC_PRIV_SCALING_OFFSET, o.scaling[f],
                VCODEC_HEVC_SCL_SIZE) == 0);
   CHECK(out.PpsId == o.outPpsId[f] && out.StWritten == o.outStWritten[f] &&
         out.MissingRefs == s.outMissing[f] && out.SliceCount == n);

   table = prep->tableAfter;
   CHECK(SurfaceMarkCommitted(table, cur));
}

static void
test_vectors_build(void)
{
   FramePrepare *prep = (FramePrepare *)malloc(sizeof(FramePrepare));
   CHECK(prep != 0);
   if (!prep)
      return;
   for (uint32_t gap = 0u; gap <= 16u; gap += 16u) {
      for (uint32_t k = 0; k < 3u; ++k) {
         const Seg &s = SEGS[k];
         const SegOut &o = SEGOUTS[k];
         uint8_t *stream = (uint8_t *)malloc(o.streamSize + 64u);
         uint8_t *priv = (uint8_t *)malloc(s.privSize);
         CHECK(stream && priv && o.streamSize >= s.streamBytes[0] + 64u);
         if (!stream || !priv) {
            free(stream);
            free(priv);
            continue;
         }
         memset(priv, 0, s.privSize);
         CHECK(vcodec_hevc_priv_init(priv, s.privSize, 0) == VCODEC_HEVC_OK);
         SurfaceTable table;
         SurfaceTableInit(table);
         RecoveryWait wait;
         RecoveryWaitInit(wait);
         /* gap 只放得下数据文件的码流块：最多 3 片 × 16 字节，块比帧长大出 64 以上。 */
         for (uint32_t f = 0; f < s.frames; ++f) {
            if (gap != 0u && s.streamBytes[f] + gap * (s.sliceCounts[f] + 1u) > o.streamSize)
               continue;
            replay_frame(s, o, f, gap, wait, table, stream, priv, prep);
         }
         free(stream);
         free(priv);
      }
   }
   free(prep);
}

/* ---- 8. 结束帧组库输入的拒绝：表、等待状态与码流块都不动 ---- */
static void
test_prepare_reject(void)
{
   const Seg &s = SEGS[0];
   const SegOut &o = SEGOUTS[0];
   FramePrepare *prep = (FramePrepare *)malloc(sizeof(FramePrepare));
   uint8_t *stream = (uint8_t *)malloc(o.streamSize);
   uint8_t priv[16];
   CHECK(prep && stream);
   if (!prep || !stream) {
      free(prep);
      free(stream);
      return;
   }
   const DXVA_PicParams_HEVC idr = SegPic(s, 0u);
   const DXVA_PicParams_HEVC p1 = SegPic(s, 1u);
   DXVA_Slice_HEVC_Short sl[1];
   SegSlices(s, 1u, sl);
   memcpy(stream, o.streamData + o.streamOff[1], s.streamBytes[1]);
   BuildResources r = { stream, o.streamGpu, o.streamSize, priv, o.privGpu, o.rcbGpu };
   OutputTarget t = { s.lumaGpu[1], s.colmvGpu[1], s.stride, s.heightAligned, 0u };
   const FrameBuffers fb = FrameOf((uint32_t)sizeof(DXVA_PicParams_HEVC), 0u, 10u,
                                   s.streamBytes[1]);
   SurfaceTable table;
   SurfaceTableInit(table);
   RecoveryWait wait;
   RecoveryWaitInit(wait);

   /* 等 IRAP 帧中：P 帧拒绝，等待不变；表不变。 */
   RecoveryWaitMarkFailed(wait);
   CHECK(PrepareHevcFrame(wait, table, p1, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          false, prep) == FRAME_PREPARE_NOT_IRAP && wait.waiting &&
         strcmp(prep->field, "IrapPicFlag") == 0);
   CHECK(!table.entry[1].used);

   /* 等待中 IRAP 帧在后续步骤失败（CurrPic 无效）：等待恢复成置位。 */
   DXVA_PicParams_HEVC bad = idr;
   bad.CurrPic.bPicEntry = 0xFFu;
   CHECK(PrepareHevcFrame(wait, table, bad, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          false, prep) == FRAME_PREPARE_SURFACE && wait.waiting);
   bad.CurrPic.bPicEntry = 0x7Fu;
   CHECK(PrepareHevcFrame(wait, table, bad, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          false, prep) == FRAME_PREPARE_SURFACE && wait.waiting);
   /* 等待中 IRAP 帧通过：恢复帧，等待清除。 */
   CHECK(PrepareHevcFrame(wait, table, idr, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          false, prep) == FRAME_PREPARE_OK && prep->recovered && !wait.waiting);

   /* 10 位码流而输出是 NV12：拒绝。 */
   const DXVA_PicParams_HEVC ten = SegPic(SEGS[2], 0u);
   CHECK(PrepareHevcFrame(wait, table, ten, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          false, prep) == FRAME_PREPARE_BIT_DEPTH && prep->value == 2u);
   CHECK(PrepareHevcFrame(wait, table, ten, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          true, prep) == FRAME_PREPARE_OK && prep->bitDepth == 10u);

   /* wBadSliceChopping 1～3 与片越出码流：拒绝，码流块不动。 */
   for (uint16_t chop = 1u; chop <= 3u; ++chop) {
      DXVA_Slice_HEVC_Short c = sl[0];
      c.wBadSliceChopping = chop;
      CHECK(PrepareHevcFrame(wait, table, p1, 0, &c, fb, 600u, s.streamBytes[1], r, t,
                             false, prep) == FRAME_PREPARE_SLICES && prep->value == chop);
   }
   DXVA_Slice_HEVC_Short shifted = sl[0];
   shifted.BSNALunitDataLocation = 4u;
   CHECK(PrepareHevcFrame(wait, table, p1, 0, &shifted, fb, 600u, s.streamBytes[1], r, t,
                          false, prep) == FRAME_PREPARE_SLICES);
   CHECK(memcmp(stream, o.streamData + o.streamOff[1], s.streamBytes[1]) == 0);

   /* 码流大于码流块、缓冲集合不通过、空指针。 */
   CHECK(PrepareHevcFrame(wait, table, p1, 0, sl, fb, 600u, o.streamSize + 1u, r, t,
                          false, prep) == FRAME_PREPARE_STREAM);
   FrameBuffers rx = FrameOf((uint32_t)sizeof(DXVA_PicParams_HEVC_RangeExt), 0u, 10u, 100u);
   CHECK(PrepareHevcFrame(wait, table, p1, 0, sl, rx, 600u, 100u, r, t, false, prep) ==
         FRAME_PREPARE_BUFFERS && prep->rangeExt);
   BuildResources nr = r;
   nr.privCpu = 0;
   CHECK(PrepareHevcFrame(wait, table, p1, 0, sl, fb, 600u, s.streamBytes[1], nr, t,
                          false, prep) == FRAME_PREPARE_ARGUMENT);
   CHECK(PrepareHevcFrame(wait, table, p1, 0, sl, fb, 600u, s.streamBytes[1], r, t,
                          false, 0) == FRAME_PREPARE_ARGUMENT);
   CHECK(!table.entry[0].used && !table.entry[1].used); /* 调用方的表一直没动 */
   free(prep);
   free(stream);
}

int
main(void)
{
   test_vectors_picture();
   test_buffer_set();
   test_slice_copy();
   test_surfaces();
   test_block_sizes();
   test_irap_wait();
   test_vectors_build();
   test_prepare_reject();

   if (g_failures != 0) {
      fprintf(stderr, "FAILED: %d\n", g_failures);
      return 1;
   }
   printf("d3d10umd_video_hevc_state: all checks passed\n");
   return 0;
}
