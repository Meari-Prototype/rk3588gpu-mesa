/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的全局运动段（VDPU981）。
 *
 * 标准 DXVA 把每个参考的全局运动参数放在 DXVA_PicEntry_AV1 的 wmmat[6] 与
 * wmtype 里。硬件从解码器级块的全局运动缓冲读七个参考各 32 字节，另从寄存器
 * 184～188、257、262 的 bit27～28 读运动方式。本段把参数按硬件次序写进缓冲，
 * 按规范 7.11.3.6 算出 shear 的四个参数，并把运动方式拼进写表。
 *
 * 几处取值的来由：
 *   - wmtype 为 0（恒等）时写单位矩阵 {0, 0, 1 << 16, 0, 0, 1 << 16}，不读
 *     wmmat：规范 5.9.24 把恒等方式的参数定义为单位矩阵，而前端在参考无效时
 *     可能把 wmmat 填 0。其余方式照原样取 wmmat。
 *   - 缓冲里六个整型参数的次序是 0、1、3、2、4、5，与主线、MPP 相同；之后是
 *     alpha、beta、gamma、delta 四个 16 位参数。七个参考之后到 2048 字节清 0。
 *   - shear 只在 wmmat[2] 大于 0 时算。wmmat[2] 不大于 0 时除法没有定义，四个
 *     参数写 0，与主线 get_shear_params 的早退相同。
 *   - Div_Lut 的 257 项按 round(2^14 × 256 / (256 + i)) 生成，不复制表；结果与
 *     规范 7.11.3.7 的表逐项相同。
 *   - 运动方式（0 恒等、1 平移、2 旋转缩放、3 仿射）取 wmtype，寄存器 184～188、
 *     257、262 的 bit27～28 与 Out->WmType 始终写原方式，绝不降级为 0（恒等）。
 *   - VDPU981 的 GM_MODE 有双重语义：既决定是否做 warp 滤波，也参与硬件
 *     is_global_mv_block() 的判定，所以旋转缩放与仿射不能降级为 0。需要禁 warp
 *     时（DXVA 的 wminvalid 为 1、参考被缩放（gm_ref_scaled，规范 5.9.8 的
 *     is_scaled）、wmmat[2] 不大于 0 致 ShearValid 为 0，或四个 shear 参数越出规范
 *     5.9.24 的 is_shear_params_valid 范围）保留 wmmat[0..5] 原值，把 GlobalModel
 *     缓冲里四个 shear 参数（alpha、beta、gamma、delta）全部写成 -32768
 *     （INT16_MIN，小端 0x8000）作禁 warp 哨兵，同时 Out->ShearValid 置 0。
 *     平移（方式 1）走规范 7.10.2.13 的 xy 互换独立平移分支，不置哨兵；恒等（0）
 *     不看 shear，照单位矩阵写。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_gm_reason[] = {
   "OK",
   "POINTER",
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
vcodec_av1_gm_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_GM_REJ_TOTAL)
      return av1_gm_reason[Code];
   return "?";
}

/* 规范 4.7 的 Round2Signed：负数按绝对值取整后取反，即远离 0 取整。 */
static int64_t
gm_round2_signed (int64_t X, uint32_t N)
{
   if (N == 0u)
      return X;
   if (X < 0)
      return -(((-X) + ((int64_t)1 << (N - 1u))) >> N);
   return (X + ((int64_t)1 << (N - 1u))) >> N;
}

/* 规范 4.7 的 FloorLog2，入参大于 0。 */
static uint32_t
gm_floor_log2 (uint32_t X)
{
   uint32_t N = 0u;

   while (X > 1u) {
      X >>= 1;
      N++;
   }
   return N;
}

/*
 * 规范 7.11.3.7 的 resolve divisor，入参 D 大于 0：取 D 的最高位 n 与余下的
 * 8 位 f，查 Div_Lut 得 divFactor，divShift 是 n + 14。
 */
static uint32_t
gm_resolve_divisor (int32_t D, uint32_t *Shift)
{
   uint32_t AbsD, N, E, F;

   AbsD = (uint32_t)D;
   N = gm_floor_log2(AbsD);
   E = AbsD - (1u << N);
   if (N > VCODEC_AV1_GM_DIV_LUT_BITS)
      F = (uint32_t)gm_round2_signed((int64_t)E,
                                     N - VCODEC_AV1_GM_DIV_LUT_BITS);
   else
      F = E << (VCODEC_AV1_GM_DIV_LUT_BITS - N);

   *Shift = N + VCODEC_AV1_GM_DIV_LUT_PREC_BITS;
   return vcodec_av1_gm_div_lut(F);
}

/*
 * 两个 64 位有符号数相乘后按 Round2Signed 右移。乘积超出 64 位时按符号饱和：
 * 结果随后裁剪到 16 位，饱和值与真值的裁剪结果相同。
 */
static int64_t
gm_mul_round2_signed (int64_t A, int64_t B, uint32_t Shift)
{
   int64_t Product;
   uint64_t AbsA, AbsB;

   if (A == 0 || B == 0)
      return 0;
   AbsA = (A < 0) ? (uint64_t)(-A) : (uint64_t)A;
   AbsB = (B < 0) ? (uint64_t)(-B) : (uint64_t)B;
   if (AbsA > (uint64_t)INT64_MAX / AbsB)
      return ((A < 0) != (B < 0)) ? -(INT64_MAX / 2) : INT64_MAX / 2;

   Product = A * B;
   return gm_round2_signed(Product, Shift);
}

static int32_t
gm_clip_s16 (int64_t X)
{
   if (X < -32768)
      return -32768;
   if (X > 32767)
      return 32767;
   return (int32_t)X;
}

static void
gm_put_s32 (uint8_t *Dst, int32_t Value)
{
   memcpy(Dst, &Value, sizeof(Value));
}

static void
gm_put_s16 (uint8_t *Dst, int32_t Value)
{
   int16_t V = (int16_t)Value;

   memcpy(Dst, &V, sizeof(V));
}

/* 七个参考的运动方式寄存器：184～188，再到 257、262。 */
static const uint32_t av1_gm_reg[VCODEC_AV1_REFS_PER_FRAME] = {
   VDPU981_REG_MV_LAST,
   VDPU981_REG_MV_LAST2,
   VDPU981_REG_MV_LAST3,
   VDPU981_REG_MV_GOLDEN,
   VDPU981_REG_MV_BWDREF,
   VDPU981_REG_MV_ALTREF2,
   VDPU981_REG_MV_ALTREF,
};

/* 运动方式的取值（规范 5.9.24 的 WarpTypes）。 */
#define AV1_GM_MODE_IDENTITY     0u
#define AV1_GM_MODE_ROTZOOM      2u

/* 单位矩阵的六个参数，按 warped model 的精度。 */
static void
gm_put_identity (int32_t *Mat)
{
   Mat[0] = 0;
   Mat[1] = 0;
   Mat[2] = (int32_t)1 << VCODEC_AV1_GM_PREC_BITS;
   Mat[3] = 0;
   Mat[4] = 0;
   Mat[5] = (int32_t)1 << VCODEC_AV1_GM_PREC_BITS;
}

/*
 * 规范 5.9.24 的 is_shear_params_valid：按 WARP_PARAM_REDUCE_BITS 取整后的四个
 * shear 参数要满足 4|α| + 7|β| < 2^16 与 4|γ| + 4|δ| < 2^16，否则该模型不能用
 * warp 预测。旋转缩放与仿射在这种情形保留寄存器方式与 wmmat，把四个 shear 参数
 * 写成 -32768 哨兵（见下方 vcodec_av1_gm_params）。
 */
static int
gm_shear_valid (int32_t Alpha, int32_t Beta, int32_t Gamma, int32_t Delta)
{
   int64_t A = (Alpha < 0) ? -(int64_t)Alpha : (int64_t)Alpha;
   int64_t B = (Beta < 0) ? -(int64_t)Beta : (int64_t)Beta;
   int64_t G = (Gamma < 0) ? -(int64_t)Gamma : (int64_t)Gamma;
   int64_t D = (Delta < 0) ? -(int64_t)Delta : (int64_t)Delta;

   if (4 * A + 7 * B >= ((int64_t)1 << VCODEC_AV1_GM_PREC_BITS))
      return 0;
   if (4 * G + 4 * D >= ((int64_t)1 << VCODEC_AV1_GM_PREC_BITS))
      return 0;
   return 1;
}

/*
 * 参考与本帧尺寸不同（规范 5.9.8 的 is_scaled）。参考解码在参考被缩放时不建
 * warped prediction；硬件没有“无效”位，旋转缩放与仿射只能把寄存器方式降级为 0
 * （GlobalModel 的 wmmat 保留原值）。
 *
 * DXVA 的 frame_refs[].width 是参考放大后的宽（RefUpscaledWidth）、height 是
 * RefFrameHeight，本帧的宽取缩小后的编码宽，与规范的 is_scaled 同口径（MPP 比的是
 * 两帧缩小后的宽高，两种口径只在超分的帧上不同）。宽高为 0 表示前端没填，按未缩放
 * 处理。
 */
static int
gm_ref_scaled (const DXVA_PicParams_AV1 *Pp, const DXVA_PicEntry_AV1 *Entry)
{
   if (Entry->width != 0u && Entry->width != vcodec_av1_coded_width(Pp))
      return 1;
   if (Entry->height != 0u && Entry->height != Pp->height)
      return 1;
   return 0;
}

uint32_t
vcodec_av1_gm_params (const DXVA_PicParams_AV1 *Pp, uint8_t *GlobalModel,
                      VCODEC_AV1_REG_SET *Set, VCODEC_AV1_GM *Out,
                      VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t Ref;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_GM_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_GM_REJ_POINTER, "pp", 0u);
   if (GlobalModel == NULL)
      return reject(Err, VCODEC_AV1_GM_REJ_POINTER, "global_model", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_GM_REJ_POINTER, "set", 0u);

   memset(GlobalModel, 0, VCODEC_AV1_GLOBAL_MODEL_SIZE);

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const DXVA_PicEntry_AV1 *Entry = &Pp->frame_refs[Ref];
      uint8_t *Dst = GlobalModel + (size_t)Ref * VCODEC_AV1_GM_ENTRY_SIZE;
      int32_t Mat[6];
      int32_t Alpha = 0, Beta = 0, Gamma = 0, Delta = 0;
      uint32_t Mode, ShearValid = 0u;

      /* 恒等方式的参数按规范 5.9.24 就是单位矩阵，不读 wmmat：前端在参考无效
       * 时可能把 wmmat 填 0（mesa 的 D3D12 前端、本项目的 Vulkan 前端），MPP
       * 与 FFmpeg 填单位矩阵。归一后两种填法写出同一个缓冲。其余方式（含将被
       * 降级为恒等的旋转缩放与仿射）都照码流给的 wmmat 原样写进缓冲，降级只改
       * 下面算出的寄存器方式与 Out->WmType。 */
      if (Entry->wmtype == AV1_GM_MODE_IDENTITY) {
         gm_put_identity(Mat);
      } else {
         Mat[0] = Entry->wmmat[0];
         Mat[1] = Entry->wmmat[1];
         Mat[2] = Entry->wmmat[2];
         Mat[3] = Entry->wmmat[3];
         Mat[4] = Entry->wmmat[4];
         Mat[5] = Entry->wmmat[5];
      }

      if (Mat[2] > 0) {
         int32_t Alpha0, Beta0, Gamma0, Delta0;
         uint32_t Shift;
         int64_t DivFactor, V, W;

         Alpha0 = gm_clip_s16((int64_t)Mat[2] -
                              ((int64_t)1 << VCODEC_AV1_GM_PREC_BITS));
         Beta0 = gm_clip_s16(Mat[3]);
         DivFactor = (int64_t)gm_resolve_divisor(Mat[2], &Shift);

         V = (int64_t)Mat[4] * ((int64_t)1 << VCODEC_AV1_GM_PREC_BITS);
         Gamma0 = gm_clip_s16(gm_mul_round2_signed(V, DivFactor, Shift));

         W = (int64_t)Mat[3] * Mat[4];
         Delta0 = gm_clip_s16((int64_t)Mat[5] -
                              gm_mul_round2_signed(W, DivFactor, Shift) -
                              ((int64_t)1 << VCODEC_AV1_GM_PREC_BITS));

         Alpha = (int32_t)(gm_round2_signed(Alpha0, VCODEC_AV1_GM_REDUCE_BITS) <<
                           VCODEC_AV1_GM_REDUCE_BITS);
         Beta = (int32_t)(gm_round2_signed(Beta0, VCODEC_AV1_GM_REDUCE_BITS) <<
                          VCODEC_AV1_GM_REDUCE_BITS);
         Gamma = (int32_t)(gm_round2_signed(Gamma0, VCODEC_AV1_GM_REDUCE_BITS) <<
                           VCODEC_AV1_GM_REDUCE_BITS);
         Delta = (int32_t)(gm_round2_signed(Delta0, VCODEC_AV1_GM_REDUCE_BITS) <<
                           VCODEC_AV1_GM_REDUCE_BITS);
         ShearValid = 1u;
      }

      /*
       * VDPU981 的 GM_MODE 双重语义：它既决定是否做 warp 滤波，也参与
       * is_global_mv_block() 的判定。旋转缩放与仿射不能降级为 0（降级会使该判定
       * 变假，破坏熵解码与 ref_mv_stack 推导），所以方式始终写 wmtype；wminvalid、
       * 参考被缩放或 shear 无效时保留 wmmat[0..5] 原值，把四个 shear 参数全部写为
       * -32768（INT16_MIN，小端 0x8000）作为禁 warp 哨兵。平移（1）不受影响。
       */
      Mode = Entry->wmtype;
      if (Mode >= AV1_GM_MODE_ROTZOOM &&
          (Entry->wminvalid != 0u || gm_ref_scaled(Pp, Entry) ||
           ShearValid == 0u || !gm_shear_valid(Alpha, Beta, Gamma, Delta))) {
         Alpha = -32768;
         Beta = -32768;
         Gamma = -32768;
         Delta = -32768;
         ShearValid = 0u;
      }

      /* 缓冲里的次序是 0、1、3、2、4、5。 */

      gm_put_s32(Dst + 0u, Mat[0]);
      gm_put_s32(Dst + 4u, Mat[1]);
      gm_put_s32(Dst + 8u, Mat[3]);
      gm_put_s32(Dst + 12u, Mat[2]);
      gm_put_s32(Dst + 16u, Mat[4]);
      gm_put_s32(Dst + 20u, Mat[5]);

      gm_put_s16(Dst + 24u, Alpha);
      gm_put_s16(Dst + 26u, Beta);
      gm_put_s16(Dst + 28u, Gamma);
      gm_put_s16(Dst + 30u, Delta);

      vcodec_av1_reg_field(Set, av1_gm_reg[Ref], VDPU981_GM_MODE_SHIFT,
                           VDPU981_GM_MODE_WIDTH, Mode);

      if (Out != NULL) {
         Out->WmType[Ref] = Mode;
         Out->WmMat[Ref][0] = Mat[0];
         Out->WmMat[Ref][1] = Mat[1];
         Out->WmMat[Ref][2] = Mat[3];
         Out->WmMat[Ref][3] = Mat[2];
         Out->WmMat[Ref][4] = Mat[4];
         Out->WmMat[Ref][5] = Mat[5];
         Out->Alpha[Ref] = Alpha;
         Out->Beta[Ref] = Beta;
         Out->Gamma[Ref] = Gamma;
         Out->Delta[Ref] = Delta;
         Out->ShearValid[Ref] = ShearValid;
      }
   }

   return VCODEC_AV1_GM_OK;
}
