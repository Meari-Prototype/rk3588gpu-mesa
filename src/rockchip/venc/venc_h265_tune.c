/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 编码每一帧的调优段写表。
 *
 * 一次作业就是一张寄存器写表，一帧写一遍。本文件写七段：码率段的预分析部分
 * （0x1040～0x10E0）、参数（0x1700～0x19CC）、帧内预分析（0x1B00～0x1CD4）、
 * RDO（0x2000～0x21E4）、缩放（0x2200～0x2C98）与 OSD（0x3000～0x304C、
 * 0x3080～0x347C）。控制段与基础段、码率段的 QP 调整与偏差阈值（0x1000～
 * 0x103C）由每帧写表的其它部分负责：OSD 的八个地址在那里按普通值 0 写，本文件
 * 不重复。
 *
 * 取值是厂商驱动每帧写出的最终值（只取事实，代码自写）：先按 hal_h265e_vepu580.c
 * 的 vepu580_h265_sobel_cfg、vepu580_h265_rdo_cfg、vepu580_h265_rdo_bias_cfg、
 * vepu580_h265_scl_cfg 与 vepu580_h265_global_cfg_set 的语义，再按厂商每帧最后
 * 无条件执行的调优补丁覆盖（hal_h265e_vepu580_tune.c 的
 * vepu580_h265e_tune_reg_patch）。补丁按场景标志选权重表的一行：厂商的缺省场景
 * （不是 IPC）且静止内容时场景标志为 2、当前帧运动标志为 0，本库固定取这一组，
 * 不做跨帧的运动与纹理统计。
 * - 数值表：缩放表（vepu580_h265_scl_tab）、色度 KLUT 的权重（klut_weight）、帧内
 *   预测与 RDO 的逐 QP λ（lamd_satd_qp、lamd_moda_qp、lamd_modb_qp）、AQ 的阈值
 *   与步长（aq_thd_default、aq_qp_dealt_default）由 venc_tables_import.py 从 MPP
 *   生成（venc_tables_data.c）。缩放表照 MPP 原样导入：每项取正向量化缩放值的
 *   定点倒数 round_half_up(2^16/m)，m 是规范缺省缩放列表（Table 7-6 经式 7-45
 *   映射，m = ScalingFactor），表与这 384 项逐值一致（反量化式为 H.265 的 8-309）。
 * - I 片与 P 片不同的项共一组：RDO 的逐 QP λ（0x1900～0x19CC），I 片取
 *   lamd_moda_qp、P 片取 lamd_modb_qp（vepu580_h265_global_cfg_set 按帧类型选）。
 *   AQ 的阈值与步长厂商也按片类型选表，但 init 缺省把两张表填成同一组，写表同值。
 *   色度 KLUT 的偏移在 gen 里按片类型写 0 与 3，补丁按场景标志覆盖成 0，两片写 0。
 * - 调优补丁覆盖的项（场景标志 2、运动标志 0 的行）：32 与 16 变换块的帧内代价
 *   权重（20、19、18、17、19、21、22、16，末一个 16 是权重行的第 8 个值，落在
 *   第二字的第四字节）、量化偏置（I 片 128、P 片 85）、十一块
 *   自适应判决的 CIME 阈值（跳过块 1、2、4、6）与权重、32/16 块的帧内预分析权重
 *   （31、30）、模式判决的 SAD 阈值（7、15、25）与活动度阈值（4、9、15）、粗细
 *   搜索的倍率（4、8、24、24 与 4、32、128）、细搜索的 SAD 阈值 0、16/32/64 块
 *   的 SAD 阈值 0、帧内 Sobel 的 A、C、D 三组权重（A、C 全 16，D 全 0）。当前帧
 *   运动标志为 0 时，补丁里随这个标志改写的项（分割与涂抹的开关、预测清零、移动
 *   的 λ）保持 gen 的值。
 * - RDO 段：十一块自适应判决的 CIME 阈值帧内 24、48、64，帧间 32、144、300；方差
 *   阈值四组都是 31、400；64 与 32 块的切分阈值 160、96、30、0、1 与减一的 4、11
 *   （32 块 2、3），切分与涂抹的倍率 22、22、6，16 块涂抹的 SAD 阈值 64、32、36、
 *   64；两档帧内预分析的方差阈值 9、4、模式数 5、权重 31、30。
 * - 帧内预分析：17 类的模式序号前九类按 vepu580_h265_sobel_cfg，其余全 0；Sobel
 *   的阈值 64、200（32 块 64、400、8、100、100），逐 QP 权重的 B、D 全 0，E 的
 *   低半 20000、高半 0。
 * - OSD：不叠加，反色的使能与阈值、八个区域的位置、256 色调色板都写 0。
 *
 * 每段按偏移升序追加，段内的保留偏移按可写区段表跳过不写（0x1030～0x103C、
 * 0x1710～0x1718、0x172C、0x1734～0x175C、0x1780～0x17FC、0x18D0～0x18FC、
 * 0x19D0～0x1AFC、0x1B88～0x1BFC、0x21E8～0x21FC、0x300C、0x3050～0x306C、
 * 0x3070～0x307C）；条目由调用方排序、核对与提交。本层不分配内存、不写日志、
 * 没有全局可写状态；入参超出范围时返回原因码，出参给出字段名与取值，由调用方
 * 写拒绝原因。
 */

#include <string.h>

#include "venc_h265.h"
#include "venc_wtab.h"
#include "vepu580_regs.h"

/*
 * 每一段的起点与按 4 字节计的条数（含段内的保留偏移，追加时按可写区段表跳过）。
 * 缩放段的 679 条全部可写（表只到 0x2C94，末一字 0x2C98 补 0）。
 */
#define TUNE_KLUT_BASE       0x1040u
#define TUNE_KLUT_WORDS      41u     /* 0x1040～0x10E0 */
#define TUNE_PARAM_BASE      0x1700u
#define TUNE_PARAM_WORDS     180u    /* 0x1700～0x19CC */
#define TUNE_PRE_BASE        0x1B00u
#define TUNE_PRE_WORDS       118u    /* 0x1B00～0x1CD4 */
#define TUNE_RDO_BASE        0x2000u
#define TUNE_RDO_WORDS       122u    /* 0x2000～0x21E4 */
#define TUNE_OSD_BASE        0x3000u
#define TUNE_OSD_WORDS       20u     /* 0x3000～0x304C */
#define TUNE_PALETTE_BASE    0x3080u
#define TUNE_PALETTE_WORDS   256u    /* 0x3080～0x347C */

/* 段内取值的下标：偏移减去段起点再除以 4。 */
#define KLUT_AT(Reg)   Klut[((Reg) - TUNE_KLUT_BASE) / 4u]
#define PARAM_AT(Reg)  Param[((Reg) - TUNE_PARAM_BASE) / 4u]
#define PRE_AT(Reg)    Pre[((Reg) - TUNE_PRE_BASE) / 4u]
#define RDO_AT(Reg)    Rdo[((Reg) - TUNE_RDO_BASE) / 4u]

static const char *const tune_reason[] = {
   "OK",
   "INPUT",
   "TYPE",
   "QP",
   "BUFFER",
};

static uint32_t
reject (VENC_H265_TUNE_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h265_tune_reason_name (uint32_t Code)
{
   if (Code < VENC_H265_TUNE_REJ_TOTAL)
      return tune_reason[Code];
   return "?";
}

/* 追加一条普通值的条目。表满时转成本层的原因码，Value 是当时的条目数。 */
static uint32_t
put_entry (VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Value,
           VENC_H265_TUNE_ERROR *Err)
{
   VENC_WTAB_ERROR Wtab;

   if (venc_wtab_add(Priv, (uint16_t)Reg, Value, &Wtab) == VENC_WTAB_OK)
      return VENC_H265_TUNE_OK;

   return reject(Err, VENC_H265_TUNE_REJ_BUFFER, "table", Wtab.Value);
}

/*
 * 追加一段里可写的偏移。Values 的下标是 (偏移 − Base) / 4，为 NULL 时全写 0；
 * 段内的保留偏移按头里格式号的可写区段表跳过。
 */
static uint32_t
put_section (VENC_WTAB_PRIV *Priv, uint32_t Base, uint32_t Words,
             const uint32_t *Values, VENC_H265_TUNE_ERROR *Err)
{
   uint32_t I;

   for (I = 0u; I < Words; I++) {
      uint32_t Reg = Base + 4u * I;
      uint32_t Code;

      if (venc_wtab_writable_fmt(Priv->Format, Reg) == 0u)
         continue;

      Code = put_entry(Priv, Reg, (Values != NULL) ? Values[I] : 0u, Err);
      if (Code != VENC_H265_TUNE_OK)
         return Code;
   }

   return VENC_H265_TUNE_OK;
}

/*
 * 帧内预分析的 17 类模式序号（vepu580_h265_sobel_cfg 的 pre_intra_cla0～16）：
 * 每类十个序号，前五个写第一字、后五个写第二字，各占五个六位；cla9～16 全 0。
 */
static const uint8_t pre_intra_cla[17][10] = {
   { 10u, 11u, 12u, 13u, 14u,  9u, 15u,  8u, 16u,  7u },
   { 10u,  9u,  8u,  7u,  6u, 11u,  5u, 12u,  4u, 13u },
   { 18u, 17u, 16u, 15u, 14u, 19u, 13u, 20u, 12u, 21u },
   { 18u, 19u, 20u, 21u, 22u, 17u, 23u, 16u, 24u, 15u },
   { 25u, 26u, 24u, 23u, 22u, 27u, 21u, 28u, 20u, 29u },
   { 27u, 26u, 28u, 29u, 30u, 25u, 31u, 24u, 32u, 23u },
   { 34u, 33u, 32u, 31u, 30u,  2u, 29u,  3u, 28u,  4u },
   { 34u,  2u,  3u,  4u,  5u, 33u,  6u, 32u,  7u, 31u },
   { 10u, 26u, 18u, 34u,  6u, 14u, 22u, 30u,  2u, 24u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
   {  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u,  0u },
};

/*
 * 帧内 Sobel 的逐 QP 权重（vepu580_h265_sobel_cfg 写初值，调优补丁按场景标志 2
 * 覆盖）：A 与 C 的九档补丁后全 16，B 与 D 全 0，E 的低半 20000、高半 0。
 */
static const uint8_t sobel_ac16[9] = {
   16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u,
};

/* 一块 ATF 的十个字（RdoAtfCfg 或 RdoAtfSkipCfg，hal_h265e_vepu580_reg.h）：
 * 第一字是 CIME 前两档（各 12 位），第二字帧内与帧间块是第三档、跳过块是第三与
 * 第四档；其后四个字是四组方差阈值（各两档 12 位）；末四个字是权重（帧内与帧间
 * 块第一字三个八位、跳过块第一字四个，其后三字各三个八位）。 */
static void
atf_block (uint32_t *Out, uint32_t Cime0, uint32_t Cime1, uint32_t Cime2,
           uint32_t Cime3, uint32_t Var0, uint32_t Var1,
           const uint8_t *Wgt, uint32_t Skip)
{
   uint32_t Base;
   uint32_t K;

   Out[0] = Cime0 | (Cime1 << 16);
   Out[1] = Skip ? (Cime2 | (Cime3 << 16)) : Cime2;
   for (K = 0u; K < 4u; K++)
      Out[2u + K] = Var0 | (Var1 << 16);
   if (Skip != 0u) {
      Out[6u] = Wgt[0u] | (Wgt[1u] << 8) | (Wgt[2u] << 16) | (Wgt[3u] << 24);
      Base = 4u;
   } else {
      Out[6u] = Wgt[0u] | (Wgt[1u] << 8) | (Wgt[2u] << 16);
      Base = 3u;
   }
   for (K = 0u; K < 3u; K++) {
      Out[7u + K] = Wgt[Base + 3u * K] |
                    (Wgt[Base + 3u * K + 1u] << 8) |
                    (Wgt[Base + 3u * K + 2u] << 16);
   }
}

/*
 * 码率段的预分析部分。活动度的模式与阈值、AQ 的十六档阈值与步长（两片同值，步长
 * 只有低六位有效）、补丁的模式判决阈值、色度 KLUT 的偏移与二十四笔权重。
 */
static void
klut_section (uint32_t *Klut)
{
   const uint32_t *Thd = venc_h265_aq_threshold();
   const int32_t *Step = venc_h265_aq_step();
   const uint32_t *KlutW = venc_h265_klut_weight();
   uint32_t Value;
   uint32_t I;

   memset(Klut, 0, TUNE_KLUT_WORDS * sizeof(Klut[0]));

   /* 0x1040：活动度的模式 0、阈值 25（vepu580_h265_global_cfg_set，补丁不改）。 */
   KLUT_AT(VENC_580_REG_RC_MADI) =
      venc_reg_field_set(0u, VENC_580_RC_MADI_THD_SHIFT,
                         VENC_580_RC_MADI_THD_MASK, 25u);

   /*
    * 0x1044～0x1050：AQ 的十六档阈值，每档一个字节，第 k 档在 0x1044 + 4 ×
    * (k / 4) 的第 (k % 4) 个字节。0x1054～0x1060：十六档步长，同样一个字节，
    * 只有低六位有效；厂商按片类型选 I/P 两张表，缺省两张相同，两片写同值
    * （负值按六位补码）。
    */
   for (I = 0u; I < VENC_H265_AQ_COUNT; I++) {
      uint32_t Shift = (I % 4u) * 8u;
      uint32_t Reg = 4u * (I / 4u);

      KLUT_AT(VENC_580_REG_RC_AQ_THD0 + Reg) =
         venc_reg_field_set(KLUT_AT(VENC_580_REG_RC_AQ_THD0 + Reg), Shift,
                            0x000000FFu, Thd[I]);
      KLUT_AT(VENC_580_REG_RC_AQ_STEP0 + Reg) =
         venc_reg_field_set(KLUT_AT(VENC_580_REG_RC_AQ_STEP0 + Reg), Shift,
                            0x0000003Fu, (uint32_t)Step[I]);
   }

   /* 0x1070、0x1074：模式判决的 SAD 阈值与活动度阈值，补丁两片都写 7、15、25
    * 与 4、9、15。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_SAD_THD0_SHIFT,
                              VENC_580_RC_MD_SAD_THD0_MASK, 7u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_SAD_THD1_SHIFT,
                              VENC_580_RC_MD_SAD_THD1_MASK, 15u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_SAD_THD2_SHIFT,
                              VENC_580_RC_MD_SAD_THD2_MASK, 25u);
   KLUT_AT(VENC_580_REG_RC_MD_SAD) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_MADI_THD0_SHIFT,
                              VENC_580_RC_MD_MADI_THD0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_MADI_THD1_SHIFT,
                              VENC_580_RC_MD_MADI_THD1_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_RC_MD_MADI_THD2_SHIFT,
                              VENC_580_RC_MD_MADI_THD2_MASK, 15u);
   KLUT_AT(VENC_580_REG_RC_MD_MADI_THD) = Value;

   /*
    * 0x1080：色度 KLUT 的偏移。gen 里 I 片 0、P 片 3，调优补丁按场景标志覆盖：
    * 场景标志 2 的行是 0，两片同值。0x1084～0x10E0：二十四笔权重，表已按 18 位
    * 字段打包，I 片与 P 片同取表头第 0 项起，取到的字整段写进寄存器。
    */
   KLUT_AT(VENC_580_REG_RC_KLUT_OFS) = 0u;
   for (I = 0u; I < VENC_H265_KLUT_WORDS; I++)
      KLUT_AT(VENC_580_REG_RC_KLUT_W0_1 + 4u * I) = KlutW[I];
}

/*
 * 参数段。帧内代价的阈值两片相同；权重与量化偏置取补丁场景标志 2 的一行；运动
 * 搜索的 SQI 阈值与倍率取补丁后的值；帧内预测的逐 QP 权重写 lamd_satd_qp，RDO
 * 的逐 QP 权重按片类型取 lamd_moda_qp 或 lamd_modb_qp。
 */
static void
param_section (uint32_t *Param, uint32_t Intra)
{
   const uint32_t *Satd = venc_h265_lambda_satd();
   const uint32_t *Mode = venc_h265_lambda_mode(Intra);
   uint32_t Value;
   uint32_t I;

   memset(Param, 0, TUNE_PARAM_WORDS * sizeof(Param[0]));

   /* 0x1700～0x170C：32 与 16 变换块的帧内代价阈值都是 2、6、16、36。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_THD0_SHIFT,
                              VENC_580_H265_LVL32_CST_THD0_MASK, 2u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_THD1_SHIFT,
                              VENC_580_H265_LVL32_CST_THD1_MASK, 6u);
   PARAM_AT(VENC_580_H265_REG_LVL32_CST_THD) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_THD2_SHIFT,
                              VENC_580_H265_LVL32_CST_THD2_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_THD3_SHIFT,
                              VENC_580_H265_LVL32_CST_THD3_MASK, 36u);
   PARAM_AT(VENC_580_H265_REG_LVL32_CST_THD1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_THD0_SHIFT,
                              VENC_580_H265_LVL16_CST_THD0_MASK, 2u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_THD1_SHIFT,
                              VENC_580_H265_LVL16_CST_THD1_MASK, 6u);
   PARAM_AT(VENC_580_H265_REG_LVL16_CST_THD) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_THD2_SHIFT,
                              VENC_580_H265_LVL16_CST_THD2_MASK, 16u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_THD3_SHIFT,
                              VENC_580_H265_LVL16_CST_THD3_MASK, 36u);
   PARAM_AT(VENC_580_H265_REG_LVL16_CST_THD1) = Value;

   /*
    * 0x171C～0x1728：两级帧内代价的权重，补丁场景标志 2 的一行八个值 20、19、18、
    * 17、19、21、22、16（两级相同；第二字的第四字节是这一行的第 8 个值）。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT0_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT0_MASK, 20u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT1_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT1_MASK, 19u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT2_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT2_MASK, 18u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT3_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT3_MASK, 17u);
   PARAM_AT(VENC_580_H265_REG_LVL32_CST_WGT) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT4_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT4_MASK, 19u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT5_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT5_MASK, 21u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT6_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT6_MASK, 22u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL32_CST_WGT7_SHIFT,
                              VENC_580_H265_LVL32_CST_WGT7_MASK, 16u);
   PARAM_AT(VENC_580_H265_REG_LVL32_CST_WGT1) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT0_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT0_MASK, 20u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT1_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT1_MASK, 19u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT2_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT2_MASK, 18u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT3_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT3_MASK, 17u);
   PARAM_AT(VENC_580_H265_REG_LVL16_CST_WGT) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT4_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT4_MASK, 19u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT5_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT5_MASK, 21u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT6_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT6_MASK, 22u);
   Value = venc_reg_field_set(Value, VENC_580_H265_LVL16_CST_WGT7_SHIFT,
                              VENC_580_H265_LVL16_CST_WGT7_MASK, 16u);
   PARAM_AT(VENC_580_H265_REG_LVL16_CST_WGT1) = Value;

   /* 0x1730：量化偏置。补丁场景标志 2 的一行：I 片的偏置两片都是 128、P 片 85。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_QUANT_BIAS_I_SHIFT,
                              VENC_580_H265_QUANT_BIAS_I_MASK, 128u);
   Value = venc_reg_field_set(Value, VENC_580_H265_QUANT_BIAS_P_SHIFT,
                              VENC_580_H265_QUANT_BIAS_P_MASK, 85u);
   PARAM_AT(VENC_580_H265_REG_QUANT_BIAS) = Value;

   /*
    * 0x1760：不用 SAD 的模式、用大块与候选清零（补丁把当前帧运动标志为 0 时的
    * 预测清零保持 1）、候选三个。0x1764：粗搜索的三档 MVD 阈值 32、80、128。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_PMV_ZERO_SHIFT,
                              VENC_580_PARAM_MEI_PMV_ZERO_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_PMV_NUM_SHIFT,
                              VENC_580_PARAM_MEI_PMV_NUM_MASK, 3u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_CFG) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MVD_THD0_SHIFT,
                              VENC_580_PARAM_MEI_MVD_THD0_MASK, 32u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MVD_THD1_SHIFT,
                              VENC_580_PARAM_MEI_MVD_THD1_MASK, 80u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MVD_THD2_SHIFT,
                              VENC_580_PARAM_MEI_MVD_THD2_MASK, 128u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_MVD_THD) = Value;

   /* 0x1768、0x176C：粗搜索的四个倍率 4、8、24、24（补丁场景标志 2）。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI0_SHIFT,
                              VENC_580_PARAM_MEI_MULTI0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI1_SHIFT,
                              VENC_580_PARAM_MEI_MULTI1_MASK, 8u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_MULTI0) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI2_SHIFT,
                              VENC_580_PARAM_MEI_MULTI2_MASK, 24u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_MEI_MULTI3_SHIFT,
                              VENC_580_PARAM_MEI_MULTI3_MASK, 24u);
   PARAM_AT(VENC_580_REG_PARAM_MEI_MULTI1) = Value;

   /* 0x1770：细搜索的 SAD 阈值补丁后为 0、两个 MVD 阈值 3 与 8。0x1774：细搜索
    * 的三个倍率 4、32、128（补丁场景标志 2）。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MVD_THD0_SHIFT,
                              VENC_580_PARAM_RIME_MVD_THD0_MASK, 3u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MVD_THD1_SHIFT,
                              VENC_580_PARAM_RIME_MVD_THD1_MASK, 8u);
   PARAM_AT(VENC_580_REG_PARAM_ME_SAD_THD) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MULTI0_SHIFT,
                              VENC_580_PARAM_RIME_MULTI0_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MULTI1_SHIFT,
                              VENC_580_PARAM_RIME_MULTI1_MASK, 32u);
   Value = venc_reg_field_set(Value, VENC_580_PARAM_RIME_MULTI2_SHIFT,
                              VENC_580_PARAM_RIME_MULTI2_MASK, 128u);
   PARAM_AT(VENC_580_REG_PARAM_RIME_MULTI) = Value;

   /* 0x1778：16 与 32 像素块的 SAD 阈值补丁后都是 0。0x177C：64 像素块的 SAD
    * 阈值 0、移动的 λ 1（当前帧运动标志为 0 时补丁不改）。 */
   PARAM_AT(VENC_580_REG_PARAM_ME_SAD_PU64) =
      venc_reg_field_set(0u, VENC_580_PARAM_ME_MOVE_LAMBDA_SHIFT,
                         VENC_580_PARAM_ME_MOVE_LAMBDA_MASK, 1u);

   /* 0x1800～0x18CC：帧内预测的逐 QP 权重五十二个字（lamd_satd_qp，两片相同）。 */
   for (I = 0u; I < VENC_H265_LAMBDA_COUNT; I++)
      PARAM_AT(VENC_580_REG_PARAM_IPRD_WGT + 4u * I) = Satd[I];

   /*
    * 0x1900～0x19CC：RDO 的逐 QP 权重五十二个字，第 q 个字是 QP 为 q 的块的 λ，
    * 按片类型取 lamd_moda_qp（I 片）或 lamd_modb_qp（P 片）。
    */
   for (I = 0u; I < VENC_H265_LAMBDA_COUNT; I++)
      PARAM_AT(VENC_580_REG_PARAM_RDO_LAMBDA + 4u * I) = Mode[I];
}

/* 五个六位模式序号打包一字，低位在前（pre_intra_cla 的两个半字与 Sobel 的 A、C）。 */
static uint32_t
pack_six (const uint8_t *Values, uint32_t Count)
{
   uint32_t Word = 0u;
   uint32_t K;

   for (K = 0u; K < Count; K++)
      Word |= (uint32_t)Values[K] << (6u * K);

   return Word;
}

/*
 * 帧内预分析段。17 类的模式序号照 vepu580_h265_sobel_cfg（cla9～16 全 0）；Sobel
 * 的阈值与逐 QP 权重取补丁后的值：A、C 全 16，B、D 全 0，E 的低半 20000、高半 0
 * （E 的高半位数：16 块两位、32 块九位）。
 */
static void
pre_section (uint32_t *Pre)
{
   uint32_t C;
   uint32_t K;

   memset(Pre, 0, TUNE_PRE_WORDS * sizeof(Pre[0]));

   /* 0x1B00～0x1B84：17 类各两字，第 c 类的基址 0x1B00 + 8 × c。 */
   for (C = 0u; C < 17u; C++) {
      PRE_AT(VENC_580_H265_REG_PRE_INTRA_CLA + 8u * C) =
         pack_six(&pre_intra_cla[C][0], 5u);
      PRE_AT(VENC_580_H265_REG_PRE_INTRA_CLA + 8u * C + 4u) =
         pack_six(&pre_intra_cla[C][5], 5u);
   }

   /* 0x1C00：16 变换块 Sobel 的两档阈值 64、200。 */
   PRE_AT(VENC_580_H265_REG_I16_SOBEL_T) =
      venc_reg_field_set(0u, VENC_580_H265_I16_SOBEL_T0_SHIFT,
                         VENC_580_H265_I16_SOBEL_T0_MASK, 64u);
   PRE_AT(VENC_580_H265_REG_I16_SOBEL_T) =
      venc_reg_field_set(PRE_AT(VENC_580_H265_REG_I16_SOBEL_T),
                         VENC_580_H265_I16_SOBEL_T1_SHIFT,
                         VENC_580_H265_I16_SOBEL_T1_MASK, 200u);

   /* 0x1C04、0x1C08：A 的九档各占一字的前四或后四个六位。 */
   PRE_AT(VENC_580_H265_REG_I16_SOBEL_A) = pack_six(sobel_ac16, 5u);
   PRE_AT(VENC_580_H265_REG_I16_SOBEL_A1) = pack_six(sobel_ac16 + 5u, 4u);

   /* 0x1C0C～0x1C1C：B 的九档全 0。 */

   /* 0x1C20、0x1C24：C 的九档与 A 相同。 */
   PRE_AT(VENC_580_H265_REG_I16_SOBEL_C) = pack_six(sobel_ac16, 5u);
   PRE_AT(VENC_580_H265_REG_I16_SOBEL_C1) = pack_six(sobel_ac16 + 5u, 4u);

   /* 0x1C28～0x1C38：D 的九档全 0。 */

   /* 0x1C3C～0x1C80：E 的九档，低半与高半隔字排，低半 20000、高半 0。 */
   for (K = 0u; K < 9u; K++)
      PRE_AT(VENC_580_H265_REG_I16_SOBEL_E_LOW + 8u * K) = 20000u;

   /* 0x1C84：32 变换块 Sobel 的五档阈值 64、400、8、100、100。 */
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_T0) =
      venc_reg_field_set(0u, VENC_580_H265_I32_SOBEL_T2_SHIFT,
                         VENC_580_H265_I32_SOBEL_T2_MASK, 64u);
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_T0) =
      venc_reg_field_set(PRE_AT(VENC_580_H265_REG_I32_SOBEL_T0),
                         VENC_580_H265_I32_SOBEL_T3_SHIFT,
                         VENC_580_H265_I32_SOBEL_T3_MASK, 400u);
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_T1) =
      venc_reg_field_set(0u, VENC_580_H265_I32_SOBEL_T4_SHIFT,
                         VENC_580_H265_I32_SOBEL_T4_MASK, 8u);
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_T2) =
      venc_reg_field_set(0u, VENC_580_H265_I32_SOBEL_T5_SHIFT,
                         VENC_580_H265_I32_SOBEL_T5_MASK, 100u);
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_T2) =
      venc_reg_field_set(PRE_AT(VENC_580_H265_REG_I32_SOBEL_T2),
                         VENC_580_H265_I32_SOBEL_T6_SHIFT,
                         VENC_580_H265_I32_SOBEL_T6_MASK, 100u);

   /* 0x1C90：A 的五档；0x1C94～0x1C9C：B 的五档全 0。 */
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_A) = pack_six(sobel_ac16, 5u);

   /* 0x1CA0：C 的五档；0x1CA4～0x1CAC：D 的五档全 0。 */
   PRE_AT(VENC_580_H265_REG_I32_SOBEL_C) = pack_six(sobel_ac16, 5u);

   /* 0x1CB0～0x1CD4：E 的五档隔字排，低半 20000、高半 0。 */
   for (K = 0u; K < 5u; K++)
      PRE_AT(VENC_580_H265_REG_I32_SOBEL_E_LOW + 8u * K) = 20000u;
}

/*
 * RDO 段。分割与涂抹的开关打开（当前帧运动标志为 0 时补丁不改）；十一块自适应
 * 判决取补丁后的 CIME 阈值与权重（方差阈值 gen 与补丁一致，都是 31、400 四组）；
 * 切分、倍率与涂抹阈值、两档帧内预分析两片相同。
 */
static void
rdo_section (uint32_t *Rdo)
{
   static const uint8_t wgt_intra[12] = {
      20u, 19u, 18u, 19u, 18u, 17u, 18u, 17u, 17u, 16u, 16u, 16u,
   };
   static const uint8_t wgt_inter[12] = {
      16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u,
   };
   static const uint8_t wgt_b64_skip[13] = {
      16u, 14u, 15u, 16u, 14u, 14u, 15u, 15u, 15u, 16u, 16u, 16u, 16u,
   };
   static const uint8_t wgt_b32_skip[13] = {
      18u, 14u, 14u, 15u, 14u, 14u, 15u, 15u, 15u, 16u, 16u, 16u, 16u,
   };
   static const uint8_t wgt_b16_skip[13] = {
      16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 16u,
   };
   uint32_t Value;

   memset(Rdo, 0, TUNE_RDO_WORDS * sizeof(Rdo[0]));

   /* 0x2000：按切分与涂抹判决。 */
   RDO_AT(VENC_580_H265_REG_RDO_SQI_CFG) =
      venc_reg_field_set(0u, VENC_580_H265_RDO_SEGMENT_EN_SHIFT,
                         VENC_580_H265_RDO_SEGMENT_EN_MASK, 1u);
   RDO_AT(VENC_580_H265_REG_RDO_SQI_CFG) =
      venc_reg_field_set(RDO_AT(VENC_580_H265_REG_RDO_SQI_CFG),
                         VENC_580_H265_RDO_SMEAR_EN_SHIFT,
                         VENC_580_H265_RDO_SMEAR_EN_MASK, 1u);

   /* 0x2004～0x21B8：十一块自适应判决。帧内的 CIME 阈值 24、48、64，帧间 32、
    * 144、300，跳过 1、2、4、6；方差四组 31、400；权重取补丁场景标志 2 的一行。 */
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B64_INTER),
             32u, 144u, 300u, 0u, 31u, 400u, wgt_inter, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B64_SKIP),
             1u, 2u, 4u, 6u, 31u, 400u, wgt_b64_skip, 1u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B32_INTRA),
             24u, 48u, 64u, 0u, 31u, 400u, wgt_intra, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B32_INTER),
             32u, 144u, 300u, 0u, 31u, 400u, wgt_inter, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B32_SKIP),
             1u, 2u, 4u, 6u, 31u, 400u, wgt_b32_skip, 1u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B16_INTRA),
             24u, 48u, 64u, 0u, 31u, 400u, wgt_intra, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B16_INTER),
             32u, 144u, 300u, 0u, 31u, 400u, wgt_inter, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B16_SKIP),
             1u, 2u, 4u, 6u, 31u, 400u, wgt_b16_skip, 1u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B8_INTRA),
             24u, 48u, 64u, 0u, 31u, 400u, wgt_intra, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B8_INTER),
             32u, 144u, 300u, 0u, 31u, 400u, wgt_inter, 0u);
   atf_block(&RDO_AT(VENC_580_H265_REG_RDO_ATF_B8_SKIP),
             1u, 2u, 4u, 6u, 31u, 400u, wgt_b16_skip, 1u);

   /* 0x21BC～0x21C8：64 与 32 块的切分阈值 160、96、30、0、1 与减一的 4、11
    * （32 块 2、3）。 */
   RDO_AT(VENC_580_H265_REG_RDO_SEG_B64_THD0) =
      venc_reg_field_set(0u, VENC_580_H265_RDO_SEG_TH0_SHIFT,
                         VENC_580_H265_RDO_SEG_TH0_MASK, 160u);
   RDO_AT(VENC_580_H265_REG_RDO_SEG_B64_THD0) =
      venc_reg_field_set(RDO_AT(VENC_580_H265_REG_RDO_SEG_B64_THD0),
                         VENC_580_H265_RDO_SEG_TH1_SHIFT,
                         VENC_580_H265_RDO_SEG_TH1_MASK, 96u);

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG_TH2_SHIFT,
                              VENC_580_H265_RDO_SEG_TH2_MASK, 30u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG_TH3_SHIFT,
                              VENC_580_H265_RDO_SEG_TH3_MASK, 0u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG_TH4_SHIFT,
                              VENC_580_H265_RDO_SEG_TH4_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG_TH5_M1_SHIFT,
                              VENC_580_H265_RDO_SEG_TH5_M1_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG_TH6_M1_SHIFT,
                              VENC_580_H265_RDO_SEG_TH6_M1_MASK, 11u);
   RDO_AT(VENC_580_H265_REG_RDO_SEG_B64_THD1) = Value;

   RDO_AT(VENC_580_H265_REG_RDO_SEG_B32_THD0) =
      venc_reg_field_set(0u, VENC_580_H265_RDO_SEG_TH0_SHIFT,
                         VENC_580_H265_RDO_SEG_TH0_MASK, 160u);
   RDO_AT(VENC_580_H265_REG_RDO_SEG_B32_THD0) =
      venc_reg_field_set(RDO_AT(VENC_580_H265_REG_RDO_SEG_B32_THD0),
                         VENC_580_H265_RDO_SEG_TH1_SHIFT,
                         VENC_580_H265_RDO_SEG_TH1_MASK, 96u);

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG_TH2_SHIFT,
                              VENC_580_H265_RDO_SEG_TH2_MASK, 30u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG32_TH3_SHIFT,
                              VENC_580_H265_RDO_SEG32_TH3_MASK, 0u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG32_TH4_SHIFT,
                              VENC_580_H265_RDO_SEG32_TH4_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG32_TH5_M1_SHIFT,
                              VENC_580_H265_RDO_SEG32_TH5_M1_MASK, 2u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SEG32_TH6_M1_SHIFT,
                              VENC_580_H265_RDO_SEG32_TH6_M1_MASK, 3u);
   RDO_AT(VENC_580_H265_REG_RDO_SEG_B32_THD1) = Value;

   /* 0x21CC：切分与涂抹的倍率 22、22、6。0x21D0、0x21D4：16 块涂抹的 SAD 阈值
    * 64、32、36、64。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_CU64_MULTI_SHIFT,
                              VENC_580_H265_RDO_CU64_MULTI_MASK, 22u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_CU32_MULTI_SHIFT,
                              VENC_580_H265_RDO_CU32_MULTI_MASK, 22u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_SMEAR_MULTI_SHIFT,
                              VENC_580_H265_RDO_SMEAR_MULTI_MASK, 6u);
   RDO_AT(VENC_580_H265_REG_RDO_SEG_MULTI) = Value;

   RDO_AT(VENC_580_H265_REG_RDO_SMEAR_THD0) =
      venc_reg_field_set(0u, VENC_580_H265_RDO_SEG_TH0_SHIFT,
                         VENC_580_H265_RDO_SEG_TH0_MASK, 64u);
   RDO_AT(VENC_580_H265_REG_RDO_SMEAR_THD0) =
      venc_reg_field_set(RDO_AT(VENC_580_H265_REG_RDO_SMEAR_THD0),
                         VENC_580_H265_RDO_SEG_TH1_SHIFT,
                         VENC_580_H265_RDO_SEG_TH1_MASK, 32u);

   RDO_AT(VENC_580_H265_REG_RDO_SMEAR_THD1) =
      venc_reg_field_set(0u, VENC_580_H265_RDO_SMEAR_TH2_SHIFT,
                         VENC_580_H265_RDO_SMEAR_TH2_MASK, 36u);
   RDO_AT(VENC_580_H265_REG_RDO_SMEAR_THD1) =
      venc_reg_field_set(RDO_AT(VENC_580_H265_REG_RDO_SMEAR_THD1),
                         VENC_580_H265_RDO_SMEAR_TH3_SHIFT,
                         VENC_580_H265_RDO_SMEAR_TH3_MASK, 64u);

   /* 0x21D8～0x21E4：两档帧内预分析：方差阈值 9、4，模式数 5，权重 31、30。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_PRE_INTRA_VAR0_SHIFT,
                              VENC_580_H265_RDO_PRE_INTRA_VAR0_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_PRE_INTRA_VAR1_SHIFT,
                              VENC_580_H265_RDO_PRE_INTRA_VAR1_MASK, 4u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_PRE_INTRA_MODE_SHIFT,
                              VENC_580_H265_RDO_PRE_INTRA_MODE_MASK, 5u);
   RDO_AT(VENC_580_H265_REG_RDO_PRE_INTRA32) = Value;
   RDO_AT(VENC_580_H265_REG_RDO_PRE_INTRA16) = Value;

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_PRE_INTRA_WGT0_SHIFT,
                              VENC_580_H265_RDO_PRE_INTRA_WGT0_MASK, 31u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_PRE_INTRA_WGT1_SHIFT,
                              VENC_580_H265_RDO_PRE_INTRA_WGT1_MASK, 30u);
   RDO_AT(VENC_580_H265_REG_RDO_PRE_INTRA32_WGT) = Value;
   RDO_AT(VENC_580_H265_REG_RDO_PRE_INTRA16_WGT) = Value;
}

/*
 * 缩放段：前 VENC_H265_SCL_WORDS 个字整段取导入的表（表与规范缺省列表逐值
 * 一致，见 venc_tables_data.c 的注释），末一字 0x2C98 补 0。
 */
static uint32_t
scale_section (VENC_WTAB_PRIV *Priv, VENC_H265_TUNE_ERROR *Err)
{
   const uint32_t *Scl = venc_h265_scl_words();
   uint32_t I;
   uint32_t Code;

   for (I = 0u; I < VENC_H265_SCL_WORDS; I++) {
      Code = put_entry(Priv, VENC_580_H265_REG_SCALE + 4u * I, Scl[I], Err);
      if (Code != VENC_H265_TUNE_OK)
         return Code;
   }

   return put_entry(Priv, VENC_580_H265_REG_SCALE + 4u * VENC_H265_SCL_WORDS,
                    0u, Err);
}

uint32_t
venc_h265_tune_wtab (const VENC_H265_FRAME *In, VENC_WTAB_PRIV *Priv,
                     VENC_H265_TUNE_ERROR *Err)
{
   uint32_t Klut[TUNE_KLUT_WORDS];
   uint32_t Param[TUNE_PARAM_WORDS];
   uint32_t Pre[TUNE_PRE_WORDS];
   uint32_t Rdo[TUNE_RDO_WORDS];
   uint32_t Intra;
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H265_TUNE_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (In == NULL)
      return reject(Err, VENC_H265_TUNE_REJ_INPUT, "frame", 0u);
   if (Priv == NULL)
      return reject(Err, VENC_H265_TUNE_REJ_INPUT, "priv", 0u);
   if (!venc_frame_type_ok(In->FrameType))
      return reject(Err, VENC_H265_TUNE_REJ_TYPE, "frame.type",
                    In->FrameType);
   if (In->Qp > 51u)
      return reject(Err, VENC_H265_TUNE_REJ_QP, "qp", In->Qp);

   /* 帧内帧（IDR 与 I）按 I 片取调优取值，P 帧按 P 片。 */
   Intra = venc_frame_is_intra(In->FrameType);
   klut_section(Klut);
   param_section(Param, Intra);
   pre_section(Pre);
   rdo_section(Rdo);

   Code = put_section(Priv, TUNE_KLUT_BASE, TUNE_KLUT_WORDS, Klut, Err);
   if (Code != VENC_H265_TUNE_OK)
      return Code;

   Code = put_section(Priv, TUNE_PARAM_BASE, TUNE_PARAM_WORDS, Param, Err);
   if (Code != VENC_H265_TUNE_OK)
      return Code;

   Code = put_section(Priv, TUNE_PRE_BASE, TUNE_PRE_WORDS, Pre, Err);
   if (Code != VENC_H265_TUNE_OK)
      return Code;

   Code = put_section(Priv, TUNE_RDO_BASE, TUNE_RDO_WORDS, Rdo, Err);
   if (Code != VENC_H265_TUNE_OK)
      return Code;

   Code = scale_section(Priv, Err);
   if (Code != VENC_H265_TUNE_OK)
      return Code;

   /* OSD：反色的使能与阈值、八个区域的位置、调色板都写 0；八个区域的地址由
    * 控制段与基础段那份写，这里不重复。 */
   Code = put_section(Priv, TUNE_OSD_BASE, TUNE_OSD_WORDS, NULL, Err);
   if (Code != VENC_H265_TUNE_OK)
      return Code;

   return put_section(Priv, TUNE_PALETTE_BASE, TUNE_PALETTE_WORDS, NULL, Err);
}
