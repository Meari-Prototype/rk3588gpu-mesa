/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoJpegState_test.cpp --
 *    VideoJpegState.h 纯逻辑的 PC 单测。
 *      1. 缓冲集合规则：六个 JPEG 类 profile 的规则（图像参数 64、量化矩阵 512、
 *         霍夫曼表 2,176、没有片控制），其余格式的两项为缺省值（霍夫曼表 0、
 *         没有片控制）。
 *      2. JPEG 一帧的缓冲集合：图像参数与码流；加量化矩阵、霍夫曼表各一份；
 *         两份霍夫曼表；霍夫曼表 2,175 字节；带片控制；H.264 带霍夫曼表。
 *         结束帧按记账复核的同一组（FrameBuffers 的第五类）。
 *      3. SubmitBufferTypeAcceptedFor：JPEG 收霍夫曼表（10）、不收片控制（6）；
 *         H.264 不收霍夫曼表。
 *      4. 输出描述：参考实现第 5 节五种尺寸的 NV12 与 YUY2 布局（色度偏移与
 *         脚本相同）；行距 300、亮度地址 0x1020、非 NV12/YUY2 的格式、色度偏移
 *         小于一帧亮度各拒一次。
 *      5. 组库输入（真实输入）：libjpeg-turbo 的 testorig.jpg——两张 DQT（Z 字形
 *         原样）与前 623 字节的段头（SOI 到 SOS 段末）由寄存器库单测原样抄来，
 *         这一帧按 4:2:0、NV12 256 行距组成库输入，vcodec_jpeg_build 成功；
 *         本帧不交量化矩阵与霍夫曼表时两个指针为空。
 *      6. DXVA 结构里"未指定"一类的取值：numComponents 0、2、4，bitDepth 12，
 *         scanSize[1] 为 1，quantizationTableSelector 为 4。组库输入照样填，
 *         由库按自己的原因码拒（本头不重复库的判定）。
 *
 *    输出描述的期望取自参考实现（legacy_ref.py 第 5 节的五种尺寸）；量化表与段头
 *    是真实图像数据的原样副本，不手改。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_jpeg_state（只 x64
 *    host）。组库输入要调寄存器库的入口，故链 idep_rkvcodec；-I 指向主仓库
 *    driver/（契约头）。dxva.h 需要 <windows.h> 的基本类型，故先包含 <windows.h>。
 * 文档：VID-D11V-JPEG
 */
#include <windows.h>

#include "VideoJpegState.h"
#include "VideoCaps.h"

/* 寄存器库是纯 C：本头已按 C 链接包含过它，这里第二处只取入口名。 */
extern "C" {
#include "vcodec_jpeg.h"
}

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidjpeg;
using d3d10umd_vidcaps::Codec;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* ---- 真实输入：testorig.jpg 的两张 DQT（Z 字形次序，表号 0、1） ---- */
static const uint16_t jpg_testorig_q0[64] = { 8, 6, 6, 7, 6, 5, 8, 7, 7, 7, 9, 9, 8, 10, 12, 20, 13, 12, 11, 11, 12, 25, 18, 19, 15, 20, 29, 26, 31, 30, 29, 26, 28, 28, 32, 36, 46, 39, 32, 34, 44, 35, 28, 28, 40, 55, 41, 44, 48, 49, 52, 52, 52, 31, 39, 57, 61, 56, 50, 60, 46, 51, 52, 50 };
static const uint16_t jpg_testorig_q1[64] = { 9, 9, 9, 12, 11, 12, 24, 13, 13, 24, 50, 33, 28, 33, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50 };

/* ---- 真实输入：testorig.jpg 的前 623 字节（SOI 到 SOS 段末，熵编码段之前） ---- */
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

/* testorig.jpg 的全长 5,770 字节，SOS 标记在 609，熵编码段从 623 起；码流块按
 * 5,800 字节给（库补 EOI 用的余量）。 */
enum {
   TESTORIG_LEN = 5770u,
   TESTORIG_SOS = 609u,
   TESTORIG_ENTROPY = 623u,
   TESTORIG_CAP = 5800u,
};

/* ---- 1. 缓冲集合规则 ---- */
static void
test_buffer_set_rule(void)
{
   /* 三个 DXVA 结构的字节数（dxva.h 的 pack(1) 区）。 */
   CHECK(sizeof(DXVA_PicParams_MJPEG) == 64u);
   CHECK(sizeof(DXVA_QMatrix_MJPEG) == 512u);
   CHECK(sizeof(DXVA_HuffmanTable_MJPEG) == 2176u);

   const d3d10umd_viddec::BufferSetRule r = JpegBufferSetRule();
   CHECK(r.picSize == 64u);
   CHECK(r.qmSize == 512u);
   CHECK(r.huffSize == 2176u);
   CHECK(r.sliceUnit == 0u && r.sliceMax == 0u);
   CHECK(!r.sliceManyIsCount);
   CHECK(r.noSlice);

   /* 其余格式的两项取缺省值：默认构造与 H.264 的规则构造各一次。 */
   const d3d10umd_viddec::BufferSetRule d = d3d10umd_viddec::BufferSetRule();
   CHECK(d.huffSize == 0u && !d.noSlice);
   const d3d10umd_viddec::BufferSetRule h = d3d10umd_viddec::H264BufferSetRule(300u);
   CHECK(h.huffSize == 0u && !h.noSlice);
   CHECK(h.picSize == (uint32_t)sizeof(DXVA_PicParams_H264));
}

/* ---- 2. JPEG 一帧的缓冲集合 ---- */
static void
test_buffer_set(void)
{
   BufferItem pic = { BUFFER_PICTURE_PARAMETERS, (uint32_t)sizeof(DXVA_PicParams_MJPEG) };
   BufferItem qm = { BUFFER_INVERSE_QUANTIZATION_MATRIX, (uint32_t)sizeof(DXVA_QMatrix_MJPEG) };
   BufferItem huff = { BUFFER_HUFFMAN_TABLE, (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG) };
   BufferItem stream = { BUFFER_BITSTREAM, TESTORIG_LEN };

   /* 图像参数与码流：合格，片数为 0（没有片控制）。 */
   {
      BufferItem items[2] = { pic, stream };
      const BufferSetCheck c = CheckJpegBufferSet(items, 2u);
      CHECK(c.status == BUFFERSET_OK);
      CHECK(c.sliceCount == 0u);
   }
   /* 加量化表、霍夫曼表各一份：合格。 */
   {
      BufferItem items[4] = { pic, qm, huff, stream };
      CHECK(CheckJpegBufferSet(items, 4u).status == BUFFERSET_OK);
   }
   /* 两份霍夫曼表：按份数拒。 */
   {
      BufferItem items[4] = { pic, huff, huff, stream };
      CHECK(CheckJpegBufferSet(items, 4u).status == BUFFERSET_HUFFMAN_MANY);
   }
   /* 霍夫曼表 2,175 字节：按大小拒并带出给定大小。 */
   {
      BufferItem items[3] = { pic, huff, stream };
      items[1].size = 2175u;
      const BufferSetCheck c = CheckJpegBufferSet(items, 3u);
      CHECK(c.status == BUFFERSET_HUFFMAN_SIZE);
      CHECK(c.offendingSize == 2175u);
   }
   /* 带片控制：JPEG 没有这一类，按不收的类型拒（类型 6）。 */
   {
      BufferItem items[3] = { pic, { BUFFER_SLICE_CONTROL, 10u }, stream };
      const BufferSetCheck c = CheckJpegBufferSet(items, 3u);
      CHECK(c.status == BUFFERSET_TYPE_UNSUPPORTED);
      CHECK(c.offendingType == BUFFER_SLICE_CONTROL);
      CHECK(c.offendingType == 6u);
   }
   /* H.264 带霍夫曼表：同样按不收的类型拒（类型 10）。 */
   {
      BufferItem items[3] = { pic, huff, stream };
      const BufferSetCheck c =
         d3d10umd_viddec::CheckBufferSet(items, 3u, d3d10umd_viddec::H264BufferSetRule(300u));
      CHECK(c.status == BUFFERSET_TYPE_UNSUPPORTED);
      CHECK(c.offendingType == BUFFER_HUFFMAN_TABLE);
      CHECK(c.offendingType == 10u);
   }
   /* 空集按缺图像参数拒。 */
   CHECK(CheckJpegBufferSet(0, 0u).status == BUFFERSET_PIC_PARAMS_MISSING);

   /* 结束帧按记账复核：霍夫曼表记在第五类，份数与大小同上面几组。 */
   {
      d3d10umd_viddec::FrameBuffers f;
      d3d10umd_viddec::FrameBuffersInit(f);
      CHECK(d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 64u));
      CHECK(d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_HUFFMAN_TABLE, 2176u));
      CHECK(d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_BITSTREAM, TESTORIG_LEN));
      CHECK(d3d10umd_viddec::FrameBufferKind(BUFFER_HUFFMAN_TABLE) ==
            d3d10umd_viddec::FRAME_BUF_HUFFMAN);
      const d3d10umd_viddec::FrameBufferCheck c =
         d3d10umd_viddec::CheckFrameBuffersFor(f, JpegBufferSetRule());
      CHECK(c.check.status == BUFFERSET_OK);
      CHECK(c.check.sliceCount == 0u);
   }
   {
      d3d10umd_viddec::FrameBuffers f;
      d3d10umd_viddec::FrameBuffersInit(f);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 64u);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_HUFFMAN_TABLE, 2176u);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_HUFFMAN_TABLE, 2176u);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_BITSTREAM, TESTORIG_LEN);
      const d3d10umd_viddec::FrameBufferCheck c =
         d3d10umd_viddec::CheckFrameBuffersFor(f, JpegBufferSetRule());
      CHECK(c.check.status == BUFFERSET_HUFFMAN_MANY);
      CHECK(c.value == 2u);
   }
   {
      d3d10umd_viddec::FrameBuffers f;
      d3d10umd_viddec::FrameBuffersInit(f);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 64u);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_HUFFMAN_TABLE, 2175u);
      d3d10umd_viddec::FrameBuffersRecord(f, BUFFER_BITSTREAM, TESTORIG_LEN);
      const d3d10umd_viddec::FrameBufferCheck c =
         d3d10umd_viddec::CheckFrameBuffersFor(f, JpegBufferSetRule());
      CHECK(c.check.status == BUFFERSET_HUFFMAN_SIZE);
      CHECK(c.value == 2175u);
   }

   /* 原因字段名。 */
   CHECK(strcmp(BufferSetFieldText(BUFFERSET_HUFFMAN_MANY), "huffmanTable.count") == 0);
   CHECK(strcmp(BufferSetFieldText(BUFFERSET_HUFFMAN_SIZE), "huffmanTable.size") == 0);
}

/* ---- 3. 提交缓冲的类型与落点容量 ---- */
static void
test_submit_types(void)
{
   CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(Codec(0), 0u) == false);
   CHECK(d3d10umd_viddec::SubmitBufferTypeAccepted(d3d10umd_viddec::BUFFER_HUFFMAN_TABLE) == false);

   const Codec jpeg[6] = { d3d10umd_vidcaps::CODEC_MJPEG_420, d3d10umd_vidcaps::CODEC_MJPEG_422,
                           d3d10umd_vidcaps::CODEC_MJPEG_444, d3d10umd_vidcaps::CODEC_JPEG_420,
                           d3d10umd_vidcaps::CODEC_JPEG_422, d3d10umd_vidcaps::CODEC_JPEG_444 };
   for (uint32_t i = 0; i < 6u; ++i) {
      CHECK(d3d10umd_vidcaps::CodecIsJpeg(jpeg[i]));
      CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(jpeg[i], BUFFER_PICTURE_PARAMETERS));
      CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(jpeg[i], BUFFER_INVERSE_QUANTIZATION_MATRIX));
      CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(jpeg[i], BUFFER_BITSTREAM));
      CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(jpeg[i], BUFFER_HUFFMAN_TABLE));
      CHECK(!d3d10umd_viddec::SubmitBufferTypeAcceptedFor(jpeg[i], BUFFER_SLICE_CONTROL));
      /* 落点容量：三个结构各有值，码流取码流块，片控制为 0。 */
      CHECK(JpegSubmitBufferCapacity(BUFFER_PICTURE_PARAMETERS, 0u) == 64u);
      CHECK(JpegSubmitBufferCapacity(BUFFER_INVERSE_QUANTIZATION_MATRIX, 0u) == 512u);
      CHECK(JpegSubmitBufferCapacity(BUFFER_HUFFMAN_TABLE, 0u) == 2176u);
      CHECK(JpegSubmitBufferCapacity(BUFFER_BITSTREAM, 2097152u) == 2097152u);
      CHECK(JpegSubmitBufferCapacity(BUFFER_SLICE_CONTROL, 2097152u) == 0u);
   }

   /* H.264 不收霍夫曼表；其余四类与旧行为相同。 */
   const Codec h264 = d3d10umd_vidcaps::CODEC_H264;
   CHECK(!d3d10umd_viddec::SubmitBufferTypeAcceptedFor(h264, BUFFER_HUFFMAN_TABLE));
   CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(h264, BUFFER_SLICE_CONTROL));
   CHECK(d3d10umd_viddec::SubmitBufferTypeAcceptedFor(d3d10umd_vidcaps::CODEC_VP8,
                                                     BUFFER_BITSTREAM));
   CHECK(!d3d10umd_viddec::SubmitBufferTypeAcceptedFor(d3d10umd_vidcaps::CODEC_VP8,
                                                      BUFFER_HUFFMAN_TABLE));

   /* 采样格式：三种采样两组 GUID 同值；非 JPEG 格式给 NONE（库按它拒）。 */
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_420) == VCODEC_JPEG_SAMP_420);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_JPEG_420) == VCODEC_JPEG_SAMP_420);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_422) == VCODEC_JPEG_SAMP_422);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_JPEG_422) == VCODEC_JPEG_SAMP_422);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_444) == VCODEC_JPEG_SAMP_444);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_JPEG_444) == VCODEC_JPEG_SAMP_444);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_H264) == JPEG_SAMPLING_NONE);
   CHECK(JpegSampling(d3d10umd_vidcaps::CODEC_VP8) == JPEG_SAMPLING_NONE);
}

/* ---- 4. 输出描述 ---- */
static void
test_output_desc(void)
{
   /* 五种尺寸：NV12 的行距、对齐高度与色度偏移，YUY2 的行距（参考实现第 5 节）。 */
   struct Row {
      uint32_t width;
      uint32_t height;
      uint32_t pitch;
      uint32_t alignedHeight;
      uint32_t chromaOffset;
      uint32_t yuy2Pitch;
   } rows[] = {
      { 227,  149,  256,  192,  49152,    512  },
      { 807,  538,  1024, 576,  589824,   1792 },
      { 999,  749,  1024, 768,  786432,   2048 },
      { 4096, 4096, 4096, 4096, 16777216, 8192 },
      { 16,   16,   256,  64,   16384,    256  },
   };
   const uint32_t luma = 0x10000000u;

   for (uint32_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      JpegTarget t;
      t.luma = luma;
      t.chroma = luma + rows[i].chromaOffset;
      t.pitch = rows[i].pitch;
      t.alignedHeight = rows[i].alignedHeight;

      JpegOutput out;
      memset(&out, 0, sizeof(out));
      CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_NV12, out) == JPEG_OUTPUT_OK);
      CHECK(out.gpu == luma);
      CHECK(out.pitch == rows[i].pitch);
      CHECK(out.chromaOffset == rows[i].chromaOffset);
      CHECK(out.format == 103u);

      /* YUY2：单平面，色度偏移 0。 */
      t.pitch = rows[i].yuy2Pitch;
      t.chroma = 0u;
      memset(&out, 0, sizeof(out));
      CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_YUY2, out) == JPEG_OUTPUT_OK);
      CHECK(out.gpu == luma);
      CHECK(out.pitch == rows[i].yuy2Pitch);
      CHECK(out.chromaOffset == 0u);
      CHECK(out.format == 107u);
   }

   /* 行距 300 不是 16 的倍数：拒，字段名 outputPitch。 */
   {
      JpegTarget t;
      t.luma = luma;
      t.chroma = luma + 49152u;
      t.pitch = 300u;
      t.alignedHeight = 192u;
      JpegOutput out;
      CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_NV12, out) == JPEG_OUTPUT_PITCH);
      CHECK(strcmp(JpegOutputFieldText(JPEG_OUTPUT_PITCH), "outputPitch") == 0);
   }
   /* 亮度地址 0x1020 不是 64 字节对齐：拒。 */
   {
      JpegTarget t;
      t.luma = 0x1020u;
      t.chroma = 0x1020u + 49152u;
      t.pitch = 256u;
      t.alignedHeight = 192u;
      JpegOutput out;
      CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_NV12, out) == JPEG_OUTPUT_LUMA);
      CHECK(strcmp(JpegOutputFieldText(JPEG_OUTPUT_LUMA), "outputGpu") == 0);
   }
   /* 输出格式不是 NV12/YUY2：拒（P010 与 UNKNOWN 各一次）。 */
   {
      JpegTarget t;
      t.luma = luma;
      t.chroma = luma + 49152u;
      t.pitch = 256u;
      t.alignedHeight = 192u;
      JpegOutput out;
      CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_P010, out) == JPEG_OUTPUT_FORMAT);
      CHECK(JpegOutputDesc(t, 0u, out) == JPEG_OUTPUT_FORMAT);
   }
   /* 色度地址离亮度太近（少于一帧亮度）：拒。 */
   {
      JpegTarget t;
      t.luma = luma;
      t.chroma = luma + 4096u;
      t.pitch = 256u;
      t.alignedHeight = 192u;
      JpegOutput out;
      CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_NV12, out) == JPEG_OUTPUT_CHROMA);
      CHECK(strcmp(JpegOutputFieldText(JPEG_OUTPUT_CHROMA), "outputChromaOffset") == 0);
   }
}

/* ---- 5、6. 组库输入：真实图像与"未指定"的取值 ---- */

/* 一帧 testorig.jpg 的 DXVA 输入（与寄存器库单测同一份值）。 */
struct JpegFixture {
   DXVA_PicParams_MJPEG    pp;
   DXVA_QMatrix_MJPEG      qm;
   DXVA_HuffmanTable_MJPEG huff;
   uint8_t                 stream[TESTORIG_CAP];
   uint8_t                 table[VCODEC_JPEG_TABLE_SIZE];
};

/* 码流：前 623 字节是文件原样的段头，其余补 0，末尾两字节写 EOI（文件的末尾
 * 1,000 多字节熵编码数据不影响入口组要核的段解析与写表）。 */
static void
make_testorig_stream(uint8_t *buf)
{
   memset(buf, 0, TESTORIG_CAP);
   memcpy(buf, jpg_testorig_head, sizeof(jpg_testorig_head));
   buf[TESTORIG_LEN - 2u] = 0xFFu;
   buf[TESTORIG_LEN - 1u] = 0xD9u;
}

static void
setup_testorig(JpegFixture &f)
{
   memset(&f, 0, sizeof(f));
   make_testorig_stream(f.stream);

   f.pp.width = 227;
   f.pp.height = 149;
   f.pp.numComponents = 3;
   f.pp.bitDepth = 8;
   f.pp.quantizationTableSelector[0] = 0;
   f.pp.quantizationTableSelector[1] = 1;
   f.pp.quantizationTableSelector[2] = 1;
   f.pp.scanOffset[0] = TESTORIG_SOS;
   f.pp.scanSize[0] = TESTORIG_LEN - TESTORIG_SOS;
   f.pp.componentIdentifier[0] = 1;
   f.pp.componentIdentifier[1] = 2;
   f.pp.componentIdentifier[2] = 3;
   memcpy(f.qm.quantvals[0], jpg_testorig_q0, sizeof(jpg_testorig_q0));
   memcpy(f.qm.quantvals[1], jpg_testorig_q1, sizeof(jpg_testorig_q1));
}

/* 227 × 149 的 NV12 输出目标（行距 256、对齐高 192、色度偏移 49152）。 */
static JpegOutput
testorig_output(void)
{
   JpegTarget t;
   t.luma = 0x40000000u;
   t.chroma = t.luma + 49152u;
   t.pitch = 256u;
   t.alignedHeight = 192u;
   JpegOutput out;
   memset(&out, 0, sizeof(out));
   CHECK(JpegOutputDesc(t, d3d10umd_vidcaps::OUTPUT_FORMAT_NV12, out) == JPEG_OUTPUT_OK);
   return out;
}

static void
test_prepare_build(void)
{
   JpegFixture f;
   setup_testorig(f);

   const JpegOutput out = testorig_output();

   /* 本帧交量化矩阵、不交霍夫曼表：两个指针各按本帧的情况。 */
   {
      const VCODEC_JPEG_BUILD_IN in =
         PrepareJpegBuild(f.pp, &f.qm, 0, JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_420),
                          0x10000000u, f.stream, TESTORIG_LEN, TESTORIG_CAP,
                          0x30000000u, f.table, out);
      CHECK(in.Pp == &f.pp);
      CHECK(in.Qm == &f.qm);
      CHECK(in.Huff == 0);
      CHECK(in.Sampling == VCODEC_JPEG_SAMP_420);
      CHECK(in.Sampling == 0u);
      CHECK(in.StreamGpu == 0x10000000u && in.StreamCpu == f.stream);
      CHECK(in.StreamLength == TESTORIG_LEN && in.StreamCapacity == TESTORIG_CAP);
      CHECK(in.TableGpu == 0x30000000u && in.TableCpu == f.table);
      CHECK(in.OutputGpu == 0x40000000u && in.OutputPitch == 256u);
      CHECK(in.OutputChromaOffset == 49152u);
      CHECK(in.OutputFormat == 103u);
      CHECK(in.ResvStart == 0u && in.ResvSize == 0u);
   }

   /* 两个结构都不交：两个指针为空，库取 T.81 附录 K 的缺省表。 */
   {
      const VCODEC_JPEG_BUILD_IN in =
         PrepareJpegBuild(f.pp, 0, 0, JpegSampling(d3d10umd_vidcaps::CODEC_JPEG_420),
                          0x10000000u, f.stream, TESTORIG_LEN, TESTORIG_CAP,
                          0x30000000u, f.table, out);
      CHECK(in.Qm == 0 && in.Huff == 0);
      CHECK(in.Sampling == VCODEC_JPEG_SAMP_420);
   }

   /* 真实输入的完整一帧交给库：成功，出参 Gray = 0（三分量）、EoiAppended = 0
    * （码流末尾是 EOI），熵编码段起点是 623。 */
   {
      const VCODEC_JPEG_BUILD_IN in =
         PrepareJpegBuild(f.pp, &f.qm, 0, JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_420),
                          0x10000000u, f.stream, TESTORIG_LEN, TESTORIG_CAP,
                          0x30000000u, f.table, out);
      RKG_VID_SUB_PRIV priv;
      VCODEC_JPEG_BUILD_OUT bout;
      VCODEC_JPEG_ERROR err;
      const uint32_t ret = vcodec_jpeg_build(&in, &priv, &bout, &err);
      CHECK(ret == VCODEC_JPEG_OK);
      CHECK(err.Code == VCODEC_JPEG_OK);
      CHECK(bout.Gray == 0u);
      CHECK(bout.EoiAppended == 0u);
      CHECK(bout.EntropyOffset == TESTORIG_ENTROPY);
   }

   /* 带霍夫曼表（同一张图给缺省表的 BITS 全 0 会被库拒，这里只核指针与库的
    * 拒绝原因）：全 0 的霍夫曼表按 HUFFMAN 拒。 */
   {
      memset(&f.huff, 0, sizeof(f.huff));
      const VCODEC_JPEG_BUILD_IN in =
         PrepareJpegBuild(f.pp, &f.qm, &f.huff, JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_420),
                          0x10000000u, f.stream, TESTORIG_LEN, TESTORIG_CAP,
                          0x30000000u, f.table, out);
      CHECK(in.Huff == &f.huff);
      RKG_VID_SUB_PRIV priv;
      VCODEC_JPEG_BUILD_OUT bout;
      VCODEC_JPEG_ERROR err;
      const uint32_t ret = vcodec_jpeg_build(&in, &priv, &bout, &err);
      CHECK(ret == VCODEC_JPEG_REJ_HUFFMAN);
   }
}

/* "未指定"一类的取值：组库输入照样填，由库按自己的原因码拒。 */
static void
test_unspecified_values(void)
{
   JpegFixture f;
   const JpegOutput out = testorig_output();

   struct Row {
      uint32_t numComponents;
      uint32_t bitDepth;
      uint32_t scanSize1;
      uint32_t qsel;
      uint32_t wantCode;
      const char *name;
   } rows[] = {
      { 0u, 8u,  0u, 0u, VCODEC_JPEG_REJ_COMPONENTS, "numComponents 0" },
      { 2u, 8u,  0u, 0u, VCODEC_JPEG_REJ_COMPONENTS, "numComponents 2" },
      { 4u, 8u,  0u, 0u, VCODEC_JPEG_REJ_COMPONENTS, "numComponents 4" },
      { 3u, 12u, 0u, 0u, VCODEC_JPEG_REJ_BIT_DEPTH,  "bitDepth 12" },
      { 3u, 8u,  1u, 0u, VCODEC_JPEG_REJ_MULTI_SCAN, "scanSize[1] 1" },
      { 3u, 8u,  0u, 4u, VCODEC_JPEG_REJ_QTABLE,     "quantizationTableSelector 4" },
   };

   for (uint32_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      setup_testorig(f);
      f.pp.numComponents = (UCHAR)rows[i].numComponents;
      f.pp.bitDepth = (UCHAR)rows[i].bitDepth;
      f.pp.scanSize[1] = rows[i].scanSize1;
      f.pp.quantizationTableSelector[0] = (UCHAR)rows[i].qsel;

      const VCODEC_JPEG_BUILD_IN in =
         PrepareJpegBuild(f.pp, &f.qm, 0, JpegSampling(d3d10umd_vidcaps::CODEC_MJPEG_420),
                          0x10000000u, f.stream, TESTORIG_LEN, TESTORIG_CAP,
                          0x30000000u, f.table, out);
      /* 组库输入不重复库的判定：结构原样交过去。 */
      CHECK(in.Pp == &f.pp);
      CHECK(in.Pp->numComponents == rows[i].numComponents);
      CHECK(in.Pp->bitDepth == rows[i].bitDepth);
      CHECK(in.Pp->scanSize[1] == rows[i].scanSize1);

      RKG_VID_SUB_PRIV priv;
      VCODEC_JPEG_BUILD_OUT bout;
      VCODEC_JPEG_ERROR err;
      const uint32_t ret = vcodec_jpeg_build(&in, &priv, &bout, &err);
      if (ret != rows[i].wantCode)
         fprintf(stderr, "FAIL %s: ret = %u, expected %u\n", rows[i].name,
                 ret, rows[i].wantCode);
      CHECK(ret == rows[i].wantCode);
      /* 拒绝时不带半份出参。 */
      CHECK(bout.Gray == 0u && bout.EntropyOffset == 0u && bout.EoiAppended == 0u);
   }
}

int
main(void)
{
   test_buffer_set_rule();
   test_buffer_set();
   test_submit_types();
   test_output_desc();
   test_prepare_build();
   test_unspecified_values();

   if (g_failures != 0) {
      fprintf(stderr, "VideoJpegState: %d check(s) failed\n", g_failures);
      return 1;
   }
   printf("VideoJpegState: all checks passed\n");
   return 0;
}
