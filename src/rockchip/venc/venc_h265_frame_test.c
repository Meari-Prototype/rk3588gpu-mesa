/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * HEVC 编码调优段、每帧控制段与基础段、每帧入口与结果的单测。
 *
 * 数值表：先核导入数据的落点（长度常量、缩放表的首末项与帧内两处的表项、KLUT 的
 * 首末字、三张 λ 表与 AQ 两张表的首末项），再按规范推导抽查平坦缩放的正反量化：
 * 四个位置（m 由规范 Table 7-6 经式 7-45 映射的栅格值给出，表项按
 * round_half_up(2^16/m) 先算再与 MPP 的表比对）。
 *
 * 调优段：I 帧与 P 帧各写一张空表（格式 0x101），核条目数、每条偏移都在 HEVC 的
 * 可写表里、偏移升序不重复；关键寄存器逐个读回（码率段预分析、参数段、帧内预
 * 分析、RDO 段、缩放段与 OSD）；I 帧与 P 帧只有 0x1900～0x19CC 的逐 QP λ 不同。
 *
 * 每帧的控制段与基础段：五组尺寸的字段按参考实现 tmp 的 hevc_frame_ref.py 核
 * （0x310 的块数减一、0x314 的填充、0x300 的 log2 上取整）；1920×1080 的 I 帧与
 * P 帧逐寄存器读回（两个语法寄存器 0x3B4、0x3B8、片头、参考集、地址与地址标志、
 * 运动搜索、码率段的固定 QP 与 ROI 的 QP 上下限）；去块与 SAO、TMVP 关的两条
 * （参数集一包定的三件事）与 POC 按 65536 回绕各一例；写表里不出现 0x304。每帧
 * 写表与调优段合在同一张表核全覆盖（1419 条、venc_wtab_complete 通过）。拒绝
 * 路径逐个核原因码、字段名与取值，并核拒绝时写表不动、Err 为 NULL 时不出错。
 *
 * 每帧的入口与结果：入口把两段合成一张 1419 条的表，IDR 帧的码流开头与
 * venc_h265_write_headers 的输出逐字节相同；IDR 之后接一个 P 帧（POC 1、参考读
 * IDR 的重建帧）；新序列直接给 P 帧按 SEQ 拒绝；入口的每个原因码各一例（空指针、
 * 尺寸、行距、profile、level、码率、预留区、码流容量与指针、基础段的拒绝）；
 * 码率接入：给固定 QP 的决定与不给的写表逐字节相同，CBR 1920×1080 的码率段与
 * venc_rc_hw_params_h265 的出参相同、片头 QP 等于帧 QP；结果判定用 H.264 单测
 * 同一组状态取值（无开发板实测记录，见 test_build_finish 的注释），失败的帧不
 * 推进序列状态；POC 从 65535 回绕到 0；rc_result 把长度与 QpBlocks（编码尺寸里
 * 的 8×8 块数）换成 venc_rc_frame_end 的入参。全部在进程内运行，不访问硬件。
 * 文档：VID-ENC-HEVC
 */

#include <stdio.h>
#include <string.h>

#include "venc_h265.h"
#include "vepu580_regs.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* 调优段写出的条目数：七段里可写偏移的总和（见 venc_h265_tune.c 的段表）。 */
#define TUNE_ENTRY_COUNT 1321u

/* 每帧的控制段与基础段写出的条目数：控制 12、地址 24、基础 39、码率段固定 QP
 * 的 15 与 OSD 八个地址（见 venc_h265_frame.c）。 */
#define FRAME_ENTRY_COUNT 98u

/* 两段合计覆盖 HEVC 可写表的全部偏移。 */
#define TOTAL_ENTRY_COUNT 1419u

/* 1920×1080 的两个语法寄存器（参数集一包的取值，与尺寸无关）。 */
#define SPS_REG_1080P 0x001C0001u
#define PPS_REG_1080P 0x00222D40u

/* 调优段条目的查找：返回下标，找不到返回 -1（查找前须按升序二分也可，条目数小，
 * 线性即可）。 */
static int
find_entry (const VENC_WTAB_PRIV *Priv, uint32_t Reg)
{
   uint32_t I;

   for (I = 0u; I < Priv->Count; I++) {
      if (Priv->Entry[I].Reg == (uint16_t)Reg)
         return (int)I;
   }
   return -1;
}

static uint32_t
get_entry (const VENC_WTAB_PRIV *Priv, uint32_t Reg)
{
   int Idx = find_entry(Priv, Reg);

   return (Idx >= 0) ? Priv->Entry[Idx].Value : 0xDEADu;
}

/* 缩放表第 i 个 16 位项：低半字在前。 */
static uint32_t
scl_cell (const uint32_t *Scl, uint32_t Index)
{
   return (Index & 1u) ? (Scl[Index >> 1] >> 16) : (Scl[Index >> 1] & 0xFFFFu);
}

/* ===================== 数值表 ===================== */

static void
test_data_tables (void)
{
   const uint32_t *Scl = venc_h265_scl_words();
   const uint32_t *Klut = venc_h265_klut_weight();
   const uint32_t *Satd = venc_h265_lambda_satd();
   const uint32_t *ModeI = venc_h265_lambda_mode(1u);
   const uint32_t *ModeP = venc_h265_lambda_mode(0u);
   const uint32_t *Thd = venc_h265_aq_threshold();
   const int32_t *Step = venc_h265_aq_step();

   CHECK(Scl != NULL && Klut != NULL && Satd != NULL);
   CHECK(ModeI != NULL && ModeP != NULL && Thd != NULL && Step != NULL);

   /* 缩放表的落点：帧内首项 4096、第 (0,4) 项 3855、帧内两处 2731、帧内末项
    * 570；帧间首项 4096、末项 720；整表末字按半字拆开是两个 4112。 */
   CHECK(scl_cell(Scl, 0u) == 4096u);
   CHECK(scl_cell(Scl, 4u) == 3855u);
   CHECK(scl_cell(Scl, 35u) == 2731u);   /* 帧内 (x=3,y=4)：2^16/24 */
   CHECK(scl_cell(Scl, 56u) == 2731u);   /* 帧内 (x=0,y=7)：2^16/24 */
   CHECK(scl_cell(Scl, 63u) == 570u);
   CHECK(scl_cell(Scl, 192u) == 4096u);
   CHECK(scl_cell(Scl, 255u) == 720u);
   CHECK(scl_cell(Scl, 1354u) == 4112u && scl_cell(Scl, 1355u) == 4112u);

   /* 色度 KLUT 的首末字。 */
   CHECK(Klut[0] == 0x50800080u);
   CHECK(Klut[VENC_H265_KLUT_WORDS - 1u] == 0x000001FFu);

   /* 三张 λ 表的首末项与一张的中间项。 */
   CHECK(Satd[0] == 0x00000183u && Satd[6u] == 0x00000305u &&
         Satd[VENC_H265_LAMBDA_COUNT - 1u] == 0x000222ABu);
   CHECK(ModeI[0] == 0x00000049u &&
         ModeI[VENC_H265_LAMBDA_COUNT - 1u] == 0x0091EB85u);
   CHECK(ModeP[0] == 0x00000070u &&
         ModeP[VENC_H265_LAMBDA_COUNT - 1u] == 0x00E00000u);

   /* AQ 的阈值与步长。 */
   CHECK(Thd[0] == 0u && Thd[15u] == 35u);
   CHECK(Step[0] == -8 && Step[15u] == 9);
}

/*
 * 平坦缩放的正反量化抽查四个位置：反量化是 H.265 的 8-309（d = coef × m ×
 * levelScale[qP%6] << (qP/6)，m = ScalingFactor），正向量化的表项是 m 的定点倒数
 * round_half_up(2^16/m)。m 按规范 Table 7-6 的缺省列表经 6.5.3 的 scan 与式 7-45
 * 映射到栅格，四个位置的 m 直接给出（推导的逐项核对在 tmp 的 hevc_scl_ref.py，
 * 384 项与 MPP 逐项一致）。
 */
static void
test_scale_spec (void)
{
   const uint32_t *Scl = venc_h265_scl_words();

   /* 帧内 (x=0,y=4)：m = 17，表项 round_half_up(65536/17) = 3855。 */
   CHECK((65536u + 17u / 2u) / 17u == 3855u);
   CHECK(scl_cell(Scl, 4u) == 3855u);

   /* 帧间 (x=7,y=7)：m = 91，表项 round_half_up(65536/91) = 720。 */
   CHECK((65536u + 91u / 2u) / 91u == 720u);
   CHECK(scl_cell(Scl, 192u + 63u) == 720u);

   /* 帧内 (x=0,y=7)：m = 24，表项 round_half_up(65536/24) = 2731。 */
   CHECK((65536u + 24u / 2u) / 24u == 2731u);
   CHECK(scl_cell(Scl, 56u) == 2731u);

   /* 帧内 (x=3,y=4)：同一个 m = 24，表项相同。 */
   CHECK(scl_cell(Scl, 35u) == 2731u);
}

/* ===================== 每帧的控制段与基础段 ===================== */

/* 一帧输入的固定地址：都取在预留意义上的低位，两份重建帧等各占一段。 */
static void
frame_input (const VENC_H265_LAYOUT *Layout, const VENC_H265_PS *Ps,
             uint32_t Type, uint32_t Qp, uint32_t Poc, uint32_t RecnIndex,
             VENC_H265_FRAME *In)
{
   memset(In, 0, sizeof(*In));
   In->FrameType = Type;
   In->Qp = Qp;
   In->Layout = Layout;
   In->Ps = Ps;
   In->Poc = Poc;
   In->RecnIndex = RecnIndex;
   In->SrcLuma = 0x10000000u;
   In->SrcChroma = 0x10080000u;
   In->Recn[0] = 0x20000000u;
   In->Recn[1] = 0x21000000u;
   In->Thumb[0] = 0x22000000u;
   In->Thumb[1] = 0x23000000u;
   In->Cmv[0] = 0x24000000u;
   In->Cmv[1] = 0x25000000u;
   In->Stream = 0x30000000u;
   In->StreamCap = 0x00800000u;
   In->HeaderLen = (Type == VENC_H265_FRAME_IDR) ? 51u : 0u;
}

/*
 * 五组尺寸的每帧写表：0x310 的块数减一、0x314 的填充与 0x300 的 log2 上取整
 * 按参考实现 hevc_frame_ref.py 的五行核对；条目数 98，每条都在 HEVC 的可写表
 * 里、按偏移升序。运动搜索的取值照 MPP 的 vepu580_h265_set_me_regs 与
 * vepu580_h265_set_me_ram（提交前的重算，写 0x378 的最终值）按同一算式算出；行缓冲宽度是编码宽按 64 向上取整的 CTU 列数。
 */
static void
test_frame_sizes (void)
{
   static const struct {
      uint32_t W, H;
      uint32_t Wd8M1, Hd8M1, WFill, HFill, Log2Ctu;
      uint32_t SrchW, SrchV, RamaH, RamaMax, L2Tag, Linebuf;
   } Rows[] = {
      /* 前七列出自 hevc_frame_ref.py；运动搜索六列出自 me_ram.py。 */
      { 176u,  144u,   21u,  17u, 0u, 0u,  4u,  2u, 2u,  8u,   6u, 0u,  3u },
      { 1280u, 720u,  159u,  89u, 0u, 0u,  8u, 11u, 7u, 20u,  87u, 2u, 20u },
      { 1920u, 1080u, 239u, 134u, 0u, 0u,  9u, 11u, 7u, 20u, 127u, 2u, 30u },
      { 1918u, 1078u, 239u, 134u, 2u, 2u,  9u, 11u, 7u, 20u, 127u, 2u, 30u },
      { 4096u, 2304u, 511u, 287u, 0u, 0u, 12u, 11u, 7u, 12u, 135u, 3u, 64u },
   };
   uint32_t K;

   for (K = 0u; K < sizeof(Rows) / sizeof(Rows[0]); K++) {
      VENC_H265_LAYOUT Layout;
      VENC_H265_PS Ps;
      VENC_H265_FRAME In;
      VENC_WTAB_PRIV Priv;
      VENC_H265_FRAME_ERROR Err;
      uint32_t Stride = (Rows[K].W + 15u) & ~15u;
      uint32_t Value;
      uint32_t I;

      CHECK(venc_h265_layout(Rows[K].W, Rows[K].H, VENC_H265_PROFILE_MAIN,
                             Stride, &Layout, NULL) == VENC_H265_LAYOUT_OK);
      CHECK(venc_h265_ps_init(Rows[K].W, Rows[K].H, VENC_H265_PROFILE_MAIN,
                              VENC_H265_LEVEL_NONE, &Ps, NULL) ==
            VENC_H265_PS_OK);
      frame_input(&Layout, &Ps, VENC_H265_FRAME_IDR, 26u, 0u, 0u, &In);
      venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
      CHECK(venc_h265_frame_wtab(&In, &Priv, &Err) == VENC_H265_FRAME_OK);
      CHECK(Priv.Count == FRAME_ENTRY_COUNT);

      for (I = 0u; I < Priv.Count; I++) {
         CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E,
                                      Priv.Entry[I].Reg) == 1u);
         if (I > 0u)
            CHECK(Priv.Entry[I].Reg > Priv.Entry[I - 1u].Reg);
      }

      Value = get_entry(&Priv, 0x310u);
      CHECK(venc_reg_field_get(Value, VENC_580_SIZE_WD8_M1_SHIFT,
                               VENC_580_SIZE_WD8_M1_MASK) == Rows[K].Wd8M1);
      CHECK(venc_reg_field_get(Value, VENC_580_SIZE_HD8_M1_SHIFT,
                               VENC_580_SIZE_HD8_M1_MASK) == Rows[K].Hd8M1);
      Value = get_entry(&Priv, 0x314u);
      CHECK(venc_reg_field_get(Value, VENC_580_FILL_WIDTH_SHIFT,
                               VENC_580_FILL_WIDTH_MASK) == Rows[K].WFill);
      CHECK(venc_reg_field_get(Value, VENC_580_FILL_HEIGHT_SHIFT,
                               VENC_580_FILL_HEIGHT_MASK) == Rows[K].HFill);
      Value = get_entry(&Priv, 0x300u);
      CHECK(venc_reg_field_get(Value, VENC_580_SYN_CTU_LOG2_SHIFT,
                               VENC_580_SYN_CTU_LOG2_MASK) == Rows[K].Log2Ctu);

      Value = get_entry(&Priv, 0x370u);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_RANGE_CME_H_SHIFT,
                               VENC_580_ME_RANGE_CME_H_MASK) == Rows[K].SrchW);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_RANGE_CME_V_SHIFT,
                               VENC_580_ME_RANGE_CME_V_MASK) == Rows[K].SrchV);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_RANGE_RME_H_SHIFT,
                               VENC_580_ME_RANGE_RME_H_MASK) ==
            VENC_H265_ME_RME_H);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_RANGE_RME_V_SHIFT,
                               VENC_580_ME_RANGE_RME_V_MASK) ==
            VENC_H265_ME_RME_V);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_RANGE_FRAME_DELTA_SHIFT,
                               VENC_580_ME_RANGE_FRAME_DELTA_MASK) == 1u);
      Value = get_entry(&Priv, 0x378u);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
                               VENC_580_ME_CACHE_RAMA_MAX_MASK) ==
            Rows[K].RamaMax);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_CACHE_RAMA_H_SHIFT,
                               VENC_580_ME_CACHE_RAMA_H_MASK) ==
            Rows[K].RamaH);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_CACHE_L2_TAG_SHIFT,
                               VENC_580_ME_CACHE_L2_TAG_MASK) ==
            Rows[K].L2Tag);
      CHECK(venc_reg_field_get(Value, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
                               VENC_580_ME_CACHE_LINEBUF_W_MASK) ==
            Rows[K].Linebuf);
   }
}

/*
 * 编码探针 hevc_1280x720 一段的 IDR 与第一个 P 帧（QP 30，重建帧编号 0、1）：
 * 0x378 的整字照 MPP 的 vepu580_h265_set_me_ram 由 me_ram.py 算出，两帧相同
 *（RAM 宽 87 项、高 20 行、L2 标记 2、行缓冲 20 列），行缓冲宽度不为 0。
 */
static void
test_frame_me_cache_720p (void)
{
   VENC_H265_LAYOUT Layout;
   VENC_H265_PS Ps;
   VENC_H265_FRAME In;
   VENC_WTAB_PRIV Priv;
   uint32_t K;

   CHECK(venc_h265_layout(1280u, 720u, VENC_H265_PROFILE_MAIN, 1280u,
                          &Layout, NULL) == VENC_H265_LAYOUT_OK);
   CHECK(venc_h265_ps_init(1280u, 720u, VENC_H265_PROFILE_MAIN,
                           VENC_H265_LEVEL_NONE, &Ps, NULL) == VENC_H265_PS_OK);
   for (K = 0u; K < 2u; K++) {
      frame_input(&Layout, &Ps,
                  (K == 0u) ? VENC_H265_FRAME_IDR : VENC_H265_FRAME_P,
                  30u, K, K, &In);
      venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
      CHECK(venc_h265_frame_wtab(&In, &Priv, NULL) == VENC_H265_FRAME_OK);
      CHECK(get_entry(&Priv, 0x378u) == 0x0052A057u);
   }
}

/*
 * 1920×1080、QP 30 的 I 帧与 P 帧逐寄存器读回：两个语法寄存器是参数集一包
 * 的取值；片头的片类型、SAO、去块覆盖、TMVP；P 帧的参考读指向另一份重建帧，
 * 同位运动矢量的写与读照 MPP 各指一份；码率段固定 QP；POC 按 65536 回绕；
 * 写表里不出现 0x304。
 */
static void
test_frame_i_p (void)
{
   VENC_H265_LAYOUT Layout;
   VENC_H265_PS Ps;
   VENC_H265_FRAME In;
   VENC_WTAB_PRIV Idr;
   VENC_WTAB_PRIV Pfr;
   VENC_H265_FRAME_ERROR Err;
   uint32_t Value;

   CHECK(venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN, 1920u,
                          &Layout, NULL) == VENC_H265_LAYOUT_OK);
   CHECK(venc_h265_ps_init(1920u, 1080u, VENC_H265_PROFILE_MAIN,
                           VENC_H265_LEVEL_NONE, &Ps, NULL) == VENC_H265_PS_OK);
   CHECK(Ps.PicInitQp == VENC_H265_PIC_INIT_QP);

   /* IDR 帧：RecnIndex 0，写第 0 份。 */
   frame_input(&Layout, &Ps, VENC_H265_FRAME_IDR, 30u, 0u, 0u, &In);
   venc_wtab_init(&Idr, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Idr, &Err) == VENC_H265_FRAME_OK);
   CHECK(Idr.Count == FRAME_ENTRY_COUNT);

   /* 0x3B4、0x3B8 与参数集一包的取值相同；NAL 类型 19（IDR_W_RADL）。 */
   CHECK(get_entry(&Idr, 0x3B4u) == SPS_REG_1080P);
   CHECK(get_entry(&Idr, 0x3B8u) == PPS_REG_1080P);
   CHECK(get_entry(&Idr, 0x3B0u) == 19u);

   /* enc_stnd 1、当前帧作参考、起始码、QP；参考过的图张数 0。 */
   Value = get_entry(&Idr, 0x300u);
   CHECK(venc_reg_field_get(Value, VENC_580_SYN_STD_SHIFT,
                            VENC_580_SYN_STD_MASK) == 1u);
   CHECK(venc_reg_field_get(Value, VENC_580_SYN_CUR_REF_SHIFT,
                            VENC_580_SYN_CUR_REF_MASK) == 1u);
   CHECK(venc_reg_field_get(Value, VENC_580_SYN_SCP_SHIFT,
                            VENC_580_SYN_SCP_MASK) == 1u);
   CHECK(venc_reg_field_get(Value, VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK) == 30u);
   CHECK(venc_reg_field_get(Value, VENC_580_SYN_PIC_TOTAL_SHIFT,
                            VENC_580_SYN_PIC_TOTAL_MASK) == 0u);

   /* 片头：片类型 2、SAO 两路开、去块覆盖与关闭位 0、参考号覆盖 1（I 片没有
    * 参考集，照 MPP 的比较）、CABAC 初始化与两个合并方向开。 */
   Value = get_entry(&Idr, 0x3BCu);
   CHECK(Value == 0x00015C0Du);
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_SAO_LUMA_SHIFT,
                            VENC_580_H265_SLICE_SAO_LUMA_MASK) == 1u);
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_SAO_CHROMA_SHIFT,
                            VENC_580_H265_SLICE_SAO_CHROMA_MASK) == 1u);
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_TMVP_EN_SHIFT,
                            VENC_580_H265_SLICE_TMVP_EN_MASK) == 0u);
   Value = get_entry(&Idr, 0x3C0u);
   CHECK(Value == ((30u << 16) | (2u << 22) | (1u << 26)));
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_ID_DEBLOCK_DIS_SHIFT,
                            VENC_580_H265_SLICE_ID_DEBLOCK_DIS_MASK) == 0u);
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_ID_TC_OFFSET_SHIFT,
                            VENC_580_H265_SLICE_ID_TC_OFFSET_MASK) == 0u);
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_ID_BETA_OFFSET_SHIFT,
                            VENC_580_H265_SLICE_ID_BETA_OFFSET_MASK) == 0u);
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_ID_DEBLOCK_OVRD_SHIFT,
                            VENC_580_H265_SLICE_ID_DEBLOCK_OVRD_MASK) == 0u);
   /* 片头的 slice_qp_delta = 30 − 26 = 4：QP 字段是 30，PPS 的起始 QP 是 26。 */
   CHECK(venc_reg_field_get(Value, VENC_580_H265_SLICE_ID_QP_SHIFT,
                            VENC_580_H265_SLICE_ID_QP_MASK) == 30u);
   CHECK(Ps.PicInitQp == 26u && 30u - Ps.PicInitQp == 4u);

   /* IDR 的参考读、缩略帧读与同位运动矢量读都指本帧；体在头之后。 */
   CHECK(get_entry(&Idr, 0x28Cu) == In.Recn[0]);
   CHECK(get_entry(&Idr, 0x290u) == In.Recn[0] + (uint32_t)Layout.FbcHdrSize);
   CHECK(get_entry(&Idr, 0x294u) == In.Recn[0]);
   CHECK(get_entry(&Idr, 0x298u) == In.Recn[0] + (uint32_t)Layout.FbcHdrSize);
   CHECK(get_entry(&Idr, 0x29Cu) == In.Cmv[0]);
   CHECK(get_entry(&Idr, 0x2A0u) == In.Cmv[0]);
   CHECK(get_entry(&Idr, 0x2A4u) == In.Thumb[0]);
   CHECK(get_entry(&Idr, 0x2A8u) == In.Thumb[0]);

   /* 码率段固定 QP：调整量与偏差阈值全 0，八个 ROI 区的 QP 上下限都是 30，
    * QP 图的模式 0；0x350～0x358 同口径。 */
   CHECK(get_entry(&Idr, 0x1000u) == 0u && get_entry(&Idr, 0x1004u) == 0u);
   CHECK(get_entry(&Idr, 0x1008u) == 0u && get_entry(&Idr, 0x1028u) == 0u);
   Value = 30u | (30u << 6) | (30u << 12) | (30u << 18) | (30u << 24);
   CHECK(get_entry(&Idr, 0x1030u) == Value);
   CHECK(get_entry(&Idr, 0x1034u) == Value);
   CHECK(get_entry(&Idr, 0x1038u) == Value);
   CHECK(get_entry(&Idr, 0x103Cu) == 30u);
   CHECK(get_entry(&Idr, 0x350u) == 0u);
   CHECK(get_entry(&Idr, 0x354u) == ((30u << 20) | (30u << 26)));
   CHECK(get_entry(&Idr, 0x358u) == 0u);

   /* TMVP 关：0x374 的两位写 0；I 帧没有预测运动矢量的范围。 */
   Value = get_entry(&Idr, 0x374u);
   CHECK(venc_reg_field_get(Value, VENC_580_ME_CFG_COLMV_STORE_SHIFT,
                            VENC_580_ME_CFG_COLMV_STORE_MASK) == 0u);
   CHECK(venc_reg_field_get(Value, VENC_580_ME_CFG_COLMV_LOAD_SHIFT,
                            VENC_580_ME_CFG_COLMV_LOAD_MASK) == 0u);
   CHECK(Value == (2u << 18));
   /* IDR 帧没有参考集：0x3C8～0x3DC 全 0。 */
   CHECK(get_entry(&Idr, 0x3C8u) == 0u && get_entry(&Idr, 0x3CCu) == 0u);
   CHECK(get_entry(&Idr, 0x3D0u) == 0u && get_entry(&Idr, 0x3DCu) == 0u);

   /* 地址标志：重建写、码流上界带标志，OSD 的八个写普通值 0。 */
   CHECK((Idr.Entry[find_entry(&Idr, 0x28Cu)].Flags & 1u) == 1u);
   CHECK((Idr.Entry[find_entry(&Idr, 0x2B0u)].Flags & 1u) == 1u);
   CHECK(find_entry(&Idr, 0x3050u) >= 0 &&
         (Idr.Entry[find_entry(&Idr, 0x3050u)].Flags & 1u) == 0u);
   CHECK(get_entry(&Idr, 0x3050u) == 0u && get_entry(&Idr, 0x306Cu) == 0u);

   /* 写表里不出现 0x304（双核握手由内核管）。 */
   CHECK(find_entry(&Idr, 0x304u) < 0);

   /* P 帧：RecnIndex 0，参考读另一份；POC 1；除地址与片头外其余同 I 帧。 */
   frame_input(&Layout, &Ps, VENC_H265_FRAME_P, 30u, 1u, 0u, &In);
   venc_wtab_init(&Pfr, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Pfr, &Err) == VENC_H265_FRAME_OK);
   CHECK(Pfr.Count == FRAME_ENTRY_COUNT);
   CHECK(get_entry(&Pfr, 0x3B4u) == SPS_REG_1080P);
   CHECK(get_entry(&Pfr, 0x3B8u) == PPS_REG_1080P);
   CHECK(get_entry(&Pfr, 0x3B0u) == 1u);
   CHECK(get_entry(&Pfr, 0x3BCu) == 0x0000D80Du);
   CHECK(get_entry(&Pfr, 0x3C4u) == 1u);
   /* P 帧的参考读与同位运动矢量读指入参的另一份；写仍指第 0 份。 */
   CHECK(get_entry(&Pfr, 0x28Cu) == In.Recn[0]);
   CHECK(get_entry(&Pfr, 0x294u) == In.Recn[1]);
   CHECK(get_entry(&Pfr, 0x298u) == In.Recn[1] + (uint32_t)Layout.FbcHdrSize);
   CHECK(get_entry(&Pfr, 0x29Cu) == In.Cmv[0]);
   CHECK(get_entry(&Pfr, 0x2A0u) == In.Cmv[1]);
   CHECK(get_entry(&Pfr, 0x2A4u) == In.Thumb[0]);
   CHECK(get_entry(&Pfr, 0x2A8u) == In.Thumb[1]);
   /* 参考集：短期标志 0，一个负向参考的使用位与张数；POC 差减一为 0。 */
   CHECK(get_entry(&Pfr, 0x3C8u) == 0u);
   CHECK(get_entry(&Pfr, 0x3CCu) == 0x21u);
   CHECK(get_entry(&Pfr, 0x3D0u) == 0u);
   /* 预测运动矢量的范围 5 × 5。 */
   CHECK(get_entry(&Pfr, 0x374u) == (5u | (5u << 8) | (2u << 18)));

   /* POC 按 65536 回绕（参考实现 poc_lsb 一行：65535 到 65536 写 0）。 */
   frame_input(&Layout, &Ps, VENC_H265_FRAME_P, 30u, 65535u, 0u, &In);
   venc_wtab_init(&Pfr, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Pfr, NULL) == VENC_H265_FRAME_OK);
   CHECK(get_entry(&Pfr, 0x3C4u) == 65535u);
   frame_input(&Layout, &Ps, VENC_H265_FRAME_P, 30u, 65536u, 0u, &In);
   venc_wtab_init(&Pfr, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Pfr, NULL) == VENC_H265_FRAME_OK);
   CHECK(get_entry(&Pfr, 0x3C4u) == 0u);

   /* 每帧写表与调优段合在同一张表：1419 条，排序核对通过，全覆盖。 */
   frame_input(&Layout, &Ps, VENC_H265_FRAME_IDR, 30u, 0u, 0u, &In);
   venc_wtab_init(&Idr, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Idr, NULL) == VENC_H265_FRAME_OK);
   CHECK(venc_h265_tune_wtab(&In, &Idr, NULL) == VENC_H265_TUNE_OK);
   CHECK(Idr.Count == TOTAL_ENTRY_COUNT);
   CHECK(venc_wtab_finish(&Idr, 0u, 0u, NULL) == VENC_WTAB_OK);
   CHECK(venc_wtab_complete(&Idr, NULL) == 1u);
}

/* 拒绝路径：空指针、帧类型、QP、重建帧编号、码流容量与地址越界、写表满。 */
static void
test_frame_rejects (void)
{
   VENC_H265_LAYOUT Layout;
   VENC_H265_PS Ps;
   VENC_H265_FRAME In;
   VENC_WTAB_PRIV Priv;
   VENC_H265_FRAME_ERROR Err;
   uint32_t Code;

   CHECK(venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN, 1920u,
                          &Layout, NULL) == VENC_H265_LAYOUT_OK);
   CHECK(venc_h265_ps_init(1920u, 1080u, VENC_H265_PROFILE_MAIN,
                           VENC_H265_LEVEL_NONE, &Ps, NULL) == VENC_H265_PS_OK);
   frame_input(&Layout, &Ps, VENC_H265_FRAME_IDR, 30u, 0u, 0u, &In);
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);

   Code = venc_h265_frame_wtab(NULL, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_INPUT && Err.Code == Code &&
         strcmp(Err.Field, "frame") == 0 && Err.Value == 0u);
   CHECK(Priv.Count == 0u);
   Code = venc_h265_frame_wtab(&In, NULL, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_INPUT && strcmp(Err.Field, "priv") == 0);
   CHECK(Priv.Count == 0u);
   In.Layout = NULL;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_INPUT && Err.Code == Code &&
         strcmp(Err.Field, "layout") == 0 && Err.Value == 0u);
   CHECK(Priv.Count == 0u);
   In.Layout = &Layout;
   In.Ps = NULL;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_INPUT && Err.Code == Code &&
         strcmp(Err.Field, "ps") == 0 && Err.Value == 0u);
   CHECK(Priv.Count == 0u);
   In.Ps = &Ps;

   /* 正常输入先过一遍写入 98 条，供后面各拒绝路径核写表不动。 */
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_OK);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);

   In.FrameType = 3u;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_TYPE && strcmp(Err.Field, "frame.type") == 0 &&
         Err.Value == 3u);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);
   In.FrameType = VENC_H265_FRAME_IDR;
   In.Qp = 52u;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_QP && strcmp(Err.Field, "qp") == 0 &&
         Err.Value == 52u);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);
   In.Qp = 30u;
   In.RecnIndex = 2u;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_RECN && strcmp(Err.Field, "recn.index") == 0 &&
         Err.Value == 2u);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);
   In.RecnIndex = 0u;
   In.StreamCap = 0u;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_STREAM && strcmp(Err.Field, "stream.cap") == 0 &&
         Err.Value == 0u);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);
   In.StreamCap = 0x00800000u;
   In.Recn[0] = 0xFFFFFF00u;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_ADDRESS && strcmp(Err.Field, "recn.write") == 0 &&
         Err.Value == 0xFFFFFF00u);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);
   In.Recn[0] = 0x20000000u;

   /* 写表满：把 2048 条填满再调，原因码 BUFFER，Value 是当时的条目数。 */
   {
      VENC_WTAB_ERROR Wtab;
      uint32_t I;

      venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
      for (I = 0u; I < VENC_WTAB_MAX_ENTRIES; I++)
         CHECK(venc_wtab_add(&Priv, (uint16_t)(0x2200u + 4u * (I % 32u)),
                             I, &Wtab) == VENC_WTAB_OK);
   }
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_BUFFER && strcmp(Err.Field, "table") == 0 &&
         Err.Value == VENC_WTAB_MAX_ENTRIES);
}

/*
 * ROI 段：两块缓冲的地址（带地址标志）、0x300 的 roi_en 与帧 QP、0x390 的
 * roi_qp_en、0x1030～0x103C 的八对上下限与 qpmap_mode。不开 ROI 时这些项与改动前
 * 相同（地址条目 15 条）；开 ROI 时条目数不变、地址多两条。码率控制开时八个区仍取
 * 码率出参；拒绝路径按 ROI 原因码，字段名与取值原样给出。
 */
static void
test_frame_roi (void)
{
   static const VENC_ROI Roi1080 = { 0x40000000u, 0x40020000u, 0u, 51u };
   VENC_H265_LAYOUT Layout;
   VENC_H265_PS Ps;
   VENC_H265_FRAME In;
   VENC_WTAB_PRIV Off;
   VENC_WTAB_PRIV Priv;
   VENC_H265_FRAME_ERROR Err;
   VENC_RC_HW Rc;
   VENC_ROI Roi;
   uint32_t Addresses = 0u;
   uint32_t Value;
   uint32_t I;
   uint32_t Code;

   CHECK(venc_h265_layout(1920u, 1080u, VENC_H265_PROFILE_MAIN, 1920u,
                          &Layout, NULL) == VENC_H265_LAYOUT_OK);
   CHECK(venc_h265_ps_init(1920u, 1080u, VENC_H265_PROFILE_MAIN,
                           VENC_H265_LEVEL_NONE, &Ps, NULL) == VENC_H265_PS_OK);

   /* 不开 ROI：98 条，地址条目数记下来供对照。 */
   frame_input(&Layout, &Ps, VENC_H265_FRAME_IDR, 30u, 0u, 0u, &In);
   venc_wtab_init(&Off, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Off, &Err) == VENC_H265_FRAME_OK);
   CHECK(Off.Count == FRAME_ENTRY_COUNT);
   for (I = 0u; I < Off.Count; I++) {
      if ((Off.Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u)
         Addresses++;
   }
   CHECK(Addresses == 15u);
   CHECK(get_entry(&Off, 0x0390u) == 0u);
   CHECK(venc_reg_field_get(get_entry(&Off, 0x0300u), VENC_580_SYN_ROI_EN_SHIFT,
                            VENC_580_SYN_ROI_EN_MASK) == 0u);
   CHECK(get_entry(&Off, 0x02C8u) == 0u && get_entry(&Off, 0x02CCu) == 0u);

   /* 开 ROI：条目数不变、地址多两条。 */
   In.Roi = &Roi1080;
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Priv, &Err) == VENC_H265_FRAME_OK);
   CHECK(Priv.Count == FRAME_ENTRY_COUNT);
   I = (uint32_t)find_entry(&Priv, 0x02C8u);
   CHECK(Priv.Entry[I].Value == Roi1080.BaseAddr &&
         (Priv.Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u);
   I = (uint32_t)find_entry(&Priv, 0x02CCu);
   CHECK(Priv.Entry[I].Value == Roi1080.QpAddr &&
         (Priv.Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u);
   CHECK(venc_reg_field_get(get_entry(&Priv, 0x0300u), VENC_580_SYN_ROI_EN_SHIFT,
                            VENC_580_SYN_ROI_EN_MASK) == 1u);
   CHECK(venc_reg_field_get(get_entry(&Priv, 0x0300u), VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK) == 30u);
   CHECK(get_entry(&Priv, 0x0390u) == 1u);
   /* 0x1030～0x103C：每字两对、各六位；0x103C 的最高两位是 qpmap_mode。 */
   CHECK(get_entry(&Priv, 0x1030u) ==
         (0u | (51u << 6) | (0u << 12) | (51u << 18) | (0u << 24)));
   CHECK(get_entry(&Priv, 0x1034u) ==
         (51u | (0u << 6) | (51u << 12) | (0u << 18) | (51u << 24)));
   CHECK(get_entry(&Priv, 0x1038u) ==
         (0u | (51u << 6) | (0u << 12) | (51u << 18) | (0u << 24)));
   CHECK(get_entry(&Priv, 0x103Cu) == (51u | (1u << 30)));
   /* 地址条目数：开 ROI 的那张表比不开发多两条。 */
   Addresses = 0u;
   for (I = 0u; I < Priv.Count; I++) {
      if ((Priv.Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u)
         Addresses++;
   }
   CHECK(Addresses == 17u);

   /* 码率控制开：八个区取码率出参的两个上下限，Roi 的两个值不看。 */
   memset(&Rc, 0, sizeof(Rc));
   Rc.PicQp = 30u;
   Rc.RoiQpMin = 20u;
   Rc.RoiQpMax = 40u;
   In.Rc = &Rc;
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&In, &Priv, &Err) == VENC_H265_FRAME_OK);
   Value = get_entry(&Priv, 0x103Cu);
   CHECK(venc_reg_field_get(Value, VENC_580_RC_ROI_MAX7_SHIFT,
                            VENC_580_RC_ROI_MAX7_MASK) == 40u);
   CHECK(venc_reg_field_get(Value, VENC_580_RC_ROI_QPMAP_MODE_SHIFT,
                            VENC_580_RC_ROI_QPMAP_MODE_MASK) == 1u);
   Value = get_entry(&Priv, 0x1030u);
   CHECK(venc_reg_field_get(Value, VENC_580_RC_ROI_MIN0_SHIFT,
                            VENC_580_RC_ROI_MIN0_MASK) == 20u);
   In.Rc = NULL;

   /* 拒绝：基础块地址 0、QP 块地址未按 8 字节对齐、下限大于上限、上限大于 51；
    * 被拒时写表不动。 */
   In.Roi = NULL;
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   Roi = Roi1080;
   Roi.BaseAddr = 0u;
   In.Roi = &Roi;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_ROI && Err.Code == Code &&
         strcmp(Err.Field, "roi.base_addr") == 0 && Err.Value == 0u);
   CHECK(Priv.Count == 0u);
   Roi = Roi1080;
   Roi.QpAddr = 0x40020004u;
   In.Roi = &Roi;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_ROI &&
         strcmp(Err.Field, "roi.qp_addr") == 0 && Err.Value == 0x40020004u);
   CHECK(Priv.Count == 0u);
   Roi = Roi1080;
   Roi.AreaQpMin = 30u;
   Roi.AreaQpMax = 20u;
   In.Roi = &Roi;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_ROI &&
         strcmp(Err.Field, "roi.area_min") == 0 && Err.Value == 30u);
   CHECK(Priv.Count == 0u);
   Roi = Roi1080;
   Roi.AreaQpMax = 52u;
   In.Roi = &Roi;
   Code = venc_h265_frame_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_FRAME_REJ_ROI &&
         strcmp(Err.Field, "roi.area_max") == 0 && Err.Value == 52u);
   CHECK(Priv.Count == 0u);
}

/* 每帧写表原因码的短名逐个核对，含表外的码。 */
static void
test_frame_reason_names (void)
{
   static const char *const want[] = {
      "OK", "INPUT", "TYPE", "QP", "RECN", "STREAM", "ADDRESS", "BUFFER",
      "ROI",
   };
   uint32_t I;

   for (I = 0u; I < VENC_H265_FRAME_REJ_TOTAL; I++)
      CHECK(strcmp(venc_h265_frame_reason_name(I), want[I]) == 0);
   CHECK(strcmp(venc_h265_frame_reason_name(VENC_H265_FRAME_REJ_TOTAL), "?") == 0);
   CHECK(strcmp(venc_h265_frame_reason_name(99u), "?") == 0);
}

/* ===================== 调优段 ===================== */

/* 空表 + I 帧与 P 帧各写一遍：条目数、可写、升序；两帧只有逐 QP λ 不同。 */
static void
test_tune_sections (void)
{
   VENC_WTAB_PRIV Idr;
   VENC_WTAB_PRIV P;
   VENC_H265_FRAME In;
   VENC_H265_TUNE_ERROR Err;
   const uint32_t *ModeI = venc_h265_lambda_mode(1u);
   const uint32_t *ModeP = venc_h265_lambda_mode(0u);
   const uint32_t *Scl = venc_h265_scl_words();
   const uint32_t *Klut = venc_h265_klut_weight();
   const uint32_t *Satd = venc_h265_lambda_satd();
   uint32_t I;
   int IdxI;
   int IdxP;

   memset(&In, 0, sizeof(In));
   In.FrameType = VENC_H265_FRAME_IDR;
   In.Qp = 26u;

   venc_wtab_init(&Idr, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_tune_wtab(&In, &Idr, &Err) == VENC_H265_TUNE_OK);
   CHECK(Err.Code == VENC_H265_TUNE_OK && Err.Field == NULL && Err.Value == 0u);
   CHECK(Idr.Count == TUNE_ENTRY_COUNT);

   /* 每条偏移都在 HEVC 的可写表里，且整体按偏移升序、不重复。 */
   for (I = 0u; I < Idr.Count; I++) {
      CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, Idr.Entry[I].Reg) == 1u);
      if (I > 0u)
         CHECK(Idr.Entry[I].Reg > Idr.Entry[I - 1u].Reg);
   }

   /* 码率段预分析：活动度阈值、AQ 的首末档、补丁的判决阈值、KLUT 的偏移与权重。 */
   CHECK(get_entry(&Idr, 0x1040u) == (25u << 16));
   CHECK(get_entry(&Idr, 0x1044u) == 0x00000000u);
   CHECK(get_entry(&Idr, 0x1050u) == 0x2319140Fu);   /* AQ 阈值 15、20、25、35 */
   CHECK(get_entry(&Idr, 0x1054u) == 0x3B3A3938u);   /* AQ 步长 -8、-7、-6、-5 */
   CHECK(get_entry(&Idr, 0x1070u) == (7u | (15u << 8) | (25u << 16)));
   CHECK(get_entry(&Idr, 0x1074u) == (4u | (9u << 8) | (15u << 16)));
   CHECK(get_entry(&Idr, 0x1080u) == 0u);
   CHECK(get_entry(&Idr, 0x1084u) == Klut[0]);
   CHECK(get_entry(&Idr, 0x10E0u) == Klut[VENC_H265_KLUT_WORDS - 1u]);

   /* 参数段：帧内代价阈值与权重、量化偏置、SQI、逐 QP 权重。 */
   CHECK(get_entry(&Idr, 0x1700u) == (2u | (6u << 16)));
   CHECK(get_entry(&Idr, 0x170Cu) == (16u | (36u << 16)));
   CHECK(get_entry(&Idr, 0x171Cu) ==
         (20u | (19u << 8) | (18u << 16) | (17u << 24)));
   /* 权重行的第 8 个值 16 落在第二字的第四字节，两级同值。 */
   CHECK(get_entry(&Idr, 0x1720u) == 0x10161513u);
   CHECK(get_entry(&Idr, 0x1728u) == 0x10161513u);
   CHECK(get_entry(&Idr, 0x1730u) == (128u | (85u << 10)));
   CHECK(get_entry(&Idr, 0x1760u) == 0x00000304u);   /* 预测清零、候选三个 */
   CHECK(get_entry(&Idr, 0x1764u) ==
         (32u | (80u << 10) | (128u << 20)));
   CHECK(get_entry(&Idr, 0x1768u) == (4u | (8u << 16)));
   CHECK(get_entry(&Idr, 0x176Cu) == (24u | (24u << 16)));
   CHECK(get_entry(&Idr, 0x1770u) == ((3u << 16) | (8u << 24)));
   CHECK(get_entry(&Idr, 0x1774u) == (4u | (32u << 10) | (128u << 20)));
   CHECK(get_entry(&Idr, 0x177Cu) == (1u << 16));
   CHECK(get_entry(&Idr, 0x1800u) == Satd[0]);
   CHECK(get_entry(&Idr, 0x18CCu) == Satd[VENC_H265_LAMBDA_COUNT - 1u]);
   CHECK(get_entry(&Idr, 0x1900u) == ModeI[0]);
   CHECK(get_entry(&Idr, 0x19CCu) == ModeI[VENC_H265_LAMBDA_COUNT - 1u]);

   /* 帧内预分析：分类表的首末类与 Sobel 的阈值、权重。 */
   CHECK(get_entry(&Idr, 0x1B00u) ==
         (10u | (11u << 6) | (12u << 12) | (13u << 18) | (14u << 24)));
   CHECK(get_entry(&Idr, 0x1B04u) ==
         (9u | (15u << 6) | (8u << 12) | (16u << 18) | (7u << 24)));
   CHECK(get_entry(&Idr, 0x1B44u) ==
         (14u | (22u << 6) | (30u << 12) | (2u << 18) | (24u << 24)));
   CHECK(get_entry(&Idr, 0x1B48u) == 0u);            /* cla9 全 0 */
   CHECK(get_entry(&Idr, 0x1B84u) == 0u);            /* cla16_B1 全 0 */
   CHECK(get_entry(&Idr, 0x1C00u) == (64u | (200u << 16)));
   CHECK(get_entry(&Idr, 0x1C04u) ==
         (16u | (16u << 6) | (16u << 12) | (16u << 18) | (16u << 24)));
   CHECK(get_entry(&Idr, 0x1C0Cu) == 0u);            /* B 全 0 */
   CHECK(get_entry(&Idr, 0x1C3Cu) == 20000u);
   CHECK(get_entry(&Idr, 0x1C40u) == 0u);
   CHECK(get_entry(&Idr, 0x1C84u) == (64u | (400u << 16)));
   CHECK(get_entry(&Idr, 0x1C88u) == 8u);
   CHECK(get_entry(&Idr, 0x1C8Cu) == (100u | (100u << 16)));
   CHECK(get_entry(&Idr, 0x1CB0u) == 20000u);
   CHECK(get_entry(&Idr, 0x1CD4u) == 0u);

   /* RDO 段：开关、十一块的首块与跳过块的阈值、切分、倍率、涂抹、预分析。 */
   CHECK(get_entry(&Idr, 0x2000u) == 3u);
   CHECK(get_entry(&Idr, 0x2004u) == (32u | (144u << 16)));
   CHECK(get_entry(&Idr, 0x2008u) == 300u);
   CHECK(get_entry(&Idr, 0x201Cu) == (16u | (16u << 8) | (16u << 16)));
   CHECK(get_entry(&Idr, 0x2020u) == (16u | (16u << 8) | (16u << 16)));
   CHECK(get_entry(&Idr, 0x202Cu) == (1u | (2u << 16)));
   CHECK(get_entry(&Idr, 0x2030u) == (4u | (6u << 16)));
   CHECK(get_entry(&Idr, 0x2034u) == (31u | (400u << 16)));
   CHECK(get_entry(&Idr, 0x2044u) == (16u | (14u << 8) | (15u << 16) | (16u << 24)));
   CHECK(get_entry(&Idr, 0x2054u) == (24u | (48u << 16)));
   CHECK(get_entry(&Idr, 0x2064u) == (31u | (400u << 16)));
   CHECK(get_entry(&Idr, 0x206Cu) == (20u | (19u << 8) | (18u << 16)));
   CHECK(get_entry(&Idr, 0x21BCu) == (160u | (96u << 16)));
   CHECK(get_entry(&Idr, 0x21C0u) ==
         (30u | (1u << 20) | (4u << 24) | (11u << 28)));
   CHECK(get_entry(&Idr, 0x21C4u) == (160u | (96u << 16)));
   CHECK(get_entry(&Idr, 0x21C8u) ==
         (30u | (1u << 20) | (2u << 24) | (3u << 28)));
   CHECK(get_entry(&Idr, 0x21CCu) == (22u | (22u << 8) | (6u << 16)));
   CHECK(get_entry(&Idr, 0x21D0u) == (64u | (32u << 16)));
   CHECK(get_entry(&Idr, 0x21D4u) == (36u | (64u << 16)));
   CHECK(get_entry(&Idr, 0x21D8u) == (9u | (4u << 16) | (5u << 29)));
   CHECK(get_entry(&Idr, 0x21DCu) == (31u | (30u << 16)));
   CHECK(get_entry(&Idr, 0x21E0u) == (9u | (4u << 16) | (5u << 29)));
   CHECK(get_entry(&Idr, 0x21E4u) == (31u | (30u << 16)));

   /* 缩放段：首字、末表字与补写的 0x2C98；OSD 与调色板全 0。 */
   CHECK(get_entry(&Idr, 0x2200u) == Scl[0]);
   CHECK(get_entry(&Idr, 0x2C94u) == Scl[VENC_H265_SCL_WORDS - 1u]);
   CHECK(get_entry(&Idr, 0x2C98u) == 0u);
   CHECK(get_entry(&Idr, 0x3000u) == 0u);
   CHECK(get_entry(&Idr, 0x304Cu) == 0u);
   CHECK(get_entry(&Idr, 0x3080u) == 0u);
   CHECK(get_entry(&Idr, 0x347Cu) == 0u);
   CHECK(find_entry(&Idr, 0x3050u) < 0);             /* 地址留给帧层 */
   CHECK(find_entry(&Idr, 0x300Cu) < 0);             /* 保留偏移不写 */
   CHECK(find_entry(&Idr, 0x1030u) < 0);             /* 码率段归码率层 */

   /* P 帧同尺寸同偏移，只有 0x1900～0x19CC 的逐 QP λ 换成 P 片的一张。 */
   In.FrameType = VENC_H265_FRAME_P;
   venc_wtab_init(&P, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_tune_wtab(&In, &P, &Err) == VENC_H265_TUNE_OK);
   CHECK(P.Count == TUNE_ENTRY_COUNT);
   CHECK(get_entry(&P, 0x1900u) == ModeP[0]);
   CHECK(get_entry(&P, 0x19CCu) == ModeP[VENC_H265_LAMBDA_COUNT - 1u]);

   for (I = 0u; I < Idr.Count; I++) {
      uint32_t Reg = Idr.Entry[I].Reg;

      if (Reg >= 0x1900u && Reg <= 0x19CCu) {
         IdxI = find_entry(&Idr, Reg);
         IdxP = find_entry(&P, Reg);
         CHECK(IdxI >= 0 && IdxP >= 0);
         CHECK(ModeI[(Reg - 0x1900u) / 4u] == Idr.Entry[IdxI].Value);
         CHECK(ModeP[(Reg - 0x1900u) / 4u] == P.Entry[IdxP].Value);
      } else {
         CHECK(Idr.Entry[I].Value == P.Entry[I].Value);
      }
   }

   /* 同一输入重写一遍逐条相同（无全局可写状态）。 */
   venc_wtab_init(&P, VENC_WTAB_FMT_H265E);
   In.FrameType = VENC_H265_FRAME_IDR;
   CHECK(venc_h265_tune_wtab(&In, &P, &Err) == VENC_H265_TUNE_OK);
   CHECK(P.Count == Idr.Count);
   for (I = 0u; I < Idr.Count; I++)
      CHECK(P.Entry[I].Reg == Idr.Entry[I].Reg &&
            P.Entry[I].Value == Idr.Entry[I].Value);
}

/* ===================== 拒绝路径 ===================== */

static void
test_tune_rejects (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_H265_FRAME In;
   VENC_H265_TUNE_ERROR Err;
   uint32_t Code;

   memset(&In, 0, sizeof(In));
   In.FrameType = VENC_H265_FRAME_IDR;
   In.Qp = 26u;
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);

   /* 空指针两例；Err 为 NULL 也要给出返回码（用会拒绝的输入，保证表不动）。 */
   Code = venc_h265_tune_wtab(NULL, &Priv, &Err);
   CHECK(Code == VENC_H265_TUNE_REJ_INPUT && Err.Code == Code &&
         strcmp(Err.Field, "frame") == 0 && Err.Value == 0u);
   CHECK(Priv.Count == 0u);
   Code = venc_h265_tune_wtab(&In, NULL, &Err);
   CHECK(Code == VENC_H265_TUNE_REJ_INPUT && Err.Code == Code &&
         strcmp(Err.Field, "priv") == 0 && Err.Value == 0u);
   In.FrameType = 3u;
   Code = venc_h265_tune_wtab(&In, &Priv, NULL);
   CHECK(Code == VENC_H265_TUNE_REJ_TYPE && Priv.Count == 0u);

   /* 帧类型：三种帧类型之外都拒，字段 frame.type、值是传入的类型。 */
   In.FrameType = 3u;
   Code = venc_h265_tune_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_TUNE_REJ_TYPE && strcmp(Err.Field, "frame.type") == 0 &&
         Err.Value == 3u);
   In.FrameType = 0xFFFFFFFFu;
   Code = venc_h265_tune_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_TUNE_REJ_TYPE && Err.Value == 0xFFFFFFFFu);
   CHECK(Priv.Count == 0u);

   /* QP 上界：52 拒、51 过（字段 qp）。 */
   In.FrameType = VENC_H265_FRAME_P;
   In.Qp = 52u;
   Code = venc_h265_tune_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_TUNE_REJ_QP && strcmp(Err.Field, "qp") == 0 &&
         Err.Value == 52u);
   CHECK(Priv.Count == 0u);

   /* 写表满：先把 2048 条填满再调，原因码 BUFFER，Value 是当时的条目数。 */
   In.Qp = 26u;
   {
      VENC_WTAB_ERROR Wtab;
      uint32_t I;

      for (I = 0u; I < VENC_WTAB_MAX_ENTRIES; I++)
         CHECK(venc_wtab_add(&Priv, (uint16_t)(0x2200u + 4u * (I % 32u)),
                             I, &Wtab) == VENC_WTAB_OK);
   }
   Code = venc_h265_tune_wtab(&In, &Priv, &Err);
   CHECK(Code == VENC_H265_TUNE_REJ_BUFFER && strcmp(Err.Field, "table") == 0 &&
         Err.Value == VENC_WTAB_MAX_ENTRIES);
}

/* 原因码短名逐个核对，含表外的码。 */
static void
test_reason_names (void)
{
   static const char *const want[] = { "OK", "INPUT", "TYPE", "QP", "BUFFER" };
   uint32_t I;

   for (I = 0u; I < VENC_H265_TUNE_REJ_TOTAL; I++)
      CHECK(strcmp(venc_h265_tune_reason_name(I), want[I]) == 0);
   CHECK(strcmp(venc_h265_tune_reason_name(VENC_H265_TUNE_REJ_TOTAL), "?") == 0);
   CHECK(strcmp(venc_h265_tune_reason_name(99u), "?") == 0);
}

/* ===================== 每帧的入口与结果 ===================== */

#define BUILD_STREAM_SIZE (2u * 1024u * 1024u)

static uint8_t build_stream[BUILD_STREAM_SIZE];

/* 预留区与各块地址：预留区到 0x10200000 为止，各块的第一笔地址都在它或之后。 */
#define ENC_RESV_START  0x00200000ull
#define ENC_RESV_SIZE   0x10000000ull

typedef struct TEST_ENC {
   VENC_H265_ENCODE In;
   VENC_H265_LAYOUT Layout;
   VENC_H265_PS     Ps;
   VENC_WTAB_PRIV   Priv;
   VENC_H265_OUT    Out;
} TEST_ENC;

/* 一帧的公共准备：地址取在预留区之后的固定块，码流容量取布局的最小值。布局不
 * 通过时（尺寸与 profile 的拒绝用例）只留下全 0 的布局。P 帧的用例模拟 IDR 之后
 * 的序列；"P 帧之前没有 IDR"另有用例。 */
static void
enc_setup (TEST_ENC *T, uint32_t Width, uint32_t Height, uint32_t Type,
           uint32_t Qp, uint32_t Poc, uint32_t RecnIndex)
{
   memset(T, 0, sizeof(*T));

   if (venc_h265_layout(Width, Height, VENC_H265_PROFILE_MAIN,
                        (Width + 15u) & ~15u, &T->Layout, NULL) ==
       VENC_H265_LAYOUT_OK) {
      T->In.SrcChroma = 0x10200000u + (uint32_t)T->Layout.ChromaStart;
      T->In.StreamCap = (uint32_t)T->Layout.StreamMin;
   } else {
      T->In.SrcChroma = 0x10200000u;
   }

   T->In.Width = Width;
   T->In.Height = Height;
   T->In.Profile = VENC_H265_PROFILE_MAIN;
   T->In.FrameType = Type;
   T->In.Qp = Qp;
   T->In.Seq.Poc = Poc;
   T->In.Seq.RecnIndex = RecnIndex;
   T->In.Seq.HaveIdr = (Type == VENC_H265_FRAME_P) ? 1u : 0u;
   T->In.SrcLuma = 0x10200000u;
   T->In.SrcStride = (Width + 15u) & ~15u;
   T->In.Recn[0] = 0x11000000u;
   T->In.Recn[1] = 0x12000000u;
   T->In.Thumb[0] = 0x13000000u;
   T->In.Thumb[1] = 0x13800000u;
   T->In.Cmv[0] = 0x14000000u;
   T->In.Cmv[1] = 0x14100000u;
   T->In.Stream = 0x15000000u;
   T->In.StreamCpu = build_stream;
   T->In.ResvStart = ENC_RESV_START;
   T->In.ResvSize = ENC_RESV_SIZE;
   T->In.Layout = &T->Layout;
   T->In.Ps = &T->Ps;
   T->In.Priv = &T->Priv;
}

/* 一帧的入口：成功时返回 OK，写表 1419 条、排序后通过本地核对。 */
static void
enc_ok (TEST_ENC *T, const char *Name)
{
   VENC_H265_BUILD_ERROR Err;
   VENC_WTAB_ERROR WErr;
   uint32_t Ret;

   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h265_build(&T->In, &T->Out, &Err);
   if (Ret != VENC_H265_BUILD_OK) {
      printf("FAIL %s: build %s field %s value 0x%X inner %s\n", Name,
             venc_h265_build_reason_name(Ret),
             (Err.Field != NULL) ? Err.Field : "(null)", Err.Value,
             venc_h265_build_reason_name(Err.Inner));
      failures++;
      return;
   }
   CHECK(Err.Code == VENC_H265_BUILD_OK);

   /* 可写区段的每个偏移各一条：条数等于 HEVC 一张的偏移总数。 */
   CHECK(T->Priv.Count == venc_wtab_writable_count_fmt(VENC_WTAB_FMT_H265E));
   CHECK(T->Priv.Count == TOTAL_ENTRY_COUNT);
   CHECK(T->Out.EntryCount == T->Priv.Count);

   memset(&WErr, 0xAA, sizeof(WErr));
   if (venc_wtab_check(&T->Priv, ENC_RESV_START, ENC_RESV_SIZE, &WErr) !=
       VENC_WTAB_OK) {
      printf("FAIL %s: check %s at 0x%04X\n", Name,
             venc_wtab_reason_name(WErr.Code), WErr.Reg);
      failures++;
   }
}

/* 期望入口按给定的原因码拒绝，字段名与取值原样核对。 */
static void
expect_enc_reject (TEST_ENC *T, VENC_H265_BUILD_ERROR *Err, uint32_t Code,
                   const char *Field, uint32_t Value)
{
   uint32_t Ret;

   memset(Err, 0xAA, sizeof(*Err));
   Ret = venc_h265_build(&T->In, &T->Out, Err);
   if (Ret != Code) {
      printf("FAIL expect_enc_reject: got %s want %s (field %s)\n",
             venc_h265_build_reason_name(Ret),
             venc_h265_build_reason_name(Code),
             (Err->Field != NULL) ? Err->Field : "(null)");
      failures++;
      return;
   }
   CHECK(Err->Field != NULL && strcmp(Err->Field, Field) == 0);
   CHECK(Err->Value == Value);
}

/* 176×144 的 IDR：三个 NAL 与参数集一包的输出逐字节相同，1419 条全覆盖；
 * 接着一个 P 帧：POC 1、参考读 IDR 的重建帧。 */
static void
test_build_idr_p (void)
{
   static TEST_ENC A, B;
   VENC_H265_STATUS St;
   VENC_H265_FINISH_ERROR FErr;
   VENC_H265_PS PsWant;
   VENC_H265_PS_ERROR PErr;
   uint8_t Want[128];
   uint32_t I;

   /* IDR、QP 26：序列的第一帧，参数集写在码流开头。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 26u, 0u, 0u);
   memset(build_stream, 0xAA, 128u);
   enc_ok(&A, "build 176x144 IDR");

   /* 码流开头与 venc_h265_write_headers 的输出逐字节相同；长度是 VPS 27、SPS 32
    * 与 PPS 11 合计 70（参数集一包 reference.md 第 5.4 节的表）。 */
   CHECK(A.Out.HeaderLen == 70u);
   CHECK(venc_h265_write_headers(176u, 144u, VENC_H265_PROFILE_MAIN,
                                 VENC_H265_LEVEL_NONE, Want, sizeof(Want),
                                 &PsWant, &PErr) == VENC_H265_PS_OK);
   CHECK(memcmp(build_stream, Want, A.Out.HeaderLen) == 0);
   for (I = A.Out.HeaderLen; I < A.Out.HeaderLen + 8u; I++)
      CHECK(build_stream[I] == 0xAAu);          /* 后面没有多写 */

   /* 全覆盖：1419 条，每个可写偏移各一次。 */
   CHECK(A.Priv.Count == 1419u);
   CHECK(venc_wtab_complete(&A.Priv, NULL) == 1u);
   CHECK(A.Out.AddressCount == 15u);
   CHECK(A.Out.MaxPocLsb == 65536u);
   CHECK(A.Out.Slice.NalType == VENC_H265_NAL_IDR_W_RADL);
   CHECK(A.Out.Slice.SliceType == 2u);
   CHECK(A.Out.Slice.PocLsb == 0u);
   CHECK(A.Out.Slice.Qp == 26u);
   CHECK(A.Out.Slice.SliceQpDelta == 0);

   /* 结果判定通过，推进序列状态：POC 1、换一份重建帧、从此有 IDR。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = A.In.StreamCap;
   CHECK(venc_h265_finish(&St, &A.Out, &A.In.Seq, &FErr) ==
         VENC_H265_FINISH_OK);
   CHECK(A.Out.FrameBytes == 1070u);
   CHECK(A.In.Seq.Poc == 1u && A.In.Seq.RecnIndex == 1u &&
         A.In.Seq.HaveIdr == 1u);

   /* 接着的 P 帧：POC 1，参考读另一份（IDR 写的第 0 份）。 */
   B = A;
   B.In.FrameType = VENC_H265_FRAME_P;
   B.In.Seq = A.In.Seq;
   B.In.Priv = &B.Priv;
   B.In.Layout = &B.Layout;
   B.In.Ps = &B.Ps;
   enc_ok(&B, "build 176x144 P");
   CHECK(B.Out.HeaderLen == 0u);
   CHECK(B.Out.Slice.NalType == VENC_H265_NAL_TRAIL_R);
   CHECK(B.Out.Slice.SliceType == 1u);
   CHECK(B.Out.Slice.PocLsb == 1u);
   CHECK(get_entry(&B.Priv, 0x3C4u) == 1u);
   CHECK(get_entry(&B.Priv, 0x294u) == B.In.Recn[0]);
   CHECK(get_entry(&B.Priv, 0x298u) == B.In.Recn[0] +
         (uint32_t)B.Layout.FbcHdrSize);
   CHECK((B.Priv.Entry[find_entry(&B.Priv, 0x294u)].Flags & 1u) == 1u);
}

/*
 * 自写参数集入口的"IDR、I、P"：IDR 之后的非 IDR 帧内帧写 CRA_NUT（21）、片类型 I、
 * POC 1，码流开头没有参数集，参考读指向本帧写的那一份；之后的 P 帧（POC 2）写
 * TRAIL_R、读 I 帧写的那一份。每帧之后由结果判定推进序列状态。
 */
static void
test_build_idr_i_p (void)
{
   static TEST_ENC A;
   VENC_H265_STATUS St;
   VENC_H265_FINISH_ERROR FErr;

   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 26u, 0u, 0u);
   enc_ok(&A, "build 176x144 IDR before I");
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = A.In.StreamCap;
   CHECK(venc_h265_finish(&St, &A.Out, &A.In.Seq, &FErr) ==
         VENC_H265_FINISH_OK);

   A.In.FrameType = VENC_H265_FRAME_I;
   memset(build_stream, 0xAA, 16u);
   enc_ok(&A, "build 176x144 I");
   CHECK(A.Out.HeaderLen == 0u);
   CHECK(build_stream[0] == 0xAAu);
   CHECK(A.Out.Slice.NalType == VENC_H265_NAL_CRA_NUT);
   CHECK(A.Out.Slice.SliceType == 2u);
   CHECK(A.Out.Slice.PocLsb == 1u);
   CHECK(get_entry(&A.Priv, 0x3B0u) == VENC_H265_NAL_CRA_NUT);
   CHECK(get_entry(&A.Priv, 0x3C4u) == 1u);     /* POC 低位 */
   CHECK(get_entry(&A.Priv, 0x3CCu) == 0u);     /* 参考集为空集 */
   CHECK(get_entry(&A.Priv, 0x294u) == A.In.Recn[1]);
   CHECK(venc_h265_finish(&St, &A.Out, &A.In.Seq, &FErr) ==
         VENC_H265_FINISH_OK);
   CHECK(A.In.Seq.Poc == 2u && A.In.Seq.RecnIndex == 0u);

   A.In.FrameType = VENC_H265_FRAME_P;
   enc_ok(&A, "build 176x144 P after I");
   CHECK(A.Out.Slice.NalType == VENC_H265_NAL_TRAIL_R);
   CHECK(A.Out.Slice.SliceType == 1u);
   CHECK(A.Out.Slice.PocLsb == 2u);
   CHECK(get_entry(&A.Priv, 0x294u) == A.In.Recn[1]);
}

/* 新序列直接给 P 帧与序列状态越界：新原因码 SEQ 的三个字段。 */
static void
test_build_seq_rejects (void)
{
   static TEST_ENC A;
   VENC_H265_BUILD_ERROR Err;

   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_P, 30u, 1u, 0u);
   A.In.Seq.HaveIdr = 0u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_SEQ, "seq.have_idr", 0u);
   A.In.Seq.HaveIdr = 2u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_SEQ, "seq.have_idr", 2u);
   A.In.Seq.HaveIdr = 1u;
   A.In.Seq.Poc = 65536u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_SEQ, "seq.poc", 65536u);
   A.In.Seq.Poc = 65535u;
   A.In.Seq.RecnIndex = 2u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_SEQ, "seq.recn", 2u);
   A.In.Seq.RecnIndex = 0u;
   /* IDR 帧不看入参的 POC：写进片头的是 0。 */
   A.In.FrameType = VENC_H265_FRAME_IDR;
   A.In.Seq.HaveIdr = 0u;
   A.In.Seq.Poc = 40000u;
   enc_ok(&A, "build IDR ignores poc");
   CHECK(A.Out.Slice.PocLsb == 0u);
   CHECK(get_entry(&A.Priv, 0x3C4u) == 0u);
}

/*
 * 入口的每个原因码一例（空指针、尺寸、行距、profile、level、码流容量与指针、
 * 基础段的拒绝、预留区重叠）。写表满（FRAME/TUNE 的 BUFFER）在入口走不到：
 * 入口先 venc_wtab_init 清表，1419 条也远小于上限，该码由 frame 与 tune 两层
 * 各自的用例核。
 */
static void
test_build_rejects (void)
{
   static TEST_ENC A;
   VENC_H265_BUILD_ERROR Err;

   /* 入参的指针为空。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_build(NULL, &A.Out, &Err) == VENC_H265_BUILD_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "encode") == 0);
   CHECK(venc_h265_build(&A.In, NULL, NULL) == VENC_H265_BUILD_REJ_INPUT);
   A.In.Priv = NULL;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_INPUT, "priv", 0u);
   A.In.Priv = &A.Priv;
   A.In.Layout = NULL;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_INPUT, "layout", 0u);
   A.In.Layout = &A.Layout;
   A.In.Ps = NULL;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_INPUT, "ps", 0u);
   A.In.Ps = &A.Ps;

   /* 帧类型与 QP。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   enc_ok(&A, "build QP 0");
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 51u, 0u, 0u);
   enc_ok(&A, "build QP 51");
   A.In.Qp = 52u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_QP, "qp", 52u);
   A.In.Qp = 0xFFFFFFFFu;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_QP, "qp", 0xFFFFFFFFu);
   A.In.Qp = 30u;
   A.In.FrameType = 3u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_TYPE, "frame.type", 3u);

   /* 尺寸与 profile：转成布局的原因，内层码是布局的。 */
   {
      static const uint32_t bad_profile[] = { 0u, 2u, 6u };
      static const uint32_t bad_size[][2] = {
         { 0u, 144u }, { 63u, 144u }, { 4097u, 144u },
         { 176u, 0u }, { 176u, 63u }, { 176u, 2305u },
      };
      uint32_t I;

      for (I = 0u; I < sizeof(bad_profile) / sizeof(bad_profile[0]); I++) {
         enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
         A.In.Profile = bad_profile[I];
         expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_LAYOUT, "profile",
                           bad_profile[I]);
         CHECK(Err.Inner == VENC_H265_CFG_REJ_PROFILE);
      }
      for (I = 0u; I < sizeof(bad_size) / sizeof(bad_size[0]); I++) {
         enc_setup(&A, bad_size[I][0], bad_size[I][1], VENC_H265_FRAME_P,
                   30u, 1u, 0u);
         expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_LAYOUT,
                           (bad_size[I][0] == 176u) ? "height" : "width",
                           (bad_size[I][0] == 176u) ? bad_size[I][1] :
                           bad_size[I][0]);
      }
   }

   /* 行距：小于宽、不是 16 的倍数、写不进 0x338 的 16 位。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   A.In.SrcStride = 160u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_LAYOUT, "stride", 160u);
   CHECK(Err.Inner == VENC_H265_LAYOUT_REJ_STRIDE_MIN);
   A.In.SrcStride = 200u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_LAYOUT, "stride", 200u);
   CHECK(Err.Inner == VENC_H265_LAYOUT_REJ_STRIDE_ALIGN);
   A.In.SrcStride = 65552u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_LAYOUT, "stride", 65552u);
   CHECK(Err.Inner == VENC_H265_LAYOUT_REJ_STRIDE_MAX);

   /* 参数集：level 下限不是 0 也不是十三档之一。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   A.In.LevelMin = 121u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_PS, "level", 121u);
   CHECK(Err.Inner == VENC_H265_PS_REJ_LEVEL);
   A.In.LevelMin = 0u;

   /* 码流容量：小于布局的最小值（176×144 是 103,552）；IDR 帧没有 CPU 指针。 */
   A.In.StreamCap = 103551u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_STREAM_MIN, "stream.cap",
                     103551u);
   A.In.StreamCap = (uint32_t)A.Layout.StreamMin;
   A.In.StreamCpu = NULL;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_STREAM_HDR, "stream.cpu",
                     0u);
   A.In.StreamCpu = build_stream;

   /* 基础段的拒绝：码流上界越过 4 GiB，内层码是 STREAM（5）。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   A.In.Stream = 0xFFFFFF00u;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_FRAME, "stream.cap",
                     (uint32_t)A.Layout.StreamMin);
   CHECK(Err.Inner == VENC_H265_FRAME_REJ_STREAM);
   A.In.Stream = 0x15000000u;

   /* 本地核对：码流地址落进预留区，按 TABLE 拒绝，内层码与偏移原样带出。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   A.In.ResvStart = 0x15000000ull;
   A.In.ResvSize = 0x100000ull;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_TABLE, "entry.value",
                     A.In.Stream + A.In.StreamCap - 1u);
   CHECK(Err.Inner == VENC_WTAB_REJ_IOVA_RESV);
   CHECK(Err.Detail == 0x2B0u);
}

/* 结果判定：通过时推进序列状态，每类拒绝各一次，被拒时序列状态不动。
 *
 * 结果状态的取值照 H.264 单测的同一组（0x02C 通过时是 0x9：完成位加片完成位 8
 * 的典型读数；0x4 只有安全清除位；错误位 bit4～bit9 各一遍加组合一遍；0x402C
 * 的溢出位照 0x14000065）。开发板实测的编码核结果状态没有记录：
 * rk3588gpu-win/docs/video/encode/kernel/testing.md 不存在，码率控制的回执与
 * 没有编码核状态寄存器的读数，按 H.264
 * 的口径输入。 */
static void
test_build_finish (void)
{
   static TEST_ENC A;
   VENC_H265_STATUS St;
   VENC_H265_FINISH_ERROR Err;
   VENC_H265_SEQ Seq;
   uint32_t Cap;
   uint32_t I;

   /* 176×144 的 IDR：容量 103,552，参数集 70 字节。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 26u, 0u, 0u);
   enc_ok(&A, "finish IDR");
   Cap = A.In.StreamCap;

   /* 通过：0x02C 只有完成位（0x02C 读出 1 的典型值，另有片完成位 8），0x4000 是
    * 片数据的字节数，0x402C 没有溢出位。总长度是参数集长度加它。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = Cap;
   Seq = A.In.Seq;
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) == VENC_H265_FINISH_OK);
   CHECK(Err.Code == VENC_H265_FINISH_OK);
   CHECK(A.Out.FrameBytes == 1070u);
   CHECK(A.Out.MaxPocLsb == 65536u);
   /* IDR 之后是第一帧 P：POC 1、换一份重建帧，序列从此有 IDR。 */
   CHECK(Seq.Poc == 1u);
   CHECK(Seq.RecnIndex == 1u);
   CHECK(Seq.HaveIdr == 1u);

   /* 只有 bit2（安全清除完成）没有 bit0：没有完成过一帧。 */
   Seq = A.In.Seq;
   St.Status = 0x00000004u;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
         VENC_H265_FINISH_REJ_INCOMPLETE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
   CHECK(Err.Value == 0x00000004u);
   CHECK(Seq.Poc == 0u && Seq.RecnIndex == 0u && Seq.HaveIdr == 0u);

   /* 什么都没有。 */
   St.Status = 0u;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
         VENC_H265_FINISH_REJ_INCOMPLETE);
   CHECK(Err.Value == 0u);

   /* 每个错误位单独一遍，再一遍组合：都带完成位。 */
   {
      static const uint32_t error_bits[] = {
         0x00000010u, 0x00000020u, 0x00000040u, 0x00000080u,
         0x00000100u, 0x00000200u,
      };

      for (I = 0u; I < sizeof(error_bits) / sizeof(error_bits[0]); I++) {
         St.Status = 0x00000001u | error_bits[I];
         CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
               VENC_H265_FINISH_REJ_ERROR);
         CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
         CHECK(Err.Value == St.Status);
         CHECK(Err.Bits == error_bits[I]);
         CHECK(Seq.Poc == 0u && Seq.RecnIndex == 0u);
      }

      St.Status = 0x00000001u | 0x000003F0u;
      CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
            VENC_H265_FINISH_REJ_ERROR);
      CHECK(Err.Bits == 0x000003F0u);
   }

   /* 长度：0x4000 为 0；参数集长度加它超过容量一个字节；恰好等于容量通过。 */
   St.Status = 0x00000001u;
   St.StreamBytes = 0u;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
         VENC_H265_FINISH_REJ_LENGTH_ZERO);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == 0u);
   CHECK(Err.Limit == Cap);

   St.StreamBytes = Cap - 70u + 1u;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
         VENC_H265_FINISH_REJ_LENGTH_MAX);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == Cap - 70u + 1u);
   CHECK(Err.Limit == Cap);
   CHECK(Seq.Poc == 0u && Seq.RecnIndex == 0u);

   St.StreamBytes = Cap - 70u;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) == VENC_H265_FINISH_OK);
   CHECK(A.Out.FrameBytes == Cap);

   /* 0x402C 的溢出位：bit0 为 1。 */
   Seq = A.In.Seq;
   St.StreamBytes = 100u;
   St.WritePtr = 0x14000065u;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, &Err) ==
         VENC_H265_FINISH_REJ_OVERFLOW);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.writeptr") == 0);
   CHECK(Err.Value == 0x14000065u);
   CHECK(Seq.Poc == 0u && Seq.RecnIndex == 0u);

   /* 入参的指针为空。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_finish(NULL, &A.Out, &Seq, &Err) ==
         VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status") == 0);
   CHECK(venc_h265_finish(&St, NULL, &Seq, &Err) == VENC_H265_FINISH_REJ_INPUT);
   CHECK(venc_h265_finish(&St, &A.Out, NULL, &Err) ==
         VENC_H265_FINISH_REJ_INPUT);

   /* Out 不是入口通过后的出参（模为 0）：按 INPUT 拒绝，不按 0 取模。 */
   {
      VENC_H265_OUT Blank;

      memset(&Blank, 0, sizeof(Blank));
      CHECK(venc_h265_finish(&St, &Blank, &Seq, &Err) ==
            VENC_H265_FINISH_REJ_INPUT);
      CHECK(Err.Field != NULL && strcmp(Err.Field, "out.max_poc_lsb") == 0);
   }

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h265_finish_reason_name(VENC_H265_FINISH_OK), "OK") == 0);
   CHECK(strcmp(venc_h265_finish_reason_name(VENC_H265_FINISH_REJ_OVERFLOW),
                "OVERFLOW") == 0);
   CHECK(strcmp(venc_h265_finish_reason_name(VENC_H265_FINISH_REJ_TOTAL),
                "?") == 0);
   CHECK(strcmp(venc_h265_finish_reason_name(99u), "?") == 0);
}

/* POC 的回绕：从 65535 起，sli_poc_lsb 从 65535 到 0（参考实现 hevc_frame_ref.py
 * 的 poc_lsb 一行：poc 65535 -> 65535、poc 65536 -> 0）。 */
static void
test_build_poc_wrap (void)
{
   static TEST_ENC A;
   VENC_H265_STATUS St;
   VENC_H265_SEQ Seq;

   /* IDR 通过：POC 推进到 1。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 26u, 0u, 0u);
   enc_ok(&A, "poc wrap IDR");
   St.Status = 0x00000001u;
   St.StreamBytes = 100u;
   St.WritePtr = 0u;
   St.StreamCap = A.In.StreamCap;
   Seq = A.In.Seq;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, NULL) == VENC_H265_FINISH_OK);
   CHECK(Seq.Poc == 1u);

   /* 序列状态 POC 设为 65535：这一帧的片头写 65535，通过后推进到 0。 */
   A.In.FrameType = VENC_H265_FRAME_P;
   A.In.Seq = Seq;
   A.In.Seq.Poc = 65535u;
   A.In.Priv = &A.Priv;
   A.In.Layout = &A.Layout;
   A.In.Ps = &A.Ps;
   enc_ok(&A, "poc wrap 65535");
   CHECK(A.Out.Slice.PocLsb == 65535u);
   CHECK(get_entry(&A.Priv, 0x3C4u) == 65535u);
   Seq = A.In.Seq;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, NULL) == VENC_H265_FINISH_OK);
   CHECK(Seq.Poc == 0u);

   /* 下一帧的片头写 0。 */
   A.In.Seq = Seq;
   A.In.Priv = &A.Priv;
   A.In.Layout = &A.Layout;
   A.In.Ps = &A.Ps;
   enc_ok(&A, "poc wrap 0");
   CHECK(A.Out.Slice.PocLsb == 0u);
   CHECK(get_entry(&A.Priv, 0x3C4u) == 0u);
}

/* 固定 QP 的码率决定：给与不给，入口的写表与出参逐字节相同。 */
static void
rc_cqp_set (VENC_RC_FRAME *F, uint32_t Type, uint32_t Qp)
{
   memset(F, 0, sizeof(*F));
   F->FrameType = Type;
   F->Qp = Qp;
   F->QpMin = Qp;
   F->QpMax = Qp;
   F->RcEnable = 0u;
}

static void
test_build_rc_cqp_same (void)
{
   static TEST_ENC A, B;
   VENC_RC_FRAME F;

   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   enc_ok(&A, "rc none IDR");
   enc_setup(&B, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_I, 30u);
   B.In.Rc = &F;
   enc_ok(&B, "rc cqp IDR");
   CHECK(memcmp(&A.Priv, &B.Priv, sizeof(A.Priv)) == 0);
   CHECK(memcmp(&A.Out, &B.Out, sizeof(A.Out)) == 0);
}

/*
 * CBR 1920×1080：码率段与 venc_rc_hw_params_h265 的出参相同（决定取码率状态
 * 第一帧的输出），片头的 QP 字段（0x300 与 0x3C0）等于帧 QP，帧 QP 取码率决定
 * 的、入参的不看。
 */
static void
test_build_rc_cbr (void)
{
   static TEST_ENC A;
   VENC_RC_CFG Cfg;
   VENC_RC_STATE State;
   VENC_RC_FRAME Fr;
   VENC_RC_HW Hw;
   uint32_t Value;
   uint32_t I;

   memset(&Cfg, 0, sizeof(Cfg));
   Cfg.Mode = VENC_RC_MODE_CBR;
   Cfg.TargetBps = 2000000u;
   Cfg.FpsNum = 30u;
   Cfg.FpsDen = 1u;
   Cfg.GopLen = 60u;
   Cfg.QpInit = VENC_RC_QP_AUTO;
   Cfg.QpMinI = 10u;
   Cfg.QpMaxI = 51u;
   Cfg.QpMinP = 10u;
   Cfg.QpMaxP = 51u;
   Cfg.Width = 1920u;
   Cfg.Height = 1080u;
   CHECK(venc_rc_init(&Cfg, &State, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&State, VENC_RC_FRAME_I, &Fr, NULL) ==
         VENC_RC_OK);
   CHECK(Fr.RcEnable == 1u && Fr.Qp >= 10u && Fr.Qp <= 51u);

   enc_setup(&A, 1920u, 1080u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   A.In.Rc = &Fr;
   enc_ok(&A, "rc cbr 1080p");

   CHECK(venc_rc_hw_params_h265(&Fr, A.Layout.CtbW, A.Layout.CtbH, &Hw,
                                NULL) == VENC_RC_OK);
   /* 三个基础段寄存器与码率段的 15 条一一相同。 */
   CHECK(get_entry(&A.Priv, 0x350u) == Hw.Rc);
   CHECK(get_entry(&A.Priv, 0x354u) == Hw.RcQp);
   CHECK(get_entry(&A.Priv, 0x358u) == Hw.RcTarget);
   CHECK(get_entry(&A.Priv, 0x1000u) == Hw.Adj[0]);
   CHECK(get_entry(&A.Priv, 0x1004u) == Hw.Adj[1]);
   for (I = 0u; I < 9u; I++)
      CHECK(get_entry(&A.Priv, 0x1008u + 4u * I) == Hw.Bias[I]);
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN0_SHIFT,
                              VENC_580_RC_ROI_MIN0_MASK, Hw.RoiQpMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX0_SHIFT,
                              VENC_580_RC_ROI_MAX0_MASK, Hw.RoiQpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN1_SHIFT,
                              VENC_580_RC_ROI_MIN1_MASK, Hw.RoiQpMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX1_SHIFT,
                              VENC_580_RC_ROI_MAX1_MASK, Hw.RoiQpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN2_SHIFT,
                              VENC_580_RC_ROI_MIN2_MASK, Hw.RoiQpMin);
   CHECK(get_entry(&A.Priv, 0x1030u) == Value);
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX2_SHIFT,
                              VENC_580_RC_ROI_MAX2_MASK, Hw.RoiQpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN3_SHIFT,
                              VENC_580_RC_ROI_MIN3_MASK, Hw.RoiQpMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX3_SHIFT,
                              VENC_580_RC_ROI_MAX3_MASK, Hw.RoiQpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN4_SHIFT,
                              VENC_580_RC_ROI_MIN4_MASK, Hw.RoiQpMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX4_SHIFT,
                              VENC_580_RC_ROI_MAX4_MASK, Hw.RoiQpMax);
   CHECK(get_entry(&A.Priv, 0x1034u) == Value);
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN5_SHIFT,
                              VENC_580_RC_ROI_MIN5_MASK, Hw.RoiQpMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX5_SHIFT,
                              VENC_580_RC_ROI_MAX5_MASK, Hw.RoiQpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN6_SHIFT,
                              VENC_580_RC_ROI_MIN6_MASK, Hw.RoiQpMin);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MAX6_SHIFT,
                              VENC_580_RC_ROI_MAX6_MASK, Hw.RoiQpMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_MIN7_SHIFT,
                              VENC_580_RC_ROI_MIN7_MASK, Hw.RoiQpMin);
   CHECK(get_entry(&A.Priv, 0x1038u) == Value);
   CHECK(get_entry(&A.Priv, 0x103Cu) == Hw.RoiQpMax);

   /* 开关与一行的 CTU 数是确定的：rc_en、aq_en、aq_mode 1、30 个 CTU。 */
   CHECK(get_entry(&A.Priv, 0x350u) == (1u | (1u << 1) | (1u << 2) |
                                        (30u << 12)));
   /* 片头的 QP 字段等于帧 QP：0x300 与 0x3C0；出参同。 */
   CHECK(venc_reg_field_get(get_entry(&A.Priv, 0x300u), VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK) == Fr.Qp);
   CHECK(venc_reg_field_get(get_entry(&A.Priv, 0x3C0u),
                            VENC_580_H265_SLICE_ID_QP_SHIFT,
                            VENC_580_H265_SLICE_ID_QP_MASK) == Fr.Qp);
   CHECK(A.Out.Slice.Qp == Fr.Qp);
   CHECK(A.Out.Slice.SliceQpDelta == (int32_t)Fr.Qp - 26);
}

/* 码率出参与本帧不符与码率段的取值被拒：每类的原因码、字段名与取值，内层的码
 * 取 venc_rc.h 的；每帧写表一层核码率出参的帧 QP 与本帧不同。 */
static void
test_build_rc_rejects (void)
{
   static TEST_ENC A;
   VENC_H265_BUILD_ERROR Err;
   VENC_H265_FRAME FIn;
   VENC_WTAB_PRIV Priv;
   VENC_H265_FRAME_ERROR FErr;
   VENC_RC_FRAME F;
   VENC_RC_HW Hw;

   /* 帧类型不同：码率决定的帧类型与入口的入参不同。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_P, 30u, 1u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_I, 30u);
   A.In.Rc = &F;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_RC, "rc.frame_type", 0u);
   CHECK(Err.Inner == VENC_RC_REJ_TYPE);

   /* 帧 QP 超出 0～51：字段名与入参自己的 QP 分开。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_P, 30u, 1u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 52u);
   A.In.Rc = &F;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_QP, "rc.qp", 52u);

   /* 宏块 QP 的下限大于上限。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_P, 30u, 1u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 30u);
   F.QpMin = 31u;
   F.QpMax = 30u;
   F.RcEnable = 1u;
   F.TargetBits = 60000;
   A.In.Rc = &F;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_RC, "frame.qp_min", 31u);
   CHECK(Err.Inner == VENC_RC_REJ_QP);

   /* 目标位数为负：取值按补码转成 32 位无符号数。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_P, 30u, 1u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 30u);
   F.RcEnable = 1u;
   F.TargetBits = -1;
   A.In.Rc = &F;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_RC, "frame.target_bits",
                     0xFFFFFFFFu);
   CHECK(Err.Inner == VENC_RC_REJ_BITS);

   /* 宏块级码率控制的开关不是 0 或 1。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_P, 30u, 1u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_P, 30u);
   F.RcEnable = 2u;
   A.In.Rc = &F;
   expect_enc_reject(&A, &Err, VENC_H265_BUILD_REJ_RC, "frame.rc_enable", 2u);
   CHECK(Err.Inner == VENC_RC_REJ_INPUT);

   CHECK(strcmp(venc_h265_build_reason_name(VENC_H265_BUILD_REJ_RC), "RC") ==
         0);
   CHECK(strcmp(venc_h265_build_reason_name(VENC_H265_BUILD_REJ_SEQ),
                "SEQ") == 0);
   CHECK(strcmp(venc_h265_build_reason_name(VENC_H265_BUILD_REJ_TOTAL),
                "?") == 0);
   CHECK(strcmp(venc_h265_build_reason_name(99u), "?") == 0);

   /* 每帧写表一层：码率出参的帧 QP 31 与本帧的 30 不同。 */
   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 30u, 0u, 0u);
   rc_cqp_set(&F, VENC_RC_FRAME_I, 31u);
   CHECK(venc_rc_hw_params_h265(&F, A.Layout.CtbW, A.Layout.CtbH, &Hw,
                                NULL) == VENC_RC_OK);
   memset(&FIn, 0, sizeof(FIn));
   FIn.FrameType = VENC_H265_FRAME_IDR;
   FIn.Qp = 30u;
   FIn.Layout = &A.Layout;
   FIn.Ps = &A.Ps;
   FIn.Poc = 0u;
   FIn.RecnIndex = 0u;
   FIn.SrcLuma = 0x10000000u;
   FIn.SrcChroma = 0x10080000u;
   FIn.Recn[0] = 0x20000000u;
   FIn.Recn[1] = 0x21000000u;
   FIn.Thumb[0] = 0x22000000u;
   FIn.Thumb[1] = 0x23000000u;
   FIn.Cmv[0] = 0x24000000u;
   FIn.Cmv[1] = 0x25000000u;
   FIn.Stream = 0x30000000u;
   FIn.StreamCap = 0x00800000u;
   FIn.HeaderLen = 51u;
   FIn.Rc = &Hw;
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   CHECK(venc_h265_frame_wtab(&FIn, &Priv, &FErr) == VENC_H265_FRAME_REJ_QP);
   CHECK(strcmp(FErr.Field, "rc.pic_qp") == 0);
   CHECK(FErr.Value == 31u);
   CHECK(Priv.Count == 0u);
}

/* 结果换成码率的入参：位数是整条码流的长度乘 8，QP 和原样传入，块数是编码尺寸
 * 里的 8×8 块数（176×144 是 22 × 18 = 396）；拒绝各一次；Err 可省。 */
static void
test_build_rc_result (void)
{
   static TEST_ENC A;
   VENC_H265_STATUS St;
   VENC_H265_FINISH_ERROR Err;
   VENC_H265_SEQ Seq;
   VENC_RC_RESULT Res;

   enc_setup(&A, 176u, 144u, VENC_H265_FRAME_IDR, 26u, 0u, 0u);
   enc_ok(&A, "rc result IDR");

   /* 结果判定通过：参数集 70 字节加片数据 1000 字节。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = A.In.StreamCap;
   Seq = A.In.Seq;
   CHECK(venc_h265_finish(&St, &A.Out, &Seq, NULL) == VENC_H265_FINISH_OK);
   CHECK(A.Out.FrameBytes == 1070u);

   /* 1070 字节乘 8 是 8560 位；22 × 18 是 396 个 8×8 块。 */
   memset(&Res, 0xAA, sizeof(Res));
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_rc_result(&A.Out, &A.Layout, 4608u, &Res, &Err) ==
         VENC_H265_FINISH_OK);
   CHECK(Res.FrameBits == 8560u);
   CHECK(Res.QpSum == 4608u);
   CHECK(Res.QpBlocks == 396u);
   CHECK(Err.Code == VENC_H265_FINISH_OK);

   /* Out、Layout、Res 为空，或 FrameBytes 为 0（结果判定没有通过）。 */
   CHECK(venc_h265_rc_result(NULL, &A.Layout, 0u, &Res, &Err) ==
         VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Code == VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out") == 0);
   CHECK(venc_h265_rc_result(&A.Out, NULL, 0u, &Res, &Err) ==
         VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "layout") == 0);
   CHECK(venc_h265_rc_result(&A.Out, &A.Layout, 0u, NULL, &Err) ==
         VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "result") == 0);
   {
      VENC_H265_OUT Blank;

      memset(&Blank, 0, sizeof(Blank));
      CHECK(venc_h265_rc_result(&Blank, &A.Layout, 0u, &Res, NULL) ==
            VENC_H265_FINISH_REJ_INPUT);
   }
   /* Err 可省：通过时不写、拒绝时只看返回值。 */
   CHECK(venc_h265_rc_result(&A.Out, &A.Layout, 4608u, &Res, NULL) ==
         VENC_H265_FINISH_OK);
}

/*
 * 块数按编码尺寸（宽、高各按 8 对齐）里的 8×8 块算，不按 CTU 数乘 64：硬件的
 * QP 和只累加编码尺寸里的块。1920×1080 固定 QP 10 的 QP 和 324000 是开发板实测
 * 值，块数 32400、平均 QP 10（按 CTU 数乘 64 的 32640 算出 9）。其余四组与编码
 * 探针的段同尺寸，1918×1078 编码尺寸是 1920×1080。
 */
static void
test_rc_result_blocks (void)
{
   static const struct {
      uint32_t W, H, Blocks;
   } Rows[] = {
      { 1920u, 1080u,  32400u },
      { 176u,  144u,     396u },
      { 1280u, 720u,   14400u },
      { 1918u, 1078u,  32400u },
      { 4096u, 2304u, 147456u },
   };
   VENC_H265_OUT Out;
   VENC_RC_RESULT Res;
   uint32_t K;

   memset(&Out, 0, sizeof(Out));
   Out.FrameBytes = 1000u;
   for (K = 0u; K < sizeof(Rows) / sizeof(Rows[0]); K++) {
      VENC_H265_LAYOUT Layout;

      CHECK(venc_h265_layout(Rows[K].W, Rows[K].H, VENC_H265_PROFILE_MAIN,
                             (Rows[K].W + 15u) & ~15u, &Layout, NULL) ==
            VENC_H265_LAYOUT_OK);
      CHECK(venc_h265_rc_result(&Out, &Layout, 324000u, &Res, NULL) ==
            VENC_H265_FINISH_OK);
      CHECK(Res.QpBlocks == Rows[K].Blocks);
      if (K == 0u)
         CHECK(Res.QpSum / Res.QpBlocks == 10u);
   }
}

/* 入口原因码短名逐个核对，含表外的码。 */
static void
test_build_reason_names (void)
{
   static const char *const want[] = {
      "OK", "INPUT", "LAYOUT", "PS", "TYPE", "QP", "SEQ", "STREAM_MIN",
      "STREAM_HDR", "FRAME", "TABLE", "RC",
   };
   uint32_t I;

   for (I = 0u; I < VENC_H265_BUILD_REJ_TOTAL; I++)
      CHECK(strcmp(venc_h265_build_reason_name(I), want[I]) == 0);
   CHECK(strcmp(venc_h265_build_reason_name(VENC_H265_BUILD_REJ_TOTAL),
                "?") == 0);
   CHECK(strcmp(venc_h265_build_reason_name(99u), "?") == 0);
}

int
main (void)
{
   test_data_tables();
   test_scale_spec();
   test_reason_names();
   test_frame_reason_names();
   test_frame_sizes();
   test_frame_me_cache_720p();
   test_frame_i_p();
   test_frame_rejects();
   test_frame_roi();
   test_tune_sections();
   test_tune_rejects();
   test_build_reason_names();
   test_build_idr_p();
   test_build_idr_i_p();
   test_build_seq_rejects();
   test_build_rejects();
   test_build_rc_cqp_same();
   test_build_rc_cbr();
   test_build_rc_rejects();
   test_build_finish();
   test_build_poc_wrap();
   test_build_rc_result();
   test_rc_result_blocks();

   if (failures != 0) {
      printf("venc_h265_frame: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_h265_frame: all passed\n");
   return 0;
}
