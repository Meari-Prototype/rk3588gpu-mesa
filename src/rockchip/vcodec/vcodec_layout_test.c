/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲布局（vcodec_layout.c）的主机单测。
 *
 * 核对四组数：输出表面的行距、对齐高度、亮度与色度的大小和偏移；每帧 colmv；
 * 行缓冲十类的寄存器号、块内偏移与大小；私有表的四段偏移与总大小。尺寸取探针
 * 与探针向量用到的 64×64、176×144、320×240、1920×1080（裁剪到 1088）与
 * 4096×2304，另测 SPS 格 12 位宏块数的上限与超上限一档。期望值按 MPP 的算法
 * 手算，算式写在 common/testing.md。
 * 文档：VID-REG-COM
 */

#include <stdio.h>
#include <string.h>

#include "vcodec_layout.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 算一份布局并检查成功。 */
static VCODEC_LAYOUT
layout_ok (uint32_t Width, uint32_t Height, uint32_t Stride,
           uint32_t FrameMbsOnly, uint32_t StreamLength)
{
   VCODEC_LAYOUT       L;
   VCODEC_LAYOUT_ERROR E;

   memset(&L, 0, sizeof(L));
   CHECK(vcodec_layout(Width, Height, Stride, FrameMbsOnly, StreamLength,
                       &L, &E) == VCODEC_LAYOUT_OK,
         "%ux%u stride %u: rejected with %s (field %s, value %u)",
         Width, Height, Stride, vcodec_layout_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_LAYOUT_OK, "out code %u", E.Code);
   return L;
}

/* 检查输出表面的六个数。 */
static void
check_surface (const char *Name, const VCODEC_LAYOUT *L, uint32_t Stride,
               uint32_t StrideUnits, uint32_t Height, uint32_t YSizeUnits,
               uint64_t YSize, uint64_t ChromaSize)
{
   CHECK(L->Surface.Stride == Stride, "%s: stride %u", Name,
         L->Surface.Stride);
   CHECK(L->Surface.StrideUnits == StrideUnits, "%s: stride units %u", Name,
         L->Surface.StrideUnits);
   CHECK(L->Surface.Height == Height, "%s: height %u", Name,
         L->Surface.Height);
   CHECK(L->Surface.YSizeUnits == YSizeUnits, "%s: y size units %u", Name,
         L->Surface.YSizeUnits);
   CHECK(L->Surface.YSize == YSize, "%s: y size %llu", Name,
         (unsigned long long)L->Surface.YSize);
   CHECK(L->Surface.ChromaOffset == YSize, "%s: chroma offset %llu", Name,
         (unsigned long long)L->Surface.ChromaOffset);
   CHECK(L->Surface.ChromaSize == ChromaSize, "%s: chroma size %llu", Name,
         (unsigned long long)L->Surface.ChromaSize);
   CHECK(L->Surface.Size == YSize + ChromaSize, "%s: surface size %llu", Name,
         (unsigned long long)L->Surface.Size);
}

static void
test_surface (void)
{
   VCODEC_LAYOUT L;

   L = layout_ok(64u, 64u, 64u, 1u, 0u);
   check_surface("64x64", &L, 64u, 4u, 64u, 256u, 4096u, 2048u);

   L = layout_ok(176u, 144u, 192u, 1u, 0u);
   check_surface("176x144", &L, 192u, 12u, 144u, 1728u, 27648u, 13824u);

   L = layout_ok(320u, 240u, 320u, 1u, 0u);
   check_surface("320x240", &L, 320u, 20u, 240u, 4800u, 76800u, 38400u);

   L = layout_ok(1920u, 1080u, 1920u, 1u, 0u);
   check_surface("1920x1080", &L, 1920u, 120u, 1088u, 130560u, 2088960u,
                 1044480u);

   L = layout_ok(4096u, 2304u, 4096u, 1u, 0u);
   check_surface("4096x2304", &L, 4096u, 256u, 2304u, 589824u, 9437184u,
                 4718592u);
}

static void
test_private (void)
{
   VCODEC_LAYOUT L = layout_ok(176u, 144u, 192u, 1u, 0u);

   CHECK(L.Priv.CabacOffset == 0u, "cabac offset %u", L.Priv.CabacOffset);
   CHECK(L.Priv.CabacSize == 3840u, "cabac size %u", L.Priv.CabacSize);
   CHECK(L.Priv.ErrorOffset == 4096u, "error offset %u", L.Priv.ErrorOffset);
   CHECK(L.Priv.ErrorSize == 0u, "error size %u", L.Priv.ErrorSize);
   CHECK(L.Priv.SpsPpsOffset == 4096u, "spspps offset %u",
         L.Priv.SpsPpsOffset);
   CHECK(L.Priv.SpsPpsSize == 12416u, "spspps size %u", L.Priv.SpsPpsSize);
   CHECK(L.Priv.RpsOffset == 20480u, "rps offset %u", L.Priv.RpsOffset);
   CHECK(L.Priv.RpsSize == 384u, "rps size %u", L.Priv.RpsSize);
   CHECK(L.Priv.ScalingOffset == 24576u, "scaling offset %u",
         L.Priv.ScalingOffset);
   CHECK(L.Priv.ScalingSize == 352u, "scaling size %u", L.Priv.ScalingSize);
   CHECK(L.Priv.Size == 28672u, "priv size %u", L.Priv.Size);

   /* 每段按 4 KiB 对齐。 */
   CHECK(L.Priv.CabacOffset % 4096u == 0u, "cabac not aligned");
   CHECK(L.Priv.ErrorOffset % 4096u == 0u, "error not aligned");
   CHECK(L.Priv.SpsPpsOffset % 4096u == 0u, "spspps not aligned");
   CHECK(L.Priv.RpsOffset % 4096u == 0u, "rps not aligned");
   CHECK(L.Priv.ScalingOffset % 4096u == 0u, "scaling not aligned");
}

/* 检查一块行缓冲：十类的寄存器号、偏移、大小与总大小。 */
static void
check_rcb (const char *Name, const VCODEC_LAYOUT *L, const uint32_t *Reg,
           const uint32_t *Offset, const uint32_t *Size, uint64_t Total)
{
   uint32_t i;

   for (i = 0u; i < VCODEC_RCB_COUNT; i++) {
      CHECK(L->Rcb[i].Reg == Reg[i], "%s: class %u reg %u, expected %u", Name,
            i, L->Rcb[i].Reg, Reg[i]);
      CHECK(L->Rcb[i].Offset == Offset[i],
            "%s: class %u offset %u, expected %u", Name, i, L->Rcb[i].Offset,
            Offset[i]);
      CHECK(L->Rcb[i].Size == Size[i], "%s: class %u size %u, expected %u",
            Name, i, L->Rcb[i].Size, Size[i]);
      CHECK(L->Rcb[i].Size % 64u == 0u, "%s: class %u size %u not 64-aligned",
            Name, i, L->Rcb[i].Size);
   }
   CHECK(L->RcbSize == Total, "%s: total %llu, expected %llu", Name,
         (unsigned long long)L->RcbSize, (unsigned long long)Total);
}

static void
test_rcb (void)
{
   static const uint32_t reg[VCODEC_RCB_COUNT] = {
      139u, 133u, 134u, 136u, 137u, 140u, 141u, 135u, 138u, 142u,
   };
   static const uint32_t size_176[VCODEC_RCB_COUNT] = {
      4224u, 1152u, 192u, 576u, 1152u, 1152u, 2112u, 192u, 576u, 12864u,
   };
   static const uint32_t offset_176[VCODEC_RCB_COUNT] = {
      0u, 4224u, 5376u, 5568u, 6144u, 7296u, 8448u, 10560u, 10752u, 11328u,
   };
   static const uint32_t size_1080[VCODEC_RCB_COUNT] = {
      42240u, 11520u, 1920u, 5760u, 11520u, 11520u, 21120u, 1088u, 3264u,
      72896u,
   };
   static const uint32_t offset_1080[VCODEC_RCB_COUNT] = {
      0u, 42240u, 53760u, 55680u, 61440u, 72960u, 84480u, 105600u, 106688u,
      109952u,
   };
   static const uint32_t size_4096[VCODEC_RCB_COUNT] = {
      90112u, 24576u, 4096u, 12288u, 24576u, 24576u, 45056u, 2304u, 6912u,
      154368u,
   };
   static const uint32_t offset_4096[VCODEC_RCB_COUNT] = {
      0u, 90112u, 114688u, 118784u, 131072u, 155648u, 180224u, 225280u,
      227584u, 234496u,
   };
   VCODEC_LAYOUT L;

   L = layout_ok(176u, 144u, 192u, 1u, 0u);
   check_rcb("176x144", &L, reg, offset_176, size_176, 24192u);

   L = layout_ok(1920u, 1080u, 1920u, 1u, 0u);
   check_rcb("1920x1080", &L, reg, offset_1080, size_1080, 182848u);

   L = layout_ok(4096u, 2304u, 4096u, 1u, 0u);
   check_rcb("4096x2304", &L, reg, offset_4096, size_4096, 388864u);
}

/* 检查 colmv 的大小与 128 字节对齐。 */
static void
check_colmv (const char *Name, const VCODEC_LAYOUT *L, uint64_t Size)
{
   CHECK(L->ColmvSize == Size, "%s: colmv %llu, expected %llu", Name,
         (unsigned long long)L->ColmvSize, (unsigned long long)Size);
   CHECK(L->ColmvSize % 128u == 0u, "%s: colmv %llu not 128-aligned", Name,
         (unsigned long long)L->ColmvSize);
}

static void
test_colmv (void)
{
   VCODEC_LAYOUT L;

   L = layout_ok(64u, 64u, 64u, 1u, 0u);
   check_colmv("64x64 frame", &L, 4224u);

   L = layout_ok(176u, 144u, 192u, 1u, 0u);
   check_colmv("176x144 frame", &L, 37120u);

   L = layout_ok(320u, 240u, 320u, 1u, 0u);
   check_colmv("320x240 frame", &L, 82176u);

   L = layout_ok(1920u, 1080u, 1920u, 1u, 0u);
   check_colmv("1920x1080 frame", &L, 2091136u);

   L = layout_ok(4096u, 2304u, 4096u, 1u, 0u);
   check_colmv("4096x2304 frame", &L, 9446400u);

   /*
    * 场或 MBAFF：按 MPP 的 vdpu34x_h264d_setup_colmv_buf 手算。MPP 的高度是
    * pic_height_in_map_units × 16（场高），宽与场高各按 64 对齐，块数 =
    * 宽 / 4 × 场高 / 4，每块 16 字节，按 128 对齐后乘 2。本库入参是帧高，场高
    * 取帧的宏块行数折半（奇数向上取整）再乘 16：
    *   64×64：4 行 → 场高 32 → 64；16 × 16 × 16 = 4096，乘 2 为 8192。
    *   176×144：9 行 → 5 行 80 → 128；48 × 32 × 16 = 24576，乘 2 为 49152。
    *   1920×1080（1080i）：68 行 → 34 行 544 → 576；480 × 144 × 16 = 1105920，
    *   乘 2 为 2211840。
    *   4096×2304：144 行 → 72 行 1152；1024 × 288 × 16 = 4718592，乘 2 为 9437184。
    */
   L = layout_ok(64u, 64u, 64u, 0u, 0u);
   check_colmv("64x64 field", &L, 8192u);

   L = layout_ok(176u, 144u, 192u, 0u, 0u);
   check_colmv("176x144 field", &L, 49152u);

   L = layout_ok(1920u, 1080u, 1920u, 0u, 0u);
   check_colmv("1920x1080 field", &L, 2211840u);

   L = layout_ok(4096u, 2304u, 4096u, 0u, 0u);
   check_colmv("4096x2304 field", &L, 9437184u);

   /* 宏块对齐的帧高 1088 与 1080 结果相同。 */
   CHECK(vcodec_layout_colmv_size(1920u, 1088u, 16u, 0u) == 2211840u,
         "1920x1088 field colmv %llu",
         (unsigned long long)vcodec_layout_colmv_size(1920u, 1088u, 16u, 0u));
}

/*
 * MBAFF 与场共用同一份行缓冲布局：MPP 的基础系数已按两行取大，不需要另算。
 * 这里同时核对基础系数计算出的两类不小于 MPP 在 MBAFF 时的细化值：
 * DBLK_ROW 是 width × 98 位，STRMD_ROW 只在 width 大于 4096 时有值，为
 * (width + 15) / 16 × 154 × 2 位。两处按 64 字节向上对齐。
 */
static void
test_mbaff (void)
{
   static const uint32_t sizes[2] = { 176u, 8192u };
   VCODEC_LAYOUT L;
   uint32_t      i;

   for (i = 0u; i < 2u; i++) {
      uint64_t Width64 = (uint64_t)((sizes[i] + 63u) / 64u * 64u);
      uint64_t Dblk = (Width64 * 98u + 7u) / 8u;
      uint64_t Strmd = (Width64 > 4096u) ?
         (((Width64 + 15u) / 16u * 154u * 2u + 7u) / 8u) : 0u;
      uint32_t Height = (sizes[i] == 176u) ? 144u : 2304u;

      L = layout_ok(sizes[i], Height, sizes[i] == 176u ? 192u : 8192u, 0u, 0u);

      CHECK(L.Rcb[VCODEC_RCB_DBLK_ROW].Size >=
            (uint32_t)((Dblk + 63u) / 64u * 64u),
            "mbaff %u: dblk %u, MPP %llu", sizes[i],
            L.Rcb[VCODEC_RCB_DBLK_ROW].Size,
            (unsigned long long)((Dblk + 63u) / 64u * 64u));
      CHECK(L.Rcb[VCODEC_RCB_STRMD_ROW].Size >=
            (uint32_t)((Strmd + 63u) / 64u * 64u),
            "mbaff %u: strmd %u, MPP %llu", sizes[i],
            L.Rcb[VCODEC_RCB_STRMD_ROW].Size,
            (unsigned long long)((Strmd + 63u) / 64u * 64u));
   }

   /* 176×144 的 MBAFF：行缓冲与帧编码相同，colmv 是 176×144 场的 49152。 */
   L = layout_ok(176u, 144u, 192u, 0u, 0u);
   CHECK(L.RcbSize == 24192u, "mbaff rcb %llu",
         (unsigned long long)L.RcbSize);
   check_colmv("176x144 mbaff", &L, 49152u);
}

static void
test_stream (void)
{
   CHECK(vcodec_layout_stream_size(0u) == 0u, "0");
   CHECK(vcodec_layout_stream_size(1u) == 16u, "1");
   CHECK(vcodec_layout_stream_size(15u) == 16u, "15");
   CHECK(vcodec_layout_stream_size(16u) == 16u, "16");
   CHECK(vcodec_layout_stream_size(17u) == 32u, "17");
   CHECK(vcodec_layout_stream_size(31u) == 32u, "31");
   CHECK(vcodec_layout_stream_size(100u) == 112u, "100");

   {
      VCODEC_LAYOUT L = layout_ok(176u, 144u, 192u, 1u, 100u);

      CHECK(L.StreamSize == 112u, "layout stream %llu",
            (unsigned long long)L.StreamSize);
   }
}

/* 检查一个拒绝：返回码、字段名与取值。 */
static void
check_reject (const char *Name, uint32_t Width, uint32_t Height,
              uint32_t Stride, uint32_t Code, const char *Field,
              uint32_t Value)
{
   VCODEC_LAYOUT       L;
   VCODEC_LAYOUT_ERROR E;
   uint32_t            Got;

   memset(&L, 0, sizeof(L));
   memset(&E, 0, sizeof(E));
   Got = vcodec_layout(Width, Height, Stride, 1u, 0u, &L, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_layout_reason_name(Got), Code,
         vcodec_layout_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)", Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

static void
test_reject (void)
{
   check_reject("width 63", 63u, 64u, 64u, VCODEC_LAYOUT_REJ_SIZE_MIN,
                "width", 63u);
   check_reject("height 63", 64u, 63u, 64u, VCODEC_LAYOUT_REJ_SIZE_MIN,
                "height", 63u);
   check_reject("width 4096 MBs", 65536u, 64u, 65600u,
                VCODEC_LAYOUT_REJ_SIZE_MAX, "width", 65536u);
   check_reject("height 4096 MBs", 64u, 65536u, 64u,
                VCODEC_LAYOUT_REJ_SIZE_MAX, "height", 65536u);
   check_reject("stride 200", 176u, 144u, 200u, VCODEC_LAYOUT_REJ_STRIDE,
                "stride", 200u);
   /* reg018、reg019 的行距字段 16 位：行距 / 16 为 0x10000 时装不下。 */
   check_reject("stride 16x0x10000", 176u, 144u, 16u * 0x10000u,
                VCODEC_LAYOUT_REJ_STRIDE, "stride", 16u * 0x10000u);
}

/* 核对一次 vcodec_layout_surface 的拒绝：返回码、字段名与取值。 */
static void
surface_reject (const char *Name, uint32_t ByteWidth, uint32_t Height,
                uint32_t Stride, uint32_t HeightAligned, uint32_t HeightAlign,
                uint32_t Code, const char *Field, uint32_t Value)
{
   VCODEC_LAYOUT_SURFACE S;
   VCODEC_LAYOUT_ERROR   E;
   uint32_t              Got;

   memset(&E, 0, sizeof(E));
   Got = vcodec_layout_surface(ByteWidth, Height, Stride, HeightAligned,
                               HeightAlign, &S, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_layout_reason_name(Got), Code,
         vcodec_layout_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)", Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

/*
 * 输出表面的公共核对。真实输入取 H.264 向量数据（vcodec_h264_vectors_data.h，
 * 由开发板上解码过的码流生成）的输出表面：176×144 行距 192、对齐高度 144；
 * 1920×1080（编码高 1088）行距 1920、对齐高度 1088；320×240 行距 320、对齐
 * 高度 240。另按 D3D11 建解码器时的暂定行距 align(宽, 16) 核对 vcodec_layout
 * 照收：720×480 的行距 720 小于 align(720, 64) = 768，vcodec_layout 不核对
 * "不小于"，由入口用实际输出表面核对。
 */
static void
test_surface_common (void)
{
   VCODEC_LAYOUT_SURFACE S;
   VCODEC_LAYOUT_ERROR   E;
   VCODEC_LAYOUT         L;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_layout_surface(176u, 144u, 192u, 144u, 16u, &S, &E) ==
         VCODEC_LAYOUT_OK, "176x144: rejected %s", E.Field ? E.Field : "?");
   CHECK(S.Stride == 192u && S.StrideUnits == 12u && S.Height == 144u,
         "176x144: stride %u units %u height %u", S.Stride, S.StrideUnits,
         S.Height);
   CHECK(S.YSizeUnits == 1728u && S.YSize == 27648u &&
         S.ChromaOffset == 27648u && S.ChromaSize == 13824u &&
         S.Size == 41472u, "176x144: ysize units %u", S.YSizeUnits);

   CHECK(vcodec_layout_surface(1920u, 1088u, 1920u, 1088u, 16u, &S, &E) ==
         VCODEC_LAYOUT_OK, "1920x1088: rejected %s", E.Field ? E.Field : "?");
   CHECK(S.StrideUnits == 120u && S.YSizeUnits == 130560u,
         "1920x1088: units %u ysize units %u", S.StrideUnits, S.YSizeUnits);

   CHECK(vcodec_layout_surface(320u, 240u, 320u, 240u, 16u, &S, &E) ==
         VCODEC_LAYOUT_OK, "320x240: rejected %s", E.Field ? E.Field : "?");

   /* 对齐步长：HEVC 为 8，VP9 为 64。 */
   CHECK(vcodec_layout_surface(320u, 240u, 320u, 240u, 8u, &S, &E) ==
         VCODEC_LAYOUT_OK, "320x240 align 8: rejected");
   CHECK(vcodec_layout_surface(320u, 240u, 320u, 256u, 64u, &S, &E) ==
         VCODEC_LAYOUT_OK, "320x240 align 64: rejected");

   L = layout_ok(720u, 480u, 720u, 1u, 0u);
   CHECK(L.Surface.Stride == 720u && L.Surface.Height == 480u,
         "720x480 provisional stride %u height %u", L.Surface.Stride,
         L.Surface.Height);

   /* 逐条拒绝。 */
   surface_reject("stride 200", 176u, 144u, 200u, 144u, 16u,
                  VCODEC_LAYOUT_REJ_STRIDE, "stride", 200u);
   surface_reject("stride 16x0x10000", 176u, 144u, 16u * 0x10000u, 144u, 16u,
                  VCODEC_LAYOUT_REJ_STRIDE, "stride", 16u * 0x10000u);
   surface_reject("stride 176 < 192", 176u, 144u, 176u, 144u, 16u,
                  VCODEC_LAYOUT_REJ_STRIDE_SMALL, "stride", 176u);
   surface_reject("stride 0", 176u, 144u, 0u, 144u, 16u,
                  VCODEC_LAYOUT_REJ_STRIDE_SMALL, "stride", 0u);
   surface_reject("height 136 not 16", 176u, 144u, 192u, 136u, 16u,
                  VCODEC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 136u);
   surface_reject("height 128 < 144", 176u, 144u, 192u, 128u, 16u,
                  VCODEC_LAYOUT_REJ_HEIGHT_SMALL, "aligned_height", 128u);
   surface_reject("height 1080 < 1088", 1920u, 1088u, 1920u, 1080u, 8u,
                  VCODEC_LAYOUT_REJ_HEIGHT_SMALL, "aligned_height", 1080u);
   surface_reject("height align 0", 176u, 144u, 192u, 144u, 0u,
                  VCODEC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 144u);
   /* 行距 16 × 0xFFFF、对齐高度 4352：亮度平面 / 16 = 0xFFFF × 4352，
    * 不小于 2^28，reg020 的 28 位字段装不下。 */
   surface_reject("ysize 2^28", 8192u, 4352u, 16u * 0xFFFFu, 4352u, 64u,
                  VCODEC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 4352u);
}

static void
test_max_boundary (void)
{
   VCODEC_LAYOUT L = layout_ok(65520u, 65520u, 65520u, 1u, 0u);

   CHECK(L.Surface.StrideUnits == 4095u, "max stride units %u",
         L.Surface.StrideUnits);
   CHECK(L.Surface.Height == 65520u, "max height %u", L.Surface.Height);
   CHECK(L.Surface.YSize == 4292870400ull, "max y size %llu",
         (unsigned long long)L.Surface.YSize);
   CHECK(L.Surface.YSizeUnits == 268304400u, "max y size units %u",
         L.Surface.YSizeUnits);
   CHECK(L.Surface.ChromaOffset == 4292870400ull, "max chroma offset %llu",
         (unsigned long long)L.Surface.ChromaOffset);
   CHECK(L.Surface.ChromaSize == 2146435200ull, "max chroma size %llu",
         (unsigned long long)L.Surface.ChromaSize);
   CHECK(L.Surface.Size == 6439305600ull, "max surface size %llu",
         (unsigned long long)L.Surface.Size);
   check_colmv("65520x65520 frame", &L, 4299161600ull);
   CHECK(L.RcbSize == 8257536ull, "max rcb size %llu",
         (unsigned long long)L.RcbSize);

   /* 宽 65521 像素要 4096 个宏块，超过 12 位。 */
   check_reject("width 65521", 65521u, 64u, 65600u,
                VCODEC_LAYOUT_REJ_SIZE_MAX, "width", 65521u);
}

static void
test_names (void)
{
   CHECK(vcodec_layout_reason_name(VCODEC_LAYOUT_OK)[0] == 'O',
         "OK name");
   CHECK(vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_SIZE_MIN)[0] == 'S',
         "SIZE_MIN name");
   CHECK(vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_STRIDE)[0] == 'S' &&
         vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_STRIDE)[1] == 'T',
         "STRIDE name");
   CHECK(strcmp(vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_STRIDE_SMALL),
                "STRIDE_SMALL") == 0, "STRIDE_SMALL name");
   CHECK(strcmp(vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_HEIGHT_ALIGN),
                "HEIGHT_ALIGN") == 0, "HEIGHT_ALIGN name");
   CHECK(strcmp(vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_HEIGHT_SMALL),
                "HEIGHT_SMALL") == 0, "HEIGHT_SMALL name");
   CHECK(vcodec_layout_reason_name(VCODEC_LAYOUT_REJ_TOTAL)[0] == '?',
         "unknown name");
}

int
main (void)
{
   test_surface();
   test_private();
   test_rcb();
   test_colmv();
   test_mbaff();
   test_stream();
   test_reject();
   test_surface_common();
   test_max_boundary();
   test_names();

   if (failures) {
      printf("vcodec_layout: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_layout: all passed\n");
   return 0;
}
