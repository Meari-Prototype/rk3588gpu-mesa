/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_jpeg_test.cpp --
 *    解码器公共层 JPEG 类格式（rkjpegd）的 PC 单测，从 vcore_decode_test.cpp 的第 8 节
 *    "JPEG（rkjpegd）"原样搬来；假的接点表与共用的帮手在 vcore_decode_test.h。
 *
 *      1. JPEG（rkjpegd）建与拆：六个 profile 的四个作业槽各一块码流（缓冲信息的
 *         上界加补 EOI 的 16 字节）与一块 4,096 字节辅助块，尺寸界与 node_job 的
 *         核对，堆大小的算式；一帧 testorig.jpg 的次序（target、sync_before、
 *         submit、sync_after、record）、写表单元 5 与格式 0x300、与直接调库逐字节
 *         相同、码流缺 EOI 的补写与 D 级日志、灰度图的 chroma_fill 次序与失败、
 *         YUY2 的输出描述、库拒绝与回调表缺 chroma_fill 的拒绝。
 *
 *    构建：src/rockchip/vcore/meson.build 的 rkvcore_decode_jpeg（仅 x64 host）。链
 *    idep_rkvcore（公共层的实体与寄存器库）。
 * 文档：VID-D11V-JPEG
 */
#include "vcore_decode_test.h"

/* ---- 8. JPEG（rkjpegd） ---- */

/* 真实输入：testorig.jpg 的两张 DQT（Z 字形次序，表号 0、1；与寄存器库单测、JPEG
 * 状态单测同一份数据）。 */
static const uint16_t jpg_testorig_q0[64] = { 8, 6, 6, 7, 6, 5, 8, 7, 7, 7, 9, 9, 8, 10, 12, 20, 13, 12, 11, 11, 12, 25, 18, 19, 15, 20, 29, 26, 31, 30, 29, 26, 28, 28, 32, 36, 46, 39, 32, 34, 44, 35, 28, 28, 40, 55, 41, 44, 48, 49, 52, 52, 52, 31, 39, 57, 61, 56, 50, 60, 46, 51, 52, 50 };
static const uint16_t jpg_testorig_q1[64] = { 9, 9, 9, 12, 11, 12, 24, 13, 13, 24, 50, 33, 28, 33, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50 };

/* 真实输入：testorig.jpg 的前 623 字节（SOI 到 SOS 段末，熵编码段之前）。 */
static const uint8_t jpg_testorig_head[623] = {
   0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
   0x00, 0x01, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x08, 0x06, 0x06, 0x07, 0x06, 0x05, 0x08,
   0x07, 0x07, 0x07, 0x09, 0x09, 0x08, 0x0A, 0x0C, 0x14, 0x0D, 0x0C, 0x0B, 0x0B, 0x0C, 0x19, 0x12,
   0x13, 0x0F, 0x14, 0x1D, 0x1A, 0x1F, 0x1E, 0x1D, 0x1A, 0x1C, 0x1C, 0x20, 0x24, 0x2E, 0x27, 0x20,
   0x22, 0x2C, 0x23, 0x1C, 0x1C, 0x28, 0x37, 0x29, 0x2C, 0x30, 0x31, 0x34, 0x34, 0x34, 0x1F, 0x27,
   0x39, 0x3D, 0x38, 0x32, 0x3C, 0x2E, 0x33, 0x34, 0x32, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x09, 0x09,
   0x09, 0x0C, 0x0B, 0x0C, 0x18, 0x0D, 0x0D, 0x18, 0x32, 0x21, 0x1C, 0x21, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
   0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0xFF, 0xC0,
   0x00, 0x11, 0x08, 0x00, 0x95, 0x00, 0xE3, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
   0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
   0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
   0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
   0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23,
   0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17,
   0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A,
   0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A,
   0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
   0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
   0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
   0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5,
   0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1,
   0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03,
   0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
   0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00,
   0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
   0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
   0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15,
   0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27,
   0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
   0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
   0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,
   0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4,
   0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2,
   0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
   0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00,
};

/* testorig.jpg 的全长 5,770 字节，SOS 标记在 609，熵编码段从 623 起。 */
enum {
   JPEG_TESTORIG_LEN = 5770u,
   JPEG_TESTORIG_SOS = 609u,
   JPEG_TESTORIG_CAP = 5800u,
};

/* 一帧的 JPEG 输入：DXVA 的三个结构（霍夫曼表本组不交，库用附录 K 的缺省表）与
 * 码流块的内容。 */
struct JpegFixture {
   DXVA_PicParams_MJPEG    pp;
   DXVA_QMatrix_MJPEG      qm;
   DXVA_HuffmanTable_MJPEG huff;
   uint8_t                 stream[JPEG_TESTORIG_CAP];
};

/* testorig.jpg 的一帧：227×149、4:2:0、基线 8 位、两张 DQT；qm 为假时不交量化矩阵。
 * 码流从 SOI 起交整份文件（[J] 第 5.3 节：库只依赖 scanOffset[0] 起的数据）。 */
static void
jpeg_testorig_input(JpegFixture *x, VideoCoreFrameIn *in, uint32_t slot, bool qm)
{
   memset(x, 0, sizeof *x);
   memcpy(x->stream, jpg_testorig_head, sizeof jpg_testorig_head);
   x->stream[JPEG_TESTORIG_LEN - 2u] = 0xFFu;
   x->stream[JPEG_TESTORIG_LEN - 1u] = 0xD9u;
   x->pp.width = 227u;
   x->pp.height = 149u;
   x->pp.numComponents = 3u;
   x->pp.bitDepth = 8u;
   x->pp.quantizationTableSelector[0] = 0u;
   x->pp.quantizationTableSelector[1] = 1u;
   x->pp.quantizationTableSelector[2] = 1u;
   x->pp.scanOffset[0] = JPEG_TESTORIG_SOS;
   x->pp.scanSize[0] = JPEG_TESTORIG_LEN - JPEG_TESTORIG_SOS;
   x->pp.componentIdentifier[0] = 1u;
   x->pp.componentIdentifier[1] = 2u;
   x->pp.componentIdentifier[2] = 3u;
   memcpy(x->qm.quantvals[0], jpg_testorig_q0, sizeof jpg_testorig_q0);
   memcpy(x->qm.quantvals[1], jpg_testorig_q1, sizeof jpg_testorig_q1);

   memset(in, 0, sizeof *in);
   in->slot = slot;
   in->frame = 0u;
   in->stream_bytes = JPEG_TESTORIG_LEN;
   in->pic = &x->pp;
   in->qm = qm ? &x->qm : NULL;
   in->huff = NULL;
   FrameBuffersInit(in->buffers);
   FrameBuffersRecord(in->buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_MJPEG));
   if (qm)
      FrameBuffersRecord(in->buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                         (uint32_t)sizeof(DXVA_QMatrix_MJPEG));
   FrameBuffersRecord(in->buffers, BUFFER_BITSTREAM, JPEG_TESTORIG_LEN);
}

/* JPEG 的作业落在主上下文上：两份节点句柄指同一处。输出目标取 227×149 的 NV12
 * 布局（行距 256、对齐高 192，参考实现）；YUY2 与灰度图的用例另改。 */
static void
jpeg_decoder_init(Fake *f, struct VideoCoreDecoder *core, uint32_t codec,
                  uint32_t width, uint32_t height, uint32_t dxgi)
{
   decoder_init(f, core, codec, width, height, dxgi);
   core->node_job = core->node_home;
   f->targetStride = 256u;
   f->targetHeightAligned = 192u;
   f->targetDxgi = dxgi;
}

/* 一组 JPEG 建块期望：四个作业槽各一块码流（缓冲信息的上界加补 EOI 的 16 字节）与
 * 一块 4,096 字节辅助块；JPEG 建块没有静态首写（没有一次 CPU 映射）。 */
static void
jpeg_expect_blocks(Fake *f, uint32_t codec, uint32_t width, uint32_t height)
{
   const uint32_t streamLen =
      d3d10umd_vidcaps::DecoderBufferSize((d3d10umd_vidcaps::Codec)codec,
                                          d3d10umd_vidcaps::BUFFER_BITSTREAM,
                                          width, height) + 16u;

   CHECK(f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT);
   if (f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT) {
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f->blocks[2u * i].bytes == streamLen);
         CHECK(f->blocks[2u * i + 1u].bytes == 4096u);
         CHECK(f->blocks[2u * i].node == &g_node_home);
         CHECK(f->blocks[2u * i + 1u].node == &g_node_home);
      }
   }
   CHECK(f->mapCount == 0u);
   CHECK(f->logCount == 1u);
}

/* 227×149 的 NV12 输出：行距 256、色度地址减亮度地址 0x200000（参考实现的布局）。 */
static void
test_jpeg_build(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(core.built == 1);
   jpeg_expect_blocks(&f, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u, 149u);
   CHECK(strstr(f.logText, "video: CreateVideoDecoder jpeg 227x149 sampling=0") !=
         NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
   CHECK(core.built == 0);
}

/* 六个 JPEG 类格式都建得成；尺寸 16×16 与 4096×4096 在界内，15×16 与 4097×16 拒绝；
 * 作业上下文不是主上下文时拒绝（字段 node_job）。 */
static void
test_jpeg_build_limits(void)
{
   const uint32_t codecs[6] = {
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_444,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_444,
   };
   static const uint32_t k_sampling[6] = { 0u, 1u, 2u, 0u, 1u, 2u };

   for (unsigned c = 0; c < 6u; ++c) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      jpeg_decoder_init(&f, &core, codecs[c], 16u, 16u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      jpeg_expect_blocks(&f, codecs[c], 16u, 16u);
      char want[64];
      snprintf(want, sizeof want, "sampling=%u", k_sampling[c]);
      CHECK(strstr(f.logText, want) != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
                        4096u, 4096u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) == 0);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   for (unsigned k = 0; k < 2u; ++k) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
                        k == 0u ? 15u : 4097u, 16u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) != 0);
      CHECK(core.built == 0);
      CHECK(f.blockCount == 0u);
      CHECK(f.logCount == 1u);
      char want[64];
      snprintf(want, sizeof want, "field=size value=%ux16",
               k == 0u ? 15u : 4097u);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "jpeg size rejected") != NULL);
   }

   {
      /* 作业上下文不是主上下文：拒绝，字段 node_job（与旧格式同一要求）。 */
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                   149u, (uint32_t)DXGIF_NV12);
      CHECK(VideoCoreDecBuild(&core) != 0);
      CHECK(f.blockCount == 0u);
      CHECK(strstr(f.logText, "field=node_job") != NULL);
      CHECK(strstr(f.logText, "jpeg formats decode on the home context") != NULL);
   }
}

/* 堆大小：四个作业槽各一块码流与一块辅助块，六行都回一个值（不回 -1）；尺寸越界
 * 回 -1（与建解码器同一口径）。 */
static void
test_jpeg_heap_bytes(void)
{
   const uint32_t codecs[6] = {
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_444,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_420,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_422,
      (uint32_t)d3d10umd_vidcaps::CODEC_JPEG_444,
   };
   for (unsigned c = 0; c < 6u; ++c) {
      const uint32_t width = 227u, height = 149u;
      const uint64_t want =
         ((uint64_t)d3d10umd_vidcaps::DecoderBufferSize(
             (d3d10umd_vidcaps::Codec)codecs[c],
             d3d10umd_vidcaps::BUFFER_BITSTREAM, width, height) +
          16u + 4096u) * JOB_SLOT_COUNT;
      uint64_t bytes = 0u;
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_NV12, 3u,
                                  &bytes) == 0);
      CHECK(bytes == want);
   }
   uint64_t bytes = 0u;
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 15u, 16u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) != 0);
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 4096u,
                               4097u, (uint32_t)DXGIF_NV12, 3u, &bytes) != 0);
}

/* testorig.jpg 一帧（4:2:0、NV12 目标 256 行距）：次序 target、sync_before、submit、
 * sync_after、record，不调 chroma_fill；写表的单元 5、格式 0x300，内容与直接对同一
 * 输入调 vcodec_jpeg_build 的结果逐字节相同。 */
static void
test_jpeg_frame_testorig(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.chromaFillCount == 0u);
   CHECK(f.syncBeforeCount == 1u);
   CHECK(f.submitCount == 1u);
   CHECK(f.syncAfterCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == f.submittedFence);

   /* 写表：单元 5（rkjpegd）、格式 0x300、17 个寄存器。 */
   CHECK(f.table.Unit == 5u);
   CHECK(f.table.Format == 0x300u);
   CHECK(f.table.Count == 17u);

   /* 次序：target（direct = 1）、sync_before、submit、sync_after、record。 */
   CHECK(f.opCount == 5u);
   if (f.opCount == 5u) {
      CHECK(f.ops[0].kind == FAKE_OP_TARGET);
      CHECK(f.ops[0].arg == 1u);
      CHECK(f.ops[1].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[2].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[3].kind == FAKE_OP_SYNC_AFTER);
      CHECK(f.ops[4].kind == FAKE_OP_RECORD);
      CHECK(f.ops[4].arg == f.submittedFence);
   }

   /* 码流块（可读可写）与辅助块（可写）各一次映射，都是 UNSYNCHRONIZED。 */
   CHECK(f.mapCount == 2u);
   CHECK(f.unmapCount == 2u);
   if (f.mapCount == 2u) {
      CHECK(f.mapUsage[0] == (VCORE_MAP_READ | VCORE_MAP_WRITE |
                              VCORE_MAP_UNSYNCHRONIZED));
      CHECK(f.mapUsage[1] == (VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED));
   }

   /* 写表与直接调库逐字节相同（组库输入与输出描述同值）。 */
   VCODEC_JPEG_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &x.pp;
   lin.Qm = &x.qm;
   lin.Huff = NULL;
   lin.Sampling = VCODEC_JPEG_SAMP_420;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamCpu = (uint8_t *)f.blocks[0].host;
   lin.StreamLength = in.stream_bytes;
   lin.StreamCapacity = (uint32_t)f.blocks[0].bytes;
   lin.TableGpu = (uint32_t)f.blocks[1].va;
   lin.TableCpu = (uint8_t *)f.blocks[1].host;
   lin.OutputGpu = TARGET_LUMA;
   lin.OutputPitch = 256u;
   lin.OutputChromaOffset = TARGET_CHROMA - TARGET_LUMA;
   lin.OutputFormat = VCODEC_JPEG_OUT_NV12;
   RKG_VID_SUB_PRIV want;
   VCODEC_JPEG_BUILD_OUT dout;
   VCODEC_JPEG_ERROR derr;
   memset(&want, 0, sizeof want);
   memset(&dout, 0, sizeof dout);
   memset(&derr, 0, sizeof derr);
   CHECK(vcodec_jpeg_build(&lin, &want, &dout, &derr) == VCODEC_JPEG_OK);
   CHECK(dout.Gray == 0u);
   const bool same = memcmp(&f.table, &want, sizeof want) == 0;
   CHECK(same);
   if (!same) {
      const uint8_t *a = (const uint8_t *)&f.table;
      const uint8_t *b2 = (const uint8_t *)&want;
      unsigned shown = 0;
      for (uint32_t i = 0; i < (uint32_t)sizeof want && shown < 8u; ++i) {
         if (a[i] != b2[i]) {
            fprintf(stderr, "  offset %u: submitted 0x%02X direct 0x%02X\n", i,
                    a[i], b2[i]);
            ++shown;
         }
      }
   }

   /* 不交量化矩阵的帧：库用附录 K 的缺省表，正常提交（份数规则允许缺）。 */
   f.mapCount = 0u;
   f.unmapCount = 0u;
   f.opCount = 0u;
   JpegFixture x2;
   VideoCoreFrameIn in2;
   jpeg_testorig_input(&x2, &in2, 1u, false);
   memcpy(f.blocks[2].host, x2.stream, in2.stream_bytes);
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in2, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 码流缺 EOI（截掉末尾 FF D9）：库在余量里补 FF D9，成功并写一行 D 级日志（每解码
 * 器只有第一次），第二帧不再写。 */
static void
test_jpeg_append_eoi(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   /* 截掉末尾的 FF D9，scanSize 置 0（库按码流长度定补 EOI 的位置）。 */
   x.stream[JPEG_TESTORIG_LEN - 2u] = 0u;
   x.stream[JPEG_TESTORIG_LEN - 1u] = 0u;
   in.stream_bytes = JPEG_TESTORIG_LEN - 2u;
   x.pp.scanSize[0] = 0u;
   in.buffers.size[FRAME_BUF_BITSTREAM] = in.stream_bytes;
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);
   CHECK(strstr(f.logText, "field=stream.eoi value=1") != NULL);
   const uint8_t *host = (const uint8_t *)f.blocks[0].host;
   CHECK(host[JPEG_TESTORIG_LEN - 2u] == 0xFFu);
   CHECK(host[JPEG_TESTORIG_LEN - 1u] == 0xD9u);

   /* 第二帧：同一输入，补 EOI 的日志不再写。 */
   f.logText[0] = '\0';
   f.logCount = 0u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);
   CHECK(strstr(f.logText, "stream.eoi") == NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 灰度图（4:0:0）：numComponents 1，尺寸取库单测的单分量用例（64×48）。码流是
 * SOI、SOS（Ns = 1）与熵编码段，SOS 在偏移 2，逐段走读不到 SOF（库因此不核采样
 * 因子）。chroma_fill 在 sync_before 之前调用一次；填充失败时 FAILED、stage
 * "chroma-fill"、不提交。 */
static void
test_jpeg_gray(void)
{
   enum { GRAY_LEN = 64u, GRAY_CAP = 80u };

   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 64u,
                     48u, (uint32_t)DXGIF_NV12);
   f.targetHeightAligned = 64u;
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   memset(&x, 0, sizeof x);
   x.stream[0] = 0xFFu;
   x.stream[1] = 0xD8u;
   x.stream[2] = 0xFFu;
   x.stream[3] = 0xDAu;
   x.stream[4] = 0x00u;
   x.stream[5] = 0x08u;
   x.stream[6] = 0x01u;
   x.stream[7] = 0x01u;
   x.stream[8] = 0x00u;
   x.stream[9] = 0x00u;
   x.stream[10] = 0x3Fu;
   x.stream[11] = 0x00u;
   x.stream[GRAY_LEN - 2u] = 0xFFu;
   x.stream[GRAY_LEN - 1u] = 0xD9u;
   x.pp.width = 64u;
   x.pp.height = 48u;
   x.pp.numComponents = 1u;
   x.pp.bitDepth = 8u;
   x.pp.quantizationTableSelector[0] = 0u;
   x.pp.scanOffset[0] = 2u;
   x.pp.scanSize[0] = GRAY_LEN - 2u;
   x.pp.componentIdentifier[0] = 1u;

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.stream_bytes = GRAY_LEN;
   in.pic = &x.pp;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_MJPEG));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, GRAY_LEN);
   memcpy(f.blocks[0].host, x.stream, GRAY_LEN);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.chromaFillCount == 1u);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.opCount == 6u);
   if (f.opCount == 6u) {
      CHECK(f.ops[0].kind == FAKE_OP_TARGET);
      CHECK(f.ops[1].kind == FAKE_OP_CHROMA_FILL);
      CHECK(f.ops[2].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[3].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[4].kind == FAKE_OP_SYNC_AFTER);
      CHECK(f.ops[5].kind == FAKE_OP_RECORD);
   }

   /* 填充失败：FAILED、stage chroma-fill，不提交、不记输出栅栏。 */
   f.chromaFillResult = 1;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_FAILED);
   CHECK(o2.stage != NULL && strcmp(o2.stage, "chroma-fill") == 0);
   CHECK(f.chromaFillCount == 2u);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(strstr(f.logText, "field=chromaFill value=failed") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* YUY2 目标（4:2:2 的两行）：输出描述是 107、色度偏移 0，写表与直接调库的结果
 * 逐字节相同。码流是 SOI、SOS（Ns = 3）与熵编码段（SOS 在偏移 2，没有可核的
 * SOF；本机没有 4:2:2 的样本文件）。 */
static void
test_jpeg_yuy2(void)
{
   enum { LEN = 96u };

   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_422, 227u,
                     149u, (uint32_t)DXGIF_YUY2);
   f.targetStride = 512u;          /* align(227 × 2, 256) */
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   memset(&x, 0, sizeof x);
   x.stream[0] = 0xFFu;
   x.stream[1] = 0xD8u;
   x.stream[2] = 0xFFu;
   x.stream[3] = 0xDAu;
   x.stream[4] = 0x00u;
   x.stream[5] = 0x0Cu;
   x.stream[6] = 0x03u;
   x.stream[7] = 0x01u;
   x.stream[8] = 0x00u;
   x.stream[9] = 0x02u;
   x.stream[10] = 0x11u;
   x.stream[11] = 0x03u;
   x.stream[12] = 0x11u;
   x.stream[13] = 0x00u;
   x.stream[14] = 0x3Fu;
   x.stream[15] = 0x00u;
   x.stream[LEN - 2u] = 0xFFu;
   x.stream[LEN - 1u] = 0xD9u;
   x.pp.width = 227u;
   x.pp.height = 149u;
   x.pp.numComponents = 3u;
   x.pp.bitDepth = 8u;
   x.pp.quantizationTableSelector[0] = 0u;
   x.pp.quantizationTableSelector[1] = 1u;
   x.pp.quantizationTableSelector[2] = 1u;
   x.pp.scanOffset[0] = 2u;
   x.pp.scanSize[0] = LEN - 2u;
   x.pp.componentIdentifier[0] = 1u;
   x.pp.componentIdentifier[1] = 2u;
   x.pp.componentIdentifier[2] = 3u;

   VideoCoreFrameIn in;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.stream_bytes = LEN;
   in.pic = &x.pp;
   FrameBuffersInit(in.buffers);
   FrameBuffersRecord(in.buffers, BUFFER_PICTURE_PARAMETERS,
                      (uint32_t)sizeof(DXVA_PicParams_MJPEG));
   FrameBuffersRecord(in.buffers, BUFFER_BITSTREAM, LEN);
   memcpy(f.blocks[0].host, x.stream, LEN);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.chromaFillCount == 0u);
   CHECK(f.submitCount == 1u);

   VCODEC_JPEG_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &x.pp;
   lin.Qm = NULL;
   lin.Huff = NULL;
   lin.Sampling = VCODEC_JPEG_SAMP_422;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamCpu = (uint8_t *)f.blocks[0].host;
   lin.StreamLength = LEN;
   lin.StreamCapacity = (uint32_t)f.blocks[0].bytes;
   lin.TableGpu = (uint32_t)f.blocks[1].va;
   lin.TableCpu = (uint8_t *)f.blocks[1].host;
   lin.OutputGpu = TARGET_LUMA;
   lin.OutputPitch = 512u;
   lin.OutputChromaOffset = 0u;
   lin.OutputFormat = VCODEC_JPEG_OUT_YUY2;
   RKG_VID_SUB_PRIV want;
   VCODEC_JPEG_BUILD_OUT dout;
   VCODEC_JPEG_ERROR derr;
   memset(&want, 0, sizeof want);
   memset(&dout, 0, sizeof dout);
   memset(&derr, 0, sizeof derr);
   CHECK(vcodec_jpeg_build(&lin, &want, &dout, &derr) == VCODEC_JPEG_OK);
   CHECK(memcmp(&f.table, &want, sizeof want) == 0);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 库拒绝（bitDepth 12）：REJECTED，日志含库原因短名 BIT_DEPTH 与字段、取值，不提交。 */
static void
test_jpeg_lib_reject(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   x.pp.bitDepth = 12u;
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_jpeg(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=pp.bit_depth value=12") != NULL);
   CHECK(strstr(f.logText, "(BIT_DEPTH)") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 回调表缺 chroma_fill：JPEG 的帧拒绝并写原因；H.264 不受影响（它不调用这一项，
 * 本文件其余 H.264 用例用同一份不带这一项的回调表）。 */
static void
test_jpeg_sink_callbacks_missing(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   jpeg_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MJPEG_420, 227u,
                     149u, (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core) == 0);

   JpegFixture x;
   VideoCoreFrameIn in;
   jpeg_testorig_input(&x, &in, 0u, true);
   memcpy(f.blocks[0].host, x.stream, in.stream_bytes);

   struct VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=chroma_fill value=NULL") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

int
main(void)
{
   test_jpeg_build();
   test_jpeg_build_limits();
   test_jpeg_heap_bytes();
   test_jpeg_frame_testorig();
   test_jpeg_append_eoi();
   test_jpeg_gray();
   test_jpeg_yuy2();
   test_jpeg_lib_reject();
   test_jpeg_sink_callbacks_missing();

   if (g_failures != 0) {
      fprintf(stderr, "rkvcore_decode_jpeg: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("rkvcore_decode_jpeg: all checks passed\n");
   return 0;
}
