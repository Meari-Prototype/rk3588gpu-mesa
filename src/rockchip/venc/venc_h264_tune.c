/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264

/*
 * H.264 编码每一帧的调优段写表。
 *
 * 一次作业就是一张寄存器写表，一帧写一遍。本文件写五段：码率与 λ（0x1000～
 * 0x10E0）、参数（0x1700～0x19CC）、RDO（0x2000～0x21E4）、缩放（0x2200～
 * 0x2C98）与 OSD（0x3000～0x347C）。控制段与基础段由 venc_h264_frame.c 写：
 * OSD 的八个地址在那里按普通值 0 写，本文件不重复；看门狗 0x038 也在那里。
 *
 * 取值是厂商驱动每帧写出的最终值（只取事实，代码自写）：先按五个设置函数的语义，
 * 再按厂商每帧最后无条件执行的调优补丁覆盖。补丁按场景标志选权重表的一行：厂商的
 * 缺省场景（不是 IPC）且静止内容时场景标志为 2、当前帧运动标志为 0，本库固定取这
 * 一组，不做跨帧的运动与纹理统计。
 * - 码率：没有码率出参时码率控制、AQ 与 ROI 都不开，九个 QP 调整量与九个偏差阈值
 *   写 0，八个 ROI 区的 QP 下限与上限都写本帧的 QP（开了 ROI 时取 ROI 配置的两个
 *   值）；有码率出参时这三组取它的值（venc_rc_hw_params，照厂商码率控制开时的写法）。
 *   QP 图的模式都写 1。每帧整段写一遍的做法使 AQ 的十六档阈值与步长也要写：阈值两
 *   片相同，步长按 I 片与 P 片各一张表（导入的缺省值）。
 * - 调优补丁覆盖的项：模式判决的 SAD 阈值与活动度阈值（各 4、9、15）、帧内与跳过
 *   两组自适应变换权重、粗搜索与细搜索的 multi 权重，两片相同；P 片的三档自适应
 *   变换权重。当前帧运动标志为 0 时，补丁里随这个标志改写的十二个标量不动。
 * - I 片与 P 片不同的项共六组：色度 KLUT 的偏移（0 与 3）、KLUT 的权重表（从
 *   表头第 0 项与第 4 项起各 24 个字）、AQ 的步长表、量化偏置（I 片 683、P 片
 *   583，P 片的偏置两片都是 171）、自适应变换的三个阈值（1、4、36 与 4、16、
 *   81）、三档自适应变换权重。
 * - 缩放段：前 576 个字整段取导入的表（MPP 的 vepu580_540_h264_flat_scl_tab），
 *   其后 103 个偏移写 0：厂商也只填到表尾，直流量化值与时钟选择保持 0。
 * - OSD：不叠加，反色的使能与阈值、八个区域的开关与位置、256 色调色板都写 0。
 *
 * 每段按偏移升序追加，段内的保留偏移跳过不写；条目由调用方排序、核对与提交。
 * 本层不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参给出
 * 字段名与取值，由调用方写拒绝原因。
 */

#include <string.h>

#include "venc_h264.h"
#include "venc_wtab.h"
#include "vepu580_regs.h"

/*
 * 每一段的起点与按 4 字节计的条数（含段内的保留偏移，追加时按可写区段表跳过）。
 * 缩放段的 679 条全部可写；OSD 的地址 0x3050～0x306C 由控制段与基础段那份写，
 * 所以这里到 0x304C 为止，调色板另起一块。
 */
#define TUNE_RATE_BASE       0x1000u
#define TUNE_RATE_WORDS      57u     /* 0x1000～0x10E0 */
#define TUNE_PARAM_BASE      0x1700u
#define TUNE_PARAM_WORDS     180u    /* 0x1700～0x19CC */
#define TUNE_RDO_BASE        0x2000u
#define TUNE_RDO_WORDS       122u    /* 0x2000～0x21E4 */
#define TUNE_SCALE_BASE      0x2200u
#define TUNE_SCALE_WORDS     679u    /* 0x2200～0x2C98 */
#define TUNE_OSD_BASE        0x3000u
#define TUNE_OSD_WORDS       20u     /* 0x3000～0x304C */
#define TUNE_PALETTE_BASE    0x3080u
#define TUNE_PALETTE_WORDS   256u    /* 0x3080～0x347C */

/* 段内取值的下标：偏移减去段起点再除以 4。 */
#define RATE_AT(Reg)   Rate[((Reg) - TUNE_RATE_BASE) / 4u]
#define PARAM_AT(Reg)  Param[((Reg) - TUNE_PARAM_BASE) / 4u]
#define RDO_AT(Reg)    Rdo[((Reg) - TUNE_RDO_BASE) / 4u]

static const char *const tune_reason[] = {
   "OK",
   "INPUT",
   "TYPE",
   "QP",
   "BUFFER",
};

static uint32_t
reject (VENC_H264_TUNE_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h264_tune_reason_name (uint32_t Code)
{
   if (Code < VENC_H264_TUNE_REJ_TOTAL)
      return tune_reason[Code];
   return "?";
}

/* 追加一条普通值的条目。表满时转成本层的原因码，Value 是当时的条目数。 */
static uint32_t
put_entry (VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Value,
           VENC_H264_TUNE_ERROR *Err)
{
   VENC_WTAB_ERROR Wtab;

   if (venc_wtab_add(Priv, (uint16_t)Reg, Value, &Wtab) == VENC_WTAB_OK)
      return VENC_H264_TUNE_OK;

   return reject(Err, VENC_H264_TUNE_REJ_BUFFER, "table", Wtab.Value);
}

/*
 * 追加一段里可写的偏移。Values 的下标是 (偏移 − Base) / 4，为 NULL 时全写 0；
 * 段内的保留偏移按可写区段表跳过。
 */
static uint32_t
put_section (VENC_WTAB_PRIV *Priv, uint32_t Base, uint32_t Words,
             const uint32_t *Values, VENC_H264_TUNE_ERROR *Err)
{
   uint32_t I;

   for (I = 0u; I < Words; I++) {
      uint32_t Reg = Base + 4u * I;
      uint32_t Code;

      if (venc_wtab_writable(Reg) == 0u)
         continue;

      Code = put_entry(Priv, Reg, (Values != NULL) ? Values[I] : 0u, Err);
      if (Code != VENC_H264_TUNE_OK)
         return Code;
   }

   return VENC_H264_TUNE_OK;
}

/*
 * 码率段。没有码率出参时不按块、不按偏差调整 QP，AQ 也不开；有码率出参时九个
 * 调整量、九个偏差阈值与八个区的 QP 上下限取它的值。八个区的上下限另有一个来源：
 * 固定 QP 而开了 ROI 时取 ROI 配置的两个值，否则取本帧的 QP。其余寄存器仍按厂商的
 * 缺省值写一遍，因为每帧整段写。色度 KLUT 的偏移与权重按片类型分开。
 */
static void
rate_section (uint32_t *Rate, uint32_t Qp, uint32_t Intra,
              const VENC_RC_HW *Rc, const VENC_ROI *Roi)
{
   const int32_t *Thd = venc_h264_aq_threshold();
   const int32_t *Step = venc_h264_aq_step(Intra);
   const uint32_t *Klut = venc_h264_klut_weight(Intra);
   uint32_t RoiMin = (Rc != NULL) ? Rc->RoiQpMin :
                     ((Roi != NULL) ? Roi->AreaQpMin : Qp);
   uint32_t RoiMax = (Rc != NULL) ? Rc->RoiQpMax :
                     ((Roi != NULL) ? Roi->AreaQpMax : Qp);
   uint32_t Value;
   uint32_t I;

   memset(Rate, 0, TUNE_RATE_WORDS * sizeof(Rate[0]));

   /* 0x1030～0x103C：八个区的 QP 下限与上限（码率控制开时取码率出参，固定 QP 且
    * 给了 ROI 时取它的两个上下限，否则取本帧的 QP）；QP 图的模式写 1。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN0_SHIFT,
                              VENC_580_RC_ROI_MIN0_MASK, RoiMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX0_SHIFT,
                              VENC_580_RC_ROI_MAX0_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN1_SHIFT,
                              VENC_580_RC_ROI_MIN1_MASK, RoiMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX1_SHIFT,
                              VENC_580_RC_ROI_MAX1_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN2_SHIFT,
                              VENC_580_RC_ROI_MIN2_MASK, RoiMin);
   RATE_AT(VENC_580_REG_RC_ROI_QP0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX2_SHIFT,
                              VENC_580_RC_ROI_MAX2_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN3_SHIFT,
                              VENC_580_RC_ROI_MIN3_MASK, RoiMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX3_SHIFT,
                              VENC_580_RC_ROI_MAX3_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN4_SHIFT,
                              VENC_580_RC_ROI_MIN4_MASK, RoiMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX4_SHIFT,
                              VENC_580_RC_ROI_MAX4_MASK, RoiMax);
   RATE_AT(VENC_580_REG_RC_ROI_QP1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN5_SHIFT,
                              VENC_580_RC_ROI_MIN5_MASK, RoiMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX5_SHIFT,
                              VENC_580_RC_ROI_MAX5_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN6_SHIFT,
                              VENC_580_RC_ROI_MIN6_MASK, RoiMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX6_SHIFT,
                              VENC_580_RC_ROI_MAX6_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN7_SHIFT,
                              VENC_580_RC_ROI_MIN7_MASK, RoiMin);
   RATE_AT(VENC_580_REG_RC_ROI_QP2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX7_SHIFT,
                              VENC_580_RC_ROI_MAX7_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_QPMAP_MODE_SHIFT,
                              VENC_580_RC_ROI_QPMAP_MODE_MASK, 1u);
   RATE_AT(VENC_580_REG_RC_ROI_QP3) = Value;

   /* 0x1040：活动度的模式 0、阈值 25。 */
   RATE_AT(VENC_580_REG_RC_MADI) =
      venc_reg_field_set(0u, VENC_580_RC_MADI_THD_SHIFT,
                         VENC_580_RC_MADI_THD_MASK, 25u);

   /* 0x1070、0x1074：模式判决的 SAD 阈值与活动度阈值，调优补丁两片都写 4、9、15。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_SAD_THD0_SHIFT,
                              VENC_580_RC_MD_SAD_THD0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_SAD_THD1_SHIFT,
                              VENC_580_RC_MD_SAD_THD1_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_SAD_THD2_SHIFT,
                              VENC_580_RC_MD_SAD_THD2_MASK, 15u);
   RATE_AT(VENC_580_REG_RC_MD_SAD) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_MADI_THD0_SHIFT,
                              VENC_580_RC_MD_MADI_THD0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_MADI_THD1_SHIFT,
                              VENC_580_RC_MD_MADI_THD1_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_MADI_THD2_SHIFT,
                              VENC_580_RC_MD_MADI_THD2_MASK, 15u);
   RATE_AT(VENC_580_REG_RC_MD_MADI_THD) = Value;

   /*
    * 0x1044～0x1050：AQ 的十六档阈值，每档一个字节，第 k 档在 0x1044 + 4 ×
    * (k / 4) 的第 (k % 4) 个字节；I 片与 P 片相同。0x1054～0x1060：十六档步长，
    * 同样一个字节，只有低六位有效；I 片与 P 片各一张表（负值按六位补码写）。
    */
   for (I = 0u; I < VENC_H264_AQ_COUNT; I++) {
      uint32_t Shift = (I % 4u) * 8u;
      uint32_t Reg = 4u * (I / 4u);

      RATE_AT(VENC_580_REG_RC_AQ_THD0 + Reg) =
         venc_reg_field_set(RATE_AT(VENC_580_REG_RC_AQ_THD0 + Reg), Shift,
                            0x000000FFu, (uint32_t)Thd[I]);
      RATE_AT(VENC_580_REG_RC_AQ_STEP0 + Reg) =
         venc_reg_field_set(RATE_AT(VENC_580_REG_RC_AQ_STEP0 + Reg), Shift,
                            0x0000003Fu, (uint32_t)Step[I]);
   }

   /*
    * 0x1080：色度 KLUT 的偏移，I 片 0、P 片 3。0x1084～0x10E0：二十四笔权重，
    * 表已按 18 位字段打包，取到的字整段写进寄存器。
    */
   RATE_AT(VENC_580_REG_RC_KLUT_OFS) = (Intra != 0u) ? 0u : 3u;
   for (I = 0u; I < VENC_H264_KLUT_WORDS; I++)
      RATE_AT(VENC_580_REG_RC_KLUT_W0_1 + 4u * I) = Klut[I];

   /* 0x1000～0x1028：九个 QP 调整量与九个偏差阈值，只在有码率出参时写，否则保持 0。 */
   if (Rc != NULL) {
      RATE_AT(VENC_580_REG_RC_ADJ0) = Rc->Adj[0];
      RATE_AT(VENC_580_REG_RC_ADJ1) = Rc->Adj[1];
      for (I = 0u; I < 9u; I++)
         RATE_AT(VENC_580_REG_RC_BIAS0 + 4u * I) = Rc->Bias[I];
   }
}

/*
 * 参数段。帧内代价的阈值与权重、量化偏置、自适应变换的阈值与权重、运动搜索的
 * SQI 阈值与权重与片类型无关的写同一组值；量化偏置、自适应变换的阈值与三档权重
 * 按片类型分开；帧内预测的逐 QP 权重写 0；λ 表取 λ 表自 QP 加 6 起。
 */
static void
param_section (uint32_t *Param, uint32_t Intra)
{
   const uint32_t *Lambda = venc_h264_lambda_qp();
   uint32_t Value;
   uint32_t I;

   memset(Param, 0, TUNE_PARAM_WORDS * sizeof(Param[0]));

   /* 0x1700～0x1714：4、8、16 三级与色度的帧内代价阈值都是 1、4、9、36。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA4_COST_THD0_SHIFT,
                              VENC_580_PARAM_INTRA4_COST_THD0_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA4_COST_THD1_SHIFT,
                              VENC_580_PARAM_INTRA4_COST_THD1_MASK, 4u);
   PARAM_AT(VENC_580_REG_PARAM_INTRA4_COST_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA4_COST_THD2_SHIFT,
                              VENC_580_PARAM_INTRA4_COST_THD2_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA4_COST_THD3_SHIFT,
                              VENC_580_PARAM_INTRA4_COST_THD3_MASK, 36u);
   PARAM_AT(VENC_580_REG_PARAM_INTRA4_COST_THD2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_THD0_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_THD0_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_THD1_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_THD1_MASK, 4u);
   PARAM_AT(VENC_580_REG_PARAM_CHROMA_COST_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_THD2_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_THD2_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_THD3_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_THD3_MASK, 36u);
   PARAM_AT(VENC_580_REG_PARAM_CHROMA_COST_THD2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_THD0_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_THD0_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_THD1_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_THD1_MASK, 4u);
   PARAM_AT(VENC_580_REG_PARAM_INTRA8_COST_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_THD2_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_THD2_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_THD3_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_THD3_MASK, 36u);
   PARAM_AT(VENC_580_REG_PARAM_INTRA8_COST_THD2) = Value;

   /* 0x1718：十六级块的上侧阈值为 0。 */

   /* 0x171C～0x1724：前三组帧内代价的权重都是 48、60、40、48。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_WGT0_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_WGT0_MASK, 48u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_WGT1_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_WGT1_MASK, 60u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_WGT2_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_WGT2_MASK, 40u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_INTRA8_COST_WGT3_SHIFT,
                              VENC_580_PARAM_INTRA8_COST_WGT3_MASK, 48u);
   PARAM_AT(VENC_580_REG_PARAM_INTRA8_COST_WGT) = Value;
   PARAM_AT(VENC_580_REG_PARAM_INTRA4_COST_WGT) = Value;
   PARAM_AT(VENC_580_REG_PARAM_INTRA16_COST_WGT) = Value;

   /* 0x1728：色度的一组是 36、42、28、32。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_WGT0_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_WGT0_MASK, 36u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_WGT1_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_WGT1_MASK, 42u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_WGT2_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_WGT2_MASK, 28u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_CHROMA_COST_WGT3_SHIFT,
                              VENC_580_PARAM_CHROMA_COST_WGT3_MASK, 32u);
   PARAM_AT(VENC_580_REG_PARAM_CHROMA_COST_WGT) = Value;

   /* 0x1730：量化偏置。P 片的偏置两片都是 171，I 片的偏置 I 片 683、P 片 583。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_QUANT_BIAS_I_SHIFT,
                              VENC_580_PARAM_QUANT_BIAS_I_MASK,
                              (Intra != 0u) ? 683u : 583u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_QUANT_BIAS_P_SHIFT,
                              VENC_580_PARAM_QUANT_BIAS_P_MASK, 171u);
   PARAM_AT(VENC_580_REG_PARAM_QUANT_BIAS) = Value;

   /* 0x1740～0x1744：自适应变换的阈值 I 片 1、4、36，P 片 4、16、81；QP 阈值
    * 45。0x1748、0x174C 的另一组阈值写 0。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_THD0_SHIFT,
                              VENC_580_PARAM_ATR_THD0_MASK,
                              (Intra != 0u) ? 1u : 4u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_THD1_SHIFT,
                              VENC_580_PARAM_ATR_THD1_MASK,
                              (Intra != 0u) ? 4u : 16u);
   PARAM_AT(VENC_580_REG_PARAM_ATR_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_THD2_SHIFT,
                              VENC_580_PARAM_ATR_THD2_MASK,
                              (Intra != 0u) ? 36u : 81u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_THD_QP_SHIFT,
                              VENC_580_PARAM_ATR_THD_QP_MASK, 45u);
   PARAM_AT(VENC_580_REG_PARAM_ATR_THD2) = Value;

   /* 0x1750～0x1758：三档自适应变换的权重，I 片 16、16、16 / 22、21、20 / 20、
    * 18、16（设置函数的值，调优补丁不改 I 片），P 片 22、19、16 / 22、19、18 /
    * 22、19、16（调优补丁场景标志 2 的一行）。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT16_0_SHIFT,
                              VENC_580_PARAM_ATR_WGT16_0_MASK,
                              (Intra != 0u) ? 16u : 22u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT16_1_SHIFT,
                              VENC_580_PARAM_ATR_WGT16_1_MASK,
                              (Intra != 0u) ? 16u : 19u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT16_2_SHIFT,
                              VENC_580_PARAM_ATR_WGT16_2_MASK,
                              (Intra != 0u) ? 16u : 16u);
   PARAM_AT(VENC_580_REG_PARAM_ATR_WGT16) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT8_0_SHIFT,
                              VENC_580_PARAM_ATR_WGT8_0_MASK,
                              (Intra != 0u) ? 22u : 22u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT8_1_SHIFT,
                              VENC_580_PARAM_ATR_WGT8_1_MASK,
                              (Intra != 0u) ? 21u : 19u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT8_2_SHIFT,
                              VENC_580_PARAM_ATR_WGT8_2_MASK,
                              (Intra != 0u) ? 20u : 18u);
   PARAM_AT(VENC_580_REG_PARAM_ATR_WGT8) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT4_0_SHIFT,
                              VENC_580_PARAM_ATR_WGT4_0_MASK,
                              (Intra != 0u) ? 20u : 22u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT4_1_SHIFT,
                              VENC_580_PARAM_ATR_WGT4_1_MASK,
                              (Intra != 0u) ? 18u : 19u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ATR_WGT4_2_SHIFT,
                              VENC_580_PARAM_ATR_WGT4_2_MASK,
                              (Intra != 0u) ? 16u : 16u);
   PARAM_AT(VENC_580_REG_PARAM_ATR_WGT4) = Value;

   /* 0x1760：不用 SAD 的模式、用大块、运动矢量预测清零、候选三个。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_BIG_BLOCK_SHIFT,
                              VENC_580_PARAM_MEI_BIG_BLOCK_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_PMV_ZERO_SHIFT,
                              VENC_580_PARAM_MEI_PMV_ZERO_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_PMV_NUM_SHIFT,
                              VENC_580_PARAM_MEI_PMV_NUM_MASK, 3u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_CFG) = Value;

   /* 0x1764：粗搜索的三档 MVD 阈值 32、80、128。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MVD_THD0_SHIFT,
                              VENC_580_PARAM_MEI_MVD_THD0_MASK, 32u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MVD_THD1_SHIFT,
                              VENC_580_PARAM_MEI_MVD_THD1_MASK, 80u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MVD_THD2_SHIFT,
                              VENC_580_PARAM_MEI_MVD_THD2_MASK, 128u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_MVD_THD) = Value;

   /* 0x1768、0x176C：粗搜索的四个 multi 权重 4、7、20、20（调优补丁场景标志 2）。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI0_SHIFT,
                              VENC_580_PARAM_MEI_MULTI0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI1_SHIFT,
                              VENC_580_PARAM_MEI_MULTI1_MASK, 7u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_MULTI0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI2_SHIFT,
                              VENC_580_PARAM_MEI_MULTI2_MASK, 20u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI3_SHIFT,
                              VENC_580_PARAM_MEI_MULTI3_MASK, 20u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_MULTI1) = Value;

   /* 0x1770：细搜索的 SAD 阈值 50、两个 MVD 阈值 3 与 8。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_ME_SAD_THD_SHIFT,
                              VENC_580_PARAM_ME_SAD_THD_MASK, 50u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MVD_THD0_SHIFT,
                              VENC_580_PARAM_RIME_MVD_THD0_MASK, 3u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MVD_THD1_SHIFT,
                              VENC_580_PARAM_RIME_MVD_THD1_MASK, 8u);
   PARAM_AT(VENC_580_REG_PARAM_ME_SAD_THD) = Value;

   /* 0x1774：细搜索的三个 multi 权重 4、16、64（调优补丁场景标志 2）。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MULTI0_SHIFT,
                              VENC_580_PARAM_RIME_MULTI0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MULTI1_SHIFT,
                              VENC_580_PARAM_RIME_MULTI1_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MULTI2_SHIFT,
                              VENC_580_PARAM_RIME_MULTI2_MASK, 64u);
   PARAM_AT(VENC_580_REG_PARAM_RIME_MULTI) = Value;

   /* 0x1778：16 像素块的 SAD 阈值 2（32 像素块写 0）。0x177C：移动的 λ 1。 */
   PARAM_AT(VENC_580_REG_PARAM_ME_SAD_PU16) =
      venc_reg_field_set(0u, VENC_580_PARAM_ME_SAD_PU16_SHIFT,
                         VENC_580_PARAM_ME_SAD_PU16_MASK, 2u);
   PARAM_AT(VENC_580_REG_PARAM_ME_SAD_PU64) =
      venc_reg_field_set(0u, VENC_580_PARAM_ME_MOVE_LAMBDA_SHIFT,
                         VENC_580_PARAM_ME_MOVE_LAMBDA_MASK, 1u);

   /* 0x1800～0x18CC：帧内预测的逐 QP 权重五十二个字，都写 0。 */

   /* 0x1900～0x19CC：λ 表五十二个字，第 q 个字是 QP 为 q 的块的 λ，取 λ 表的
    * 第 q 加 6 项（λ 表有 58 档，本帧的 QP 不进这里）。 */
   for (I = 0u; I < 52u; I++)
      PARAM_AT(VENC_580_REG_PARAM_RDO_LAMBDA + 4u * I) = Lambda[6u + I];
}

/*
 * RDO 段。自适应变换的帧内与跳过两套代价阈值与权重、切分与涂抹的阈值；两组权重
 * 取调优补丁场景标志 2 的一行（它覆盖设置函数按模式偏置写的值），其余偏移写 0。
 */
static void
rdo_section (uint32_t *Rdo)
{
   uint32_t Value;

   memset(Rdo, 0, TUNE_RDO_WORDS * sizeof(Rdo[0]));

   /* 0x2000：自适应变换打开时按跳过块处理。 */
   RDO_AT(VENC_580_REG_RDO_ATF_PSKIP) = 1u;

   /* 0x20CC～0x20E0：帧内的 CIME 代价阈值 28、44、72，方差阈值 25、64 与 70、100。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_CIME_THD0_SHIFT,
                              VENC_580_RDO_ATF_INTRA_CIME_THD0_MASK, 28u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_CIME_THD1_SHIFT,
                              VENC_580_RDO_ATF_INTRA_CIME_THD1_MASK, 44u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_CIME_THD0) = Value;
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_CIME_THD2) = 72u;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD00_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD00_MASK, 25u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD01_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD01_MASK, 64u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_VAR_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD10_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD10_MASK, 25u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD11_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD11_MASK, 64u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_VAR_THD1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD20_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD20_MASK, 70u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD21_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD21_MASK, 100u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_VAR_THD2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD30_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD30_MASK, 70u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_VAR_THD31_SHIFT,
                              VENC_580_RDO_ATF_INTRA_VAR_THD31_MASK, 100u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_VAR_THD3) = Value;

   /* 0x20E4～0x20F0：帧内的四组权重 22、21、20、21、20、19、20、19、18、16、
    * 16、16。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT00_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT00_MASK, 22u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT01_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT01_MASK, 21u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT02_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT02_MASK, 20u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_WGT0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT10_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT10_MASK, 21u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT11_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT11_MASK, 20u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT12_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT12_MASK, 19u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_WGT1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT20_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT20_MASK, 20u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT21_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT21_MASK, 19u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT22_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT22_MASK, 18u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_WGT2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT30_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT30_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT31_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT31_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_WGT32_SHIFT,
                              VENC_580_RDO_ATF_INTRA_WGT32_MASK, 16u);
   RDO_AT(VENC_580_REG_RDO_ATF_INTRA_WGT3) = Value;

   /* 0x211C～0x2130：跳过的 CIME 代价阈值 10、8、15、25，方差阈值 25、40 与
    * 70、100。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_CIME_THD0_SHIFT,
                              VENC_580_RDO_ATF_SKIP_CIME_THD0_MASK, 10u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_CIME_THD1_SHIFT,
                              VENC_580_RDO_ATF_SKIP_CIME_THD1_MASK, 8u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_CIME_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_CIME_THD2_SHIFT,
                              VENC_580_RDO_ATF_SKIP_CIME_THD2_MASK, 15u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_CIME_THD3_SHIFT,
                              VENC_580_RDO_ATF_SKIP_CIME_THD3_MASK, 25u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_CIME_THD2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD10_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD10_MASK, 25u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD11_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD11_MASK, 40u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_VAR_THD0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD20_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD20_MASK, 25u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD21_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD21_MASK, 40u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_VAR_THD1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD30_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD30_MASK, 70u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD31_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD31_MASK, 100u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_VAR_THD2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD40_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD40_MASK, 70u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_VAR_THD41_SHIFT,
                              VENC_580_RDO_ATF_SKIP_VAR_THD41_MASK, 100u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_VAR_THD3) = Value;

   /* 0x2134～0x2140：跳过的十三个权重都是 16。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT00_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT00_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT01_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT01_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT02_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT02_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT03_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT03_MASK, 16u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_WGT0) = Value;

   /* 0x2138～0x2140：三组各三个 16，第四个字节保留。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT10_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT10_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT11_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT11_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT12_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT12_MASK, 16u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_WGT1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT20_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT20_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT21_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT21_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT22_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT22_MASK, 16u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_WGT2) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT30_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT30_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT31_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT31_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_SKIP_WGT32_SHIFT,
                              VENC_580_RDO_ATF_SKIP_WGT32_MASK, 16u);
   RDO_AT(VENC_580_REG_RDO_ATF_SKIP_WGT3) = Value;
}

/*
 * 缩放段：前 VENC_H264_FLAT_SCL_WORDS 个字整段取导入的表，其后写 0。
 */
static uint32_t
scale_section (VENC_WTAB_PRIV *Priv, VENC_H264_TUNE_ERROR *Err)
{
   const uint32_t *Scl = venc_h264_flat_scl_words();
   uint32_t I;

   for (I = 0u; I < TUNE_SCALE_WORDS; I++) {
      uint32_t Value = (I < VENC_H264_FLAT_SCL_WORDS) ? Scl[I] : 0u;
      uint32_t Code = put_entry(Priv, TUNE_SCALE_BASE + 4u * I, Value, Err);

      if (Code != VENC_H264_TUNE_OK)
         return Code;
   }

   return VENC_H264_TUNE_OK;
}

uint32_t
venc_h264_tune_wtab (const VENC_H264_FRAME *In, VENC_WTAB_PRIV *Priv,
                     VENC_H264_TUNE_ERROR *Err)
{
   uint32_t Rate[TUNE_RATE_WORDS];
   uint32_t Param[TUNE_PARAM_WORDS];
   uint32_t Rdo[TUNE_RDO_WORDS];
   uint32_t Intra;
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H264_TUNE_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (In == NULL)
      return reject(Err, VENC_H264_TUNE_REJ_INPUT, "frame", 0u);
   if (Priv == NULL)
      return reject(Err, VENC_H264_TUNE_REJ_INPUT, "priv", 0u);
   if (!venc_frame_type_ok(In->FrameType))
      return reject(Err, VENC_H264_TUNE_REJ_TYPE, "frame.type",
                    In->FrameType);
   if (In->Qp > 51u)
      return reject(Err, VENC_H264_TUNE_REJ_QP, "qp", In->Qp);

   /* 码率出参的帧 QP 与本帧的 QP 须相同。 */
   if (In->Rc != NULL && In->Rc->PicQp != In->Qp)
      return reject(Err, VENC_H264_TUNE_REJ_QP, "rc.pic_qp", In->Rc->PicQp);

   /* 帧内帧（IDR 与 I）按 I 片取调优取值，P 帧按 P 片。 */
   Intra = venc_frame_is_intra(In->FrameType);
   rate_section(Rate, In->Qp, Intra, In->Rc, In->Roi);
   param_section(Param, Intra);
   rdo_section(Rdo);

   Code = put_section(Priv, TUNE_RATE_BASE, TUNE_RATE_WORDS, Rate, Err);
   if (Code != VENC_H264_TUNE_OK)
      return Code;

   Code = put_section(Priv, TUNE_PARAM_BASE, TUNE_PARAM_WORDS, Param, Err);
   if (Code != VENC_H264_TUNE_OK)
      return Code;

   Code = put_section(Priv, TUNE_RDO_BASE, TUNE_RDO_WORDS, Rdo, Err);
   if (Code != VENC_H264_TUNE_OK)
      return Code;

   Code = scale_section(Priv, Err);
   if (Code != VENC_H264_TUNE_OK)
      return Code;

   /* OSD：反色的使能与阈值、八个区域的开关与位置、调色板都写 0。 */
   Code = put_section(Priv, TUNE_OSD_BASE, TUNE_OSD_WORDS, NULL, Err);
   if (Code != VENC_H264_TUNE_OK)
      return Code;

   return put_section(Priv, TUNE_PALETTE_BASE, TUNE_PALETTE_WORDS, NULL, Err);
}
