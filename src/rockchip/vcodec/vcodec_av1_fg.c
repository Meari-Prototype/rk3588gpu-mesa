/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的胶片颗粒段（VDPU981）：规范 7.18.3.2 的随机数、7.18.3.3 的颗粒块、
 * 7.18.3.4 的 scaling LUT 与 7.18.3.5 的缓冲打包。
 *
 * 高斯序列从 mesa 的 ac_vcn_av1_default.h（MIT）导入，见 vcodec_av1_fg_data.c，
 * 与规范的附加表逐项相同。随机数、白噪声、自回归滤波、裁剪与 scaling LUT 按规范
 * 自写，以主线 rockchip_av1_filmgrain.c（GPL-2.0-only OR Apache-2.0，只读）与
 * mesa 的 ac_vcn_dec.c（MIT）为对照。
 *
 * 几处取值的来由：
 *   - 三个随机种子：亮度用 grain_seed，Cb 与 Cr 分别与 0xb524、0x49d8 异或。
 *   - 白噪声按 Round2 右移 12 - bitdepth + grain_scale_shift 位；滤波的和按
 *     Round2 右移 ar_coeff_shift（ar_coeff_shift_minus6 + 6）位。
 *   - 颗粒范围：8 位 -128～127，10 位 -512～511，即 GrainCenter = 128 << (位深 - 8)、
 *     GrainMin = -GrainCenter、GrainMax = (256 << (位深 - 8)) - 1 - GrainCenter。
 *   - 未用的平面（num_cb_points 为 0 且 chroma_scaling_from_luma 为 0）规范不读，
 *     本段保持 0、不做滤波，与主线相同。
 *   - scaling LUT 首点之前取首点的缩放值（主线少了这一段，MPP 与规范相同）。
 *   - chroma_scaling_from_luma 为 1 时，色度乘数写 0、亮度乘数写 64、偏移写 0
 *     （Cb 与 Cr 相同），与 MPP 相同。规范此时不读这六个语法元素，直接取亮度平均
 *     值作 scaling LUT 的下标；硬件不看 bit13，照寄存器算
 *     ((平均亮度 × 亮度乘数 + 色度 × 色度乘数) >> 6) + 偏移，0/64/0 才等于平均
 *     亮度。六项写 0 时下标恒为 0：开发板上 Argon test8625 的两个关键帧、
 *     test24115 的第 6 帧与"下标取 0"逐字节相同，按 0/64/0 的模拟与参考相同。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

/* 规范 7.18.3.3 的整块尺寸：亮度 82 宽 73 高，色度 44 宽 38 高。 */
#define FG_LUMA_WIDTH    82
#define FG_LUMA_HEIGHT   73
#define FG_CHROMA_WIDTH  44
#define FG_CHROMA_HEIGHT 38

/* 自回归滤波的起点与终点：左边与上边各留 ar_coeff_lag 个邻点，右边留 3 个。 */
#define FG_FILTER_START  3

/* 亮度项在色度滤波里的取法：2 × 2 个亮度样本，按 4:2:0 的两次下采样取平均。 */
#define FG_CHROMA_SUBSAMP 1

extern const int32_t
vcodec_av1_fg_gaussian_data[VCODEC_AV1_FG_GAUSSIAN_NUM];

static const char *const av1_fg_reason[] = {
   "OK",
   "POINTER",
   "POINTS",
};

static uint32_t
reject (VCODEC_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

const char *
vcodec_av1_fg_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_FG_REJ_TOTAL)
      return av1_fg_reason[Code];
   return "?";
}

int32_t
vcodec_av1_fg_gaussian (uint32_t Index)
{
   if (Index >= VCODEC_AV1_FG_GAUSSIAN_NUM)
      return 0;
   return vcodec_av1_fg_gaussian_data[Index];
}

uint32_t
vcodec_av1_fg_random (uint16_t *Register, uint32_t Bits)
{
   uint32_t R, Bit;

   if (Register == NULL || Bits == 0u || Bits > 16u)
      return 0u;

   R = *Register;
   Bit = ((R >> 0) ^ (R >> 1) ^ (R >> 3) ^ (R >> 12)) & 1u;
   R = (R >> 1) | (Bit << 15);
   *Register = (uint16_t)R;
   return (R >> (16u - Bits)) & ((1u << Bits) - 1u);
}

/*
 * 规范 4.7 的 Round2：加半个单位后向下取整，负数也向下取整。N 为 0 时原样返回。
 * 用整数算式实现，不依赖有符号数右移的实现定义行为。
 */
static int32_t
fg_round2 (int64_t X, uint32_t N)
{
   int64_t Half, V;

   if (N == 0u)
      return (int32_t)X;
   Half = (int64_t)1 << (N - 1u);
   V = X + Half;
   if (V >= 0)
      return (int32_t)(V >> N);
   return (int32_t)(-(((-V) + ((int64_t)1 << N) - 1) >> N));
}

static int32_t
fg_clip (int32_t Min, int32_t Max, int32_t Value)
{
   if (Value < Min)
      return Min;
   if (Value > Max)
      return Max;
   return Value;
}

/*
 * 规范 7.18.3.3 的白噪声：按 11 位的随机数取高斯序列的一项，再右移 Shift 位。
 * Used 为 0 时整块为 0（规范此时不取随机数，随机数的状态也不推进）。
 */
static void
fg_white_noise (int16_t *Dst, uint32_t Width, uint32_t Height, uint16_t Seed,
                uint32_t Used, uint32_t Shift)
{
   uint32_t X, Y;

   for (Y = 0u; Y < Height; Y++) {
      for (X = 0u; X < Width; X++) {
         int32_t G = 0;

         if (Used > 0u) {
            uint32_t R = vcodec_av1_fg_random(&Seed, VCODEC_AV1_FG_GAUSS_BITS);

            G = vcodec_av1_fg_gaussian(R);
         }
         Dst[(size_t)Y * Width + X] = (int16_t)fg_round2(G, Shift);
      }
   }
}

/*
 * 规范 7.18.3.3 的亮度颗粒块：白噪声之后做自回归滤波。滤波只改内部区域，边上
 * 三行、三列保持白噪声的值。
 */
static void
fg_luma_block (const DXVA_PicParams_AV1 *Pp, int16_t *Luma, uint32_t Shift,
               uint32_t ArShift, int32_t GrainMin, int32_t GrainMax)
{
   int32_t Lag = (int32_t)Pp->film_grain.ar_coeff_lag;
   int32_t X, Y;

   fg_white_noise(Luma, FG_LUMA_WIDTH, FG_LUMA_HEIGHT,
                  Pp->film_grain.grain_seed,
                  (Pp->film_grain.num_y_points > 0) ? 1u : 0u, Shift);

   for (Y = FG_FILTER_START; Y < FG_LUMA_HEIGHT; Y++) {
      for (X = FG_FILTER_START; X < FG_LUMA_WIDTH - FG_FILTER_START; X++) {
         int32_t S = 0;
         uint32_t Pos = 0u;
         int32_t Row, Col;

         for (Row = -Lag; Row <= 0; Row++) {
            for (Col = -Lag; Col <= Lag; Col++) {
               int32_t C;

               if (Row == 0 && Col == 0)
                  break;
               C = (int32_t)Pp->film_grain.ar_coeffs_y[Pos] - 128;
               S += (int32_t)Luma[(size_t)(Y + Row) * FG_LUMA_WIDTH +
                                  X + Col] * C;
               Pos++;
            }
         }
         Luma[(size_t)Y * FG_LUMA_WIDTH + X] = (int16_t)fg_clip(
            GrainMin, GrainMax,
            (int32_t)Luma[(size_t)Y * FG_LUMA_WIDTH + X] +
               fg_round2(S, ArShift));
      }
   }
}

/*
 * 规范 7.18.3.3 的色度颗粒块：Cb 与 Cr 各按自己的种子生成白噪声，再做自回归
 * 滤波。滤波的最后一个系数乘亮度项：该位置对应 2 × 2 个亮度样本的平均。
 * 未用的平面保持 0，不做滤波（规范不读它）。
 */
static void
fg_chroma_block (const DXVA_PicParams_AV1 *Pp, const int16_t *Luma,
                 int16_t *Cb, int16_t *Cr, uint32_t Shift, uint32_t ArShift,
                 int32_t GrainMin, int32_t GrainMax)
{
   int32_t Lag = (int32_t)Pp->film_grain.ar_coeff_lag;
   uint32_t UseLuma = (Pp->film_grain.num_y_points > 0) ? 1u : 0u;
   uint32_t UseCb = (Pp->film_grain.num_cb_points > 0 ||
                     Pp->film_grain.chroma_scaling_from_luma) ? 1u : 0u;
   uint32_t UseCr = (Pp->film_grain.num_cr_points > 0 ||
                     Pp->film_grain.chroma_scaling_from_luma) ? 1u : 0u;
   int32_t X, Y;

   fg_white_noise(Cb, FG_CHROMA_WIDTH, FG_CHROMA_HEIGHT,
                  (uint16_t)(Pp->film_grain.grain_seed ^ VCODEC_AV1_FG_SEED_CB),
                  UseCb, Shift);
   fg_white_noise(Cr, FG_CHROMA_WIDTH, FG_CHROMA_HEIGHT,
                  (uint16_t)(Pp->film_grain.grain_seed ^ VCODEC_AV1_FG_SEED_CR),
                  UseCr, Shift);

   for (Y = FG_FILTER_START; Y < FG_CHROMA_HEIGHT; Y++) {
      for (X = FG_FILTER_START; X < FG_CHROMA_WIDTH - FG_FILTER_START; X++) {
         int32_t S0 = 0, S1 = 0;
         uint32_t Pos = 0u;
         int32_t Row, Col;

         for (Row = -Lag; Row <= 0; Row++) {
            for (Col = -Lag; Col <= Lag; Col++) {
               int32_t C0, C1;

               C0 = (int32_t)Pp->film_grain.ar_coeffs_cb[Pos] - 128;
               C1 = (int32_t)Pp->film_grain.ar_coeffs_cr[Pos] - 128;
               if (Row == 0 && Col == 0) {
                  if (UseLuma != 0u) {
                     int32_t Sum = 0;
                     int32_t Lx = ((X - FG_FILTER_START) << FG_CHROMA_SUBSAMP) +
                                  FG_FILTER_START;
                     int32_t Ly = ((Y - FG_FILTER_START) << FG_CHROMA_SUBSAMP) +
                                  FG_FILTER_START;
                     int32_t I, J;

                     for (I = 0; I <= FG_CHROMA_SUBSAMP; I++) {
                        for (J = 0; J <= FG_CHROMA_SUBSAMP; J++) {
                           Sum += (int32_t)Luma[(size_t)(Ly + I) *
                                                FG_LUMA_WIDTH + Lx + J];
                        }
                     }
                     Sum = fg_round2(Sum, 2u * FG_CHROMA_SUBSAMP);
                     S0 += Sum * C0;
                     S1 += Sum * C1;
                  }
                  break;
               }
               S0 += (int32_t)Cb[(size_t)(Y + Row) * FG_CHROMA_WIDTH +
                                 X + Col] * C0;
               S1 += (int32_t)Cr[(size_t)(Y + Row) * FG_CHROMA_WIDTH +
                                 X + Col] * C1;
               Pos++;
            }
         }
         if (UseCb != 0u) {
            Cb[(size_t)Y * FG_CHROMA_WIDTH + X] = (int16_t)fg_clip(
               GrainMin, GrainMax,
               (int32_t)Cb[(size_t)Y * FG_CHROMA_WIDTH + X] +
                  fg_round2(S0, ArShift));
         }
         if (UseCr != 0u) {
            Cr[(size_t)Y * FG_CHROMA_WIDTH + X] = (int16_t)fg_clip(
               GrainMin, GrainMax,
               (int32_t)Cr[(size_t)Y * FG_CHROMA_WIDTH + X] +
                  fg_round2(S1, ArShift));
         }
      }
   }
}

uint32_t
vcodec_av1_fg_blocks (const DXVA_PicParams_AV1 *Pp, VCODEC_AV1_FG_BLOCKS *Out,
                      VCODEC_LAYOUT_ERROR *Err)
{
   int16_t Luma[FG_LUMA_HEIGHT * FG_LUMA_WIDTH];
   int16_t Cb[FG_CHROMA_HEIGHT * FG_CHROMA_WIDTH];
   int16_t Cr[FG_CHROMA_HEIGHT * FG_CHROMA_WIDTH];
   int32_t BitDepth, Shift, GrainCenter, GrainMin, GrainMax;
   uint32_t ArShift;
   int32_t X, Y;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_FG_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_FG_REJ_POINTER, "pp", 0u);
   if (Out == NULL)
      return reject(Err, VCODEC_AV1_FG_REJ_POINTER, "out", 0u);

   /* 位深由入口核对（8 或 10）；这里把取值限制在 8～12，避免移位与颗粒范围越界。 */
   BitDepth = (int32_t)Pp->bitdepth;
   if (BitDepth < 8)
      BitDepth = 8;
   if (BitDepth > 12)
      BitDepth = 12;

   Shift = 12 - BitDepth + (int32_t)Pp->film_grain.grain_scale_shift;
   ArShift = (uint32_t)Pp->film_grain.ar_coeff_shift_minus6 + 6u;

   GrainCenter = 128 << (BitDepth - 8);
   GrainMin = -GrainCenter;
   GrainMax = (256 << (BitDepth - 8)) - 1 - GrainCenter;

   fg_luma_block(Pp, Luma, (uint32_t)Shift, ArShift, GrainMin, GrainMax);
   fg_chroma_block(Pp, Luma, Cb, Cr, (uint32_t)Shift, ArShift, GrainMin,
                   GrainMax);

   for (Y = 0; Y < (int32_t)VCODEC_AV1_FG_LUMA_SIZE; Y++) {
      for (X = 0; X < (int32_t)VCODEC_AV1_FG_LUMA_SIZE; X++) {
         Out->Luma[Y][X] = Luma[(size_t)(Y + (int32_t)VCODEC_AV1_FG_LUMA_CROP) *
                                   FG_LUMA_WIDTH +
                                X + (int32_t)VCODEC_AV1_FG_LUMA_CROP];
      }
   }
   for (Y = 0; Y < (int32_t)VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
      for (X = 0; X < (int32_t)VCODEC_AV1_FG_CHROMA_SIZE; X++) {
         Out->Cb[Y][X] = Cb[(size_t)(Y + (int32_t)VCODEC_AV1_FG_CHROMA_CROP) *
                               FG_CHROMA_WIDTH +
                            X + (int32_t)VCODEC_AV1_FG_CHROMA_CROP];
         Out->Cr[Y][X] = Cr[(size_t)(Y + (int32_t)VCODEC_AV1_FG_CHROMA_CROP) *
                               FG_CHROMA_WIDTH +
                            X + (int32_t)VCODEC_AV1_FG_CHROMA_CROP];
      }
   }

   return VCODEC_AV1_FG_OK;
}

/* 一张 scaling LUT 的字节数。 */
#define FG_LUT_BYTES 256u

/*
 * 向下取整的右移：负数也向下取整。用整数算式实现，不依赖有符号数右移的实现定义
 * 行为。N 为 0 时原样返回。
 */
static int32_t
fg_floor_shift (int64_t X, uint32_t N)
{
   if (N == 0u)
      return (int32_t)X;
   if (X >= 0)
      return (int32_t)(X >> N);
   return (int32_t)(-(((-X) + ((int64_t)1 << N) - 1) >> N));
}

/*
 * 规范 7.18.3.4 的 scaling LUT：把 NumPoints 个点做分段线性插值，填满 256 项。
 * 首点之前取首点的缩放值，末点之后取末点的缩放值；点数为 0 时整张表 0。
 * 点值不是递增的（DXVA 的坏数据）时跳过该段，写表不越界。
 */
static void
fg_scaling_lut (const uint8_t Points[][2], uint32_t NumPoints, uint8_t *Lut)
{
   uint32_t Point, X;

   if (NumPoints == 0u) {
      memset(Lut, 0, FG_LUT_BYTES);
      return;
   }

   for (X = 0u; X < Points[0][0]; X++)
      Lut[X] = Points[0][1];

   for (Point = 0u; Point + 1u < NumPoints; Point++) {
      int32_t DeltaY = (int32_t)Points[Point + 1u][1] -
                       (int32_t)Points[Point][1];
      int32_t DeltaX = (int32_t)Points[Point + 1u][0] -
                       (int32_t)Points[Point][0];
      uint32_t Start = Points[Point][0];
      int64_t Delta;

      if (DeltaX <= 0)
         continue;

      Delta = (int64_t)DeltaY * ((65536 + (DeltaX >> 1)) / DeltaX);
      for (X = 0u; X < (uint32_t)DeltaX; X++) {
         if (Start + X >= FG_LUT_BYTES)
            break;
         Lut[Start + X] = (uint8_t)((int32_t)Points[Point][1] +
                                    fg_floor_shift((int64_t)X * Delta + 32768,
                                                   16u));
      }
   }

   for (X = Points[NumPoints - 1u][0]; X < FG_LUT_BYTES; X++)
      Lut[X] = Points[NumPoints - 1u][1];
}

/* 把一个有符号 16 位值按小端写进缓冲。 */
static void
fg_put_s16 (uint8_t *Dst, int32_t Value)
{
   int16_t V = (int16_t)Value;

   memcpy(Dst, &V, sizeof(V));
}

uint32_t
vcodec_av1_fg_params (const DXVA_PicParams_AV1 *Pp, uint8_t *FilmGrain,
                      const VCODEC_AV1_DEC_BLOCK *Dec, uint64_t DecAddr,
                      VCODEC_AV1_REG_SET *Set, VCODEC_AV1_FG *Out,
                      VCODEC_LAYOUT_ERROR *Err)
{
   VCODEC_AV1_FG_BLOCKS Blocks;
   uint32_t Apply, FromLuma, YPoints, CbPoints, CrPoints;
   uint32_t Overlap, Clip, Seed, ScalingShift;
   int32_t CbMult, CbLumaMult, CbOffset, CrMult, CrLumaMult, CrOffset;
   uint32_t X, Y;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_FG_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_FG_REJ_POINTER, "pp", 0u);
   if (FilmGrain == NULL)
      return reject(Err, VCODEC_AV1_FG_REJ_POINTER, "film_grain", 0u);
   if (Dec == NULL)
      return reject(Err, VCODEC_AV1_FG_REJ_POINTER, "dec", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_FG_REJ_POINTER, "set", 0u);

   /* 不施加颗粒时各字段为 0，与主线相同；颗粒缓冲一个字节也不写。 */
   Apply = (Pp->film_grain.apply_grain != 0) ? 1u : 0u;

   /* 三个点数按 DXVA 数组的第一维设上限：超过时 scaling_points_* 的下标会越界，
    * 先拒绝。不施加颗粒时不读这几张表，坏值不影响结果。 */
   if (Apply != 0u) {
      if (Pp->film_grain.num_y_points > VCODEC_AV1_FG_MAX_Y_POINTS)
         return reject(Err, VCODEC_AV1_FG_REJ_POINTS, "num_y_points",
                       Pp->film_grain.num_y_points);
      if (Pp->film_grain.num_cb_points > VCODEC_AV1_FG_MAX_CB_POINTS)
         return reject(Err, VCODEC_AV1_FG_REJ_POINTS, "num_cb_points",
                       Pp->film_grain.num_cb_points);
      if (Pp->film_grain.num_cr_points > VCODEC_AV1_FG_MAX_CR_POINTS)
         return reject(Err, VCODEC_AV1_FG_REJ_POINTS, "num_cr_points",
                       Pp->film_grain.num_cr_points);
   }

   FromLuma = (Apply != 0u && Pp->film_grain.chroma_scaling_from_luma != 0)
                 ? 1u : 0u;
   YPoints = (Apply != 0u && Pp->film_grain.num_y_points > 0u) ? 1u : 0u;
   CbPoints = (Apply != 0u && Pp->film_grain.num_cb_points > 0u) ? 1u : 0u;
   CrPoints = (Apply != 0u && Pp->film_grain.num_cr_points > 0u) ? 1u : 0u;
   Overlap = (Apply != 0u && Pp->film_grain.overlap_flag != 0) ? 1u : 0u;
   Clip = (Apply != 0u && Pp->film_grain.clip_to_restricted_range != 0)
             ? 1u : 0u;
   Seed = (Apply != 0u) ? Pp->film_grain.grain_seed : 0u;
   ScalingShift = (Apply != 0u)
                     ? (uint32_t)Pp->film_grain.scaling_shift_minus8 + 8u : 0u;

   if (Apply != 0u && FromLuma == 0u) {
      CbMult = (int32_t)Pp->film_grain.cb_mult - 128;
      CbLumaMult = (int32_t)Pp->film_grain.cb_luma_mult - 128;
      CbOffset = (int32_t)Pp->film_grain.cb_offset - 256;
      CrMult = (int32_t)Pp->film_grain.cr_mult - 128;
      CrLumaMult = (int32_t)Pp->film_grain.cr_luma_mult - 128;
      CrOffset = (int32_t)Pp->film_grain.cr_offset - 256;
   } else if (Apply != 0u) {
      /* 从亮度缩放：硬件照寄存器算下标，0/64/0 使下标等于平均亮度（见文件头）。 */
      CbMult = 0;
      CbLumaMult = VCODEC_AV1_FG_CFL_LUMA_MULT;
      CbOffset = 0;
      CrMult = 0;
      CrLumaMult = VCODEC_AV1_FG_CFL_LUMA_MULT;
      CrOffset = 0;
   } else {
      CbMult = 0;
      CbLumaMult = 0;
      CbOffset = 0;
      CrMult = 0;
      CrLumaMult = 0;
      CrOffset = 0;
   }

   if (Apply != 0u) {
      uint32_t Rc = vcodec_av1_fg_blocks(Pp, &Blocks, Err);

      if (Rc != VCODEC_AV1_FG_OK)
         return Rc;

      memset(FilmGrain, 0, VCODEC_AV1_FILM_GRAIN_SIZE);

      fg_scaling_lut(Pp->film_grain.scaling_points_y,
                     Pp->film_grain.num_y_points,
                     FilmGrain + VCODEC_AV1_FG_LUT_Y_OFFSET);
      if (FromLuma != 0u) {
         memcpy(FilmGrain + VCODEC_AV1_FG_LUT_CB_OFFSET,
                FilmGrain + VCODEC_AV1_FG_LUT_Y_OFFSET, FG_LUT_BYTES);
         memcpy(FilmGrain + VCODEC_AV1_FG_LUT_CR_OFFSET,
                FilmGrain + VCODEC_AV1_FG_LUT_Y_OFFSET, FG_LUT_BYTES);
      } else {
         fg_scaling_lut(Pp->film_grain.scaling_points_cb,
                        Pp->film_grain.num_cb_points,
                        FilmGrain + VCODEC_AV1_FG_LUT_CB_OFFSET);
         fg_scaling_lut(Pp->film_grain.scaling_points_cr,
                        Pp->film_grain.num_cr_points,
                        FilmGrain + VCODEC_AV1_FG_LUT_CR_OFFSET);
      }

      for (Y = 0u; Y < VCODEC_AV1_FG_LUMA_SIZE; Y++) {
         for (X = 0u; X < VCODEC_AV1_FG_LUMA_SIZE; X++) {
            fg_put_s16(FilmGrain + VCODEC_AV1_FG_LUMA_OFFSET +
                          ((size_t)Y * VCODEC_AV1_FG_LUMA_SIZE + X) * 2u,
                       Blocks.Luma[Y][X]);
         }
      }
      for (Y = 0u; Y < VCODEC_AV1_FG_CHROMA_SIZE; Y++) {
         for (X = 0u; X < VCODEC_AV1_FG_CHROMA_SIZE; X++) {
            size_t Base = VCODEC_AV1_FG_CHROMA_OFFSET +
                          ((size_t)Y * VCODEC_AV1_FG_CHROMA_SIZE * 2u +
                           (size_t)X * 2u) * 2u;

            fg_put_s16(FilmGrain + Base, Blocks.Cb[Y][X]);
            fg_put_s16(FilmGrain + Base + 2u, Blocks.Cr[Y][X]);
         }
      }
   }

   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_APPLY_SHIFT,
                        VDPU981_GRAIN_APPLY_WIDTH, Apply);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_Y_POINTS_SHIFT,
                        VDPU981_GRAIN_Y_POINTS_WIDTH, YPoints);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_CB_POINTS_SHIFT,
                        VDPU981_GRAIN_CB_POINTS_WIDTH, CbPoints);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_CR_POINTS_SHIFT,
                        VDPU981_GRAIN_CR_POINTS_WIDTH, CrPoints);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_OVERLAP_SHIFT,
                        VDPU981_GRAIN_OVERLAP_WIDTH, Overlap);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_CLIP_SHIFT,
                        VDPU981_GRAIN_CLIP_WIDTH, Clip);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_SCALING_FROM_LUMA_SHIFT,
                        VDPU981_GRAIN_SCALING_FROM_LUMA_WIDTH, FromLuma);
   vcodec_av1_reg_field(Set, VDPU981_REG_CDEF_GRAIN,
                        VDPU981_GRAIN_SEED_SHIFT,
                        VDPU981_GRAIN_SEED_WIDTH, Seed);
   vcodec_av1_reg_field(Set, VDPU981_REG_SCALING,
                        VDPU981_SCALING_SHIFT_SHIFT,
                        VDPU981_SCALING_SHIFT_WIDTH, ScalingShift);
   vcodec_av1_reg_field(Set, VDPU981_REG_GRAIN_CB,
                        VDPU981_GRAIN_CB_OFFSET_SHIFT,
                        VDPU981_GRAIN_CB_OFFSET_WIDTH, (uint32_t)CbOffset);
   vcodec_av1_reg_field(Set, VDPU981_REG_GRAIN_CB,
                        VDPU981_GRAIN_CB_LUMA_MULT_SHIFT,
                        VDPU981_GRAIN_CB_LUMA_MULT_WIDTH,
                        (uint32_t)CbLumaMult);
   vcodec_av1_reg_field(Set, VDPU981_REG_GRAIN_CB,
                        VDPU981_GRAIN_CB_MULT_SHIFT,
                        VDPU981_GRAIN_CB_MULT_WIDTH, (uint32_t)CbMult);
   vcodec_av1_reg_field(Set, VDPU981_REG_GRAIN_CR,
                        VDPU981_GRAIN_CR_OFFSET_SHIFT,
                        VDPU981_GRAIN_CR_OFFSET_WIDTH, (uint32_t)CrOffset);
   vcodec_av1_reg_field(Set, VDPU981_REG_GRAIN_CR,
                        VDPU981_GRAIN_CR_LUMA_MULT_SHIFT,
                        VDPU981_GRAIN_CR_LUMA_MULT_WIDTH,
                        (uint32_t)CrLumaMult);
   vcodec_av1_reg_field(Set, VDPU981_REG_GRAIN_CR,
                        VDPU981_GRAIN_CR_MULT_SHIFT,
                        VDPU981_GRAIN_CR_MULT_WIDTH, (uint32_t)CrMult);

   if (Out != NULL) {
      Out->ApplyGrain = Apply;
      Out->FilmGrainAddr = (Apply != 0u)
                              ? DecAddr + Dec->FilmGrain.Offset : 0u;
   }

   return VCODEC_AV1_FG_OK;
}
