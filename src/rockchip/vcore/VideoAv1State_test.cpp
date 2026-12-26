/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoAv1State_test.cpp --
 *    VideoAv1State.h 纯逻辑的 PC 单测，逐值核对：
 *      1. 缓冲集合：图像参数、tile 控制、码流的份数与大小，量化矩阵与 tile 项数
 *         越界的拒绝，以及真实码流每一帧（图像参数 912 字节、tile 数 × 16 字节）
 *         都通过、tile 数原样带出。
 *      2. 帧的取舍：8 位的五段全部帧通过；10 位的两段全部帧按"10 位输出未就绪"
 *         拒绝；CurrPicTextureIndex 0xFF 与 128 拒绝。
 *      3. 等关键帧：真实码流第一帧（关键帧）恢复、之后的帧间帧在等待中拒绝；
 *         intra-only 帧不算恢复点；恢复时表面表全部作废。
 *      4. CDF 的源：按真实码流逐帧推进一张表面表（提交过的纹理号置 Valid），每帧
 *         算出的源纹理号与寄存器库的出参（PrimaryRefTexture、DefaultCdf）逐帧相同；
 *         primary_ref_frame 与槽号的未定取值（7、8、0xFF）按默认表。
 *      5. 在途作业：没有、已完成、未完成、栅栏饱和四种情形。
 *      6. 布局入参：tile 列数上限与真实码流的 tile 列数；NV12 解码表面的行距与
 *         对齐高度（真实码流的八种尺寸）与五种拒绝。
 *      7. 结束帧的组库输入（PrepareAv1Build）：真实码流的每一帧用数据文件的假地址
 *         组一遍，与 D3D11 一侧由同一组数据组出的 VCODEC_AV1_BUILD_IN 逐字节相同
 *         （8 位与 10 位、关键帧与帧间帧、胶片颗粒各段都在内），写表清零后交给
 *         Priv；tile 数按 tile 表原样带出（1 项、3 项与 128 项）。
 *
 *    真实输入（
 *    vcodec_av1_vectors_data.h（libaom 的八段测试码流，由 vdecprobe -dump -c 生成）
 *    逐帧的 DXVA_PicParams_AV1、tile 数与库的出参。运行时还没有调过 AV1 的视频入口，
 *    没有开发板的参数原文；DXVA 的未定取值按 SDK 逐个输入。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_av1_state（仅 x64 host）。
 *    只用本头的内联函数，不调寄存器库的函数，测试程序不编库的源码。
 * 文档：VID-D11V-DEC
 */

#include <windows.h>

#include "VideoAv1State.h"
#include "VideoFormatLayout.h"
#include "vcodec_av1_vectors_data.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidav1;

static int g_failures;
static int g_checks;

#define CHECK(cond) \
   do { \
      ++g_checks; \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 一段真实码流：数据头里按段名前缀的几组数组。地址取数据文件的假地址：内部参考
 * 表面的三个地址按纹理号（与 D3D11 一侧由布局算出的同一组值）、码流块、解码器级
 * 块、两张 CDF 表与每个纹理号的输出目标。 */
struct Seg {
   const char *name;
   uint32_t width, height, bitDepth, tileCols, items;
   uint32_t surfaceCount;
   uint32_t streamGpu, decGpu, cdfInGpu, cdfOutGpu, streamSize, stride, heightAligned;
   const uint32_t *submit;
   const uint32_t *surface;
   const uint32_t *lumaGpu;
   const uint32_t *chromaGpu;
   const uint32_t *mvGpu;
   const uint32_t *outputGpu;
   const uint8_t (*pic)[sizeof(DXVA_PicParams_AV1)];
   const uint32_t *tileCount;
   const uint8_t *tiles;      /* 按提交帧排的 tile 表，每帧 tilesStride 字节 */
   uint32_t tilesStride;
   const uint8_t *streamData;
   const uint32_t *streamOff;
   const uint32_t *streamBytes;
   const uint32_t *outPrimaryRef;
   const uint32_t *outDefaultCdf;
};

#define SEG(n) { #n, k_dump_##n##_width, k_dump_##n##_height, k_dump_##n##_bit_depth, \
                 k_dump_##n##_tile_cols, k_dump_##n##_item_count, \
                 k_dump_##n##_surface_count, k_dump_##n##_stream_gpu, \
                 k_dump_##n##_dec_gpu, k_dump_##n##_cdf_in_gpu, \
                 k_dump_##n##_cdf_out_gpu, k_dump_##n##_stream_size, \
                 k_dump_##n##_stride, k_dump_##n##_height_aligned, \
                 k_dump_##n##_submit, k_dump_##n##_surface, k_dump_##n##_luma_gpu, \
                 k_dump_##n##_chroma_gpu, k_dump_##n##_mv_gpu, \
                 k_dump_##n##_output_gpu, k_dump_##n##_pic, k_dump_##n##_tile_count, \
                 (const uint8_t *)k_dump_##n##_tiles, \
                 (uint32_t)sizeof k_dump_##n##_tiles[0], \
                 k_dump_##n##_stream_data, k_dump_##n##_stream_off, \
                 k_dump_##n##_stream_bytes, k_dump_##n##_out_primary_ref, \
                 k_dump_##n##_out_default_cdf }

static const Seg SEGS[] = {
   SEG(av1_1_b8_01_size_66x66),
   SEG(av1_1_b8_01_size_196x196),
   SEG(av1_1_b8_04_cdfupdate),
   SEG(av1_1_b8_06_mfmv),
   SEG(av1_1_b8_23_film_grain_50),
   SEG(av1_1_b10_00_quantizer_40),
   SEG(av1_1_b10_23_film_grain_50),
   SEG(av1_1_b8_16_intra_only_intrabc_extreme_dv),
};

static DXVA_PicParams_AV1
PicOf(const Seg &s, uint32_t i)
{
   DXVA_PicParams_AV1 p;
   memcpy(&p, s.pic[i], sizeof p);
   return p;
}

/* 一段里提交的帧数：pic、tile_count 与库的出参按提交帧排（show_existing_frame
 * 的项不提交，不占一行），submit 与 surface 按每一项排。 */
static uint32_t
Frames(const Seg &s)
{
   uint32_t n = 0;
   for (uint32_t i = 0; i < s.items; ++i)
      n += s.submit[i] ? 1u : 0u;
   return n;
}

static d3d10umd_viddec::FrameBuffers
Totals(uint32_t pp, uint32_t ppSize, uint32_t qm, uint32_t tc, uint32_t tcSize,
       uint32_t bs, uint32_t bsSize)
{
   /* 先整体清零：记账的类别比这里填的四类多（霍夫曼表），未填的类别必须是 0 份，
    * 否则复核按栈上的残值判。 */
   d3d10umd_viddec::FrameBuffers t;
   d3d10umd_viddec::FrameBuffersInit(t);
   t.count[0] = pp; t.size[0] = ppSize;
   t.count[1] = qm; t.size[1] = qm ? 224u : 0u;
   t.count[2] = tc; t.size[2] = tcSize;
   t.count[3] = bs; t.size[3] = bsSize;
   return t;
}

/* ---- 1. 缓冲集合（各格式共用的 CheckFrameBuffersFor，AV1 的规则） ---- */
static void
test_buffers(void)
{
   using namespace d3d10umd_viddec;
   const uint32_t PP = (uint32_t)sizeof(DXVA_PicParams_AV1);
   const uint32_t T = (uint32_t)sizeof(DXVA_Tile_AV1);
   CHECK(PP == 912u && T == 16u);
   const BufferSetRule r = Av1BufferSetRule();
   CHECK(r.picSize == 912u && r.qmSize == 0u && r.sliceUnit == 16u && r.sliceMax == 128u);

   FrameBufferCheck c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T, 1, 340));
   CHECK(c.check.status == BUFFERSET_OK && c.check.sliceCount == 1u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T * 128u, 1, 1));
   CHECK(c.check.status == BUFFERSET_OK && c.check.sliceCount == 128u);

   c = CheckAv1FrameBuffers(Totals(0, 0, 0, 1, T, 1, 340));
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_MISSING && c.value == 0u);
   c = CheckAv1FrameBuffers(Totals(2, PP, 0, 1, T, 1, 340));
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_MISSING && c.value == 2u);
   CHECK(strcmp(BufferSetFieldText(c.check.status), "pictureParameters.count") == 0);
   c = CheckAv1FrameBuffers(Totals(1, PP - 1u, 0, 1, T, 1, 340));
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_SIZE && c.value == PP - 1u);
   c = CheckAv1FrameBuffers(Totals(1, 1040u, 0, 1, T, 1, 340)); /* H.264 的图像参数 */
   CHECK(c.check.status == BUFFERSET_PIC_PARAMS_SIZE && c.value == 1040u);
   /* 量化矩阵：AV1 没有这一类，取值写类型值 5。 */
   c = CheckAv1FrameBuffers(Totals(1, PP, 1, 1, T, 1, 340));
   CHECK(c.check.status == BUFFERSET_QUANT_MATRIX && c.value == 5u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 0, 0, 1, 340));
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_MISSING && c.value == 0u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 2, T, 1, 340));
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_MISSING && c.value == 2u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, 10u, 1, 340)); /* VP9 的片控制大小 */
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_SIZE && c.value == 10u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T * 129u, 1, 340));
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_COUNT && c.value == T * 129u);
   /* 份数为 1 而大小为 0：按大小拒绝。 */
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, 0u, 1, 340));
   CHECK(c.check.status == BUFFERSET_SLICE_CONTROL_SIZE && c.value == 0u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T, 0, 0));
   CHECK(c.check.status == BUFFERSET_BITSTREAM_MISSING && c.value == 0u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T, 2, 340));
   CHECK(c.check.status == BUFFERSET_BITSTREAM_MISSING && c.value == 2u);
   c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T, 1, 0));
   CHECK(c.check.status == BUFFERSET_BITSTREAM_EMPTY);

   /* 真实码流：每个提交帧按 DXVA 的大小交三类缓冲，全部通过，tile 数原样带出。 */
   for (size_t s = 0; s < sizeof SEGS / sizeof SEGS[0]; ++s) {
      for (uint32_t k = 0; k < Frames(SEGS[s]); ++k) {
         c = CheckAv1FrameBuffers(Totals(1, PP, 0, 1, T * SEGS[s].tileCount[k], 1, 1));
         CHECK(c.check.status == BUFFERSET_OK && c.check.sliceCount == SEGS[s].tileCount[k]);
      }
   }
}

/* ---- 2. 帧的取舍 ---- */
static void
test_frame_check(void)
{
   /* 向量的每一帧：按位深选的输出格式（8 位 NV12、10 位 P010）收；换成另一种
    * 输出格式拒绝，字段写 bitdepth、取值写码流的位深。 */
   uint32_t eight = 0, ten = 0;
   for (size_t s = 0; s < sizeof SEGS / sizeof SEGS[0]; ++s) {
      for (uint32_t k = 0; k < Frames(SEGS[s]); ++k) {
         const DXVA_PicParams_AV1 p = PicOf(SEGS[s], k);
         const bool is10 = SEGS[s].bitDepth == 10u;
         const uint32_t right = is10 ? (uint32_t)DXGI_P010 : (uint32_t)DXGI_NV12;
         const uint32_t wrong = is10 ? (uint32_t)DXGI_NV12 : (uint32_t)DXGI_P010;
         CHECK(CheckFrame(p, right).status == FRAME_OK);
         const FrameCheck fc = CheckFrame(p, wrong);
         CHECK(fc.status == FRAME_BIT_DEPTH && fc.value == SEGS[s].bitDepth &&
               strcmp(fc.field, "bitdepth") == 0);
         if (is10)
            ++ten;
         else
            ++eight;
      }
   }
   CHECK(eight > 0u && ten > 0u);

   DXVA_PicParams_AV1 p = PicOf(SEGS[2], 0);
   p.CurrPicTextureIndex = 0xFF;
   FrameCheck fc = CheckFrame(p, DXGI_NV12);
   CHECK(fc.status == FRAME_CUR_PIC && fc.value == 0xFFu);
   p.CurrPicTextureIndex = 128;
   CHECK(CheckFrame(p, DXGI_NV12).status == FRAME_CUR_PIC);
   p.CurrPicTextureIndex = 127;
   CHECK(CheckFrame(p, DXGI_NV12).status == FRAME_OK);
   p.bitdepth = 12;
   CHECK(CheckFrame(p, DXGI_NV12).status == FRAME_BIT_DEPTH);
   CHECK(CheckFrame(p, DXGI_P010).status == FRAME_BIT_DEPTH);
   p.bitdepth = 0;
   CHECK(CheckFrame(p, DXGI_NV12).status == FRAME_BIT_DEPTH);
   /* 输出格式不是 NV12 或 P010（YUY2 = 107）时一律拒绝。 */
   p.bitdepth = 8;
   CHECK(CheckFrame(p, 107u).status == FRAME_BIT_DEPTH);
   CHECK(BitDepthForOutput(DXGI_NV12) == 8u && BitDepthForOutput(DXGI_P010) == 10u &&
         BitDepthForOutput(107u) == 0u);
   CHECK(PpFormatForOutput(DXGI_NV12) == VCODEC_AV1_PP_FORMAT_NV12 &&
         PpFormatForOutput(DXGI_P010) == VCODEC_AV1_PP_FORMAT_P010);
}

/* ---- 3. 等关键帧 ---- */
static void
test_keyframe_wait(void)
{
   RecoveryWait w;
   RecoveryWaitInit(w);
   const DXVA_PicParams_AV1 key = PicOf(SEGS[3], 0);   /* mfmv 第一帧：关键帧 */
   const DXVA_PicParams_AV1 inter = PicOf(SEGS[3], 1); /* mfmv 第二帧：帧间帧 */
   CHECK(key.format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY);
   CHECK(inter.format.frame_type == VCODEC_AV1_FRAME_TYPE_INTER);

   CHECK(AdmitFrame(w, inter) == ADMIT_OK);
   RecoveryWaitMarkFailed(w);
   CHECK(AdmitFrame(w, inter) == ADMIT_NOT_KEYFRAME);
   CHECK(w.waiting);
   CHECK(AdmitFrame(w, key) == ADMIT_KEYFRAME_RECOVER);
   CHECK(!w.waiting);
   CHECK(AdmitFrame(w, inter) == ADMIT_OK);

   /* intra-only（2）与 switch（3）帧不刷新全部参考槽，不算恢复点。 */
   DXVA_PicParams_AV1 p = inter;
   RecoveryWaitMarkFailed(w);
   p.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
   CHECK(AdmitFrame(w, p) == ADMIT_NOT_KEYFRAME);
   p.format.frame_type = VCODEC_AV1_FRAME_TYPE_SWITCH;
   CHECK(AdmitFrame(w, p) == ADMIT_NOT_KEYFRAME);
   /* intrabc 段的两帧都是带帧内块复制的关键帧：是恢复点。 */
   const DXVA_PicParams_AV1 ibc = PicOf(SEGS[7], 1);
   CHECK(ibc.format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY && ibc.coding.intrabc == 1u);
   CHECK(AdmitFrame(w, ibc) == ADMIT_KEYFRAME_RECOVER);
   RecoveryWaitMarkFailed(w);
   /* 不显示的关键帧同样刷新全部槽，是恢复点。 */
   p = key;
   p.format.show_frame = 0;
   CHECK(AdmitFrame(w, p) == ADMIT_KEYFRAME_RECOVER);

   static VCODEC_AV1_SURFACE surf[SURFACE_COUNT];
   for (uint32_t i = 0; i < (uint32_t)SURFACE_COUNT; ++i) {
      surf[i].Valid = 1u;
      surf[i].LumaAddr = 0x1000u + i;
   }
   InvalidateSurfaces(surf);
   bool allClear = true;
   for (uint32_t i = 0; i < (uint32_t)SURFACE_COUNT; ++i)
      allClear = allClear && surf[i].Valid == 0u && surf[i].LumaAddr == 0x1000u + i;
   CHECK(allClear);
}

/* ---- 4. CDF 的源：真实码流逐帧与库的出参相同 ---- */
static void
test_cdf_source(void)
{
   uint32_t frames = 0, fromRef = 0;
   static VCODEC_AV1_SURFACE surf[SURFACE_COUNT];
   for (size_t s = 0; s < sizeof SEGS / sizeof SEGS[0]; ++s) {
      memset(surf, 0, sizeof surf);
      for (uint32_t k = 0; k < Frames(SEGS[s]); ++k) {
         const DXVA_PicParams_AV1 p = PicOf(SEGS[s], k);
         const uint32_t tex = vcodec_av1_primary_ref_texture(&p, surf);
         const uint32_t want = SEGS[s].outPrimaryRef[k];
         CHECK(tex == want);
         CHECK((tex == (uint32_t)INVALID_TEXTURE) == (SEGS[s].outDefaultCdf[k] != 0u));
         if (tex != (uint32_t)INVALID_TEXTURE)
            ++fromRef;
         ++frames;
         /* 提交成功之后当前帧的纹理号有效（vcodec_av1_surface_commit 置 Valid）。 */
         surf[p.CurrPicTextureIndex].Valid = 1u;
      }
   }
   CHECK(frames >= 30u);
   CHECK(fromRef > 0u); /* 有帧间帧从 primary ref 取 CDF */

   /* 未定取值：primary_ref_frame 为 7 与越界、槽号 8 与 0xFF、纹理号 0xFF、表面无效。 */
   DXVA_PicParams_AV1 p = PicOf(SEGS[3], 1);
   memset(surf, 0, sizeof surf);
   for (uint32_t i = 0; i < 8u; ++i) {
      p.RefFrameMapTextureIndex[i] = (UCHAR)i;
      surf[i].Valid = 1u;
   }
   p.primary_ref_frame = 0;
   p.frame_refs[0].Index = 3;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == 3u);
   p.primary_ref_frame = 7;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == (uint32_t)INVALID_TEXTURE);
   p.primary_ref_frame = 0xFF;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == (uint32_t)INVALID_TEXTURE);
   p.primary_ref_frame = 0;
   p.frame_refs[0].Index = 8;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == (uint32_t)INVALID_TEXTURE);
   p.frame_refs[0].Index = 0xFF;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == (uint32_t)INVALID_TEXTURE);
   p.frame_refs[0].Index = 3;
   p.RefFrameMapTextureIndex[3] = 0xFF;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == (uint32_t)INVALID_TEXTURE);
   p.RefFrameMapTextureIndex[3] = 127;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == (uint32_t)INVALID_TEXTURE); /* 127 号无效 */
   surf[127].Valid = 1u;
   CHECK(vcodec_av1_primary_ref_texture(&p, surf) == 127u);
}

/* ---- 5. 在途作业 ---- */
static void
test_pending(void)
{
   PendingJob j;
   PendingInit(j);
   CHECK(!j.active && j.texture == (uint32_t)INVALID_TEXTURE);
   CHECK(PendingNext(j, 0u) == PENDING_NONE);
   CHECK(PendingNext(j, UINT64_MAX) == PENDING_NONE);
   j.active = true;
   j.fence = 5u;
   j.texture = 2u;
   CHECK(PendingNext(j, 4u) == PENDING_WAIT);
   CHECK(PendingNext(j, 5u) == PENDING_READY);
   CHECK(PendingNext(j, 6u) == PENDING_READY);
   CHECK(PendingNext(j, 0u) == PENDING_WAIT);
   CHECK(PendingNext(j, UINT64_MAX) == PENDING_DEVICE_LOST);
}

/* ---- 6. 布局入参 ---- */
static void
test_layout_inputs(void)
{
   CHECK(MaxTileCols(64) == 1u);
   CHECK(MaxTileCols(65) == 2u);
   CHECK(MaxTileCols(352) == 6u);
   CHECK(MaxTileCols(1920) == 30u);
   CHECK(MaxTileCols(4096) == 64u);
   CHECK(MaxTileCols(8192) == 64u);
   CHECK(MaxTileCols(0) == 1u);

   for (size_t s = 0; s < sizeof SEGS / sizeof SEGS[0]; ++s) {
      const Seg &g = SEGS[s];
      CHECK(MaxTileCols(g.width) >= g.tileCols);
      /* 解码器的 NV12 表面：行距 align(宽, 256)、对齐高度 align(高, 64)。 */
      const uint64_t pitch = ((uint64_t)g.width + 255u) & ~255ull;
      const uint32_t ah = (g.height + 63u) & ~63u;
      /* 建解码器取的是输出纹理的布局（VideoFormatLayout.h 的 vfmtComputeLayout，带
       * BIND_DECODER），与上面两式同值。 */
      struct VfmtLayout nv12, p010;
      vfmtComputeLayout(vfmtGetInfo(103u), g.width, g.height, 1, 1, &nv12);
      vfmtComputeLayout(vfmtGetInfo(104u), g.width, g.height, 1, 1, &p010);
      CHECK(nv12.row_pitch == pitch && nv12.aligned_height == ah);
      CHECK(p010.row_pitch == (((uint64_t)g.width * 2u + 255u) & ~255ull) &&
            p010.aligned_height == ah);
      const OutputLayout o = OutputLayoutFor(103u, pitch, ah, g.width, g.height);
      CHECK(o.status == OUTPUT_OK && o.stride == (uint32_t)pitch && o.heightAligned == ah &&
            o.ppFormat == VCODEC_AV1_PP_FORMAT_NV12);
      /* 解码器的 P010 表面：两个 P010 平面的行距 align(宽 × 2, 256)，对齐高度同上
       * （后处理器直接写这两个平面，紧凑区不用）。 */
      const uint64_t pitch10 = ((uint64_t)g.width * 2u + 255u) & ~255ull;
      const OutputLayout o10 = OutputLayoutFor(104u, pitch10, ah, g.width, g.height);
      CHECK(o10.status == OUTPUT_OK && o10.stride == (uint32_t)pitch10 &&
            o10.ppFormat == VCODEC_AV1_PP_FORMAT_P010);
   }

   /* 640×360 的 10 位段：P010 行距 1280 收；只有 NV12 的 768 不够宽 × 2，拒绝。 */
   OutputLayout o = OutputLayoutFor(104u, 1280u, 384u, 640u, 360u);
   CHECK(o.status == OUTPUT_OK && o.stride == 1280u && o.heightAligned == 384u);
   o = OutputLayoutFor(104u, 768u, 384u, 640u, 360u);
   CHECK(o.status == OUTPUT_STRIDE_SMALL && o.value == 768u);
   o = OutputLayoutFor(107u, 1280u, 384u, 640u, 360u); /* YUY2 */
   CHECK(o.status == OUTPUT_FORMAT && o.value == 107u);
   o = OutputLayoutFor(103u, 0u, 384u, 640u, 360u);
   CHECK(o.status == OUTPUT_STRIDE);
   o = OutputLayoutFor(103u, 776u, 384u, 640u, 360u);
   CHECK(o.status == OUTPUT_STRIDE && o.value == 776u);
   o = OutputLayoutFor(103u, 0x100000000ull, 384u, 640u, 360u);
   CHECK(o.status == OUTPUT_STRIDE);
   o = OutputLayoutFor(103u, 512u, 384u, 640u, 360u);
   CHECK(o.status == OUTPUT_STRIDE_SMALL);
   o = OutputLayoutFor(103u, 768u, 380u, 640u, 360u);
   CHECK(o.status == OUTPUT_HEIGHT_ALIGN && o.value == 380u);
   o = OutputLayoutFor(103u, 768u, 360u, 640u, 361u);
   CHECK(o.status == OUTPUT_HEIGHT_SMALL);
   o = OutputLayoutFor(103u, 768u, 368u, 640u, 361u);
   CHECK(o.status == OUTPUT_OK && o.heightAligned == 368u);
}

/* ---- 7. 结束帧的组库输入 ---- */

/* 一帧的期望输入：每一项由数据文件的常数与调用方给的指针填，与 D3D11 一侧交给
 * PrepareAv1Build 的同一组值。 */
static VCODEC_AV1_BUILD_IN
WantBuild(const Seg &g, uint32_t k, const DXVA_PicParams_AV1 *pic,
          const DXVA_Tile_AV1 *tiles, uint32_t tileCount,
          const VCODEC_AV1_SURFACE *surfaces, const BuildResources &r,
          RKG_VID_SUB_PRIV *table)
{
   VCODEC_AV1_BUILD_IN w;
   memset(&w, 0, sizeof w);
   w.Pp = pic;
   w.Tiles = tiles;
   w.TileCount = tileCount;
   w.StreamGpu = g.streamGpu;
   w.StreamCpu = r.streamCpu;
   w.StreamLength = g.streamBytes[k];
   w.StreamCapacity = g.streamSize;
   w.Surfaces = surfaces;
   w.OutputAddr = g.outputGpu[pic->CurrPicTextureIndex];
   w.OutputStride = g.stride;
   w.OutputHeightAligned = g.heightAligned;
   w.OutputFormat = g.bitDepth == 10u ? VCODEC_AV1_PP_FORMAT_P010
                                      : VCODEC_AV1_PP_FORMAT_NV12;
   w.DecGpu = g.decGpu;
   w.DecCpu = r.decCpu;
   w.CdfInGpu = g.cdfInGpu;
   w.CdfOutGpu = g.cdfOutGpu;
   w.Priv = table;
   w.ResvStart = 0u;
   w.ResvSize = 0u;
   w.TimeoutThreshold = 0u;
   return w;
}

/* 一段的表面表：十项三个地址与 CDF 副本指针，地址取数据文件（D3D11 一侧由布局算出
 * 的同一组值），初始都没有提交过。 */
static void
BuildSurfaces(const Seg &g, VCODEC_AV1_SURFACE *surfaces,
              uint8_t cdf[][VCODEC_AV1_CDF_COPY_SIZE])
{
   memset(surfaces, 0, sizeof(VCODEC_AV1_SURFACE) * SURFACE_COUNT);
   for (uint32_t i = 0; i < g.surfaceCount; ++i) {
      surfaces[i].LumaAddr = g.lumaGpu[i];
      surfaces[i].ChromaAddr = g.chromaGpu[i];
      surfaces[i].MvAddr = g.mvGpu[i];
      surfaces[i].Cdf = cdf[i];
      surfaces[i].Valid = 0u;
   }
}

static void
test_build_input(void)
{
   static uint8_t cdf[SURFACE_COUNT][VCODEC_AV1_CDF_COPY_SIZE];
   static VCODEC_AV1_SURFACE surfaces[SURFACE_COUNT];
   static uint8_t stream[200000];
   static uint8_t dec[65536];

   uint32_t frames = 0, key = 0, inter = 0, eight = 0, ten = 0, grain = 0;

   for (size_t s = 0; s < sizeof SEGS / sizeof SEGS[0]; ++s) {
      const Seg &g = SEGS[s];
      BuildSurfaces(g, surfaces, cdf);
      for (uint32_t k = 0; k < Frames(g); ++k) {
         const DXVA_PicParams_AV1 pic = PicOf(g, k);
         const DXVA_Tile_AV1 *tiles =
            (const DXVA_Tile_AV1 *)(g.tiles + (size_t)k * g.tilesStride);
         CHECK(g.tileCount[k] >= 1u && g.tileCount[k] <= TILE_MAX);
         CHECK(g.streamBytes[k] <= sizeof stream && g.streamBytes[k] <= g.streamSize);
         memcpy(stream, g.streamData + g.streamOff[k], g.streamBytes[k]);

         BuildResources r;
         memset(&r, 0, sizeof r);
         r.streamGpu = g.streamGpu;
         r.streamCpu = stream;
         r.streamLength = g.streamBytes[k];
         r.streamCapacity = g.streamSize;
         r.decGpu = g.decGpu;
         r.decCpu = dec;
         r.cdfInGpu = g.cdfInGpu;
         r.cdfOutGpu = g.cdfOutGpu;
         r.outputAddr = g.outputGpu[pic.CurrPicTextureIndex];
         r.outputStride = g.stride;
         r.outputHeightAligned = g.heightAligned;
         r.outputFormat = g.bitDepth == 10u ? VCODEC_AV1_PP_FORMAT_P010
                                            : VCODEC_AV1_PP_FORMAT_NV12;

         /* 组装前把结构填成非 0：清不干净的字节在逐字节比较里会查出来。 */
         FrameBuild b;
         memset(&b, 0x5A, sizeof b);
         PrepareAv1Build(pic, tiles, g.tileCount[k], surfaces, r, &b);

         const VCODEC_AV1_BUILD_IN want =
            WantBuild(g, k, &pic, tiles, g.tileCount[k], surfaces, r, &b.table);
         CHECK(memcmp(&b.bin, &want, sizeof want) == 0);
         CHECK(b.bin.Priv == &b.table && b.bin.Surfaces == surfaces);

         RKG_VID_SUB_PRIV zero;
         memset(&zero, 0, sizeof zero);
         CHECK(memcmp(&b.table, &zero, sizeof zero) == 0);

         /* 表面表整份进库：内部参考的三个地址与 CDF 副本指针逐项还是调用方给的。 */
         for (uint32_t i = 0; i < g.surfaceCount; ++i) {
            CHECK(b.bin.Surfaces[i].LumaAddr == g.lumaGpu[i] &&
                  b.bin.Surfaces[i].ChromaAddr == g.chromaGpu[i] &&
                  b.bin.Surfaces[i].MvAddr == g.mvGpu[i] &&
                  b.bin.Surfaces[i].Cdf == cdf[i] && b.bin.Surfaces[i].Valid == 0u);
         }

         if (pic.format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY)
            ++key;
         else
            ++inter;
         if (g.bitDepth == 10u) {
            ++ten;
            CHECK(b.bin.OutputFormat == VCODEC_AV1_PP_FORMAT_P010);
         } else {
            ++eight;
            CHECK(b.bin.OutputFormat == VCODEC_AV1_PP_FORMAT_NV12);
         }
         if (pic.film_grain.apply_grain)
            ++grain;
         ++frames;
      }
   }
   CHECK(frames >= 30u);
   CHECK(key > 0u && inter > 0u && eight > 0u && ten > 0u && grain > 0u);

   /* tile 数按 tile 表原样带出：真实的第一项重复成 3 项与 128 项（上限）。 */
   const Seg &g = SEGS[0];
   const DXVA_PicParams_AV1 pic = PicOf(g, 0);
   static DXVA_Tile_AV1 many[TILE_MAX];
   BuildSurfaces(g, surfaces, cdf);
   memcpy(stream, g.streamData, g.streamBytes[0]);
   BuildResources r;
   memset(&r, 0, sizeof r);
   r.streamGpu = g.streamGpu;
   r.streamCpu = stream;
   r.streamLength = g.streamBytes[0];
   r.streamCapacity = g.streamSize;
   r.decGpu = g.decGpu;
   r.decCpu = dec;
   r.cdfInGpu = g.cdfInGpu;
   r.cdfOutGpu = g.cdfOutGpu;
   r.outputAddr = g.outputGpu[pic.CurrPicTextureIndex];
   r.outputStride = g.stride;
   r.outputHeightAligned = g.heightAligned;
   r.outputFormat = VCODEC_AV1_PP_FORMAT_NV12;
   for (uint32_t n = 0; n < (uint32_t)TILE_MAX; ++n)
      many[n] = *(const DXVA_Tile_AV1 *)g.tiles;
   const uint32_t counts[2] = { 3u, (uint32_t)TILE_MAX };
   for (unsigned c = 0; c < 2; ++c) {
      FrameBuild b;
      memset(&b, 0x5A, sizeof b);
      PrepareAv1Build(pic, many, counts[c], surfaces, r, &b);
      const VCODEC_AV1_BUILD_IN want =
         WantBuild(g, 0, &pic, many, counts[c], surfaces, r, &b.table);
      CHECK(memcmp(&b.bin, &want, sizeof want) == 0);
      CHECK(b.bin.TileCount == counts[c] && b.bin.Tiles == many);
   }
}

int
main(void)
{
   test_buffers();
   test_frame_check();
   test_keyframe_wait();
   test_cdf_source();
   test_pending();
   test_layout_inputs();
   test_build_input();
   if (g_failures) {
      fprintf(stderr, "d3d10umd_video_av1_state: %d of %d checks failed\n",
              g_failures, g_checks);
      return 1;
   }
   printf("d3d10umd_video_av1_state: all %d checks passed\n", g_checks);
   return 0;
}
