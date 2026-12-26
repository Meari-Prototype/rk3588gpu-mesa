/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_test.cpp --
 *    解码器公共层（vcore_decode.cpp）的 PC 单测。接点表（vcore_decode.h 的
 *    VideoCoreOps）由测试头 vcore_decode_test.h 填成假的：建块回主机内存、CPU 映射
 *    回那块内存、32 位地址递增，其余回调把种类、字节数、节点句柄与栅栏值记进一张按
 *    调用次序的表。
 *
 *      1. H.264 建与拆：1920×1088、NV12。建块的种类、次数与每块的字节数与公共层
 *         抽出的次序相同（行缓冲一块，四个作业槽各一块码流与一份私有表，最后是
 *         灰色错误参考面的亮度块与 colmv 块）；字节数按寄存器库的 vcodec_layout
 *         与 VideoFormat.h 的布局公式现算，不写死。拆时放块的次数等于建块次数，
 *         次序相反。
 *      2. H.264 一帧：真实输入是寄存器库的向量数据（h264-main 首帧：320×240、
 *         一片、298 字节码流），输出目标给固定的假地址。提交回调收到的写表与测试
 *         直接对同一输入调 vcodec_h264_build 的结果逐字节相同（两侧都带公共层建
 *         的灰色错误参考面）；提交成功后表面号表写回（当前帧记已提交）并记栅栏值
 *         回调收到提交回的值；两次 CPU 映射收到的用法里 UNSYNCHRONIZED 落在
 *         gallium 的 1u<<5 位。
 *      3. 提交失败：同一帧，提交回调回失败。结果 VIDEO_DEC_FAILED、stage 为
 *         "Submit"；表面号表不写回；一行日志，格式串与起点相同。
 *      4. 设备丢失：读栅栏回调回 UINT64_MAX 时选作业槽。回 -ENODEV，上报一次。
 *      5. HEVC 参考缺失：hevc-main10 向量段的首帧按开发板实测值改 RefPicList 与
 *         CurrPic（两个号不在表面号表里、位图 0xC）；没有可用参考，错误参考是
 *         解码器自有的灰色表面（日志 error_ref=gray，reg132 是灰面的地址）。
 *      6. AV1 建块：1920×1080、NV12。四个作业槽各一块码流，另加解码器级块与每
 *         作业块，次数与字节数按 vcodec_av1_layout 现算。
 *      7、8. 旧格式（VDPU121）与 JPEG（rkjpegd）的用例是另两个程序：
 *         vcore_decode_legacy_test.cpp（rkvcore_decode_legacy）与
 *         vcore_decode_jpeg_test.cpp（rkvcore_decode_jpeg），三个程序共用的部分在
 *         vcore_decode_test.h。
 *      9. VP9 的跨堆参考：把另一个堆的表面号 5（960×540）导入本堆的表并取回六项，
 *         再解一帧（本帧 1280×720、参考 5）：写表里参考 0 的地址、行距与亮度平面
 *         大小是导入值，参考缩放按 960 与 1280 两种宽度算出；H.264 解码器上导入与
 *         查询回非 0、不写表。
 *
 *    构建：src/rockchip/vcore/meson.build 的 rkvcore_decode（仅 x64 host）。链
 *    idep_rkvcore（公共层的实体与寄存器库）。dxva.h 需要 <windows.h> 的基本类型，
 *    故先包含 <windows.h>；寄存器库是纯 C，头包进 extern "C"。
 * 文档：VID-D11V-CORE
 */
#include "vcore_decode_test.h"

/* 真实输入：h264-main 段的逐帧图像参数、片表、码流字节数与假地址（生成物）。 */
#include "vcodec_h264_vectors_data.h"
/* 真实输入：hevc-main10 段的逐帧图像参数、片表与码流（生成物），见 HEVC 用例。 */
#include "vcodec_hevc_vectors_data.h"
/* 真实输入：av1-1-b8-01 段第 0 帧（关键帧）的图像参数、tile 表与码流（生成物），
 * 见换上下文句柄的 AV1 用例。 */
#include "vcodec_av1_vectors_data.h"
/* 真实输入：vp9-conf-lf-deltas 段（352×240）的逐帧图像参数、片控制与码流，见跨堆
 * 参考的用例。 */
#include "vcodec_vp9_vectors_data.h"

/* h264-main 首帧的码流缓冲按向量数据的排法重建：切片的偏移处放起始码与 NAL 头
 * （首帧首片是 IDR）。首片另放真实的片头（向量里那一片 NAL 头之后的 8 个字节），
 * 其后到片尾填 0xAB。返回 malloc 的缓冲，调用方 free。 */
static uint8_t *
h264_main_frame0_stream(void)
{
   const uint32_t bytes = k_dump_h264_main_stream_bytes[0];
   const uint32_t slices = k_dump_h264_main_slice_count[0];
   uint8_t *stream = (uint8_t *)calloc(1, bytes);

   if (!stream)
      return NULL;
   /* 向量数据的片表按 [帧][片][sizeof (DXVA_Slice_H264_Short) 字节] 排成字节数组，
    * 整段一起取出再按片下标取（同 VideoDecoderState_test.cpp 的取法）。 */
   const DXVA_Slice_H264_Short *table =
      (const DXVA_Slice_H264_Short *)k_dump_h264_main_slices[0];
   for (uint32_t i = 0; i < slices; ++i) {
      const DXVA_Slice_H264_Short *s = &table[i];
      const uint32_t off = s->BSNALunitDataLocation;
      if (off + 4u > bytes)
         continue;
      stream[off] = 0u;
      stream[off + 1u] = 0u;
      stream[off + 2u] = 1u;
      stream[off + 3u] = (i == 0u) ? 0x65u : 0x41u;
      if (i == 0u && off + 12u <= bytes) {
         static const uint8_t head[8] = { 0x88u, 0x80u, 0x4Bu, 0xFFu,
                                          0xB8u, 0xF7u, 0x78u, 0x8Cu };
         memset(stream + off + 4u, 0xAB, s->SliceBytesInBuffer - 4u);
         memcpy(stream + off + 4u, head, sizeof head);
      }
   }
   return stream;
}

/* ---- 1. H.264 建与拆 ---- */

static void
test_h264_build_destroy(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.fence = 0u;
   f.submitResult = VIDEO_SUBMIT_OK;

   const uint32_t width = 1920u, height = 1088u;
   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, width, height,
                (uint32_t)DXGIF_NV12);

   /* 期望的块与字节数按寄存器库现算（与公共层建块同一组入口）。 */
   VCODEC_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   const uint32_t stride = (width + 15u) & ~15u;
   const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   CHECK(vcodec_layout(width, height, stride, 1u, streamLen, &layout, &lerr) ==
         VCODEC_LAYOUT_OK);

   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(core.built == 1);

   /* 次序：行缓冲，之后每个作业槽一块码流与一份私有表（四槽），最后是灰色
    * 错误参考面的亮度块与 colmv 块（H.264 只有 8 位，按 NV12 建）。 */
   struct VfmtLayout grayLayout;
   memset(&grayLayout, 0, sizeof grayLayout);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), width, height, 1, 1, &grayLayout);
   const uint64_t grayLumaBytes =
      vfmtAlignUp(grayLayout.row_pitch * (uint64_t)grayLayout.aligned_height *
                     3u / 2u, 4096);
   const uint64_t grayColmvBytes =
      vfmtAlignUp(d3d10umd_viddec::H264ColmvBlockBytes(
                     layout.ColmvSize,
                     vcodec_layout_colmv_size(width, height, 16u, 0u)), 4096);
   CHECK(f.blockCount == 1u + 2u * (unsigned)JOB_SLOT_COUNT + 2u);
   if (f.blockCount == 1u + 2u * (unsigned)JOB_SLOT_COUNT + 2u) {
      CHECK(f.blocks[0].bytes == layout.RcbSize);
      CHECK(f.blocks[0].node == &g_node_home);
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f.blocks[1u + 2u * i].bytes == layout.StreamSize);
         CHECK(f.blocks[2u + 2u * i].bytes == layout.Priv.Size);
         CHECK(f.blocks[1u + 2u * i].node == &g_node_home);
         CHECK(f.blocks[2u + 2u * i].node == &g_node_home);
      }
      /* 私有表的静态段由库的首写填过（CABAC 表非零）。 */
      bool nonzero = false;
      const uint8_t *priv = (const uint8_t *)f.blocks[2].host;
      for (uint64_t i = 0; i < f.blocks[2].bytes; ++i)
         nonzero = nonzero || priv[i] != 0u;
      CHECK(nonzero);
      /* 灰面块：亮度与色度在一块里，建时填过灰（8 位 NV12 每字节 128）。 */
      CHECK(f.blocks[9].bytes == grayLumaBytes);
      CHECK(f.blocks[9].node == &g_node_home);
      CHECK(f.blocks[10].bytes == grayColmvBytes);
      const uint8_t *gray = (const uint8_t *)f.blocks[9].host;
      if (gray != NULL) {
         bool allGray = true;
         for (uint64_t i = 0; i < f.blocks[9].bytes; ++i)
            allGray = allGray && gray[i] == 128u;
         CHECK(allGray);
      }
   }
   /* 建块之后作业槽环是初值。 */
   CHECK(core.ring.slot[0].busy == 0);

   VideoCoreDecDestroy(&core);
   /* 放块的次数等于建的次数；次序：先逆序放四个作业槽的块（第一个放的是最后
    * 一槽的私有表），行缓冲随后，灰面两块最后（colmv 在前、亮度在后）。 */
   CHECK(f.releaseCount == f.blockCount);
   if (f.releaseCount == f.blockCount) {
      CHECK(f.releasedVa[0] == f.blocks[2u * (unsigned)JOB_SLOT_COUNT].va);
      CHECK(f.releasedVa[f.releaseCount - 2u] == f.blocks[10].va);
      CHECK(f.releasedVa[f.releaseCount - 1u] == f.blocks[9].va);
   }
   CHECK(core.built == 0);
}

/* ---- 2. H.264 一帧：写表与库逐字节相同 ---- */

/* 一帧的输入按向量数据的首帧填。pic、qm 与片表都是本帧的副本（公共层按解码器的
 * 格式解释它们，H.264 的片表就地改排）。 */
static void
h264_frame0_input(VideoCoreFrameIn *in, DXVA_PicParams_H264 *pic, DXVA_Qmatrix_H264 *qm,
                  DXVA_Slice_H264_Short *slices)
{
   memcpy(pic, k_dump_h264_main_pic[0], sizeof *pic);
   memcpy(qm, k_dump_h264_main_qm[0], sizeof *qm);
   memcpy(slices, k_dump_h264_main_slices[0],
          (size_t)k_dump_h264_main_slice_count[0] * sizeof *slices);

   memset(in, 0, sizeof *in);
   in->slot = 0u;
   in->frame = 0u;
   in->stream_bytes = k_dump_h264_main_stream_bytes[0];
   in->slice_cap = k_dump_h264_main_slice_count[0];
   in->pic = pic;
   in->qm = qm;
   in->slices = slices;
   FrameBuffersInit(in->buffers);
   FrameBuffersRecord(in->buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_H264));
   FrameBuffersRecord(in->buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                      (uint32_t)sizeof(DXVA_Qmatrix_H264));
   FrameBuffersRecord(in->buffers, BUFFER_SLICE_CONTROL,
                      k_dump_h264_main_slice_count[0] *
                         (uint32_t)sizeof(DXVA_Slice_H264_Short));
   FrameBuffersRecord(in->buffers, BUFFER_BITSTREAM, in->stream_bytes);
}

/* 把首帧的码流写进第 slot 个作业槽的码流块（建块的次序：行缓冲之后每槽两块）。 */
static void
h264_write_stream(Fake *f, uint32_t slot, const uint8_t *stream, uint32_t bytes)
{
   const unsigned idx = 1u + 2u * slot;
   CHECK(idx < f->blockCount);
   CHECK(f->blocks[idx].bytes >= bytes);
   if (idx < f->blockCount && f->blocks[idx].host && f->blocks[idx].bytes >= bytes)
      memcpy(f->blocks[idx].host, stream, bytes);
}

static void
test_h264_one_frame(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.fence = 0u;
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream) {
      VideoCoreDecDestroy(&core);
      return;
   }
   h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);

   /* 建解码器时四个作业槽各写过一次私有表的静态段（四次映射）；本帧只映射码流块
    * 与私有表，故按差值核。结束帧按片表就地改排码流与片表，直接调库的那一路另用
    * 一份未改排的片表副本（码流缓冲 stream 本身没被改：写进块的是它的副本）。 */
   const unsigned mapsBefore = f.mapCount;
   const unsigned unmapsBefore = f.unmapCount;
   DXVA_Slice_H264_Short slices0[4];
   memcpy(slices0, slices, sizeof slices0);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(o.stage != NULL && strcmp(o.stage, "EndFrame") == 0);
   /* 好帧没有片头错误。 */
   CHECK(o.slice_errors == 0u);
   CHECK(o.slice_severe == 0u);
   CHECK(o.missing_mbs == 0u);
   CHECK(f.submitCount == 1u);
   CHECK(f.syncBeforeCount == 1u);
   CHECK(f.syncAfterCount == 1u);
   CHECK(f.mapCount - mapsBefore == 2u);   /* 码流块与私有表各一次 */
   CHECK(f.unmapCount - unmapsBefore == 2u);
   /* 映射用法：码流块是"读+写+UNSYNCHRONIZED"，私有表是"写+UNSYNCHRONIZED"，两类都
    * 走缓冲映射。UNSYNCHRONIZED 必须落在 gallium 的 1u<<5 位（1u<<2 在 gallium 里是
    * DIRECTLY）：公共层不包含 gallium 的头，位序对齐之后回调才能把值原样交给
    * pipe->buffer_map，否则丢的是"不等待也不换 BO"，建块时登记的 32 位地址会失效。 */
   if (f.mapCount - mapsBefore == 2u) {
      CHECK(f.mapKind[mapsBefore] == (uint32_t)VCORE_MAP_BUFFER);
      CHECK(f.mapUsage[mapsBefore] ==
            (uint32_t)(VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED));
      CHECK((f.mapUsage[mapsBefore] & (1u << 5)) != 0u);
      CHECK(f.mapKind[mapsBefore + 1u] == (uint32_t)VCORE_MAP_BUFFER);
      CHECK(f.mapUsage[mapsBefore + 1u] ==
            (uint32_t)(VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED));
      CHECK((f.mapUsage[mapsBefore + 1u] & (1u << 5)) != 0u);
   }
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == f.submittedFence);
   CHECK(f.convertCount == 0u);  /* NV12 不是紧凑区，不转换 */

   /* 表面号表写回：当前帧记已提交。 */
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   CHECK(core.h264_table.entry[cur].used);
   CHECK(core.h264_table.entry[cur].committed);

   /* 写表与库对同一输入的结果逐字节相同。组库输入的每一项按公共层同一口径取：
    * 表面号表在空表上记入当前帧（地址取输出目标与公共层建的那一块 colmv）、布局
    * 项取输出目标的行距与对齐高度、码流按片表改排。改排与表面表是纯逻辑头
    * （VideoDecoderState.h），本测试核的是公共层把这些值接到库的接点上。 */
   SurfaceTable table;
   SurfaceTableInit(table);
   const uint32_t colmv_va = (uint32_t)core.colmv[cur].va;
   CHECK(colmv_va != 0u);

   /* 码流的可映射字节数：按 16 向上对齐，不超过码流块，不小于本帧字节数。 */
   uint64_t stream_map_bytes = ((uint64_t)in.stream_bytes + 15u) & ~15ull;
   if (stream_map_bytes > f.blocks[1].bytes)
      stream_map_bytes = f.blocks[1].bytes;
   if (stream_map_bytes < in.stream_bytes)
      stream_map_bytes = in.stream_bytes;

   const H264FrameBuild fb = BuildH264FrameInput(
      pic, slices0, k_dump_h264_main_slice_count[0], stream, in.stream_bytes,
      stream_map_bytes, TARGET_LUMA, colmv_va, table, 320u, 256u);
   CHECK(fb.verdict == H264_BUILD_OK);

   /* 私有表按建块时的做法先写一次静态段（与本帧写进去的那一块同长度）。 */
   uint8_t *priv = (uint8_t *)calloc(1, (size_t)f.blocks[2].bytes);
   CHECK(priv != NULL);
   if (priv) {
      VCODEC_H264_ERROR perr;
      memset(&perr, 0, sizeof perr);
      CHECK(vcodec_h264_priv_init(priv, (uint32_t)f.blocks[2].bytes, &perr) ==
            VCODEC_H264_OK);
   }

   VCODEC_H264_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pic = &pic;
   lin.Qm = &qm;
   lin.Slices = slices0;
   lin.SliceCount = k_dump_h264_main_slice_count[0];
   lin.StreamGpu = (uint32_t)f.blocks[1].va;
   lin.StreamCpu = (const uint8_t *)stream;
   lin.StreamLength = fb.pack.bytes;
   lin.StreamCapacity = (uint32_t)stream_map_bytes;
   lin.Surfaces = (const VCODEC_H264_SURFACE *)&fb.entries[0];
   lin.OutputStride = fb.layout.output_stride;
   lin.OutputHeight = fb.layout.output_height;
   lin.PrivGpu = (uint32_t)f.blocks[2].va;
   lin.PrivCpu = priv;
   lin.RcbGpu = (uint32_t)f.blocks[0].va;
   lin.ResvStart = fb.layout.resv_start;
   lin.ResvSize = fb.layout.resv_size;
   lin.TimeoutThreshold = 0u;
   /* 灰色错误参考面与公共层同一口径（块的地址取公共层建的那一块）。 */
   VCODEC_H264_SURFACE gray_in;
   memset(&gray_in, 0, sizeof gray_in);
   gray_in.LumaGpu = (uint32_t)core.gray_luma.va;
   gray_in.ColmvGpu = (uint32_t)core.gray_colmv.va;
   gray_in.ColmvValid = 1u;
   lin.GrayErrorSurface = &gray_in;

   RKG_VID_SUB_PRIV want;
   VCODEC_H264_ERROR err;
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   const uint32_t br = vcodec_h264_build(&lin, &want, NULL, &err);
   CHECK(br == VCODEC_H264_OK);
   if (br == VCODEC_H264_OK) {
      const bool same = memcmp(&f.table, &want, sizeof want) == 0;
      CHECK(same);
      if (!same) {
         const uint8_t *a = (const uint8_t *)&f.table;
         const uint8_t *b = (const uint8_t *)&want;
         unsigned shown = 0;
         for (uint32_t i = 0; i < (uint32_t)sizeof want && shown < 8u; ++i) {
            if (a[i] != b[i]) {
               fprintf(stderr, "  offset %u: submitted 0x%02X direct 0x%02X\n", i,
                       a[i], b[i]);
               ++shown;
            }
         }
      }
   }

   free(priv);
   free(stream);
   VideoCoreDecDestroy(&core);
}

/* 片头核对与码流尾部的清零：好帧、slice_type 改成 10 的坏帧、片表多报字节的坏帧、场图
 * 与 MBAFF 各走一遍结束帧。坏帧正常提交，写进单元的表与好帧逐字节相同，只多一行原因；
 * reg016 为 304（298 按 16 对齐）。码流块预填 0xEE：对齐补零的 [298, 304) 被清 0，
 * 304 起不动（作业槽的尾部不留本帧的数据）。 */
static void
test_h264_slice_errors(void)
{
   enum { CASE_GOOD, CASE_TYPE, CASE_CUT, CASE_FIELD, CASE_MBAFF, CASE_COUNT };
   RKG_VID_SUB_PRIV good;
   memset(&good, 0, sizeof good);
   for (unsigned c = 0; c < CASE_COUNT; ++c) {
      Fake f;
      memset(&f, 0, sizeof f);
      f.fence = 0u;
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      uint8_t *stream = h264_main_frame0_stream();
      uint8_t *host = (uint8_t *)f.blocks[1].host;
      CHECK(stream != NULL && host != NULL);
      if (!stream || !host) {
         free(stream);
         VideoCoreDecDestroy(&core);
         return;
      }
      if (c == CASE_TYPE)
         stream[4] = 0x8Bu;   /* slice_type 10 */
      memset(host, 0xEE, 1024u);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      h264_frame0_input(&in, &pic, &qm, slices);
      if (c == CASE_CUT)
         slices[0].SliceBytesInBuffer += 100u;
      if (c == CASE_FIELD || c == CASE_MBAFF) {
         /* 帧高改成 16 个宏块行（场图要求偶数行），不超过输出目标的 256 行 */
         pic.frame_mbs_only_flag = 0u;
         pic.wFrameHeightInMbsMinus1 = 15u;
         pic.field_pic_flag = c == CASE_FIELD ? 1u : 0u;
         pic.MbaffFrameFlag = c == CASE_MBAFF ? 1u : 0u;
      }
      const VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(f.submitCount == 1u);
      CHECK(o.missing_mbs == 0u);
      if (c == CASE_GOOD)
         good = f.table;
      if (c == CASE_TYPE || c == CASE_CUT) {
         CHECK(memcmp(&f.table, &good, sizeof good) == 0);
         CHECK(o.slice_errors == (c == CASE_TYPE ? VCODEC_H264_SLICE_ERR_TYPE
                                                 : VCODEC_H264_SLICE_ERR_CUT));
         CHECK(o.slice_severe == (c == CASE_TYPE ? 1u : 0u));
      } else {
         CHECK(o.slice_errors == 0u);
         CHECK(o.slice_severe == 0u);
      }
      uint32_t length = 0u;
      for (uint32_t i = 0; i < f.table.Count; ++i)
         if (f.table.Entry[i].Reg == 0x040u)
            length = f.table.Entry[i].Value;
      CHECK(length == 304u);
      bool zero = true;
      for (uint32_t i = 298u; i < 304u; ++i)
         zero = zero && host[i] == 0u;
      CHECK(zero);
      CHECK(host[297] == 0xABu);
      /* 对齐处之后不动：作业槽的尾部保持预填值，正常帧的作业槽内容与改前相同 */
      CHECK(host[304] == 0xEEu);
      CHECK(host[368] == 0xEEu);

      free(stream);
      VideoCoreDecDestroy(&core);
   }
}

/* ---- 3. 提交失败 ---- */

static void
test_h264_submit_failure(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_FAILED;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream) {
      VideoCoreDecDestroy(&core);
      return;
   }
   h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "Submit") == 0);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 0u);   /* 没提交成功，不记栅栏值 */

   /* 表面号表不写回。 */
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   CHECK(!core.h264_table.entry[cur].used);
   CHECK(!core.h264_table.entry[cur].committed);

   /* 一行日志：格式串与公共层抽出之前相同（置"等 IDR 帧"那一行）。 */
   CHECK(f.logCount == 1u);
   CHECK(strcmp(f.logText,
                "video: EndFrame h264 waits for an IDR frame (object=video decoder "
                "field=recovery value=wait reason=submit)\n") == 0);

   free(stream);
   VideoCoreDecDestroy(&core);
}

/* ---- 4. 设备丢失 ---- */

static void
test_device_lost(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   /* 栅栏读到饱和值：开始帧选槽按设备丢失返回。 */
   f.fence = UINT64_MAX;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint32_t slot = 0u;
   uint64_t waitFence = 0u;
   const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
   CHECK(r == -ENODEV);
   CHECK(waitFence == UINT64_MAX);
   CHECK(f.lostCount == 1u);
   CHECK(strcmp(f.lostReason, "video-fence") == 0);

   /* 拆时的 CPU 等待也按设备丢失回（饱和值不拿来等，这里环里没有在途作业）。 */
   VideoCoreDecDestroy(&core);
   CHECK(f.waitCount == 0u);
}

/* ---- 5. HEVC 参考缺失：错误参考是解码器自有的灰色表面 ----
 *
 * 开发板实测（VLC 播 HEVC Main10、拖动进度条后）：
 * EndFrame hevc 的首帧行是 "slot=0 frame=43 ... missing=0x0 surface=4
 * bits=10 compact=1"，随后两行 "references not in the surface table
 * (field=RefPicList count=2 first=25 frame=43)" 与 "missing references
 * replaced by the error reference (field=MissingRefs value=0xC frame=43)"。
 * 本用例以 hevc-main10 向量段的首帧（320×240 的 IDR）为底，按这些实测值改
 * RefPicList（两个号不在表面号表里，位图 0xC）与 CurrPic（号 4）：没有可用
 * 参考，错误参考应是灰面（error_ref=gray，reg132 是灰面的地址）。
 */
static void
test_hevc_missing_gray(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.fence = 0u;
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10, 320u,
                240u, (uint32_t)DXGIF_P010);
   /* Main10 的输出是 P010 的紧凑区（10 位码流）：行距与对齐高度取该布局。
    * decoder_init 给的是 H.264 的默认目标，这里改掉。紧凑行距 =
    * align(ceil(320 × 10 / 8), 256) = 512。 */
   f.targetDxgi = (uint32_t)DXGIF_P010;
   f.targetCompact = 1;
   f.targetStride = 512u;
   f.targetHeightAligned = 256u;
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 灰面按 10 位建：RK 紧凑 10 位一行是低位在前的位串，值 512 的第 9 位
    * 周期出现，首 5 字节是 00 02 08 20 80。亮度块在四槽的码流与私有表之后。 */
   const unsigned grayLumaIdx = 1u + 2u * (unsigned)JOB_SLOT_COUNT;
   CHECK(f.blockCount > grayLumaIdx);
   const uint8_t *gray = (const uint8_t *)f.blocks[grayLumaIdx].host;
   const uint64_t grayVa = f.blocks[grayLumaIdx].va;
   if (gray != NULL) {
      static const uint8_t gray10[5] = { 0x00u, 0x02u, 0x08u, 0x20u, 0x80u };
      CHECK(memcmp(gray, gray10, 5) == 0);
   }

   /* 首帧（IDR）：码流与片表照向量数据，RefPicList 按开发板实测改成两个不在
    * 表里的号（25、26），CurrPic 的号改成 4。 */
   DXVA_PicParams_HEVC pic;
   memcpy(&pic, k_dump_hevc_main10_320x240_pic[0], sizeof pic);
   for (uint32_t i = 0u; i < 15u; ++i)
      pic.RefPicList[i].bPicEntry = 0xFFu;
   pic.RefPicList[2].bPicEntry = 25u;
   pic.RefPicList[3].bPicEntry = 26u;
   pic.CurrPic.bPicEntry = 4u;

   DXVA_Slice_HEVC_Short slice;
   memcpy(&slice, k_dump_hevc_main10_320x240_slices[0][0], sizeof slice);
   const uint32_t bytes = k_dump_hevc_main10_320x240_stream_bytes[0];

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 43u;
   in.stream_bytes = bytes;
   in.slice_cap = 1u;
   in.pic = &pic;
   in.qm = NULL;
   in.slices = &slice;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_HEVC));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      (uint32_t)sizeof(DXVA_Slice_HEVC_Short));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, bytes);

   /* 码流写进第 0 槽的码流块（建块的次序：行缓冲之后每槽两块）。 */
   const unsigned streamIdx = 1u;
   CHECK(f.blocks[streamIdx].bytes >= bytes);
   if (f.blocks[streamIdx].host && f.blocks[streamIdx].bytes >= bytes)
      memcpy(f.blocks[streamIdx].host,
             k_dump_hevc_main10_320x240_stream_data +
                k_dump_hevc_main10_320x240_stream_off[0], bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);

   /* 两行参考缺失的日志：组表面表时发现两个号不在表里；库把缺失槽换成错误
    * 参考，选中的是灰面（error_ref=gray）。 */
   CHECK(strstr(f.logText, "hevc references not in the surface table "
                           "(object=video decoder field=RefPicList count=2 "
                           "first=25 frame=43") != NULL);
   CHECK(strstr(f.logText, "hevc missing references replaced by the error "
                           "reference (object=video decoder field=MissingRefs "
                           "value=0xC frame=43; error_ref=gray)") != NULL);

   /* 提交回调收到的写表：reg132 是灰面的地址。 */
   const RKG_VID_REG_ENTRY *errRef = NULL;
   for (uint32_t i = 0u; i < f.table.Count; ++i) {
      if (f.table.Entry[i].Reg == VDPU381_REG_ERROR_REF_BASE) {
         errRef = &f.table.Entry[i];
         break;
      }
   }
   CHECK(errRef != NULL);
   if (errRef)
      CHECK(errRef->Value == grayVa);

   /* 表面号表写回：HEVC 的表面号表在 fmt 里（本测试不访问它），以提交成功与
    * 上面两行日志为准。 */
   CHECK(f.recordCount == 1u);

   VideoCoreDecDestroy(&core);
}

/* ---- 6. AV1 建块 ---- */

static void
test_av1_build(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   const uint32_t width = 1920u, height = 1080u;
   const uint32_t dxgi = (uint32_t)DXGIF_NV12;
   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, width, height,
                dxgi);

   /* 期望的字节数按寄存器库与 VideoAv1State.h 的同一组入口算。 */
   const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   struct VfmtLayout surf;
   memset(&surf, 0, sizeof surf);
   vfmtComputeLayout(vfmtGetInfo(dxgi), width, height, 1, 1, &surf);
   VCODEC_AV1_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof lerr);
   const uint32_t lr = vcodec_av1_layout(
      width, height, d3d10umd_vidav1::BitDepthForOutput(dxgi),
      d3d10umd_vidav1::MaxTileCols(width), d3d10umd_vidav1::PpFormatForOutput(dxgi),
      (uint32_t)surf.row_pitch, surf.aligned_height, streamLen, &layout, &lerr);
   CHECK(lr == VCODEC_AV1_LAYOUT_OK);

   CHECK(VideoCoreDecBuild(&core) == 0);
   /* 四个作业槽只有码流块，另有解码器级块与每作业块。 */
   CHECK(f.blockCount == (unsigned)JOB_SLOT_COUNT + 2u);
   if (f.blockCount == (unsigned)JOB_SLOT_COUNT + 2u) {
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f.blocks[i].bytes == streamLen);
         CHECK(f.blocks[i].bytes == layout.StreamSize);
      }
      CHECK(f.blocks[JOB_SLOT_COUNT].bytes == layout.Dec.Size);
      CHECK(f.blocks[JOB_SLOT_COUNT + 1u].bytes == layout.Job.Size);
   }
   /* 建解码器时写一行 AV1 的布局（对象、宽高、位深与各块字节数）。 */
   CHECK(f.logCount == 1u);
   CHECK(strstr(f.logText, "video: CreateVideoDecoder AV1 1920x1080 bitDepth=8") !=
         NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 换上下文句柄（另一条队列）与解绑 ---- */

/* 最近一次 CPU 等待的栅栏值（没有时回 0）。 */
static uint64_t
fake_last_wait(const Fake *f)
{
   for (unsigned i = f->opCount; i > 0u; --i)
      if (f->ops[i - 1u].kind == FAKE_OP_CPU_WAIT)
         return f->ops[i - 1u].arg;
   return 0u;
}

/* 建一个 H.264 解码器并提交两帧（槽 0 与槽 1）：作业槽环里两槽都忙、栅栏值是两次
 * 提交的值。 */
static bool
rebind_two_frames(Fake *f, struct VideoCoreDecoder *core)
{
   decoder_init(f, core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   f->submitResult = VIDEO_SUBMIT_OK;
   f->varyingFence = 1;
   f->commitSlots = 1;
   CHECK(VideoCoreDecBuild(core) == 0);

   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (stream == NULL)
      return false;
   h264_write_stream(f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
   h264_write_stream(f, 1u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);
   const VideoCoreFrameSink sink = fake_sink(f);
   for (uint32_t i = 0; i < 2u; ++i) {
      in.slot = i;
      in.frame = i;
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
   }
   free(stream);
   CHECK(f->submitCount == 2u);
   return f->submitCount == 2u;
}

/* 1. 提交两帧之后换到另一条队列的句柄：CPU 等一次、等的是第二帧的栅栏；作业槽环
 * 全空闲；句柄换了；块与块的地址不动。2. 等待失败：回等待的返回值、句柄不换。 */
static void
test_rebind(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   if (!rebind_two_frames(&f, &core)) {
      VideoCoreDecDestroy(&core);
      return;
   }

   const unsigned waitsBefore = f.waitCount;
   const uint64_t slot0Va = f.blocks[1].va;
   const unsigned blocksBefore = f.blockCount;
   const uint64_t lastFence = f.submittedFence;

   CHECK(core.ring.slot[0].busy && core.ring.slot[1].busy);
   CHECK(VideoCoreDecRebind(&core, &g_node_home2, &g_node_job2) == 0);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(fake_last_wait(&f) == lastFence);
   CHECK(!core.ring.slot[0].busy && !core.ring.slot[1].busy);
   CHECK(core.node_home == &g_node_home2 && core.node_job == &g_node_job2);
   CHECK(f.blockCount == blocksBefore);
   CHECK(f.blocks[1].va == slot0Va);
   CHECK(core.slot[0].bitstream.va == slot0Va);
   CHECK(f.releaseCount == 0u);

   /* 再解一帧（新句柄上），等待失败时换句柄失败、环与句柄都不动。 */
   {
      uint8_t *stream = h264_main_frame0_stream();
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      CHECK(stream != NULL);
      if (stream != NULL) {
         h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
         h264_frame0_input(&in, &pic, &qm, slices);
         const VideoCoreFrameSink sink = fake_sink(&f);
         CHECK(VideoCoreDecEndFrame(&core, &in, &sink).result == VIDEO_DEC_OK);
         free(stream);
      }
   }
   CHECK(core.ring.slot[0].busy);
   f.waitResult = -EIO;
   CHECK(VideoCoreDecRebind(&core, &g_node_home, &g_node_job) == -EIO);
   CHECK(core.node_home == &g_node_home2 && core.node_job == &g_node_job2);
   CHECK(core.ring.slot[0].busy);
   f.waitResult = 0;

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 4. 解绑（两个句柄都为空）之后再拆解码器：解绑时等最后一个作业，拆的时候没有要
 * 等的栅栏，放块次数等于建块次数。 */
static void
test_rebind_unbind(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   if (!rebind_two_frames(&f, &core)) {
      VideoCoreDecDestroy(&core);
      return;
   }

   const unsigned waitsBefore = f.waitCount;
   CHECK(VideoCoreDecRebind(&core, NULL, NULL) == 0);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(core.node_home == NULL && core.node_job == NULL);
   CHECK(!core.ring.slot[0].busy && !core.ring.slot[1].busy);

   VideoCoreDecDestroy(&core);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(f.releaseCount == f.blockCount);
   CHECK(core.built == 0);
}

/* 3. AV1 有在途作业时换句柄：先等作业上下文的在途栅栏，在途记录清掉（再换一次
 * 不再等）。输入取 av1-1-b8-01 段第 0 帧（关键帧，66×66，8 位，NV12）。
 *
 * 作业值不进主环：AV1 的提交在单元 2 上，接点表不把它记进主上下文的环（D3D12 一侧
 * 的提交接点对 AV1 不记账），接力也回 0（没有主上下文的值可记）。主环里这一帧的值
 * 因此是 0，拆堆与解绑不会拿单元 2 的值去等 node_home。 */
static void
test_rebind_av1_pending(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;
   f.varyingFence = 1;
   /* 与 D3D12 的提交接点同一形态：AV1 的提交不记作业槽（记了就是单元 2 的值进了
    * 主上下文的环）。 */
   f.commitSlots = 0;
   f.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
   f.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   f.targetDxgi = (uint32_t)DXGIF_NV12;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 66u, 66u,
                (uint32_t)DXGIF_NV12);
   f.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
   f.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   f.targetDxgi = (uint32_t)DXGIF_NV12;
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 本帧的码流写进槽 0 的码流块（建块的次序：AV1 每槽只有一块码流）。 */
   const uint32_t bytes = k_dump_av1_1_b8_01_size_66x66_stream_bytes[0];
   CHECK(1u < f.blockCount);
   if (1u < f.blockCount && f.blocks[0].host != NULL &&
       f.blocks[0].bytes >= bytes) {
      memcpy(f.blocks[0].host,
             k_dump_av1_1_b8_01_size_66x66_stream_data +
                k_dump_av1_1_b8_01_size_66x66_stream_off[0],
             bytes);
   }

   const DXVA_PicParams_AV1 *pp =
      (const DXVA_PicParams_AV1 *)k_dump_av1_1_b8_01_size_66x66_pic[0];
   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 0u;
   in.stream_bytes = bytes;
   in.slice_cap = k_dump_av1_1_b8_01_size_66x66_tile_count[0];
   in.pic = pp;
   in.slices = (void *)k_dump_av1_1_b8_01_size_66x66_tiles[0];
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      k_dump_av1_1_b8_01_size_66x66_tile_count[0] *
                         (uint32_t)sizeof(DXVA_Tile_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);
   if (f.submitCount != 1u) {
      fprintf(stderr, "  av1 frame: %s\n", f.logText);
      VideoCoreDecDestroy(&core);
      return;
   }
   const uint64_t jobFence = f.submittedFence;

   /* 接力回 0：公共层走"CPU 等本帧作业"的一支，在作业上下文上等一次（假接点立即
    * 回），主环里这一帧记的值是 0、没有忙槽。 */
   CHECK(f.waitCount == 1u);
   CHECK(fake_last_wait(&f) == jobFence);
   CHECK(!core.ring.slot[0].busy && core.ring.slot[0].fence == 0u);

   /* 换句柄：在途作业还没有取回，先等作业上下文上那一个栅栏。 */
   const unsigned waitsBefore = f.waitCount;
   CHECK(VideoCoreDecRebind(&core, &g_node_home2, &g_node_job2) == 0);
   CHECK(f.waitCount == waitsBefore + 1u);
   CHECK(fake_last_wait(&f) == jobFence);
   CHECK(core.node_home == &g_node_home2 && core.node_job == &g_node_job2);

   /* 在途记录与作业槽环都清过：再换一次不再等。 */
   const unsigned waits2 = f.waitCount;
   CHECK(VideoCoreDecRebind(&core, &g_node_home, &g_node_job) == 0);
   CHECK(f.waitCount == waits2);

   /* 拆解码器：没有要等的栅栏（在途记录已清、主环是空的），不会因等主上下文而卡住。 */
   VideoCoreDecDestroy(&core);
   CHECK(f.waitCount == waits2);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 表面号的亮度地址改记（参考帧换成应用另给的一张纹理） ---- */

/* 解一帧：当前帧用 index 号，第一个参考用 ref0 号（0xFF 表示没有参考）。码流取
 * h264-main 的首帧。成功回真。 */
static bool
h264_decode_with_surfaces(Fake *f, struct VideoCoreDecoder *core, uint32_t slot,
                          uint32_t frame, uint32_t index, uint32_t ref0)
{
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (stream == NULL)
      return false;
   h264_write_stream(f, slot, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);
   pic.CurrPic.bPicEntry = (uint8_t)(index & 0x7Fu);
   memset(pic.RefFrameList, 0xFF, sizeof pic.RefFrameList);
   if (ref0 != 0xFFu)
      pic.RefFrameList[0].bPicEntry = (uint8_t)(ref0 & 0x7Fu);
   in.slot = slot;
   in.frame = frame;

   const VideoCoreFrameSink sink = fake_sink(f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(core, &in, &sink);
   free(stream);
   return o.result == VIDEO_DEC_OK;
}

/* 1. 表面号 3 解过一帧之后把它的亮度地址改记成 0x12340000，再解一帧以 3 为参考：
 * 库组表时第 3 项就是改记的地址（与结束帧调的是同一个 BuildLibrarySurfaces）。
 * 2. 没有记入的号回非 0、表不变。3. AV1 回 0（参考读堆里的内部面，表不改）。 */
static void
test_surface_set_luma(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   CHECK(h264_decode_with_surfaces(&f, &core, 0u, 0u, 3u, 0xFFu));
   CHECK(core.h264_table.entry[3].used);
   CHECK(f.submitCount == 1u);

   /* 没有记入的号：回非 0、不造项。 */
   SurfaceEntry before9 = core.h264_table.entry[9];
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 9u, 0x12340000u) != 0);
   CHECK(memcmp(&before9, &core.h264_table.entry[9], sizeof before9) == 0);

   /* 记入的号：改记成功。 */
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0x12340000u) == 0);
   CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);

   /* 第二帧以 3 为参考：库输入的第 3 项是改记的地址（组表与结束帧同一路）。 */
   {
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.CurrPic.bPicEntry = 1u;
      memset(pic.RefFrameList, 0xFF, sizeof pic.RefFrameList);
      pic.RefFrameList[0].bPicEntry = 3u;

      SurfaceTable table = core.h264_table;
      const uint32_t colmv =
         (uint32_t)core.colmv[PicEntryIndex(pic.CurrPic.bPicEntry)].va;
      (void)SurfaceUpdateCurrent(table, pic, TARGET_LUMA, colmv);
      const LibSurfaceBuild sb = BuildLibrarySurfaces(table, pic);
      CHECK(sb.ok);
      CHECK(sb.surfaces[3].lumaGpu == 0x12340000u);
   }
   CHECK(h264_decode_with_surfaces(&f, &core, 1u, 1u, 1u, 3u));
   CHECK(f.submitCount == 2u);
   /* 这一帧没有改参考 3 的地址。 */
   CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   /* AV1：参考读堆里的内部参考面，改记回 0、不改表。 */
   {
      Fake a;
      memset(&a, 0, sizeof a);
      struct VideoCoreDecoder av1;
      decoder_init(&a, &av1, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 66u, 66u,
                   (uint32_t)DXGIF_NV12);
      a.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
      a.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
      CHECK(VideoCoreDecBuild(&av1) == 0);
      CHECK(VideoCoreDecSurfaceSetLuma(&av1, 5u, 0x12340000u) == 0);
      VideoCoreDecDestroy(&av1);
      CHECK(a.releaseCount == a.blockCount);
   }
}

/* ---- 跨堆参考（VP9） -------------------------------------------------------- */

/* 写表里 reg 号那一项的值；没有这一项回 0。 */
static int
vp9_table_value(const RKG_VID_SUB_PRIV &t, uint32_t reg, uint32_t *out)
{
   for (uint32_t i = 0; i < t.Count; ++i) {
      if (t.Entry[i].Reg == reg) {
         *out = t.Entry[i].Value;
         return 1;
      }
   }
   return 0;
}

/* 按 VP9 解压缩头的位序（高位在前）改一段位串。 */
static void
set_bits_msb(uint8_t *buf, uint32_t pos, uint32_t count, uint32_t value)
{
   for (uint32_t i = 0u; i < count; ++i) {
      const uint32_t bit = pos + i;
      const uint32_t shift = 7u - (bit & 7u);

      if ((value >> (count - 1u - i)) & 1u)
         buf[bit >> 3] |= (uint8_t)(1u << shift);
      else
         buf[bit >> 3] &= (uint8_t)~(1u << shift);
   }
}

/* 3. VP9 解码器上把另一个堆的表面号 5（960×540，行距 1024，对齐高 576）导入本堆的
 * 表，再解一帧：本帧 1280×720（码流的 found_ref 取第 0 槽的编码尺寸，第 1 槽记
 * 参考 5 的 960×540），参考 5 用导入的亮度地址、行距与对齐高，参考缩放按 960 与
 * 1280 两种宽度算出 (960 << 14) / 1280。4. H.264 解码器上导入与查询回非 0。 */
static void
test_vp9_import(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0, 1280u,
                720u, (uint32_t)DXGIF_NV12);
   f.targetStride = 1280u;
   f.targetHeightAligned = 768u;
   f.targetDxgi = (uint32_t)DXGIF_NV12;
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 导入与查询：导入的六项原样取回；没有记入的号回非 0。 */
   CHECK(VideoCoreDecVp9Import(&core, 5u, 0x20000000u, 960u, 540u, 1024u, 576u,
                               8u) == 0);
   {
      uint64_t luma = 0;
      uint32_t width = 0, height = 0, stride = 0, aligned = 0, bits = 0;

      CHECK(VideoCoreDecVp9Query(&core, 5u, &luma, &width, &height, &stride,
                                 &aligned, &bits) == 0);
      CHECK(luma == 0x20000000u && width == 960u && height == 540u &&
            stride == 1024u && aligned == 576u && bits == 8u);
      CHECK(VideoCoreDecVp9Query(&core, 4u, &luma, &width, &height, &stride,
                                 &aligned, &bits) != 0);
   }

   /* 本帧的码流写进槽 0 的码流块（VP9 每槽只有一块码流：行缓冲之后）。 */
   {
      const uint32_t bytes = k_dump_vp9_conf_lf_deltas_stream_bytes[1];

      CHECK(1u < f.blockCount && f.blocks[1].host != NULL &&
            f.blocks[1].bytes >= bytes);
      if (1u < f.blockCount && f.blocks[1].host != NULL &&
          f.blocks[1].bytes >= bytes) {
         uint8_t *host = (uint8_t *)f.blocks[1].host;

         memcpy(host,
                k_dump_vp9_conf_lf_deltas_stream_data +
                   k_dump_vp9_conf_lf_deltas_stream_off[1],
                bytes);
         /* 68960ceb4 起库按 frame_refs[name].Index7Bits 的实际表面号到
          * ref_frame_map 里查编码尺寸；本帧 LAST 的 frame_refs[0] 指向导入的
          * 表面 5（960×540），而本帧尺寸是 1280×720，码流的 found_ref（LAST）
          * 会要求参考尺寸等于本帧。把第 1 帧非压缩头里的 found_ref 三位清 0
          * （位 31～33），改成显式帧尺寸：位 34～49 写宽 − 1，位 50～65 写高
          * − 1。压缩头在非压缩头之后不动，用例仍按 960×540 参考与 1280×720
          * 本帧算缩放。 */
         set_bits_msb(host, 31u, 3u, 0u);
         set_bits_msb(host, 34u, 16u, 1280u - 1u);
         set_bits_msb(host, 50u, 16u, 720u - 1u);
      }
   }

   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   memcpy(&pic, k_dump_vp9_conf_lf_deltas_pic[1], sizeof pic);
   memcpy(&slice, k_dump_vp9_conf_lf_deltas_slice[1], sizeof slice);
   pic.CurrPic.Index7Bits = 4u;
   pic.width = 1280u;
   pic.height = 720u;
   for (uint32_t i = 0; i < 8u; ++i) {
      pic.ref_frame_map[i].Index7Bits = 127u;
      pic.ref_frame_coded_width[i] = 0u;
      pic.ref_frame_coded_height[i] = 0u;
   }
   /* 第 0 槽是码流 found_ref 取的尺寸来源（本帧的 1280×720）；第 1 槽记参考 5。 */
   pic.ref_frame_map[0].Index7Bits = 3u;
   pic.ref_frame_coded_width[0] = 1280u;
   pic.ref_frame_coded_height[0] = 720u;
   pic.ref_frame_map[1].Index7Bits = 5u;
   pic.ref_frame_coded_width[1] = 960u;
   pic.ref_frame_coded_height[1] = 540u;
   for (uint32_t i = 0; i < 3u; ++i)
      pic.frame_refs[i].Index7Bits = 127u;
   pic.frame_refs[0].Index7Bits = 5u;

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 1u;
   in.stream_bytes = k_dump_vp9_conf_lf_deltas_stream_bytes[1];
   in.slice_cap = 1u;
   in.pic = &pic;
   in.slices = &slice;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_VP9));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      (uint32_t)sizeof(DXVA_Slice_VPx_Short));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   if (o.result != VIDEO_DEC_OK)
      fprintf(stderr, "  vp9 cross-heap frame: %s\n", f.logText);
   CHECK(f.submitCount == 1u);
   {
      uint32_t value = 0;

      /* 参考 0 的地址、行距与亮度平面大小都是导入的那一块。 */
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_ADDR_REG(0), &value) &&
            value == 0x20000000u);
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_STRIDE_Y_REG(0), &value) &&
            value == 1024u / 16u);
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_Y_SIZE_REG(0), &value) &&
            value == 1024u * 576u / 16u);
      /* 参考缩放按 960 与 1280 两种宽度：(960 << 14) / 1280；高度相同。 */
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_SCALE_HOR_REG(0), &value) &&
            value == (uint32_t)((960u << 14) / 1280u));
      CHECK(vp9_table_value(f.table, VDPU381_VP9_REF_SCALE_VER_REG(0), &value) &&
            value == (uint32_t)((540u << 14) / 720u));
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   /* 4. H.264 解码器：导入与查询都回非 0，表不变。 */
   {
      Fake h;
      memset(&h, 0, sizeof h);
      h.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder h264;
      decoder_init(&h, &h264, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&h264) == 0);
      CHECK(VideoCoreDecVp9Import(&h264, 5u, 0x20000000u, 960u, 540u, 1024u,
                                  576u, 8u) != 0);
      {
         uint64_t luma = 1;
         uint32_t width = 1, height = 1, stride = 1, aligned = 1, bits = 1;

         CHECK(VideoCoreDecVp9Query(&h264, 5u, &luma, &width, &height, &stride,
                                    &aligned, &bits) != 0);
         CHECK(luma == 1u && width == 1u && height == 1u && stride == 1u &&
               aligned == 1u && bits == 1u);
      }
      VideoCoreDecDestroy(&h264);
      CHECK(h.releaseCount == h.blockCount);
   }
}

/* 单色（4:0:0）与 10 位：三种情形各走一遍结束帧。
 *
 *   1. 单色 + NV12：交上去，色度填充回调调一次，且排在 3D → 视频的等待之前（填充在
 *      3D 上下文上提交，先于解码作业）。
 *   2. 单色而调用方没给色度填充回调：这一帧不交（REJECT、field=chroma_fill），不进
 *      内核、不置"等 IDR 帧"。
 *   3. 10 位码流配 NV12：不交（输出格式与位深不符），也不置等待；配 P010 时交上去，
 *      解码单元写紧凑 10 位、结束帧之后按位深 10 转成 P010。
 */
static void
test_h264_mono_and_ten_bit(void)
{
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream)
      return;

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;

   /* 1. 单色 + NV12。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.chroma_format_idc = 0u;

      struct VideoCoreFrameSink sink = fake_sink(&f);
      sink.chroma_fill = sink_chroma_fill;
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(f.submitCount == 1u);
      CHECK(f.chromaFillCount == 1u);
      /* 填充在 3D → 视频的等待之前：ops 里 CHROMA_FILL 排在 SYNC_BEFORE 之前。 */
      {
         unsigned fill = (unsigned)-1, before = (unsigned)-1;
         for (unsigned i = 0; i < f.opCount; ++i) {
            if (f.ops[i].kind == FAKE_OP_CHROMA_FILL && fill == (unsigned)-1)
               fill = i;
            if (f.ops[i].kind == FAKE_OP_SYNC_BEFORE && before == (unsigned)-1)
               before = i;
         }
         CHECK(fill != (unsigned)-1 && before != (unsigned)-1 && fill < before);
      }
      VideoCoreDecDestroy(&core);
   }

   /* 2. 单色而回调表里没有色度填充：不交，也不置等待。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.chroma_format_idc = 0u;

      const struct VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(f.submitCount == 0u);
      CHECK(f.chromaFillCount == 0u);
      CHECK(core.h264_rejected == 0u);
      VideoCoreDecDestroy(&core);
   }

   /* 3a. 10 位码流配 NV12：不交，也不置等待。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.bit_depth_luma_minus8 = 2u;
      pic.bit_depth_chroma_minus8 = 2u;

      const struct VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(f.submitCount == 0u);
      CHECK(core.h264_rejected == 0u);
      VideoCoreDecDestroy(&core);
   }

   /* 3b. 10 位码流配 P010：交上去，紧凑面按位深 10 转成 P010。目标行距取紧凑 10 位
    * 的一行（320 × 10 / 8 = 400，按 64 对齐到 448）。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                   (uint32_t)DXGIF_P010);
      CHECK(VideoCoreDecBuild(&core) == 0);
      f.targetCompact = 1;
      f.targetDxgi = (uint32_t)DXGIF_P010;
      f.targetStride = 448u;
      h264_write_stream(&f, 0u, stream, k_dump_h264_main_stream_bytes[0]);
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.bit_depth_luma_minus8 = 2u;
      pic.bit_depth_chroma_minus8 = 2u;

      const struct VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(f.submitCount == 1u);
      CHECK(f.convertCount == 1u);
      CHECK(f.convertBits == 10u);
      CHECK(f.chromaFillCount == 0u);
      /* 10 位 H.264 的参考是紧凑面：SetLuma 不得把表里的项覆写成应用 P010 的地址。 */
      {
         const DXVA_PicParams_H264 *vec =
            (const DXVA_PicParams_H264 *)k_dump_h264_main_pic[0];
         const uint32_t idx = (uint32_t)vec->CurrPic.bPicEntry & 0x7fu;
         const SurfaceEntry before = core.h264_table.entry[idx];

         CHECK(core.h264_table.entry[idx].used);
         CHECK(VideoCoreDecSurfaceSetLuma(&core, idx, 0x12340000u) == 0);
         CHECK(memcmp(&before, &core.h264_table.entry[idx], sizeof before) == 0);
         CHECK(core.h264_table.entry[idx].lumaGpu != 0x12340000u);
      }
      VideoCoreDecDestroy(&core);
   }

   free(stream);
}

/* ---- 选作业槽：轮转、等待、设备丢失传播 ---- */

static void
test_pick_slot(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   /* 四槽轮转 0→1→2→3→0→1：前四步选空闲槽；四槽全忙后选最早完成的一槽、
    * CPU 等它的栅栏并回收，成功时 wait_fence 保持 0、槽号是回收后的槽。 */
   f.fence = 0u;
   static const uint64_t fences[6] = { 10u, 20u, 30u, 40u, 50u, 60u };
   for (uint32_t step = 0u; step < 6u; ++step) {
      const unsigned waitsBefore = f.waitCount;
      const unsigned opsBefore = f.opCount;
      uint32_t slot = 99u;
      uint64_t waitFence = 99u;
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      const uint32_t expectedSlot = step < 4u ? step : step - 4u;
      CHECK(r == 0);
      CHECK(slot == expectedSlot);
      if (step < 4u) {
         CHECK(f.waitCount == waitsBefore);
         CHECK(waitFence == 0u);
      } else {
         const uint64_t expectedWait = fences[step - 4u];
         bool sawWait = false;
         CHECK(f.waitCount == waitsBefore + 1u);
         CHECK(waitFence == 0u);
         for (unsigned i = opsBefore;
              i < f.opCount && i < (unsigned)FAKE_MAX_OPS; ++i)
            sawWait = sawWait || (f.ops[i].kind == FAKE_OP_CPU_WAIT &&
                                  f.ops[i].arg == expectedWait);
         CHECK(sawWait);
      }
      CHECK(JobSlotCommit(core.ring, slot, fences[step]));
   }

   /* 四槽全忙且等待失败：返回值原样传播、*out_wait_fence 是等的那一槽。 */
   JobSlotRingInit(core.ring);
   CHECK(JobSlotCommit(core.ring, 0u, 0x111u));
   CHECK(JobSlotCommit(core.ring, 1u, 0x222u));
   CHECK(JobSlotCommit(core.ring, 2u, 0x333u));
   CHECK(JobSlotCommit(core.ring, 3u, 0x444u));
   f.waitResult = -EIO;
   {
      const unsigned waitsBefore = f.waitCount;
      const unsigned lostBefore = f.lostCount;
      uint32_t slot = 0xAAu;
      uint64_t waitFence = 0xBBu;
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      CHECK(r == -EIO);
      CHECK(waitFence == 0x111u);
      CHECK(f.waitCount == waitsBefore + 1u);
      CHECK(f.lostCount == lostBefore);
   }

   /* 等待回 -ENODEV：返回 -ENODEV、wait_fence 是等的那一槽，设备丢失经
    * core->lost 上报一次（原因取等待的调用点 "job-slot"）。 */
   f.waitResult = -ENODEV;
   {
      const unsigned waitsBefore = f.waitCount;
      const unsigned lostBefore = f.lostCount;
      uint32_t slot = 0xAAu;
      uint64_t waitFence = 0xBBu;
      f.lostReason[0] = '\0';
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      CHECK(r == -ENODEV);
      CHECK(waitFence == 0x111u);
      CHECK(f.waitCount == waitsBefore + 1u);
      CHECK(f.lostCount == lostBefore + 1u);
      CHECK(strcmp(f.lostReason, "job-slot") == 0);
   }
   f.waitResult = 0u;

   /* 栅栏读到饱和值：不选槽、wait_fence 是饱和值、回 -ENODEV 并上报
    * "video-fence"。 */
   f.fence = UINT64_MAX;
   {
      const unsigned lostBefore = f.lostCount;
      uint32_t slot = 0xAAu;
      uint64_t waitFence = 0u;
      const int r = VideoCoreDecPickSlot(&core, &slot, &waitFence);
      CHECK(r == -ENODEV);
      CHECK(waitFence == UINT64_MAX);
      CHECK(f.lostCount == lostBefore + 1u);
      CHECK(strcmp(f.lostReason, "video-fence") == 0);
   }

   f.fence = 0u;
   JobSlotRingInit(core.ring);
   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 选作业槽的空指针负测：必选出参为空时回 -EINVAL，不解引用、不改写其它出参、
 * 不碰设备（不等栅栏、不读栅栏、不上报丢失）。 */
static void
test_pick_slot_null_args(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   uint32_t slot = 0xAAu;
   uint64_t waitFence = 0xBBu;
   const unsigned opsBefore = f.opCount;
   const unsigned waitsBefore = f.waitCount;
   const unsigned lostBefore = f.lostCount;

   CHECK(VideoCoreDecPickSlot(&core, NULL, &waitFence) == -EINVAL);
   CHECK(waitFence == 0xBBu);
   CHECK(VideoCoreDecPickSlot(&core, &slot, NULL) == -EINVAL);
   CHECK(slot == 0xAAu);
   CHECK(VideoCoreDecPickSlot(&core, NULL, NULL) == -EINVAL);
   CHECK(VideoCoreDecPickSlot(NULL, &slot, &waitFence) == -EINVAL);
   CHECK(slot == 0xAAu);
   CHECK(waitFence == 0xBBu);
   CHECK(f.opCount == opsBefore);
   CHECK(f.waitCount == waitsBefore);
   CHECK(f.lostCount == lostBefore);

   /* 两个出参都有效时照常选槽，出参在入口先清 0。 */
   slot = 0xAAu;
   waitFence = 0xBBu;
   CHECK(VideoCoreDecPickSlot(&core, &slot, &waitFence) == 0);
   CHECK(slot < (uint32_t)JOB_SLOT_COUNT);
   CHECK(waitFence == 0u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* ---- 灰色错误参考面（core_gray_build）：字节内容、布局与失败安全 ---- */

static void
check_gray_bytes_8(const uint8_t *host, uint64_t bytes)
{
   CHECK(host != NULL);
   if (!host)
      return;
   for (uint64_t i = 0u; i < bytes; ++i) {
      if (host[i] != 0x80u) {
         CHECK(host[i] == 0x80u);
         return;
      }
   }
}

/* 10 位紧凑灰面：每个样本 512（位 9 置 1），按低位在前的位串排：亮度 height 行、
 * 色度 height/2 行，每行 width 个样本；行尾到 stride 的填充与有效区之后的尾部为 0。 */
static void
check_gray_bytes_10(const uint8_t *host, uint64_t bytes, uint32_t width,
                    uint32_t stride, uint32_t height)
{
   CHECK(host != NULL);
   if (!host)
      return;
   uint8_t *expected = (uint8_t *)calloc(1u, (size_t)stride);
   CHECK(expected != NULL);
   if (!expected)
      return;
   for (uint32_t x = 0u; x < width; ++x) {
      const uint32_t bit = x * 10u + 9u;
      expected[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
   }
   uint32_t badRows = 0u;
   for (uint32_t plane = 0u; plane < 2u; ++plane) {
      const uint32_t rows = plane == 0u ? height : height / 2u;
      const uint8_t *base = host + (uint64_t)stride * (uint64_t)height * plane;
      for (uint32_t y = 0u; y < rows; ++y) {
         const uint8_t *row = base + (uint64_t)stride * y;
         if (memcmp(row, expected, (size_t)stride) != 0)
            ++badRows;
      }
   }
   CHECK(badRows == 0u);
   const uint64_t used = (uint64_t)stride * height +
                         (uint64_t)stride * (height / 2u);
   bool tailZero = true;
   for (uint64_t i = used; i < bytes; ++i)
      tailZero = tailZero && host[i] == 0u;
   CHECK(tailZero);
   free(expected);
}

static void
test_gray_build(void)
{
   const unsigned grayLumaIdx = 1u + 2u * (unsigned)JOB_SLOT_COUNT;

   /* 1. H.264 8 位 NV12：建解码器时建灰面，两个平面与对齐余量全写 0x80。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      const uint32_t width = 320u, height = 240u;
      struct VfmtLayout surf;
      memset(&surf, 0, sizeof surf);
      vfmtComputeLayout(vfmtGetInfo((uint32_t)DXGIF_NV12), width, height, 1, 1,
                        &surf);
      const uint64_t stride = surf.row_pitch;
      const uint32_t aligned = surf.aligned_height;
      const uint64_t bytes =
         vfmtAlignUp(stride * (uint64_t)aligned * 3u / 2u, 4096);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, width,
                   height, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.gray_bit_depth == 8u);
      CHECK(core.gray_stride == (uint32_t)stride);
      CHECK(core.gray_height == aligned);
      CHECK(f.blockCount == grayLumaIdx + 2u);
      CHECK(f.blocks[grayLumaIdx].bytes == bytes);
      CHECK(f.blocks[grayLumaIdx].node == &g_node_home);
      CHECK(core.gray_luma.size == bytes);
      CHECK(core.gray_luma.va == f.blocks[grayLumaIdx].va);
      CHECK(core.gray_luma.res == f.blocks[grayLumaIdx].host);
      CHECK(core.gray_colmv.size == vfmtAlignUp(core.colmv_size, 4096));
      CHECK(core.gray_colmv.va == f.blocks[grayLumaIdx + 1u].va);
      CHECK(f.blocks[grayLumaIdx + 1u].node == &g_node_home);
      check_gray_bytes_8((const uint8_t *)f.blocks[grayLumaIdx].host, bytes);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 2. HEVC Main10 10 位 P010 紧凑布局：Y 与 UV 都按样本 512 的位串写，尺寸与
    * 对齐取 vfmtComputeLayout(P010) 的 compact_pitch / aligned_height。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      const uint32_t width = 320u, height = 240u;
      struct VfmtLayout surf;
      memset(&surf, 0, sizeof surf);
      vfmtComputeLayout(vfmtGetInfo((uint32_t)DXGIF_P010), width, height, 1, 1,
                        &surf);
      const uint64_t stride = surf.compact_pitch;
      const uint32_t aligned = surf.aligned_height;
      const uint64_t bytes =
         vfmtAlignUp(stride * (uint64_t)aligned * 3u / 2u, 4096);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10,
                   width, height, (uint32_t)DXGIF_P010);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.gray_bit_depth == 10u);
      CHECK(core.gray_stride == (uint32_t)stride);
      CHECK(core.gray_height == aligned);
      CHECK(f.blockCount == grayLumaIdx + 2u);
      CHECK(f.blocks[grayLumaIdx].bytes == bytes);
      CHECK(core.gray_luma.size == bytes);
      CHECK(core.gray_luma.va == f.blocks[grayLumaIdx].va);
      CHECK(core.gray_colmv.size == vfmtAlignUp(core.colmv_size, 4096));
      CHECK(core.gray_colmv.va == f.blocks[grayLumaIdx + 1u].va);
      check_gray_bytes_10((const uint8_t *)f.blocks[grayLumaIdx].host, bytes,
                          width, (uint32_t)stride, aligned);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3a. 灰面亮度块分配失败：建解码器仍成功（灰面不建），安全回退到"无灰面"，
    * 不遗留块也不影响其余块。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.failAllocAt = (int)grayLumaIdx + 1; /* 第 10 次建块 = 灰面亮度块 */
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.built == 1);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx);
      CHECK(strstr(f.logText, "gray error reference build failed") != NULL);
      CHECK(strstr(f.logText, "field=bytes") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3b. 灰面 colmv 分配失败：已建的亮度块被放掉，灰面整体记为没建成。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.failAllocAt = (int)grayLumaIdx + 2; /* 第 11 次建块 = 灰面 colmv 块 */
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.built == 1);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx + 1u);
      CHECK(f.releaseCount == 1u);
      CHECK(strstr(f.logText, "gray error reference colmv build failed") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3c. 灰面亮度块地址超过 4 GiB：按失败处理并放掉这一块。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.highVaAt = (int)grayLumaIdx + 1;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx + 1u);
      CHECK(f.releaseCount == 1u);
      CHECK(f.releasedVa[0] == 0x100000000ull);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3d. 灰面映射失败：两块都放掉、灰面记为没建成（建解码器仍成功）。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.failMapAt = 5; /* 四个私有表各映射一次，第 5 次是灰面亮度块 */
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 320u, 240u,
                   (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(core.built == 1);
      CHECK(core.gray_bit_depth == 0u);
      CHECK(core.gray_luma.res == NULL && core.gray_luma.va == 0u);
      CHECK(core.gray_colmv.res == NULL && core.gray_colmv.va == 0u);
      CHECK(f.blockCount == grayLumaIdx + 2u);
      CHECK(f.releaseCount == 2u);
      CHECK(strstr(f.logText, "gray error reference map failed") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }
}

/* ---- 一帧的收尾（core_after_decode / outcome_of_post）：五种结局 ---- */

static VideoCoreDecOutcome
h264_end_frame_once(Fake *f, struct VideoCoreDecoder *core, uint32_t depth_minus8)
{
   VideoCoreDecOutcome o;
   memset(&o, 0, sizeof o);
   o.result = VIDEO_DEC_REJECTED;
   o.stage = "EndFrame";
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (!stream)
      return o;
   h264_write_stream(f, 0u, stream, k_dump_h264_main_stream_bytes[0]);

   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];
   VideoCoreFrameIn in;
   h264_frame0_input(&in, &pic, &qm, slices);
   pic.bit_depth_luma_minus8 = (UCHAR)depth_minus8;
   pic.bit_depth_chroma_minus8 = (UCHAR)depth_minus8;
   const VideoCoreFrameSink sink = fake_sink(f);
   o = VideoCoreDecEndFrame(core, &in, &sink);
   free(stream);
   return o;
}

static void
test_post_outcomes(void)
{
   /* 1. 正常完成：OK / "EndFrame"，记栅栏值。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 0u);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(o.stage != NULL && strcmp(o.stage, "EndFrame") == 0);
      CHECK(f.submitCount == 1u);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.recordCount == 1u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 2. 3D 同步等待失败（sync_after 没排上、CPU/bindings 等到失败回 -EIO）：
    * FAILED / "video->3D"，提交已成功并记栅栏值。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.syncAfterFail = 1;
      f.waitResult = -EIO;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 0u);
      CHECK(o.result == VIDEO_DEC_FAILED);
      CHECK(o.stage != NULL && strcmp(o.stage, "video->3D") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.syncAfterCount == 1u);
      CHECK(f.waitCount == 1u);
      CHECK(f.recordCount == 1u);
      CHECK(f.lostCount == 0u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 3. 设备丢失（等待回 -ENODEV）：DEVICE_LOST / "video->3D"，经 sink->lost 上报。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.syncAfterFail = 1;
      f.waitResult = -ENODEV;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 0u);
      CHECK(o.result == VIDEO_DEC_DEVICE_LOST);
      CHECK(o.stage != NULL && strcmp(o.stage, "video->3D") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.recordCount == 1u);
      CHECK(f.lostCount == 1u);
      CHECK(strcmp(f.lostReason, "video->3D") == 0);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 4. 10 位紧凑区转 P010 失败（sink->convert 回非 0）：FAILED / "P010"。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u,
                   1088u, (uint32_t)DXGIF_P010);
      CHECK(VideoCoreDecBuild(&core) == 0);
      f.targetCompact = 1;
      f.targetDxgi = (uint32_t)DXGIF_P010;
      f.targetStride = 448u;
      f.targetHeightAligned = 256u;
      f.convertResult = -1;
      const VideoCoreDecOutcome o = h264_end_frame_once(&f, &core, 2u);
      CHECK(o.result == VIDEO_DEC_FAILED);
      CHECK(o.stage != NULL && strcmp(o.stage, "P010") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.convertCount == 1u);
      CHECK(f.convertBits == 10u);
      CHECK(f.recordCount == 1u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* 5. 旧格式 native_copy 失败：FAILED / "native-copy"。 */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      f.submitResult = VIDEO_SUBMIT_OK;
      f.nativeCopyResult = -1;
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core,
                          (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u, 352u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
      CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);

      DXVA_PicParams_MPEG4_PART2 pp;
      DXVA_SliceInfo slice;
      VideoCoreFrameIn in;
      memset(&pp, 0, sizeof pp);
      pp.vop_coded = 1u;
      pp.vop_coding_type = 1u;
      pp.vop_width = 544u;
      pp.vop_height = 352u;
      pp.vop_quant = 6u;
      pp.wDecodedPictureIndex = 1u;
      pp.wForwardRefPictureIndex = 0u;
      pp.wBackwardRefPictureIndex = 0xFFFFu;
      pp.vop_fcode_forward = 2u;
      memset(&slice, 0, sizeof slice);
      slice.dwSliceDataLocation = 0u;
      slice.wMBbitOffset = 45u;
      memset(&in, 0, sizeof in);
      in.slot = 0u;
      in.stream_bytes = 2048u;
      in.slice_cap = 544u;
      in.pic = &pp;
      in.slices = &slice;
      legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2),
                           false, (uint32_t)sizeof(DXVA_SliceInfo), 1u,
                           in.stream_bytes);
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_FAILED);
      CHECK(o.stage != NULL && strcmp(o.stage, "native-copy") == 0);
      CHECK(o.fence == f.submittedFence);
      CHECK(f.submitCount == 1u);
      CHECK(f.nativeCopyCount == 1u);
      CHECK(f.recordCount == 1u);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }
}

/* ---- 表面改记（VideoCoreDecSurfaceSetLuma）：拒收与真实提交的写表寄存器 ---- */

static void
test_surface_set_luma_submit(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   /* 空对象与没建成/没初始化的解码器：回 -EINVAL。 */
   CHECK(VideoCoreDecSurfaceSetLuma(NULL, 3u, 0x12340000u) == -EINVAL);
   {
      struct VideoCoreDecoder unbuilt;
      memset(&unbuilt, 0, sizeof unbuilt);
      CHECK(VideoCoreDecSurfaceSetLuma(&unbuilt, 3u, 0x12340000u) == -EINVAL);
   }

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(h264_decode_with_surfaces(&f, &core, 0u, 0u, 3u, 0xFFu));
   CHECK(f.submitCount == 1u);
   CHECK(core.h264_table.entry[3].used);

   /* luma 为 0、超过 32 位、越界号、没有记入的槽位都拒收且表不变。 */
   const SurfaceEntry before = core.h264_table.entry[3];
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0u) == -EINVAL);
   CHECK(memcmp(&before, &core.h264_table.entry[3], sizeof before) == 0);
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0x100000000ull) == -EINVAL);
   CHECK(memcmp(&before, &core.h264_table.entry[3], sizeof before) == 0);
   CHECK(VideoCoreDecSurfaceSetLuma(
            &core, (uint32_t)d3d10umd_viddec::SURFACE_COUNT, 0x12340000u) ==
         -EINVAL);
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 9u, 0x12340000u) == -EINVAL);
   CHECK(!core.h264_table.entry[9].used);
   CHECK(memcmp(&before, &core.h264_table.entry[3], sizeof before) == 0);

   /* 32 位上界可记，再改记成后面提交要核的地址。 */
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0xFFFFFFFFu) == 0);
   CHECK(core.h264_table.entry[3].lumaGpu == 0xFFFFFFFFu);
   CHECK(VideoCoreDecSurfaceSetLuma(&core, 3u, 0x12340000u) == 0);
   CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);

   /* 下一帧以 3 为参考：真实提交的写表里 reg164（参考 0 亮度地址）是改记后的
    * 0x12340000，不是旧的 TARGET_LUMA 或上一步的 0xFFFFFFFF。 */
   uint8_t *stream = h264_main_frame0_stream();
   CHECK(stream != NULL);
   if (stream) {
      h264_write_stream(&f, 1u, stream, k_dump_h264_main_stream_bytes[0]);
      DXVA_PicParams_H264 pic;
      DXVA_Qmatrix_H264 qm;
      DXVA_Slice_H264_Short slices[4];
      VideoCoreFrameIn in;
      h264_frame0_input(&in, &pic, &qm, slices);
      pic.CurrPic.bPicEntry = 1u;
      memset(pic.RefFrameList, 0xFF, sizeof pic.RefFrameList);
      pic.RefFrameList[0].bPicEntry = 3u;
      in.slot = 1u;
      in.frame = 1u;
      const VideoCoreFrameSink sink = fake_sink(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      CHECK(o.result == VIDEO_DEC_OK);
      CHECK(o.stage != NULL && strcmp(o.stage, "EndFrame") == 0);
      CHECK(f.submitCount == 2u);
      CHECK(table_reg(&f.table, VDPU381_REG_REF_BASE / 4u) == 0x12340000u);
      CHECK(core.h264_table.entry[3].lumaGpu == 0x12340000u);
      free(stream);
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* ------------------------------------------------------------------ */
/* 私有表与 VP9 上下文块的静态首写、提交绑定的 node_bindings            */
/* ------------------------------------------------------------------ */

static unsigned
fake_count_op(const Fake *f, uint8_t kind, uint64_t arg)
{
   unsigned count = 0u;

   for (unsigned i = 0u; i < f->opCount; ++i) {
      if (f->ops[i].kind == kind && f->ops[i].arg == arg)
         ++count;
   }
   return count;
}

/* HEVC 的每槽私有表首次写成 vcodec_hevc_priv_init 的同一份字节（CABAC 表），四份；
 * VP9 的上下文块首次写成 vcodec_vp9_ctx_init 的缺省表。两次写都经纹理映射，解映射
 * 的种类必须是 VCORE_MAP_TEXTURE（core_priv_write 与 core_vp9_ctx_init 的配对）。
 * 同时核 VideoCoreDecBindings 的 node_bindings：公共层先填的槽、环与宽高保留，kmod
 * 有关的六项由接点按节点填。 */
static void
test_priv_init_and_vp9_ctx(void)
{
   /* ---- HEVC Main10 320×240 ---- */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_HEVC_MAIN10, 320u,
                   240u, (uint32_t)DXGIF_P010);
      CHECKV(VideoCoreDecBuild(&core) == 0);
      CHECKV(core.built == 1);

      unsigned textureUnmaps = 0u;
      for (unsigned i = 0u; i < f.unmapCount && i < (unsigned)FAKE_MAX_MAPS; ++i) {
         if (f.unmapKind[i] == (uint32_t)VCORE_MAP_TEXTURE)
            ++textureUnmaps;
      }
      CHECKV(textureUnmaps == (unsigned)JOB_SLOT_COUNT,
            "%u texture unmaps after the HEVC build, want %u (one per private "
            "table write)", textureUnmaps, (unsigned)JOB_SLOT_COUNT);

      for (unsigned slot = 0u; slot < (unsigned)JOB_SLOT_COUNT; ++slot) {
         const unsigned idx = 1u + 2u * slot + 1u;
         CHECKV(idx < f.blockCount, "HEVC block %u missing", idx);
         if (idx >= f.blockCount || f.blocks[idx].host == NULL)
            continue;
         CHECKV(f.blocks[idx].bytes == VCODEC_HEVC_PRIV_SIZE,
               "HEVC priv block %u is %llu bytes, want %u", idx,
               (unsigned long long)f.blocks[idx].bytes,
               (unsigned)VCODEC_HEVC_PRIV_SIZE);
         uint8_t *want =
            (uint8_t *)malloc((size_t)f.blocks[idx].bytes);
         if (want == NULL)
            continue;
         memset(want, 0xA5, (size_t)f.blocks[idx].bytes);
         CHECKV(vcodec_hevc_priv_init(want, (uint32_t)f.blocks[idx].bytes, NULL) ==
                  VCODEC_HEVC_OK,
               "the HEVC priv_init baseline is rejected");
         CHECKV(memcmp(f.blocks[idx].host, want, (size_t)f.blocks[idx].bytes) == 0,
               "HEVC priv block %u does not hold the priv_init tables", idx);
         free(want);
      }

      /* 提交绑定：公共层填的环、槽号与节点项都在。 */
      SubmitBindings b;
      CHECKV(VideoCoreDecBindings(&core, &b),
            "VideoCoreDecBindings refused a built decoder");
      CHECKV(b.ring == &core.ring && b.slot_count == (uint32_t)JOB_SLOT_COUNT,
            "the bindings lost the public fields (ring %p slots %u), want %p and %u",
            (void *)b.ring, (unsigned)b.slot_count, (void *)&core.ring,
            (unsigned)JOB_SLOT_COUNT);
      CHECKV(b.kmod_dev == (struct pan_kmod_dev *)(void *)&g_node_home &&
               b.hcontext == 0x4000u && b.cmd_buf_va == 0x5000u &&
               b.cmd_buf_bytes == 0x6000u,
            "node_bindings was not applied to the bindings (dev %p hcontext 0x%llx "
            "va 0x%llx bytes 0x%llx)",
            (void *)b.kmod_dev, (unsigned long long)b.hcontext,
            (unsigned long long)b.cmd_buf_va, (unsigned long long)b.cmd_buf_bytes);

      VideoCoreDecDestroy(&core);
      CHECKV(f.releaseCount == f.blockCount);
   }

   /* ---- VP9 profile 0 1280×720 ---- */
   {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP9_PROFILE0, 1280u,
                   720u, (uint32_t)DXGIF_NV12);
      CHECKV(VideoCoreDecBuild(&core) == 0);
      CHECKV(core.built == 1);

      unsigned textureUnmaps = 0u;
      for (unsigned i = 0u; i < f.unmapCount && i < (unsigned)FAKE_MAX_MAPS; ++i) {
         if (f.unmapKind[i] == (uint32_t)VCORE_MAP_TEXTURE)
            ++textureUnmaps;
      }
      CHECKV(textureUnmaps == 1u,
            "%u texture unmaps after the VP9 build, want 1 (the context block)",
            textureUnmaps);

      unsigned ctxIdx = 0u, found = 0u;
      for (unsigned i = 0u; i < f.blockCount; ++i) {
         if (f.blocks[i].bytes == (uint64_t)VCODEC_VP9_CTX_SIZE) {
            ctxIdx = i;
            ++found;
         }
      }
      CHECKV(found == 1u, "%u VP9 context blocks of %u bytes, want 1", found,
            (unsigned)VCODEC_VP9_CTX_SIZE);
      if (found == 1u && f.blocks[ctxIdx].host != NULL) {
         uint8_t *want = (uint8_t *)malloc((size_t)VCODEC_VP9_CTX_SIZE);
         if (want != NULL) {
            VCODEC_LAYOUT_ERROR err;
            memset(&err, 0, sizeof err);
            memset(want, 0xA5, (size_t)VCODEC_VP9_CTX_SIZE);
            CHECKV(vcodec_vp9_ctx_init(want, (uint32_t)VCODEC_VP9_CTX_SIZE, &err) ==
                     VCODEC_VP9_CTX_OK,
                  "the VP9 ctx_init baseline is rejected");
            CHECKV(memcmp(f.blocks[ctxIdx].host, want,
                         (size_t)VCODEC_VP9_CTX_SIZE) == 0,
                  "the VP9 context block does not hold the default tables");
            free(want);
         }
      }

      VideoCoreDecDestroy(&core);
      CHECKV(f.releaseCount == f.blockCount);
   }
}

/* ------------------------------------------------------------------ */
/* 表面号表按亮度地址清项（VideoCoreDecSurfaceClearLuma 的 H.264 一支） */
/* ------------------------------------------------------------------ */

static void
test_surface_clear_luma(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECKV(VideoCoreDecBuild(&core) == 0);

   /* 3 号作当前帧解一帧：表面表记入它的亮度地址。 */
   CHECKV(h264_decode_with_surfaces(&f, &core, 0u, 0u, 3u, 0xFFu));
   CHECKV(core.h264_table.entry[3].used);
   const uint64_t luma3 = core.h264_table.entry[3].lumaGpu;

   VideoCoreDecSurfaceClearLuma(&core, luma3, "test");
   CHECKV(!core.h264_table.entry[3].used && core.h264_table.entry[3].lumaGpu == 0u,
         "the entry of CurrPic 3 is still in the table after clearing luma 0x%llx",
         (unsigned long long)luma3);

   /* 亮度地址 0 不清项（调用方没给地址）。 */
   const SurfaceEntry before9 = core.h264_table.entry[9];
   VideoCoreDecSurfaceClearLuma(&core, 0u, "test");
   CHECKV(memcmp(&before9, &core.h264_table.entry[9], sizeof before9) == 0,
         "clearing luma 0 changed the surface table");

   VideoCoreDecDestroy(&core);
   CHECKV(f.releaseCount == f.blockCount);
}

/* ------------------------------------------------------------------ */
/* AV1 第二帧先取回在途作业的 CDF（av1_drain）                          */
/* ------------------------------------------------------------------ */

/* 第一帧提交之后在途记录挂着（pending.active、fence = 1）。第二帧在组装之前先
 * av1_drain：CPU 等作业上下文到 pending 的栅栏（同一段点的又一次等待），再从作业块
 * 的 CDF 输出区取回副本；少了这一次等与映射，副本永远是旧的。 */
static void
test_av1_pending_drain(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_OK;
   f.varyingFence = 1;
   f.commitSlots = 0;
   f.targetStride = k_dump_av1_1_b8_01_size_66x66_stride;
   f.targetHeightAligned = k_dump_av1_1_b8_01_size_66x66_height_aligned;
   f.targetDxgi = (uint32_t)DXGIF_NV12;

   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 66u, 66u,
                (uint32_t)DXGIF_NV12);
   CHECKV(VideoCoreDecBuild(&core) == 0);

   const uint32_t bytes = k_dump_av1_1_b8_01_size_66x66_stream_bytes[0];

   /* 第 0 槽与第 1 槽各写一份真实码流。 */
   for (unsigned slot = 0u; slot < 2u; ++slot) {
      CHECKV(slot < f.blockCount && f.blocks[slot].host != NULL);
      if (slot < f.blockCount && f.blocks[slot].host != NULL &&
          f.blocks[slot].bytes >= bytes)
         memcpy(f.blocks[slot].host,
                k_dump_av1_1_b8_01_size_66x66_stream_data +
                   k_dump_av1_1_b8_01_size_66x66_stream_off[0],
                bytes);
   }

   const DXVA_PicParams_AV1 *pp =
      (const DXVA_PicParams_AV1 *)k_dump_av1_1_b8_01_size_66x66_pic[0];
   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 0u;
   in.stream_bytes = bytes;
   in.slice_cap = k_dump_av1_1_b8_01_size_66x66_tile_count[0];
   in.pic = pp;
   in.slices = (void *)k_dump_av1_1_b8_01_size_66x66_tiles[0];
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_SLICE_CONTROL,
                      k_dump_av1_1_b8_01_size_66x66_tile_count[0] *
                         (uint32_t)sizeof(DXVA_Tile_AV1));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, bytes);

   const VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o0 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECKV(o0.result == VIDEO_DEC_OK && f.submitCount == 1u);
   if (f.submitCount != 1u) {
      VideoCoreDecDestroy(&core);
      return;
   }
   const uint64_t pendingFence = f.submittedFence;
   const unsigned waitsAtFence =
      fake_count_op(&f, FAKE_OP_CPU_WAIT, pendingFence);

   /* 第二帧：组装之前先取回上一帧的 CDF（av1_drain 在作业上下文上再等一次同一段
    * 点）。 */
   in.slot = 1u;
   in.frame = 1u;
   const unsigned mapsBefore = f.mapCount;
   const VideoCoreDecOutcome o1 = VideoCoreDecEndFrame(&core, &in, &sink);

   CHECKV(fake_count_op(&f, FAKE_OP_CPU_WAIT, pendingFence) == waitsAtFence + 1u,
         "the second AV1 frame did not wait again at pending fence %llu (the "
         "pending CDF was not drained)",
         (unsigned long long)pendingFence);
   CHECKV(f.mapCount > mapsBefore,
         "the second AV1 frame mapped nothing (the CDF output block is not read "
         "back)");
   (void)o1;

   VideoCoreDecDestroy(&core);
   CHECKV(f.releaseCount == f.blockCount);
}

int
main(void)
{
   test_h264_build_destroy();
   test_h264_one_frame();
   test_h264_mono_and_ten_bit();
   test_pick_slot();
   test_pick_slot_null_args();
   test_gray_build();
   test_post_outcomes();
   test_surface_set_luma_submit();
   test_h264_slice_errors();
   test_surface_set_luma();
   test_priv_init_and_vp9_ctx();
   test_surface_clear_luma();
   test_vp9_import();
   test_rebind();
   test_rebind_unbind();
   test_rebind_av1_pending();
   test_av1_pending_drain();
   test_h264_submit_failure();
   test_device_lost();
   test_hevc_missing_gray();
   test_av1_build();

   if (g_failures != 0) {
      fprintf(stderr, "rkvcore_decode: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("rkvcore_decode: all checks passed\n");
   return 0;
}
