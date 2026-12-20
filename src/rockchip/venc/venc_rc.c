/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-RC

/*
 * 码率控制的帧级模型与宏块级码率段的取值。
 *
 * 本文件与编码格式无关：帧级模型照厂商库 MPP 的 rc_model_v2.c、码率段的取值照
 * MPP 的 hal_h264e_vepu580.c 与 hal_h265e_vepu580.c（两个格式各一个函数，六处
 * 不同见 venc_rc_hw_params_h265 的注释），只取常量、公式与判定次序，代码自写。
 * 全部是整数运算：位数与码率用 64 位整数，帧级 QP 用 1/64 QP 的定点整数；除法
 * 向零截断，移位只作用在非负数上，所以 x64 与 arm64 上的结果逐位相同。
 *
 * 纯函数：不分配内存、不写日志、没有全局可写状态（只有下面的原因码短名表，它是
 * 只读的）。入参超出范围时返回原因码，出参给出字段名与取值，由调用方写拒绝
 * 原因。
 */

#include <string.h>

#include "venc_rc.h"
#include "vepu580_regs.h"

/* 原因码的短名，次序与码相同。 */
static const char *const rc_reason[] = {
   "OK", "INPUT", "MODE", "MODE_UNSUPPORTED", "BITRATE", "PEAK", "FPS",
   "QP", "QP_DELTA", "BUFFER", "SIZE", "TYPE", "ORDER", "BITS", "GEOMETRY",
};

_Static_assert(sizeof(rc_reason) / sizeof(rc_reason[0]) == VENC_RC_REJ_TOTAL, "one name per reason code");

/* 写拒绝的出参，返回同一个原因码。Err 可以省。 */
static uint32_t
reject (VENC_RC_ERROR *Err, uint32_t Code, const char *Field, uint64_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 把出参复位成通过。入口先调一次，未走到拒绝时出参就是这里的初值。 */
static void
clear_err (VENC_RC_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VENC_RC_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }
}

const char *
venc_rc_reason_name (uint32_t Code)
{
   if (Code < VENC_RC_REJ_TOTAL)
      return rc_reason[Code];
   return "?";
}

/*
 * 核对配置，不写状态。判定次序就是代码的次序，调用方按原因码与字段名写拒绝
 * 原因；同一个字段有多条规则时，只报先命中的那一条。
 */
uint32_t
venc_rc_check_config (const VENC_RC_CFG *Cfg, VENC_RC_ERROR *Err)
{
   uint64_t Cap;
   uint64_t Bpf;

   clear_err(Err);
   if (Cfg == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "cfg", 0u);

   /* 模式先判：后面的取值范围按模式分派。 */
   if (Cfg->Mode > VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR)
      return reject(Err, VENC_RC_REJ_MODE, "mode", Cfg->Mode);
   if (Cfg->Mode == VENC_RC_MODE_GLOBAL_VBR ||
       Cfg->Mode == VENC_RC_MODE_GLOBAL_LOW_DELAY_VBR)
      return reject(Err, VENC_RC_REJ_MODE_UNSUPPORTED, "mode", Cfg->Mode);

   /* 固定 QP 不用码率、峰值、帧率与统计窗口，成组跳过。 */
   if (Cfg->Mode != VENC_RC_MODE_CQP) {
      if (Cfg->TargetBps < VENC_RC_BPS_MIN ||
          Cfg->TargetBps > VENC_RC_BPS_MAX)
         return reject(Err, VENC_RC_REJ_BITRATE, "target_bps",
                       Cfg->TargetBps);

      /* 只有峰值受限与低延迟两种模式看峰值；CBR 与不受限 VBR 不看。 */
      if (Cfg->Mode == VENC_RC_MODE_PEAK_VBR ||
          Cfg->Mode == VENC_RC_MODE_LOW_DELAY_VBR) {
         if (Cfg->PeakBps < Cfg->TargetBps || Cfg->PeakBps > VENC_RC_BPS_MAX)
            return reject(Err, VENC_RC_REJ_PEAK, "peak_bps", Cfg->PeakBps);
      }

      if (Cfg->FpsNum == 0)
         return reject(Err, VENC_RC_REJ_FPS, "fps_num", 0u);
      if (Cfg->FpsDen == 0)
         return reject(Err, VENC_RC_REJ_FPS, "fps_den", 0u);
      if (Cfg->FpsDen > VENC_RC_FPS_DEN_MAX)
         return reject(Err, VENC_RC_REJ_FPS, "fps_den", Cfg->FpsDen);
      /* 帧率不小于 1 帧/秒：分子小于分母时按 0 帧/秒算。 */
      if (Cfg->FpsNum < Cfg->FpsDen)
         return reject(Err, VENC_RC_REJ_FPS, "fps_num", Cfg->FpsNum);
      /* 统计窗口是状态里的定长数组，超过它装不下。 */
      if ((uint64_t)Cfg->FpsNum * VENC_RC_STATS_TIME / Cfg->FpsDen >
          VENC_RC_STAT_MAX)
         return reject(Err, VENC_RC_REJ_FPS, "fps_num", Cfg->FpsNum);
   }

   /* 起始 QP：自动是 -1，其余 0～51；有符号数按补码转成无符号数给出。 */
   if (Cfg->QpInit < VENC_RC_QP_AUTO || Cfg->QpInit > (int32_t)VENC_RC_QP_MAX)
      return reject(Err, VENC_RC_REJ_QP, "qp_init",
                    (uint64_t)(uint32_t)Cfg->QpInit);

   if (Cfg->QpMaxI > VENC_RC_QP_MAX)
      return reject(Err, VENC_RC_REJ_QP, "qp_max_i", Cfg->QpMaxI);
   if (Cfg->QpMinI > Cfg->QpMaxI)
      return reject(Err, VENC_RC_REJ_QP, "qp_min_i", Cfg->QpMinI);
   if (Cfg->QpMaxP > VENC_RC_QP_MAX)
      return reject(Err, VENC_RC_REJ_QP, "qp_max_p", Cfg->QpMaxP);
   if (Cfg->QpMinP > Cfg->QpMaxP)
      return reject(Err, VENC_RC_REJ_QP, "qp_min_p", Cfg->QpMinP);

   /* 更大的 I 帧 QP 差不起作用：MPP 在非首个 I 帧截到 7。 */
   if (Cfg->QpDeltaIp > VENC_RC_QP_DELTA_IP_MAX)
      return reject(Err, VENC_RC_REJ_QP_DELTA, "qp_delta_ip", Cfg->QpDeltaIp);

   /* 低延迟的缓冲要装得下一帧的位数，否则单帧上限没有意义。 */
   if (Cfg->Mode == VENC_RC_MODE_LOW_DELAY_VBR) {
      if (Cfg->BufferMs == 0 || Cfg->BufferMs > VENC_RC_BUFFER_MS_MAX)
         return reject(Err, VENC_RC_REJ_BUFFER, "buffer_ms", Cfg->BufferMs);

      Cap = (uint64_t)Cfg->PeakBps * Cfg->BufferMs / 1000u;
      Bpf = (uint64_t)Cfg->PeakBps * Cfg->FpsDen / Cfg->FpsNum;
      if (Cap < Bpf)
         return reject(Err, VENC_RC_REJ_BUFFER, "buffer_ms", Cfg->BufferMs);
   }

   if (Cfg->Width == 0 || Cfg->Width > VENC_RC_DIM_MAX)
      return reject(Err, VENC_RC_REJ_SIZE, "width", Cfg->Width);
   if (Cfg->Height == 0 || Cfg->Height > VENC_RC_DIM_MAX)
      return reject(Err, VENC_RC_REJ_SIZE, "height", Cfg->Height);

   return VENC_RC_OK;
}

/* 码率控制开时九个 QP 调整量按 5 位补码写进 0x1000、0x1004；前八个两种格式相同，
 * 最后一个 qp_adj8 H.264 写 1、HEVC 写 0，取值在 vepu580_regs.h 的宏里。QP 每行的
 * 变化范围、每块目标位数乘 16 的截断与偏差阈值的开路值同样取自那里的宏；本文件
 * 只剩目标位数的输入上限，它限制的是模型的入参，不是寄存器的取值。 */
static const int32_t rc_qp_adj[8] = {
   VENC_580_RC_ADJ_QP0, VENC_580_RC_ADJ_QP1, VENC_580_RC_ADJ_QP2,
   VENC_580_RC_ADJ_QP3, VENC_580_RC_ADJ_QP4, VENC_580_RC_ADJ_QP5,
   VENC_580_RC_ADJ_QP6, VENC_580_RC_ADJ_QP7,
};
#define RC_TARGET_BITS_MAX   ((int64_t)1 << 40)

/* 写两个调整量寄存器：每五位一个字段、字段宽度相同，按同样的步长依次写；最后
 * 一个字段 qp_adj8 的取值两种格式不同，由入参给出。 */
static void
rc_write_adj (uint32_t *Adj, uint32_t Adj8)
{
   uint32_t Value;
   uint32_t Index;

   Value = 0u;
   for (Index = 0u; Index < 5u; Index++)
      Value = venc_reg_field_set(Value,
                                 VENC_580_RC_ADJ_QP0_SHIFT + 5u * Index,
                                 VENC_580_RC_ADJ_QP0_MASK,
                                 (uint32_t)rc_qp_adj[Index]);
   Adj[0] = Value;

   Value = 0u;
   for (Index = 0u; Index < 3u; Index++)
      Value = venc_reg_field_set(Value,
                                 VENC_580_RC_ADJ_QP5_SHIFT + 5u * Index,
                                 VENC_580_RC_ADJ_QP5_MASK,
                                 (uint32_t)rc_qp_adj[5u + Index]);
   Value = venc_reg_field_set(Value, VENC_580_RC_ADJ_QP8_SHIFT,
                              VENC_580_RC_ADJ_QP8_MASK, Adj8);
   Adj[1] = Value;
}

/*
 * 码率段寄存器的取值：把一帧的决定换成 0x0350～0x0358、0x1000～0x1028 的取值、
 * 0x0300 的 QP 与 0x1030～0x103C 八个区共用的 QP 下限与上限。
 *
 * 固定 QP 不开码率控制：0x0350 与 0x0358 写 0，0x0354 的上下限都取本帧的 QP，
 * 0x1000～0x1028 保持 0，八个区共用本帧的 QP。这与 H.264 固定 QP 的取值
 * 逐位相同，换成本函数不改变输出。
 *
 * 码率控制开时各字段的取值来自 MPP 的 hal_h264e_vepu580.c：每块的偏差阈值由每块
 * 的目标位数算出，九个 QP 调整量按 5 位补码写，后五个阈值取满量程。这里块是
 * 16×16 宏块，逐行的块数写进 0x0350；HEVC 的块是 64×64 的编码树单元，有几项取值
 * 不同，用下面的 venc_rc_hw_params_h265。目标位数的上限使乘 16 之后远离 64 位的
 * 上界。
 */
uint32_t
venc_rc_hw_params (const VENC_RC_FRAME *Frame, uint32_t BlocksW,
                   uint32_t BlocksH, VENC_RC_HW *Hw, VENC_RC_ERROR *Err)
{
   int64_t Mul16;
   int64_t MbTarget;
   int64_t Pos;
   int64_t Neg;
   uint32_t Value;
   uint32_t Index;

   clear_err(Err);
   if (Frame == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "frame", 0u);
   if (Hw == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "hw", 0u);

   /* 之后的拒绝都不留下部分取值，出参一律全 0。 */
   memset(Hw, 0, sizeof(*Hw));

   if (Frame->RcEnable > 1u)
      return reject(Err, VENC_RC_REJ_INPUT, "frame.rc_enable",
                    Frame->RcEnable);

   if (BlocksW == 0u || BlocksW > VENC_RC_BLOCKS_MAX)
      return reject(Err, VENC_RC_REJ_GEOMETRY, "blocks_w", BlocksW);
   if (BlocksH == 0u || BlocksH > VENC_RC_BLOCKS_MAX)
      return reject(Err, VENC_RC_REJ_GEOMETRY, "blocks_h", BlocksH);

   /* 上限先判：上限超过 51 时下限的判定没有意义。 */
   if (Frame->QpMax > VENC_RC_QP_MAX)
      return reject(Err, VENC_RC_REJ_QP, "frame.qp_max", Frame->QpMax);
   if (Frame->QpMin > Frame->QpMax)
      return reject(Err, VENC_RC_REJ_QP, "frame.qp_min", Frame->QpMin);
   if (Frame->Qp < Frame->QpMin || Frame->Qp > Frame->QpMax)
      return reject(Err, VENC_RC_REJ_QP, "frame.qp", Frame->Qp);

   if (Frame->TargetBits < 0 || Frame->TargetBits > RC_TARGET_BITS_MAX)
      return reject(Err, VENC_RC_REJ_BITS, "frame.target_bits",
                    (uint64_t)Frame->TargetBits);

   Hw->PicQp = Frame->Qp;

   if (Frame->RcEnable == 0u) {
      Value = 0u;
      Value = venc_reg_field_set(Value, VENC_580_RC_QP_MAX_SHIFT,
                                 VENC_580_RC_QP_MAX_MASK, Frame->Qp);
      Value = venc_reg_field_set(Value, VENC_580_RC_QP_MIN_SHIFT,
                                 VENC_580_RC_QP_MIN_MASK, Frame->Qp);
      Hw->RcQp = Value;
      Hw->RoiQpMin = Frame->Qp;
      Hw->RoiQpMax = Frame->Qp;
      return VENC_RC_OK;
   }

   /* 每块的目标位数乘 16：两者都非负，除法即向下取整。 */
   Mul16 = (Frame->TargetBits * 16) /
           ((int64_t)BlocksW * (int64_t)BlocksH);
   if (Mul16 >= (int64_t)VENC_580_RC_CTU_BITS_LIMIT)
      Mul16 = VENC_580_RC_CTU_BITS_CLAMP;

   /* 一行的目标位数与它的 5/16：偏差阈值的基准，负数一侧取反。 */
   MbTarget = (Mul16 * BlocksW) >> 4;
   Pos = 5 * MbTarget / 16;
   Neg = -Pos;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RATE_CTL_EN_SHIFT,
                              VENC_580_RATE_CTL_EN_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RC_AQ_EN_SHIFT,
                              VENC_580_RC_AQ_EN_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RC_AQ_MODE_SHIFT,
                              VENC_580_RC_AQ_MODE_MASK, 0u);
   Value = venc_reg_field_set(Value, VENC_580_RATE_BLOCK_NUM_SHIFT,
                              VENC_580_RATE_BLOCK_NUM_MASK, BlocksW);
   Hw->Rc = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RATE_QP_SPAN_SHIFT,
                              VENC_580_RATE_QP_SPAN_MASK,
                              VENC_580_RC_QP_RANGE_DEFAULT);
   Value = venc_reg_field_set(Value, VENC_580_RC_QP_MAX_SHIFT,
                              VENC_580_RC_QP_MAX_MASK, Frame->QpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_QP_MIN_SHIFT,
                              VENC_580_RC_QP_MIN_MASK, Frame->QpMin);
   Hw->RcQp = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_TARGET_CTU_BITS_SHIFT,
                              VENC_580_RC_TARGET_CTU_BITS_MASK,
                              (uint32_t)Mul16);
   Hw->RcTarget = Value;

   rc_write_adj(Hw->Adj, VENC_580_RC_ADJ_QP8_H264);

   /* 负数的阈值按补码写：转成无符号数即对 2^32 取模。 */
   Hw->Bias[0] = (uint32_t)(4 * Neg);
   Hw->Bias[1] = (uint32_t)Neg;
   Hw->Bias[2] = (uint32_t)Pos;
   Hw->Bias[3] = (uint32_t)(4 * Pos);
   for (Index = 4u; Index < 9u; Index++)
      Hw->Bias[Index] = VENC_580_RC_BIAS_OPEN;

   Hw->RoiQpMin = Frame->QpMin;
   Hw->RoiQpMax = Frame->QpMax;
   return VENC_RC_OK;
}

/*
 * 码率段寄存器的取值（HEVC）：与 venc_rc_hw_params 并列，块是 64×64 的编码树
 * 单元（CTU），BlocksW 与 BlocksH 是一行与一列的 CTU 数。取值照 MPP 的
 * vepu580_h265_set_rc_regs，与 H.264 的取值有六处不同：
 *
 * 1. 每块目标位数按 CTU 数分，0x0350 写一行的 CTU 数（rc_ctu_num）。
 * 2. 0x0350 的 aq_mode 写 1（H.264 写 0）。
 * 3. 偏差阈值第 0、3 项是负、正阈值的 2 倍（H.264 是 4 倍）。
 * 4. 0x1004 的 qp_adj8 写 0（H.264 写 1），整个寄存器因此为 0。
 * 5. 八个区的 QP 上下限：MPP 在配置的 QP 图上下限大于 0 时取它们，否则取帧的
 *    上下限；本库没有 ROI 配置，取帧的上下限。QP 图的模式（0x103C）归写表层。
 * 6. 帧 QP 另写片头的 QP 寄存器，帧层用同一个帧 QP 写；结果里平均 QP 的除数是
 *    编码尺寸里的 8×8 块数（CodedW / 8 × CodedH / 8），调用方调 venc_rc_frame_end 时
 *    QpBlocks 填它。
 *
 * 相同的部分：QP 每行的变化范围取缺省 2、rc_en 与 aq_en 写 1、每块目标位数乘 16
 * 达到上限时截断、后五个偏差阈值取开路值、固定 QP 一支与 H.264 逐位相同。
 */
uint32_t
venc_rc_hw_params_h265 (const VENC_RC_FRAME *Frame, uint32_t BlocksW,
                        uint32_t BlocksH, VENC_RC_HW *Hw, VENC_RC_ERROR *Err)
{
   int64_t Mul16;
   int64_t CtTarget;
   int64_t Pos;
   int64_t Neg;
   uint32_t Value;
   uint32_t Index;

   clear_err(Err);
   if (Frame == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "frame", 0u);
   if (Hw == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "hw", 0u);

   /* 之后的拒绝都不留下部分取值，出参一律全 0。 */
   memset(Hw, 0, sizeof(*Hw));

   if (Frame->RcEnable > 1u)
      return reject(Err, VENC_RC_REJ_INPUT, "frame.rc_enable",
                    Frame->RcEnable);

   if (BlocksW == 0u || BlocksW > VENC_RC_BLOCKS_MAX)
      return reject(Err, VENC_RC_REJ_GEOMETRY, "blocks_w", BlocksW);
   if (BlocksH == 0u || BlocksH > VENC_RC_BLOCKS_MAX)
      return reject(Err, VENC_RC_REJ_GEOMETRY, "blocks_h", BlocksH);

   /* 上限先判：上限超过 51 时下限的判定没有意义。 */
   if (Frame->QpMax > VENC_RC_QP_MAX)
      return reject(Err, VENC_RC_REJ_QP, "frame.qp_max", Frame->QpMax);
   if (Frame->QpMin > Frame->QpMax)
      return reject(Err, VENC_RC_REJ_QP, "frame.qp_min", Frame->QpMin);
   if (Frame->Qp < Frame->QpMin || Frame->Qp > Frame->QpMax)
      return reject(Err, VENC_RC_REJ_QP, "frame.qp", Frame->Qp);

   if (Frame->TargetBits < 0 || Frame->TargetBits > RC_TARGET_BITS_MAX)
      return reject(Err, VENC_RC_REJ_BITS, "frame.target_bits",
                    (uint64_t)Frame->TargetBits);

   Hw->PicQp = Frame->Qp;

   /* 固定 QP：与 H.264 的固定 QP 取值逐位相同。 */
   if (Frame->RcEnable == 0u) {
      Value = 0u;
      Value = venc_reg_field_set(Value, VENC_580_RC_QP_MAX_SHIFT,
                                 VENC_580_RC_QP_MAX_MASK, Frame->Qp);
      Value = venc_reg_field_set(Value, VENC_580_RC_QP_MIN_SHIFT,
                                 VENC_580_RC_QP_MIN_MASK, Frame->Qp);
      Hw->RcQp = Value;
      Hw->RoiQpMin = Frame->Qp;
      Hw->RoiQpMax = Frame->Qp;
      return VENC_RC_OK;
   }

   /* 每块的目标位数乘 16 与截断规则与 H.264 相同，块换成 CTU。 */
   Mul16 = (Frame->TargetBits * 16) /
           ((int64_t)BlocksW * (int64_t)BlocksH);
   if (Mul16 >= (int64_t)VENC_580_RC_CTU_BITS_LIMIT)
      Mul16 = VENC_580_RC_CTU_BITS_CLAMP;

   /* 一行 CTU 的目标位数与它的 5/16：偏差阈值的基准，负数一侧取反。 */
   CtTarget = (Mul16 * BlocksW) >> 4;
   Pos = 5 * CtTarget / 16;
   Neg = -Pos;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RATE_CTL_EN_SHIFT,
                              VENC_580_RATE_CTL_EN_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RC_AQ_EN_SHIFT,
                              VENC_580_RC_AQ_EN_MASK, 1u);
   /* aq_mode 写 1 是 HEVC 与 H.264 的第二处不同。 */
   Value = venc_reg_field_set(Value, VENC_580_RC_AQ_MODE_SHIFT,
                              VENC_580_RC_AQ_MODE_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RATE_BLOCK_NUM_SHIFT,
                              VENC_580_RATE_BLOCK_NUM_MASK, BlocksW);
   Hw->Rc = Value;

   /* QP 每行的变化范围取缺省 2：MPP 两种片的缺省相同。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RATE_QP_SPAN_SHIFT,
                              VENC_580_RATE_QP_SPAN_MASK,
                              VENC_580_RC_QP_RANGE_DEFAULT);
   Value = venc_reg_field_set(Value, VENC_580_RC_QP_MAX_SHIFT,
                              VENC_580_RC_QP_MAX_MASK, Frame->QpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_QP_MIN_SHIFT,
                              VENC_580_RC_QP_MIN_MASK, Frame->QpMin);
   Hw->RcQp = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_TARGET_CTU_BITS_SHIFT,
                              VENC_580_RC_TARGET_CTU_BITS_MASK,
                              (uint32_t)Mul16);
   Hw->RcTarget = Value;

   /* qp_adj8 写 0：第四处不同，0x1004 整个为 0。 */
   rc_write_adj(Hw->Adj, VENC_580_RC_ADJ_QP8_H265);

   /* 第三处不同：第 0、3 项是 2 倍（H.264 是 4 倍）；后五个取开路值。 */
   Hw->Bias[0] = (uint32_t)(2 * Neg);
   Hw->Bias[1] = (uint32_t)Neg;
   Hw->Bias[2] = (uint32_t)Pos;
   Hw->Bias[3] = (uint32_t)(2 * Pos);
   for (Index = 4u; Index < 9u; Index++)
      Hw->Bias[Index] = VENC_580_RC_BIAS_OPEN;

   Hw->RoiQpMin = Frame->QpMin;
   Hw->RoiQpMax = Frame->QpMax;
   return VENC_RC_OK;
}

/*
 * 写状态的初值：核对配置，把配置换算成状态里不变的常量，并按一个 GOP 里 I 帧与
 * P 帧的位数预填三个窗口。被拒时状态不动。
 *
 * 与厂商库 MPP 有两处不同。其一，帧率按分数精确换算：先乘后除、只取整一次；MPP
 * 先把帧率截成整数，非整数帧率（例如 29.97）下每帧位数偏大约百分之三。其二，中间
 * 量与状态字段都用 64 位整数：MPP 的每帧位数是 32 位，800 Mbit/s、1 帧/秒、全 I
 * 时一个 GOP 的位数超出 32 位。
 *
 * 窗口的初值按稳态预填：一个 GOP 的位数里，首个 I 帧占的位数是 P 帧的 IpRatio/16
 * 倍，其余帧都是 P 帧；码率窗口再按 GOP 长度把每个 GOP 的首格换成 I 帧的位数。
 * 这样从第一帧起就按目标码率分配，不必等窗口填满。
 */
uint32_t
venc_rc_init (const VENC_RC_CFG *Cfg, VENC_RC_STATE *State,
              VENC_RC_ERROR *Err)
{
   int64_t  PBit;
   int64_t  IBit;
   uint32_t Code;
   uint32_t Index;

   Code = venc_rc_check_config(Cfg, Err);
   if (Code != VENC_RC_OK)
      return Code;
   if (State == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "state", 0u);

   /* 两种拒绝都在这一步之前返回，所以被拒时状态不动。 */
   memset(State, 0, sizeof(*State));

   State->Mode = Cfg->Mode;
   State->QpMinI = (int32_t)Cfg->QpMinI;
   State->QpMaxI = (int32_t)Cfg->QpMaxI;
   State->QpMinP = (int32_t)Cfg->QpMinP;
   State->QpMaxP = (int32_t)Cfg->QpMaxP;
   State->QpDeltaIp = (int32_t)Cfg->QpDeltaIp;
   State->Mbs16 = ((Cfg->Width + 15u) / 16u) * ((Cfg->Height + 15u) / 16u);
   State->LastFrameType = VENC_RC_FRAME_P;

   /* 固定 QP 不开码率控制：只留模式、QP 与块数，模型量全为 0，没有首帧。 */
   if (Cfg->Mode == VENC_RC_MODE_CQP) {
      State->QpInit = (Cfg->QpInit == VENC_RC_QP_AUTO) ?
                      (int32_t)VENC_RC_CQP_DEFAULT_QP : Cfg->QpInit;
      return VENC_RC_OK;
   }

   /* 其余模式保留 -1 表示自动，首个 I 帧由 frame_start 按目标位数查表。 */
   State->QpInit = Cfg->QpInit;
   State->FirstFrame = 1u;

   /*
    * 分配按的 GOP 长度不超过 500：0（只有首帧是 I 帧）与超过 500 都按 500 算；
    * 1（全是 I 帧）也按 500 算，此时 I 帧与 P 帧的位数比是 16/16。
    */
   State->GopLen = Cfg->GopLen;
   State->IpRatio = VENC_RC_IP_RATIO;
   if (Cfg->GopLen == 0u || Cfg->GopLen > VENC_RC_GOP_MAX) {
      State->GopLen = VENC_RC_GOP_MAX;
   } else if (Cfg->GopLen == 1u) {
      State->GopLen = VENC_RC_GOP_MAX;
      State->IpRatio = VENC_RC_IP_RATIO_ALL_I;
   }

   State->StatLen = (uint32_t)(((uint64_t)Cfg->FpsNum * VENC_RC_STATS_TIME) /
                               Cfg->FpsDen);

   /* 分配用的码率：CBR 是平均码率，不受限 VBR 是它的 17/16，其余是峰值。 */
   State->MeanBps = (int64_t)Cfg->TargetBps;
   if (Cfg->Mode == VENC_RC_MODE_CBR) {
      State->AllocBps = (int64_t)Cfg->TargetBps;
   } else if (Cfg->Mode == VENC_RC_MODE_UNCONSTRAINED_VBR) {
      State->AllocBps = (int64_t)Cfg->TargetBps * 17 / 16;
   } else {
      State->AllocBps = (int64_t)Cfg->PeakBps;
   }
   State->PeakBps = State->AllocBps;

   /* 先乘后除、只取整一次，分数帧率也按精确值换算。 */
   State->GopBits = (int64_t)State->GopLen * State->AllocBps *
                    (int64_t)Cfg->FpsDen / (int64_t)Cfg->FpsNum;
   State->BitPerFrame = State->AllocBps * (int64_t)Cfg->FpsDen /
                        (int64_t)Cfg->FpsNum;

   /* 水位上限是 3 秒的位数，基准是它的 1/8；两者都非负，右移即除以 8。 */
   State->WatlThrd = 3 * State->AllocBps;
   State->WatlBase = State->WatlThrd >> 3;
   State->WatlCommit = State->WatlBase;
   State->StatWatl = State->WatlBase;

   /* 低延迟的单帧上限是峰值在缓冲时长里能发出的位数。 */
   if (Cfg->Mode == VENC_RC_MODE_LOW_DELAY_VBR)
      State->FrameCap = (int64_t)Cfg->PeakBps * (int64_t)Cfg->BufferMs / 1000;

   /*
    * 把 GOP 的位数按 I 帧与 P 帧分掉：I 帧的位数占 IpRatio 份、每个 P 帧占 16
    * 份。两个窗口都填 P 帧的位数，码率窗口再把每个 GOP 的首格换成 I 帧的位数。
    */
   PBit = State->GopBits * 16 /
          (State->IpRatio + 16 * ((int64_t)State->GopLen - 1));
   IBit = PBit * State->IpRatio / 16;

   for (Index = 0u; Index < VENC_RC_P_WINDOW; Index++)
      State->PBits[Index] = PBit;
   State->PSum = (int64_t)VENC_RC_P_WINDOW * PBit;

   for (Index = 0u; Index < VENC_RC_I_WINDOW; Index++)
      State->IBits[Index] = IBit;
   State->ISum = (int64_t)VENC_RC_I_WINDOW * IBit;

   for (Index = 0u; Index < State->StatLen; Index++)
      State->StatBits[Index] = PBit;
   for (Index = 0u; Index < State->StatLen; Index += State->GopLen)
      State->StatBits[Index] = IBit;
   for (Index = 0u; Index < State->StatLen; Index++)
      State->StatSum += State->StatBits[Index];

   return VENC_RC_OK;
}

/*
 * 改码率时重建。MPP 改码率时下一帧调模型的 init（rc_model_v2_init →
 * bits_model_init），只重写窗口、水位与首帧标记，上下文不整块清零，I 帧附加修正
 * next_i_ratio 带到重建之后；本库其余各项与 venc_rc_init 相同，只照 MPP 保留
 * NextIRatio。venc_rc_init 被拒时不写状态，所以被拒时状态不动。
 */
uint32_t
venc_rc_reinit (const VENC_RC_CFG *Cfg, VENC_RC_STATE *State,
                VENC_RC_ERROR *Err)
{
   int32_t  NextIRatio;
   uint32_t Code;

   if (State == NULL)
      return venc_rc_init(Cfg, State, Err);

   NextIRatio = State->NextIRatio;
   Code = venc_rc_init(Cfg, State, Err);
   if (Code == VENC_RC_OK)
      State->NextIRatio = NextIRatio;
   return Code;
}

/* 把 V 截到 [Lo, Hi]：先比下限，与 MPP 的 mpp_clip 同次序。 */
static int64_t
clip64 (int64_t V, int64_t Lo, int64_t Hi)
{
   if (V < Lo)
      return Lo;
   if (V > Hi)
      return Hi;
   return V;
}

/*
 * I 帧与 P 帧的位数比，1/16 为单位。分子是两个 I 帧的位数之和乘 80、分母是两个
 * P 帧窗口之和：一个 GOP 里 I 帧占 16 份、其余每帧 1 份，所以比值是
 * 80 × ISum / (2 × PSum)。P 帧窗口之和为 0 时分母按 1 算，与 MPP 相同。
 */
static int64_t
i_scale_of (const VENC_RC_STATE *S)
{
   return 80 * S->ISum / (2 * ((S->PSum > 0) ? S->PSum : 1));
}

/* 下一个 I 帧附加修正的上限，按上一个 I 帧的 QP（0～50）查；取值照 MPP 的
 * rc_model_v2.c。 */
static const int32_t rc_max_i_delta_qp[51] = {
   640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640, 640,
   576, 576, 512, 512, 448, 448, 384, 384, 320, 320, 320, 256, 256, 256,
   192, 192, 192, 192, 192, 128, 128, 128, 128, 128, 128, 64,  64,  64,
   64,  64,  64,  0,   0,   0,   0,   0,   0,
};

/* 首帧 QP 查表的三张表：块数的分档、每档每块的位数系数与 qscale 到 QP 的换算；
 * 取值照 MPP 的 rc_model_v2.c。 */
static const uint32_t rc_first_mb_num[9] = {
   0, 200, 700, 1200, 2000, 4000, 8000, 16000, 20000,
};
static const uint32_t rc_first_tab_bit[9] = {
   3780, 3570, 3150, 2940, 2730, 3780, 2100, 1680, 2100,
};
static const uint8_t rc_qscale2qp[96] = {
   15, 15, 15, 15, 15, 16, 18, 20, 21, 22, 23, 24,
   25, 25, 26, 27, 28, 28, 29, 29, 30, 30, 30, 31,
   31, 32, 32, 33, 33, 33, 34, 34, 34, 34, 35, 35,
   35, 36, 36, 36, 36, 36, 37, 37, 37, 37, 38, 38,
   38, 38, 38, 39, 39, 39, 39, 39, 39, 40, 40, 40,
   40, 41, 41, 41, 41, 41, 41, 41, 42, 42, 42, 42,
   42, 42, 42, 42, 43, 43, 43, 43, 43, 43, 43, 43,
   44, 44, 44, 44, 44, 44, 44, 44, 45, 45, 45, 45,
};

/*
 * 本帧的目标位数，照 MPP 的 bits_model_alloc 写：先按 I 帧与 P 帧的位数比定出
 * 本帧在 GOP 里的份数（I 帧占 IScale 份、P 帧占 16 份，各自截到上限），再按
 * “一个 I 帧占 IScale/16 份、其余每帧 1 份”摊到每帧。低延迟模式下超过单帧上限
 * 的帧取上限的 15/16，对应 MPP 只在按帧大小优先时用的超大帧阈值。
 *
 * 与 MPP 不同：中间量与状态都用 64 位整数，MPP 的 80 乘窗口之和在 32 位上回绕；
 * P 帧窗口之和为 0 时在分母处取 1，MPP 在更新窗口时把该和记 1。
 */
int64_t
venc_rc_alloc_bits (const VENC_RC_STATE *State, uint32_t FrameType)
{
   int64_t IScale;
   int64_t Total;
   int64_t Alloc;

   IScale = i_scale_of(State);
   if (FrameType == VENC_RC_FRAME_I) {
      IScale = clip64(IScale, 16, 16000);
      Total = State->GopBits * IScale;
   } else {
      IScale = clip64(IScale, 16, VENC_RC_MAX_I_PROP);
      Total = State->GopBits * 16;
   }

   /* 被除数非负，分母不小于 16 + 16 = 32，除法即向下取整。 */
   Alloc = Total / (IScale + 16 * ((int64_t)State->GopLen - 1));

   /* 单帧上限非负，右移 4 位即除以 16。 */
   if (State->FrameCap > 0 && Alloc > State->FrameCap)
      Alloc = State->FrameCap - (State->FrameCap >> 4);

   return Alloc;
}

/*
 * 上一帧是 I 帧时 I 帧附加修正的新值，照 MPP 的 calc_next_i_ratio 写：先按 I 帧
 * 占 30 份算本帧的预算，上一帧的实际位数超出预算的差额换成 1/64 QP，截到
 * ±256/64 QP 之后叠加到原有的修正上，再按上一个 I 帧的 QP 查上限；叠加后为负时
 * 归 0。
 *
 * 与 MPP 不同：差额乘 256 代替左移 8 位，差为负时左移是有符号数的未定义行为；
 * 上限表的下标截到 0～50，MPP 拿上一个 I 帧的 QP 直接查只有 51 项的表，QP 为 51
 * 时越界读。
 */
int32_t
venc_rc_next_i_ratio (const VENC_RC_STATE *State)
{
   int64_t Alloc;
   int64_t Nr;
   int64_t R;
   int64_t Lim;

   /* 预算不小于 1：配置检查允许的范围内 GopBits 与 GOP 长度使商不小于 1。 */
   Alloc = State->GopBits * VENC_RC_MAX_I_PROP /
           (VENC_RC_MAX_I_PROP + 16 * ((int64_t)State->GopLen - 1));
   if (Alloc < 1)
      Alloc = 1;

   Nr = State->NextIRatio;
   if (State->PreRealBits > Alloc || Nr != 0) {
      /* 除法的两个操作数都是有符号数，负数也向零截断。 */
      R = (State->PreRealBits - Alloc) * 256 / Alloc;
      R = clip64(R, -256, 256);
      R = Nr + R;
      if (R >= 0) {
         Lim = rc_max_i_delta_qp[clip64(State->PreIQp, 0, 50)];
         if (R > Lim)
            R = Lim;
      } else {
         R = 0;
      }
      Nr = R;
   }

   return (int32_t)Nr;
}

/*
 * 首个 I 帧的起始 QP，照 MPP 的 cal_first_i_start_qp 写：按 16×16 块数选出每块的
 * 位数系数，系数乘块数与目标位数之比即 qscale，截到表的范围后查表得 QP。系数按
 * 块数分档给出，所以同一个目标位数下块数落在不同档时会查得不同的 QP。
 *
 * 与 MPP 不同：用 64 位有符号数算，MPP 用 32 位无符号数；目标位数为 0 或负都回
 * 26，MPP 只判 0；块数为 0 时被除数是 -350，向零截断后截到 4，查得 15，MPP 的
 * 无符号算法在这一项上回绕后得 45。
 */
uint32_t
venc_rc_first_qp (int64_t TargetBits, uint32_t Mbs)
{
   uint32_t Cnt;
   int64_t  Idx;
   uint32_t I;

   if (TargetBits <= 0)
      return 26u;

   /* 分档表第 0 项是 0，所以计数 1～8：遇到第一个大于块数的档就停。 */
   Cnt = 0u;
   for (I = 0u; I < 8u; I++) {
      if (rc_first_mb_num[I] > Mbs)
         break;
      Cnt++;
   }

   Idx = ((int64_t)Mbs * rc_first_tab_bit[Cnt] - 350) / TargetBits;
   Idx = clip64(Idx, 4, 95);

   return rc_qscale2qp[Idx];
}

/* 瞬时码率与目标之比（1/32 为单位，0～63）的对数表，取值照 MPP 的 rc_model_v2.c。 */
static const int32_t rc_tab_lnx[64] = {
   -1216, -972, -830, -729, -651, -587, -533, -486,
   -445,  -408, -374, -344, -316, -290, -265, -243,
   -221,  -201, -182, -164, -147, -131, -115, -100,
   -86,   -72,  -59,  -46,  -34,  -22,  -11,  0,
   10,    21,   31,   41,   50,   60,   69,   78,
   86,    95,   87,   103,  111,  119,  127,  134,
   142,   149,  156,  163,  170,  177,  183,  190,
   196,   202,  208,  214,  220,  226,  232,  237,
};

/*
 * 固定码率下本帧定点 QP 的修正量（1/64 QP）：正数使 QP 变大、码率变小，照 MPP 的
 * rc_model_v2.c 的 calc_cbr_ratio 写。四项相加：
 * - 上一帧的位数偏差：差额先乘 52 再除以目标位数，花多了则乘 64，收得更紧；
 * - 瞬时码率的变化：按两者与目标之比查对数表，码率上升且上一次与目标相差不到目标
 *   的 1/16 时放大 6 倍，码率下降且上一次高出目标不到 1/16 时放大 4 倍，其余不计；
 * - 瞬时码率与目标的偏差：按目标码率的 1/16 为单位；
 * - 水位与基准的偏差：水位高时收紧，低时放松。
 *
 * 与 MPP 不同：上一帧的目标位数作分母时按 1 算，MPP 在它为 0 时除 0；中间量与状态
 * 都用 64 位整数，MPP 把瞬时码率左移 5 位，超过 67 Mbit/s 时溢出。
 */
int32_t
venc_rc_ratio_cbr (const VENC_RC_STATE *State)
{
   int64_t Tb;
   int64_t Ins;
   int64_t PreIns;
   int64_t Pt;
   int64_t Pr;
   int64_t I1;
   int64_t I2;
   int64_t Bd;
   int64_t InsR;
   int64_t Bps;
   int64_t Wl;

   Tb = State->MeanBps;
   Ins = State->InsBps;
   PreIns = State->LastInsBps;
   Pt = (State->PreTargetBits > 0) ? State->PreTargetBits : 1;
   Pr = State->PreRealBits;

   Bd = (Pt > Pr) ? 52 * (Pr - Pt) / Pt : 64 * (Pr - Pt) / Pt;

   /* 两个瞬时码率都非负，按 1/32 为单位算出下标后截到表的范围。 */
   I1 = clip64(Ins * 32 / Tb, 0, 63);
   I2 = clip64(PreIns * 32 / Tb, 0, 63);
   InsR = rc_tab_lnx[I1] - rc_tab_lnx[I2];

   if (Ins > PreIns && Tb - PreIns < (Tb >> 4))
      InsR = 6 * InsR;
   else if (Ins < PreIns && PreIns - Tb < (Tb >> 4))
      InsR = 4 * InsR;
   else
      InsR = 0;

   Bd = clip64(Bd, -128, 256);
   InsR = clip64(InsR, -128, 256);

   /* 先乘后除、只取整一次；除法的两个操作数都是有符号数，负数也向零截断。 */
   Bps = (Ins - Tb) * 3 / (Tb >> 4);
   Wl = 4 * (State->StatWatl - State->WatlBase) * 3 / State->WatlBase;
   Bps = clip64(Bps, -32, 32);
   Wl = clip64(Wl, -16, 32);

   return (int32_t)(Bd + InsR + Bps + Wl);
}

/*
 * 峰值受限的可变码率下本帧定点 QP 的修正量（1/64 QP）：正数使 QP 变大、码率变小，
 * 照 MPP 的 rc_model_v2.c 的 calc_vbr_ratio 写。三项相加：
 * - 上一帧的位数偏差：差额先乘 32 再除以目标位数，花多了则乘 64；
 * - 瞬时码率的变化：按两者与峰值之比查对数表，码率高于平均且仍在上升时放大 6 倍，
 *   码率不升而平均高于上一次时放大 3 倍，其余情形不计；
 * - 瞬时码率与平均码率的偏差：按峰值码率的 1/16 为单位。
 * 按两个窗口之和算出的 I 帧与 P 帧位数比超过 640 时，前两项再各截到 ±32，避免一次
 * 改动过大。这里没有水位一项，水位只用于低延迟模式。
 *
 * 与 MPP 不同：上一帧的目标位数作分母时按 1 算，MPP 在它为 0 时除 0；中间量与状态
 * 都用 64 位整数。
 */
int32_t
venc_rc_ratio_vbr (const VENC_RC_STATE *State)
{
   int64_t Tb;
   int64_t Mx;
   int64_t Ins;
   int64_t PreIns;
   int64_t Pt;
   int64_t Pr;
   int64_t D5;
   int64_t I1;
   int64_t I2;
   int64_t Bd;
   int64_t InsR;
   int64_t Bps;

   Tb = State->MeanBps;
   Mx = State->PeakBps;
   Ins = State->InsBps;
   PreIns = State->LastInsBps;
   Pt = (State->PreTargetBits > 0) ? State->PreTargetBits : 1;
   Pr = State->PreRealBits;

   Bd = (Pt > Pr) ? 32 * (Pr - Pt) / Pt : 64 * (Pr - Pt) / Pt;

   /* 下标按峰值的 1/32 为单位算，与固定码率按目标算的写法不同。 */
   D5 = Mx >> 5;
   I1 = clip64(Ins / D5, 0, 63);
   I2 = clip64(PreIns / D5, 0, 63);
   InsR = rc_tab_lnx[I1] - rc_tab_lnx[I2];

   if (Ins > Tb && Ins > PreIns)
      InsR = 6 * InsR;
   else if (Ins <= PreIns && Tb > PreIns)
      InsR = 3 * InsR;
   else
      InsR = 0;

   Bd = clip64(Bd, -128, 256);
   InsR = clip64(InsR, -128, 256);

   Bps = 3 * (Ins - Tb) / (Mx >> 4);
   Bps = clip64(Bps, -16, 32);

   if (i_scale_of(State) > 640) {
      Bd = clip64(Bd, -16, 32);
      InsR = clip64(InsR, -16, 32);
   }

   return (int32_t)(Bd + InsR + Bps);
}

/*
 * 单帧超标重编时固定码率的定点 QP 修正量（1/64 QP）：参照 MPP rc_model_v2.c 的
 * reenc_calc_cbr_ratio 与 bits_model_preset。
 * 当第一遍编码的实际位数远超本帧目标位数（例如高熵画面上首帧 IDR 按自然场景查表取低
 * 帧 QP，而硬件行级码率控制受 rc_qp_range 限制仅能在帧 QP 附近小幅上调）时，单遍输出
 * 会突破码率窗口预算。因此，以第一遍实际位数代入码率窗口与虚拟缓冲水位重新计算修正量，
 * 用于在同一帧重编前提升帧 QP。
 *
 * 与 MPP 不同：不读取内核未交回的 madi 统计（对应浮点 log 分支不执行）；目标位数或
 * 实际位数为 0 时分母取 1，避免除零；中间量统一使用 64 位有符号整数避免溢出。
 */
int32_t
venc_rc_reenc_ratio_cbr (const VENC_RC_STATE *State, int64_t TargetBits,
                         int64_t RealBits, uint32_t FrameType)
{
   int64_t Tb;
   int64_t PreIns;
   int64_t Ins;
   int64_t PresetWatl;
   int64_t WaterLevel;
   int64_t Denom;
   int64_t I1;
   int64_t I2;
   int64_t Bd;
   int64_t InsR;
   int64_t Bps;
   int64_t Wl;

   Tb = State->MeanBps;
   PreIns = State->StatSum / VENC_RC_STATS_TIME;
   Ins = (State->StatSum - State->StatBits[State->StatPos] + RealBits) /
         VENC_RC_STATS_TIME;

   PresetWatl = clip64(State->WatlCommit + TargetBits - State->BitPerFrame,
                       0, State->WatlThrd - State->BitPerFrame);
   WaterLevel = PresetWatl + RealBits - TargetBits;
   if (WaterLevel > State->WatlThrd)
      WaterLevel = State->WatlThrd - State->BitPerFrame;
   if (WaterLevel < 0)
      WaterLevel = 0;

   if (TargetBits > RealBits) {
      Denom = (RealBits > 0) ? RealBits : 1;
      Bd = 32 * (RealBits - TargetBits) / Denom;
   } else {
      Denom = (TargetBits > 0) ? TargetBits : 1;
      Bd = 32 * (RealBits - TargetBits) / Denom;
   }

   I1 = clip64(Ins * 32 / Tb, 0, 63);
   I2 = clip64(PreIns * 32 / Tb, 0, 63);
   InsR = rc_tab_lnx[I1] - rc_tab_lnx[I2];

   if (PreIns < Ins && Tb != PreIns) {
      InsR = clip64(6 * InsR, -192, 256);
   } else if (FrameType == VENC_RC_FRAME_I) {
      InsR = clip64(3 * InsR, -192, 256);
   } else {
      InsR = 0;
   }

   Bd = clip64(Bd, -128, 256);
   Bps = clip64(96 * (Ins - Tb) / Tb, -32, 32);
   Wl = clip64(32 * (WaterLevel - State->WatlBase) / State->WatlBase, -32, 32);

   return (int32_t)(Bd + InsR + Bps + Wl);
}

/*
 * 单帧超标重编时可变码率的定点 QP 修正量（1/64 QP）：参照 MPP rc_model_v2.c 的
 * reenc_calc_vbr_ratio 与 reenc_calc_super_frm_ratio。
 * 低延迟模式下若实际位数达到或超过单帧上限 FrameCap，按超大帧分支计算修正量；其余情形
 * 按实际位数相对目标与峰值的偏离计算修正量。
 */
int32_t
venc_rc_reenc_ratio_vbr (const VENC_RC_STATE *State, int64_t TargetBits,
                         int64_t RealBits)
{
   int64_t Tb;
   int64_t Mx;
   int64_t PreIns;
   int64_t Ins;
   int64_t Denom;
   int64_t D5;
   int64_t I1;
   int64_t I2;
   int64_t Bd;
   int64_t InsR;
   int64_t Bps;

   if (State->FrameCap > 0 && RealBits >= State->FrameCap) {
      Denom = (TargetBits > 0) ? TargetBits : 1;
      return (int32_t)clip64(
         160 * (4 * (RealBits - State->FrameCap) / Denom), 128, 640);
   }

   Tb = State->MeanBps;
   Mx = State->PeakBps;
   PreIns = State->StatSum / VENC_RC_STATS_TIME;
   Ins = (State->StatSum - State->StatBits[State->StatPos] + RealBits) /
         VENC_RC_STATS_TIME;

   if (TargetBits <= RealBits) {
      Denom = (TargetBits > 0) ? TargetBits : 1;
      Bd = 32 * (RealBits - TargetBits) / Denom;
   } else {
      Denom = (RealBits > 0) ? RealBits : 1;
      Bd = 32 * (RealBits - TargetBits) / Denom;
   }

   D5 = Mx >> 5;
   I1 = clip64(Ins / D5, 0, 63);
   I2 = clip64(PreIns / D5, 0, 63);
   if (PreIns < Ins && Tb < Ins)
      InsR = clip64(6 * (rc_tab_lnx[I1] - rc_tab_lnx[I2]), -192, 256);
   else
      InsR = 0;

   Bd = clip64(Bd, -128, 256);
   Bps = clip64(96 * (Ins - Tb) / Tb, -32, 32);

   return (int32_t)(Bd + InsR + Bps);
}

/*
 * 帧开始：按状态与本帧类型写出一帧的决定，不改状态。
 *
 * 与 MPP 的对应：MPP 每帧先调 rc_model_v2_start，写表之前再调 rc_model_v2_hal_start；
 * 这里把两步合成一步，因为两步都只读状态。两步之间要带过去的中间量——本帧的修正量、
 * I 帧附加修正的新值、本帧之后的定点 QP、低延迟的加量——经出参交给帧结束。作业失败
 * 要重编同一帧时不调帧结束，再调一次本函数得到相同的决定。
 *
 * 两处按 0 处理：MPP 求 P 帧与 I 帧的宏块 QP 下限要看硬件的运动与纹理统计，这两项不在
 * 内核交回的寄存器里，统计为 0 时下限就是该类型帧的配置下限；I 帧再减的 QP 差要看
 * madi 统计，按 0 查表得 7，配置已保证 QP 差不大于 7，所以直接减配置值。
 *
 * 低延迟模式没有重编，上一帧超过单帧上限时留下的 QP 加量由本函数加到起点 QP 上，
 * 替 MPP 只在重编时用的加量。
 *
 * 出参的 Qp 落在 QpMin 与 QpMax 之间，可以直接交给码率段取寄存器值。
 */
uint32_t
venc_rc_frame_start (const VENC_RC_STATE *State, uint32_t FrameType,
                     VENC_RC_FRAME *Out, VENC_RC_ERROR *Err)
{
   int64_t  QMin;
   int64_t  QMax;
   int64_t  QMin64;
   int64_t  QMax64;
   int64_t  Nir;
   int64_t  Ratio;
   int64_t  Target;
   int64_t  Ins;
   int64_t  Start;
   int64_t  Cur;
   int64_t  Qs;
   int64_t  Qt;
   int64_t  T;
   int64_t  Pi;

   clear_err(Err);
   if (State == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "state", 0u);
   if (Out == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "out", 0u);

   /* 之后的拒绝都使出参全 0。 */
   memset(Out, 0, sizeof(*Out));

   /* 状态的守卫：没有初始化过的状态在这里拦下，其后的步骤不再核。 */
   if (State->Mode > VENC_RC_MODE_LOW_DELAY_VBR)
      return reject(Err, VENC_RC_REJ_INPUT, "state.mode", State->Mode);
   if (State->Mode != VENC_RC_MODE_CQP &&
       (State->StatLen == 0u || State->StatLen > VENC_RC_STAT_MAX ||
        State->GopLen < 2u))
      return reject(Err, VENC_RC_REJ_INPUT, "state.stat_len", State->StatLen);

   if (FrameType > VENC_RC_FRAME_P)
      return reject(Err, VENC_RC_REJ_TYPE, "frame.type", FrameType);

   Out->FrameType = FrameType;
   Out->FrameIndex = State->FrameCount;

   if (FrameType == VENC_RC_FRAME_I) {
      QMin = State->QpMinI;
      QMax = State->QpMaxI;
   } else {
      QMin = State->QpMinP;
      QMax = State->QpMaxP;
   }

   /* 固定 QP：帧 QP 与宏块 QP 的上下限都取同一个值，其余出参保持 0。 */
   if (State->Mode == VENC_RC_MODE_CQP) {
      Start = State->QpInit;
      if (FrameType == VENC_RC_FRAME_I)
         Start -= State->QpDeltaIp;
      if (Start < 0)
         Start = 0;
      Out->Qp = Out->QpMin = Out->QpMax = (uint32_t)Start;
      return VENC_RC_OK;
   }

   Out->RcEnable = 1u;

   /* 上一帧是 I 帧时重算 I 帧附加修正，否则沿用状态里的值。 */
   Nir = State->NextIRatio;
   if (State->LastFrameType == VENC_RC_FRAME_I)
      Nir = venc_rc_next_i_ratio(State);

   /* 首个 I 帧没有上一帧，只分配目标位数，不加修正。 */
   Ratio = 0;
   if (State->FirstFrame == 0u) {
      Ratio = (State->Mode == VENC_RC_MODE_CBR) ?
              venc_rc_ratio_cbr(State) : venc_rc_ratio_vbr(State);
   }

   Target = venc_rc_alloc_bits(State, FrameType);

   /* 码率窗口下次覆盖最旧的一格，所以把这一格的位数换成目标位数再除以窗口秒数。 */
   Ins = (State->StatSum - State->StatBits[State->StatPos] + Target) /
         VENC_RC_STATS_TIME;

   QMin64 = QMin * 64;
   QMax64 = QMax * 64;

   if (State->FirstFrame == 1u && FrameType == VENC_RC_FRAME_I) {
      /* 首个 I 帧：起点 QP 取配置，自动时按目标位数与块数查表；本帧之后的定点 QP
       * 是它加上 I 帧与 P 帧的 QP 差，截到本类型帧的范围。 */
      Qt = (State->QpInit >= 0) ? (int64_t)State->QpInit :
           (int64_t)venc_rc_first_qp(Target, State->Mbs16);
      Start = Qt;
      Cur = clip64((Qt + State->QpDeltaIp) * 64, QMin64, QMax64);
   } else {
      Qs = State->CurScaleQp + Ratio;
      if (FrameType == VENC_RC_FRAME_I) {
         /* 上一个 I 帧的 QP 与本次按 0.3 : 0.7 或 1 : 1 加权：本次高于 35 而上一个
          * I 帧不高于 33 时偏重本次，其余取两者的平均。 */
         Qs = clip64(Qs, QMin64, QMax64);
         T = (Qs + Nir) >> 6;
         Pi = State->PreIQp;
         Start = (T >= 35 && Pi <= 33) ? (Pi * 307 + T * 717) >> 10 :
                 (Pi + T) >> 1;
         if (State->QpDeltaIp != 0)
            Start -= (State->QpDeltaIp < 7) ? State->QpDeltaIp : 7;
         Start = clip64(Start, QMin, QMax);
         Cur = Qs;
      } else {
         Qs = clip64(Qs, QMin64, QMax64);
         Cur = Qs;
         Start = clip64(Qs >> 6, QMin, QMax);
      }
      Start = clip64(Start, QMin, VENC_RC_QP_MAX);
   }

   /* 低延迟的加量承接上一帧超过单帧上限的部分，加完再截到本类型帧的范围。 */
   Start = clip64(Start + State->QpPenalty, QMin, QMax);

   Out->Qp = (uint32_t)Start;
   Out->QpMin = (uint32_t)QMin;
   Out->QpMax = (uint32_t)QMax;
   Out->TargetBits = Target;
   Out->InsBps = Ins;
   Out->Ratio = (int32_t)Ratio;
   Out->NextIRatio = (int32_t)Nir;
   Out->CurScaleQp = (int32_t)Cur;
   Out->Penalty = State->QpPenalty;

   return VENC_RC_OK;
}

/*
 * 单帧超标重编判定与 QP 重算：参照 MPP rc_model_v2.c 的 check_super_frame、
 * check_re_enc、rc_model_v2_check_reenc 与 rc_model_v2_hal_start。
 *
 * 只读 State：当第一遍编码结果同时超过本帧超标阈值（I 帧为目标位数的 1.5 倍、P 帧为
 * 3 倍，或低延迟模式下达到单帧上限）与窗口速率偏离门限时，按重编修正量重算本帧的
 * 帧 QP 与定点 QP，并将 *OutReencode 置 1；若重算后的帧 QP 未高于第一遍（例如已达
 * QpMax），则不再触发无效重编。
 */
uint32_t
venc_rc_reencode (const VENC_RC_STATE *State, VENC_RC_FRAME *Frame,
                  const VENC_RC_RESULT *Result, uint32_t *OutReencode,
                  VENC_RC_ERROR *Err)
{
   int64_t Real;
   int64_t Target;
   int64_t BitThr;
   int64_t PreIns;
   int64_t Ins;
   int64_t QMin;
   int64_t QMax;
   int64_t QMin64;
   int64_t QMax64;
   int64_t Cur;
   int64_t Qs;
   int64_t T;
   int64_t Pi;
   int64_t Start;
   int32_t ReencRatio;
   int     Need;

   clear_err(Err);
   if (State == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "state", 0u);
   if (Frame == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "frame", 0u);
   if (Result == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "result", 0u);
   if (OutReencode == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "reencode", 0u);

   *OutReencode = 0u;

   if (State->Mode > VENC_RC_MODE_LOW_DELAY_VBR)
      return reject(Err, VENC_RC_REJ_INPUT, "state.mode", State->Mode);
   if (State->Mode != VENC_RC_MODE_CQP &&
       (State->StatLen == 0u || State->StatLen > VENC_RC_STAT_MAX ||
        State->GopLen < 2u))
      return reject(Err, VENC_RC_REJ_INPUT, "state.stat_len", State->StatLen);

   if (Frame->FrameIndex != State->FrameCount)
      return reject(Err, VENC_RC_REJ_ORDER, "frame.index", Frame->FrameIndex);
   if (Frame->FrameType > VENC_RC_FRAME_P)
      return reject(Err, VENC_RC_REJ_TYPE, "frame.type", Frame->FrameType);
   if (Result->FrameBits > VENC_RC_FRAME_BITS_MAX)
      return reject(Err, VENC_RC_REJ_BITS, "result.frame_bits",
                    Result->FrameBits);

   if (State->Mode == VENC_RC_MODE_CQP || Frame->RcEnable == 0u)
      return VENC_RC_OK;

   Real = (int64_t)Result->FrameBits;
   Target = Frame->TargetBits;
   BitThr = (Frame->FrameType == VENC_RC_FRAME_I) ? (3 * Target / 2) :
            (3 * Target);
   PreIns = State->StatSum / VENC_RC_STATS_TIME;
   Ins = (State->StatSum - State->StatBits[State->StatPos] + Real) /
         VENC_RC_STATS_TIME;

   Need = 0;
   if (State->FrameCap > 0 && Real >= State->FrameCap) {
      Need = 1;
   } else if (Real > BitThr) {
      if (State->Mode == VENC_RC_MODE_CBR) {
         if (Ins - PreIns > State->MeanBps / 20 &&
             (Ins > State->MeanBps + State->MeanBps / 10 ||
              Ins < State->MeanBps - State->MeanBps / 10))
            Need = 1;
      } else {
         if (Ins > State->PeakBps - (State->PeakBps >> 3) &&
             Ins - PreIns > State->PeakBps / 20)
            Need = 1;
      }
   }
   if (!Need)
      return VENC_RC_OK;

   ReencRatio = (State->Mode == VENC_RC_MODE_CBR) ?
                venc_rc_reenc_ratio_cbr(State, Target, Real, Frame->FrameType) :
                venc_rc_reenc_ratio_vbr(State, Target, Real);

   if (Frame->FrameType == VENC_RC_FRAME_I) {
      QMin = State->QpMinI;
      QMax = State->QpMaxI;
   } else {
      QMin = State->QpMinP;
      QMax = State->QpMaxP;
   }
   QMin64 = QMin * 64;
   QMax64 = QMax * 64;

   if (State->FirstFrame == 1u && Frame->FrameType == VENC_RC_FRAME_I) {
      Cur = clip64((int64_t)Frame->CurScaleQp + ReencRatio, QMin64, QMax64);
      Start = clip64((Cur >> 6) - State->QpDeltaIp, QMin, QMax);
   } else if (Frame->FrameType == VENC_RC_FRAME_I) {
      Qs = clip64((int64_t)State->CurScaleQp + ReencRatio, QMin64, QMax64);
      T = (Qs + Frame->NextIRatio) >> 6;
      Pi = State->PreIQp;
      Start = (T >= 35 && Pi <= 33) ? ((Pi * 307 + T * 717) >> 10) :
              ((Pi + T) >> 1);
      Start = clip64(Start, QMin, QMax);
      Cur = Frame->CurScaleQp;
   } else {
      Cur = clip64((int64_t)State->CurScaleQp + ReencRatio, QMin64, QMax64);
      Start = clip64(Cur >> 6, QMin, QMax);
   }
   Start = clip64(Start + Frame->Penalty, QMin, QMax);

   if (Start <= (int64_t)Frame->Qp) {
      int64_t Thr = (State->FrameCap > 0 && Real >= State->FrameCap) ?
                    State->FrameCap : BitThr;
      int64_t Add = (Real > Thr * 2) ? 3 : ((Real > Thr * 3 / 2) ? 2 : 1);

      Start = clip64((int64_t)Frame->Qp + Add, QMin, QMax);
   }
   if (Start <= (int64_t)Frame->Qp)
      return VENC_RC_OK;

   Frame->Qp = (uint32_t)Start;
   Frame->Ratio = ReencRatio;
   Frame->CurScaleQp = (int32_t)Cur;
   *OutReencode = 1u;

   return VENC_RC_OK;
}

/*
 * 帧结束：把本帧的实际位数计入三个窗口与水位，提交帧开始算好的中间量，推进状态。
 * 作业完成之后调用；作业失败要重编同一帧时不调本函数，再调一次帧开始。
 *
 * 与 MPP 的对应：MPP 在帧结束时先调 rc_model_v2_hal_end 记下本帧的定点 QP，再调
 * rc_model_v2_end 推进模型；这里把两步合成一步。MPP 的码率窗口每帧先按目标位数
 * 预置一格、再按实际位数更新同一格，本库没有预置（帧开始只读状态），在帧结束时一次
 * 把最旧的一格换成实际位数、写位置前移一格、和随之更新，与预置加更新的结果相同。
 * 三个窗口的位置都是下一帧要覆盖的格，所以位置所指的那一格就是最旧的一格。
 *
 * 低延迟模式不重编：MPP 在实际位数超过单帧上限时重编并给这一帧加 QP，这里把同样的
 * 三档加量留给下一帧的帧开始（状态里的 QpPenalty）。平均 QP 只供调用方诊断，不参与
 * QP 的判定。
 *
 * 所有拒绝都在改状态之前判，所以被拒时状态不动。序号与状态的帧数比较，可以拦下交错
 * 调用两个状态与漏调帧开始两种情形。
 */
uint32_t
venc_rc_frame_end (VENC_RC_STATE *State, const VENC_RC_FRAME *Frame,
                   const VENC_RC_RESULT *Result, VENC_RC_ERROR *Err)
{
   int64_t  Real;
   int64_t  Cap;
   int32_t  Cur;
   int32_t  Pen;

   clear_err(Err);
   if (State == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "state", 0u);
   if (Frame == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "frame", 0u);
   if (Result == NULL)
      return reject(Err, VENC_RC_REJ_INPUT, "result", 0u);

   /* 状态的守卫与帧开始相同：没有初始化过的状态在这里拦下。 */
   if (State->Mode > VENC_RC_MODE_LOW_DELAY_VBR)
      return reject(Err, VENC_RC_REJ_INPUT, "state.mode", State->Mode);
   if (State->Mode != VENC_RC_MODE_CQP &&
       (State->StatLen == 0u || State->StatLen > VENC_RC_STAT_MAX ||
        State->GopLen < 2u))
      return reject(Err, VENC_RC_REJ_INPUT, "state.stat_len", State->StatLen);

   if (Frame->FrameIndex != State->FrameCount)
      return reject(Err, VENC_RC_REJ_ORDER, "frame.index", Frame->FrameIndex);
   if (Frame->FrameType > VENC_RC_FRAME_P)
      return reject(Err, VENC_RC_REJ_TYPE, "frame.type", Frame->FrameType);
   if (Result->FrameBits > VENC_RC_FRAME_BITS_MAX)
      return reject(Err, VENC_RC_REJ_BITS, "result.frame_bits",
                    Result->FrameBits);

   /* 平均 QP 向下取整，没有块时为 0；上一帧的帧 QP 取决定里的值。 */
   State->MeanQp = (Result->QpBlocks != 0u) ?
                   Result->QpSum / Result->QpBlocks : 0u;
   State->LastQp = Frame->Qp;

   /* 固定 QP 不推进模型：其余量在初始化时就是 0，一直保持。 */
   if (State->Mode == VENC_RC_MODE_CQP) {
      State->FrameCount++;
      return VENC_RC_OK;
   }

   Real = (int64_t)Result->FrameBits;

   /* 帧开始写下的定点 QP 已截到本类型帧的范围，非负，右移 6 位即取整数部分。 */
   Cur = Frame->CurScaleQp;
   if (Frame->FrameType == VENC_RC_FRAME_I)
      State->PreIQp = Cur >> 6;
   else
      State->PrePQp = Cur >> 6;

   State->CurScaleQp = Cur;
   State->NextIRatio = Frame->NextIRatio;
   State->LastFrameType = Frame->FrameType;
   State->LastInsBps = Frame->InsBps;
   State->FirstFrame = 0u;

   /* 码率窗口：最旧的一格换成实际位数，和随之更新，再除窗口秒数得瞬时码率。 */
   State->StatSum += Real - State->StatBits[State->StatPos];
   State->StatBits[State->StatPos] = Real;
   State->StatPos = (State->StatPos + 1u) % State->StatLen;
   State->InsBps = State->StatSum / VENC_RC_STATS_TIME;

   /* 水位：超过上限时按上限减去一帧的位数，否则按实际位数累计、按一帧的位数排出。 */
   if (State->WatlCommit + Real > State->WatlThrd)
      State->WatlCommit = State->WatlThrd - State->BitPerFrame;
   else
      State->WatlCommit = State->WatlCommit + Real - State->BitPerFrame;
   if (State->WatlCommit < 0)
      State->WatlCommit = 0;
   /* 判定用的水位截到上限减去一帧的位数：上限是 3 秒的位数，这个上界仍大于 0。 */
   State->StatWatl = clip64(State->WatlCommit, 0,
                            State->WatlThrd - State->BitPerFrame);

   /* 类型窗口：I 帧与 P 帧各一个，同样换掉最旧的一格。 */
   if (Frame->FrameType == VENC_RC_FRAME_I) {
      State->ISum += Real - State->IBits[State->IPos];
      State->IBits[State->IPos] = Real;
      State->IPos = (State->IPos + 1u) % VENC_RC_I_WINDOW;
   } else {
      State->PSum += Real - State->PBits[State->PPos];
      State->PBits[State->PPos] = Real;
      State->PPos = (State->PPos + 1u) % VENC_RC_P_WINDOW;
   }

   State->PreTargetBits = Frame->TargetBits;
   State->PreRealBits = Real;

   /* 低延迟的加量：档位与 MPP 重编时相同，留给下一帧的帧开始加到 QP 上。 */
   Pen = 0;
   Cap = State->FrameCap;
   if (Cap > 0 && Real > Cap) {
      if (Real > 2 * Cap)
         Pen = 3;
      else if (Real > Cap * 3 / 2)
         Pen = 2;
      else
         Pen = 1;
   }
   State->QpPenalty = Pen;

   State->FrameCount++;
   return VENC_RC_OK;
}
