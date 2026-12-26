/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_legacy_test.cpp --
 *    解码器公共层旧格式（VDPU121 的 MPEG-1/2、MPEG-4 Part 2 与 VP8）的 PC 单测，从
 *    vcore_decode_test.cpp 的第 6、7 节"旧格式（VDPU121）建与拆 / 结束帧"原样搬来；
 *    假的接点表与共用的帮手在 vcore_decode_test.h。
 *
 *      1. 旧格式（VDPU121）建与拆：MPEG-2、VP8 与 MPEG-4 各一组尺寸，四个作业槽
 *         各一块码流与一块 4,096 字节辅助块（没有静态首写），VP8 另一块分段图、
 *         MPEG-4 另一块直接模式缓冲，字节数取参考实现的布局值；1936×1088 与
 *         node_job 不符的拒绝；堆大小按"辅助块 × 4 + 码流块 × 4 + 解码器级块 +
 *         128 × FrameSize"核对；按表面号懒建两块原生缓冲后拆（放块次数等于建块
 *         次数）；按号清项与按亮度地址清项对旧格式解码器不改表。
 *      2. 结束帧：MPEG-2 一帧的写表与提交失败、库拒绝、文档没写明的寄存器值，MPEG-4
 *         的 P/B-VOP 与 N-VOP（含原生拷贝失败），VP8 多帧，回调表缺项，复位窗口的
 *         补提。
 *
 *    构建：src/rockchip/vcore/meson.build 的 rkvcore_decode_legacy（仅 x64 host）。链
 *    idep_rkvcore（公共层的实体与寄存器库）。
 * 文档：VID-D11V-LEGCY
 */
#include "vcore_decode_test.h"

/* ---- 6. 旧格式（VDPU121）建与拆 ---- */

/* 一组旧格式的建块期望：四个作业槽各一块码流（H.264 的公式）与一块辅助块，
 * segmapBytes、directMvBytes 非 0 时另有一块解码器级的。 */
static void
legacy_expect_blocks(Fake *f, uint32_t width, uint32_t height,
                     uint32_t segmapBytes, uint32_t directMvBytes)
{
   const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
   CHECK(f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT +
                             (segmapBytes ? 1u : 0u) + (directMvBytes ? 1u : 0u));
   if (f->blockCount == 2u * (unsigned)JOB_SLOT_COUNT +
                            (segmapBytes ? 1u : 0u) + (directMvBytes ? 1u : 0u)) {
      for (unsigned i = 0; i < (unsigned)JOB_SLOT_COUNT; ++i) {
         CHECK(f->blocks[2u * i].bytes == streamLen);
         CHECK(f->blocks[2u * i + 1u].bytes == d3d10umd_vidlegacy::LEGACY_AUX_SIZE);
         CHECK(f->blocks[2u * i].node == &g_node_home);
      }
      /* 辅助块没有静态首写：建块之后没有一次 CPU 映射，内容保持清 0。 */
      CHECK(f->mapCount == 0u);
      if (segmapBytes)
         CHECK(f->blocks[2u * (unsigned)JOB_SLOT_COUNT].bytes == segmapBytes);
      if (directMvBytes)
         CHECK(f->blocks[2u * (unsigned)JOB_SLOT_COUNT +
                         (segmapBytes ? 1u : 0u)].bytes == directMvBytes);
   }
   /* 建解码器时写一行布局（格式标记、宽高与各块字节数）。 */
   CHECK(f->logCount == 1u);
   if (f->logCount == 1u) {
      /* 原生块的大小取参考实现第 1 节的布局值。 */
      CHECK(strstr(f->logText, "video: CreateVideoDecoder") == f->logText);
      char want[128];
      snprintf(want, sizeof want, "%ux%u native=", width, height);
      CHECK(strstr(f->logText, want) != NULL);
   }
}

static void
test_legacy_build_mpeg2(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* MPEG-2 1920×1080：四个作业槽各有码流块与辅助块，没有原生块、分段图与直接
    * 模式缓冲（布局值取参考实现第 1 节：FrameSize 3,133,440）。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1920u,
                       1080u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(core.built == 1);
   legacy_expect_blocks(&f, 1920u, 1080u, 0u, 0u);
   CHECK(strstr(f.logText, "native=3133440 segmap=0 directMv=0 aux=4096") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
   CHECK(core.built == 0);
}

static void
test_legacy_build_vp8(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* VP8 176×144：另有一块分段图（脚本：SegmapSize 64，FrameSize 40,960）。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u, 144u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   legacy_expect_blocks(&f, 176u, 144u, 64u, 0u);
   CHECK(strstr(f.logText, "native=40960 segmap=64 directMv=0 aux=4096") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

static void
test_legacy_build_mpeg4(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* MPEG-4 720×576：另有一块直接模式缓冲（脚本：DirectMvSize 25,920，FrameSize
    * 622,592）。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 720u,
                       576u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   legacy_expect_blocks(&f, 720u, 576u, 0u, 25920u);
   CHECK(strstr(f.logText, "native=622592 segmap=0 directMv=25920 aux=4096") !=
         NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

static void
test_legacy_build_oversize(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* 1936×1088 越出布局的宽上界：建立失败，一行原因（字段 size、原因码 SIZE），
    * 此时还没有建任何块。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1936u,
                       1088u);
   CHECK(VideoCoreDecBuild(&core) != 0);
   CHECK(core.built == 0);
   CHECK(f.blockCount == 0u);
   CHECK(f.releaseCount == 0u);
   CHECK(f.logCount == 1u);
   if (f.logCount == 1u) {
      CHECK(strstr(f.logText, "vcodec_vdpu121_layout rejected") != NULL);
      CHECK(strstr(f.logText, "field=size value=1936x1088 code=SIZE") != NULL);
   }
}

static void
test_legacy_node_check(void)
{
   /* 旧格式要求作业上下文与主上下文是同一份：不同时拒绝（字段 node_job）。 */
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1920u, 1080u,
                (uint32_t)DXGIF_NV12);   /* node_job 是另一份 */
   CHECK(VideoCoreDecBuild(&core) != 0);
   CHECK(core.built == 0);
   CHECK(f.logCount == 1u);
   if (f.logCount == 1u)
      CHECK(strstr(f.logText, "field=node_job") != NULL);

   /* AV1 相反：两份相同的时候拒绝（字段 node2，原有判定不变）。 */
   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_AV1_MAIN, 1920u,
                1080u, (uint32_t)DXGIF_NV12);
   core2.node_job = core2.node_home;
   CHECK(VideoCoreDecBuild(&core2) != 0);
   CHECK(core2.built == 0);
   CHECK(f2.logCount == 1u);
   if (f2.logCount == 1u)
      CHECK(strstr(f2.logText, "field=node2") != NULL);
}

static void
test_legacy_heap_bytes(void)
{
   /* 六种旧格式不再回 -1：值等于"辅助块 × 4 + 码流块 × 4 + 解码器级块 +
    * 128 × FrameSize"。原生块的大小、分段图与直接模式缓冲按 LegacyBlockSizes
    * 现算（与建解码器同一入口），其中 176×144 的分段图 64、720×576 的直接模式
    * 缓冲 25,920 与 1920×1080 的 FrameSize 3,133,440 是参考实现第 1 节的值。 */
   const uint32_t codecs[6] = {
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG1,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2AND1,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP,
      (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_ASP,
      (uint32_t)d3d10umd_vidcaps::CODEC_VP8,
   };
   for (unsigned c = 0; c < 6u; ++c) {
      const uint32_t width = 1920u, height = 1080u;
      const d3d10umd_vidlegacy::LegacyBlocksResult bs =
         d3d10umd_vidlegacy::LegacyBlockSizes((d3d10umd_vidcaps::Codec)codecs[c],
                                              width, height);
      CHECK(bs.status == d3d10umd_vidlegacy::LEGACY_BLOCKS_OK);
      const uint32_t streamLen = d3d10umd_vidcaps::BitstreamBufferSize(width, height);
      const uint64_t want =
         ((uint64_t)streamLen + bs.sizes.auxSize) * JOB_SLOT_COUNT +
         bs.sizes.segmapSize + bs.sizes.directMvSize +
         (uint64_t)VCODEC_VDPU121_MAX_SURFACES * bs.sizes.frameSize;

      uint64_t bytes = 0u;
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_NV12, 3u,
                                  &bytes) == 0);
      CHECK(bytes == want);

      /* 原生缓冲不按 max_dpb（按 128 个号取上界），输出格式不进算式。 */
      uint64_t bytes2 = 0u;
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_NV12, 127u,
                                  &bytes2) == 0);
      CHECK(bytes2 == bytes);
      CHECK(VideoCoreDecHeapBytes(codecs[c], width, height, (uint32_t)DXGIF_P010, 3u,
                                  &bytes2) == 0);
      CHECK(bytes2 == bytes);
   }

   /* 脚本值的抽查：VP8 176×144 含 64 字节分段图，MPEG-4 720×576 含 25,920 字节
    * 直接模式缓冲。 */
   uint64_t bytes = 0u;
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u, 144u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) == 0);
   CHECK(bytes ==
         ((uint64_t)d3d10umd_vidcaps::BitstreamBufferSize(176u, 144u) + 4096u) *
            JOB_SLOT_COUNT +
            64u + (uint64_t)VCODEC_VDPU121_MAX_SURFACES * 40960u);
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 720u,
                               576u, (uint32_t)DXGIF_NV12, 3u, &bytes) == 0);
   CHECK(bytes ==
         ((uint64_t)d3d10umd_vidcaps::BitstreamBufferSize(720u, 576u) + 4096u) *
            JOB_SLOT_COUNT +
            25920u + (uint64_t)VCODEC_VDPU121_MAX_SURFACES * 622592u);

   /* 越界回非 0；四种已上板格式照旧回块清单的大小。 */
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1936u, 1088u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) != 0);
   CHECK(VideoCoreDecHeapBytes((uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                               (uint32_t)DXGIF_NV12, 3u, &bytes) == 0);
   CHECK(bytes != 0u);
}

static void
test_legacy_native_release(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   /* VP8 176×144（脚本：FrameSize 40,960）：按表面号懒建两块原生缓冲，重复的号
    * 重用已建的块，越界号拒绝；拆时放块的次数等于建的次数。 */
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u, 144u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 8 个作业槽块 + 1 块分段图 */

   CHECK(VideoCoreDecLegacyNativeFor(&core, 5u) == 0);
   CHECK(f.blockCount == base + 1u);
   CHECK(f.blocks[base].bytes == 40960u);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 9u) == 0);
   CHECK(f.blockCount == base + 2u);
   CHECK(f.blocks[base + 1u].bytes == 40960u);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 5u) == 0);
   CHECK(f.blockCount == base + 2u);     /* 同一号重用已建的块 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 128u) != 0);
   CHECK(f.blockCount == base + 2u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   /* 不是旧格式解码器：拒绝，不建块。 */
   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   const unsigned base2 = f2.blockCount;
   CHECK(VideoCoreDecLegacyNativeFor(&core2, 3u) != 0);
   CHECK(f2.blockCount == base2);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

static void
test_legacy_surface_forget(void)
{
   Fake f;
   memset(&f, 0, sizeof f);

   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 1920u,
                       1080u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;

   /* 懒建 7 号的原生缓冲：块的 32 位地址记进表面表（提交之前库要按表项核对）。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   CHECK(f.blockCount == base + 1u);
   const uint64_t nativeVa = f.blocks[base].va;

   /* 按号清项：清掉的项不再有表项，再清一次没有可清的；原生块保留（同一号再作
    * 当前帧时重用已建的块，并重记表项）。 */
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 0);
   CHECK(f.blockCount == base + 1u);     /* 原生块没有放 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   CHECK(f.blockCount == base + 1u);     /* 重用，没有新块 */
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);

   /* 按亮度地址清项对旧格式解码器不改表：先重记表项（7 号再作当前帧一次），给了
    * 原生块的地址也清不到（清了的话，下面的按号清项就找不到这一项）。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   VideoCoreDecSurfaceClearLuma(&core, nativeVa, "test");
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 7u) == 0);
   VideoCoreDecSurfaceClearLuma(&core, 0x30000000u, "test");
   CHECK(VideoCoreDecLegacyForget(&core, 7u) == 1);

   /* 没有表项的号、越界的号与非旧格式解码器：没有可清的。 */
   CHECK(VideoCoreDecLegacyForget(&core, 3u) == 0);
   CHECK(VideoCoreDecLegacyForget(&core, 128u) == 0);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);

   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_H264, 1920u, 1088u,
                (uint32_t)DXGIF_NV12);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   CHECK(VideoCoreDecLegacyForget(&core2, 3u) == 0);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

/* ---- 7. 旧格式（VDPU121）的结束帧 ---- */

/* tcela-6.bits 第一个序列头的两张矩阵（码流次序 = Z 字形次序；与 vcodec_mpeg2_test.c
 * 的 Q1 输入同源），脚本生成，不手改。 */
static const uint16_t tcela6_intra_zz[64] = { 8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29, 29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83 };
static const uint16_t tcela6_inter_zz[64] = { 16, 17, 17, 19, 18, 19, 20, 20, 20, 20, 22, 21, 22, 21, 22, 23, 23, 24, 23, 24, 23, 25, 25, 26, 25, 26, 24, 25, 26, 26, 27, 27, 28, 27, 27, 26, 28, 29, 29, 30, 29, 29, 28, 31, 31, 32, 31, 32, 30, 33, 34, 33, 34, 33, 36, 35, 36, 35, 38, 39, 38, 41, 40, 43 };

/* vp80-00-comprehensive-001.ivf 第 0 帧（关键帧）与第 1 帧，原样取自 IVF 帧载荷，
 * 脚本生成，不手改（与 vcodec_vp8_test.c 的同名数组同源）。 */
static const uint8_t vp8_001_f0[664] = {
   0x50, 0x1D, 0x00, 0x9D, 0x01, 0x2A, 0xB0, 0x00, 0x90, 0x00, 0x00, 0x07, 0x08, 0x85, 0x85, 0x88,
   0x85, 0x84, 0x88, 0x02, 0x02, 0x03, 0x55, 0xD2, 0x82, 0xF1, 0x8E, 0xD1, 0x00, 0x13, 0xEE, 0x83,
   0x17, 0x70, 0xD0, 0xF8, 0x34, 0xDC, 0x9E, 0x9A, 0x6F, 0x7A, 0x6B, 0xB0, 0x26, 0x33, 0xF7, 0xE1,
   0xBA, 0x59, 0xEF, 0x1E, 0x97, 0xE6, 0xC4, 0x4E, 0x49, 0x72, 0x22, 0x6D, 0x72, 0x1A, 0xEB, 0x53,
   0x48, 0x32, 0x3A, 0x22, 0x44, 0x5A, 0x61, 0xC5, 0x1F, 0xD8, 0xB2, 0xF3, 0x3C, 0xB6, 0x40, 0x7B,
   0x7B, 0x83, 0x74, 0xB8, 0x56, 0xFB, 0xDC, 0xAC, 0x00, 0x01, 0x55, 0xFC, 0x9D, 0xDA, 0x9C, 0x5F,
   0xF0, 0xFE, 0x7A, 0xF1, 0xC4, 0x9A, 0xA9, 0x04, 0x0A, 0xFD, 0x51, 0xE2, 0xCA, 0x64, 0x57, 0xDA,
   0x5C, 0x0C, 0x16, 0x95, 0x54, 0x79, 0x48, 0xDC, 0x2C, 0x26, 0xF9, 0x27, 0x52, 0x1F, 0xC2, 0xD6,
   0x6E, 0xDC, 0xA6, 0xAE, 0x95, 0x02, 0xFF, 0xAF, 0xA7, 0xDD, 0xA1, 0xB1, 0x7E, 0x03, 0x8D, 0x98,
   0x14, 0x6C, 0x80, 0x39, 0x86, 0x65, 0x13, 0x33, 0xAD, 0xDC, 0x2E, 0x84, 0xAA, 0xA8, 0xAA, 0xE4,
   0x93, 0x10, 0x18, 0xCA, 0x31, 0xE8, 0xA2, 0x1B, 0x49, 0x9E, 0xC0, 0xE2, 0x94, 0xC6, 0x80, 0x70,
   0xE0, 0xF8, 0x41, 0x91, 0x92, 0xC4, 0xAB, 0xF1, 0x46, 0xDE, 0x8B, 0xFE, 0x3C, 0x3E, 0x2D, 0xC0,
   0xB4, 0x90, 0xC3, 0x62, 0xEF, 0xC7, 0xFB, 0x8F, 0xE0, 0x13, 0x79, 0x0F, 0x52, 0x64, 0xFB, 0x2B,
   0x65, 0x17, 0x6F, 0x25, 0x2A, 0x9C, 0xFB, 0x98, 0x86, 0xB4, 0x09, 0x8B, 0x37, 0x67, 0x54, 0x32,
   0x7E, 0xCC, 0x07, 0xFF, 0xB4, 0x15, 0xD0, 0x11, 0x30, 0x2E, 0x0F, 0x12, 0xC9, 0xFF, 0xFD, 0x9B,
   0x69, 0x44, 0x65, 0x60, 0xFE, 0xFF, 0xAB, 0x52, 0x8A, 0x9A, 0x31, 0xBD, 0xCC, 0x8D, 0x1E, 0x31,
   0x35, 0x8A, 0x27, 0x32, 0x9D, 0xD2, 0xCA, 0xC8, 0x26, 0x0A, 0xE2, 0x4A, 0x12, 0xBA, 0x3B, 0x8B,
   0x89, 0xA1, 0x3B, 0x05, 0x54, 0x96, 0xCC, 0xE6, 0x6A, 0x56, 0x3E, 0xCD, 0xD6, 0x13, 0x46, 0x40,
   0x21, 0x64, 0x0B, 0xA3, 0xF9, 0x0A, 0x9A, 0xB4, 0x66, 0xE3, 0x5B, 0x36, 0xEA, 0x0A, 0x56, 0xBF,
   0xF3, 0xAC, 0x42, 0xCD, 0x7A, 0x36, 0xCE, 0xC3, 0x4B, 0x15, 0x6B, 0xDB, 0x6E, 0x23, 0x94, 0x69,
   0x44, 0xD4, 0x42, 0x51, 0x8F, 0x21, 0x41, 0x4A, 0x24, 0x15, 0x0D, 0xEA, 0x3B, 0x5F, 0xDD, 0xC2,
   0xF1, 0x0F, 0x9B, 0x73, 0x49, 0x3E, 0x82, 0x16, 0x44, 0x77, 0x0F, 0x80, 0x35, 0x04, 0x1A, 0x7F,
   0xB3, 0x17, 0xAC, 0xF9, 0x38, 0xC9, 0x57, 0x74, 0xCD, 0x03, 0x95, 0xBB, 0xEC, 0xE4, 0x53, 0x2A,
   0x6F, 0xF1, 0x51, 0x12, 0xD7, 0x78, 0xAF, 0x3A, 0x77, 0x86, 0x21, 0xFA, 0xA8, 0x05, 0x99, 0x9A,
   0xC8, 0x9B, 0x4E, 0x72, 0xC9, 0xD5, 0x75, 0x7E, 0x7F, 0x09, 0xDF, 0x02, 0x70, 0x59, 0xC4, 0x28,
   0x04, 0x88, 0x4F, 0x59, 0xE8, 0x30, 0xC9, 0x66, 0xA2, 0x51, 0xEF, 0x40, 0xC5, 0xBC, 0xAC, 0x74,
   0x03, 0xFF, 0x6A, 0xB2, 0xD4, 0x1A, 0x3B, 0x2C, 0x4A, 0x66, 0xA8, 0xED, 0x18, 0x62, 0x93, 0x4A,
   0xCB, 0x07, 0x86, 0x7B, 0x70, 0x0F, 0xB0, 0x5E, 0xA6, 0xDD, 0xE1, 0x1A, 0x99, 0xD3, 0x2A, 0xF7,
   0x98, 0x06, 0x93, 0xBF, 0xA7, 0x8E, 0x13, 0x50, 0x44, 0xBC, 0xCE, 0x36, 0x17, 0x1B, 0x1F, 0x15,
   0xB3, 0x22, 0x3E, 0xD9, 0x88, 0xE3, 0xA4, 0xA1, 0x60, 0xDE, 0x37, 0x53, 0x0B, 0xBE, 0x0C, 0xE8,
   0xD0, 0xFA, 0xDD, 0x1F, 0xA6, 0xDA, 0xF7, 0xB3, 0x97, 0x44, 0xF1, 0x23, 0x29, 0xEE, 0xBF, 0xF6,
   0xF2, 0x1D, 0xD8, 0x58, 0x20, 0xD7, 0x77, 0xA6, 0xF9, 0xB0, 0x6B, 0xCD, 0xDA, 0x06, 0xC0, 0x2F,
   0x50, 0x95, 0xC6, 0x07, 0x2A, 0xBF, 0x46, 0x27, 0x59, 0x52, 0xC3, 0xC7, 0xE6, 0xD7, 0xCB, 0x00,
   0x53, 0x76, 0x3E, 0x44, 0x4F, 0xAB, 0x4D, 0xBD, 0xFF, 0x5D, 0xEA, 0xF3, 0xA9, 0x14, 0x0E, 0x4D,
   0xB9, 0xE4, 0xDE, 0x9E, 0xB0, 0xA7, 0xF1, 0x41, 0x79, 0x30, 0xA4, 0xA8, 0x2E, 0xB5, 0x42, 0x40,
   0x08, 0xF8, 0x00, 0xBF, 0xDC, 0xE4, 0xE0, 0xFF, 0x54, 0x1B, 0x34, 0xE2, 0xED, 0x2C, 0x03, 0x96,
   0x9E, 0xB9, 0xEA, 0x6D, 0x46, 0xA9, 0x51, 0x6C, 0xFF, 0xA2, 0xD1, 0x84, 0x0B, 0xA9, 0xD5, 0xD2,
   0xB5, 0x08, 0x62, 0x17, 0x7F, 0x5C, 0xCC, 0xDB, 0x5C, 0x2B, 0xE1, 0x2A, 0x6D, 0x45, 0xF8, 0xF0,
   0x32, 0x58, 0xB4, 0xC8, 0x36, 0x2C, 0xA6, 0x1B, 0xC4, 0x87, 0x4D, 0x29, 0xE6, 0x2F, 0x3B, 0x2E,
   0xD2, 0x80, 0x75, 0xF9, 0x81, 0x22, 0x2E, 0x5E, 0x61, 0xF7, 0xAC, 0xB0, 0xB6, 0x35, 0xD8, 0x38,
   0xA8, 0xF4, 0xEF, 0xAC, 0xE7, 0x3A, 0x87, 0xFF, 0x0D, 0x84, 0x94, 0x4C, 0x6D, 0x81, 0x01, 0xD0,
   0x83, 0x65, 0x16, 0x57, 0xB4, 0x6C, 0x8E, 0x00,
};
static const uint8_t vp8_001_f1[554] = {
   0x51, 0x0C, 0x00, 0x00, 0x10, 0x10, 0x00, 0x1E, 0xCB, 0x03, 0xDC, 0xC3, 0xED, 0xEF, 0x1D, 0x30,
   0xE3, 0x45, 0xC8, 0x86, 0xA6, 0xA4, 0x9C, 0x8E, 0x72, 0xEE, 0xAE, 0x46, 0x79, 0x53, 0x58, 0x0B,
   0x01, 0xB1, 0xF4, 0x06, 0x5C, 0xC0, 0x18, 0xB8, 0x2B, 0xA0, 0x00, 0x3F, 0x06, 0x9A, 0x28, 0x55,
   0x3B, 0x5F, 0x2B, 0x02, 0x14, 0x03, 0x93, 0xDF, 0x09, 0xE3, 0x22, 0x23, 0x53, 0xD3, 0xA8, 0x84,
   0x34, 0x05, 0x0D, 0xEC, 0xA9, 0x49, 0x72, 0xEE, 0x9F, 0x4A, 0x0E, 0xBE, 0x98, 0xBC, 0x01, 0x08,
   0x9E, 0xD5, 0x6A, 0xB2, 0x47, 0x0C, 0x19, 0xE0, 0x60, 0x3E, 0x3C, 0x75, 0xEF, 0x65, 0xC6, 0x6C,
   0x4F, 0xDB, 0x05, 0x38, 0x40, 0xFD, 0xE0, 0x05, 0x6B, 0xB5, 0x02, 0xC3, 0xEB, 0x8E, 0x18, 0x64,
   0xF9, 0xE7, 0x7C, 0x98, 0x43, 0x2A, 0x5A, 0x80, 0xFB, 0xEA, 0x20, 0x08, 0x98, 0x56, 0x73, 0x16,
   0x26, 0x38, 0x5F, 0x3A, 0x7B, 0x7E, 0xF3, 0x0F, 0xE3, 0xBB, 0xA8, 0x76, 0x58, 0xBC, 0xB6, 0xFD,
   0xA2, 0x66, 0xDB, 0xFF, 0x84, 0x61, 0x29, 0xF4, 0x93, 0x23, 0x7E, 0x78, 0x4C, 0x1C, 0x31, 0x45,
   0xB4, 0x1A, 0xA7, 0x0E, 0x1C, 0xAA, 0x7A, 0xDD, 0x85, 0xDA, 0xE5, 0xA8, 0x92, 0xCA, 0x81, 0xAC,
   0x72, 0x5D, 0xA1, 0x12, 0x18, 0xF9, 0xEE, 0xFD, 0x31, 0xF3, 0xDF, 0x4B, 0x87, 0x75, 0x80, 0x2C,
   0x12, 0x03, 0xB6, 0x1F, 0x08, 0x3C, 0x7B, 0x32, 0x89, 0xE1, 0xAE, 0xA6, 0x41, 0x43, 0x4D, 0xD6,
   0xBB, 0x0D, 0x9C, 0x9D, 0x36, 0x35, 0xC5, 0xA7, 0xF8, 0xEC, 0x18, 0xD2, 0x12, 0x9B, 0x90, 0x84,
   0x9C, 0xD8, 0x92, 0x7E, 0xE9, 0xBA, 0x97, 0x53, 0x53, 0xCB, 0x07, 0xDA, 0x81, 0xD0, 0x5F, 0xD6,
   0x87, 0x94, 0x64, 0xB9, 0xCA, 0x33, 0x2C, 0xB8, 0x14, 0x04, 0x13, 0xE4, 0x1B, 0xE3, 0xB5, 0x1F,
   0xCB, 0xFC, 0xF1, 0x79, 0xC6, 0xC6, 0x32, 0xCF, 0x28, 0x2E, 0x05, 0x8A, 0xE4, 0x57, 0x08, 0x23,
   0xD7, 0x31, 0xEF, 0x81, 0x8A, 0x0A, 0xAB, 0x2E, 0x80, 0x1E, 0x4A, 0x95, 0x78, 0x69, 0xED, 0xF6,
   0x00, 0x55, 0x5C, 0x38, 0x1F, 0x8C, 0xD9, 0x6E, 0x6C, 0x1E, 0xCE, 0x1C, 0xA4, 0xF9, 0x1D, 0xFF,
   0xE6, 0xCD, 0x66, 0xC3, 0x35, 0xE8, 0x84, 0xD7, 0xE4, 0xAC, 0xBF, 0x5B, 0x6F, 0x32, 0x7E, 0x55,
   0x66, 0xB2, 0xA8, 0x1E, 0x8B, 0xCB, 0x70, 0xCF, 0xA1, 0x63, 0xD4, 0xA8, 0xB1, 0xC0, 0x1F, 0xA6,
   0xBF, 0xCF, 0x6B, 0xAF, 0xB4, 0xBC, 0x38, 0x12, 0xBC, 0x1E, 0x72, 0x48, 0x7D, 0xC9, 0xC9, 0xE9,
   0x28, 0xD0, 0xCD, 0xE3, 0xF5, 0x45, 0x91, 0xAD, 0x7B, 0xBA, 0x5B, 0x10, 0xD3, 0x85, 0xAD, 0x49,
   0x15, 0xF6, 0x89, 0x3E, 0x50, 0x21, 0x18, 0xDC, 0x4E, 0xCE, 0xBD, 0x6C, 0xE9, 0xA9, 0x40, 0xF3,
   0x78, 0x97, 0xF9, 0x71, 0xE0, 0x18, 0x32, 0xAD, 0xAC, 0xF8, 0x3F, 0x42, 0xA7, 0x43, 0x2B, 0x32,
   0xBD, 0xAD, 0x77, 0xB5, 0x87, 0xF8, 0xE0, 0xFE, 0x7E, 0x93, 0xB7, 0xFE, 0x40, 0x19, 0x29, 0x4E,
   0x4B, 0x80, 0x77, 0x0F, 0xA8, 0xC0, 0x17, 0xA1, 0xF1, 0xB8, 0x4F, 0x6C, 0xEE, 0x08, 0xE6, 0x78,
   0x98, 0x45, 0x71, 0xBF, 0xEA, 0xE9, 0x34, 0x3A, 0x49, 0x44, 0xC8, 0xB1, 0x79, 0x5C, 0x14, 0x37,
   0xF4, 0x77, 0xF8, 0x8F, 0xDA, 0xE6, 0x8E, 0x6C, 0x20, 0xF7, 0x75, 0x35, 0x8C, 0x43, 0x49, 0x21,
   0x34, 0xB0, 0x19, 0x16, 0x2F, 0x2B, 0x9A, 0x64, 0x8F, 0x39, 0x45, 0x9B, 0x7A, 0x27, 0x96, 0xC6,
   0x4D, 0x95, 0xDC, 0x03, 0x6C, 0xEA, 0xEA, 0x60, 0xA8, 0x16, 0xB4, 0x24, 0xA6, 0x9A, 0x68, 0x49,
   0xCB, 0xF2, 0x22, 0xB5, 0xDA, 0x2D, 0xD2, 0x0C, 0xAD, 0x57, 0xBA, 0x5A, 0x8D, 0xA0, 0x0A, 0x98,
   0x31, 0x64, 0xAD, 0x9A, 0xA0, 0x6B, 0x40, 0xCD, 0x90, 0xBA, 0x16, 0xC5, 0x22, 0x92, 0x70, 0x00,
   0x0E, 0xFD, 0x70, 0x4A, 0x48, 0x58, 0xA7, 0xE6, 0x1C, 0x4A, 0xC3, 0x07, 0xE9, 0xE0, 0x39, 0x1E,
   0x96, 0x38, 0x8C, 0x5E, 0xC1, 0x5B, 0x26, 0x43, 0xD9, 0xC0,
};

/* MPEG-2 用例 A 的输入（vcodec_mpeg2_test.c：tcela-6 的 P 帧图 720x480，当前端 2、
 * 前向 1，三片，片位置不在缓冲起点）。 */
static void
mpeg2_frame_a_input(VideoCoreFrameIn *in, DXVA_PictureParameters *pp,
                    DXVA_SliceInfo *slices)
{
   memset(pp, 0, sizeof *pp);
   pp->wDecodedPictureIndex = 2u;
   pp->wForwardRefPictureIndex = 1u;
   pp->wBackwardRefPictureIndex = 0xFFFFu;
   pp->wPicWidthInMBminus1 = 44u;
   pp->wPicHeightInMBminus1 = 29u;
   pp->bPicStructure = 3u;
   pp->bChromaFormat = 1u;
   pp->wBitstreamFcodes = 0x22FFu;
   pp->wBitstreamPCEelements = 0x7D90u;
   static const struct { uint32_t loc, bits; } k_slices[3] = {
      { 13u, 8000u }, { 1013u, 7200u }, { 1913u, 9600u },
   };
   for (unsigned i = 0; i < 3u; ++i) {
      memset(&slices[i], 0, sizeof slices[i]);
      slices[i].dwSliceDataLocation = k_slices[i].loc;
      slices[i].dwSliceBitsInBuffer = k_slices[i].bits;
   }
   memset(in, 0, sizeof *in);
   in->slot = 0u;
   in->frame = 0u;
   in->stream_bytes = 3113u;
   in->slice_cap = 544u;
   in->pic = pp;
   in->slices = slices;
   in->qm = NULL;
   legacy_frame_buffers(in, (uint32_t)sizeof(DXVA_PictureParameters), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 3u, in->stream_bytes);
}

/* MPEG-2 720x480 一帧（tcela-6 的输入）：调用次序 sync_before、submit、sync_after、
 * native_copy、record；提交的写表与库对同一输入的结果逐字节相同（表面表的当前
 * 号 Luma 即结束帧建的原生块地址）。 */
static void
test_legacy_mpeg2_frame(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 四个作业槽各两块 */
   CHECK(base == 8u);

   /* 前向参考 1 号的原生块预建（真实序列里它由更早的帧建）。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   CHECK(f.blockCount == base + 1u);
   const uint32_t vaFwd = (uint32_t)f.blocks[base].va;

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   DXVA_QmatrixData qm;
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);
   memset(&qm, 0, sizeof qm);
   qm.bNewQmatrix[0] = 1u;
   qm.bNewQmatrix[1] = 1u;
   memcpy(qm.Qmatrix[0], tcela6_intra_zz, sizeof tcela6_intra_zz);
   memcpy(qm.Qmatrix[1], tcela6_inter_zz, sizeof tcela6_inter_zz);
   in.qm = &qm;
   FrameBuffersRecord(in.buffers, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                      (uint32_t)sizeof(DXVA_QmatrixData));

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.syncBeforeCount == 1u);
   CHECK(f.submitCount == 1u);
   /* 旧格式的拷贝不走 GPU 等待（sync_after 只给四种已上板格式的 P010 转换用），
    * 改 CPU 等视频栅栏到本帧的值。 */
   CHECK(f.syncAfterCount == 0u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == f.submittedFence);
   CHECK(f.blockCount == base + 2u);   /* 当前号 2 的原生块在结束帧建 */
   CHECK(f.mapCount == 1u);            /* 只有辅助块要 CPU 映射（码流不映射） */
   CHECK(f.unmapCount == 1u);

   /* 调用次序：sync_before、submit、bindings_wait（CPU 等本帧栅栏）、native_copy、
    * record；拷贝的源大小是布局的 FrameSize（720×480 = 520,192，脚本）。 */
   CHECK(f.opCount == 5u);
   if (f.opCount == 5u) {
      CHECK(f.ops[0].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[1].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[2].kind == FAKE_OP_BINDINGS_WAIT);
      CHECK(f.ops[2].arg == f.submittedFence);
      CHECK(f.ops[3].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[3].arg == 520192u);
      CHECK(f.ops[4].kind == FAKE_OP_RECORD);
      CHECK(f.ops[4].arg == f.submittedFence);
   }

   /* 写表与库对同一输入的结果逐字节相同：表面表副本取当时的表项（前向 1 与
    * 当前 2 的原生块地址、VopType 全 0），码流与量化表地址取本作业槽的块。 */
   VCODEC_VDPU121_SURFACE surf[VCODEC_VDPU121_MAX_SURFACES];
   memset(surf, 0, sizeof surf);
   surf[1].Luma = vaFwd;
   surf[2].Luma = (uint32_t)f.blocks[base + 1u].va;
   VCODEC_MPEG2_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &pp;
   lin.Qm = &qm;
   lin.Slices = slices;
   lin.SliceCount = 3u;
   lin.Mode = VCODEC_MPEG2_MODE_MPEG2;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamLength = in.stream_bytes;
   lin.Surfaces = surf;
   lin.QtableGpu = (uint32_t)f.blocks[1].va;
   lin.QtableCpu = (uint8_t *)f.blocks[1].host;
   RKG_VID_SUB_PRIV want;
   VCODEC_MPEG2_STATE st;
   VCODEC_MPEG2_ERROR err;
   vcodec_mpeg2_state_init(&st);
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   CHECK(vcodec_mpeg2_build(&lin, &st, &want, &err) == VCODEC_MPEG2_OK);
   if (err.Code != VCODEC_MPEG2_OK)
      fprintf(stderr, "  direct mpeg2 build: %s %s value=%u\n",
              vcodec_mpeg2_reason_name(err.Code),
              err.Field ? err.Field : "?", err.Value);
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

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-2 提交失败：FAILED、stage Submit；置"等关键帧"，下一帧非关键帧被拒
 * （字段 wait-key），关键帧到来恢复。 */
static void
test_legacy_mpeg2_submit_failure(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.submitResult = VIDEO_SUBMIT_FAILED;
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "Submit") == 0);
   CHECK(f.submitCount == 1u);
   CHECK(f.recordCount == 0u);
   CHECK(f.logCount >= 1u);
   CHECK(strstr(f.logText, "legacy waits for a keyframe") != NULL);

   /* 提交失败之后等关键帧：同一输入（P 帧）被拒，字段 wait-key、取值 bPicIntra
    * 的 0。 */
   f.submitResult = VIDEO_SUBMIT_OK;
   f.logText[0] = '\0';
   f.logCount = 0u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 1u);      /* 没有新的提交 */
   CHECK(strstr(f.logText, "field=wait-key value=0") != NULL);

   /* 关键帧（I 帧图，bPicIntra = 1）恢复并提交成功。 */
   DXVA_PictureParameters ppI;
   DXVA_SliceInfo slicesI[3];
   VideoCoreFrameIn inI;
   mpeg2_frame_a_input(&inI, &ppI, slicesI);
   ppI.bPicIntra = 1u;
   ppI.wForwardRefPictureIndex = 0xFFFFu;
   const VideoCoreDecOutcome o3 = VideoCoreDecEndFrame(&core, &inI, &sink);
   CHECK(o3.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-2 库拒绝（wBadSliceChopping = 1，片被切开）：REJECTED，日志行含库原因
 * 短名与字段；置"等关键帧"，下一帧非关键帧被拒，关键帧恢复。 */
static void
test_legacy_mpeg2_lib_reject(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);
   slices[0].wBadSliceChopping = 1u;
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=slice.bad_slice_chopping value=1") != NULL);
   CHECK(strstr(f.logText, "code=8 (SLICE_CHOP)") != NULL);
   CHECK(strstr(f.logText, "legacy waits for a keyframe") != NULL);

   /* 等待中非关键帧被拒。 */
   f.logText[0] = '\0';
   f.logCount = 0u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(strstr(f.logText, "field=wait-key value=0") != NULL);

   /* 关键帧恢复。 */
   DXVA_PictureParameters ppI;
   DXVA_SliceInfo slicesI[3];
   VideoCoreFrameIn inI;
   mpeg2_frame_a_input(&inI, &ppI, slicesI);
   ppI.bPicIntra = 1u;
   ppI.wForwardRefPictureIndex = 0xFFFFu;
   const VideoCoreDecOutcome o3 = VideoCoreDecEndFrame(&core, &inI, &sink);
   CHECK(o3.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-2 的 bChromaFormat 0/2/3 与 wBadSliceChopping 1/2/3、MPEG-4 的
 * wBadSliceChopping 1/2/3：SDK 头里"未定/未指定"一类的取值各经结束帧的真实
 * 库入口输一遍，核库的拒绝（原因码、字段与取值）。 */
static void
test_legacy_undocumented_values(void)
{
   /* MPEG-2：bChromaFormat 不是 1 的三组都按 CHROMA 拒（字段 pp.chroma_format，
    * 取值即交来的值）。 */
   for (unsigned chroma = 0u; chroma <= 3u; ++chroma) {
      if (chroma == 1u)
         continue;
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                          480u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      DXVA_PictureParameters pp;
      DXVA_SliceInfo slices[3];
      VideoCoreFrameIn in;
      mpeg2_frame_a_input(&in, &pp, slices);
      pp.bPicIntra = 1u;               /* 关键帧：每次迭代都过等关键帧判定 */
      pp.wForwardRefPictureIndex = 0xFFFFu;
      pp.bChromaFormat = (BYTE)chroma;
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      char want[96];
      snprintf(want, sizeof want, "field=pp.chroma_format value=%u", chroma);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(f.submitCount == 0u);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "(CHROMA)") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* MPEG-2：wBadSliceChopping 1/2/3 都按 SLICE_CHOP 拒。 */
   for (unsigned chop = 1u; chop <= 3u; ++chop) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                          480u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      DXVA_PictureParameters pp;
      DXVA_SliceInfo slices[3];
      VideoCoreFrameIn in;
      mpeg2_frame_a_input(&in, &pp, slices);
      pp.bPicIntra = 1u;
      pp.wForwardRefPictureIndex = 0xFFFFu;
      slices[0].wBadSliceChopping = (WORD)chop;
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      char want[96];
      snprintf(want, sizeof want, "field=slice.bad_slice_chopping value=%u", chop);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "(SLICE_CHOP)") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }

   /* MPEG-4：wBadSliceChopping 1/2/3 都按 SLICE_CHOP 拒（I-VOP，量化矩阵不用）。 */
   for (unsigned chop = 1u; chop <= 3u; ++chop) {
      Fake f;
      memset(&f, 0, sizeof f);
      struct VideoCoreDecoder core;
      legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP,
                          544u, 352u);
      CHECK(VideoCoreDecBuild(&core) == 0);
      DXVA_PicParams_MPEG4_PART2 pp;
      DXVA_SliceInfo slice;
      VideoCoreFrameIn in;
      memset(&pp, 0, sizeof pp);
      pp.vop_coded = 1u;
      pp.vop_coding_type = 0u;
      pp.vop_width = 544u;
      pp.vop_height = 352u;
      pp.vop_quant = 4u;
      pp.wDecodedPictureIndex = 2u;
      pp.wForwardRefPictureIndex = 0xFFFFu;
      pp.wBackwardRefPictureIndex = 0xFFFFu;
      memset(&slice, 0, sizeof slice);
      slice.dwSliceDataLocation = 0u;
      slice.wMBbitOffset = 50u;
      slice.wBadSliceChopping = (WORD)chop;
      memset(&in, 0, sizeof in);
      in.slot = 0u;
      in.stream_bytes = 4096u;
      in.slice_cap = 544u;
      in.pic = &pp;
      in.slices = &slice;
      legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                           (uint32_t)sizeof(DXVA_SliceInfo), 1u, in.stream_bytes);
      const VideoCoreFrameSink sink = fake_sink_legacy(&f);
      const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
      char want[96];
      snprintf(want, sizeof want, "field=slice.bad_slice_chopping value=%u", chop);
      CHECK(o.result == VIDEO_DEC_REJECTED);
      CHECK(strstr(f.logText, want) != NULL);
      CHECK(strstr(f.logText, "(SLICE_CHOP)") != NULL);
      VideoCoreDecDestroy(&core);
      CHECK(f.releaseCount == f.blockCount);
   }
}

/* MPEG-4 544x352：P-VOP 解进 1 号（预建 0、1 两块原生块），随后 B-VOP 解进 2 号。
 * B 帧提交的写表与库对同一输入的结果逐字节相同——副本里 1 号的 VopType 是 1
 * （P 成功之后结束帧记入的），寄存器 136 的 prev_pic_type 由它来，若结束帧没记
 * VopType 这一比对不成立。 */
static void
test_legacy_mpeg4_pvop_bvop(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 8 块 + 1 块直接模式缓冲 */
   CHECK(base == 9u);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   CHECK(f.blockCount == base + 2u);
   const uint32_t va0 = (uint32_t)f.blocks[base].va;
   const uint32_t va1 = (uint32_t)f.blocks[base + 1u].va;
   const uint32_t vaDirectMv = (uint32_t)f.blocks[8].va;

   /* P-VOP：vcodec_mpeg4_test.c 用例 M2 的字段（320x240 的字段宽高换成 544x352），
    * 当前 1、前向 0，一片。 */
   DXVA_PicParams_MPEG4_PART2 ppP;
   DXVA_SliceInfo sliceP;
   VideoCoreFrameIn inP;
   memset(&ppP, 0, sizeof ppP);
   ppP.vop_coded = 1u;
   ppP.vop_coding_type = 1u;
   ppP.vop_width = 544u;
   ppP.vop_height = 352u;
   ppP.vop_quant = 6u;
   ppP.vop_time_increment_resolution = 5u;
   ppP.wDecodedPictureIndex = 1u;
   ppP.wForwardRefPictureIndex = 0u;
   ppP.wBackwardRefPictureIndex = 0xFFFFu;
   ppP.vop_rounding_type = 1u;
   ppP.vop_fcode_forward = 2u;
   memset(&sliceP, 0, sizeof sliceP);
   sliceP.dwSliceDataLocation = 0u;
   sliceP.wMBbitOffset = 45u;
   memset(&inP, 0, sizeof inP);
   inP.slot = 0u;
   inP.stream_bytes = 2048u;
   inP.slice_cap = 544u;
   inP.pic = &ppP;
   inP.slices = &sliceP;
   legacy_frame_buffers(&inP, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inP.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome oP = VideoCoreDecEndFrame(&core, &inP, &sink);
   CHECK(oP.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);

   /* B-VOP：端到端用例 M3 的输入（quant_type 1，量化矩阵帧内第 i 项 = i + 1、
    * 帧间 = 100 + i；TRB 1 TRD 2），当前 2、前向 0、后向 1。 */
   DXVA_PicParams_MPEG4_PART2 ppB;
   DXVA_SliceInfo sliceB;
   DXVA_QmatrixData qmB;
   VideoCoreFrameIn inB;
   memset(&ppB, 0, sizeof ppB);
   ppB.vop_coded = 1u;
   ppB.vop_coding_type = 2u;
   ppB.vop_width = 544u;
   ppB.vop_height = 352u;
   ppB.vop_quant = 8u;
   ppB.vop_time_increment_resolution = 30000u;
   ppB.wDecodedPictureIndex = 2u;
   ppB.wForwardRefPictureIndex = 0u;
   ppB.wBackwardRefPictureIndex = 1u;
   ppB.vop_fcode_forward = 1u;
   ppB.vop_fcode_backward = 2u;
   ppB.quant_type = 1u;
   ppB.quarter_sample = 1u;
   ppB.alternate_vertical_scan_flag = 1u;
   ppB.TRB[0] = 1u;
   ppB.TRD[0] = 2u;
   memset(&sliceB, 0, sizeof sliceB);
   sliceB.dwSliceDataLocation = 0u;
   sliceB.wMBbitOffset = 71u;
   memset(&qmB, 0, sizeof qmB);
   qmB.bNewQmatrix[0] = 1u;
   qmB.bNewQmatrix[1] = 1u;
   for (uint32_t i = 0; i < 64u; ++i) {
      qmB.Qmatrix[0][i] = (WORD)(i + 1u);
      qmB.Qmatrix[1][i] = (WORD)(100u + i);
   }
   memset(&inB, 0, sizeof inB);
   inB.slot = 0u;
   inB.stream_bytes = 9000u;
   inB.slice_cap = 544u;
   inB.pic = &ppB;
   inB.slices = &sliceB;
   inB.qm = &qmB;
   legacy_frame_buffers(&inB, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), true,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inB.stream_bytes);

   const VideoCoreDecOutcome oB = VideoCoreDecEndFrame(&core, &inB, &sink);
   CHECK(oB.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);
   CHECK(f.blockCount == base + 3u);   /* 当前号 2 的原生块在结束帧建 */
   const uint32_t va2 = (uint32_t)f.blocks[base + 2u].va;

   /* 写表与库对同一输入的结果逐字节相同：副本里 1 号的 VopType 是 1。 */
   VCODEC_VDPU121_SURFACE surf[VCODEC_VDPU121_MAX_SURFACES];
   memset(surf, 0, sizeof surf);
   surf[0].Luma = va0;
   surf[1].Luma = va1;
   surf[1].VopType = 1u;
   surf[2].Luma = va2;
   VCODEC_MPEG4_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &ppB;
   lin.Qm = &qmB;
   lin.Slices = &sliceB;
   lin.SliceCount = 1u;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamLength = inB.stream_bytes;
   lin.Surfaces = surf;
   lin.QtableGpu = (uint32_t)f.blocks[1].va;
   lin.QtableCpu = (uint8_t *)f.blocks[1].host;
   lin.DirectMvGpu = vaDirectMv;
   RKG_VID_SUB_PRIV want;
   VCODEC_MPEG4_ERROR err;
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   CHECK(vcodec_mpeg4_build(&lin, &want, NULL, &err) == VCODEC_MPEG4_OK);
   if (err.Code != VCODEC_MPEG4_OK)
      fprintf(stderr, "  direct mpeg4 build: %s %s value=%u\n",
              vcodec_mpeg4_reason_name(err.Code), err.Field ? err.Field : "?",
              err.Value);
   const bool same = memcmp(&f.table, &want, sizeof want) == 0;
   CHECK(same);
   if (!same) {
      fprintf(stderr, "  reg136 submitted 0x%08X direct 0x%08X\n",
              table_reg(&f.table, 136), table_reg(&want, 136));
   }

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-4 的 N-VOP（vop_coded = 0）：不调库、不提交；调 block_copy（源是前向
 * 参考的原生块、目标是当前号的原生块、字节数是布局的 FrameSize）、native_copy
 * 与 record（0 = 已完成）；当前号的 VopType 记前向参考的值。 */
static void
test_legacy_mpeg4_nvop(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);   /* 前向参考 */
   CHECK(f.blockCount == base + 1u);

   DXVA_PicParams_MPEG4_PART2 pp;
   DXVA_SliceInfo slice;
   VideoCoreFrameIn in;
   memset(&pp, 0, sizeof pp);
   pp.vop_coded = 0u;                  /* N-VOP */
   pp.vop_coding_type = 1u;
   pp.vop_width = 544u;
   pp.vop_height = 352u;
   pp.wDecodedPictureIndex = 3u;
   pp.wForwardRefPictureIndex = 1u;
   pp.wBackwardRefPictureIndex = 0xFFFFu;
   memset(&slice, 0, sizeof slice);
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.stream_bytes = 512u;
   in.slice_cap = 544u;
   in.pic = &pp;
   in.slices = &slice;
   legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, in.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 0u);         /* 不提交 */
   CHECK(f.syncBeforeCount == 0u);
   CHECK(f.blockCopyCount == 1u);
   CHECK(f.blockCopyBytes == 290816u); /* 544×352 的 FrameSize（vcodec_vdpu121_layout） */
   CHECK(f.blockCopyDst == f.blocks[base + 1u].host); /* 当前号 3 新建的原生块 */
   CHECK(f.blockCopySrc == f.blocks[base].host);      /* 前向参考 1 号的原生块 */
   CHECK(f.nativeCopyCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == 0u);       /* 没有作业，输出资源不用等 */
   CHECK(f.opCount == 3u);
   if (f.opCount == 3u) {
      CHECK(f.ops[0].kind == FAKE_OP_BLOCK_COPY);
      CHECK(f.ops[0].arg == 290816u);
      CHECK(f.ops[1].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[2].kind == FAKE_OP_RECORD);
      CHECK(f.ops[2].arg == 0u);
   }

   /* N-VOP 的前向参考没有原生块：REJECTED，字段 wForwardRefPictureIndex、
    * 取值 4（4 号从未作当前帧）。 */
   f.logText[0] = '\0';
   f.logCount = 0u;
   f.blockCopyCount = 0u;
   pp.wDecodedPictureIndex = 3u;
   pp.wForwardRefPictureIndex = 4u;
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(f.blockCopyCount == 0u);
   CHECK(strstr(f.logText, "field=wForwardRefPictureIndex value=4") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* N-VOP 的 native_copy 失败：FAILED、stage native-copy，不置"等关键帧"——
 * 随后的 P-VOP（非关键帧）不被 wait-key 拒，照 P010 转换失败的口径：原生块
 * 与表面表是对的，只报这一帧的拷贝失败。 */
static void
test_legacy_mpeg4_nvop_native_copy_fail(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.nativeCopyResult = -1;
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);   /* 前向参考 1 号 */

   /* N-VOP：vop_coded = 0，当前 3、前向 1；块拷贝已做、应用表面的拷贝失败。 */
   DXVA_PicParams_MPEG4_PART2 ppN;
   DXVA_SliceInfo sliceN;
   VideoCoreFrameIn inN;
   memset(&ppN, 0, sizeof ppN);
   ppN.vop_coded = 0u;
   ppN.vop_coding_type = 1u;
   ppN.vop_width = 544u;
   ppN.vop_height = 352u;
   ppN.wDecodedPictureIndex = 3u;
   ppN.wForwardRefPictureIndex = 1u;
   ppN.wBackwardRefPictureIndex = 0xFFFFu;
   memset(&sliceN, 0, sizeof sliceN);
   memset(&inN, 0, sizeof inN);
   inN.slot = 0u;
   inN.stream_bytes = 512u;
   inN.slice_cap = 544u;
   inN.pic = &ppN;
   inN.slices = &sliceN;
   legacy_frame_buffers(&inN, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inN.stream_bytes);
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &inN, &sink);
   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "native-copy") == 0);
   CHECK(f.submitCount == 0u);
   CHECK(f.blockCopyCount == 1u);      /* 原生块的拷贝已做 */
   CHECK(f.recordCount == 1u);
   CHECK(f.opCount == 3u);             /* block_copy、native_copy、record */
   if (f.opCount == 3u) {
      CHECK(f.ops[0].kind == FAKE_OP_BLOCK_COPY);
      CHECK(f.ops[1].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[2].kind == FAKE_OP_RECORD);
   }

   /* 随后的 P-VOP（非关键帧）不被 wait-key 拒：正常提交（解进 4 号、前向 1）。 */
   f.nativeCopyResult = 0;
   DXVA_PicParams_MPEG4_PART2 ppP;
   DXVA_SliceInfo sliceP;
   VideoCoreFrameIn inP;
   memset(&ppP, 0, sizeof ppP);
   ppP.vop_coded = 1u;
   ppP.vop_coding_type = 1u;
   ppP.vop_width = 544u;
   ppP.vop_height = 352u;
   ppP.vop_quant = 6u;
   ppP.wDecodedPictureIndex = 4u;
   ppP.wForwardRefPictureIndex = 1u;
   ppP.wBackwardRefPictureIndex = 0xFFFFu;
   ppP.vop_fcode_forward = 2u;
   memset(&sliceP, 0, sizeof sliceP);
   sliceP.dwSliceDataLocation = 0u;
   sliceP.wMBbitOffset = 45u;
   memset(&inP, 0, sizeof inP);
   inP.slot = 0u;
   inP.stream_bytes = 2048u;
   inP.slice_cap = 544u;
   inP.pic = &ppP;
   inP.slices = &sliceP;
   legacy_frame_buffers(&inP, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inP.stream_bytes);
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &inP, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 1u);         /* 未被等关键帧拒绝 */
   CHECK(strstr(f.logText, "waits for a keyframe") == NULL);
   CHECK(strstr(f.logText, "field=wait-key") == NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* MPEG-4：native_copy 失败报 FAILED、stage native-copy；提交已成功，表面表
 * 正常写回（1 号的 VopType 已记，后续 B 帧的写表带着它），且不置"等关键帧"。 */
static void
test_legacy_mpeg4_native_copy_fail(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.nativeCopyResult = -1;
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP, 544u,
                       352u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;
   CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   const uint32_t va0 = (uint32_t)f.blocks[base].va;
   const uint32_t va1 = (uint32_t)f.blocks[base + 1u].va;
   const uint32_t vaDirectMv = (uint32_t)f.blocks[8].va;

   DXVA_PicParams_MPEG4_PART2 ppP;
   DXVA_SliceInfo sliceP;
   VideoCoreFrameIn inP;
   memset(&ppP, 0, sizeof ppP);
   ppP.vop_coded = 1u;
   ppP.vop_coding_type = 1u;
   ppP.vop_width = 544u;
   ppP.vop_height = 352u;
   ppP.vop_quant = 6u;
   ppP.wDecodedPictureIndex = 1u;
   ppP.wForwardRefPictureIndex = 0u;
   ppP.wBackwardRefPictureIndex = 0xFFFFu;
   ppP.vop_fcode_forward = 2u;
   memset(&sliceP, 0, sizeof sliceP);
   sliceP.dwSliceDataLocation = 0u;
   sliceP.wMBbitOffset = 45u;
   memset(&inP, 0, sizeof inP);
   inP.slot = 0u;
   inP.stream_bytes = 2048u;
   inP.slice_cap = 544u;
   inP.pic = &ppP;
   inP.slices = &sliceP;
   legacy_frame_buffers(&inP, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inP.stream_bytes);

   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &inP, &sink);
   CHECK(o.result == VIDEO_DEC_FAILED);
   CHECK(o.stage != NULL && strcmp(o.stage, "native-copy") == 0);
   CHECK(f.submitCount == 1u);         /* 提交已成功 */
   CHECK(f.recordCount == 1u);
   CHECK(f.nativeCopyCount == 1u);

   /* 之后的帧恢复正常：拷贝回调回 0。 */
   f.nativeCopyResult = 0;

   /* 不置等待：随后的 B 帧（后向参考 1 号）不被等关键帧拒绝；它的写表里寄存器
    * 136 带着前向参考记入的 VopType = 1（表面表已写回）。 */
   DXVA_PicParams_MPEG4_PART2 ppB;
   DXVA_SliceInfo sliceB;
   DXVA_QmatrixData qmB;
   VideoCoreFrameIn inB;
   memset(&ppB, 0, sizeof ppB);
   ppB.vop_coded = 1u;
   ppB.vop_coding_type = 2u;
   ppB.vop_width = 544u;
   ppB.vop_height = 352u;
   ppB.vop_quant = 8u;
   ppB.wDecodedPictureIndex = 2u;
   ppB.wForwardRefPictureIndex = 0u;
   ppB.wBackwardRefPictureIndex = 1u;
   ppB.vop_fcode_forward = 1u;
   ppB.vop_fcode_backward = 2u;
   ppB.quant_type = 1u;
   ppB.TRB[0] = 1u;
   ppB.TRD[0] = 2u;
   memset(&sliceB, 0, sizeof sliceB);
   sliceB.dwSliceDataLocation = 0u;
   sliceB.wMBbitOffset = 71u;
   memset(&qmB, 0, sizeof qmB);
   qmB.bNewQmatrix[0] = 1u;
   qmB.bNewQmatrix[1] = 1u;
   for (uint32_t i = 0; i < 64u; ++i) {
      qmB.Qmatrix[0][i] = (WORD)(i + 1u);
      qmB.Qmatrix[1][i] = (WORD)(100u + i);
   }
   memset(&inB, 0, sizeof inB);
   inB.slot = 0u;
   inB.stream_bytes = 9000u;
   inB.slice_cap = 544u;
   inB.pic = &ppB;
   inB.slices = &sliceB;
   inB.qm = &qmB;
   legacy_frame_buffers(&inB, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), true,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inB.stream_bytes);
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &inB, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.submitCount == 2u);

   /* 寄存器 136 与库对"1 号 VopType = 1"的直接构造相同（写回的比对）。 */
   VCODEC_VDPU121_SURFACE surf[VCODEC_VDPU121_MAX_SURFACES];
   memset(surf, 0, sizeof surf);
   surf[0].Luma = va0;
   surf[1].Luma = va1;
   surf[1].VopType = 1u;
   surf[2].Luma = (uint32_t)f.blocks[base + 2u].va;
   VCODEC_MPEG4_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pp = &ppB;
   lin.Qm = &qmB;
   lin.Slices = &sliceB;
   lin.SliceCount = 1u;
   lin.StreamGpu = (uint32_t)f.blocks[0].va;
   lin.StreamLength = inB.stream_bytes;
   lin.Surfaces = surf;
   lin.QtableGpu = (uint32_t)f.blocks[1].va;
   lin.QtableCpu = (uint8_t *)f.blocks[1].host;
   lin.DirectMvGpu = vaDirectMv;
   RKG_VID_SUB_PRIV want;
   VCODEC_MPEG4_ERROR err;
   memset(&want, 0, sizeof want);
   memset(&err, 0, sizeof err);
   CHECK(vcodec_mpeg4_build(&lin, &want, NULL, &err) == VCODEC_MPEG4_OK);
   CHECK(table_reg(&f.table, 136) == table_reg(&want, 136));

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* VP8 176x144（vp80-00-comprehensive-001 的两帧）：帧间帧不调 cpu_wait；关键帧
 * 调一次、等的是上一次提交的栅栏值且在提交之前；等待失败在调库之前失败（分段
 * 图未被库清 0、没有提交）；关键帧时库把分段图整块清 0，帧间帧不清。 */
static void
test_legacy_vp8_frames(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_VP8, 176u,
                       144u);
   CHECK(VideoCoreDecBuild(&core) == 0);
   const unsigned base = f.blockCount;   /* 8 块 + 1 块分段图 */
   CHECK(base == 9u);
   /* 001 的填法：当前 1、上一帧 0、替代 2，三个号预建原生块。 */
   CHECK(VideoCoreDecLegacyNativeFor(&core, 0u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 1u) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core, 2u) == 0);
   CHECK(f.blockCount == base + 3u);

   DXVA_PicParams_VP8 pp;
   DXVA_Slice_VPx_Short slice;
   VideoCoreFrameIn in;
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);

   /* 帧间帧（001 第 1 帧）：还没有提交过作业，没有可等的栅栏，不调 cpu_wait。 */
   VCODEC_VP8_HDR hdr1;
   memset(&hdr1, 0, sizeof hdr1);
   CHECK(vcodec_vp8_hdr_parse(vp8_001_f1, sizeof vp8_001_f1, &hdr1, NULL) ==
         VCODEC_VP8_OK);
   memset(&pp, 0, sizeof pp);
   pp.frame_type = 1u;
   pp.version = hdr1.Version;
   pp.show_frame = hdr1.ShowFrame;
   pp.first_part_size = hdr1.FirstPartSize;
   pp.width = 176u;
   pp.height = 144u;
   pp.log2_nbr_of_dct_partitions = hdr1.Log2Parts;
   pp.filter_type = hdr1.FilterType;
   pp.filter_level = hdr1.FilterLevel;
   pp.sharpness_level = hdr1.Sharpness;
   pp.mb_no_coeff_skip = hdr1.MbNoCoeffSkip;
   pp.base_qindex = hdr1.YAcQi;
   pp.ref_frame_sign_bias_altref = 1u;
   pp.CurrPic.Index7Bits = 1u;
   pp.lst_fb_idx.Index7Bits = 0u;
   pp.gld_fb_idx.Index7Bits = 0x7Fu;
   pp.alt_fb_idx.Index7Bits = 2u;
   memset(&slice, 0, sizeof slice);
   slice.BSNALunitDataLocation = 0u;
   slice.SliceBytesInBuffer = sizeof vp8_001_f1;
   memset(&in, 0, sizeof in);
   in.slot = 0u;
   in.frame = 0u;
   in.stream_bytes = (uint32_t)sizeof vp8_001_f1;
   in.slice_cap = 1u;
   in.pic = &pp;
   in.slices = &slice;
   legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_VP8), false,
                        (uint32_t)sizeof(DXVA_Slice_VPx_Short), 1u, in.stream_bytes);
   memcpy(f.blocks[0].host, vp8_001_f1, sizeof vp8_001_f1);
   memset(f.blocks[8].host, 0xA5, 64);

   const VideoCoreDecOutcome o1 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o1.result == VIDEO_DEC_OK);
   /* 没有 vp8-key-wait 的 cpu_wait；拷贝前 CPU 等本帧栅栏一次（bindings_wait）。 */
   CHECK(f.waitCount == 1u);
   CHECK(f.submitCount == 1u);
   CHECK(((const uint8_t *)f.blocks[8].host)[0] == 0xA5u);  /* 帧间帧不清分段图 */
   CHECK(f.opCount == 5u);
   if (f.opCount == 5u) {
      CHECK(f.ops[0].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[1].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[2].kind == FAKE_OP_BINDINGS_WAIT);   /* 拷贝前 CPU 等本帧栅栏 */
      CHECK(f.ops[3].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[3].arg == 40960u);    /* 176×144 的 FrameSize（脚本） */
      CHECK(f.ops[4].kind == FAKE_OP_RECORD);
   }

   /* 关键帧（001 第 0 帧）：cpu_wait 一次，等上一次提交的栅栏值，在提交之前。 */
   VCODEC_VP8_HDR hdr0;
   memset(&hdr0, 0, sizeof hdr0);
   CHECK(vcodec_vp8_hdr_parse(vp8_001_f0, sizeof vp8_001_f0, &hdr0, NULL) ==
         VCODEC_VP8_OK);
   memset(&pp, 0, sizeof pp);
   pp.frame_type = 0u;
   pp.version = hdr0.Version;
   pp.show_frame = hdr0.ShowFrame;
   pp.first_part_size = hdr0.FirstPartSize;
   pp.width = hdr0.Width;
   pp.height = hdr0.Height;
   pp.log2_nbr_of_dct_partitions = hdr0.Log2Parts;
   pp.filter_type = hdr0.FilterType;
   pp.filter_level = hdr0.FilterLevel;
   pp.sharpness_level = hdr0.Sharpness;
   pp.mb_no_coeff_skip = hdr0.MbNoCoeffSkip;
   pp.base_qindex = hdr0.YAcQi;
   pp.CurrPic.Index7Bits = 1u;
   pp.lst_fb_idx.Index7Bits = 0u;
   pp.gld_fb_idx.Index7Bits = 0x7Fu;
   pp.alt_fb_idx.Index7Bits = 2u;
   memset(&slice, 0, sizeof slice);
   slice.BSNALunitDataLocation = 0u;
   slice.SliceBytesInBuffer = sizeof vp8_001_f0;
   in.frame = 1u;
   in.stream_bytes = (uint32_t)sizeof vp8_001_f0;
   legacy_frame_buffers(&in, (uint32_t)sizeof(DXVA_PicParams_VP8), false,
                        (uint32_t)sizeof(DXVA_Slice_VPx_Short), 1u, in.stream_bytes);
   memcpy(f.blocks[0].host, vp8_001_f0, sizeof vp8_001_f0);
   memset(f.blocks[8].host, 0xA5, 64);

   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o2.result == VIDEO_DEC_OK);
   CHECK(f.waitCount == 3u);   /* 关键帧的 cpu_wait 一次 + 两帧各一次拷贝前的 bindings_wait */
   CHECK(f.submitCount == 2u);
   CHECK(f.opCount == 11u);
   if (f.opCount == 11u) {
      CHECK(f.ops[5].kind == FAKE_OP_CPU_WAIT);
      CHECK(f.ops[5].arg == f.submittedFence);   /* 上一次提交的栅栏值 */
      CHECK(f.ops[6].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[10].kind == FAKE_OP_RECORD);
   }
   /* 关键帧时库在 CPU 上把分段图整块清 0。 */
   bool segmap_clear = true;
   const uint8_t *seg = (const uint8_t *)f.blocks[8].host;
   for (unsigned i = 0; i < 64u; ++i)
      segmap_clear = segmap_clear && seg[i] == 0u;
   CHECK(segmap_clear);

   /* 等待失败：FAILED、stage vp8-key-wait，且发生在调库之前（分段图未被清、
    * 没有提交）。 */
   f.waitResult = -EIO;
   memset(f.blocks[8].host, 0xA5, 64);
   const VideoCoreDecOutcome o3 = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o3.result == VIDEO_DEC_FAILED);
   CHECK(o3.stage != NULL && strcmp(o3.stage, "vp8-key-wait") == 0);
   CHECK(f.submitCount == 2u);
   CHECK(((const uint8_t *)f.blocks[8].host)[0] == 0xA5u);
   CHECK(strstr(f.logText, "field=keyframe.waitFence") != NULL);
   f.waitResult = 0;

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
}

/* 回调表缺两个新项：旧格式的帧拒绝并写原因（native_copy 缺写 native_copy，
 * block_copy 缺写 block_copy），不置等待；四种已上板格式的用例继续用不带两项
 * 的 sink（test_h264_one_frame 等），不受影响。 */
static void
test_legacy_sink_callbacks_missing(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   struct VideoCoreDecoder core;
   legacy_decoder_init(&f, &core, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2, 720u,
                       480u);
   CHECK(VideoCoreDecBuild(&core) == 0);

   DXVA_PictureParameters pp;
   DXVA_SliceInfo slices[3];
   VideoCoreFrameIn in;
   mpeg2_frame_a_input(&in, &pp, slices);

   /* 两项都不填：帧在进作业槽之前就拒绝。 */
   struct VideoCoreFrameSink sink = fake_sink(&f);
   const VideoCoreDecOutcome o = VideoCoreDecEndFrame(&core, &in, &sink);
   CHECK(o.result == VIDEO_DEC_REJECTED);
   CHECK(f.submitCount == 0u);
   CHECK(strstr(f.logText, "field=native_copy value=NULL") != NULL);

   /* 只缺 block_copy：N-VOP 需要 block_copy，日志写 block_copy。 */
   sink.native_copy = sink_native_copy;
   DXVA_PicParams_MPEG4_PART2 ppN;
   DXVA_SliceInfo sliceN;
   VideoCoreFrameIn inN;
   memset(&ppN, 0, sizeof ppN);
   ppN.vop_coded = 0u;
   ppN.vop_coding_type = 1u;
   ppN.vop_width = 544u;
   ppN.vop_height = 352u;
   ppN.wDecodedPictureIndex = 3u;
   ppN.wForwardRefPictureIndex = 1u;
   /* 换 MPEG-4 解码器：上面的 720x480 解码器不是 MPEG-4。 */
   Fake f2;
   memset(&f2, 0, sizeof f2);
   struct VideoCoreDecoder core2;
   legacy_decoder_init(&f2, &core2, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG4_SP,
                       544u, 352u);
   CHECK(VideoCoreDecBuild(&core2) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&core2, 1u) == 0);
   memset(&sliceN, 0, sizeof sliceN);
   memset(&inN, 0, sizeof inN);
   inN.slot = 0u;
   inN.stream_bytes = 512u;
   inN.slice_cap = 544u;
   inN.pic = &ppN;
   inN.slices = &sliceN;
   legacy_frame_buffers(&inN, (uint32_t)sizeof(DXVA_PicParams_MPEG4_PART2), false,
                        (uint32_t)sizeof(DXVA_SliceInfo), 1u, inN.stream_bytes);
   struct VideoCoreFrameSink sink2 = fake_sink(&f2);
   sink2.native_copy = sink_native_copy;
   f2.logText[0] = '\0';
   const VideoCoreDecOutcome o2 = VideoCoreDecEndFrame(&core2, &inN, &sink2);
   CHECK(o2.result == VIDEO_DEC_REJECTED);
   CHECK(f2.blockCopyCount == 0u);
   CHECK(strstr(f2.logText, "field=block_copy value=NULL") != NULL);

   VideoCoreDecDestroy(&core);
   CHECK(f.releaseCount == f.blockCount);
   VideoCoreDecDestroy(&core2);
   CHECK(f2.releaseCount == f2.blockCount);
}

/* 开发板实测的跨解码器坏码流复位竞态（matrixbench 716×236 末帧报错 0x4dc =
 * 0x00001001 → 拆旧解码器 → 新建 sony-ct3 720×480 解码器提首帧）：
 *   1. 旧解码器末帧提交执行后硬件报 0x00001001（LegOk 5->6、LegStart 5->6、
 *      LegFail 4->5），内核先报完该帧栅栏、再在后台做单元复位（v121Resetting=1）；
 *      拆旧解码器时末帧栅栏已到点，后台复位仍在进行；
 *   2. 新解码器首帧第一次提交落在复位窗口内：内核按延迟完成收下但不执行（LegOk
 *      6->6、LegStart 6->6，原生块未被硬件写入），等复位收尾后补报栅栏；公共层
 *      比对前后 0xE08 读数判出 DEFERRED，原位补提同一写表；第二次提交在复位完
 *      成后真正执行（LegOk 6->7、LegStart 6->7，原生块写出解码像素），随后才排
 *      native_copy 与 record（记第二次的栅栏值）；
 *   3. 若单元持续处于复位态，重提达到上界后按提交失败返回、不排拷贝、置等关键帧。 */
static void
test_legacy_reset_defer_resubmit(void)
{
   Fake f;
   memset(&f, 0, sizeof f);
   f.varyingFence = 1;
   f.commitSlots = 1;
   f.v121Enabled = 1;
   f.v121.ok = 5u;
   f.v121.start = 5u;
   f.v121.fail = 4u;
   f.v121.last = 0x00000011u;

   /* 第一段：716×236 MPEG-2（开发板实测 matrixbench 尺寸），末帧硬件报 0x00001001。 */
   struct VideoCoreDecoder decBad;
   legacy_decoder_init(&f, &decBad, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2,
                       716u, 236u);
   decBad.ops.v121_counts = fake_v121_counts;
   CHECK(VideoCoreDecBuild(&decBad) == 0);

   DXVA_PictureParameters ppBad;
   DXVA_SliceInfo slicesBad[3];
   VideoCoreFrameIn inBad;
   mpeg2_frame_a_input(&inBad, &ppBad, slicesBad);
   ppBad.bPicIntra = 1u;
   ppBad.bPicStructure = 3u;
   ppBad.wPicWidthInMBminus1 = 44u;   /* 45 × 16 = 720 */
   ppBad.wPicHeightInMBminus1 = 14u;  /* 15 × 16 = 240 */
   ppBad.wDecodedPictureIndex = 2u;
   ppBad.wForwardRefPictureIndex = 0xFFFFu;
   ppBad.wBackwardRefPictureIndex = 0xFFFFu;

   f.v121NextHwFail = 1;
   const VideoCoreFrameSink sink = fake_sink_legacy(&f);
   const VideoCoreDecOutcome oBad = VideoCoreDecEndFrame(&decBad, &inBad, &sink);
   CHECK(oBad.result == VIDEO_DEC_OK);
   CHECK(f.v121.fail == 5u);
   CHECK(f.v121Resetting == 1u);
   CHECK(strstr(f.logText, "field=0x4dc value=0x00001001 fail=4->5") != NULL);

   /* 拆第一段解码器：末帧栅栏已报完，后台复位（v121Resetting=1）仍未结束。 */
   VideoCoreDecDestroy(&decBad);
   CHECK(f.v121Resetting == 1u);

   /* 第二段：720×480 MPEG-2（开发板实测 sony-ct3 尺寸），首帧 I 场落进表面 0。 */
   f.opCount = 0u;
   f.submitCount = 0u;
   f.waitCount = 0u;
   f.nativeCopyCount = 0u;
   f.recordCount = 0u;
   f.logText[0] = '\0';

   struct VideoCoreDecoder decNext;
   legacy_decoder_init(&f, &decNext, (uint32_t)d3d10umd_vidcaps::CODEC_MPEG2,
                       720u, 480u);
   decNext.ops.v121_counts = fake_v121_counts;
   CHECK(VideoCoreDecBuild(&decNext) == 0);
   CHECK(VideoCoreDecLegacyNativeFor(&decNext, 0u) == 0);
   const unsigned nativeIdx = f.blockCount - 1u;
   memset(f.blocks[nativeIdx].host, 0, 64u);
   f.v121WriteHost = f.blocks[nativeIdx].host;
   f.v121WriteByte = 0x5Au;

   DXVA_PictureParameters ppNext;
   DXVA_SliceInfo slicesNext[3];
   VideoCoreFrameIn inNext;
   mpeg2_frame_a_input(&inNext, &ppNext, slicesNext);
   ppNext.bPicIntra = 1u;
   ppNext.bPicStructure = 1u;  /* 顶场（场图高 240，按整帧 480 算布局） */
   ppNext.wPicHeightInMBminus1 = 14u;
   ppNext.wDecodedPictureIndex = 0u;
   ppNext.wForwardRefPictureIndex = 0xFFFFu;
   ppNext.wBackwardRefPictureIndex = 0xFFFFu;

   const VideoCoreDecOutcome oNext =
      VideoCoreDecEndFrame(&decNext, &inNext, &sink);
   CHECK(oNext.result == VIDEO_DEC_OK);
   /* 第一次提交（0x7000）被后台复位延迟跳过，第二次提交（0x7001）真正执行。 */
   CHECK(f.submitCount == 2u);
   CHECK(f.waitCount == 2u);
   CHECK(f.v121.ok == 7u && f.v121.start == 7u && f.v121.fail == 5u);
   CHECK(((const uint8_t *)f.blocks[nativeIdx].host)[0] == 0x5Au);
   CHECK(f.nativeCopyCount == 1u);
   CHECK(f.recordCount == 1u);
   CHECK(f.recordedFence == 0x7001u);
   CHECK(decNext.ring.slot[0].fence == 0x7001u);
   CHECK(strstr(f.logText, "field=reset-defer value=1") != NULL);

   /* 次序：sync_before → submit#1 → wait#1（判出未执行）→ submit#2 → wait#2 →
    * native_copy → record（记第二次栅栏）。 */
   CHECK(f.opCount == 7u);
   if (f.opCount == 7u) {
      CHECK(f.ops[0].kind == FAKE_OP_SYNC_BEFORE);
      CHECK(f.ops[1].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[2].kind == FAKE_OP_BINDINGS_WAIT && f.ops[2].arg == 0x7000u);
      CHECK(f.ops[3].kind == FAKE_OP_SUBMIT);
      CHECK(f.ops[4].kind == FAKE_OP_BINDINGS_WAIT && f.ops[4].arg == 0x7001u);
      CHECK(f.ops[5].kind == FAKE_OP_NATIVE_COPY);
      CHECK(f.ops[6].kind == FAKE_OP_RECORD && f.ops[6].arg == 0x7001u);
   }

   /* 持续处于复位态（超过重试上界）：报 FAILED、不排 native_copy、置等关键帧。 */
   f.v121Resetting = 100u;
   f.nativeCopyCount = 0u;
   f.logText[0] = '\0';
   inNext.frame = 2u;
   const VideoCoreDecOutcome oStuck =
      VideoCoreDecEndFrame(&decNext, &inNext, &sink);
   CHECK(oStuck.result == VIDEO_DEC_FAILED);
   CHECK(oStuck.stage != NULL && strcmp(oStuck.stage, "Submit") == 0);
   CHECK(f.nativeCopyCount == 0u);
   CHECK(strstr(f.logText, "FAIL object=video decoder field=reset-defer value=5") !=
         NULL);
   CHECK(strstr(f.logText, "waits for a keyframe") != NULL);

   VideoCoreDecDestroy(&decNext);
   CHECK(f.releaseCount == f.blockCount);
}

int
main(void)
{
   test_legacy_build_mpeg2();
   test_legacy_build_vp8();
   test_legacy_build_mpeg4();
   test_legacy_build_oversize();
   test_legacy_node_check();
   test_legacy_heap_bytes();
   test_legacy_native_release();
   test_legacy_surface_forget();
   test_legacy_mpeg2_frame();
   test_legacy_mpeg2_submit_failure();
   test_legacy_mpeg2_lib_reject();
   test_legacy_undocumented_values();
   test_legacy_mpeg4_pvop_bvop();
   test_legacy_mpeg4_nvop();
   test_legacy_mpeg4_nvop_native_copy_fail();
   test_legacy_mpeg4_native_copy_fail();
   test_legacy_vp8_frames();
   test_legacy_sink_callbacks_missing();
   test_legacy_reset_defer_resubmit();

   if (g_failures != 0) {
      fprintf(stderr, "rkvcore_decode_legacy: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("rkvcore_decode_legacy: all checks passed\n");
   return 0;
}
