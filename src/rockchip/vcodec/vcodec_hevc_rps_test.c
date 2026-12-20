/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 片头解析（vcodec_hevc_slice.c）与参考集表（vcodec_hevc_rps.c）的主机单测。
 *
 * 片头解析的用例用按最高位先写的位写入器拼 RBSP，再插防竞争字节、套起始码与
 * NAL 头：
 *   - IDR 片段没有 POC 与参考集两节。
 *   - 参考集用 SPS 下标时，wNumBitsForShortTermRPSInSlice 填 0 或下标位数都
 *     接受；显式集合时须等于集合体的位数。
 *   - 显式且不预测的集合：负数、正数的个数与两组标志。
 *   - 显式且预测的集合：delta_idx_minus1、delta_rps 与 used/use_delta 两组
 *     标志，循环项数取 ucNumDeltaPocsOfRefRpsIdx。
 *   - 长期参考经 lt_idx_sps 引用 SPS 与显式两种写法，delta_poc_msb_cycle。
 *   - num_extra_slice_header_bits 与 output_flag_present_flag。
 *   - 依赖片段与其后片段只核 NAL 类型。
 *   - 防竞争字节被去掉。
 *   - 位数与 DXVA 不符、first_slice_segment_in_pic_flag 不是 1、NAL 类型不是
 *     片段、没有起始码、语法值越界与入参为空时的原因码与字段。
 *
 * 参考集表的用例带一个"硬件模型"：它按表布局从写好的 3,200 字节表里读出一项
 * 短期集合或长期项，再按 H.265 7.4.8 由表与片头语法推出参考集，与 DXVA 的
 * RefPicList 与 RefPicSetStCurrBefore/After 还原的集合比较（预测反推比"用于
 * 本帧"的子序列，Foll 项按 8.3.2 可以缺失）。覆盖：
 *   - 片头用 SPS 下标、显式且不预测、显式且预测（delta_idx_minus1 为 0 与
 *     最大、delta_rps 正负、use_delta_flag 全 0 与部分 0、DPB 缺 StFoll）。
 *   - 长期参考经 lt_idx_sps 与显式、delta_poc_msb_present_flag 为 1、同一
 *     POC 低位的两个长期参考按完整 POC 定位、DeltaPocMsbCycleLt 的累加、
 *     Foll 长期项缺失、缺失参考。
 *   - IDR 帧不还原 RefPicList。
 *   - 反推无解与用于本帧的长期参考配不上两种拒绝。
 * 文档：VID-REG-HEVC
 */

#include <stdio.h>
#include <string.h>

#include "vcodec_hevc.h"

/* 用例里用到的 NAL 类型。 */
#define NAL_TRAIL_R    1u
#define NAL_BLA_W_LP  16u
#define NAL_IDR_W_RADL 19u
#define NAL_IDR_N_LP   20u
#define NAL_VPS       32u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                        \
         failures++;                                                          \
      }                                                                        \
   } while (0)

/* 按最高位先写的位写入器，只用于拼 RBSP。 */
typedef struct TEST_BITS {
   uint8_t  Data[256];
   uint32_t Pos;
} TEST_BITS;

static void
tb_init (TEST_BITS *B)
{
   memset(B, 0, sizeof(*B));
}

static void
tb_put (TEST_BITS *B, uint32_t Value, uint32_t Width)
{
   uint32_t i;

   for (i = 0u; i < Width; i++) {
      uint32_t Bit = (Value >> (Width - 1u - i)) & 1u;

      if (Bit != 0u)
         B->Data[B->Pos / 8u] |= (uint8_t)(1u << (7u - B->Pos % 8u));
      B->Pos++;
   }
}

static void
tb_ue (TEST_BITS *B, uint32_t Value)
{
   uint32_t Code = Value + 1u;
   uint32_t Bits = 0u;      /* 前导 0 的个数 = floor(log2(Code)) */

   while ((Code >> (Bits + 1u)) != 0u)
      Bits++;
   tb_put(B, 0u, Bits);
   tb_put(B, Code, Bits + 1u);
}

/*
 * 把位串换成字节，并在 00 00 之后、00～03 之前插入防竞争字节 03；返回字节数。
 */
static uint32_t
tb_ebsp (const TEST_BITS *B, uint8_t *Out)
{
   uint32_t Bytes = (B->Pos + 7u) / 8u;
   uint32_t Zeroes = 0u;
   uint32_t i;
   uint32_t N = 0u;

   for (i = 0u; i < Bytes; i++) {
      uint8_t Byte = B->Data[i];

      if (Zeroes >= 2u && Byte <= 0x03u) {
         Out[N++] = 0x03u;
         Zeroes = 0u;
      }
      Out[N++] = Byte;
      Zeroes = (Byte == 0u) ? Zeroes + 1u : 0u;
   }
   return N;
}

/* 一帧的码流与片控制数组。 */
typedef struct TEST_STREAM {
   uint8_t                Data[1024];
   uint32_t               Size;
   DXVA_Slice_HEVC_Short  Slices[8];
   uint32_t               SliceCount;
} TEST_STREAM;

static void
stream_init (TEST_STREAM *S)
{
   memset(S, 0, sizeof(*S));
}

static void
stream_add (TEST_STREAM *S, uint32_t NalType, const TEST_BITS *B)
{
   uint8_t Payload[512];
   uint32_t N = tb_ebsp(B, Payload);
   uint32_t i;
   DXVA_Slice_HEVC_Short *Slice = &S->Slices[S->SliceCount++];

   Slice->BSNALunitDataLocation = S->Size;
   S->Data[S->Size++] = 0x00u;
   S->Data[S->Size++] = 0x00u;
   S->Data[S->Size++] = 0x01u;
   S->Data[S->Size++] = (uint8_t)((NalType << 1) & 0x7Eu);
   S->Data[S->Size++] = 0x01u;
   for (i = 0u; i < N; i++)
      S->Data[S->Size++] = Payload[i];
   Slice->SliceBytesInBuffer = S->Size - Slice->BSNALunitDataLocation;
   Slice->wBadSliceChopping = 0u;
}

static void
pic_base (DXVA_PicParams_HEVC *Pic)
{
   memset(Pic, 0, sizeof(*Pic));
   Pic->log2_max_pic_order_cnt_lsb_minus4 = 4u;   /* POC 8 位 */
   Pic->num_short_term_ref_pic_sets = 0u;
   Pic->num_long_term_ref_pics_sps = 0u;
}

/* 片头到 slice_type 为止的公共前缀；first 为 1，没有依赖标志与地址。 */
static void
put_prefix (TEST_BITS *B, uint32_t NalType, const DXVA_PicParams_HEVC *Pic,
            uint32_t First, uint32_t Pps, uint32_t SliceType)
{
   uint32_t i;

   tb_put(B, First, 1u);
   if (NalType >= 16u && NalType <= 23u)
      tb_put(B, 1u, 1u);         /* no_output_of_prior_pics_flag */
   tb_ue(B, Pps);
   for (i = 0u; i < Pic->num_extra_slice_header_bits; i++)
      tb_put(B, 0u, 1u);
   tb_ue(B, SliceType);
   if (Pic->output_flag_present_flag != 0u)
      tb_put(B, 1u, 1u);         /* pic_output_flag */
}

static void
test_idr (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_IDR_W_RADL, &Pic, 1u, 5u, 2u);
   tb_put(&B, 0xABCDu, 16u);      /* 片体，不解析 */
   stream_add(&S, NAL_IDR_W_RADL, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "IDR parse code %u field %s", Err.Code, Err.Field ? Err.Field : "-");
   CHECK(Out.NalUnitType == NAL_IDR_W_RADL, "IDR nal type %u",
         Out.NalUnitType);
   CHECK(Out.FirstSliceSegmentInPicFlag == 1u, "IDR first flag");
   CHECK(Out.PpsId == 5u, "IDR pps %u", Out.PpsId);
   CHECK(Out.SliceType == 2u, "IDR slice type %u", Out.SliceType);
   CHECK(Out.PicOrderCntLsb == 0u, "IDR has no POC");
   CHECK(Out.ShortTermRefPicSetSpsFlag == 0u, "IDR has no RPS flag");
   CHECK(Out.StRps.Present == 0u, "IDR has no slice RPS");
   CHECK(Out.ShortTermRpsBits == 0u, "IDR RPS bits %u",
         Out.ShortTermRpsBits);
}

static void
test_st_rps_index (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 2u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 2u, 1u);
   tb_put(&B, 0xA5u, 8u);               /* slice_pic_order_cnt_lsb */
   tb_put(&B, 1u, 1u);                  /* short_term_ref_pic_set_sps_flag */
   tb_put(&B, 2u, 2u);                  /* short_term_ref_pic_set_idx */
   tb_put(&B, 0x55u, 8u);               /* 片体 */
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "index parse code %u field %s", Err.Code, Err.Field ? Err.Field : "-");
   CHECK(Out.PicOrderCntLsb == 0xA5u, "index POC %u", Out.PicOrderCntLsb);
   CHECK(Out.ShortTermRefPicSetSpsFlag == 1u, "index sps flag");
   CHECK(Out.ShortTermRefPicSetIdx == 2u, "index idx %u",
         Out.ShortTermRefPicSetIdx);
   CHECK(Out.StRps.Present == 0u, "index has no slice RPS");
   CHECK(Out.ShortTermRpsBits == 2u, "index bits %u", Out.ShortTermRpsBits);
   CHECK(Out.ShortTermRpsBitsDxva == 2u, "index DXVA bits %u",
         Out.ShortTermRpsBitsDxva);
}

/*
 * SPS 下标时 wNumBitsForShortTermRPSInSlice 的两种填法：MPP 的解析器只在
 * sps_flag 为 0 时填写，SPS 下标时为 0；也有主机填下标的位数（2，见
 * test_st_rps_index）。两种都接受，其它值（3）拒绝（test_reject）。显式集合时
 * 填 0 仍拒绝：这时字段是集合体的位数，不等说明两边解析不一致。
 */
static void
test_st_rps_bits_zero (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 0u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x10u, 8u);               /* slice_pic_order_cnt_lsb */
   tb_put(&B, 1u, 1u);                  /* short_term_ref_pic_set_sps_flag */
   tb_put(&B, 1u, 2u);                  /* short_term_ref_pic_set_idx */
   tb_put(&B, 0x55u, 8u);               /* 片体 */
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "bits zero parse code %u field %s value %u", Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(Out.ShortTermRefPicSetIdx == 1u, "bits zero idx %u",
         Out.ShortTermRefPicSetIdx);
   CHECK(Out.ShortTermRpsBits == 2u && Out.ShortTermRpsBitsDxva == 0u,
         "bits zero bits %u dxva %u", Out.ShortTermRpsBits,
         Out.ShortTermRpsBitsDxva);

   /* 显式集合（inter_ref_pic_set_prediction_flag 0、两个 ue(0)，3 位）填 0：
    * 拒绝。 */
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x10u, 8u);
   tb_put(&B, 0u, 1u);                  /* short_term_ref_pic_set_sps_flag */
   tb_put(&B, 0u, 1u);                  /* inter_ref_pic_set_prediction_flag */
   tb_ue(&B, 0u);                       /* num_negative_pics */
   tb_ue(&B, 0u);                       /* num_positive_pics */
   tb_put(&B, 0x55u, 8u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_BITS,
         "bits zero explicit code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "wNumBitsForShortTermRPSInSlice") == 0 &&
         Err.Value == 0u, "bits zero explicit field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
}

static void
test_st_rps_explicit (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 2u;
   Pic.wNumBitsForShortTermRPSInSlice = 17u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x0Fu, 8u);
   tb_put(&B, 0u, 1u);                  /* sps flag = 0 */
   tb_put(&B, 0u, 1u);                  /* inter_ref_pic_set_prediction_flag */
   tb_ue(&B, 2u);                       /* num_negative_pics */
   tb_ue(&B, 1u);                       /* num_positive_pics */
   tb_ue(&B, 0u); tb_put(&B, 1u, 1u);   /* delta_poc_s0_minus1 = 0, used */
   tb_ue(&B, 2u); tb_put(&B, 0u, 1u);   /* delta_poc_s0_minus1 = 2, unused */
   tb_ue(&B, 1u); tb_put(&B, 1u, 1u);   /* delta_poc_s1_minus1 = 1, used */
   tb_put(&B, 0x77u, 8u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "explicit code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.StRps.Present == 1u, "explicit present");
   CHECK(Out.StRps.InterRefPicSetPredictionFlag == 0u, "explicit inter");
   CHECK(Out.StRps.NumNegativePics == 2u, "explicit neg %u",
         Out.StRps.NumNegativePics);
   CHECK(Out.StRps.NumPositivePics == 1u, "explicit pos %u",
         Out.StRps.NumPositivePics);
   CHECK(Out.StRps.DeltaPocS0Minus1[0] == 0u &&
         Out.StRps.DeltaPocS0Minus1[1] == 2u, "explicit s0 values");
   CHECK(Out.StRps.UsedByCurrPicS0Flag[0] == 1u &&
         Out.StRps.UsedByCurrPicS0Flag[1] == 0u, "explicit s0 flags");
   CHECK(Out.StRps.DeltaPocS1Minus1[0] == 1u &&
         Out.StRps.UsedByCurrPicS1Flag[0] == 1u, "explicit s1");
   CHECK(Out.ShortTermRpsBits == 17u, "explicit bits %u",
         Out.ShortTermRpsBits);
}

static void
test_st_rps_predicted (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 3u;
   Pic.ucNumDeltaPocsOfRefRpsIdx = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 14u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 1u, 0u);
   tb_put(&B, 0x11u, 8u);
   tb_put(&B, 0u, 1u);                  /* sps flag = 0 */
   tb_put(&B, 1u, 1u);                  /* inter prediction */
   tb_ue(&B, 1u);                       /* delta_idx_minus1 */
   tb_put(&B, 1u, 1u);                  /* delta_rps_sign */
   tb_ue(&B, 2u);                       /* abs_delta_rps_minus1 -> -3 */
   tb_put(&B, 1u, 1u);                        /* j = 0: used */
   tb_put(&B, 0u, 1u); tb_put(&B, 1u, 1u);     /* j = 1: unused, use_delta */
   tb_put(&B, 0u, 1u); tb_put(&B, 0u, 1u);     /* j = 2: unused, no delta */
   tb_put(&B, 1u, 1u);                        /* j = 3: used */
   tb_put(&B, 0x66u, 8u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "predicted code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.StRps.InterRefPicSetPredictionFlag == 1u, "predicted inter");
   CHECK(Out.StRps.DeltaIdxMinus1 == 1u, "predicted delta_idx %u",
         Out.StRps.DeltaIdxMinus1);
   CHECK(Out.StRps.DeltaRps == -3, "predicted delta_rps %d",
         Out.StRps.DeltaRps);
   CHECK(Out.StRps.NumDeltaPocsOfRefRpsIdx == 3u, "predicted ucNum %u",
         Out.StRps.NumDeltaPocsOfRefRpsIdx);
   CHECK(Out.StRps.UsedByCurrPicFlag[0] == 1u &&
         Out.StRps.UsedByCurrPicFlag[1] == 0u &&
         Out.StRps.UsedByCurrPicFlag[2] == 0u &&
         Out.StRps.UsedByCurrPicFlag[3] == 1u, "predicted used flags");
   CHECK(Out.StRps.UseDeltaFlag[1] == 1u && Out.StRps.UseDeltaFlag[2] == 0u,
         "predicted use_delta flags");
   CHECK(Out.ShortTermRpsBits == 14u, "predicted bits %u",
         Out.ShortTermRpsBits);
}

static void
test_long_term (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   /* 经 lt_idx_sps 引用 SPS 的列表一项，再显式一项。 */
   pic_base(&Pic);
   Pic.long_term_ref_pics_present_flag = 1u;
   Pic.num_long_term_ref_pics_sps = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 2u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 1u, 2u);
   tb_put(&B, 0x3Cu, 8u);
   tb_put(&B, 0u, 1u);                  /* sps flag = 0 */
   tb_ue(&B, 0u);                       /* num_negative_pics */
   tb_ue(&B, 0u);                       /* num_positive_pics */
   tb_ue(&B, 1u);                       /* num_long_term_sps */
   tb_ue(&B, 1u);                       /* num_long_term_pics */
   tb_put(&B, 2u, 2u);                  /* lt_idx_sps: ceil_log2(3) = 2 位 */
   tb_put(&B, 1u, 1u);                  /* delta_poc_msb_present_flag */
   tb_ue(&B, 3u);                       /* delta_poc_msb_cycle_lt */
   tb_put(&B, 0x3Cu, 8u);               /* poc_lsb_lt */
   tb_put(&B, 1u, 1u);                  /* used_by_curr_pic_lt_flag */
   tb_put(&B, 0u, 1u);                  /* delta_poc_msb_present_flag */
   tb_put(&B, 0x12u, 8u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "long term code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.LtRps.Count == 2u, "lt count %u", Out.LtRps.Count);
   CHECK(Out.LtRps.NumLongTermSps == 1u, "lt num sps %u",
         Out.LtRps.NumLongTermSps);
   CHECK(Out.LtRps.NumLongTermPics == 1u, "lt num pics %u",
         Out.LtRps.NumLongTermPics);
   CHECK(Out.LtRps.LtIdxSps[0] == 2u, "lt_idx_sps %u",
         Out.LtRps.LtIdxSps[0]);
   CHECK(Out.LtRps.DeltaPocMsbPresentFlag[0] == 1u &&
         Out.LtRps.DeltaPocMsbCycleLt[0] == 3u, "lt msb cycle");
   CHECK(Out.LtRps.PocLsbLt[1] == 0x3Cu, "poc_lsb_lt %u",
         Out.LtRps.PocLsbLt[1]);
   CHECK(Out.LtRps.UsedByCurrPicLtFlag[1] == 1u &&
         Out.LtRps.DeltaPocMsbPresentFlag[1] == 0u, "lt explicit flags");

   /* 全部显式：num_long_term_sps 读 0，两项 poc_lsb_lt。 */
   pic_base(&Pic);
   Pic.long_term_ref_pics_present_flag = 1u;
   Pic.num_long_term_ref_pics_sps = 1u;
   Pic.wNumBitsForShortTermRPSInSlice = 2u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 2u);
   tb_put(&B, 0x22u, 8u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 0u);
   tb_ue(&B, 0u);
   tb_ue(&B, 0u);                       /* num_long_term_sps */
   tb_ue(&B, 2u);                       /* num_long_term_pics */
   tb_put(&B, 0x22u, 8u); tb_put(&B, 1u, 1u);
   tb_put(&B, 1u, 1u); tb_ue(&B, 7u);
   tb_put(&B, 0x23u, 8u); tb_put(&B, 0u, 1u);
   tb_put(&B, 0u, 1u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "explicit lt code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.LtRps.Count == 2u && Out.LtRps.NumLongTermSps == 0u,
         "explicit lt count %u sps %u", Out.LtRps.Count,
         Out.LtRps.NumLongTermSps);
   CHECK(Out.LtRps.PocLsbLt[0] == 0x22u && Out.LtRps.PocLsbLt[1] == 0x23u,
         "explicit poc_lsb_lt");
   CHECK(Out.LtRps.DeltaPocMsbCycleLt[0] == 7u &&
         Out.LtRps.DeltaPocMsbPresentFlag[1] == 0u, "explicit lt msb");
}

static void
test_extra_and_output_flag (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_extra_slice_header_bits = 5u;
   Pic.output_flag_present_flag = 1u;
   Pic.wNumBitsForShortTermRPSInSlice = 2u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 7u, 2u);
   tb_put(&B, 0x5Au, 8u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 0u);
   tb_ue(&B, 0u);
   tb_put(&B, 0x33u, 8u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "extra/output code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.PpsId == 7u && Out.SliceType == 2u, "extra pps/type");
   CHECK(Out.PicOutputFlag == 1u, "extra output flag");
   CHECK(Out.PicOrderCntLsb == 0x5Au, "extra POC %u", Out.PicOrderCntLsb);
   CHECK(Out.ShortTermRpsBits == 2u, "extra bits %u", Out.ShortTermRpsBits);
}

/* 依赖片段与其后的片段只核 NAL 类型：第二个片段的片头字节不必合法。 */
static void
test_dependent_segment (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 2u;
   Pic.wNumBitsForShortTermRPSInSlice = 1u;

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x0Fu, 8u);
   tb_put(&B, 1u, 1u);
   tb_put(&B, 1u, 1u);
   stream_add(&S, NAL_TRAIL_R, &B);

   /* 第二个片段：first = 0、dependent = 1，后面是任意地址与片体。 */
   tb_init(&B);
   tb_put(&B, 0u, 1u);
   tb_put(&B, 1u, 1u);
   tb_put(&B, 0x1FFu, 9u);
   tb_put(&B, 0xAAu, 8u);
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "dependent code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.SliceCount == 2u, "dependent slice count %u", Out.SliceCount);
   CHECK(Out.ShortTermRefPicSetIdx == 1u, "dependent first idx %u",
         Out.ShortTermRefPicSetIdx);
}

static void
test_emulation_prevention (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t  Payload[256];
   uint32_t Raw;
   uint32_t N;

   pic_base(&Pic);
   Pic.log2_max_pic_order_cnt_lsb_minus4 = 12u;  /* POC 16 位 */
   Pic.num_short_term_ref_pic_sets = 1u;
   Pic.num_extra_slice_header_bits = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 41u;

   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 2u);   /* 前缀 8 位 */
   tb_put(&B, 0u, 16u);                            /* 两个 00 字节 */
   tb_put(&B, 0u, 1u);                             /* sps flag = 0 */
   tb_put(&B, 0u, 1u);                             /* inter = 0 */
   tb_ue(&B, 15u);                                 /* num_negative_pics */
   tb_ue(&B, 0u);                                  /* num_positive_pics */
   {
      uint32_t i;

      for (i = 0u; i < 15u; i++) {
         tb_ue(&B, 0u);
         tb_put(&B, 1u, 1u);
      }
   }
   Raw = (B.Pos + 7u) / 8u;
   N = tb_ebsp(&B, Payload);
   CHECK(N == Raw + 1u, "emulation prevention: %u bytes from %u", N, Raw);

   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 2u);
   tb_put(&B, 0u, 16u);
   tb_put(&B, 0u, 1u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 15u);
   tb_ue(&B, 0u);
   {
      uint32_t i;

      for (i = 0u; i < 15u; i++) {
         tb_ue(&B, 0u);
         tb_put(&B, 1u, 1u);
      }
   }
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "prevention code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.PicOrderCntLsb == 0u && Out.StRps.NumNegativePics == 15u,
         "prevention POC/neg");
   CHECK(Out.ShortTermRpsBits == 41u, "prevention bits %u",
         Out.ShortTermRpsBits);
}

static void
test_reject (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   /* 位数与 DXVA 不符。 */
   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 3u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 1u, 1u);
   tb_put(&B, 2u, 2u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_BITS,
         "bits mismatch code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "wNumBitsForShortTermRPSInSlice") == 0 &&
         Err.Value == 3u, "bits mismatch field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);

   /* first_slice_segment_in_pic_flag 不是 1。 */
   pic_base(&Pic);
   stream_init(&S);
   tb_init(&B);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 0u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_FIRST,
         "first flag code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "first_slice_segment_in_pic_flag") == 0,
         "first flag field %s", Err.Field ? Err.Field : "-");

   /* NAL 类型不是片段：保留的 10、22 与参数集 32 都拒绝。 */
   {
      const uint32_t BadTypes[] = { 10u, 22u, NAL_VPS };
      uint32_t k;

      for (k = 0u; k < sizeof(BadTypes) / sizeof(BadTypes[0]); k++) {
         stream_init(&S);
         tb_init(&B);
         tb_put(&B, 1u, 1u);
         stream_add(&S, BadTypes[k], &B);
         CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data,
                                       S.Size, &Out, &Err) ==
               VCODEC_HEVC_REJ_SLICE_NAL, "nal type %u code %u",
               BadTypes[k], Err.Code);
         CHECK(Err.Field != NULL &&
               strcmp(Err.Field, "nal_unit_type") == 0 &&
               Err.Value == BadTypes[k],
               "nal type %u field %s value %u", BadTypes[k],
               Err.Field ? Err.Field : "-", Err.Value);
      }
   }

   /* 没有起始码。 */
   stream_init(&S);
   S.Size = 4u;
   S.Data[0] = 0x12u;
   S.Slices[0].BSNALunitDataLocation = 0u;
   S.Slices[0].SliceBytesInBuffer = 4u;
   S.SliceCount = 1u;
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_START,
         "start code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "start_code") == 0,
         "start code field %s", Err.Field ? Err.Field : "-");

   /* 集合下标越界。 */
   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 3u;
   Pic.wNumBitsForShortTermRPSInSlice = 2u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 1u, 1u);
   tb_put(&B, 3u, 2u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "idx range code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "short_term_ref_pic_set_idx") == 0 && Err.Value == 3u,
         "idx range field %s value %u", Err.Field ? Err.Field : "-", Err.Value);

   /* 预测集合的 delta_idx_minus1 越界。 */
   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 2u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 0u, 1u);
   tb_put(&B, 1u, 1u);
   tb_ue(&B, 2u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "delta idx code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "delta_idx_minus1") == 0 &&
         Err.Value == 2u, "delta idx field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);

   /* ucNumDeltaPocsOfRefRpsIdx 超过上限。 */
   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 2u;
   Pic.ucNumDeltaPocsOfRefRpsIdx = 17u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 0u, 1u);
   tb_put(&B, 1u, 1u);
   tb_ue(&B, 0u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 0u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "ucNum code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "ucNumDeltaPocsOfRefRpsIdx") == 0 && Err.Value == 17u,
         "ucNum field %s value %u", Err.Field ? Err.Field : "-", Err.Value);

   /* slice_type 不是 0～2。 */
   pic_base(&Pic);
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 3u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "slice type code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "slice_type") == 0 &&
         Err.Value == 3u, "slice type field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);

   /* pps_id 不小于 64。 */
   pic_base(&Pic);
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 64u, 2u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "pps code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "slice_pic_parameter_set_id") == 0 &&
         Err.Value == 64u, "pps field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);

   /* 片数为 0。 */
   stream_init(&S);
   S.Size = 1u;
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, 0u, S.Data, S.Size, &Out,
                                 &Err) == VCODEC_HEVC_REJ_SLICE_COUNT,
         "count code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "slice_count") == 0,
         "count field %s", Err.Field ? Err.Field : "-");

   /* 入参为空。 */
   CHECK(vcodec_hevc_slice_parse(NULL, S.Slices, 1u, S.Data, S.Size, &Out,
                                 &Err) == VCODEC_HEVC_REJ_SLICE_NULL,
         "null pic code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "pic") == 0, "null pic field");
   CHECK(vcodec_hevc_slice_parse(&Pic, NULL, 1u, S.Data, S.Size, &Out,
                                 &Err) == VCODEC_HEVC_REJ_SLICE_NULL,
         "null slices code %u", Err.Code);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, 1u, NULL, S.Size, &Out,
                                 &Err) == VCODEC_HEVC_REJ_SLICE_NULL,
         "null stream code %u", Err.Code);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, 1u, S.Data, S.Size, NULL,
                                 &Err) == VCODEC_HEVC_REJ_SLICE_NULL,
         "null out code %u", Err.Code);
}

/* num_extra_slice_header_bits 0～7 逐值：前缀多出的保留位不改变其后的语法。 */
static void
test_extra_bits_all (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;
   uint32_t          Extra;

   for (Extra = 0u; Extra <= 7u; Extra++) {
      pic_base(&Pic);
      Pic.num_extra_slice_header_bits = Extra;
      Pic.wNumBitsForShortTermRPSInSlice = 2u;

      stream_init(&S);
      tb_init(&B);
      put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 3u, 1u);
      tb_put(&B, 0x5Au, 8u);
      tb_put(&B, 0u, 1u);               /* sps flag = 0 */
      tb_ue(&B, 0u);                    /* num_negative_pics */
      tb_ue(&B, 0u);                    /* num_positive_pics */
      tb_put(&B, 0x33u, 8u);
      stream_add(&S, NAL_TRAIL_R, &B);

      CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data,
                                    S.Size, &Out, &Err) == VCODEC_HEVC_OK,
            "extra %u code %u field %s", Extra, Err.Code,
            Err.Field ? Err.Field : "-");
      CHECK(Out.PpsId == 3u && Out.SliceType == 1u &&
            Out.PicOrderCntLsb == 0x5Au && Out.ShortTermRpsBits == 2u,
            "extra %u pps %u type %u POC %u bits %u", Extra, Out.PpsId,
            Out.SliceType, Out.PicOrderCntLsb, Out.ShortTermRpsBits);
   }
}

/*
 * 集合下标的上限：64 与 63 都是 6 位下标，64 的最大下标 63 合法；63 时同
 * 一个 6 位值 63 越界。长期参考同理：32 与 31 都是 5 位，32 的最大下标 31
 * 合法，31 时 31 越界。
 */
static void
test_index_limits (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.num_short_term_ref_pic_sets = 64u;
   Pic.wNumBitsForShortTermRPSInSlice = 6u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 1u, 1u);
   tb_put(&B, 63u, 6u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "st idx 63 of 64 code %u", Err.Code);
   CHECK(Out.ShortTermRefPicSetIdx == 63u && Out.ShortTermRpsBits == 6u,
         "st idx 63 of 64 idx %u bits %u", Out.ShortTermRefPicSetIdx,
         Out.ShortTermRpsBits);

   Pic.num_short_term_ref_pic_sets = 63u;
   Pic.wNumBitsForShortTermRPSInSlice = 6u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 1u, 1u);
   tb_put(&B, 63u, 6u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "st idx 63 of 63 code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "short_term_ref_pic_set_idx") == 0 && Err.Value == 63u,
         "st idx 63 of 63 field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);

   /* 长期参考：32 项时 31 合法；31 项时同一个 5 位值 31 越界。 */
   pic_base(&Pic);
   Pic.long_term_ref_pics_present_flag = 1u;
   Pic.num_long_term_ref_pics_sps = 32u;
   Pic.wNumBitsForShortTermRPSInSlice = 2u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 2u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 0u);
   tb_ue(&B, 0u);
   tb_ue(&B, 1u);                       /* num_long_term_sps */
   tb_ue(&B, 0u);                       /* num_long_term_pics */
   tb_put(&B, 31u, 5u);                 /* lt_idx_sps */
   tb_put(&B, 0u, 1u);                  /* delta_poc_msb_present_flag */
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_OK,
         "lt idx 31 of 32 code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.LtRps.LtIdxSps[0] == 31u && Out.LtRps.Count == 1u,
         "lt idx 31 of 32 idx %u count %u", Out.LtRps.LtIdxSps[0],
         Out.LtRps.Count);

   Pic.num_long_term_ref_pics_sps = 31u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 2u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 0u);
   tb_ue(&B, 0u);
   tb_ue(&B, 1u);
   tb_ue(&B, 0u);
   tb_put(&B, 31u, 5u);
   stream_add(&S, NAL_TRAIL_R, &B);
   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "lt idx 31 of 31 code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "lt_idx_sps") == 0 &&
         Err.Value == 31u, "lt idx 31 of 31 field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
}

/* 负数与正数各自的个数都不超过 16，但两者之和超过 16 时按组合字段拒绝。 */
static void
test_sum_limit (void)
{
   DXVA_PicParams_HEVC Pic;
   TEST_STREAM       S;
   TEST_BITS         B;
   VCODEC_HEVC_SLICE Out;
   VCODEC_HEVC_ERROR Err;

   pic_base(&Pic);
   Pic.wNumBitsForShortTermRPSInSlice = 2u;
   stream_init(&S);
   tb_init(&B);
   put_prefix(&B, NAL_TRAIL_R, &Pic, 1u, 0u, 1u);
   tb_put(&B, 0x01u, 8u);
   tb_put(&B, 0u, 1u);
   tb_ue(&B, 16u);                      /* num_negative_pics */
   tb_ue(&B, 1u);                       /* num_positive_pics */
   stream_add(&S, NAL_TRAIL_R, &B);

   CHECK(vcodec_hevc_slice_parse(&Pic, S.Slices, S.SliceCount, S.Data, S.Size,
                                 &Out, &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "sum limit code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "num_negative_pics + num_positive_pics") == 0 &&
         Err.Value == 17u, "sum limit field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
}

/*
 * ---------------------------------------------------------------------
 * 参考集表（vcodec_hevc_rps.c）的硬件模型与用例。
 *
 * 模型按表布局从 3,200 字节里读出一项集合或一个长期项，再按 H.265 7.4.8 的
 * 算式由表与片头语法推出本帧的集合，与 DXVA 的 RefPicList 与
 * RefPicSetStCurrBefore/After 还原的集合逐项比较。
 * ---------------------------------------------------------------------
 */

#define RPS_TABLE_SIZE   VCODEC_HEVC_PRIV_RPS_SIZE
#define RPS_ST_BASE_BIT  1024u
#define RPS_ST_BITS      384u

typedef struct MODEL_SET {
   uint32_t NumNeg;
   int32_t  S0[16];
   uint32_t U0[16];
   uint32_t NumPos;
   int32_t  S1[16];
   uint32_t U1[16];
} MODEL_SET;

/* 从表的位流读 Width 位：表按字节的低位数起，字段也从低位先写。 */
static uint32_t
table_read (const uint8_t *Table, uint32_t *Pos, uint32_t Width)
{
   uint32_t Value = 0u;
   uint32_t i;

   for (i = 0u; i < Width; i++) {
      uint32_t Bit = (Table[*Pos / 8u] >> (*Pos % 8u)) & 1u;

      Value |= Bit << i;
      (*Pos)++;
   }
   return Value;
}

/* 读一项短期集合。计数之后按"负数项、正数项"的次序排 15 组。 */
static void
model_read_set (const uint8_t *Table, uint32_t Index, MODEL_SET *Out)
{
   uint32_t Pos = RPS_ST_BASE_BIT + Index * RPS_ST_BITS;
   uint32_t i;

   memset(Out, 0, sizeof(*Out));
   Out->NumNeg = table_read(Table, &Pos, 4u);
   Out->NumPos = table_read(Table, &Pos, 4u);
   for (i = 0u; i < 15u; i++) {
      uint32_t Raw = table_read(Table, &Pos, 16u);
      uint32_t Used = table_read(Table, &Pos, 1u);
      int32_t  Delta = (int32_t)(int16_t)(uint16_t)Raw;

      if (i < Out->NumNeg) {
         Out->S0[i] = Delta;
         Out->U0[i] = Used;
      } else if (i < Out->NumNeg + Out->NumPos) {
         uint32_t k = i - Out->NumNeg;

         Out->S1[k] = Delta;
         Out->U1[k] = Used;
      }
   }
}

static uint32_t
model_lt_lsb (const uint8_t *Table, uint32_t Index)
{
   uint32_t Pos = Index * 32u;

   return table_read(Table, &Pos, 16u);
}

static uint32_t
model_lt_used (const uint8_t *Table, uint32_t Index)
{
   uint32_t Pos = Index * 32u + 16u;

   return table_read(Table, &Pos, 1u);
}

static void
model_push_neg (MODEL_SET *Set, int32_t Delta, uint32_t Used)
{
   if (Set->NumNeg < 16u) {
      Set->S0[Set->NumNeg] = Delta;
      Set->U0[Set->NumNeg] = Used;
      Set->NumNeg++;
   }
}

static void
model_push_pos (MODEL_SET *Set, int32_t Delta, uint32_t Used)
{
   if (Set->NumPos < 16u) {
      Set->S1[Set->NumPos] = Delta;
      Set->U1[Set->NumPos] = Used;
      Set->NumPos++;
   }
}

/* 按 H.265 7.4.8 由源集合与片头的两组标志推出一组集合。 */
static void
model_predict (const MODEL_SET *Ref, const VCODEC_HEVC_SLICE_SHORT_TERM_RPS *St,
               MODEL_SET *Out)
{
   uint32_t Total = St->NumDeltaPocsOfRefRpsIdx;
   uint32_t NumNeg = Ref->NumNeg;
   uint32_t NumPos = Ref->NumPos;
   int32_t  DeltaRps = St->DeltaRps;
   uint32_t Include[17];
   uint32_t j;

   memset(Out, 0, sizeof(*Out));
   for (j = 0u; j <= Total; j++) {
      Include[j] = (St->UsedByCurrPicFlag[j] != 0u ||
                    St->UseDeltaFlag[j] != 0u) ? 1u : 0u;
   }

   /* 负数项：先正数槽（降序），再 delta_rps，最后负数槽。 */
   for (j = NumPos; j > 0u; j--) {
      uint32_t Slot = NumNeg + j - 1u;
      int32_t  d = Ref->S1[j - 1u] + DeltaRps;

      if (d < 0 && Include[Slot] != 0u)
         model_push_neg(Out, d, St->UsedByCurrPicFlag[Slot]);
   }
   if (DeltaRps < 0 && Include[Total] != 0u)
      model_push_neg(Out, DeltaRps, St->UsedByCurrPicFlag[Total]);
   for (j = 0u; j < NumNeg; j++) {
      int32_t d = Ref->S0[j] + DeltaRps;

      if (d < 0 && Include[j] != 0u)
         model_push_neg(Out, d, St->UsedByCurrPicFlag[j]);
   }

   /* 正数项：先负数槽（降序），再 delta_rps，最后正数槽。 */
   for (j = NumNeg; j > 0u; j--) {
      uint32_t Slot = j - 1u;
      int32_t  d = Ref->S0[Slot] + DeltaRps;

      if (d > 0 && Include[Slot] != 0u)
         model_push_pos(Out, d, St->UsedByCurrPicFlag[Slot]);
   }
   if (DeltaRps > 0 && Include[Total] != 0u)
      model_push_pos(Out, DeltaRps, St->UsedByCurrPicFlag[Total]);
   for (j = 0u; j < NumPos; j++) {
      uint32_t Slot = NumNeg + j;
      int32_t  d = Ref->S1[j] + DeltaRps;

      if (d > 0 && Include[Slot] != 0u)
         model_push_pos(Out, d, St->UsedByCurrPicFlag[Slot]);
   }
}

/* 按表与片头语法推出本帧的短期集合。 */
static void
model_apply (const uint8_t *Table, const DXVA_PicParams_HEVC *Pic,
             const VCODEC_HEVC_SLICE *Slice, MODEL_SET *Out)
{
   uint32_t i;

   memset(Out, 0, sizeof(*Out));
   if (Slice->NalUnitType == 19u || Slice->NalUnitType == 20u)
      return;

   if (Slice->ShortTermRefPicSetSpsFlag != 0u) {
      model_read_set(Table, Slice->ShortTermRefPicSetIdx, Out);
      return;
   }
   if (Slice->StRps.Present == 0u)
      return;

   if (Slice->StRps.InterRefPicSetPredictionFlag == 0u) {
      int32_t Delta = 0;

      Out->NumNeg = Slice->StRps.NumNegativePics;
      for (i = 0u; i < Out->NumNeg; i++) {
         Delta -= (int32_t)(Slice->StRps.DeltaPocS0Minus1[i] + 1u);
         Out->S0[i] = Delta;
         Out->U0[i] = Slice->StRps.UsedByCurrPicS0Flag[i];
      }
      Delta = 0;
      Out->NumPos = Slice->StRps.NumPositivePics;
      for (i = 0u; i < Out->NumPos; i++) {
         Delta += (int32_t)(Slice->StRps.DeltaPocS1Minus1[i] + 1u);
         Out->S1[i] = Delta;
         Out->U1[i] = Slice->StRps.UsedByCurrPicS1Flag[i];
      }
      return;
   }

   {
      uint32_t RefRpsIdx =
         Pic->num_short_term_ref_pic_sets -
         (Slice->StRps.DeltaIdxMinus1 + 1u);
      MODEL_SET Ref;

      model_read_set(Table, RefRpsIdx, &Ref);
      model_predict(&Ref, &Slice->StRps, Out);
   }
}

/* 模型推出的一组与库还原本帧的一组逐项相同。 */
static uint32_t
model_same (const MODEL_SET *A, const VCODEC_HEVC_RPS_SET *B)
{
   uint32_t i;

   if (A->NumNeg != B->NumNegativePics || A->NumPos != B->NumPositivePics)
      return 0u;
   for (i = 0u; i < A->NumNeg; i++) {
      if (A->S0[i] != B->DeltaPocS0[i] ||
          (A->U0[i] != 0u) != (B->UsedByCurrPicS0[i] != 0u))
         return 0u;
   }
   for (i = 0u; i < A->NumPos; i++) {
      if (A->S1[i] != B->DeltaPocS1[i] ||
          (A->U1[i] != 0u) != (B->UsedByCurrPicS1[i] != 0u))
         return 0u;
   }
   return 1u;
}

/* 两组模型集合逐项相同。 */
static uint32_t
model_same_model (const MODEL_SET *A, const MODEL_SET *B)
{
   uint32_t i;

   if (A->NumNeg != B->NumNeg || A->NumPos != B->NumPos)
      return 0u;
   for (i = 0u; i < A->NumNeg; i++) {
      if (A->S0[i] != B->S0[i] || (A->U0[i] != 0u) != (B->U0[i] != 0u))
         return 0u;
   }
   for (i = 0u; i < A->NumPos; i++) {
      if (A->S1[i] != B->S1[i] || (A->U1[i] != 0u) != (B->U1[i] != 0u))
         return 0u;
   }
   return 1u;
}

/* 取"用于本帧"的子序列（S0、S1 各自保持次序）：8.3.2 的 RefPicSetStCurrBefore
 * 与 RefPicSetStCurrAfter。参考图列表只由它们与 LtCurr 构造（8.3.4）。 */
static void
model_curr (const MODEL_SET *In, MODEL_SET *Out)
{
   uint32_t i;

   memset(Out, 0, sizeof(*Out));
   for (i = 0u; i < In->NumNeg; i++) {
      if (In->U0[i] != 0u)
         model_push_neg(Out, In->S0[i], 1u);
   }
   for (i = 0u; i < In->NumPos; i++) {
      if (In->U1[i] != 0u)
         model_push_pos(Out, In->S1[i], 1u);
   }
}

/* 两组模型集合"用于本帧"的子序列相同。 */
static uint32_t
model_same_curr (const MODEL_SET *A, const MODEL_SET *B)
{
   MODEL_SET Ca;
   MODEL_SET Cb;

   model_curr(A, &Ca);
   model_curr(B, &Cb);
   return model_same_model(&Ca, &Cb);
}

/* 用例自己从 DXVA 的 RefPicList 还原本帧的短期集合。 */
static uint32_t
dxva_used (const DXVA_PicParams_HEVC *Pic, uint32_t Slot)
{
   uint32_t i;

   for (i = 0u; i < 8u; i++) {
      if (Pic->RefPicSetStCurrBefore[i] == Slot ||
          Pic->RefPicSetStCurrAfter[i] == Slot)
         return 1u;
   }
   return 0u;
}

static void
dxva_current (const DXVA_PicParams_HEVC *Pic, MODEL_SET *Out)
{
   uint32_t NegSlots[16];
   uint32_t PosSlots[16];
   int32_t  Keys[15];
   uint32_t NegCount = 0u;
   uint32_t PosCount = 0u;
   uint32_t i;
   uint32_t j;

   memset(Out, 0, sizeof(*Out));
   for (i = 0u; i < 15u; i++) {
      uint8_t Entry = Pic->RefPicList[i].bPicEntry;
      int32_t Delta;

      if (Entry == 0xFFu || Entry == 0x7Fu)
         continue;
      if (Pic->RefPicList[i].AssociatedFlag != 0u)
         continue;
      Delta = Pic->PicOrderCntValList[i] - Pic->CurrPicOrderCntVal;
      Keys[i] = Delta;
      if (Delta < 0)
         NegSlots[NegCount++] = i;
      else
         PosSlots[PosCount++] = i;
   }

   for (i = 1u; i < NegCount; i++) {
      uint32_t Slot = NegSlots[i];
      int32_t  Key = Keys[Slot];

      j = i;
      while (j > 0u && Keys[NegSlots[j - 1u]] < Key) {
         NegSlots[j] = NegSlots[j - 1u];
         j--;
      }
      NegSlots[j] = Slot;
   }
   for (i = 1u; i < PosCount; i++) {
      uint32_t Slot = PosSlots[i];
      int32_t  Key = Keys[Slot];

      j = i;
      while (j > 0u && Keys[PosSlots[j - 1u]] > Key) {
         PosSlots[j] = PosSlots[j - 1u];
         j--;
      }
      PosSlots[j] = Slot;
   }

   Out->NumNeg = NegCount;
   Out->NumPos = PosCount;
   for (i = 0u; i < NegCount; i++) {
      Out->S0[i] = Keys[NegSlots[i]];
      Out->U0[i] = dxva_used(Pic, NegSlots[i]);
   }
   for (i = 0u; i < PosCount; i++) {
      Out->S1[i] = Keys[PosSlots[i]];
      Out->U1[i] = dxva_used(Pic, PosSlots[i]);
   }
}

/* 一份空的图像参数：POC 8 位、当前 POC 1000，参考槽全为空。 */
static void
pic_init (DXVA_PicParams_HEVC *Pic)
{
   uint32_t i;

   memset(Pic, 0, sizeof(*Pic));
   Pic->log2_max_pic_order_cnt_lsb_minus4 = 4u;
   Pic->CurrPicOrderCntVal = 1000;
   for (i = 0u; i < 15u; i++)
      Pic->RefPicList[i].bPicEntry = 0x7Fu;
   for (i = 0u; i < 8u; i++) {
      Pic->RefPicSetStCurrBefore[i] = 0xFFu;
      Pic->RefPicSetStCurrAfter[i] = 0xFFu;
      Pic->RefPicSetLtCurr[i] = 0xFFu;
   }
}

/* 按一组短期集合建 RefPicList 与两个"用于本帧"的列表。 */
static void
pic_from_set (DXVA_PicParams_HEVC *Pic, const MODEL_SET *Set)
{
   uint32_t Slot = 0u;
   uint32_t Before = 0u;
   uint32_t After = 0u;
   uint32_t i;

   pic_init(Pic);
   for (i = 0u; i < Set->NumNeg; i++) {
      Pic->RefPicList[Slot].Index7Bits = (uint8_t)Slot;
      Pic->RefPicList[Slot].AssociatedFlag = 0u;
      Pic->PicOrderCntValList[Slot] =
         Pic->CurrPicOrderCntVal + Set->S0[i];
      if (Set->U0[i] != 0u)
         Pic->RefPicSetStCurrBefore[Before++] = (uint8_t)Slot;
      Slot++;
   }
   for (i = 0u; i < Set->NumPos; i++) {
      Pic->RefPicList[Slot].Index7Bits = (uint8_t)Slot;
      Pic->RefPicList[Slot].AssociatedFlag = 0u;
      Pic->PicOrderCntValList[Slot] =
         Pic->CurrPicOrderCntVal + Set->S1[i];
      if (Set->U1[i] != 0u)
         Pic->RefPicSetStCurrAfter[After++] = (uint8_t)Slot;
      Slot++;
   }
}

static void
slice_init (VCODEC_HEVC_SLICE *Slice, uint32_t NalType)
{
   memset(Slice, 0, sizeof(*Slice));
   Slice->NalUnitType = NalType;
   Slice->FirstSliceSegmentInPicFlag = 1u;
   Slice->SliceType = 1u;
}

static uint32_t
table_set_zero (const uint8_t *Table, uint32_t Index)
{
   uint32_t Offset = RPS_ST_BASE_BIT / 8u + Index * 48u;
   uint32_t i;

   for (i = 0u; i < 48u; i++) {
      if (Table[Offset + i] != 0u)
         return 0u;
   }
   return 1u;
}

static uint32_t
table_all_zero (const uint8_t *Table)
{
   uint32_t i;

   for (i = 0u; i < RPS_TABLE_SIZE; i++) {
      if (Table[i] != 0u)
         return 0u;
   }
   return 1u;
}

/* 片头用 SPS 下标：st[下标] 写还原的集合，其余项与长期项为 0。 */
static void
test_table_index (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   MODEL_SET Model;
   MODEL_SET Dxva;
   MODEL_SET Read;
   uint32_t i;

   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 999;      /* delta -1 */
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.RefPicList[1].Index7Bits = 1u;
   Pic.PicOrderCntValList[1] = 998;      /* delta -2，不用 */
   Pic.RefPicList[2].Index7Bits = 2u;
   Pic.PicOrderCntValList[2] = 1001;     /* delta +1 */
   Pic.RefPicSetStCurrAfter[0] = 2u;
   Pic.num_short_term_ref_pic_sets = 8u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 1u;
   Slice.ShortTermRefPicSetIdx = 5u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "table index code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.StWritten == 5u && Out.RefRpsIdx == VCODEC_HEVC_RPS_NO_INDEX &&
         Out.LtWritten == 0u, "table index out st %u ref %u lt %u",
         Out.StWritten, Out.RefRpsIdx, Out.LtWritten);

   for (i = 0u; i < 32u; i++)
      CHECK(model_lt_lsb(Table, i) == 0u && model_lt_used(Table, i) == 0u,
            "table index lt %u nonzero", i);
   for (i = 0u; i < 64u; i++) {
      if (i != 5u)
         CHECK(table_set_zero(Table, i), "table index set %u nonzero", i);
   }

   model_read_set(Table, 5u, &Read);
   CHECK(Read.NumNeg == 2u && Read.S0[0] == -1 && Read.S0[1] == -2 &&
         Read.U0[0] == 1u && Read.U0[1] == 0u,
         "table index s0 %u %d %d flags %u %u", Read.NumNeg, Read.S0[0],
         Read.S0[1], Read.U0[0], Read.U0[1]);
   CHECK(Read.NumPos == 1u && Read.S1[0] == 1 && Read.U1[0] == 1u,
         "table index s1 %u %d flag %u", Read.NumPos, Read.S1[0], Read.U1[0]);

   model_apply(Table, &Pic, &Slice, &Model);
   dxva_current(&Pic, &Dxva);
   CHECK(model_same_model(&Model, &Dxva), "table index model set differs");
   CHECK(model_same(&Model, &Out.Set), "table index model vs out set");

   /* 入参与段大小。 */
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, 3199u, &Out, &Err) ==
         VCODEC_HEVC_REJ_PRIV_SIZE,
         "table size code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "rps.size") == 0 &&
         Err.Value == 3199u, "table size field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, NULL, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_PRIV_NULL,
         "table cpu null code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "rps.cpu") == 0,
         "table cpu field %s", Err.Field ? Err.Field : "-");
   CHECK(vcodec_hevc_rps_write(NULL, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_PIC_NULL,
         "table pic null code %u", Err.Code);
   CHECK(vcodec_hevc_rps_write(&Pic, NULL, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_SLICE_NULL,
         "table slice null code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "slice") == 0,
         "table slice field %s", Err.Field ? Err.Field : "-");

   /* POC 位数越界（规范上限 log2_max_pic_order_cnt_lsb_minus4 = 12）。 */
   Pic.log2_max_pic_order_cnt_lsb_minus4 = 13u;
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_SLICE_SYNTAX,
         "table poc bits code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "log2_max_pic_order_cnt_lsb_minus4") == 0 &&
         Err.Value == 13u, "table poc bits field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
}

/* 片头显式且不预测：整张表为 0，硬件自己解析集合体。 */
static void
test_table_explicit (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   MODEL_SET Model;
   MODEL_SET Dxva;

   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 999;
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.RefPicList[1].Index7Bits = 1u;
   Pic.PicOrderCntValList[1] = 998;
   Pic.RefPicList[2].Index7Bits = 2u;
   Pic.PicOrderCntValList[2] = 1001;
   Pic.RefPicSetStCurrAfter[0] = 2u;
   Pic.num_short_term_ref_pic_sets = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 0u;
   Slice.StRps.Present = 1u;
   Slice.StRps.InterRefPicSetPredictionFlag = 0u;
   Slice.StRps.NumNegativePics = 2u;
   Slice.StRps.DeltaPocS0Minus1[0] = 0u;
   Slice.StRps.UsedByCurrPicS0Flag[0] = 1u;
   Slice.StRps.DeltaPocS0Minus1[1] = 0u;
   Slice.StRps.UsedByCurrPicS0Flag[1] = 0u;
   Slice.StRps.NumPositivePics = 1u;
   Slice.StRps.DeltaPocS1Minus1[0] = 0u;
   Slice.StRps.UsedByCurrPicS1Flag[0] = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "table explicit code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.StWritten == VCODEC_HEVC_RPS_NO_INDEX &&
         Out.RefRpsIdx == VCODEC_HEVC_RPS_NO_INDEX && Out.LtWritten == 0u,
         "table explicit out st %u ref %u lt %u", Out.StWritten,
         Out.RefRpsIdx, Out.LtWritten);
   CHECK(table_all_zero(Table), "table explicit not all zero");

   model_apply(Table, &Pic, &Slice, &Model);
   dxva_current(&Pic, &Dxva);
   CHECK(model_same_model(&Model, &Dxva), "table explicit model set differs");
}

/*
 * 一帧预测的用例：源集合、片头标志、delta_rps、SPS 集合个数与 delta_idx_minus1。
 * DropFoll 非 0 时 DPB（RefPicList）里只放推出集合中用于本帧的项，模拟 8.3.2
 * 允许的 Foll 参考缺失（随机接入、丢帧之后）。
 */
static void
run_prediction (const char *Name, uint32_t NumSets, uint32_t DeltaIdxMinus1,
                int32_t DeltaRps, uint32_t NumNeg, const int32_t *S0,
                uint32_t NumPos, const int32_t *S1,
                const uint32_t *UsedFlags, const uint32_t *UseDeltaFlags,
                uint32_t DropFoll)
{
   VCODEC_HEVC_SLICE_SHORT_TERM_RPS St;
   MODEL_SET Ref;
   MODEL_SET Target;
   MODEL_SET Model;
   MODEL_SET Dxva;
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   uint32_t Total = NumNeg + NumPos;
   uint32_t RefRpsIdx;
   uint32_t i;

   memset(&St, 0, sizeof(St));
   St.Present = 1u;
   St.InterRefPicSetPredictionFlag = 1u;
   St.DeltaIdxMinus1 = DeltaIdxMinus1;
   St.DeltaRps = DeltaRps;
   St.NumDeltaPocsOfRefRpsIdx = Total;
   for (i = 0u; i <= Total; i++) {
      St.UsedByCurrPicFlag[i] = UsedFlags[i];
      St.UseDeltaFlag[i] = UseDeltaFlags[i];
   }
   St.NumNegativePics = NumNeg;
   St.NumPositivePics = NumPos;

   memset(&Ref, 0, sizeof(Ref));
   Ref.NumNeg = NumNeg;
   Ref.NumPos = NumPos;
   for (i = 0u; i < NumNeg; i++)
      Ref.S0[i] = S0[i];
   for (i = 0u; i < NumPos; i++)
      Ref.S1[i] = S1[i];

   model_predict(&Ref, &St, &Target);
   if (DropFoll != 0u) {
      MODEL_SET Curr;

      model_curr(&Target, &Curr);
      pic_from_set(&Pic, &Curr);
   } else {
      pic_from_set(&Pic, &Target);
   }
   Pic.num_short_term_ref_pic_sets = NumSets;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 0u;
   Slice.StRps = St;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "%s code %u field %s value %u", Name, Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);

   RefRpsIdx = NumSets - (DeltaIdxMinus1 + 1u);
   CHECK(Out.StWritten == RefRpsIdx && Out.RefRpsIdx == RefRpsIdx,
         "%s ref rps idx %u st %u expect %u", Name, Out.RefRpsIdx,
         Out.StWritten, RefRpsIdx);
   CHECK(Out.LtWritten == 0u, "%s lt written %u", Name, Out.LtWritten);
   for (i = 0u; i < 64u; i++) {
      if (i != RefRpsIdx)
         CHECK(table_set_zero(Table, i), "%s set %u nonzero", Name, i);
   }

   /* 表推出的集合与源集合比"用于本帧"的子序列：不用于本帧的槽（Foll）反推
    * 时取值任意，推出的 Foll 项可以与源集合不同，不影响解码。项数与源集合
    * 的推导一致，按 7.4.8 由表与片头推出。 */
   model_apply(Table, &Pic, &Slice, &Model);
   dxva_current(&Pic, &Dxva);
   CHECK(model_same_curr(&Model, &Target),
         "%s table prediction differs from source in the Curr lists", Name);
   CHECK(DropFoll != 0u ? model_same_curr(&Dxva, &Target)
                        : model_same_model(&Dxva, &Target),
         "%s DXVA reconstruction differs", Name);
   {
      MODEL_SET Read;

      model_read_set(Table, RefRpsIdx, &Read);
      CHECK(Read.NumNeg + Read.NumPos == Total,
            "%s source set has %u items, expected %u", Name,
            Read.NumNeg + Read.NumPos, Total);
   }
}

static void
test_table_predicted (void)
{
   /* delta_rps 为负，use_delta_flag 部分为 0，负项来自正数槽与特殊项。 */
   {
      const int32_t S0[] = { -1, -2 };
      const int32_t S1[] = { 3 };
      const uint32_t U[] = { 1u, 0u, 0u, 1u };
      const uint32_t D[] = { 0u, 1u, 0u, 0u };

      run_prediction("pred-neg", 2u, 0u, -3, 2u, S0, 1u, S1, U, D, 0u);
   }
   /* delta_rps 为正，use_delta_flag 部分为 0，正项来自负数槽与特殊项；
    * num_short_term_ref_pic_sets 取 64、delta_idx_minus1 取最大（63），
    * RefRpsIdx = 0。 */
   {
      const int32_t S0[] = { -1 };
      const int32_t S1[] = { 2, 5 };
      const uint32_t U[] = { 0u, 1u, 0u, 0u };
      const uint32_t D[] = { 1u, 0u, 1u, 0u };

      run_prediction("pred-pos-max-idx", 64u, 63u, 3, 1u, S0, 2u, S1, U, D,
                     0u);
   }
   /* use_delta_flag 全 0：推出的集合为空，表里仍要写一组单调的源集合。 */
   {
      const int32_t S0[] = { -1 };
      const int32_t S1[] = { 2 };
      const uint32_t U[] = { 0u, 0u, 0u };
      const uint32_t D[] = { 0u, 0u, 0u };

      run_prediction("pred-empty", 5u, 0u, -3, 1u, S0, 1u, S1, U, D, 0u);
   }
   /* 只有一个负数槽，delta_idx_minus1 为 0。 */
   {
      const int32_t S0[] = { -1 };
      const uint32_t U[] = { 1u, 0u };
      const uint32_t D[] = { 0u, 0u };

      run_prediction("pred-one", 1u, 0u, -1, 1u, S0, 0u, NULL, U, D, 0u);
   }
   /* DPB 缺一个 StFoll：源集合 S0 {-1, -3}、S1 {2}，delta_rps -1；槽 0 用于本帧
    * 推出 -2，槽 1 只有 use_delta_flag、推出 Foll 项 -4，槽 2 推出 +1，特殊项
    * -1 用于本帧。推出 S0 {-1, -2, -4(Foll)}、S1 {+1}；RefPicList 里没有 -4。 */
   {
      const int32_t S0[] = { -1, -3 };
      const int32_t S1[] = { 2 };
      const uint32_t U[] = { 1u, 0u, 1u, 1u };
      const uint32_t D[] = { 0u, 1u, 0u, 0u };

      run_prediction("pred-missing-st-foll", 3u, 1u, -1, 2u, S0, 1u, S1, U, D,
                     1u);
   }
   /* 同一组标志，DPB 里 Foll 项 -4 也在：同样可用。 */
   {
      const int32_t S0[] = { -1, -3 };
      const int32_t S1[] = { 2 };
      const uint32_t U[] = { 1u, 0u, 1u, 1u };
      const uint32_t D[] = { 0u, 1u, 0u, 0u };

      run_prediction("pred-with-st-foll", 3u, 1u, -1, 2u, S0, 1u, S1, U, D,
                     0u);
   }
   /* delta_rps 为正、Foll 项缺失：源集合 S0 {-2}、S1 {1, 4}，delta_rps 2；槽 0
    * 推出 0（当前帧本身，不产出），槽 1 推出 +3（用于本帧），槽 2 推出 Foll
    * 项 +6，特殊项 +2 用于本帧。推出 S1 {+2, +3, +6(Foll)}；RefPicList 里没有
    * +6。 */
   {
      const int32_t S0[] = { -2 };
      const int32_t S1[] = { 1, 4 };
      const uint32_t U[] = { 0u, 1u, 0u, 1u };
      const uint32_t D[] = { 1u, 0u, 1u, 0u };

      run_prediction("pred-pos-missing-foll", 4u, 0u, 2, 1u, S0, 2u, S1, U, D,
                     1u);
   }
   /* 被引用的集合是空的（ucNumDeltaPocsOfRefRpsIdx 为 0），只有特殊项。 */
   {
      VCODEC_HEVC_SLICE_SHORT_TERM_RPS St;
      MODEL_SET Ref;
      MODEL_SET Target;
      DXVA_PicParams_HEVC Pic;
      VCODEC_HEVC_SLICE Slice;
      VCODEC_HEVC_RPS Out;
      VCODEC_HEVC_ERROR Err;
      uint8_t Table[RPS_TABLE_SIZE];
      MODEL_SET Model;
      MODEL_SET Dxva;
      uint32_t i;

      memset(&St, 0, sizeof(St));
      St.Present = 1u;
      St.InterRefPicSetPredictionFlag = 1u;
      St.DeltaIdxMinus1 = 0u;
      St.NumDeltaPocsOfRefRpsIdx = 0u;
      St.UsedByCurrPicFlag[0] = 1u;
      /* DeltaRps 在下面按 -2 设。 */
      St.DeltaRps = -2;

      memset(&Ref, 0, sizeof(Ref));
      model_predict(&Ref, &St, &Target);
      pic_from_set(&Pic, &Target);
      Pic.num_short_term_ref_pic_sets = 1u;

      slice_init(&Slice, NAL_TRAIL_R);
      Slice.StRps = St;

      memset(Table, 0xAA, sizeof(Table));
      CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                                  &Err) == VCODEC_HEVC_OK,
            "pred-zero code %u field %s", Err.Code,
            Err.Field ? Err.Field : "-");
      CHECK(Out.StWritten == 0u && Out.RefRpsIdx == 0u,
            "pred-zero st %u ref %u", Out.StWritten, Out.RefRpsIdx);
      for (i = 0u; i < 32u; i++)
         CHECK(model_lt_lsb(Table, i) == 0u, "pred-zero lt %u", i);
      model_apply(Table, &Pic, &Slice, &Model);
      dxva_current(&Pic, &Dxva);
      CHECK(model_same_model(&Model, &Target), "pred-zero model differs");
      CHECK(model_same_model(&Dxva, &Target), "pred-zero DXVA differs");
   }
}

/* 反推无解：片头的标志要求特殊项 delta_rps 参与，DXVA 的集合里却没有它。 */
static void
test_table_no_solution (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   uint32_t i;

   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 1005;     /* delta +5 */
   Pic.RefPicSetStCurrAfter[0] = 0u;
   Pic.num_short_term_ref_pic_sets = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 0u;
   Slice.StRps.Present = 1u;
   Slice.StRps.InterRefPicSetPredictionFlag = 1u;
   Slice.StRps.DeltaIdxMinus1 = 0u;
   Slice.StRps.DeltaRps = 3;
   Slice.StRps.NumDeltaPocsOfRefRpsIdx = 1u;
   Slice.StRps.UsedByCurrPicFlag[0] = 1u;
   Slice.StRps.UsedByCurrPicFlag[1] = 1u;
   Slice.StRps.NumNegativePics = 1u;
   Slice.StRps.NumPositivePics = 0u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_RPS,
         "no solution code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "st_ref_pic_set") == 0 &&
         Err.Value == 1u, "no solution field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(Out.RefRpsIdx == 1u, "no solution out ref %u", Out.RefRpsIdx);
   for (i = 0u; i < RPS_TABLE_SIZE; i++)
      CHECK(Table[i] == 0xAAu, "no solution table byte %u changed", i);

   /* ucNumDeltaPocsOfRefRpsIdx 为 16：表里放不下 16 组，拒绝且不动 Cpu。 */
   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 1001;     /* delta +1 */
   Pic.RefPicSetStCurrAfter[0] = 0u;
   Pic.num_short_term_ref_pic_sets = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.StRps.InterRefPicSetPredictionFlag = 1u;
   Slice.StRps.DeltaIdxMinus1 = 0u;
   Slice.StRps.DeltaRps = -1;
   Slice.StRps.NumDeltaPocsOfRefRpsIdx = 16u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_RPS,
         "ucNum 16 code %u", Err.Code);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "ucNumDeltaPocsOfRefRpsIdx") == 0 &&
         Err.Value == 16u, "ucNum 16 field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
   for (i = 0u; i < RPS_TABLE_SIZE; i++)
      CHECK(Table[i] == 0xAAu, "ucNum 16 table byte %u changed", i);
}

/* 长期参考经 lt_idx_sps 引用：写 lt[k] 的 POC 低位与"用于本帧"。 */
static void
test_table_long_term_sps (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   uint32_t i;

   pic_init(&Pic);
   Pic.RefPicList[3].Index7Bits = 3u;
   Pic.RefPicList[3].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[3] = 900;      /* POC 低位 132 */
   Pic.RefPicList[4].Index7Bits = 4u;
   Pic.RefPicList[4].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[4] = 1084;     /* POC 低位 60 */
   Pic.RefPicSetLtCurr[0] = 3u;
   Pic.num_long_term_ref_pics_sps = 3u;
   Pic.num_short_term_ref_pic_sets = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 0u;
   Slice.StRps.Present = 1u;
   Slice.StRps.InterRefPicSetPredictionFlag = 0u;
   Slice.LtRps.Count = 1u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.LtIdxSps[0] = 1u;
   Slice.LtRps.DeltaPocMsbPresentFlag[0] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[0] = 0u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt sps code %u field %s", Err.Code, Err.Field ? Err.Field : "-");
   CHECK(Out.LtWritten == 1u && Out.LtIndex[0] == 1u,
         "lt sps written %u index %u", Out.LtWritten, Out.LtIndex[0]);
   CHECK(model_lt_lsb(Table, 1u) == 132u && model_lt_used(Table, 1u) == 1u,
         "lt sps k1 lsb %u used %u", model_lt_lsb(Table, 1u),
         model_lt_used(Table, 1u));
   for (i = 0u; i < 32u; i++) {
      if (i != 1u)
         CHECK(model_lt_lsb(Table, i) == 0u && model_lt_used(Table, i) == 0u,
               "lt sps lt %u nonzero", i);
   }

   /* 显式长期项由硬件解析，不写表：整张表为 0。 */
   pic_init(&Pic);
   Pic.RefPicList[4].Index7Bits = 4u;
   Pic.RefPicList[4].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[4] = 1084;
   Pic.RefPicSetLtCurr[0] = 4u;
   Pic.num_long_term_ref_pics_sps = 0u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 1u;
   Slice.LtRps.NumLongTermSps = 0u;
   Slice.LtRps.NumLongTermPics = 1u;
   Slice.LtRps.PocLsbLt[0] = 60u;
   Slice.LtRps.UsedByCurrPicLtFlag[0] = 1u;
   Slice.LtRps.DeltaPocMsbPresentFlag[0] = 0u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt explicit code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.LtWritten == 0u, "lt explicit written %u", Out.LtWritten);
   CHECK(table_all_zero(Table), "lt explicit table not zero");
}

/* 同一 POC 低位的两个长期参考：按 RefPicSetLtCurr 的次序定"用于本帧"。 */
static void
test_table_long_term_same_lsb (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   uint32_t i;

   pic_init(&Pic);
   Pic.RefPicList[5].Index7Bits = 5u;
   Pic.RefPicList[5].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[5] = 900;      /* 低位 132，不在本帧 */
   Pic.RefPicList[6].Index7Bits = 6u;
   Pic.RefPicList[6].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[6] = 1156;     /* 低位 132，在本帧 */
   Pic.RefPicSetLtCurr[0] = 6u;
   Pic.num_long_term_ref_pics_sps = 32u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 2u;
   Slice.LtRps.NumLongTermSps = 2u;
   Slice.LtRps.LtIdxSps[0] = 2u;
   Slice.LtRps.LtIdxSps[1] = 3u;
   Slice.LtRps.DeltaPocMsbPresentFlag[0] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[0] = 0u;
   Slice.LtRps.DeltaPocMsbPresentFlag[1] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[1] = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt same lsb code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   CHECK(Out.LtWritten == 2u && Out.LtIndex[0] == 2u && Out.LtIndex[1] == 3u,
         "lt same lsb written %u idx %u %u", Out.LtWritten, Out.LtIndex[0],
         Out.LtIndex[1]);
   CHECK(model_lt_lsb(Table, 2u) == 132u && model_lt_used(Table, 2u) == 1u,
         "lt same lsb k2 lsb %u used %u", model_lt_lsb(Table, 2u),
         model_lt_used(Table, 2u));
   CHECK(model_lt_lsb(Table, 3u) == 132u && model_lt_used(Table, 3u) == 0u,
         "lt same lsb k3 lsb %u used %u", model_lt_lsb(Table, 3u),
         model_lt_used(Table, 3u));
   for (i = 0u; i < 32u; i++) {
      if (i != 2u && i != 3u)
         CHECK(model_lt_lsb(Table, i) == 0u, "lt same lsb lt %u nonzero", i);
   }
}

/* 长期参考经 lt_idx_sps 引用 SPS 与显式两种写法混合：显式项是锚点。 */
static void
test_table_long_term_mixed (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];

   pic_init(&Pic);
   Pic.RefPicList[3].Index7Bits = 3u;
   Pic.RefPicList[3].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[3] = 900;      /* 低位 132 */
   Pic.RefPicList[4].Index7Bits = 4u;
   Pic.RefPicList[4].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[4] = 1084;     /* 低位 60 */
   Pic.RefPicSetLtCurr[0] = 3u;
   Pic.RefPicSetLtCurr[1] = 4u;
   Pic.num_long_term_ref_pics_sps = 4u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 2u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.NumLongTermPics = 1u;
   Slice.LtRps.LtIdxSps[0] = 2u;
   Slice.LtRps.DeltaPocMsbPresentFlag[0] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[0] = 0u;
   Slice.LtRps.PocLsbLt[1] = 60u;
   Slice.LtRps.UsedByCurrPicLtFlag[1] = 1u;
   Slice.LtRps.DeltaPocMsbPresentFlag[1] = 0u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt mixed code %u field %s", Err.Code, Err.Field ? Err.Field : "-");
   CHECK(Out.LtWritten == 1u && Out.LtIndex[0] == 2u,
         "lt mixed written %u index %u", Out.LtWritten, Out.LtIndex[0]);
   CHECK(model_lt_lsb(Table, 2u) == 132u && model_lt_used(Table, 2u) == 1u,
         "lt mixed k2 lsb %u used %u", model_lt_lsb(Table, 2u),
         model_lt_used(Table, 2u));
}

/*
 * 不用于本帧的长期项（RefPicSetLtFoll）在 DPB 里缺失：H.265 8.3.2 允许，正常
 * 写表。
 */
static void
test_table_long_term_foll (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   uint32_t i;

   /* lt_idx_sps 推断为不用，RefPicList 里没有任何长期参考：lt[0] 写低位 0、
    * 用于本帧 0。 */
   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 999;
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.num_long_term_ref_pics_sps = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 1u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.LtIdxSps[0] = 0u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt foll sps code %u field %s value %u", Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(Out.LtWritten == 1u && Out.LtIndex[0] == 0u,
         "lt foll sps written %u index %u", Out.LtWritten, Out.LtIndex[0]);
   for (i = 0u; i < 32u; i++)
      CHECK(model_lt_lsb(Table, i) == 0u && model_lt_used(Table, i) == 0u,
            "lt foll sps lt %u lsb %u used %u", i, model_lt_lsb(Table, i),
            model_lt_used(Table, i));

   /* 显式长期项不用于本帧，DPB 里没有低位 77 的长期参考；lt_idx_sps 项配
    * RefPicSetLtCurr[0]（POC 900，低位 132）。 */
   pic_init(&Pic);
   Pic.RefPicList[3].Index7Bits = 3u;
   Pic.RefPicList[3].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[3] = 900;
   Pic.RefPicSetLtCurr[0] = 3u;
   Pic.num_long_term_ref_pics_sps = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 2u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.NumLongTermPics = 1u;
   Slice.LtRps.LtIdxSps[0] = 1u;
   Slice.LtRps.PocLsbLt[1] = 77u;
   Slice.LtRps.UsedByCurrPicLtFlag[1] = 0u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt foll explicit code %u field %s value %u", Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(Out.LtWritten == 1u && Out.LtIndex[0] == 1u,
         "lt foll explicit written %u index %u", Out.LtWritten,
         Out.LtIndex[0]);
   CHECK(model_lt_lsb(Table, 1u) == 132u && model_lt_used(Table, 1u) == 1u,
         "lt foll explicit k1 lsb %u used %u", model_lt_lsb(Table, 1u),
         model_lt_used(Table, 1u));
}

/*
 * 两个同低位的长期参考（POC 900 与 644，8 位低位都是 132），当前 POC 1000（低位
 * 232）。按 8.3.2，带 MSB 的显式锚点按完整 POC 定位：pocLt = 1000 −
 * DeltaPocMsbCycleLt × 256 − 232 + 132。
 */
static void
test_table_long_term_msb (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];

   /* LtCurr = [A, B]：A（POC 900）经 lt_idx_sps 引用且用于本帧，B（POC 644）
    * 是显式项、DeltaPocMsbCycleLt 1。只按低位找时 B 会配到 A 的位置。 */
   pic_init(&Pic);
   Pic.RefPicList[3].Index7Bits = 3u;
   Pic.RefPicList[3].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[3] = 900;
   Pic.RefPicList[4].Index7Bits = 4u;
   Pic.RefPicList[4].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[4] = 644;
   Pic.RefPicSetLtCurr[0] = 3u;
   Pic.RefPicSetLtCurr[1] = 4u;
   Pic.num_long_term_ref_pics_sps = 4u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 2u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.NumLongTermPics = 1u;
   Slice.LtRps.LtIdxSps[0] = 2u;
   Slice.LtRps.DeltaPocMsbPresentFlag[0] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[0] = 0u;
   Slice.LtRps.PocLsbLt[1] = 132u;
   Slice.LtRps.UsedByCurrPicLtFlag[1] = 1u;
   Slice.LtRps.DeltaPocMsbPresentFlag[1] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[1] = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt msb code %u field %s value %u", Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(Out.LtWritten == 1u && Out.LtIndex[0] == 2u,
         "lt msb written %u index %u", Out.LtWritten, Out.LtIndex[0]);
   CHECK(model_lt_lsb(Table, 2u) == 132u && model_lt_used(Table, 2u) == 1u,
         "lt msb k2 lsb %u used %u", model_lt_lsb(Table, 2u),
         model_lt_used(Table, 2u));

   /* LtCurr = [A, B, C]，C 是 POC 388（低位同为 132）。两个显式项的
    * delta_poc_msb_cycle_lt 都是 1：按 (7-52) 第二个显式项累加为 2，指向 C；
    * 不累加时指向 B，在 B 之后找不到而拒绝。 */
   Pic.RefPicList[5].Index7Bits = 5u;
   Pic.RefPicList[5].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[5] = 388;
   Pic.RefPicSetLtCurr[2] = 5u;

   Slice.LtRps.Count = 3u;
   Slice.LtRps.NumLongTermPics = 2u;
   Slice.LtRps.PocLsbLt[2] = 132u;
   Slice.LtRps.UsedByCurrPicLtFlag[2] = 1u;
   Slice.LtRps.DeltaPocMsbPresentFlag[2] = 1u;
   Slice.LtRps.DeltaPocMsbCycleLt[2] = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "lt msb cycle code %u field %s value %u", Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(model_lt_lsb(Table, 2u) == 132u && model_lt_used(Table, 2u) == 1u,
         "lt msb cycle k2 lsb %u used %u", model_lt_lsb(Table, 2u),
         model_lt_used(Table, 2u));
}

/* 长期参考配不上：RefPicSetLtCurr 指向无效的下标。 */
static void
test_table_long_term_reject (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];

   /* RefPicSetLtCurr 指向无效的下标：长期参考配不上。 */
   pic_init(&Pic);
   Pic.RefPicList[3].Index7Bits = 3u;
   Pic.RefPicList[3].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[3] = 900;
   Pic.RefPicSetLtCurr[0] = 8u;         /* 有效槽只有 0～14 */
   Pic.num_long_term_ref_pics_sps = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 1u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.LtIdxSps[0] = 0u;

   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_RPS_LT,
         "lt invalid curr code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "RefPicSetLtCurr") == 0 &&
         Err.Value == 8u, "lt invalid curr field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);

   /* 用于本帧的显式长期项（低位 77）在 RefPicSetLtCurr 里找不到：Curr 不允许
    * 缺失（8.3.2），拒绝。 */
   pic_init(&Pic);
   Pic.RefPicList[3].Index7Bits = 3u;
   Pic.RefPicList[3].AssociatedFlag = 1u;
   Pic.PicOrderCntValList[3] = 900;
   Pic.RefPicSetLtCurr[0] = 3u;
   Pic.num_long_term_ref_pics_sps = 2u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.StRps.Present = 1u;
   Slice.LtRps.Count = 2u;
   Slice.LtRps.NumLongTermSps = 1u;
   Slice.LtRps.NumLongTermPics = 1u;
   Slice.LtRps.LtIdxSps[0] = 0u;
   Slice.LtRps.PocLsbLt[1] = 77u;
   Slice.LtRps.UsedByCurrPicLtFlag[1] = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_RPS_LT,
         "lt explicit missing code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "poc_lsb_lt") == 0 &&
         Err.Value == 77u, "lt explicit missing field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(Table[0] == 0xAAu && Table[RPS_TABLE_SIZE - 1u] == 0xAAu,
         "lt explicit missing table changed");
}

/* 缺失参考：RefPicSetStCurrBefore 里有一项指向空槽，还原时不存在。 */
static void
test_table_missing_ref (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   MODEL_SET Model;
   MODEL_SET Dxva;
   MODEL_SET Read;

   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 999;
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.RefPicList[1].bPicEntry = 0xFFu;  /* 空槽 */
   Pic.RefPicSetStCurrBefore[1] = 1u;
   Pic.num_short_term_ref_pic_sets = 4u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 1u;
   Slice.ShortTermRefPicSetIdx = 2u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "missing ref code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   model_read_set(Table, 2u, &Read);
   CHECK(Read.NumNeg == 1u && Read.S0[0] == -1 && Read.U0[0] == 1u &&
         Read.NumPos == 0u, "missing ref set %u %d %u %u", Read.NumNeg,
         Read.S0[0], Read.U0[0], Read.NumPos);
   model_apply(Table, &Pic, &Slice, &Model);
   dxva_current(&Pic, &Dxva);
   CHECK(model_same_model(&Model, &Dxva), "missing ref model differs");
}

/* IDR 帧没有参考集：整张表为 0。 */
static void
test_table_idr (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];

   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 999;
   Pic.RefPicSetStCurrBefore[0] = 0u;

   slice_init(&Slice, NAL_IDR_W_RADL);

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "idr code %u field %s", Err.Code, Err.Field ? Err.Field : "-");
   CHECK(Out.StWritten == VCODEC_HEVC_RPS_NO_INDEX &&
         Out.RefRpsIdx == VCODEC_HEVC_RPS_NO_INDEX && Out.LtWritten == 0u,
         "idr out st %u ref %u lt %u", Out.StWritten, Out.RefRpsIdx,
         Out.LtWritten);
   CHECK(table_all_zero(Table), "idr table not zero");

   /* 主机在 IDR 帧没有清空 RefPicList，留下一项 POC 等于当前帧（还原时 delta
    * 为 0 会拒绝）：IDR 不还原，正常写全 0 的表，Set 为 0。NAL 类型 20 同样。 */
   Pic.RefPicList[1].Index7Bits = 1u;
   Pic.PicOrderCntValList[1] = 1000;
   slice_init(&Slice, NAL_IDR_N_LP);

   memset(Table, 0xAA, sizeof(Table));
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "idr stale code %u field %s value %u", Err.Code,
         Err.Field ? Err.Field : "-", Err.Value);
   CHECK(table_all_zero(Table), "idr stale table not zero");
   CHECK(Out.Set.NumNegativePics == 0u && Out.Set.NumPositivePics == 0u,
         "idr stale set %u %u", Out.Set.NumNegativePics,
         Out.Set.NumPositivePics);

   /* 同样的 RefPicList 在非 IDR 帧仍拒绝：集合里不能有 delta 为 0 的项。 */
   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 1u;
   Pic.num_short_term_ref_pic_sets = 1u;
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_REJ_RPS,
         "trail stale code %u", Err.Code);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "PicOrderCntValList") == 0 &&
         Err.Value == 1u, "trail stale field %s value %u",
         Err.Field ? Err.Field : "-", Err.Value);
}

/* 表的位布局：长期项 32 位一格，集合的 15 组之后与段尾补 0。 */
static void
test_table_layout (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   uint32_t Pos;
   uint32_t i;

   pic_init(&Pic);
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = 999;
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.RefPicList[1].Index7Bits = 1u;
   Pic.PicOrderCntValList[1] = 998;
   Pic.RefPicList[2].Index7Bits = 2u;
   Pic.PicOrderCntValList[2] = 1001;
   Pic.RefPicSetStCurrAfter[0] = 2u;
   Pic.num_short_term_ref_pic_sets = 6u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 1u;
   Slice.ShortTermRefPicSetIdx = 3u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "layout code %u field %s", Err.Code, Err.Field ? Err.Field : "-");

   /* 一次集合的槽位与补位：8 位计数与 15 组各自 17 位，共 263 位；按 64 位
    * 对齐到 320 位，再补 64 位 0。 */
   Pos = RPS_ST_BASE_BIT + 3u * RPS_ST_BITS + 263u;
   for (i = 0u; i < 320u - 263u; i++) {
      uint32_t Bit = table_read(Table, &Pos, 1u);

      CHECK(Bit == 0u, "layout set padding bit %u", i);
   }
   CHECK(Pos == RPS_ST_BASE_BIT + 3u * RPS_ST_BITS + 320u,
         "layout set align %u", Pos);
   for (i = 0u; i < 64u; i++) {
      uint32_t Bit = table_read(Table, &Pos, 1u);

      CHECK(Bit == 0u, "layout set tail bit %u", i);
   }
   CHECK(Pos == RPS_ST_BASE_BIT + 4u * RPS_ST_BITS,
         "layout set end %u", Pos);
}

/* 当前 POC 取负值与大的正值时，delta 与表的 POC 低位仍按补码算。 */
static void
test_table_poc_range (void)
{
   DXVA_PicParams_HEVC Pic;
   VCODEC_HEVC_SLICE Slice;
   VCODEC_HEVC_RPS Out;
   VCODEC_HEVC_ERROR Err;
   uint8_t Table[RPS_TABLE_SIZE];
   MODEL_SET Model;
   MODEL_SET Dxva;
   MODEL_SET Read;
   int32_t Curr;

   /* 负的当前 POC：-100，参考 -101（负项）与 -98（正项）。 */
   pic_init(&Pic);
   Pic.CurrPicOrderCntVal = -100;
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = -101;
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.RefPicList[1].Index7Bits = 1u;
   Pic.PicOrderCntValList[1] = -98;
   Pic.RefPicSetStCurrAfter[0] = 1u;
   Pic.num_short_term_ref_pic_sets = 3u;

   slice_init(&Slice, NAL_TRAIL_R);
   Slice.ShortTermRefPicSetSpsFlag = 1u;
   Slice.ShortTermRefPicSetIdx = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "poc negative code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   model_read_set(Table, 1u, &Read);
   CHECK(Read.NumNeg == 1u && Read.S0[0] == -1 && Read.U0[0] == 1u &&
         Read.NumPos == 1u && Read.S1[0] == 2 && Read.U1[0] == 1u,
         "poc negative set %u %d %u %u %d %u", Read.NumNeg, Read.S0[0],
         Read.U0[0], Read.NumPos, Read.S1[0], Read.U1[0]);
   model_apply(Table, &Pic, &Slice, &Model);
   dxva_current(&Pic, &Dxva);
   CHECK(model_same_model(&Model, &Dxva), "poc negative model differs");

   /* 大的当前 POC：200,000，参考 199,999 与 200,002。 */
   Curr = 200000;
   pic_init(&Pic);
   Pic.CurrPicOrderCntVal = Curr;
   Pic.RefPicList[0].Index7Bits = 0u;
   Pic.PicOrderCntValList[0] = Curr - 1;
   Pic.RefPicSetStCurrBefore[0] = 0u;
   Pic.RefPicList[1].Index7Bits = 1u;
   Pic.PicOrderCntValList[1] = Curr + 2;
   Pic.RefPicSetStCurrAfter[0] = 1u;

   memset(Table, 0xAA, sizeof(Table));
   CHECK(vcodec_hevc_rps_write(&Pic, &Slice, Table, RPS_TABLE_SIZE, &Out,
                               &Err) == VCODEC_HEVC_OK,
         "poc large code %u field %s", Err.Code,
         Err.Field ? Err.Field : "-");
   model_read_set(Table, 1u, &Read);
   CHECK(Read.NumNeg == 1u && Read.S0[0] == -1 &&
         Read.NumPos == 1u && Read.S1[0] == 2,
         "poc large set %u %d %u %d", Read.NumNeg, Read.S0[0],
         Read.NumPos, Read.S1[0]);
   model_apply(Table, &Pic, &Slice, &Model);
   dxva_current(&Pic, &Dxva);
   CHECK(model_same_model(&Model, &Dxva), "poc large model differs");
}

int
main (void)
{
   test_idr();
   test_st_rps_index();
   test_st_rps_bits_zero();
   test_st_rps_explicit();
   test_st_rps_predicted();
   test_long_term();
   test_extra_and_output_flag();
   test_dependent_segment();
   test_emulation_prevention();
   test_extra_bits_all();
   test_index_limits();
   test_sum_limit();
   test_reject();
   test_table_index();
   test_table_explicit();
   test_table_predicted();
   test_table_no_solution();
   test_table_long_term_sps();
   test_table_long_term_same_lsb();
   test_table_long_term_mixed();
   test_table_long_term_foll();
   test_table_long_term_msb();
   test_table_long_term_reject();
   test_table_missing_ref();
   test_table_idr();
   test_table_layout();
   test_table_poc_range();

   if (failures) {
      printf("vcodec_hevc_rps: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_hevc_rps: all passed\n");
   return 0;
}
