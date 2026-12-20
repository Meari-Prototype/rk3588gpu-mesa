/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ROI 配置块的单测：两种标准的大小与生成。
 *
 * 期望值取自另写的整数参考实现：它按 MPP 的 gen_vepu580_roi_h264、
 * gen_vepu580_roi_h265 与两个 QP 项结构的位排布重算，与库的实现分开写。
 *
 * 核对的项：五个尺寸、两种标准的大小与项数；H.264 的全 0 图、单个负调整量、单个
 * 正调整量与绝对模式的整图，逐宏块核两块的值与图以外的列、行；QP 项的四种取值
 * （负、正、绝对 0、绝对 30）；HEVC 一个 CTU 的均匀值与单块负值（八十五个 QP 项、
 * 十六个基础字与两处分强制分裂）；HEVC 一个 CTU 内的定位；画面不是 64 的倍数时
 * 最后一个 CTU 行按邻近图块取值且不强制分裂；五项拒绝的原因码、字段名与取值。
 * 全部在进程内运行，不访问硬件。
 * 文档：VID-ENC-H264
 */

#include <stdio.h>
#include <string.h>

#include "venc_roi.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* 4096×2304 的两块与图：基块 147,456 字节，QP 块按每 CTU 256 字节是 589,824 字节，
 * 图 256 × 144 项。放静态存储，不进栈。 */
#define ROI_TEST_BASE_MAX  147456u
#define ROI_TEST_QP_MAX    589824u
#define ROI_TEST_MAP_MAX   36864u

static uint8_t roi_base[ROI_TEST_QP_MAX];
static uint8_t roi_qp[ROI_TEST_QP_MAX];
static int8_t  roi_map[ROI_TEST_MAP_MAX];
static uint8_t roi_keep[ROI_TEST_QP_MAX];

static uint32_t
read_u16 (const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t
read_u32 (const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
          ((uint32_t)p[3] << 24);
}

static uint64_t
read_u64 (const uint8_t *p)
{
   return (uint64_t)read_u32(p) | ((uint64_t)read_u32(p + 4) << 32);
}

/* 除 [SkipOff, SkipOff + SkipLen) 之外全 0。 */
static int
all_zero_except (const uint8_t *Buf, uint32_t Size, uint32_t SkipOff,
                 uint32_t SkipLen)
{
   uint32_t i;

   for (i = 0; i < Size; i++) {
      if (i >= SkipOff && i < SkipOff + SkipLen)
         continue;
      if (Buf[i] != 0)
         return 0;
   }
   return 1;
}

/* 清图、算尺寸并生成；返回原因码。Err 由调用方核。 */
static uint32_t
build (uint32_t Codec, uint32_t Width, uint32_t Height, uint32_t Absolute,
       VENC_ROI_SIZE *Size, VENC_ROI_ERROR *Err)
{
   uint32_t Code;

   Code = venc_roi_size(Codec, Width, Height, Size, Err);
   if (Code != VENC_ROI_OK)
      return Code;
   return venc_roi_build(Codec, Width, Height, roi_map, Size->MapW * Size->MapH,
                         Absolute, roi_base, ROI_TEST_BASE_MAX, roi_qp,
                         ROI_TEST_QP_MAX, Err);
}

/* ===================== 1. 五个尺寸、两种标准的大小 ===================== */

typedef struct ROI_CASE {
   uint32_t     Codec;
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     MapW;
   uint32_t     MapH;
   uint32_t     BaseBytes;
   uint32_t     QpBytes;
   uint32_t     QpStride;
} ROI_CASE;

/* 期望值取自参考实现的脚本第 2、4 节：H.264 的行距按宏块列数取整到 4、每宏块
 * 基础 8 字节与 QP 2 字节；HEVC 每 CTU 基础 64 字节、QP 按 256 字节分配、行距 192。 */
static const ROI_CASE size_cases[] = {
   { VENC_ROI_CODEC_H264,   64u,   64u,   4u,   4u,    128u,     32u,   8u },
   { VENC_ROI_CODEC_H264,  352u,  288u,  22u,  18u,   3840u,    960u,  48u },
   { VENC_ROI_CODEC_H264, 1280u,  720u,  80u,  45u,  30720u,   7680u, 160u },
   { VENC_ROI_CODEC_H264, 1920u, 1080u, 120u,  68u,  65280u,  16320u, 240u },
   { VENC_ROI_CODEC_H264, 4096u, 2304u, 256u, 144u, 294912u,  73728u, 512u },
   { VENC_ROI_CODEC_HEVC,   64u,   64u,   4u,   4u,     64u,    256u, 192u },
   { VENC_ROI_CODEC_HEVC,  352u,  288u,  22u,  18u,   1920u,   7680u, 192u },
   { VENC_ROI_CODEC_HEVC, 1280u,  720u,  80u,  45u,  15360u,  61440u, 192u },
   { VENC_ROI_CODEC_HEVC, 1920u, 1080u, 120u,  68u,  32640u, 130560u, 192u },
   { VENC_ROI_CODEC_HEVC, 4096u, 2304u, 256u, 144u, 147456u, 589824u, 192u },
};

static void
test_sizes (void)
{
   uint32_t i;

   for (i = 0; i < (uint32_t)(sizeof(size_cases) / sizeof(size_cases[0])); i++) {
      const ROI_CASE *C = &size_cases[i];
      VENC_ROI_SIZE Size;
      VENC_ROI_ERROR Err;
      uint32_t Code;

      memset(&Size, 0, sizeof(Size));
      Code = venc_roi_size(C->Codec, C->Width, C->Height, &Size, &Err);
      CHECK(Code == VENC_ROI_OK);
      CHECK(Err.Code == VENC_ROI_OK);
      CHECK(Size.MapW == C->MapW);
      CHECK(Size.MapH == C->MapH);
      CHECK(Size.BaseBytes == C->BaseBytes);
      CHECK(Size.QpBytes == C->QpBytes);
      CHECK(Size.QpStride == C->QpStride);

      /* Out 可省：只做入参检查。 */
      Code = venc_roi_size(C->Codec, C->Width, C->Height, NULL, NULL);
      CHECK(Code == VENC_ROI_OK);
   }
}

/* ===================== 2～6. H.264 的两块 ===================== */

/* 全 0 的相对模式：两块全 0（相对 0 不调整，基础项的 qp_adj_en 也是 0）。 */
static void
test_h264_zero (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code;

   memset(roi_map, 0, sizeof(roi_map));
   Code = build(VENC_ROI_CODEC_H264, 1920u, 1080u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.BaseBytes == 65280u);
   CHECK(Size.QpBytes == 16320u);
   CHECK(all_zero_except(roi_base, Size.BaseBytes, 0u, 0u));
   CHECK(all_zero_except(roi_qp, Size.QpBytes, 0u, 0u));
}

/* 单个负调整量：只有该宏块的基础项 bit62 与 QP 项非 0，图以外的列与行全 0。 */
static void
test_h264_one_negative (void)
{
   uint32_t MapW = 120u;
   uint32_t StrideW = 120u, StrideH = 68u;
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code, y, x;

   memset(roi_map, 0, sizeof(roi_map));
   roi_map[67u * MapW + 119u] = -10;
   Code = build(VENC_ROI_CODEC_H264, 1920u, 1080u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.BaseBytes == 65280u);
   CHECK(Size.QpBytes == 16320u);

   for (y = 0; y < StrideH; y++) {
      for (x = 0; x < StrideW; x++) {
         uint32_t Index = y * StrideW + x;
         int Hit = (y == 67u && x == 119u);
         uint64_t Base = read_u64(roi_base + Index * 8u);
         uint32_t Qp = read_u16(roi_qp + Index * 2u);

         CHECK(Base == (Hit ? 0x4000000000000000ull : 0ull));
         CHECK(Qp == (Hit ? 0x7600u : 0u));
      }
   }
   /* 偏移与参考实现的脚本第 2、3 节相同。 */
   CHECK(read_u64(roi_base + 65272u) == 0x4000000000000000ull);
   CHECK(read_u16(roi_qp + 16318u) == 0x7600u);
}

/* 单个正调整量，图不满整行：图以外的列（x 为 22、23）与行（y 为 18、19）全 0。 */
static void
test_h264_one_positive_padded (void)
{
   uint32_t MapW = 22u, MapH = 18u;
   uint32_t StrideW = 24u, StrideH = 20u;
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code, y, x;

   memset(roi_map, 0, sizeof(roi_map));
   roi_map[17u * MapW + 21u] = 5;
   Code = build(VENC_ROI_CODEC_H264, 352u, 288u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.MapW == MapW);
   CHECK(Size.MapH == MapH);
   CHECK(Size.QpStride == 48u);

   for (y = 0; y < StrideH; y++) {
      for (x = 0; x < StrideW; x++) {
         uint32_t Index = y * StrideW + x;
         int Hit = (y == 17u && x == 21u);
         uint64_t Base = read_u64(roi_base + Index * 8u);
         uint32_t Qp = read_u16(roi_qp + Index * 2u);

         CHECK(Base == (Hit ? 0x4000000000000000ull : 0ull));
         CHECK(Qp == (Hit ? 0x0500u : 0u));
      }
   }
   CHECK(read_u16(roi_qp + 429u * 2u) == 0x0500u);
}

/* 绝对模式的整图：每个图内宏块的 QP 项是 0x9E00、基础项 bit62 为 1；图以外的
 * 行（720 行时第 45～47 行）全 0。 */
static void
test_h264_absolute_all (void)
{
   uint32_t MapW = 80u, MapH = 45u;
   uint32_t StrideW = 80u, StrideH = 48u;
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code, y, x, i;

   memset(roi_map, 0, sizeof(roi_map));
   for (i = 0; i < MapW * MapH; i++)
      roi_map[i] = 30;
   Code = build(VENC_ROI_CODEC_H264, 1280u, 720u, 1u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.BaseBytes == 30720u);
   CHECK(Size.QpBytes == 7680u);

   for (y = 0; y < StrideH; y++) {
      for (x = 0; x < StrideW; x++) {
         uint32_t Index = y * StrideW + x;
         int Inside = (y < MapH);
         uint64_t Base = read_u64(roi_base + Index * 8u);
         uint32_t Qp = read_u16(roi_qp + Index * 2u);

         CHECK(Base == (Inside ? 0x4000000000000000ull : 0ull));
         CHECK(Qp == (Inside ? 0x9E00u : 0u));
      }
   }
}

/* 绝对 0：QP 项 0x8000，调整位仍为 1，因为 0 也是有效的块 QP。 */
static void
test_h264_absolute_zero (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code;

   memset(roi_map, 0, sizeof(roi_map));
   Code = build(VENC_ROI_CODEC_H264, 64u, 64u, 1u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(read_u64(roi_base) == 0x4000000000000000ull);
   CHECK(read_u16(roi_qp) == 0x8000u);
   /* 其余十五个宏块同值，也写同一项。 */
   CHECK(read_u16(roi_qp + 2u * 15u) == 0x8000u);
   CHECK(all_zero_except(roi_qp, Size.QpBytes, 0u, 32u));
}

/* ===================== 7～10. HEVC 的一个 CTU 与定位 ===================== */

static const uint32_t uniform_words[16] = {
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0xFFFFFE00u, 0xFFFFFFFFu, 0x3FFFFFFFu,
};

static const uint32_t corner_words[16] = {
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00001F10u, 0x00000000u, 0x00000200u,
};

/* 一个 CTU 的十六个基础字逐字比较，另核八十五个 QP 项与分配多出的 64 字节。 */
static void
check_hevc_words (const uint32_t *Want)
{
   uint32_t i;

   for (i = 0; i < 16u; i++)
      CHECK(read_u32(roi_base + i * 4u) == Want[i]);
   CHECK(all_zero_except(roi_qp, 256u, 0u, 170u));
}

/* 一个 CTU 内某一位是否为 1。 */
static int
hevc_bit (uint32_t Bit)
{
   return (read_u32(roi_base + (Bit / 32u) * 4u) >> (Bit % 32u)) & 1u;
}

/* 均匀 +5：八十五个 QP 项全是 0x0500，基础字除八十五个调整位之外全 0，没有强制
 * 分裂。 */
static void
test_hevc_uniform (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code, i;

   memset(roi_map, 0, sizeof(roi_map));
   for (i = 0; i < 16u; i++)
      roi_map[i] = 5;
   Code = build(VENC_ROI_CODEC_HEVC, 64u, 64u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.BaseBytes == 64u);
   CHECK(Size.QpBytes == 256u);
   CHECK(Size.QpStride == 192u);

   /* 下标 0～63 是 cu8、64～79 是 cu16、80～83 是 cu32、84 是 cu64。 */
   for (i = 0; i < 85u; i++)
      CHECK(read_u16(roi_qp + i * 2u) == 0x0500u);
   for (i = 340u; i < 425u; i++)
      CHECK(hevc_bit(i) == 0);
   for (i = 425u; i < 510u; i++)
      CHECK(hevc_bit(i) == 1);
   check_hevc_words(uniform_words);
}

/* 光栅第 0 个 cu16 取 -8：非零 QP 项是下标 0～3 与 64，强制分裂位 420、424，
 * 调整位 425～428 与 489；cu32 的其余三项与 cu64 的其余取值相等，没有置位。 */
static void
test_hevc_corner_negative (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code, i;

   memset(roi_map, 0, sizeof(roi_map));
   roi_map[0] = -8;
   Code = build(VENC_ROI_CODEC_HEVC, 64u, 64u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);

   for (i = 0; i < 96u; i++) {
      uint32_t Want = 0u;
      if (i < 4u || i == 64u)
         Want = 0x7800u;
      CHECK(read_u16(roi_qp + i * 2u) == Want);
   }
   CHECK(hevc_bit(420) == 1);
   CHECK(hevc_bit(424) == 1);
   CHECK(hevc_bit(421) == 0);
   CHECK(hevc_bit(422) == 0);
   CHECK(hevc_bit(423) == 0);
   for (i = 425u; i < 510u; i++) {
      uint32_t Want = (i <= 428u || i == 489u);
      CHECK((uint32_t)hevc_bit(i) == Want);
   }
   check_hevc_words(corner_words);
}

/* 1920×1080 的块 (5, 6)：该块的 cu16 QP 项落在字节 6098，值 0x0300。 */
static void
test_hevc_position (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code;

   memset(roi_map, 0, sizeof(roi_map));
   roi_map[6u * 120u + 5u] = 3;
   Code = build(VENC_ROI_CODEC_HEVC, 1920u, 1080u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.MapW == 120u);
   CHECK(Size.MapH == 68u);
   CHECK(read_u16(roi_qp + 6098u) == 0x0300u);
   /* 三十个 CTU 一行的第 31 个 CTU，块内第 9 个 cu16。 */
   CHECK(read_u16(roi_qp + 6098u - 2u) == 0u);
   CHECK(read_u16(roi_qp + 6098u + 2u) == 0u);
}

/* 1280×720 的最后一行图块（y 为 44）取 +4：最后一个 CTU 行（第 11 行）的 cu16
 * 第 45～47 行取同一值，该 CTU 行不因裁剪而强制分裂。 */
static void
test_hevc_last_row_clamped (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code, cx, cnt;

   memset(roi_map, 0, sizeof(roi_map));
   for (cx = 0; cx < 80u; cx++)
      roi_map[44u * 80u + cx] = 4;
   Code = build(VENC_ROI_CODEC_HEVC, 1280u, 720u, 0u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   CHECK(Size.MapH == 45u);

   /* CTU 行 11（图块的 y 44～47）的二十个 CTU，逐 CTU 核十六个 cu16 的 QP 项
    * 与两处强制分裂位。 */
   for (cx = 0; cx < 20u; cx++) {
      uint32_t Ctu = 11u * 20u + cx;
      uint32_t Base = Ctu * 192u;

      for (cnt = 0; cnt < 16u; cnt++)
         CHECK(read_u16(roi_qp + Base + (64u + cnt) * 2u) == 0x0400u);
      for (cnt = 420u; cnt < 425u; cnt++)
         CHECK(((read_u32(roi_base + Ctu * 64u + (cnt / 32u) * 4u) >>
                 (cnt % 32u)) & 1u) == 0u);
   }
   /* 上一行（CTU 行 10）的图块不调整。 */
   for (cnt = 0; cnt < 16u; cnt++)
      CHECK(read_u16(roi_qp + (10u * 20u) * 192u + (64u + cnt) * 2u) == 0u);
}

/* ===================== 11. 拒绝 ===================== */

static void
check_reject (uint32_t Code, uint32_t WantCode, const char *Name)
{
   CHECK(Code == WantCode);
   if (Code != WantCode)
      printf("FAIL %s: code %u (%s), want %u (%s)\n", Name, Code,
             venc_roi_reason_name(Code), WantCode,
             venc_roi_reason_name(WantCode));
}

static void
test_rejects (void)
{
   VENC_ROI_SIZE Size;
   VENC_ROI_ERROR Err;
   uint32_t Code;

   /* 尺寸：宽 4098 超出上限。 */
   Code = venc_roi_size(VENC_ROI_CODEC_H264, 4098u, 1080u, &Size, &Err);
   check_reject(Code, VENC_ROI_REJ_WIDTH_MAX, "width max");
   CHECK(strcmp(Err.Field, "width") == 0);
   CHECK(Err.Value == 4098);

   /* 编码标准与宽高的奇偶各自一例。 */
   Code = venc_roi_size(7u, 1920u, 1080u, &Size, &Err);
   check_reject(Code, VENC_ROI_REJ_CODEC, "codec");
   CHECK(strcmp(Err.Field, "codec") == 0);
   CHECK(Err.Value == 7);

   Code = venc_roi_size(VENC_ROI_CODEC_HEVC, 1921u, 1080u, &Size, &Err);
   check_reject(Code, VENC_ROI_REJ_WIDTH_ODD, "width odd");

   /* 项数少一项：8160 项的图给 8159。 */
   Code = venc_roi_size(VENC_ROI_CODEC_H264, 1920u, 1080u, &Size, &Err);
   CHECK(Code == VENC_ROI_OK);
   memset(roi_map, 0, sizeof(roi_map));
   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map,
                         Size.MapW * Size.MapH - 1u, 0u, roi_base,
                         ROI_TEST_BASE_MAX, roi_qp, ROI_TEST_QP_MAX, &Err);
   check_reject(Code, VENC_ROI_REJ_COUNT, "count");
   CHECK(strcmp(Err.Field, "count") == 0);
   CHECK(Err.Value == 8159);

   /* 基础块容量少 1 字节。 */
   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map,
                         Size.MapW * Size.MapH, 0u, roi_base,
                         65280u - 1u, roi_qp, ROI_TEST_QP_MAX, &Err);
   check_reject(Code, VENC_ROI_REJ_BASE_CAP, "base cap");
   CHECK(strcmp(Err.Field, "base") == 0);
   CHECK(Err.Value == 65279);

   /* QP 块容量少 1 字节。 */
   Code = venc_roi_build(VENC_ROI_CODEC_HEVC, 1920u, 1080u, roi_map, 8160u, 0u,
                         roi_base, ROI_TEST_BASE_MAX, roi_qp, 130560u - 1u, &Err);
   check_reject(Code, VENC_ROI_REJ_QP_CAP, "qp cap");

   /* 相对模式 52、绝对模式 -1：都写越界项的下标与取值。 */
   memset(roi_map, 0, sizeof(roi_map));
   roi_map[1234u] = 52;
   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map, 8160u, 0u,
                         roi_base, ROI_TEST_BASE_MAX, roi_qp, ROI_TEST_QP_MAX,
                         &Err);
   check_reject(Code, VENC_ROI_REJ_ADJUST, "adjust relative");
   CHECK(strcmp(Err.Field, "map") == 0);
   CHECK(Err.Value == 52);
   CHECK(Err.Index == 1234u);

   roi_map[1234u] = 0;
   roi_map[77u] = -1;
   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map, 8160u, 1u,
                         roi_base, ROI_TEST_BASE_MAX, roi_qp, ROI_TEST_QP_MAX,
                         &Err);
   check_reject(Code, VENC_ROI_REJ_ADJUST, "adjust absolute");
   CHECK(Err.Value == -1);
   CHECK(Err.Index == 77u);

   /* 取值检查在清零之前：拒绝时两块保持原样。 */
   memset(roi_map, 0, sizeof(roi_map));
   roi_map[5u] = 52;
   memset(roi_base, 0xAA, ROI_TEST_BASE_MAX);
   memset(roi_qp, 0xAA, ROI_TEST_QP_MAX);
   memcpy(roi_keep, roi_base, ROI_TEST_BASE_MAX);
   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map, 8160u, 0u,
                         roi_base, ROI_TEST_BASE_MAX, roi_qp, ROI_TEST_QP_MAX,
                         &Err);
   CHECK(Code == VENC_ROI_REJ_ADJUST);
   CHECK(memcmp(roi_base, roi_keep, ROI_TEST_BASE_MAX) == 0);
   memcpy(roi_keep, roi_qp, ROI_TEST_QP_MAX);
   CHECK(memcmp(roi_qp, roi_keep, ROI_TEST_QP_MAX) == 0);
   memset(roi_base, 0, sizeof(roi_base));
   memset(roi_qp, 0, sizeof(roi_qp));
   memset(roi_map, 0, sizeof(roi_map));

   /* 三个指针各一例。Err 的字段名是 "map"、"base"、"qp"。 */
   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, NULL, 8160u, 0u,
                         roi_base, ROI_TEST_BASE_MAX, roi_qp, ROI_TEST_QP_MAX,
                         &Err);
   check_reject(Code, VENC_ROI_REJ_POINTER, "pointer map");
   CHECK(strcmp(Err.Field, "map") == 0);

   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map, 8160u, 0u,
                         NULL, ROI_TEST_BASE_MAX, roi_qp, ROI_TEST_QP_MAX, &Err);
   check_reject(Code, VENC_ROI_REJ_POINTER, "pointer base");
   CHECK(strcmp(Err.Field, "base") == 0);

   Code = venc_roi_build(VENC_ROI_CODEC_H264, 1920u, 1080u, roi_map, 8160u, 0u,
                         roi_base, ROI_TEST_BASE_MAX, NULL, ROI_TEST_QP_MAX,
                         &Err);
   check_reject(Code, VENC_ROI_REJ_POINTER, "pointer qp");
   CHECK(strcmp(Err.Field, "qp") == 0);

   /* 原因码的短名。 */
   CHECK(strcmp(venc_roi_reason_name(VENC_ROI_OK), "OK") == 0);
   CHECK(strcmp(venc_roi_reason_name(VENC_ROI_REJ_ADJUST), "ADJUST") == 0);
   CHECK(strcmp(venc_roi_reason_name(999u), "?") == 0);
}

int
main (void)
{
   test_sizes();
   test_h264_zero();
   test_h264_one_negative();
   test_h264_one_positive_padded();
   test_h264_absolute_all();
   test_h264_absolute_zero();
   test_hevc_uniform();
   test_hevc_corner_negative();
   test_hevc_position();
   test_hevc_last_row_clamped();
   test_rejects();

   if (failures != 0) {
      printf("venc_roi: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_roi: all passed\n");
   return 0;
}
