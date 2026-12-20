/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * HEVC 参数集的读回测试。读取器按规范 7.3.1～7.3.3 的语法（含本库不走的条件
 * 分支，例如 profile_tier_level 的三种保留位写法）独立实现，不调用库的位写入：
 * 读回与写入共用代码时，写错的地方读回也一样错，测不出来。七组输入由
 * venc_h265_write_headers 写出 VPS、SPS、PPS，逐字段与 VENC_H265_PS 和规范规定的
 * 常数比较；另核防竞争字节的位置与 7.4.2.1 的禁用序列。读取器自身另有指数
 * 哥伦布码与禁用序列的用例。全部在进程内运行，不访问硬件。
 * 文档：VID-ENC-HEVC
 */

#include <stdio.h>
#include <string.h>

#include "venc_h265.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* 位读取器：高位在前（7.2 的 read_bits）。读过了头时置 Fail 并停在末尾。 */
typedef struct TEST_BITS {
   const uint8_t *Data;
   uint32_t       Bits;
   uint32_t       Pos;
   int            Fail;
} TEST_BITS;

static uint32_t
tb_get (TEST_BITS *Bits, uint32_t Count)
{
   uint32_t Value = 0u;
   uint32_t I;

   if (Bits->Pos + Count > Bits->Bits) {
      Bits->Fail = 1;
      Bits->Pos = Bits->Bits;
      return 0u;
   }
   for (I = 0u; I < Count; I++) {
      uint32_t Pos = Bits->Pos + I;

      Value = (Value << 1) | ((Bits->Data[Pos / 8u] >> (7u - Pos % 8u)) & 1u);
   }
   Bits->Pos += Count;
   return Value;
}

static uint32_t
tb_ue (TEST_BITS *Bits)
{
   uint32_t Zeros = 0u;

   while (tb_get(Bits, 1u) == 0u) {
      Zeros++;
      if (Zeros > 31u || Bits->Fail != 0) {
         Bits->Fail = 1;
         return 0u;
      }
   }
   if (Zeros == 0u)
      return 0u;
   return ((1u << Zeros) | tb_get(Bits, Zeros)) - 1u;
}

static int32_t
tb_se (TEST_BITS *Bits)
{
   uint32_t Code = tb_ue(Bits);

   if ((Code & 1u) != 0u)
      return (int32_t)((Code + 1u) / 2u);
   return -(int32_t)(Code / 2u);
}

/* 校验 RBSP 尾：一个停止位，其余为零，且正好用完缓冲。 */
static void
tb_expect_trailing (TEST_BITS *Bits)
{
   CHECK(Bits->Fail == 0);
   CHECK(tb_get(Bits, 1u) == 1u);
   while (Bits->Pos < Bits->Bits)
      CHECK(tb_get(Bits, 1u) == 0u);
}

/*
 * 读 Count 个保留位并逐段核为 0。tb_get 一次最多读 32 位，33、34、35、43 位的
 * 保留位按每段至多 32 位分段读。
 */
static void
tb_zero (TEST_BITS *Bits, uint32_t Count)
{
   while (Count > 0u) {
      uint32_t Step = Count > 32u ? 32u : Count;

      CHECK(tb_get(Bits, Step) == 0u);
      Count -= Step;
   }
}

static void
tb_init (TEST_BITS *Bits, const uint8_t *Data, size_t Len)
{
   Bits->Data = Data;
   Bits->Bits = (uint32_t)Len * 8u;
   Bits->Pos = 0u;
   Bits->Fail = 0;
}

/* 去掉防竞争字节后的 RBSP；Epb 是每个防竞争字节在含起始码的整个 NAL 里的下标。 */
typedef struct TEST_NAL {
   uint8_t Rbsp[128];
   size_t  Len;
   size_t  Epb[8];
   size_t  EpbCount;
} TEST_NAL;

/*
 * 按 7.4.2.1 核起始码之后的 NAL：任何字节对齐位置不出现 00 00 00、00 00 01、
 * 00 00 02；以 00 00 03 开头的四字节序列第四个字节只能是 00～03；末字节不为 00。
 * 两条都以"前两个字节是 00 00"为前提：不在 00 00 之后的 03 不受四字节规则约束。
 */
static int
nal_check_rules (const uint8_t *Nal, size_t Len)
{
   size_t I;

   if (Len == 0u || Nal[Len - 1u] == 0x00u)
      return 0;
   for (I = 0u; I + 2u < Len; I++) {
      if (Nal[I] != 0x00u || Nal[I + 1u] != 0x00u)
         continue;
      if (Nal[I + 2u] < 0x03u)
         return 0;
      if (Nal[I + 2u] == 0x03u && I + 3u < Len && Nal[I + 3u] > 0x03u)
         return 0;
   }
   return 1;
}

/*
 * 去掉防竞争字节得到 RBSP（7.3.1.1：00 00 03 留下 00 00、丢掉 03），并记下每个
 * 丢掉的 03 在含起始码的整个 NAL 里的下标（Ebsp 下标加 4）。遇到该插 0x03 而没插的
 * 00 00 00 至 00 00 02、缓冲不够或防竞争字节超过 8 个时返回 0。
 */
static int
nal_unescape (const uint8_t *Ebsp, size_t EbspLen, TEST_NAL *Out)
{
   size_t I = 0u;
   size_t K = 0u;

   while (I < EbspLen) {
      if (I + 2u < EbspLen && Ebsp[I] == 0x00u && Ebsp[I + 1u] == 0x00u &&
          Ebsp[I + 2u] == 0x03u) {
         if (K + 2u > sizeof(Out->Rbsp))
            return 0;
         if (Out->EpbCount >= sizeof(Out->Epb) / sizeof(Out->Epb[0]))
            return 0;
         Out->Rbsp[K++] = 0x00u;
         Out->Rbsp[K++] = 0x00u;
         Out->Epb[Out->EpbCount++] = I + 2u + 4u;
         I += 3u;
         continue;
      }
      if (I + 2u < EbspLen && Ebsp[I] == 0x00u && Ebsp[I + 1u] == 0x00u &&
          Ebsp[I + 2u] <= 0x02u)
         return 0;
      if (K >= sizeof(Out->Rbsp))
         return 0;
      Out->Rbsp[K++] = Ebsp[I++];
   }
   Out->Len = K;
   return 1;
}

/*
 * 打开一个含四字节起始码 00 00 00 01 的 NAL（B.2.2：VPS、SPS、PPS 前必须有
 * zero_byte）：核起始码与 7.4.2.1 的禁用序列，再去掉防竞争字节。
 */
static int
nal_open (const uint8_t *Buf, size_t Len, TEST_NAL *Out)
{
   if (Len <= 4u || Buf[0] != 0x00u || Buf[1] != 0x00u || Buf[2] != 0x00u ||
       Buf[3] != 0x01u)
      return 0;
   if (!nal_check_rules(Buf + 4, Len - 4u))
      return 0;
   memset(Out, 0, sizeof(*Out));
   return nal_unescape(Buf + 4, Len - 4u, Out);
}

/* 读 NAL 头（7.3.1.2）并核类型；nuh_layer_id 为 0，nuh_temporal_id_plus1 为 1。 */
static void
read_nal_header (TEST_BITS *Bits, uint32_t Type)
{
   CHECK(tb_get(Bits, 1u) == 0u);      /* forbidden_zero_bit */
   CHECK(tb_get(Bits, 6u) == Type);    /* nal_unit_type */
   CHECK(tb_get(Bits, 6u) == 0u);      /* nuh_layer_id */
   CHECK(tb_get(Bits, 3u) == 1u);      /* nuh_temporal_id_plus1 */
}

static void
check_epb (const TEST_NAL *Nal, const size_t *WantEpb, size_t WantEpbCount)
{
   size_t I;

   CHECK(Nal->EpbCount == WantEpbCount);
   for (I = 0u; I < WantEpbCount && I < Nal->EpbCount; I++)
      CHECK(Nal->Epb[I] == WantEpb[I]);
}

/* 7.3.3 的 c(j)：general_profile_idc 等于 j，或第 j 个兼容标志为 1。 */
#define PTL_C(j) (ProfileIdc == (j) || Compat[(j)] != 0u)

/*
 * profile_tier_level( 1, 0 )（7.3.3）。三条保留位分支都照语法读；返回走了哪一条
 * （'A'、'B'、'C'），本库的 Main 应走 'B'。另核 general_inbld_flag 一支被走到。
 * maxNumSubLayersMinus1 为 0，子层循环与 reserved_zero_2bits 都不读。
 */
static int
parse_ptl (TEST_BITS *Bits, const VENC_H265_PS *Ps)
{
   uint32_t Compat[32];
   uint32_t ProfileIdc;
   uint32_t J;
   int      Branch;
   int      Inbld = 0;

   CHECK(tb_get(Bits, 2u) == 0u);              /* general_profile_space */
   CHECK(tb_get(Bits, 1u) == Ps->TierFlag);    /* general_tier_flag */
   ProfileIdc = tb_get(Bits, 5u);              /* general_profile_idc */
   CHECK(ProfileIdc == Ps->Profile);
   for (J = 0u; J < 32u; J++) {
      Compat[J] = tb_get(Bits, 1u);            /* general_profile_compatibility_flag[j] */
      CHECK(Compat[J] == ((J == 1u || J == 2u) ? 1u : 0u));
   }
   CHECK(tb_get(Bits, 1u) == 1u);              /* general_progressive_source_flag */
   CHECK(tb_get(Bits, 1u) == 0u);              /* general_interlaced_source_flag */
   CHECK(tb_get(Bits, 1u) == 0u);              /* general_non_packed_constraint_flag */
   CHECK(tb_get(Bits, 1u) == 0u);              /* general_frame_only_constraint_flag */

   if (PTL_C(4u) || PTL_C(5u) || PTL_C(6u) || PTL_C(7u) || PTL_C(8u) ||
       PTL_C(9u) || PTL_C(10u) || PTL_C(11u)) {
      Branch = 'A';
      /* general_max_12bit_constraint_flag 至 general_lower_bit_rate_constraint_flag */
      for (J = 0u; J < 9u; J++)
         (void)tb_get(Bits, 1u);
      if (PTL_C(5u) || PTL_C(9u) || PTL_C(10u) || PTL_C(11u)) {
         (void)tb_get(Bits, 1u);               /* general_max_14bit_constraint_flag */
         tb_zero(Bits, 33u);                   /* general_reserved_zero_33bits */
      } else {
         tb_zero(Bits, 34u);                   /* general_reserved_zero_34bits */
      }
   } else if (PTL_C(2u)) {
      Branch = 'B';
      tb_zero(Bits, 7u);                       /* general_reserved_zero_7bits */
      CHECK(tb_get(Bits, 1u) == 0u);           /* general_one_picture_only_constraint_flag */
      tb_zero(Bits, 35u);                      /* general_reserved_zero_35bits */
   } else {
      Branch = 'C';
      tb_zero(Bits, 43u);                      /* general_reserved_zero_43bits */
   }

   if (PTL_C(1u) || PTL_C(2u) || PTL_C(3u) || PTL_C(4u) || PTL_C(5u) ||
       PTL_C(9u) || PTL_C(11u)) {
      Inbld = 1;
      CHECK(tb_get(Bits, 1u) == 0u);           /* general_inbld_flag */
   } else {
      CHECK(tb_get(Bits, 1u) == 0u);           /* general_reserved_zero_bit */
   }
   CHECK(Inbld == 1);
   CHECK(tb_get(Bits, 8u) == Ps->LevelIdc);    /* general_level_idc */
   return Branch;
}

#undef PTL_C

/* video_parameter_set_rbsp()（7.3.2.1）。 */
static void
parse_vps (const uint8_t *Buf, size_t Len, const VENC_H265_PS *Ps,
           const size_t *WantEpb, size_t WantEpbCount)
{
   TEST_NAL  Nal;
   TEST_BITS Bits;
   uint32_t  MaxSubLayersMinus1;
   uint32_t  OrderingPresent;
   uint32_t  MaxLayerId;
   uint32_t  NumLayerSetsMinus1;
   uint32_t  Flag;
   uint32_t  Loops = 0u;
   uint32_t  I;
   uint32_t  J;

   if (!nal_open(Buf, Len, &Nal)) {
      CHECK(0);
      return;
   }
   check_epb(&Nal, WantEpb, WantEpbCount);
   tb_init(&Bits, Nal.Rbsp, Nal.Len);
   read_nal_header(&Bits, 32u);

   CHECK(tb_get(&Bits, 4u) == 0u);             /* vps_video_parameter_set_id */
   CHECK(tb_get(&Bits, 1u) == 1u);             /* vps_base_layer_internal_flag */
   CHECK(tb_get(&Bits, 1u) == 1u);             /* vps_base_layer_available_flag */
   CHECK(tb_get(&Bits, 6u) == 0u);             /* vps_max_layers_minus1 */
   MaxSubLayersMinus1 = tb_get(&Bits, 3u);     /* vps_max_sub_layers_minus1 */
   CHECK(MaxSubLayersMinus1 == 0u);
   CHECK(tb_get(&Bits, 1u) == 1u);             /* vps_temporal_id_nesting_flag */
   CHECK(tb_get(&Bits, 16u) == 0xFFFFu);       /* vps_reserved_0xffff_16bits */
   CHECK(parse_ptl(&Bits, Ps) == 'B');
   OrderingPresent = tb_get(&Bits, 1u);        /* vps_sub_layer_ordering_info_present_flag */
   CHECK(OrderingPresent == 1u);
   for (I = OrderingPresent != 0u ? 0u : MaxSubLayersMinus1;
        I <= MaxSubLayersMinus1 && Bits.Fail == 0; I++) {
      CHECK(tb_ue(&Bits) == Ps->MaxDecPicBufferingMinus1);
      CHECK(tb_ue(&Bits) == Ps->MaxNumReorderPics);
      CHECK(tb_ue(&Bits) == Ps->MaxLatencyIncreasePlus1);
      Loops++;
   }
   CHECK(Loops == 1u);
   MaxLayerId = tb_get(&Bits, 6u);             /* vps_max_layer_id */
   CHECK(MaxLayerId == 0u);
   NumLayerSetsMinus1 = tb_ue(&Bits);          /* vps_num_layer_sets_minus1 */
   CHECK(NumLayerSetsMinus1 == 0u);
   for (I = 1u; I <= NumLayerSetsMinus1 && Bits.Fail == 0; I++) {
      for (J = 0u; J <= MaxLayerId && Bits.Fail == 0; J++)
         (void)tb_get(&Bits, 1u);              /* layer_id_included_flag[i][j] */
   }
   Flag = tb_get(&Bits, 1u);                   /* vps_timing_info_present_flag */
   CHECK(Flag == 0u);
   if (Flag != 0u)
      return;
   Flag = tb_get(&Bits, 1u);                   /* vps_extension_flag */
   CHECK(Flag == 0u);
   if (Flag != 0u)
      return;
   tb_expect_trailing(&Bits);
   CHECK(Bits.Fail == 0);
}

/* seq_parameter_set_rbsp()（7.3.2.2.1）。 */
static void
parse_sps (const uint8_t *Buf, size_t Len, const VENC_H265_PS *Ps,
           const size_t *WantEpb, size_t WantEpbCount)
{
   TEST_NAL  Nal;
   TEST_BITS Bits;
   uint32_t  MaxSubLayersMinus1;
   uint32_t  ChromaFormatIdc;
   uint32_t  PicW;
   uint32_t  PicH;
   uint32_t  ConfWin;
   uint32_t  Left = 0u;
   uint32_t  Right = 0u;
   uint32_t  Top = 0u;
   uint32_t  Bottom = 0u;
   uint32_t  OrderingPresent;
   uint32_t  Value;
   uint32_t  I;

   if (!nal_open(Buf, Len, &Nal)) {
      CHECK(0);
      return;
   }
   check_epb(&Nal, WantEpb, WantEpbCount);
   tb_init(&Bits, Nal.Rbsp, Nal.Len);
   read_nal_header(&Bits, 33u);

   CHECK(tb_get(&Bits, 4u) == 0u);             /* sps_video_parameter_set_id */
   MaxSubLayersMinus1 = tb_get(&Bits, 3u);     /* sps_max_sub_layers_minus1 */
   CHECK(MaxSubLayersMinus1 == 0u);
   CHECK(tb_get(&Bits, 1u) == 1u);             /* sps_temporal_id_nesting_flag */
   CHECK(parse_ptl(&Bits, Ps) == 'B');
   CHECK(tb_ue(&Bits) == 0u);                  /* sps_seq_parameter_set_id */
   ChromaFormatIdc = tb_ue(&Bits);             /* chroma_format_idc */
   CHECK(ChromaFormatIdc == Ps->ChromaFormatIdc);
   if (ChromaFormatIdc == 3u)
      (void)tb_get(&Bits, 1u);                 /* separate_colour_plane_flag */
   PicW = tb_ue(&Bits);                        /* pic_width_in_luma_samples */
   PicH = tb_ue(&Bits);                        /* pic_height_in_luma_samples */
   CHECK(PicW == Ps->PicWidthInLumaSamples);
   CHECK(PicH == Ps->PicHeightInLumaSamples);
   ConfWin = tb_get(&Bits, 1u);                /* conformance_window_flag */
   CHECK(ConfWin == ((Ps->ConfWinLeft | Ps->ConfWinRight | Ps->ConfWinTop |
                      Ps->ConfWinBottom) != 0u ? 1u : 0u));
   if (ConfWin != 0u) {
      Left = tb_ue(&Bits);                     /* conf_win_left_offset */
      Right = tb_ue(&Bits);                    /* conf_win_right_offset */
      Top = tb_ue(&Bits);                      /* conf_win_top_offset */
      Bottom = tb_ue(&Bits);                   /* conf_win_bottom_offset */
   }
   CHECK(Left == Ps->ConfWinLeft);
   CHECK(Right == Ps->ConfWinRight);
   CHECK(Top == Ps->ConfWinTop);
   CHECK(Bottom == Ps->ConfWinBottom);
   /* 7.4.3.2.1：4:2:0 下 SubWidthC = SubHeightC = 2，裁剪后的宽高等于配置的宽高。 */
   CHECK(PicW - 2u * (Left + Right) == Ps->Width);
   CHECK(PicH - 2u * (Top + Bottom) == Ps->Height);
   CHECK(tb_ue(&Bits) == 0u);                  /* bit_depth_luma_minus8 */
   CHECK(tb_ue(&Bits) == 0u);                  /* bit_depth_chroma_minus8 */
   CHECK(tb_ue(&Bits) == Ps->Log2MaxPocLsbMinus4);
   OrderingPresent = tb_get(&Bits, 1u);        /* sps_sub_layer_ordering_info_present_flag */
   CHECK(OrderingPresent == 1u);
   for (I = OrderingPresent != 0u ? 0u : MaxSubLayersMinus1;
        I <= MaxSubLayersMinus1 && Bits.Fail == 0; I++) {
      CHECK(tb_ue(&Bits) == Ps->MaxDecPicBufferingMinus1);
      CHECK(tb_ue(&Bits) == Ps->MaxNumReorderPics);
      CHECK(tb_ue(&Bits) == Ps->MaxLatencyIncreasePlus1);
   }
   CHECK(tb_ue(&Bits) == Ps->Log2MinCbMinus3);
   CHECK(tb_ue(&Bits) == Ps->Log2DiffMaxMinCb);
   CHECK(tb_ue(&Bits) == Ps->Log2MinTbMinus2);
   CHECK(tb_ue(&Bits) == Ps->Log2DiffMaxMinTb);
   CHECK(tb_ue(&Bits) == Ps->MaxTrDepthInter);
   CHECK(tb_ue(&Bits) == Ps->MaxTrDepthIntra);
   Value = tb_get(&Bits, 1u);                  /* scaling_list_enabled_flag */
   CHECK(Value == Ps->ScalingListEnabled);
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   CHECK(tb_get(&Bits, 1u) == Ps->AmpEnabled);
   CHECK(tb_get(&Bits, 1u) == Ps->SaoEnabled);
   Value = tb_get(&Bits, 1u);                  /* pcm_enabled_flag */
   CHECK(Value == Ps->PcmEnabled);
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   Value = tb_ue(&Bits);                       /* num_short_term_ref_pic_sets */
   CHECK(Value == Ps->NumShortTermRefPicSets);
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   Value = tb_get(&Bits, 1u);                  /* long_term_ref_pics_present_flag */
   CHECK(Value == Ps->LongTermRefsPresent);
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   CHECK(tb_get(&Bits, 1u) == Ps->TemporalMvpEnabled);
   CHECK(tb_get(&Bits, 1u) == Ps->StrongIntraSmoothing);
   Value = tb_get(&Bits, 1u);                  /* vui_parameters_present_flag */
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   Value = tb_get(&Bits, 1u);                  /* sps_extension_present_flag */
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   tb_expect_trailing(&Bits);
   CHECK(Bits.Fail == 0);
}

/* pic_parameter_set_rbsp()（7.3.2.3.1）。 */
static void
parse_pps (const uint8_t *Buf, size_t Len, const VENC_H265_PS *Ps,
           const size_t *WantEpb, size_t WantEpbCount)
{
   TEST_NAL  Nal;
   TEST_BITS Bits;
   uint32_t  Value;
   uint32_t  DiffCuQpDeltaDepth = 0u;
   uint32_t  LoopFilterAcrossTiles;
   uint32_t  DeblockControl;
   uint32_t  OverrideEnabled = 0u;
   uint32_t  DeblockDisabled = 0u;
   int32_t   BetaOffsetDiv2 = 0;
   int32_t   TcOffsetDiv2 = 0;

   if (!nal_open(Buf, Len, &Nal)) {
      CHECK(0);
      return;
   }
   check_epb(&Nal, WantEpb, WantEpbCount);
   tb_init(&Bits, Nal.Rbsp, Nal.Len);
   read_nal_header(&Bits, 34u);

   CHECK(tb_ue(&Bits) == 0u);                  /* pps_pic_parameter_set_id */
   CHECK(tb_ue(&Bits) == 0u);                  /* pps_seq_parameter_set_id */
   CHECK(tb_get(&Bits, 1u) == Ps->DependentSliceSegments);
   CHECK(tb_get(&Bits, 1u) == Ps->OutputFlagPresent);
   CHECK(tb_get(&Bits, 3u) == Ps->NumExtraSliceHeaderBits);
   CHECK(tb_get(&Bits, 1u) == Ps->SignDataHiding);
   CHECK(tb_get(&Bits, 1u) == Ps->CabacInitPresent);
   CHECK(tb_ue(&Bits) == Ps->NumRefIdxL0 - 1u);
   CHECK(tb_ue(&Bits) == Ps->NumRefIdxL1 - 1u);
   CHECK(tb_se(&Bits) == (int32_t)Ps->PicInitQp - 26);   /* init_qp_minus26 */
   CHECK(tb_get(&Bits, 1u) == Ps->ConstrainedIntraPred);
   CHECK(tb_get(&Bits, 1u) == Ps->TransformSkip);
   Value = tb_get(&Bits, 1u);                  /* cu_qp_delta_enabled_flag */
   CHECK(Value == Ps->CuQpDeltaEnabled);
   if (Value != 0u)
      DiffCuQpDeltaDepth = tb_ue(&Bits);       /* diff_cu_qp_delta_depth */
   CHECK(DiffCuQpDeltaDepth == Ps->DiffCuQpDeltaDepth);
   CHECK(tb_se(&Bits) == Ps->CbQpOffset);      /* pps_cb_qp_offset */
   CHECK(tb_se(&Bits) == Ps->CrQpOffset);      /* pps_cr_qp_offset */
   CHECK(tb_get(&Bits, 1u) == Ps->SliceChromaQpOffsetsPresent);
   CHECK(tb_get(&Bits, 1u) == Ps->WeightedPred);
   CHECK(tb_get(&Bits, 1u) == Ps->WeightedBipred);
   CHECK(tb_get(&Bits, 1u) == Ps->TransquantBypass);
   Value = tb_get(&Bits, 1u);                  /* tiles_enabled_flag */
   CHECK(Value == Ps->TilesEnabled);
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   CHECK(tb_get(&Bits, 1u) == Ps->EntropyCodingSync);
   /* tiles_enabled_flag 为 0：tile 一段不出现，loop_filter_across_tiles_enabled_flag 推断为 1。 */
   LoopFilterAcrossTiles = 1u;
   CHECK(LoopFilterAcrossTiles == Ps->LoopFilterAcrossTiles);
   CHECK(tb_get(&Bits, 1u) == Ps->LoopFilterAcrossSlices);
   DeblockControl = tb_get(&Bits, 1u);         /* deblocking_filter_control_present_flag */
   CHECK(DeblockControl == Ps->DeblockingControlPresent);
   if (DeblockControl != 0u) {
      OverrideEnabled = tb_get(&Bits, 1u);     /* deblocking_filter_override_enabled_flag */
      DeblockDisabled = tb_get(&Bits, 1u);     /* pps_deblocking_filter_disabled_flag */
      if (DeblockDisabled == 0u) {
         BetaOffsetDiv2 = tb_se(&Bits);        /* pps_beta_offset_div2 */
         TcOffsetDiv2 = tb_se(&Bits);          /* pps_tc_offset_div2 */
      }
   }
   CHECK(OverrideEnabled == Ps->DeblockingOverrideEnabled);
   CHECK(DeblockDisabled == Ps->PpsDeblockingDisabled);
   CHECK(BetaOffsetDiv2 == Ps->BetaOffsetDiv2);
   CHECK(TcOffsetDiv2 == Ps->TcOffsetDiv2);
   Value = tb_get(&Bits, 1u);                  /* pps_scaling_list_data_present_flag */
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   CHECK(tb_get(&Bits, 1u) == Ps->ListsModificationPresent);
   CHECK(tb_ue(&Bits) == Ps->Log2ParallelMergeLevelMinus2);
   CHECK(tb_get(&Bits, 1u) == Ps->SliceHeaderExtensionPresent);
   Value = tb_get(&Bits, 1u);                  /* pps_extension_present_flag */
   CHECK(Value == 0u);
   if (Value != 0u)
      return;
   tb_expect_trailing(&Bits);
   CHECK(Bits.Fail == 0);
}

/* 读取器自身：指数哥伦布码（9.2 与 Table 9-3 的例子）、定长读与读过头。 */
static void
test_reader (void)
{
   static const struct {
      uint8_t  Data[2];
      uint32_t Len;
      uint32_t Value;
      uint32_t Pos;      /* 0 表示不核位置 */
   } UeCases[] = {
      { { 0x80u, 0x00u }, 1u,   0u,  1u },
      { { 0x40u, 0x00u }, 1u,   1u,  3u },
      { { 0x60u, 0x00u }, 1u,   2u,  0u },
      { { 0x20u, 0x00u }, 1u,   3u,  5u },
      { { 0x28u, 0x00u }, 1u,   4u,  0u },
      { { 0x1Au, 0x00u }, 1u,  12u,  7u },
      { { 0x01u, 0x62u }, 2u, 176u, 15u },   /* 000000010110001 */
   };
   static const struct {
      uint8_t Data;
      int32_t Value;
   } SeCases[] = {
      { 0x80u,  0 },
      { 0x40u,  1 },
      { 0x60u, -1 },
      { 0x20u,  2 },
      { 0x28u, -2 },
   };
   static const uint8_t Ones[2] = { 0xFFu, 0xFFu };
   static const uint8_t Zero[1] = { 0x00u };
   TEST_BITS Bits;
   size_t    I;

   for (I = 0u; I < sizeof(UeCases) / sizeof(UeCases[0]); I++) {
      tb_init(&Bits, UeCases[I].Data, UeCases[I].Len);
      CHECK(tb_ue(&Bits) == UeCases[I].Value);
      CHECK(Bits.Fail == 0);
      if (UeCases[I].Pos != 0u)
         CHECK(Bits.Pos == UeCases[I].Pos);
   }
   for (I = 0u; I < sizeof(SeCases) / sizeof(SeCases[0]); I++) {
      tb_init(&Bits, &SeCases[I].Data, 1u);
      CHECK(tb_se(&Bits) == SeCases[I].Value);
      CHECK(Bits.Fail == 0);
   }
   tb_init(&Bits, Ones, sizeof(Ones));
   CHECK(tb_get(&Bits, 16u) == 0xFFFFu);
   CHECK(Bits.Fail == 0);
   /* 八个 0 之后没有 1：读过了头。 */
   tb_init(&Bits, Zero, sizeof(Zero));
   (void)tb_ue(&Bits);
   CHECK(Bits.Fail != 0);
}

/* nal_open 对起始码、7.4.2.1 禁用序列与防竞争字节的处理。 */
static void
test_rules (void)
{
   static const uint8_t Ok[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0x80 };
   static const uint8_t Short[] = { 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C };
   static const uint8_t Has001[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x00, 0x00, 0x01, 0x80 };
   static const uint8_t Has000[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x00, 0x00, 0x00, 0x80 };
   static const uint8_t Epb04[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x00, 0x00, 0x03, 0x04, 0x80 };
   static const uint8_t Epb01[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x00, 0x00, 0x03, 0x01, 0x80 };
   static const uint8_t Tail00[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x80, 0x00 };
   static const uint8_t Lone03[] = { 0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x03, 0xC0, 0x80 };
   static const uint8_t Epb01Rbsp[] = { 0x40, 0x01, 0x00, 0x00, 0x01, 0x80 };
   static const uint8_t Lone03Rbsp[] = { 0x40, 0x01, 0x03, 0xC0, 0x80 };
   TEST_NAL Nal;

   CHECK(nal_open(Ok, sizeof(Ok), &Nal) == 1);
   CHECK(nal_open(Short, sizeof(Short), &Nal) == 0);
   CHECK(nal_open(Has001, sizeof(Has001), &Nal) == 0);
   CHECK(nal_open(Has000, sizeof(Has000), &Nal) == 0);
   CHECK(nal_open(Epb04, sizeof(Epb04), &Nal) == 0);

   CHECK(nal_open(Epb01, sizeof(Epb01), &Nal) == 1);
   CHECK(Nal.EpbCount == 1u);
   CHECK(Nal.Epb[0] == 8u);
   CHECK(Nal.Len == sizeof(Epb01Rbsp));
   CHECK(memcmp(Nal.Rbsp, Epb01Rbsp, sizeof(Epb01Rbsp)) == 0);

   CHECK(nal_open(Tail00, sizeof(Tail00), &Nal) == 0);

   CHECK(nal_open(Lone03, sizeof(Lone03), &Nal) == 1);
   CHECK(Nal.EpbCount == 0u);
   CHECK(Nal.Len == sizeof(Lone03Rbsp));
   CHECK(memcmp(Nal.Rbsp, Lone03Rbsp, sizeof(Lone03Rbsp)) == 0);
}

/*
 * 七组尺寸写出参数集后逐字段读回。三个 NAL 的防竞争字节位置七组都相同：VPS 与
 * SPS 各三处，都落在 profile_tier_level 的全零段里，与尺寸无关；PPS 没有。
 */
static void
test_parse (void)
{
   static const struct {
      uint32_t Width;
      uint32_t Height;
      uint32_t LevelMin;
      uint32_t LevelIdc;
      uint32_t ConfRight;
      uint32_t ConfBottom;
      uint32_t VpsLen;
      uint32_t SpsLen;
      uint32_t PpsLen;
   } Cases[] = {
      {   64u,   64u,   0u,  30u, 0u, 0u, 27u, 31u, 11u },
      {  176u,  144u,   0u,  60u, 0u, 0u, 27u, 32u, 11u },
      { 1280u,  720u,   0u,  93u, 0u, 0u, 27u, 33u, 11u },
      { 1920u, 1080u,   0u, 120u, 0u, 0u, 27u, 33u, 11u },
      { 1918u, 1078u,   0u, 120u, 1u, 1u, 27u, 34u, 11u },
      { 4096u, 2304u,   0u, 180u, 0u, 0u, 27u, 34u, 11u },
      {  176u,  144u, 120u, 120u, 0u, 0u, 27u, 32u, 11u },
   };
   static const size_t VpsEpb[3] = { 14u, 19u, 22u };
   static const size_t SpsEpb[3] = { 11u, 16u, 19u };
   size_t I;

   for (I = 0u; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      uint8_t            Buf[128];
      VENC_H265_PS       Ps;
      VENC_H265_PS_ERROR Err;
      uint32_t           Rc;

      memset(Buf, 0, sizeof(Buf));
      memset(&Ps, 0, sizeof(Ps));
      memset(&Err, 0, sizeof(Err));
      Rc = venc_h265_write_headers(Cases[I].Width, Cases[I].Height,
                                   VENC_H265_PROFILE_MAIN, Cases[I].LevelMin,
                                   Buf, sizeof(Buf), &Ps, &Err);
      CHECK(Rc == 0u);
      if (Rc != 0u) {
         printf("case %u: %ux%u rejected, code %u value %u\n", (unsigned)I,
                (unsigned)Cases[I].Width, (unsigned)Cases[I].Height,
                (unsigned)Err.Code, (unsigned)Err.Value);
         continue;
      }
      CHECK(Ps.LevelIdc == Cases[I].LevelIdc);
      CHECK(Ps.ConfWinLeft == 0u);
      CHECK(Ps.ConfWinTop == 0u);
      CHECK(Ps.ConfWinRight == Cases[I].ConfRight);
      CHECK(Ps.ConfWinBottom == Cases[I].ConfBottom);
      CHECK(Ps.VpsLen == Cases[I].VpsLen);
      CHECK(Ps.SpsLen == Cases[I].SpsLen);
      CHECK(Ps.PpsLen == Cases[I].PpsLen);
      if ((size_t)Ps.VpsLen + Ps.SpsLen + Ps.PpsLen > sizeof(Buf)) {
         CHECK(0);
         continue;
      }
      parse_vps(Buf, Ps.VpsLen, &Ps, VpsEpb, 3u);
      parse_sps(Buf + Ps.VpsLen, Ps.SpsLen, &Ps, SpsEpb, 3u);
      parse_pps(Buf + Ps.VpsLen + Ps.SpsLen, Ps.PpsLen, &Ps, NULL, 0u);
   }
}

int
main (void)
{
   test_reader();
   test_rules();
   test_parse();

   if (failures != 0) {
      printf("venc_h265_parse: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_h265_parse: all passed\n");
   return 0;
}
