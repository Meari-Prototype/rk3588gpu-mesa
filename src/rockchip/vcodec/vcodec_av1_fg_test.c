/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * AV1 胶片颗粒段的主机单测，覆盖规范 7.18.3.2～7.18.3.5：随机数（7.18.3.2）、
 * 高斯序列与颗粒块（7.18.3.3 的白噪声、自回归滤波、裁剪）、scaling LUT
 * （7.18.3.4）、缓冲打包与颗粒寄存器（7.18.3.5），以及 apply_grain 为 0 时不写
 * 缓冲、点数超过数组上限时拒绝。
 *
 * 期望值按规范的算式手算，算式写在每个用例的注释里。种子为 0 的用例里随机数
 * 寄存器恒为 0，白噪声是高斯序列的第 0 项 56，因此整块的值可以逐项算出；其余
 * 用例取一个固定的种子，注释里写出寄存器、序列下标与取值的换算。
 * 文档：VID-REG-AV1
 */

#include <stdio.h>
#include <string.h>

#include "vcodec_av1.h"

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

/* 一份 8 位、颗粒参数全开的帧：各用例只改自己关心的字段。系数存的是加 128 的
 * 值，全 0 的系数是 128。 */
static void
make_fg_pp (DXVA_PicParams_AV1 *Pp)
{
   memset(Pp, 0, sizeof(*Pp));
   Pp->bitdepth = 8;
   Pp->film_grain.apply_grain = 1;
   Pp->film_grain.num_y_points = 1;
   Pp->film_grain.num_cb_points = 1;
   Pp->film_grain.num_cr_points = 1;
   memset(Pp->film_grain.ar_coeffs_y, 128, sizeof(Pp->film_grain.ar_coeffs_y));
   memset(Pp->film_grain.ar_coeffs_cb, 128,
          sizeof(Pp->film_grain.ar_coeffs_cb));
   memset(Pp->film_grain.ar_coeffs_cr, 128,
          sizeof(Pp->film_grain.ar_coeffs_cr));
}

/* 高斯序列：抽查各项与规范附加表相同，全部 2048 项落在 -2048～2047 且是 4 的
 * 倍数；越界返回 0。 */
static void
test_fg_gaussian (void)
{
   uint32_t I;

   CHECK(vcodec_av1_fg_gaussian(0) == 56, "gauss 0 = %d",
         vcodec_av1_fg_gaussian(0));
   CHECK(vcodec_av1_fg_gaussian(1) == 568, "gauss 1");
   CHECK(vcodec_av1_fg_gaussian(2) == -180, "gauss 2");
   CHECK(vcodec_av1_fg_gaussian(256) == -484, "gauss 256");
   CHECK(vcodec_av1_fg_gaussian(512) == -356, "gauss 512");
   CHECK(vcodec_av1_fg_gaussian(874) == -68, "gauss 874");
   CHECK(vcodec_av1_fg_gaussian(1024) == -8, "gauss 1024");
   CHECK(vcodec_av1_fg_gaussian(1096) == -468, "gauss 1096");
   CHECK(vcodec_av1_fg_gaussian(1319) == 588, "gauss 1319");
   CHECK(vcodec_av1_fg_gaussian(1748) == -344, "gauss 1748");
   CHECK(vcodec_av1_fg_gaussian(2047) == -484, "gauss 2047");
   CHECK(vcodec_av1_fg_gaussian(2048) == 0, "gauss 2048");
   CHECK(vcodec_av1_fg_gaussian(0xFFFFFFFFu) == 0, "gauss huge");

   for (I = 0u; I < VCODEC_AV1_FG_GAUSSIAN_NUM; I++) {
      int32_t V = vcodec_av1_fg_gaussian(I);

      CHECK(V >= -2048 && V <= 2047, "gauss range %u = %d", I, V);
      CHECK((V % 4) == 0, "gauss step %u = %d", I, V);
   }
}

/*
 * 随机数：寄存器 0x0001 推进一次是 0x8000，取 11 位得 1024；再推进是 0x4000、
 * 0x2000、0x1000，得 512、256、128。寄存器 0 恒为 0。0x1234 的前四项是
 * 0x891a、0x448d、0x2246、0x9123，得 1096、548、274、1161。
 */
static void
test_fg_random (void)
{
   uint16_t R;

   R = 0x0001u;
   CHECK(vcodec_av1_fg_random(&R, 11u) == 1024u, "random 1a");
   CHECK(R == 0x8000u, "random 1 reg %04x", R);
   CHECK(vcodec_av1_fg_random(&R, 11u) == 512u, "random 1b");
   CHECK(vcodec_av1_fg_random(&R, 11u) == 256u, "random 1c");
   CHECK(vcodec_av1_fg_random(&R, 11u) == 128u, "random 1d");
   CHECK(R == 0x1000u, "random 1 reg %04x", R);

   R = 0x1234u;
   CHECK(vcodec_av1_fg_random(&R, 11u) == 1096u, "random 1234 a");
   CHECK(vcodec_av1_fg_random(&R, 11u) == 548u, "random 1234 b");
   CHECK(vcodec_av1_fg_random(&R, 11u) == 274u, "random 1234 c");
   CHECK(vcodec_av1_fg_random(&R, 11u) == 1161u, "random 1234 d");

   /* 色度的两个种子：0xb524 的第一项是 1748，0x49d8 的第一项是 1319。 */
   R = VCODEC_AV1_FG_SEED_CB;
   CHECK(vcodec_av1_fg_random(&R, 11u) == 1748u, "random cb");
   R = VCODEC_AV1_FG_SEED_CR;
   CHECK(vcodec_av1_fg_random(&R, 11u) == 1319u, "random cr");

   /* 寄存器 0 恒为 0。 */
   R = 0u;
   CHECK(vcodec_av1_fg_random(&R, 11u) == 0u && R == 0u, "random zero");

   /* 16 位返回整个寄存器；0 与 17 位越界，返回 0 且寄存器不动。 */
   R = 0x1234u;
   CHECK(vcodec_av1_fg_random(&R, 16u) == 0x891au, "random 16");
   R = 0x1234u;
   CHECK(vcodec_av1_fg_random(&R, 0u) == 0u && R == 0x1234u, "random bits 0");
   CHECK(vcodec_av1_fg_random(&R, 17u) == 0u && R == 0x1234u, "random bits 17");
   CHECK(vcodec_av1_fg_random(NULL, 11u) == 0u, "random null");
}

/*
 * 不生成噪声的两类：num_y_points 为 0 时亮度块全 0；num_cb_points 与
 * num_cr_points 为 0 且不从亮度缩放时色度块全 0。种子非 0，证明随机数没有参与。
 */
static void
test_fg_unused (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.grain_seed = 0x1234u;
   Pp.film_grain.num_y_points = 0;
   Pp.film_grain.num_cb_points = 0;
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.chroma_scaling_from_luma = 0;
   Pp.film_grain.ar_coeff_lag = 1;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "unused ok");
   for (Y = 0u; Y < VCODEC_AV1_FG_LUMA_SIZE; Y++) {
      for (X = 0u; X < VCODEC_AV1_FG_LUMA_SIZE; X++)
         CHECK(Out.Luma[Y][X] == 0, "unused luma %u %u", Y, X);
   }
   for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         CHECK(Out.Cb[Y][X] == 0, "unused cb %u %u", Y, X);
         CHECK(Out.Cr[Y][X] == 0, "unused cr %u %u", Y, X);
      }
   }

   /* 亮度有噪声、色度没有：色度两块仍全 0。 */
   Pp.film_grain.num_y_points = 1;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "unused chroma ok");
   for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         CHECK(Out.Cb[Y][X] == 0, "noise cb %u %u", Y, X);
         CHECK(Out.Cr[Y][X] == 0, "noise cr %u %u", Y, X);
      }
   }
}

/*
 * 亮度斜坡：种子 0、lag 1、只有左邻的系数 64（ar_coeffs_y[3] = 192）。白噪声
 * 全是 Round2(56, 4) = 4，滤波是 L[y][x] = 4 + L[y][x-1]，从 x = 2 的 4 起每列
 * 加 4，到第 33 列得 128 被裁剪成 127。裁剪后的块从 (9, 9) 取 64 × 64，所以
 * 输出的第 X 列是 4 × (X + 8)，X 到 23 为止；X 从 24 起是 127。每一行相同。
 */
static void
test_fg_luma_ramp (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_y[3] = 192;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK, "ramp ok");

   for (Y = 0u; Y < VCODEC_AV1_FG_LUMA_SIZE; Y++) {
      for (X = 0u; X < 24u; X++) {
         CHECK(Out.Luma[Y][X] == (int16_t)(4 * (X + 8u)),
               "ramp luma %u %u = %d", Y, X, Out.Luma[Y][X]);
      }
      for (X = 24u; X < VCODEC_AV1_FG_LUMA_SIZE; X++) {
         CHECK(Out.Luma[Y][X] == 127, "ramp clip %u %u = %d", Y, X,
               Out.Luma[Y][X]);
      }
   }
}

/*
 * 负向裁剪：种子 0、lag 1、左邻的系数 -128（ar_coeffs_y[3] = 0）。滤波是
 * L[y][x] = 4 - 2 × L[y][x-1]，从 4 起依次是 -4、12、-20、44、-84、172→127、
 * -250→-128，之后在 127 与 -128 之间交替。输出从整块的第 9 列起，第 0 列是
 * -128、第 1 列是 127，交替到末尾。
 */
static void
test_fg_luma_clip_low (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_y[3] = 0;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "clip low ok");

   for (Y = 0u; Y < VCODEC_AV1_FG_LUMA_SIZE; Y++) {
      for (X = 0u; X < VCODEC_AV1_FG_LUMA_SIZE; X++) {
         int16_t Want = ((X & 1u) == 0u) ? -128 : 127;

         CHECK(Out.Luma[Y][X] == Want, "clip low %u %u = %d", Y, X,
               Out.Luma[Y][X]);
      }
   }
}

/*
 * 滤波取哪些邻点：只留 (-lag, -lag) 一个系数 64，块里是一条对角线斜坡，
 * L[y][x] = 4 + L[y-lag][x-lag]，从边上的 4 起每 lag 步加 4。输出从 (9, 9)
 * 起，所以第 k 步的值是 4 + 4 × k：lag 2 时 (9, 9) 是 20、(12, 12) 是 24、
 * (15, 15) 是 32；lag 3 时 (9, 9) 是 16、(12, 12) 是 20、(15, 15) 是 24。
 */
static void
test_fg_luma_diagonal (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;

   make_fg_pp(&Pp);
   Pp.film_grain.ar_coeff_lag = 2;
   Pp.film_grain.ar_coeffs_y[0] = 192;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "diag 2 ok");
   CHECK(Out.Luma[0][0] == 20, "diag 2 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[0][3] == 20, "diag 2 03 = %d", Out.Luma[0][3]);
   CHECK(Out.Luma[3][0] == 20, "diag 2 30 = %d", Out.Luma[3][0]);
   CHECK(Out.Luma[3][3] == 24, "diag 2 33 = %d", Out.Luma[3][3]);
   CHECK(Out.Luma[6][6] == 32, "diag 2 66 = %d", Out.Luma[6][6]);
   CHECK(Out.Luma[63][63] == 127, "diag 2 6363 = %d", Out.Luma[63][63]);

   Pp.film_grain.ar_coeff_lag = 3;
   Pp.film_grain.ar_coeffs_y[0] = 192;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "diag 3 ok");
   CHECK(Out.Luma[0][0] == 16, "diag 3 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[0][3] == 16, "diag 3 03 = %d", Out.Luma[0][3]);
   CHECK(Out.Luma[3][0] == 16, "diag 3 30 = %d", Out.Luma[3][0]);
   CHECK(Out.Luma[3][3] == 20, "diag 3 33 = %d", Out.Luma[3][3]);
   CHECK(Out.Luma[6][6] == 24, "diag 3 66 = %d", Out.Luma[6][6]);
   CHECK(Out.Luma[63][63] == 100, "diag 3 6363 = %d", Out.Luma[63][63]);
}

/*
 * 正向裁剪：种子 0、lag 3、24 个系数全是 127。第一个滤波的样本 (3, 3) 的邻点
 * 全是 4，和是 24 × 127 × 4 = 12192，Round2 右移 6 位是 191，加 4 得 195，裁剪
 * 成 127；此后每个样本的和都是正数，整块都是 127。
 */
static void
test_fg_luma_clip_high (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.ar_coeff_lag = 3;
   memset(Pp.film_grain.ar_coeffs_y, 255, sizeof(Pp.film_grain.ar_coeffs_y));
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "clip high ok");

   for (Y = 0u; Y < VCODEC_AV1_FG_LUMA_SIZE; Y++) {
      for (X = 0u; X < VCODEC_AV1_FG_LUMA_SIZE; X++) {
         CHECK(Out.Luma[Y][X] == 127, "clip high %u %u = %d", Y, X,
               Out.Luma[Y][X]);
      }
   }
}

/*
 * 位深与两个移位量：
 *   - 10 位、种子 0、lag 0：白噪声是 Round2(56, 12 - 10) = 14，颗粒范围
 *     -512～511。
 *   - 10 位、lag 3、系数全 127：第一个样本 14 + Round2(24 × 127 × 14, 6) =
 *     14 + 667 = 681，裁剪成 511。
 *   - grain_scale_shift 为 3：移位量是 12 - 8 + 3 = 7，Round2(56, 7) = 0。
 *   - ar_coeff_shift_minus6 为 3（移位 9）：左邻系数 64 时
 *     Round2(64 × 4, 9) = 1，整块是 4 + 1 = 5。
 */
static void
test_fg_bit_depth (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;

   make_fg_pp(&Pp);
   Pp.bitdepth = 10;
   Pp.film_grain.ar_coeff_lag = 0;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "depth 10 ok");
   CHECK(Out.Luma[0][0] == 14, "depth 10 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[63][63] == 14, "depth 10 6363 = %d", Out.Luma[63][63]);

   Pp.film_grain.ar_coeff_lag = 3;
   memset(Pp.film_grain.ar_coeffs_y, 255, sizeof(Pp.film_grain.ar_coeffs_y));
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "depth 10 clip ok");
   CHECK(Out.Luma[0][0] == 511, "depth 10 clip 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[63][63] == 511, "depth 10 clip 6363 = %d", Out.Luma[63][63]);

   make_fg_pp(&Pp);
   Pp.film_grain.ar_coeff_lag = 0;
   Pp.film_grain.grain_scale_shift = 3;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "gss ok");
   CHECK(Out.Luma[0][0] == 0 && Out.Luma[63][63] == 0, "gss zero");

   make_fg_pp(&Pp);
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_y[3] = 192;
   Pp.film_grain.ar_coeff_shift_minus6 = 3;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "ar shift ok");
   CHECK(Out.Luma[0][0] == 5, "ar shift 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[0][63] == 5, "ar shift 063 = %d", Out.Luma[0][63]);
   CHECK(Out.Luma[63][63] == 5, "ar shift 6363 = %d", Out.Luma[63][63]);

   /* 12 位、种子 0、lag 0：移位量是 12 - 12 = 0，白噪声是 56，颗粒范围
    * -2048～2047。 */
   make_fg_pp(&Pp);
   Pp.bitdepth = 12;
   Pp.film_grain.ar_coeff_lag = 0;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "depth 12 ok");
   CHECK(Out.Luma[0][0] == 56, "depth 12 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[63][63] == 56, "depth 12 6363 = %d", Out.Luma[63][63]);

   /* 12 位、lag 1、左邻系数 -128：从 56 起 56 - 2 × 前一项，整块第 9 列是
    * -4038 裁剪成 -2048、第 10 列是 4152 裁剪成 2047，之后在两者之间交替。
    * 输出从第 9 列起，所以第 0 列是 -2048、第 1 列是 2047。 */
   make_fg_pp(&Pp);
   Pp.bitdepth = 12;
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_y[3] = 0;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "depth 12 clip ok");
   CHECK(Out.Luma[0][0] == -2048, "depth 12 clip 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[0][1] == 2047, "depth 12 clip 01 = %d", Out.Luma[0][1]);
   CHECK(Out.Luma[0][2] == -2048, "depth 12 clip 02 = %d", Out.Luma[0][2]);
}

/*
 * 色度斜坡：grain_seed 为 0xb524 时 Cb 的种子是 0xb524 ^ 0xb524 = 0，白噪声
 * 全是 4；lag 1、只有左邻的系数 64 时 Cb 与亮度同一条斜坡，从 (6, 6) 起输出
 * 第 X 列是 4 × (X + 5)，X 到 26 是 124、X 从 27 起是 127。Cr 不生成，全 0。
 * grain_seed 为 0x49d8 时 Cr 的种子是 0，同一条斜坡，Cb 全 0。
 */
static void
test_fg_chroma_ramp (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.grain_seed = VCODEC_AV1_FG_SEED_CB;
   Pp.film_grain.num_y_points = 0;
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_cb[3] = 192;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "cb ramp ok");
   for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0u; X < 27u; X++) {
         CHECK(Out.Cb[Y][X] == (int16_t)(4 * (X + 5u)), "cb ramp %u %u = %d",
               Y, X, Out.Cb[Y][X]);
      }
      for (X = 27u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         CHECK(Out.Cb[Y][X] == 127, "cb ramp clip %u %u = %d", Y, X,
               Out.Cb[Y][X]);
      }
      for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++)
         CHECK(Out.Cr[Y][X] == 0, "cb ramp cr %u %u", Y, X);
   }

   make_fg_pp(&Pp);
   Pp.film_grain.grain_seed = VCODEC_AV1_FG_SEED_CR;
   Pp.film_grain.num_y_points = 0;
   Pp.film_grain.num_cb_points = 0;
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_cr[3] = 192;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "cr ramp ok");
   for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0u; X < 27u; X++) {
         CHECK(Out.Cr[Y][X] == (int16_t)(4 * (X + 5u)), "cr ramp %u %u = %d",
               Y, X, Out.Cr[Y][X]);
      }
      for (X = 27u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         CHECK(Out.Cr[Y][X] == 127, "cr ramp clip %u %u = %d", Y, X,
               Out.Cr[Y][X]);
      }
      for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++)
         CHECK(Out.Cb[Y][X] == 0, "cr ramp cb %u %u", Y, X);
   }
}

/*
 * chroma_scaling_from_luma 为 1 而 num_cb_points 与 num_cr_points 为 0：规范仍
 * 生成两块色度噪声，种子各与常数异或；本段也生成。种子 0、lag 0、系数全 0（存
 * 128）时色度块就是白噪声，输出从整块的 (6, 6) 起：Cb 的前两项是 Round2(gauss
 * [1543], 4) = -39 与 Round2(gauss[1795], 4) = -9，Cr 是 23 与 32；最后一项 Cb
 * 是 41、Cr 是 1。关闭 chroma_scaling_from_luma 时两块全 0（见 test_fg_unused）。
 */
static void
test_fg_chroma_from_luma (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.grain_seed = 0u;
   Pp.film_grain.num_cb_points = 0;
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.chroma_scaling_from_luma = 1;
   Pp.film_grain.ar_coeff_lag = 0;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "from luma ok");
   CHECK(Out.Cb[0][0] == -39, "from luma cb 00 = %d", Out.Cb[0][0]);
   CHECK(Out.Cb[0][1] == -9, "from luma cb 01 = %d", Out.Cb[0][1]);
   CHECK(Out.Cr[0][0] == 23, "from luma cr 00 = %d", Out.Cr[0][0]);
   CHECK(Out.Cr[0][1] == 32, "from luma cr 01 = %d", Out.Cr[0][1]);
   CHECK(Out.Cb[31][31] == 41, "from luma cb 3131 = %d", Out.Cb[31][31]);
   CHECK(Out.Cr[31][31] == 1, "from luma cr 3131 = %d", Out.Cr[31][31]);

   /* 两块都不是全 0：色度噪声确实生成了。 */
   for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         CHECK(Out.Cb[Y][X] != 0 || Out.Cr[Y][X] != 0,
               "from luma zero %u %u", Y, X);
      }
   }
}

/*
 * 色度的亮度项：亮度是上面那条斜坡，色度只有最后一个系数（lag 1 时是
 * ar_coeffs_cb[4]）。两次调用的差别恰好是亮度项：第 x 列取对应位置 2 × 2 个
 * 亮度样本的平均，再乘系数 8 并右移 6 位。亮度第 x 列是 4 × (x - 1)，平均是
 * 8x - 14，乘 8 右移 6 位得 x - 2；输出第 X 列是整块第 X + 6 列，所以差是
 * X + 4。亮度到第 33 列饱和成 127，平均是 127，乘 8 右移 6 位得 16；输出第 12
 * 列起是 16。两次调用的色度值都不裁剪，所以差就是亮度项。
 */
static void
test_fg_chroma_luma_tap (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Base, Tap;
   uint32_t X, Y;

   make_fg_pp(&Pp);
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_y[3] = 192;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Base, NULL) == VCODEC_AV1_FG_OK,
         "tap base ok");

   Pp.film_grain.ar_coeffs_cb[4] = 136;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Tap, NULL) == VCODEC_AV1_FG_OK,
         "tap ok");

   for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0u; X < 12u; X++) {
         CHECK(Tap.Cb[Y][X] - Base.Cb[Y][X] == (int16_t)(X + 4u),
               "tap diff %u %u = %d", Y, X, Tap.Cb[Y][X] - Base.Cb[Y][X]);
      }
      for (X = 12u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         CHECK(Tap.Cb[Y][X] - Base.Cb[Y][X] == 16, "tap sat %u %u = %d", Y, X,
               Tap.Cb[Y][X] - Base.Cb[Y][X]);
      }
      for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++)
         CHECK(Tap.Cr[Y][X] == Base.Cr[Y][X], "tap cr %u %u", Y, X);
   }
}

/*
 * num_y_points 取上限 14 与越界的 15：种子 0x1234、lag 0，白噪声按 11 位的随机
 * 数取高斯序列。输出从整块的 (9, 9) 起，前四项是整块的第 748～751 个随机数：
 * 寄存器 0x2c64、0x1632、0x0b19、0x058c，下标 355、177、88、44，值是 -628、-84、
 * 248、432，Round2 右移 4 位得 -39、-5、16、27。点数只用来判断是否生成噪声，15
 * 与 14 的结果相同。
 */
static void
test_fg_num_points (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   int16_t First;

   make_fg_pp(&Pp);
   Pp.film_grain.grain_seed = 0x1234u;
   Pp.film_grain.num_y_points = 14;
   Pp.film_grain.ar_coeff_lag = 0;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "points ok");
   CHECK(Out.Luma[0][0] == -39, "points 00 = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[0][1] == -5, "points 01 = %d", Out.Luma[0][1]);
   CHECK(Out.Luma[0][2] == 16, "points 02 = %d", Out.Luma[0][2]);
   CHECK(Out.Luma[0][3] == 27, "points 03 = %d", Out.Luma[0][3]);
   CHECK(Out.Luma[63][63] == -24, "points 6363 = %d", Out.Luma[63][63]);

   First = Out.Luma[0][0];
   Pp.film_grain.num_y_points = 15;
   CHECK(vcodec_av1_fg_blocks(&Pp, &Out, NULL) == VCODEC_AV1_FG_OK,
         "points 15 ok");
   CHECK(Out.Luma[0][0] == First, "points 15 first = %d", Out.Luma[0][0]);
   CHECK(Out.Luma[63][63] == -24, "points 15 6363 = %d", Out.Luma[63][63]);
}

/* 一份可用的解码器级块：只用到颗粒段的偏移。 */
static void
make_fg_dec (VCODEC_AV1_DEC_BLOCK *Dec)
{
   memset(Dec, 0, sizeof(*Dec));
   Dec->FilmGrain.Offset = 32768u;
   Dec->FilmGrain.Size = VCODEC_AV1_FILM_GRAIN_SIZE;
}

/* 从小端缓冲读一个有符号 16 位值。 */
static int16_t
get_s16 (const uint8_t *Src)
{
   int16_t V;

   memcpy(&V, Src, sizeof(V));
   return V;
}

/*
 * scaling LUT（规范 7.18.3.4）：亮度三个点 (10, 20)、(100, 120)、(200, 220)，
 * 首点之前取 20，两段按斜率插值，末点之后取 220。段 0 的斜率是
 * 100 × ((65536 + 45) / 90) = 72800，第 55 项是 20 + ((45 × 72800 + 32768) >> 16)
 * = 70、第 99 项是 119；段 1 的斜率是 100 × ((65536 + 50) / 100) = 65500，第 150
 * 项是 170、第 199 项是 219。Cb 两个点 (0, 40)、(255, 60)，斜率 20 × ((65536 +
 * 127) / 255) = 5140，是 45、第 128 项是 50。Cr 一个点 (128, 90)，整张表
 * 90。chroma_scaling_from_luma 为 1 时 Cb 与 Cr 复制亮度表。
 */
static void
test_fg_scaling_lut (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Out;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);
   Pp.film_grain.ar_coeff_lag = 0;

   Pp.film_grain.num_y_points = 3;
   Pp.film_grain.scaling_points_y[0][0] = 10;
   Pp.film_grain.scaling_points_y[0][1] = 20;
   Pp.film_grain.scaling_points_y[1][0] = 100;
   Pp.film_grain.scaling_points_y[1][1] = 120;
   Pp.film_grain.scaling_points_y[2][0] = 200;
   Pp.film_grain.scaling_points_y[2][1] = 220;
   Pp.film_grain.num_cb_points = 2;
   Pp.film_grain.scaling_points_cb[0][0] = 0;
   Pp.film_grain.scaling_points_cb[0][1] = 40;
   Pp.film_grain.scaling_points_cb[1][0] = 255;
   Pp.film_grain.scaling_points_cb[1][1] = 60;
   Pp.film_grain.num_cr_points = 1;
   Pp.film_grain.scaling_points_cr[0][0] = 128;
   Pp.film_grain.scaling_points_cr[0][1] = 90;

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "lut ok");
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 0u] == 20, "lut y 0 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 0u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 9u] == 20, "lut y 9 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 9u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 10u] == 20, "lut y 10 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 10u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 55u] == 70, "lut y 55 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 55u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 99u] == 119, "lut y 99 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 99u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 100u] == 120, "lut y 100 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 100u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 150u] == 170, "lut y 150 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 150u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 199u] == 219, "lut y 199 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 199u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 200u] == 220, "lut y 200 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 200u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u] == 220, "lut y 255 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 0u] == 40, "lut cb 0 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 0u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 64u] == 45, "lut cb 64 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 64u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 128u] == 50, "lut cb 128 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 128u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 255u] == 60, "lut cb 255 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 255u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 0u] == 90, "lut cr 0 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 0u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 127u] == 90, "lut cr 127 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 127u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 128u] == 90, "lut cr 128 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 128u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 255u] == 90, "lut cr 255 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 255u]);

   /* 从亮度缩放：Cb 与 Cr 的表是亮度表的副本。 */
   Pp.film_grain.num_y_points = 1;
   Pp.film_grain.scaling_points_y[0][0] = 0;
   Pp.film_grain.scaling_points_y[0][1] = 77;
   Pp.film_grain.num_cb_points = 0;
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.chroma_scaling_from_luma = 1;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "lut copy ok");
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 0u] == 77 &&
            Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u] == 77, "lut copy y");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 0u] == 77 &&
            Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 255u] == 77, "lut copy cb");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 0u] == 77 &&
            Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 255u] == 77, "lut copy cr");

   /* 点数为 0：整张表 0。 */
   Pp.film_grain.num_y_points = 0;
   Pp.film_grain.chroma_scaling_from_luma = 0;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "lut empty ok");
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 0u] == 0 &&
            Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u] == 0, "lut empty y");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 128u] == 0, "lut empty cb");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 128u] == 0, "lut empty cr");
}

/*
 * 三个点数的上限：scaling_points_y 有 14 项，scaling_points_cb 与
 * scaling_points_cr 各有 10 项。14 个亮度点、10 个 Cb 点与 10 个 Cr 点可用：
 * 亮度第 i 个点是 (18i, 10i)，末点 (234, 130)，所以第 234～255 项是 130；Cb 的
 * 末点 (225, 45)、Cr 的末点 (225, 54)，第 225～255 项分别是 45 与 54。超过上限
 * 时返回 POINTS，Err.Field 写字段名、Err.Value 写取值，Set 与缓冲不动。
 */
static void
test_fg_point_limits (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Out;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];
   uint8_t Ref[VCODEC_AV1_FILM_GRAIN_SIZE];
   VCODEC_LAYOUT_ERROR E;
   uint32_t I;

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);
   Pp.film_grain.ar_coeff_lag = 0;

   /* 上限：14 个亮度点。 */
   Pp.film_grain.num_y_points = 14;
   for (I = 0u; I < 14u; I++) {
      Pp.film_grain.scaling_points_y[I][0] = (uint8_t)(18u * I);
      Pp.film_grain.scaling_points_y[I][1] = (uint8_t)(10u * I);
   }
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "points max y ok");
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 234u] == 130, "points max y 234 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 234u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u] == 130, "points max y 255 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u]);

   /* 15 与 255 个亮度点：拒绝，缓冲与 Set 不动。 */
   memset(Buf, 0xAA, sizeof(Buf));
   memcpy(Ref, Buf, sizeof(Buf));
   memset(&Set, 0, sizeof(Set));
   Pp.film_grain.num_y_points = 15;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, &E) ==
            VCODEC_AV1_FG_REJ_POINTS, "points y 15 code");
   CHECK(strcmp(E.Field, "num_y_points") == 0, "points y 15 field %s", E.Field);
   CHECK(E.Value == 15u, "points y 15 value %u", E.Value);
   CHECK(memcmp(Buf, Ref, sizeof(Buf)) == 0, "points y 15 buffer");
   CHECK(Set.Value[VDPU981_REG_CDEF_GRAIN >> 2] == 0u, "points y 15 reg");
   CHECK(Out.ApplyGrain == 0u && Out.FilmGrainAddr == 0u, "points y 15 out");

   Pp.film_grain.num_y_points = 255;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, &E) ==
            VCODEC_AV1_FG_REJ_POINTS, "points y 255 code");
   CHECK(strcmp(E.Field, "num_y_points") == 0, "points y 255 field %s", E.Field);
   CHECK(E.Value == 255u, "points y 255 value %u", E.Value);
   CHECK(memcmp(Buf, Ref, sizeof(Buf)) == 0, "points y 255 buffer");

   /* 上限：10 个 Cb 点与 10 个 Cr 点。 */
   Pp.film_grain.num_y_points = 1;
   Pp.film_grain.num_cb_points = 10;
   for (I = 0u; I < 10u; I++) {
      Pp.film_grain.scaling_points_cb[I][0] = (uint8_t)(25u * I);
      Pp.film_grain.scaling_points_cb[I][1] = (uint8_t)(5u * I);
   }
   Pp.film_grain.num_cr_points = 10;
   for (I = 0u; I < 10u; I++) {
      Pp.film_grain.scaling_points_cr[I][0] = (uint8_t)(25u * I);
      Pp.film_grain.scaling_points_cr[I][1] = (uint8_t)(6u * I);
   }
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "points max chroma ok");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 225u] == 45, "points max cb 225 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 225u]);
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 225u] == 54, "points max cr 225 = %u",
         (unsigned)Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 225u]);

   /* 11 个 Cb 点、11 个 Cr 点：拒绝。 */
   Pp.film_grain.num_cb_points = 11;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, &E) ==
            VCODEC_AV1_FG_REJ_POINTS, "points cb 11 code");
   CHECK(strcmp(E.Field, "num_cb_points") == 0, "points cb 11 field %s", E.Field);
   CHECK(E.Value == 11u, "points cb 11 value %u", E.Value);
   Pp.film_grain.num_cb_points = 10;
   Pp.film_grain.num_cr_points = 11;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, &E) ==
            VCODEC_AV1_FG_REJ_POINTS, "points cr 11 code");
   CHECK(strcmp(E.Field, "num_cr_points") == 0, "points cr 11 field %s", E.Field);
   CHECK(E.Value == 11u, "points cr 11 value %u", E.Value);

   CHECK(strcmp(vcodec_av1_fg_reason_name(VCODEC_AV1_FG_REJ_POINTS), "POINTS") ==
            0, "fg reason points");
}

/*
 * 缓冲打包：三张 LUT 各 256 字节，亮度块 64 × 64 个 16 位，色度块 32 行 × 32 列
 * × 2 个 16 位（Cb 与 Cr 交错）。种子 0、lag 0、系数全 0（存 128）时亮度是
 * Round2(56, 4) = 4；色度是白噪声，Cb 的前两项是 -39 与 -9、Cr 是 23 与 32，
 * 最后一项 Cb 是 41、Cr 是 1。13056 之后清 0。
 */
static void
test_fg_pack (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Out;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];
   uint32_t I;

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);
   Pp.film_grain.grain_seed = 0u;
   Pp.film_grain.ar_coeff_lag = 0;
   Pp.film_grain.num_y_points = 1;
   Pp.film_grain.scaling_points_y[0][0] = 0;
   Pp.film_grain.scaling_points_y[0][1] = 32;
   Pp.film_grain.num_cb_points = 1;
   Pp.film_grain.scaling_points_cb[0][0] = 0;
   Pp.film_grain.scaling_points_cb[0][1] = 64;
   Pp.film_grain.num_cr_points = 1;
   Pp.film_grain.scaling_points_cr[0][0] = 0;
   Pp.film_grain.scaling_points_cr[0][1] = 96;

   memset(Buf, 0xAA, sizeof(Buf));
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "pack ok");

   CHECK(Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 0u] == 32 &&
            Buf[VCODEC_AV1_FG_LUT_Y_OFFSET + 255u] == 32, "pack lut y");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 0u] == 64 &&
            Buf[VCODEC_AV1_FG_LUT_CB_OFFSET + 255u] == 64, "pack lut cb");
   CHECK(Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 0u] == 96 &&
            Buf[VCODEC_AV1_FG_LUT_CR_OFFSET + 255u] == 96, "pack lut cr");

   CHECK(get_s16(Buf + VCODEC_AV1_FG_LUMA_OFFSET) == 4, "pack luma 00 = %d",
         get_s16(Buf + VCODEC_AV1_FG_LUMA_OFFSET));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_LUMA_OFFSET + 2u) == 4,
         "pack luma 01 = %d", get_s16(Buf + VCODEC_AV1_FG_LUMA_OFFSET + 2u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_LUMA_OFFSET +
                 (63u * 64u + 63u) * 2u) == 4, "pack luma 6363 = %d",
         get_s16(Buf + VCODEC_AV1_FG_LUMA_OFFSET +
                 (63u * 64u + 63u) * 2u));

   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET) == -39, "pack cb 00 = %d",
         get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 2u) == 23,
         "pack cr 00 = %d", get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 2u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 4u) == -9,
         "pack cb 01 = %d", get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 4u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 6u) == 32,
         "pack cr 01 = %d", get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 6u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 64u * 2u) == -40,
         "pack cb 10 = %d",
         get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 64u * 2u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 64u * 2u + 2u) == 32,
         "pack cr 10 = %d",
         get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET + 64u * 2u + 2u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET +
                 (31u * 64u + 62u) * 2u) == 41, "pack cb 3131 = %d",
         get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET +
                 (31u * 64u + 62u) * 2u));
   CHECK(get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET +
                 (31u * 64u + 62u) * 2u + 2u) == 1, "pack cr 3131 = %d",
         get_s16(Buf + VCODEC_AV1_FG_CHROMA_OFFSET +
                 (31u * 64u + 62u) * 2u + 2u));

   for (I = VCODEC_AV1_FG_DATA_SIZE; I < VCODEC_AV1_FILM_GRAIN_SIZE; I++)
      CHECK(Buf[I] == 0, "pack tail %u = %u", I, (unsigned)Buf[I]);

   CHECK(Out.ApplyGrain == 1u, "pack apply = %u", Out.ApplyGrain);
   CHECK(Out.FilmGrainAddr == 0x10000000u + 32768u, "pack addr = %llx",
         (unsigned long long)Out.FilmGrainAddr);
}

/*
 * 颗粒寄存器：寄存器 7 的 bit7 施加、bit8～10 三个点数标志、bit11 重叠、bit12
 * 裁剪、bit13 从亮度缩放、bit14～29 种子；寄存器 8 的 bit0～3 缩放移位；寄存器
 * 28、29 的色度偏移与两个乘数。种子 0xABCD、移位 2 + 8 = 10、Cb 乘数 200 - 128 =
 * 72、亮度乘数 100 - 128 = -28、偏移 300 - 256 = 44，Cr 是 -78、52、-56。
 * chroma_scaling_from_luma 为 1 时两个色度乘数与两个偏移写 0、两个亮度乘数写
 * 64：硬件照寄存器算 scaling LUT 的下标，0/64/0 才等于平均亮度。开发板回归：
 * Argon test8625 的 8 位关键帧（208 × 77，6 个亮度点）在六项写 0 时输出与"下标
 * 恒为 0"逐字节相同（MD5 bae39fe3…），写 0/64/0 时与参考相同。
 */
static void
test_fg_registers (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Out;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);
   Pp.film_grain.ar_coeff_lag = 0;
   Pp.film_grain.scaling_shift_minus8 = 2;
   Pp.film_grain.num_y_points = 3;
   Pp.film_grain.num_cb_points = 2;
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.overlap_flag = 1;
   Pp.film_grain.clip_to_restricted_range = 1;
   Pp.film_grain.chroma_scaling_from_luma = 0;
   Pp.film_grain.grain_seed = 0xABCDu;
   Pp.film_grain.cb_mult = 200;
   Pp.film_grain.cb_luma_mult = 100;
   Pp.film_grain.cb_offset = 300;
   Pp.film_grain.cr_mult = 50;
   Pp.film_grain.cr_luma_mult = 180;
   Pp.film_grain.cr_offset = 200;

   memset(&Set, 0, sizeof(Set));
   /* 帧头段先写位深（寄存器 8 的 bit4～7），颗粒段只按位或 bit0～3。 */
   Set.Value[VDPU981_REG_DEPTH_Q >> 2] = 0xA0u;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "regs ok");
   CHECK(Set.Value[VDPU981_REG_CDEF_GRAIN >> 2] == 0x2AF35B80u, "regs 7 = %08x",
         Set.Value[VDPU981_REG_CDEF_GRAIN >> 2]);
   CHECK(Set.Value[VDPU981_REG_SCALING >> 2] == 0xAAu, "regs 8 = %08x",
         Set.Value[VDPU981_REG_SCALING >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CB >> 2] == 0x91C82Cu, "regs 28 = %08x",
         Set.Value[VDPU981_REG_GRAIN_CB >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CR >> 2] == 0x16469C8u, "regs 29 = %08x",
         Set.Value[VDPU981_REG_GRAIN_CR >> 2]);

   /* 从亮度缩放：色度乘数与偏移 0、亮度乘数 64（bit9～16，64 << 9 = 0x8000），
    * 码流里的六个色度值不用；bit13 为 1。寄存器 28、29 的高 7 位是帧头段写的
    * V 的量化差值，颗粒段只改低 25 位。 */
   Pp.film_grain.chroma_scaling_from_luma = 1;
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_GRAIN_CB >> 2] = 0xFE000000u;
   Set.Value[VDPU981_REG_GRAIN_CR >> 2] = 0x02000000u;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "regs from luma ok");
   CHECK(Set.Value[VDPU981_REG_GRAIN_CB >> 2] == 0xFE008000u,
         "regs from luma 28 = %08x", Set.Value[VDPU981_REG_GRAIN_CB >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CR >> 2] == 0x02008000u,
         "regs from luma 29 = %08x", Set.Value[VDPU981_REG_GRAIN_CR >> 2]);
   CHECK(((Set.Value[VDPU981_REG_CDEF_GRAIN >> 2] >> 13) & 1u) == 1u,
         "regs from luma bit13");
}

/*
 * 开发板回归（Argon test8625 的第 0 帧，8 位关键帧，从亮度缩放）：寄存器 7、8、
 * 28、29 与 MPP 的写表逐字相同。种子 8501、重叠 1、裁剪 1、缩放移位 2 + 8 =
 * 10、6 个亮度点，Cb、Cr 没有点；寄存器 7 是 0x084D79C1 里颗粒的那几位
 * （0x084D7980，低 7 位是 CDEF 与差分量化），寄存器 28、29 都是 0x00008000。
 * 六项写 0 时开发板输出的色度颗粒按下标 0 取缩放值，与参考不符。
 */
static void
test_fg_cfl_board (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Out;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);
   Pp.film_grain.grain_seed = 8501u;
   Pp.film_grain.num_y_points = 6;
   Pp.film_grain.num_cb_points = 0;
   Pp.film_grain.num_cr_points = 0;
   Pp.film_grain.chroma_scaling_from_luma = 1;
   Pp.film_grain.scaling_shift_minus8 = 2;
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeff_shift_minus6 = 2;
   Pp.film_grain.grain_scale_shift = 2;
   Pp.film_grain.overlap_flag = 1;
   Pp.film_grain.clip_to_restricted_range = 1;
   /* 码流不给这六项（从亮度缩放），前端可能留任意值；结果不应受影响。 */
   Pp.film_grain.cb_mult = 17;
   Pp.film_grain.cb_luma_mult = 230;
   Pp.film_grain.cb_offset = 5;
   Pp.film_grain.cr_mult = 250;
   Pp.film_grain.cr_luma_mult = 1;
   Pp.film_grain.cr_offset = 511;

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "cfl board ok");
   CHECK(Set.Value[VDPU981_REG_CDEF_GRAIN >> 2] == 0x084D7980u,
         "cfl board reg 7 = %08x", Set.Value[VDPU981_REG_CDEF_GRAIN >> 2]);
   CHECK(Set.Value[VDPU981_REG_SCALING >> 2] == 0x0Au, "cfl board reg 8 = %08x",
         Set.Value[VDPU981_REG_SCALING >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CB >> 2] == 0x00008000u,
         "cfl board reg 28 = %08x", Set.Value[VDPU981_REG_GRAIN_CB >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CR >> 2] == 0x00008000u,
         "cfl board reg 29 = %08x", Set.Value[VDPU981_REG_GRAIN_CR >> 2]);
}

/* apply_grain 为 0：颗粒缓冲一个字节也不写，寄存器各字段为 0，出参的地址为 0。 */
static void
test_fg_apply_off (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Out;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];
   uint8_t Ref[VCODEC_AV1_FILM_GRAIN_SIZE];

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);
   Pp.film_grain.apply_grain = 0;
   Pp.film_grain.grain_seed = 0x1234u;
   Pp.film_grain.ar_coeff_lag = 1;
   Pp.film_grain.ar_coeffs_y[3] = 192;

   memset(Buf, 0xAA, sizeof(Buf));
   memcpy(Ref, Buf, sizeof(Buf));
   memset(&Set, 0, sizeof(Set));
   Out.ApplyGrain = 99u;
   Out.FilmGrainAddr = 99u;
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0x10000000u, &Set, &Out, NULL) ==
            VCODEC_AV1_FG_OK, "off ok");
   CHECK(memcmp(Buf, Ref, sizeof(Buf)) == 0, "off buffer unchanged");
   CHECK(Set.Value[VDPU981_REG_CDEF_GRAIN >> 2] == 0u, "off reg 7 = %08x",
         Set.Value[VDPU981_REG_CDEF_GRAIN >> 2]);
   CHECK(Set.Value[VDPU981_REG_SCALING >> 2] == 0u, "off reg 8 = %08x",
         Set.Value[VDPU981_REG_SCALING >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CB >> 2] == 0u, "off reg 28 = %08x",
         Set.Value[VDPU981_REG_GRAIN_CB >> 2]);
   CHECK(Set.Value[VDPU981_REG_GRAIN_CR >> 2] == 0u, "off reg 29 = %08x",
         Set.Value[VDPU981_REG_GRAIN_CR >> 2]);
   CHECK(Out.ApplyGrain == 0u, "off apply = %u", Out.ApplyGrain);
   CHECK(Out.FilmGrainAddr == 0u, "off addr = %llx",
         (unsigned long long)Out.FilmGrainAddr);
}

/* 空指针、返回原因码时清 0，以及原因码的短名。 */
static void
test_fg_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FG_BLOCKS Out;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FG Fg;
   uint8_t Buf[VCODEC_AV1_FILM_GRAIN_SIZE];
   VCODEC_LAYOUT_ERROR E;

   make_fg_pp(&Pp);
   make_fg_dec(&Dec);

   CHECK(vcodec_av1_fg_blocks(NULL, &Out, &E) == VCODEC_AV1_FG_REJ_POINTER,
         "fg null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "fg null pp field %s", E.Field);
   CHECK(vcodec_av1_fg_blocks(&Pp, NULL, &E) == VCODEC_AV1_FG_REJ_POINTER,
         "fg null out");
   CHECK(strcmp(E.Field, "out") == 0, "fg null out field %s", E.Field);

   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_fg_blocks(NULL, &Out, NULL) == VCODEC_AV1_FG_REJ_POINTER,
         "fg out cleared");
   CHECK(Out.Luma[0][0] == 0 && Out.Cb[31][31] == 0 && Out.Cr[0][0] == 0,
         "fg out cleared fields");

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_fg_params(NULL, Buf, &Dec, 0u, &Set, &Fg, &E) ==
            VCODEC_AV1_FG_REJ_POINTER, "params null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "params null pp field %s", E.Field);
   CHECK(vcodec_av1_fg_params(&Pp, NULL, &Dec, 0u, &Set, &Fg, &E) ==
            VCODEC_AV1_FG_REJ_POINTER, "params null buf");
   CHECK(strcmp(E.Field, "film_grain") == 0, "params null buf field %s",
         E.Field);
   CHECK(vcodec_av1_fg_params(&Pp, Buf, NULL, 0u, &Set, &Fg, &E) ==
            VCODEC_AV1_FG_REJ_POINTER, "params null dec");
   CHECK(strcmp(E.Field, "dec") == 0, "params null dec field %s", E.Field);
   CHECK(vcodec_av1_fg_params(&Pp, Buf, &Dec, 0u, NULL, &Fg, &E) ==
            VCODEC_AV1_FG_REJ_POINTER, "params null set");
   CHECK(strcmp(E.Field, "set") == 0, "params null set field %s", E.Field);

   CHECK(strcmp(vcodec_av1_fg_reason_name(VCODEC_AV1_FG_OK), "OK") == 0,
         "fg reason ok");
   CHECK(strcmp(vcodec_av1_fg_reason_name(VCODEC_AV1_FG_REJ_POINTER),
                "POINTER") == 0, "fg reason pointer");
   CHECK(strcmp(vcodec_av1_fg_reason_name(99u), "?") == 0,
         "fg reason unknown");
}

int
main (void)
{
   test_fg_gaussian();
   test_fg_random();
   test_fg_unused();
   test_fg_luma_ramp();
   test_fg_luma_clip_low();
   test_fg_luma_diagonal();
   test_fg_luma_clip_high();
   test_fg_bit_depth();
   test_fg_chroma_ramp();
   test_fg_chroma_from_luma();
   test_fg_chroma_luma_tap();
   test_fg_num_points();
   test_fg_scaling_lut();
   test_fg_point_limits();
   test_fg_pack();
   test_fg_registers();
   test_fg_cfl_board();
   test_fg_apply_off();
   test_fg_reason();

   if (failures) {
      printf("vcodec_av1_fg: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1_fg: all passed\n");
   return 0;
}
