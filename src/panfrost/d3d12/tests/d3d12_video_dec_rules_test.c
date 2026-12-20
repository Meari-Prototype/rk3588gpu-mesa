/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码器与解码器堆的建参核对用例（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/）：只 include d3d12_video_dec_rules.h，逐项核对
 * 判定次序与原因短词，不建设备、不调 DDI 入口。
 *
 * 输入按能力回答的取值组织：H.264 与 VP9 Profile 0 只报 NV12，HEVC Main10 与
 * VP9 Profile 2 只报 P010，AV1 报 NV12 与 P010 两种，旧格式与 JPEG 六项各报 NV12
 * （JPEG 的 4:2:2 两行另收 YUY2）；profile 计划的行与尺寸界由调用方查好传进来，
 * 本用例只按"报出""尺寸在界内""两种输出格式"三组取值组合。
 *
 * 旧格式与 JPEG 的帧参数取公共层两份用例里的真实帧（MPEG-2 的 tcela-6 720×480
 * 与 testorig.jpg 的 MJPEG 227×149），帧参数种类另输入表外的 4 与 0xFFFFFFFF。
 * 文档：VID-D12V
 */

#include "d3d12_video_dec_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 各样的 profile GUID 按 16 字节的原文（与 WDK 头的 DEFINE_GUID 同值）。只用
 * 来核对"存下来的 profile"与拒绝行里的取值，核对本身不解释 GUID。 */
static const unsigned char h264_guid[16] = {
   0x68, 0xbe, 0x81, 0x1b, 0xc7, 0xa0, 0xd3, 0x11,
   0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5,
};
static const unsigned char cenc_guid[16] = {
   0x4f, 0xac, 0xd6, 0x89, 0xf2, 0x09, 0x29, 0x42,
   0xb2, 0xcd, 0x37, 0x74, 0x0a, 0x6d, 0xfd, 0x81,
};

/* NV12、P010 与 YUY2 的 DXGI_FORMAT 取值（与能力回答的单测同一口径）。 */
enum { FMT_NV12 = 103, FMT_P010 = 104, FMT_YUY2 = 107 };

/* 一份通过的配置：H.264、加密 NONE、逐行、1920×1088 NV12、DPB 17。 */
static void
base_cfg(struct d3d12_video_dec_config *cfg)
{
   memset(cfg, 0, sizeof *cfg);
   memcpy(cfg->profile, h264_guid, 16);
   memcpy(cfg->encryption, d3d12_video_dec_encryption_none, 16);
   cfg->width = 1920;
   cfg->height = 1088;
   cfg->format = FMT_NV12;
   cfg->dpb_count = 17;
   cfg->is_heap = 1;
}

/* H.264 的计划行；其余各格式在用例里改两项输出格式。 */
static void
base_row(struct d3d12_video_dec_plan_row *row)
{
   memset(row, 0, sizeof *row);
   row->reported = 1;
   row->size_supported = 1;
   row->output_format = FMT_NV12;
}

/* 核对一次并回原因短词（"ok" 表示通过）。 */
static const char *
why_of(const struct d3d12_video_dec_plan_row *row,
       const struct d3d12_video_dec_config *cfg)
{
   const char *why = "ok";
   int ok;

   ok = d3d12_video_dec_check_config(row, cfg, &why);
   CHECK(ok == (why == NULL));
   return why != NULL ? why : "ok";
}

/* 期望的原因短词；不符时打出实际的短词，便于定位。 */
static void
expect_why(const struct d3d12_video_dec_plan_row *row,
           const struct d3d12_video_dec_config *cfg, const char *word,
           int line)
{
   const char *why = "ok";

   if (d3d12_video_dec_check_config(row, cfg, &why) != 0 || why == NULL ||
       strcmp(why, word) != 0) {
      fprintf(stderr, "FAIL %d: expected %s, got %s\n", line, word,
              why != NULL ? why : "ok");
      fails++;
   }
}

#define EXPECT_WHY(row, cfg, word) expect_why((row), (cfg), (word), __LINE__)

/* ---- 1. 成功的组合 ---------------------------------------------------------- */

static void
case_ok(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;
   const char *why = NULL;

   base_cfg(&cfg);
   base_row(&row);
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
   CHECK(why == NULL);

   /* 建解码器：宽高、格式与 DPB 都不参与核对。 */
   cfg.is_heap = 0;
   cfg.width = 0;
   cfg.height = 0;
   cfg.format = 0;
   cfg.dpb_count = 0;
   row.size_supported = 0;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);

   /* HEVC Main10 只报 P010；AV1 报 NV12 与 P010 两种。 */
   base_cfg(&cfg);
   base_row(&row);
   row.output_format = FMT_P010;
   cfg.format = FMT_P010;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);

   base_row(&row);
   row.output_format_alt = FMT_P010;
   cfg.format = FMT_NV12;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
   cfg.format = FMT_P010;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
}

/* ---- 2. 输出格式 ------------------------------------------------------------ */

static void
case_format(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;

   base_cfg(&cfg);
   base_row(&row);
   row.output_format = FMT_P010; /* HEVC Main10：只收 P010 */
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_FORMAT) == 0);

   /* 表里的格式取值不是主格式也不是第二种（AV1 的两种之外）。 */
   base_row(&row);
   row.output_format_alt = FMT_P010;
   cfg.format = 87; /* B8G8R8A8_UNORM */
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_FORMAT) == 0);
}

/* ---- 3. 尺寸 ---------------------------------------------------------------- */

static void
case_size(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;
   const char *why = NULL;

   base_cfg(&cfg);
   base_row(&row);
   cfg.width = 4097;
   cfg.height = 2304;
   row.size_supported = 0; /* AV1 的上界 4096×2304 */
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_SIZE) == 0);

   /* 建解码器不看尺寸。 */
   cfg.is_heap = 0;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
}

/* ---- 4. profile ------------------------------------------------------------- */

static void
case_profile(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;

   base_cfg(&cfg);
   base_row(&row);
   row.reported = 0; /* 解码开关都关时计划一行都不报 */
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_PROFILE_NOT_REPORTED) ==
         0);

   /* 表外的 GUID：调用方查不到行，传 NULL 计划行。 */
   CHECK(strcmp(why_of(NULL, &cfg), D3D12_VIDEO_DEC_WHY_PROFILE_NOT_REPORTED) ==
         0);
}

/* ---- 5. 四个单字段拒绝 ------------------------------------------------------ */

static void
case_fields(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;
   const char *why = NULL;

   base_row(&row);

   base_cfg(&cfg);
   memcpy(cfg.encryption, cenc_guid, 16);
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_ENCRYPTION) == 0);

   base_cfg(&cfg);
   cfg.interlace = 1; /* FIELD_BASED */
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_INTERLACE) == 0);

   base_cfg(&cfg);
   cfg.node_mask = 2;
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_NODE_MASK) == 0);

   base_cfg(&cfg);
   cfg.protected_session = 1;
   CHECK(strcmp(why_of(&row, &cfg),
                D3D12_VIDEO_DEC_WHY_PROTECTED_SESSION) == 0);

   /* NodeMask 0（缺省）与 1（节点 0）都收。 */
   base_cfg(&cfg);
   cfg.node_mask = 0;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
   cfg.node_mask = 1;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
}

/* ---- 6. DPB 个数 ------------------------------------------------------------ */

static void
case_dpb(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;
   const char *why = NULL;

   base_row(&row);

   base_cfg(&cfg);
   cfg.dpb_count = 0;
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_DPB_COUNT) == 0);
   cfg.dpb_count = 1;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
   cfg.dpb_count = D3D12_VIDEO_DEC_SURFACE_COUNT;
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
   cfg.dpb_count = D3D12_VIDEO_DEC_SURFACE_COUNT + 1u;
   CHECK(strcmp(why_of(&row, &cfg), D3D12_VIDEO_DEC_WHY_DPB_COUNT) == 0);

   /* 面表的项数与 7 位表面号一致。 */
   CHECK(D3D12_VIDEO_DEC_SURFACE_COUNT == 128u);
}

/* ---- 7. 原因短词是约定的原文 ------------------------------------------------ */

static void
case_words(void)
{
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_NODE_MASK, "node-mask") == 0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_PROTECTED_SESSION, "protected-session") ==
         0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_PROFILE_NOT_REPORTED,
                "profile-not-reported") == 0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_ENCRYPTION, "encryption") == 0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_INTERLACE, "interlace") == 0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_SIZE, "size") == 0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_FORMAT, "format") == 0);
   CHECK(strcmp(D3D12_VIDEO_DEC_WHY_DPB_COUNT, "dpb-count") == 0);
}

/* ---- 8. 判定次序：第一处不合即停 -------------------------------------------- */

static void
case_order(void)
{
   struct d3d12_video_dec_config cfg;
   struct d3d12_video_dec_plan_row row;
   const char *why = NULL;

   /* 节点号先于受保护会话与 profile。 */
   base_row(&row);
   row.reported = 0;
   base_cfg(&cfg);
   cfg.node_mask = 2;
   cfg.protected_session = 1;
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_NODE_MASK);

   /* 受保护会话先于 profile。 */
   base_cfg(&cfg);
   cfg.protected_session = 1;
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_PROTECTED_SESSION);

   /* profile 先于加密。 */
   base_cfg(&cfg);
   memcpy(cfg.encryption, cenc_guid, 16);
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_PROFILE_NOT_REPORTED);

   /* 加密先于隔行。 */
   row.reported = 1;
   base_cfg(&cfg);
   memcpy(cfg.encryption, cenc_guid, 16);
   cfg.interlace = 1;
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_ENCRYPTION);

   /* 隔行先于尺寸。 */
   base_cfg(&cfg);
   cfg.interlace = 1;
   row.size_supported = 0;
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_INTERLACE);

   /* 尺寸先于格式。 */
   base_cfg(&cfg);
   row.size_supported = 0;
   row.output_format = FMT_P010;
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_SIZE);

   /* 格式先于 DPB 个数。 */
   base_cfg(&cfg);
   row.size_supported = 1;
   row.output_format = FMT_P010;
   cfg.dpb_count = 0;
   EXPECT_WHY(&row, &cfg, D3D12_VIDEO_DEC_WHY_FORMAT);

   /* 空配置按拒绝回答；原因指针为空时不写原因、仍然判定。 */
   base_row(&row);
   base_cfg(&cfg);
   why = "x";
   CHECK(d3d12_video_dec_check_config(&row, NULL, &why) == 0);
   CHECK(why == NULL);
   CHECK(d3d12_video_dec_check_config(&row, &cfg, &why) == 1);
}

/* ---- 9. 编码格式名与四份帧参数的结构大小 ------------------------------------ */

/* 一种格式的四份结构大小；期望值直接在调用处给。 */
static void
check_sizes(uint32_t codec, uint32_t pic_want, uint32_t qm_want,
            uint32_t slice_want, uint32_t huff_want, int line)
{
   uint32_t pic, qm, slice, huff;

   d3d12_video_dec_struct_sizes(codec, &pic, &qm, &slice, &huff);
   if (pic != pic_want || qm != qm_want || slice != slice_want ||
       huff != huff_want) {
      fprintf(stderr,
              "FAIL %d: codec %u sizes %u/%u/%u/%u, expected %u/%u/%u/%u\n",
              line, codec, pic, qm, slice, huff, pic_want, qm_want, slice_want,
              huff_want);
      fails++;
   }
}

#define CHECK_SIZES(codec, pic, qm, slice, huff)                              \
   check_sizes((codec), (pic), (qm), (slice), (huff), __LINE__)

static void
case_struct_sizes(void)
{
   uint32_t pic, qm, slice, huff;

   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_H264, sizeof(DXVA_PicParams_H264),
               sizeof(DXVA_Qmatrix_H264), sizeof(DXVA_Slice_H264_Short), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_HEVC_MAIN, sizeof(DXVA_PicParams_HEVC),
               sizeof(DXVA_Qmatrix_HEVC), sizeof(DXVA_Slice_HEVC_Short), 0);
   /* Main 与 Main10 的帧参数结构相同。 */
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10, sizeof(DXVA_PicParams_HEVC),
               sizeof(DXVA_Qmatrix_HEVC), sizeof(DXVA_Slice_HEVC_Short), 0);

   /* VP9 与 AV1 没有量化矩阵。 */
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0, sizeof(DXVA_PicParams_VP9), 0,
               sizeof(DXVA_Slice_VPx_Short), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2, sizeof(DXVA_PicParams_VP9), 0,
               sizeof(DXVA_Slice_VPx_Short), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_AV1_MAIN, sizeof(DXVA_PicParams_AV1), 0,
               sizeof(DXVA_Tile_AV1), 0);

   /* 旧格式：MPEG-1/2 共用 DXVA_PictureParameters，MPEG-4 Part 2 用自己的图像
    * 参数；两个都有量化矩阵与片控制，都没有霍夫曼表。 */
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MPEG2, sizeof(DXVA_PictureParameters),
               sizeof(DXVA_QmatrixData), sizeof(DXVA_SliceInfo), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MPEG1, sizeof(DXVA_PictureParameters),
               sizeof(DXVA_QmatrixData), sizeof(DXVA_SliceInfo), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1,
               sizeof(DXVA_PictureParameters), sizeof(DXVA_QmatrixData),
               sizeof(DXVA_SliceInfo), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE,
               sizeof(DXVA_PicParams_MPEG4_PART2), sizeof(DXVA_QmatrixData),
               sizeof(DXVA_SliceInfo), 0);
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE,
               sizeof(DXVA_PicParams_MPEG4_PART2), sizeof(DXVA_QmatrixData),
               sizeof(DXVA_SliceInfo), 0);
   /* VP8 没有量化矩阵。 */
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_VP8, sizeof(DXVA_PicParams_VP8), 0,
               sizeof(DXVA_Slice_VPx_Short), 0);

   /* JPEG 的六项：有霍夫曼表、没有片控制。 */
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MJPEG_420, sizeof(DXVA_PicParams_MJPEG),
               sizeof(DXVA_QMatrix_MJPEG), 0,
               sizeof(DXVA_HuffmanTable_MJPEG));
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MJPEG_422, sizeof(DXVA_PicParams_MJPEG),
               sizeof(DXVA_QMatrix_MJPEG), 0,
               sizeof(DXVA_HuffmanTable_MJPEG));
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_MJPEG_444, sizeof(DXVA_PicParams_MJPEG),
               sizeof(DXVA_QMatrix_MJPEG), 0,
               sizeof(DXVA_HuffmanTable_MJPEG));
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_JPEG_420, sizeof(DXVA_PicParams_MJPEG),
               sizeof(DXVA_QMatrix_MJPEG), 0,
               sizeof(DXVA_HuffmanTable_MJPEG));
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_JPEG_422, sizeof(DXVA_PicParams_MJPEG),
               sizeof(DXVA_QMatrix_MJPEG), 0,
               sizeof(DXVA_HuffmanTable_MJPEG));
   CHECK_SIZES(D3D12_VIDEO_DEC_CODEC_JPEG_444, sizeof(DXVA_PicParams_MJPEG),
               sizeof(DXVA_QMatrix_MJPEG), 0,
               sizeof(DXVA_HuffmanTable_MJPEG));

   /* 表外的格式号没有结构大小。出参可以传空。 */
   CHECK_SIZES(99u, 0, 0, 0, 0);
   d3d12_video_dec_struct_sizes(D3D12_VIDEO_DEC_CODEC_H264, NULL, NULL, NULL,
                                NULL);
   d3d12_video_dec_struct_sizes(99u, &pic, &qm, &slice, &huff);
   CHECK(pic == 0 && qm == 0 && slice == 0 && huff == 0);

   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_H264),
                "H.264") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10),
                "HEVC Main10") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_AV1_MAIN),
                "AV1 Main") == 0);
   /* 旧格式与 JPEG 的十二个名字与能力回答的 profile 表同字。 */
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MPEG2),
                "MPEG-2") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MPEG1),
                "MPEG-1") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1),
                "MPEG-2 and 1") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE),
                "MPEG-4 Part 2 Simple") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(
                   D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE),
                "MPEG-4 Part 2 Advanced Simple") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_VP8), "VP8") ==
         0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MJPEG_420),
                "MJPEG 4:2:0") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MJPEG_422),
                "MJPEG 4:2:2") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_MJPEG_444),
                "MJPEG 4:4:4") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_JPEG_420),
                "JPEG 4:2:0") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_JPEG_422),
                "JPEG 4:2:2") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(D3D12_VIDEO_DEC_CODEC_JPEG_444),
                "JPEG 4:4:4") == 0);
   CHECK(strcmp(d3d12_video_dec_codec_name(99), "unknown") == 0);
}

/* ---- 10. 子资源号的拆分 ----------------------------------------------------- */

static void
case_subres_split(void)
{
   uint32_t mip, layer, plane;

   /* 17 层 1 级：22 是层 5 的平面 1，5 是层 5 的平面 0。 */
   CHECK(d3d12_video_dec_subres_split(22, 1, 17, &mip, &layer, &plane) == 1);
   CHECK(mip == 0);
   CHECK(layer == 5);
   CHECK(plane == 1);
   CHECK(d3d12_video_dec_subres_split(5, 1, 17, &mip, &layer, &plane) == 1);
   CHECK(mip == 0);
   CHECK(layer == 5);
   CHECK(plane == 0);

   /* 3 层 2 级：5 是层 2 的级 1。 */
   CHECK(d3d12_video_dec_subres_split(5, 2, 3, &mip, &layer, &plane) == 1);
   CHECK(mip == 1);
   CHECK(layer == 2);
   CHECK(plane == 0);

   /* 级数或层数为 0 时回 0。 */
   CHECK(d3d12_video_dec_subres_split(0, 0, 17, &mip, &layer, &plane) == 0);
   CHECK(d3d12_video_dec_subres_split(0, 1, 0, &mip, &layer, &plane) == 0);

   /* 平面号超过 1（两平面格式）时回 0。 */
   CHECK(d3d12_video_dec_subres_split(34, 1, 17, &mip, &layer, &plane) == 0);
   CHECK(plane == 2);

   /* 单平面打包格式（YUY2）只收平面 0：子资源 0 通过，1 超出一个平面。 */
   CHECK(d3d12_video_dec_subres_split_planes(0, 1, 1, 1, &mip, &layer,
                                             &plane) == 1);
   CHECK(mip == 0 && layer == 0 && plane == 0);
   CHECK(d3d12_video_dec_subres_split_planes(1, 1, 1, 1, &mip, &layer,
                                             &plane) == 0);
   CHECK(plane == 1);
   /* 平面数为 0 时回 0。 */
   CHECK(d3d12_video_dec_subres_split_planes(0, 1, 1, 0, &mip, &layer,
                                             &plane) == 0);
}

/* ---- 11. 一帧的帧参数与资源 ------------------------------------------------- */

/* 一份通过的取值：H.264、3 份帧参数（图像参数、量化矩阵、3 片）、码流偏移 13 大小
 * 1000（缓冲 64 KiB）、输出 NV12 的层 5（两平面）、参考 1 项、DPB 17。 */
static void
base_args(struct d3d12_video_dec_args *a)
{
   memset(a, 0, sizeof *a);
   a->codec = D3D12_VIDEO_DEC_CODEC_H264;
   a->decoder_ok = 1;
   a->heap_ok = 1;
   a->profile_match = 1;
   a->num_args = 3;
   a->args[0].type = 0;
   a->args[0].has_data = 1;
   a->args[0].size = sizeof(DXVA_PicParams_H264);
   a->args[1].type = 1;
   a->args[1].has_data = 1;
   a->args[1].size = sizeof(DXVA_Qmatrix_H264);
   a->args[2].type = 2;
   a->args[2].has_data = 1;
   a->args[2].size = 3 * sizeof(DXVA_Slice_H264_Short);
   a->bitstream_is_buffer = 1;
   a->bitstream_resource_type = 1;
   a->bitstream_offset = 13;
   a->bitstream_size = 1000;
   a->bitstream_buffer_size = 65536;
   a->output_ok = 1;
   a->output_format = FMT_NV12;
   a->heap_format = FMT_NV12;
   a->heap_width = 1920;
   a->heap_height = 1088;
   a->output_subresource = 5;
   a->output_mips = 1;
   a->output_layers = 17;
   a->output_planes = 2;
   a->ref_count = 1;
   a->heap_dpb = 17;
   a->ref_missing = -1;
   a->ref_heap_bad = -1;
}

/* 转换的一套通过取值：解码 NV12 1920×1088、输出 NV12 960×540（目的资源 960×544）、
 * 两侧颜色空间取 BT.709 限范围（8），参考纹理 NV12 1920×1088 的子资源 0。 */
static void
base_conv(struct d3d12_video_dec_args *a)
{
   base_args(a);
   a->conversion_enable = 1;
   a->conv_decode_color_space = 8u;
   a->conv_out_width = 960u;
   a->conv_out_height = 540u;
   a->conv_ref_given = 1;
   a->conv_ref_format = FMT_NV12;
   a->conv_ref_width = 1920u;
   a->conv_ref_height = 1088u;
   a->conv_ref_subresource_ok = 1;
   a->conv_ref_subresource = 0u;
   a->conv_out_res_width = 960u;
   a->conv_out_res_height = 544u;
}

/* 直方图一项：分量 component 给了 buffer_size 字节的缓冲，偏移 offset。 */
static void
hist_arg(struct d3d12_video_dec_args *a, unsigned component, int is_buffer,
         uint64_t buffer_size, uint64_t offset)
{
   a->hist[component].has_buffer = 1;
   a->hist[component].is_buffer = is_buffer;
   a->hist[component].resource_type = is_buffer ? 1u : 3u;
   a->hist[component].buffer_size = buffer_size;
   a->hist[component].offset = offset;
}

/* 核对一次并回原因短词（"ok" 表示通过）；出错的取值写进 *value。 */
static const char *
args_why(const struct d3d12_video_dec_args *a, uint64_t *value)
{
   const char *why = NULL;
   int ok = d3d12_video_dec_check_args(a, &why, value);

   CHECK(ok == (why == NULL));
   return why != NULL ? why : "ok";
}

static void
expect_args(const struct d3d12_video_dec_args *a, const char *word,
            uint64_t value, int line)
{
   uint64_t got = 0;
   const char *why = args_why(a, &got);

   if (strcmp(why, word) != 0 || (strcmp(word, "ok") != 0 && got != value)) {
      fprintf(stderr, "FAIL %d: expected %s value %llu, got %s value %llu\n",
              line, word, (unsigned long long)value, why,
              (unsigned long long)got);
      fails++;
   }
}

#define EXPECT_ARGS(a, word, value) expect_args((a), (word), (value), __LINE__)

static void
case_args(void)
{
   struct d3d12_video_dec_args a;
   uint64_t value = 0;

   base_args(&a);
   EXPECT_ARGS(&a, "ok", 0);

   /* 对象与 profile。 */
   base_args(&a);
   a.decoder_ok = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_DECODER, 0);
   base_args(&a);
   a.heap_ok = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HEAP, 0);
   base_args(&a);
   a.profile_match = 0;
   a.heap_codec = D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_PROFILE, 2);
   base_args(&a);
   a.codec = 18;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CODEC, 18);
   base_args(&a);
   a.codec = 99;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CODEC, 99);

   /* 判定次序：对象与 profile 先于帧参数。 */
   base_args(&a);
   a.decoder_ok = 0;
   a.num_args = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_DECODER, 0);

   /* 帧参数的个数、种类、数据指针与大小。 */
   base_args(&a);
   a.num_args = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_COUNT, 0);
   base_args(&a);
   a.num_args = D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX + 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_COUNT, 11);
   base_args(&a);
   a.args[2].type = 3;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_TYPE, 3);
   base_args(&a);
   a.args[2].type = 7;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_TYPE, 7);
   base_args(&a);
   a.args[1].has_data = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_DATA, 1);
   base_args(&a);
   a.args[0].size = sizeof(DXVA_PicParams_H264) - 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_PIC_SIZE,
               sizeof(DXVA_PicParams_H264) - 1u);
   base_args(&a);
   a.args[1].size = sizeof(DXVA_Qmatrix_H264) + 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_QM_SIZE, sizeof(DXVA_Qmatrix_H264) + 1u);
   base_args(&a);
   a.args[2].size = sizeof(DXVA_Slice_H264_Short) + 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_SLICE_SIZE,
               sizeof(DXVA_Slice_H264_Short) + 1u);
   base_args(&a);
   a.args[2].size = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_SLICE_SIZE, 0);

   /* VP9 与 AV1 没有量化矩阵：带 Type=1、Size=0 的一项时 0 == 0 不能判过。
    * 按 VP9 组一帧：图像参数与片控制取该格式的结构大小，中间夹这一项。 */
   base_args(&a);
   a.codec = D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0;
   a.args[0].size = sizeof(DXVA_PicParams_VP9);
   a.args[1].type = 1;
   a.args[1].size = 0;
   a.args[2].size = sizeof(DXVA_Slice_VPx_Short);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_QM_SIZE, 0);
   /* 同一位置给非 0 的字节数也是同一个短词。 */
   a.args[1].size = sizeof(DXVA_Qmatrix_H264);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_QM_SIZE, sizeof(DXVA_Qmatrix_H264));
   /* 去掉这一项之后 VP9 的一帧通过。 */
   a.num_args = 2;
   a.args[1].type = 2;
   a.args[1].size = sizeof(DXVA_Slice_VPx_Short);
   EXPECT_ARGS(&a, "ok", 0);

   base_args(&a);
   a.args[1].type = 0;
   a.args[1].size = sizeof(DXVA_PicParams_H264);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_PIC_COUNT, 2);
   base_args(&a);
   a.num_args = 2;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_SLICE_COUNT, 0);

   /* 码流。 */
   base_args(&a);
   a.bitstream_is_buffer = 0;
   a.bitstream_resource_type = 3;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_BITSTREAM, 3);
   base_args(&a);
   a.bitstream_offset = 65536u - 1000u + 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_BITSTREAM_RANGE, 65537);
   base_args(&a);
   a.bitstream_size = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_BITSTREAM_RANGE, 13);
   base_args(&a);
   a.bitstream_offset = 65536u;
   a.bitstream_size = 1;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_BITSTREAM_RANGE, 65537);

   /* 输出。 */
   base_args(&a);
   a.output_ok = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_OUTPUT, 0);
   base_args(&a);
   a.output_format = FMT_P010;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_OUTPUT_FORMAT, FMT_P010);
   base_args(&a);
   a.output_subresource = 22;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_OUTPUT_PLANE, 22);
   base_args(&a);
   a.output_mips = 0;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_OUTPUT_PLANE, 5);

   /* 参考。 */
   base_args(&a);
   a.ref_count = 18;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_REF_COUNT, 18);
   base_args(&a);
   a.ref_missing = 1;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_REF_RESOURCE, 1);
   base_args(&a);
   a.ref_heap_bad = 2;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_REF_HEAP, 2);

   /* 解密能力报不支持。直方图与转换的逐项在下面两段。 */
   base_args(&a);
   a.decryption_present = 1;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_DECRYPTION, 1);

   /* 通过的那一支不写出错取值。 */
   base_args(&a);
   value = 7;
   {
      const char *why = NULL;

      CHECK(d3d12_video_dec_check_args(&a, &why, &value) == 1);
      CHECK(why == NULL);
      CHECK(value == 0);
   }
}

/* ---- 12. 一帧的直方图入参 --------------------------------------------------- */

/* 直方图的每一项取自 DDI 的 D3D12DDI_VIDEO_DECODE_COMPONENT_HISTOGRAM_0041：
 * 缓冲与偏移。期望值取 d3d12_video_dec_post_rules.h 的常量（分量位 0x7、一份
 * 1024 字节、偏移按 256 对齐）。 */
static void
case_histogram(void)
{
   struct d3d12_video_dec_args a;

   /* 四个分量都没有给缓冲、偏移为 0：通过。 */
   base_args(&a);
   EXPECT_ARGS(&a, "ok", 0);

   /* Y、U、V 各一份，三段紧挨着排在一份 3072 字节的缓冲里（Y 0、U 1024、
    * V 2048）。 */
   base_args(&a);
   hist_arg(&a, 0, 1, 3072u, 0u);
   hist_arg(&a, 1, 1, 3072u, 1024u);
   hist_arg(&a, 2, 1, 3072u, 2048u);
   EXPECT_ARGS(&a, "ok", 0);

   /* 偏移 1000 没有按 256 对齐。 */
   base_args(&a);
   hist_arg(&a, 0, 1, 3072u, 1000u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_ALIGN, 1000);

   /* 偏移 2304 之后只剩 768 字节，放不下 1024 字节（取值是那一项的末尾字节）。 */
   base_args(&a);
   hist_arg(&a, 0, 1, 3072u, 2304u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_SIZE, 3328);
   /* 1024 字节恰好放一份；1023 字节少 1 字节。 */
   base_args(&a);
   hist_arg(&a, 0, 1, 1024u, 0u);
   EXPECT_ARGS(&a, "ok", 0);
   base_args(&a);
   hist_arg(&a, 0, 1, 1023u, 0u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_SIZE, 1024);

   /* A 分量不在 NV12、P010 的直方图分量位里。 */
   base_args(&a);
   hist_arg(&a, 3, 1, 1024u, 0u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_COMPONENT, 3);

   /* 没有给缓冲却带了偏移。 */
   base_args(&a);
   a.hist[0].offset = 256u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_OFFSET, 256);

   /* 给的是纹理而不是缓冲（取值是资源类型号 3 = TEXTURE2D）。 */
   base_args(&a);
   hist_arg(&a, 0, 0, 1u << 20, 0u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_RESOURCE, 3);

   /* 解码格式不报直方图：MJPEG 的 4:2:2 行收 YUY2（格式 107），给哪一分量都
    * 拒绝，取值是格式号。 */
   base_args(&a);
   a.heap_format = 107u;
   a.output_format = 107u;
   hist_arg(&a, 0, 1, 1024u, 0u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_FORMAT, 107);

   /* 直方图先于转换判：两条都不合时写直方图的原因。 */
   base_conv(&a);
   hist_arg(&a, 0, 1, 512u, 0u);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HIST_SIZE, 1024);
}

/* ---- 13. 一帧的转换入参 ----------------------------------------------------- */

/* 转换的每一项取自 DDI 的 D3D12DDI_VIDEO_DECODE_CONVERSION_ARGUMENTS_0041：输出
 * 宽高、两侧颜色空间、参考纹理与子资源。期望值取 d3d12_video_dec_post_rules.h
 * 的判定（与类 3 的回答同一份）。 */
static void
case_conversion(void)
{
   struct d3d12_video_dec_args a;

   /* 一套通过的取值。 */
   base_conv(&a);
   EXPECT_ARGS(&a, "ok", 0);

   /* 转换不开时输出宽高与参考纹理不看。 */
   base_args(&a);
   a.conv_out_width = 961u;
   a.conv_ref_given = 1;
   a.conv_ref_format = 0u;
   EXPECT_ARGS(&a, "ok", 0);

   /* 目的资源的格式不是 NV12、P010（R8G8B8A8_UNORM 是 28）。 */
   base_conv(&a);
   a.output_format = 28u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT, 28);

   /* 解码一侧的格式不是 NV12、P010（YUY2 的 107）。 */
   base_conv(&a);
   a.heap_format = 107u;
   a.conv_ref_format = 107u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT, 107);

   /* 两侧颜色空间对的结论由共用判定给出：17（RGB 全范围 BT.2020）与 NV12 的
    * 类型不符，取值是解码一侧的颜色空间。 */
   base_conv(&a);
   a.conv_decode_color_space = 17u;
   a.conv_pair_why = D3D12_VIDEO_DEC_WHY_CONV_COLOR_SPACE;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_COLOR_SPACE, 17);

   /* 输出 NV12 而共用判定按方向位拒绝（P010 只作输入）。 */
   base_conv(&a);
   a.output_format = FMT_P010;
   a.conv_pair_why = D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT, FMT_P010);

   /* 输出宽 961 不是偶数；宽 0；高 541 不是偶数（取值写不合的那一边）。 */
   base_conv(&a);
   a.conv_out_width = 961u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE, 961);
   base_conv(&a);
   a.conv_out_width = 0u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE, 0);
   base_conv(&a);
   a.conv_out_height = 541u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE, 541);

   /* 3840×2160 大于解码的 1920×1088：放大不报。 */
   base_conv(&a);
   a.conv_out_width = 3840u;
   a.conv_out_height = 2160u;
   a.conv_out_res_width = 3840u;
   a.conv_out_res_height = 2160u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_POST_WHY_UPSCALE, 3840);

   /* 参考纹理的格式与解码格式不同（P010 的 104）；堆是 P010 时参考给 NV12 是
    * 同一处拒绝。 */
   base_conv(&a);
   a.conv_ref_format = FMT_P010;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_FORMAT, FMT_P010);

   /* 参考纹理的子资源是平面 1（17 层、1 级时的 22）。 */
   base_conv(&a);
   a.conv_ref_subresource_ok = 0;
   a.conv_ref_subresource = 22u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SUBRESOURCE, 22);

   /* 参考纹理 1280×720 小于解码的 1920×1088（取值写不合的那一边）。 */
   base_conv(&a);
   a.conv_ref_width = 1280u;
   a.conv_ref_height = 720u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SIZE, 1280);
   base_conv(&a);
   a.conv_ref_height = 720u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SIZE, 720);

   /* 目的资源 900×544 小于输出宽 960；960×500 小于输出高 540。 */
   base_conv(&a);
   a.conv_out_res_width = 900u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_OUTPUT_SIZE, 900);
   base_conv(&a);
   a.conv_out_res_height = 500u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_CONV_OUTPUT_SIZE, 500);

   /* 参考纹理为空：解码写进堆内原生面，收下。 */
   base_conv(&a);
   a.conv_ref_given = 0;
   a.conv_ref_format = 0u;
   a.conv_ref_width = 0u;
   a.conv_ref_height = 0u;
   a.conv_ref_subresource_ok = 0;
   EXPECT_ARGS(&a, "ok", 0);
}

/* ---- 11b. 旧格式与 JPEG 的帧参数（真实输入） -------------------------------- */

/* tcela-6 的两张量化矩阵（MPEG-2 的亮度两张，与公共层
 * VideoLegacyState_test.cpp 的 MakeQmTcela6 同一份值）。 */
static const uint16_t mpeg2_qmatrix_intra[64] = {
   8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27,
   27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29,
   29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34,
   35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83,
};
static const uint16_t mpeg2_qmatrix_inter[64] = {
   16, 17, 17, 19, 18, 19, 20, 20, 20, 20, 22, 21, 22, 21, 22, 23,
   23, 24, 23, 24, 23, 25, 25, 26, 25, 26, 24, 25, 26, 26, 27, 27,
   28, 27, 27, 26, 28, 29, 29, 30, 29, 29, 28, 31, 31, 32, 31, 32,
   30, 33, 34, 33, 34, 33, 36, 35, 36, 35, 38, 39, 38, 41, 40, 43,
};

/* testorig.jpg 的两张量化表（与公共层 VideoJpegState_test.cpp 的
 * jpg_testorig_q0、jpg_testorig_q1 同一份值）。 */
static const uint16_t jpeg_qmatrix[2][64] = {
   {
      8, 6, 6, 7, 6, 5, 8, 7, 7, 7, 9, 9, 8, 10, 12, 20,
      13, 12, 11, 11, 12, 25, 18, 19, 15, 20, 29, 26, 31, 30, 29, 26,
      28, 28, 32, 36, 46, 39, 32, 34, 44, 35, 28, 28, 40, 55, 41, 44,
      48, 49, 52, 52, 52, 31, 39, 57, 61, 56, 50, 60, 46, 51, 52, 50,
   },
   {
      9, 9, 9, 12, 11, 12, 24, 13, 13, 24, 50, 33, 28, 33, 50, 50,
      50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50,
      50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50,
      50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50, 50,
   },
};

/* MPEG-2 一帧的帧参数：tcela-6 的 720×480 P 图、三片，与公共层
 * VideoLegacyState_test.cpp 的 test_mpeg2_prepare 同一份值。 */
static void
mpeg2_frame(struct d3d12_video_dec_args *a)
{
   DXVA_PictureParameters pp;
   DXVA_QmatrixData qm;
   DXVA_SliceInfo si[3];

   memset(&pp, 0, sizeof pp);
   pp.wDecodedPictureIndex = 2;
   pp.wForwardRefPictureIndex = 1;
   pp.wBackwardRefPictureIndex = 0xFFFF;
   pp.wPicWidthInMBminus1 = 44;  /* (44 + 1) × 16 = 720 */
   pp.wPicHeightInMBminus1 = 29; /* (29 + 1) × 16 = 480 */
   pp.bPicStructure = 3;
   pp.bChromaFormat = 1;
   pp.wBitstreamFcodes = 0x22FF;
   pp.wBitstreamPCEelements = 0x7D90;
   CHECK(pp.wPicWidthInMBminus1 == 44u && pp.wPicHeightInMBminus1 == 29u);

   memset(&qm, 0, sizeof qm);
   qm.bNewQmatrix[0] = 1u;
   qm.bNewQmatrix[1] = 1u;
   memcpy(qm.Qmatrix[0], mpeg2_qmatrix_intra, sizeof mpeg2_qmatrix_intra);
   memcpy(qm.Qmatrix[1], mpeg2_qmatrix_inter, sizeof mpeg2_qmatrix_inter);

   memset(si, 0, sizeof si);
   si[0].dwSliceDataLocation = 13;
   si[0].dwSliceBitsInBuffer = 8000;
   si[1].dwSliceDataLocation = 1013;
   si[1].dwSliceBitsInBuffer = 7200;
   si[2].dwSliceDataLocation = 1913;
   si[2].dwSliceBitsInBuffer = 9600;

   base_args(a);
   a->codec = D3D12_VIDEO_DEC_CODEC_MPEG2;
   a->num_args = 3;
   a->args[0].type = 0;
   a->args[0].size = (uint32_t)sizeof pp;
   a->args[1].type = 1;
   a->args[1].size = (uint32_t)sizeof qm;
   a->args[2].type = 2;
   a->args[2].size = (uint32_t)sizeof si;
}

/* MJPEG 4:2:0 一帧的帧参数：testorig.jpg 的 227×149、三分量 8 位，两张量化表与
 * 一张霍夫曼表，与公共层 VideoJpegState_test.cpp 的 setup_testorig 同一份值（那
 * 份用例不交霍夫曼表，表按 T.81 附录 K 的缺省表由库自己取；这里交一份结构大小的
 * 表，录制只核大小与副本）。没有片控制结构。 */
static void
mjpeg_frame(struct d3d12_video_dec_args *a)
{
   DXVA_PicParams_MJPEG pic;
   DXVA_QMatrix_MJPEG qm;
   DXVA_HuffmanTable_MJPEG huff;

   memset(&pic, 0, sizeof pic);
   pic.width = 227;
   pic.height = 149;
   pic.numComponents = 3;
   pic.bitDepth = 8;
   pic.quantizationTableSelector[0] = 0;
   pic.quantizationTableSelector[1] = 1;
   pic.quantizationTableSelector[2] = 1;
   pic.scanOffset[0] = 609; /* 段头之后第一个 SOS 的起点 */
   pic.scanSize[0] = 5770 - 609;
   pic.componentIdentifier[0] = 1;
   pic.componentIdentifier[1] = 2;
   pic.componentIdentifier[2] = 3;
   CHECK(pic.width == 227u && pic.height == 149u);

   memset(&qm, 0, sizeof qm);
   memcpy(qm.quantvals[0], jpeg_qmatrix[0], sizeof jpeg_qmatrix[0]);
   memcpy(qm.quantvals[1], jpeg_qmatrix[1], sizeof jpeg_qmatrix[1]);
   memset(&huff, 0, sizeof huff);

   base_args(a);
   a->codec = D3D12_VIDEO_DEC_CODEC_MJPEG_420;
   a->num_args = 3;
   a->args[0].type = 0;
   a->args[0].size = (uint32_t)sizeof pic;
   a->args[1].type = 1;
   a->args[1].size = (uint32_t)sizeof qm;
   a->args[2].type = 3;
   a->args[2].size = (uint32_t)sizeof huff;
   /* JPEG 的输出纹理一层一平面也行：NV12 仍是两平面。 */
   a->output_mips = 1;
   a->output_layers = 1;
   a->output_subresource = 0;
   a->ref_count = 0;
}

static void
case_legacy_args(void)
{
   struct d3d12_video_dec_args a;

   /* MPEG-2 一帧（图像参数、量化矩阵、三片）通过。 */
   mpeg2_frame(&a);
   EXPECT_ARGS(&a, "ok", 0);

   /* 不带量化矩阵通过（矩阵跨帧持久）。 */
   mpeg2_frame(&a);
   a.num_args = 2;
   a.args[1].type = 2;
   a.args[1].size = 3 * (uint32_t)sizeof(DXVA_SliceInfo);
   EXPECT_ARGS(&a, "ok", 0);

   /* VP8 没有量化矩阵：带一项按 qm-size 拒绝。 */
   mpeg2_frame(&a);
   a.codec = D3D12_VIDEO_DEC_CODEC_VP8;
   a.args[0].size = (uint32_t)sizeof(DXVA_PicParams_VP8);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_QM_SIZE, sizeof(DXVA_QmatrixData));

   /* 旧格式的片控制按 DXVA_SliceInfo 的整数倍：差 1 字节拒绝。 */
   mpeg2_frame(&a);
   a.args[2].size = (uint32_t)sizeof(DXVA_SliceInfo) + 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_SLICE_SIZE,
               sizeof(DXVA_SliceInfo) + 1u);

   /* 旧格式没有霍夫曼表：带种类 3 一项按 arg-type 拒绝。 */
   mpeg2_frame(&a);
   a.num_args = 2;
   a.args[1].type = 3;
   a.args[1].size = (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_TYPE, 3);
}

static void
case_jpeg_args(void)
{
   struct d3d12_video_dec_args a;

   /* MJPEG 4:2:0 一帧（图像参数、量化矩阵、霍夫曼表）通过；片控制 0 份。 */
   mjpeg_frame(&a);
   EXPECT_ARGS(&a, "ok", 0);

   /* 只交图像参数通过（量化矩阵与霍夫曼表都可缺）。 */
   mjpeg_frame(&a);
   a.num_args = 1;
   EXPECT_ARGS(&a, "ok", 0);

   /* JPEG 没有片控制结构：带片控制一项按 slice-size 拒绝，取值写字节数。 */
   mjpeg_frame(&a);
   a.args[2].type = 2;
   a.args[2].size = (uint32_t)sizeof(DXVA_SliceInfo);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_SLICE_SIZE, sizeof(DXVA_SliceInfo));

   /* 霍夫曼表两项：份数不合。 */
   mjpeg_frame(&a);
   a.num_args = 4;
   a.args[3].type = 3;
   a.args[3].has_data = 1;
   a.args[3].size = (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG);
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HUFF_COUNT, 2);

   /* 霍夫曼表大小差 1：结构大小不合。 */
   mjpeg_frame(&a);
   a.args[2].size = (uint32_t)sizeof(DXVA_HuffmanTable_MJPEG) - 1u;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_HUFF_SIZE,
               sizeof(DXVA_HuffmanTable_MJPEG) - 1u);

   /* 单平面打包格式（YUY2）的输出：子资源 0 通过，1 超出一个平面。 */
   mjpeg_frame(&a);
   a.output_format = FMT_YUY2;
   a.heap_format = FMT_YUY2;
   a.output_planes = 1;
   EXPECT_ARGS(&a, "ok", 0);
   a.output_subresource = 1;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_OUTPUT_PLANE, 1);
}

/* 帧参数种类的表外取值：4 与 0xFFFFFFFF 都按 arg-type 拒绝。 */
static void
case_arg_types(void)
{
   struct d3d12_video_dec_args a;

   base_args(&a);
   a.args[2].type = 4;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_TYPE, 4);

   base_args(&a);
   a.args[2].type = 0xFFFFFFFFu;
   EXPECT_ARGS(&a, D3D12_VIDEO_DEC_WHY_ARG_TYPE, 0xFFFFFFFFu);
}

/* ---- 11c. 编码格式到两个队列角色 -------------------------------------------- */

static void
case_roles(void)
{
   /* 角色值与 d3d12_video_queue_rules.h 的 enum d3d12_video_role 相同：主上下文
    * 的影子 2、AUX 的影子 3、VDPU121 的影子 6、RKJPEGD 的影子 7。 */
   static const struct {
      uint32_t codec;
      uint32_t home;
      uint32_t job;
   } rows[] = {
      { D3D12_VIDEO_DEC_CODEC_H264, 2, 2 },
      { D3D12_VIDEO_DEC_CODEC_HEVC_MAIN, 2, 2 },
      { D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10, 2, 2 },
      { D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0, 2, 2 },
      { D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2, 2, 2 },
      { D3D12_VIDEO_DEC_CODEC_AV1_MAIN, 2, 3 },
      { D3D12_VIDEO_DEC_CODEC_MPEG2, 6, 6 },
      { D3D12_VIDEO_DEC_CODEC_MPEG1, 6, 6 },
      { D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1, 6, 6 },
      { D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE, 6, 6 },
      { D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE, 6, 6 },
      { D3D12_VIDEO_DEC_CODEC_VP8, 6, 6 },
      { D3D12_VIDEO_DEC_CODEC_MJPEG_420, 7, 7 },
      { D3D12_VIDEO_DEC_CODEC_MJPEG_422, 7, 7 },
      { D3D12_VIDEO_DEC_CODEC_MJPEG_444, 7, 7 },
      { D3D12_VIDEO_DEC_CODEC_JPEG_420, 7, 7 },
      { D3D12_VIDEO_DEC_CODEC_JPEG_422, 7, 7 },
      { D3D12_VIDEO_DEC_CODEC_JPEG_444, 7, 7 },
   };
   uint32_t home = 99, job = 99;
   unsigned i;

   for (i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      home = 99;
      job = 99;
      CHECK(d3d12_video_dec_roles_of(rows[i].codec, &home, &job) == 1);
      if (home != rows[i].home || job != rows[i].job) {
         fprintf(stderr, "FAIL %d: codec %u roles %u/%u, expected %u/%u\n",
                 __LINE__, rows[i].codec, home, job, rows[i].home,
                 rows[i].job);
         fails++;
      }
   }

   /* 旧格式与 JPEG 的两份相同：公共层对这两类要求 node_home 与 node_job 是
    * 同一份。 */
   CHECK(D3D12_VIDEO_DEC_ROLE_SHADOW_LEG == 6u);
   CHECK(D3D12_VIDEO_DEC_ROLE_SHADOW_JPG == 7u);

   /* 表外的格式号回 0，两个出参不写。 */
   home = 77;
   job = 77;
   CHECK(d3d12_video_dec_roles_of(18u, &home, &job) == 0);
   CHECK(home == 77 && job == 77);
   CHECK(d3d12_video_dec_roles_of(99u, &home, &job) == 0);
   CHECK(home == 77 && job == 77);
}

/* 一帧的结果：结局码到解码状态的映射与按编码尺寸算的宏块数。 */
static void
case_result(void)
{
   /* 1. 六组结局码与阶段串。 */
   CHECK(d3d12_video_dec_status_of(0u, NULL) == 0u);
   CHECK(d3d12_video_dec_status_of(1u, NULL) == 2u);
   CHECK(d3d12_video_dec_status_of(2u, "P010") == 1u);
   CHECK(d3d12_video_dec_status_of(2u, "video->3D") == 1u);
   CHECK(d3d12_video_dec_status_of(2u, "native-copy") == 1u);
   CHECK(d3d12_video_dec_status_of(2u, "Submit") == 2u);
   CHECK(d3d12_video_dec_status_of(2u, "chroma-fill") == 2u);
   CHECK(d3d12_video_dec_status_of(3u, NULL) == 3u);
   /* 设备丢失没有状态可写；表外的结局码按同一处理。 */
   CHECK(d3d12_video_dec_status_of(4u, NULL) == D3D12_VIDEO_DEC_STATUS_NONE);
   CHECK(d3d12_video_dec_status_of(99u, NULL) == D3D12_VIDEO_DEC_STATUS_NONE);

   /* 2. 1920×1080 的宏块数 120 × 68。 */
   CHECK(d3d12_video_dec_mb_count(1920u, 1080u) == 8160u);
   CHECK(d3d12_video_dec_mb_count(66u, 66u) == 25u);
   CHECK(d3d12_video_dec_mb_count(0u, 0u) == 0u);

   /* 码流的编码尺寸：H.264 的宏块宽高、HEVC 的块数乘最小块边长、VP9 的像素宽高。
    * 取值取各格式向量的首帧尺寸（H.264 的 1920×1080、HEVC 的 320×240、VP9 的
    * 352×240；后者是向量文件里那一组的真实尺寸）。 */
   {
      DXVA_PicParams_H264 h264;
      DXVA_PicParams_HEVC hevc;
      DXVA_PicParams_VP9 vp9;

      memset(&h264, 0, sizeof h264);
      h264.wFrameWidthInMbsMinus1 = 119u;   /* 120 个宏块 = 1920 */
      h264.wFrameHeightInMbsMinus1 = 67u;   /* 68 个宏块 = 1088 */
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_H264, &h264) ==
            8160u);

      memset(&hevc, 0, sizeof hevc);
      hevc.PicWidthInMinCbsY = 40u;         /* 40 × 8 = 320 */
      hevc.PicHeightInMinCbsY = 30u;        /* 30 × 8 = 240 */
      hevc.log2_min_luma_coding_block_size_minus3 = 0u; /* MinCbSizeY = 8 */
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10,
                                           &hevc) == 20u * 15u);

      memset(&vp9, 0, sizeof vp9);
      vp9.width = 352u;
      vp9.height = 240u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0,
                                           &vp9) == 22u * 15u);
      CHECK(d3d12_video_dec_coded_mb_count(99u, &vp9) == 0u);
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_H264, NULL) == 0u);
   }

   /* 旧格式与 JPEG 的编码尺寸：MPEG-1/2 的宏块宽高直接算；MPEG-4 与 VP8 的像素
    * 宽高、JPEG 的图像宽高按 16 取整（JPEG 的宽为 0 时回 0）。取值取第 11b 节的
    * 真实帧与例子。 */
   {
      DXVA_PictureParameters mpeg2;
      DXVA_PicParams_MPEG4_PART2 mpeg4;
      DXVA_PicParams_VP8 vp8;
      DXVA_PicParams_MJPEG jpeg;

      memset(&mpeg2, 0, sizeof mpeg2);
      mpeg2.wPicWidthInMBminus1 = 44u;  /* 720 */
      mpeg2.wPicHeightInMBminus1 = 29u; /* 480 */
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_MPEG2,
                                           &mpeg2) == 45u * 30u);
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_MPEG1,
                                           &mpeg2) == 45u * 30u);
      /* 例子：1920×1088 是 120 × 68 个宏块。 */
      mpeg2.wPicWidthInMBminus1 = 119u;
      mpeg2.wPicHeightInMBminus1 = 67u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1,
                                           &mpeg2) == 8160u);

      memset(&mpeg4, 0, sizeof mpeg4);
      mpeg4.vop_width = 320u;
      mpeg4.vop_height = 240u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE,
                                           &mpeg4) == 20u * 15u);

      memset(&vp8, 0, sizeof vp8);
      vp8.width = 175u;
      vp8.height = 143u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_VP8, &vp8) ==
            99u);

      memset(&jpeg, 0, sizeof jpeg);
      jpeg.width = 227u;
      jpeg.height = 149u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_JPEG_420,
                                           &jpeg) == 150u);
      jpeg.width = 4096u;
      jpeg.height = 4096u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_MJPEG_422,
                                           &jpeg) == 65536u);
      /* 宽为 0：编码尺寸不可得。 */
      jpeg.width = 0u;
      jpeg.height = 149u;
      CHECK(d3d12_video_dec_coded_mb_count(D3D12_VIDEO_DEC_CODEC_JPEG_444,
                                           &jpeg) == 0u);
   }
}

int
main(void)
{
   case_ok();
   case_format();
   case_size();
   case_profile();
   case_fields();
   case_dpb();
   case_words();
   case_order();
   case_struct_sizes();
   case_subres_split();
   case_args();
   case_histogram();
   case_conversion();
   case_legacy_args();
   case_jpeg_args();
   case_arg_types();
   case_roles();
   case_result();

   printf("d3d12_video_dec_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}

