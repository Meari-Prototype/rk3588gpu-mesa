/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的序列与帧头参数段（VDPU981）。
 *
 * 本段把序列头与帧头里的图像级参数换成寄存器值：公共与模式的固定值、帧头的
 * 一批开关、量化与量化矩阵、无损、以 8 像素为单位的宽高与补零、超分辨率的步长
 * 与初值，以及插值滤波、复合预测方式与变换方式。字段的位与宽度见
 * vdpu981_regs.h；写进同一寄存器的其它字段由后续各段按位或进来，本段只管自己
 * 的字段。
 *
 * 几处取值的来由：
 *   - 解码方式写 17，与格式号同号；输出不压缩（`out_ec_bypass` = 1）、写运动
 *     矢量（`write_mvs_e` = 1）、按字节对齐，都是参考实现的固定值。
 *   - 无损取跨帧推导的 CodedLossless；preskip_segid 取同一推导的 SegIdPreSkip。
 *     这两项与分段是否启用、delta q 的取值有关，由表面表那一层算一次。
 *   - 变换方式的三位取硬件的码：ONLY_4X4 为 0、LARGEST 为 3（32×32）、SELECT
 *     为 4。SDK 的两位取值 3 不是规范里的方式，按 LARGEST 写。
 *   - 量化矩阵级是不用矩阵时的 0xFF 与 0～15；不用时 SDK 给 0xFF，四位字段
 *     截成 15。
 *   - 以 8 像素为单位的宽与补零用编码宽度：DXVA 的 width 在超分辨率时是放大
 *     后的宽，解码与补零按水平下采样后的宽算；高不受超分辨率影响。
 *   - 错误恢复的方式：DXVA 不给这一位，按 vcodec_av1_frame_error_resilient 推导：
 *     SWITCH 帧与显示的 KEY 帧写 1，use_ref_frame_mvs 为 1 的帧写 0（规范 5.9.2），
 *     其余帧内帧写 1、帧间帧按 primary_ref_frame 是否为 7 写 [推断]。
 *
 * 超分辨率的步长与初值按规范 7.16 的过程算，与主线、MPP 逐项相同：编码宽度
 * down = (放大宽度 × 8 + 分母 / 2) / 分母，不小于 16；两个平面的步长是
 * 14 位定点，初值同在 14 位内按掩码回绕，反向步长是 16 位、供除法用。不缩放时
 * （超分辨率关闭，或编码宽等于放大宽）两个步长与两个反向步长都写
 * RS_SCALE_SUBPEL_BITS（14）、两个初值写 0，与主线 rockchip_vpu981_hw_av1_dec.c
 * 的 rockchip_vpu981_av1_dec_set_superres_params 和 MPP hal_av1d_vdpu.c 的同名
 * 段相同；这时 superres_is_scaled 为 0，硬件不用这几个值 [推断]。缩放分母的寄存器
 * 放分母减 9，不缩放时写 0。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>

#include "vcodec_av1.h"

static const char *const av1_frame_reason[] = {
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
vcodec_av1_frame_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_FRAME_REJ_TOTAL)
      return av1_frame_reason[Code];
   return "?";
}

/* 字段与寄存器的拼接，只为本文件写得短一些。 */
#define FIELD(Reg, Name, Value)                                                \
   vcodec_av1_reg_field(Set, VDPU981_##Reg, VDPU981_##Name##_SHIFT,            \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 不缩放时四个步长字段的取值：两份参考实现都写 RS_SCALE_SUBPEL_BITS。 */
#define AV1_SUPERRES_UNSCALED_STEP 14

/*
 * 超分辨率的步长、初值与反向步长。放大宽度是 DXVA 的 width（超分辨率时它是
 * 放大后的宽），编码宽度由 vcodec_av1_coded_width 给；两者相同就不缩放。
 *
 * 步长与初值的算式见规范 7.16；负数用 C 的除法（向 0 截断），与参考实现相同。
 */
static void
superres_params (const DXVA_PicParams_AV1 *Pp, VCODEC_AV1_REG_SET *Set)
{
   uint32_t Up = Pp->width;
   uint32_t Down = vcodec_av1_coded_width(Pp);
   uint32_t Denom = Pp->superres_denom;
   uint32_t DenomReg = 0u, Scaled = 0u;
   int32_t StepL = AV1_SUPERRES_UNSCALED_STEP;
   int32_t StepC = AV1_SUPERRES_UNSCALED_STEP;
   int32_t InitL = 0, InitC = 0;
   int32_t InvL = AV1_SUPERRES_UNSCALED_STEP;
   int32_t InvC = AV1_SUPERRES_UNSCALED_STEP;

   if (Pp->coding.superres && Up != 0u && Denom >= 9u && Denom <= 16u) {
      DenomReg = Denom - 9u;

      if (Down != Up) {
         int32_t UpL = (int32_t)Up, DownL = (int32_t)Down;
         int32_t UpC = (int32_t)((Up + 1u) >> 1);
         int32_t DownC = (int32_t)((Down + 1u) >> 1);
         int32_t ErrL, ErrC;

         Scaled = 1u;
         StepL = ((DownL << 14) + (UpL / 2)) / UpL;
         StepC = ((DownC << 14) + (UpC / 2)) / UpC;
         ErrL = UpL * StepL - (DownL << 14);
         ErrC = UpC * StepC - (DownC << 14);
         InitL = ((-((UpL - DownL) << 13) + UpL / 2) / UpL
                  + (1 << 7) - ErrL / 2) & 0x3FFF;
         InitC = ((-((UpC - DownC) << 13) + UpC / 2) / UpC
                  + (1 << 7) - ErrC / 2) & 0x3FFF;
         InvL = ((UpL << 14) + (DownL / 2)) / DownL;
         InvC = ((UpC << 14) + (DownC / 2)) / DownC;
      }
   }

   FIELD(REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED, Scaled);
   FIELD(REG_SCALING, SUPERRES_WIDTH, Up);
   FIELD(REG_FRAME_REFS, SCALE_DENOM_MINUS9, DenomReg);
   FIELD(REG_SR_STEP, SR_CHROMA_STEP, StepC);
   FIELD(REG_SR_STEP, SR_LUMA_STEP, StepL);
   FIELD(REG_SR_INIT, SR_CHROMA_INIT, InitC);
   FIELD(REG_SR_INIT, SR_LUMA_INIT, InitL);
   FIELD(REG_SR_STEP_INV, SR_CHROMA_STEP_INV, InvC);
   FIELD(REG_SR_STEP_INV, SR_LUMA_STEP_INV, InvL);
}

uint32_t
vcodec_av1_frame_params (const DXVA_PicParams_AV1 *Pp,
                         const VCODEC_AV1_FRAME *Frame,
                         VCODEC_AV1_REG_SET *Set,
                         VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t FrameType, FrameIsIntra, ErrorResilient, ForceIntegerMv;
   uint32_t TxMode, CodedWidth, WidthCb, HeightCb, WidthPad, HeightPad;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_FRAME_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_FRAME_REJ_POINTER, "pp", 0u);
   if (Frame == NULL)
      return reject(Err, VCODEC_AV1_FRAME_REJ_POINTER, "frame", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_FRAME_REJ_POINTER, "set", 0u);

   FrameType = Pp->format.frame_type;
   FrameIsIntra = (FrameType == VCODEC_AV1_FRAME_TYPE_KEY ||
                   FrameType == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY) ? 1u : 0u;

   /*
    * 错误恢复：推导与依据见 vcodec_av1_frame_error_resilient，与分段段共用。
    */
   ErrorResilient = vcodec_av1_frame_error_resilient(Pp);

   /* 整数运动矢量：帧内帧按规范强制 1（规范 5.9.2 在读完该位之后有
    * `if (FrameIsIntra) force_integer_mv = 1`）；帧间帧只在允许屏幕内容工具时
    * 取 `coding.integer_mv`，不允许时参考实现写 0。 */
   ForceIntegerMv = (FrameIsIntra ||
                     (Pp->coding.screen_content_tools &&
                      Pp->coding.integer_mv)) ? 1u : 0u;

   switch (Pp->coding.tx_mode) {
   case 0u:
      TxMode = 0u;
      break;
   case 1u:
      TxMode = 3u;
      break;
   case 2u:
      TxMode = 4u;
      break;
   default:
      TxMode = 3u;
      break;
   }

   /* 以 8 像素为单位的宽、高与补零的像素数。宽用编码宽度：超分辨率时 DXVA 的
    * width 是放大后的宽，解码与补零按水平下采样后的宽算；高不受超分辨率影响。 */
   CodedWidth = vcodec_av1_coded_width(Pp);
   WidthCb = (CodedWidth + 7u) >> 3;
   HeightCb = (Pp->height + 7u) >> 3;
   WidthPad = ((CodedWidth + 7u) & ~7u) - CodedWidth;
   HeightPad = ((Pp->height + 7u) & ~7u) - Pp->height;

   /* 公共与模式。 */
   FIELD(REG_CONFIG, CFG_CLOCK_GATE, 1u);
   FIELD(REG_MODE, MODE_CODEC, VDPU981_CODEC_AV1);
   FIELD(REG_MODE, MODE_OUT_UNCOMPRESSED, 1u);
   FIELD(REG_MODE, MODE_WRITE_MV, 1u);
   FIELD(REG_MODE, MODE_OUT_BYTE_WORD, 0u);
   FIELD(REG_MODE, MODE_SKIP_MODE, Pp->coding.skip_mode);
   /* 寄存器 50（最大宽、序列 profile）与 56（最大高与总线位宽一组）不写，保持
    * 0：MPP 的寄存器结构里这两个寄存器的字段与寄存器 54、57 的硬件配置字段同为
    * 大写命名，HAL 一个也不赋值，整份结构写下去就是 0；主线不定义这两个寄存器。
    * 入口照可写表仍为它们各发一条值为 0 的条目。 */
   FIELD(REG_AXI, AXI_MAX_BURST, 16u);
   FIELD(REG_AXI, AXI_BUS_WIDTH, 2u);
   FIELD(REG_AXI_QOS, AXI_READ_OUTSTANDING, 64u);
   FIELD(REG_AXI_QOS, AXI_WRITE_OUTSTANDING, 64u);
   FIELD(REG_BUS_MODE, BUS_ERROR_CONCEAL, 0u);
   FIELD(REG_ALIGNMENT, ALIGNMENT, 64u);
   FIELD(REG_APF, APF_THRESHOLD, 8u);
   FIELD(REG_APF, APF_OFF, 0u);

   /* 图像的宽高与补零；参考帧数由参考帧那一段写。 */
   FIELD(REG_PIC_INFO, PIC_HEIGHT_CB, HeightCb);
   FIELD(REG_PIC_INFO, PIC_WIDTH_CB, WidthCb);
   FIELD(REG_CB_LAYOUT, MAX_CB_SIZE,
         Pp->coding.use_128x128_superblock ? 7u : 6u);
   FIELD(REG_CB_LAYOUT, MIN_CB_SIZE, 3u);
   FIELD(REG_CB_LAYOUT, COMP_PRED_FIXED_REF, 0u);
   FIELD(REG_CB_LAYOUT, PIC_HEIGHT_PAD, HeightPad);
   FIELD(REG_CB_LAYOUT, PIC_WIDTH_PAD, WidthPad);

   /* 帧头标志。 */
   FIELD(REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT, ErrorResilient);
   FIELD(REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV, ForceIntegerMv);
   FIELD(REG_FRAME_FLAGS, FLAG_ALLOW_INTRABC, Pp->coding.intrabc);
   FIELD(REG_FRAME_FLAGS, FLAG_ALLOW_SCREEN_CONTENT,
         Pp->coding.screen_content_tools);
   FIELD(REG_FRAME_FLAGS, FLAG_REDUCED_TX_SET, Pp->coding.reduced_tx_set);
   FIELD(REG_FRAME_FLAGS, FLAG_DUAL_FILTER, Pp->coding.dual_filter);
   FIELD(REG_FRAME_FLAGS, FLAG_JOINT_COMPOUND, Pp->coding.jnt_comp);
   FIELD(REG_FRAME_FLAGS, FLAG_ALLOW_FILTER_INTRA, Pp->coding.filter_intra);
   FIELD(REG_FRAME_FLAGS, FLAG_INTRA_EDGE_FILTER,
         Pp->coding.intra_edge_filter);
   FIELD(REG_FRAME_FLAGS, FLAG_TEMPORAL_MVP, Pp->coding.use_ref_frame_mvs);
   FIELD(REG_FRAME_FLAGS, FLAG_ALLOW_INTERINTRA,
         Pp->coding.interintra_compound);
   FIELD(REG_FRAME_FLAGS, FLAG_ALLOW_MASKED_COMPOUND,
         Pp->coding.masked_compound);
   FIELD(REG_FRAME_FLAGS, FLAG_SWITCHABLE_MOTION,
         Pp->coding.switchable_motion_mode);
   FIELD(REG_FRAME_FLAGS, FLAG_SHOW_FRAME, Pp->format.show_frame);
   FIELD(REG_FRAME_FLAGS, FLAG_ALLOW_WARP, Pp->coding.warped_motion);
   FIELD(REG_FRAME_FLAGS, FLAG_NO_CDF_UPDATE, Pp->coding.disable_cdf_update);
   FIELD(REG_FRAME_FLAGS, FLAG_PRESKIP_SEGID, Frame->SegIdPreSkip);

   /* 量化、量化矩阵与无损。差值的符号按补码放进七位字段。 */
   FIELD(REG_DELTA_Q, DELTA_Q_PRESENT, Pp->quantization.delta_q_present);
   FIELD(REG_DELTA_Q, DELTA_Q_RES_LOG, Pp->quantization.delta_q_res);
   FIELD(REG_CDEF_GRAIN, GRAIN_BLACK_WHITE, 0u);
   FIELD(REG_DEPTH_Q, DEPTH_CHROMA_MINUS8, Pp->bitdepth - 8u);
   FIELD(REG_DEPTH_Q, DEPTH_LUMA_MINUS8, Pp->bitdepth - 8u);
   FIELD(REG_DEPTH_Q, BASE_QINDEX, Pp->quantization.base_qindex);
   FIELD(REG_DEPTH_Q, IDR_PIC, FrameIsIntra);
   FIELD(REG_SEG_FLAGS, LOSSLESS, Frame->CodedLossless);
   FIELD(REG_SEG_FLAGS, QP_DELTA_CHROMA_AC,
         (uint32_t)(int32_t)Pp->quantization.u_ac_delta_q);
   FIELD(REG_SEG_FLAGS, QP_DELTA_CHROMA_DC,
         (uint32_t)(int32_t)Pp->quantization.u_dc_delta_q);
   FIELD(REG_SEG_FLAGS, QP_DELTA_LUMA_DC,
         (uint32_t)(int32_t)Pp->quantization.y_dc_delta_q);
   FIELD(REG_QP_DELTA_V_DC, QP_DELTA_V_DC,
         (uint32_t)(int32_t)Pp->quantization.v_dc_delta_q);
   FIELD(REG_QP_DELTA_V_AC, QP_DELTA_V_AC,
         (uint32_t)(int32_t)Pp->quantization.v_ac_delta_q);
   FIELD(REG_QM_LEVEL_Y, QM_LEVEL_Y, Pp->quantization.qm_y);
   FIELD(REG_QM_LEVEL_U, QM_LEVEL_U, Pp->quantization.qm_u);
   FIELD(REG_QM_LEVEL_V, QM_LEVEL_V, Pp->quantization.qm_v);

   /* 插值滤波、高精度运动矢量、复合预测方式与变换方式。 */
   FIELD(REG_CODING, COMP_PRED_MODE, Pp->coding.reference_mode ? 2u : 0u);
   FIELD(REG_CODING, HIGH_PRECISION_MV, Pp->coding.high_precision_mv);
   FIELD(REG_CODING, INTERP_FILTER, Pp->interp_filter);
   FIELD(REG_CODING, TRANSFORM_MODE, TxMode);

   superres_params(Pp, Set);

   return VCODEC_AV1_FRAME_OK;
}
