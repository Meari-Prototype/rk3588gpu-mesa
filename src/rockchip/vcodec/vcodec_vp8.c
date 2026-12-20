/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * VP8 的寄存器映像层：vcodec_vp8_img_lfq 在已初始化的映像上写帧级各位——滤
 * 波、量化、分段、模式与参考差值、版本相关位与六抽头系数（寄存器 50、121、
 * 129～133、151、152，version 0 另写 59、125～128、153～158 的六抽头段）；
 * vcodec_vp8_img 先调 img_init 与 img_lfq，再写作业层各位（分区地址与起始
 * 位、控制分区、参考与符号偏置、分段图）；vcodec_vp8_build 每帧调一次，按
 * "核对 → 解析帧头 → 与 DXVA 比对 → 写辅助缓冲 → 布局 → 映像 → 发出"的次序
 * 做完整份作业。
 *
 * 帧级各位写法照主线 rockchip_vpu2_hw_vp8_dec.c 的 cfg_lf、cfg_qp、cfg_tap
 * 与 MPP hal_vp8d_vdpu2.c 的 gen_regs；作业层照主线同文件的 cfg_parts、
 * cfg_ref、cfg_buffers 与 MPP hal_vp8d_dct_partition_cfg（解析层
 * vp8hwdSetPartitionOffsets 的帧内偏移加 hal 的 extraBytesPacked 合成绝对
 * 偏移，本库的 Hdr->PartOffset 已是帧内绝对偏移）。与两份参考不同之处（一
 * 切偏移加 BSNALunitDataLocation、分区布局取码流解出值、关键帧三个参考都写
 * 当前帧、两个长度的取整与加 1）与理由见 rk3588gpu-win/docs/video/decode-regs/legacy/
 * design.md 的 VP8 映像一节。
 *
 * 映像层纯函数：不分配内存、不写日志、没有全局可写状态；假定输入已经入口核
 * 对过，不出错。Img 先由 vcodec_vdpu121_img_init 整块清 0，帧级寄存器整字赋
 * 值（寄存器 50、57、121 按"或入"写，与作业层或公共段共用时保持已有位）。
 * 有符号差值（量化差值 5 位、滤波差值 7 位）与插值系数（10 位、2 位）都先
 * 转 uint32_t 再交 VDPU121_FIELD 按字段宽截断，即补码低位。
 *
 * 入口不分配内存、不写日志、没有全局可写状态，拒绝时只填出错结构；映像发
 * 出成功之后才填出参，拒绝路径不改调用方的出参。
 */

#include <string.h>

#include "vcodec_vp8.h"

/*
 * RFC 6386 第 16 页的六抽头滤波器（8 行 × 6 列），version 0 的四分之一像素
 * 插值用；两份参考与主线 hantro_vp8.c 的 hantro_vp8_dec_mc_filter 同一张。
 * 列 1～4 进 10 位字段，列 0、5 只有 2、4、6 行有非 0 项，进 2 位字段。
 */
static const int16_t six_tap[8][6] = {
   { 0,   0,   128, 0,   0,   0  },
   { 0,   -6,  123, 12,  -1,  0  },
   { 2,   -11, 108, 36,  -8,  1  },
   { 0,   -9,  93,  50,  -6,  0  },
   { 3,   -16, 77,  77,  -16, 3  },
   { 0,   -6,  50,  93,  -9,  0  },
   { 1,   -8,  36,  108, -11, 2  },
   { 0,   -1,  12,  123, -6,  0  },
};

/* 分段取值钳到 0～Max：CHAR 输入越界时钳位后的值仍有意义，靠
 * 字段宽截断会取到无意义的低位。不分段的 0 是合法值。 */
static uint32_t
seg_clamp (int32_t V, uint32_t Max)
{
   if (V <= 0)
      return 0u;
   if ((uint32_t)V > Max)
      return Max;
   return (uint32_t)V;
}

void
vcodec_vp8_img_lfq (const DXVA_PicParams_VP8 *Pp, VCODEC_VDPU121_IMG *Img)
{
   const DXVA_segmentation_VP8 *Seg;
   uint32_t Level[4], Quant[4];
   uint32_t SegEn, AbsMode, Version;
   uint32_t I;

   /* 输入已核对过；这里只挡空指针，不写映像。 */
   if (Img == NULL || Pp == NULL)
      return;

   Seg = &Pp->stVP8Segments;
   SegEn = Seg->segmentation_enabled;
   /* DXVA 的 mb_segement_abs_delta：1 绝对值、0 差值。MPP 解析器把这个模式装
    * 进自己的 update_mb_segmentation_data 字段，语义错位，不能直接套用。 */
   AbsMode = Seg->mb_segement_abs_delta;
   Version = Pp->version;

   /*
    * 四个段的滤波强度与量化索引，按 DXVA 的 mb_segement_abs_delta 分支（代码
    * 只按这一个字段区分两种写法）：不分段时段 0 用整帧的 filter_level 与
    * base_qindex、其余段为 0（两份参考只写段 0）；分段时绝对值模式取
    * segment_feature_data 的原值、差值模式加整帧基值，都钳到字段的 0～63 与
    * 0～127。不按 update_mb_segmentation_data 分支的理由：它只说明段特征数
    * 据是否在本帧头里更新（码流与 DXVA 的语义），而寄存器每帧都要写当前生
    * 效的四段值，本帧头里没有段特征数据时取上一帧生效的值，仍是这一分支。
    */
   for (I = 0u; I < 4u; I++) {
      if (SegEn == 0u) {
         Level[I] = (I == 0u) ? Pp->filter_level : 0u;
         Quant[I] = (I == 0u) ? Pp->base_qindex : 0u;
      } else if (AbsMode != 0u) {
         Level[I] = seg_clamp(Seg->segment_feature_data[1][I], 63u);
         Quant[I] = seg_clamp(Seg->segment_feature_data[0][I], 127u);
      } else {
         Level[I] = seg_clamp((int32_t)Pp->filter_level +
                              (int32_t)Seg->segment_feature_data[1][I], 63u);
         Quant[I] = seg_clamp((int32_t)Pp->base_qindex +
                              (int32_t)Seg->segment_feature_data[0][I], 127u);
      }
   }

   /* 寄存器 129：四个段的滤波强度，段 0 在高位（shift 18），段 3 在最低位。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(129)] =
      VDPU121_FIELD(VDPU121_R129_VP8_FILT_LEVEL_0, Level[0]) |
      VDPU121_FIELD(VDPU121_R129_VP8_FILT_LEVEL_1, Level[1]) |
      VDPU121_FIELD(VDPU121_R129_VP8_FILT_LEVEL_2, Level[2]) |
      VDPU121_FIELD(VDPU121_R129_VP8_FILT_LEVEL_3, Level[3]);

   /*
    * 寄存器 130、151、152：段 0、1 的量化索引在 130，段 2、3 在 151；五个量
    * 化差值按 y1dc、y2dc（130）、y2ac、uvdc（151）、uvac（152）的次序，5 位
    * 补码低位。
    */
   Img->R[VCODEC_VDPU121_IMG_INDEX(130)] =
      VDPU121_FIELD(VDPU121_R130_VP8_QUANT_DELTA_0,
                    (uint32_t)(int32_t)Pp->y1dc_delta_q) |
      VDPU121_FIELD(VDPU121_R130_VP8_QUANT_DELTA_1,
                    (uint32_t)(int32_t)Pp->y2dc_delta_q) |
      VDPU121_FIELD(VDPU121_R130_VP8_QUANT_0, Quant[0]) |
      VDPU121_FIELD(VDPU121_R130_VP8_QUANT_1, Quant[1]);
   Img->R[VCODEC_VDPU121_IMG_INDEX(151)] =
      VDPU121_FIELD(VDPU121_R151_VP8_QUANT_DELTA_2,
                    (uint32_t)(int32_t)Pp->y2ac_delta_q) |
      VDPU121_FIELD(VDPU121_R151_VP8_QUANT_DELTA_3,
                    (uint32_t)(int32_t)Pp->uvdc_delta_q) |
      VDPU121_FIELD(VDPU121_R151_VP8_QUANT_2, Quant[2]) |
      VDPU121_FIELD(VDPU121_R151_VP8_QUANT_3, Quant[3]);
   Img->R[VCODEC_VDPU121_IMG_INDEX(152)] =
      VDPU121_FIELD(VDPU121_R152_VP8_QUANT_DELTA_4,
                    (uint32_t)(int32_t)Pp->uvac_delta_q);

   /*
    * 寄存器 132、133：滤波类型（0 循环、1 简单）、锐度恒写；模式差值与参考
    * 差值只在 mode_ref_lf_delta_enabled 时写（7 位补码低位），不使能时保持
    * 0——寄存器 133 整字为 0。
    */
   Img->R[VCODEC_VDPU121_IMG_INDEX(132)] =
      VDPU121_FIELD(VDPU121_R132_VP8_FILT_TYPE, Pp->filter_type) |
      VDPU121_FIELD(VDPU121_R132_VP8_FILT_SHARPNESS, Pp->sharpness_level);
   Img->R[VCODEC_VDPU121_IMG_INDEX(133)] = 0u;
   if (Pp->mode_ref_lf_delta_enabled != 0u) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(132)] |=
         VDPU121_FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_0,
                       (uint32_t)(int32_t)Pp->mode_lf_deltas[0]) |
         VDPU121_FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_1,
                       (uint32_t)(int32_t)Pp->mode_lf_deltas[1]) |
         VDPU121_FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_2,
                       (uint32_t)(int32_t)Pp->mode_lf_deltas[2]) |
         VDPU121_FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_3,
                       (uint32_t)(int32_t)Pp->mode_lf_deltas[3]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(133)] =
         VDPU121_FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_0,
                       (uint32_t)(int32_t)Pp->ref_lf_deltas[0]) |
         VDPU121_FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_1,
                       (uint32_t)(int32_t)Pp->ref_lf_deltas[1]) |
         VDPU121_FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_2,
                       (uint32_t)(int32_t)Pp->ref_lf_deltas[2]) |
         VDPU121_FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_3,
                       (uint32_t)(int32_t)Pp->ref_lf_deltas[3]);
   }

   /*
    * 寄存器 50：滤波强度为 0 时关去块；宿主不给每宏块跳块标志（mb_no_coeff_
    * skip 为 0）时硬件走 skip 模式。寄存器 121：version 不为 3 时硬件要自己
    * 补运动矢量剩下的位（remain_mv）；version 的低两位非 0 时插值退化为双线
    * 性（bilin_mc_e）。
    */
   Img->R[VCODEC_VDPU121_IMG_INDEX(50)] |=
      VDPU121_FIELD(VDPU121_R50_FILTERING_DIS,
                    (Pp->filter_level == 0u) ? 1u : 0u) |
      VDPU121_FIELD(VDPU121_R50_SKIP_MODE,
                    (Pp->mb_no_coeff_skip != 0u) ? 0u : 1u);
   Img->R[VCODEC_VDPU121_IMG_INDEX(121)] |=
      VDPU121_FIELD(VDPU121_R121_VP8_REMAIN_MV,
                    (Version != 3u) ? 1u : 0u) |
      VDPU121_FIELD(VDPU121_R121_VP8_BILIN_MC_E,
                    ((Version & 3u) != 0u) ? 1u : 0u);

   /*
    * 六抽头系数：只在 version 0 写。帧标记的版本号大于 3 已在入口拒绝，到
    * 这里 version 只取 0～3，与两份参考的 (version & 3) == 0 等价；version
    * 非 0 时这 11 个寄存器保持 0。每行第 1～4 列进 10 位字段，32 个字段按行
    * 优先依次落在 59、153、154、155、156、157、158、125、126、127（各三个，
    * shift 22、12、2）与 128 的 shift 22、12；列 0、5 只有 2、4、6 行写，进
    * 128 的六个 2 位字段。
    */
   if (Version == 0u) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(59)] =
         VDPU121_FIELD(VDPU121_R59_VP8_TAP_0_0, (uint32_t)(int32_t)six_tap[0][1]) |
         VDPU121_FIELD(VDPU121_R59_VP8_TAP_0_1, (uint32_t)(int32_t)six_tap[0][2]) |
         VDPU121_FIELD(VDPU121_R59_VP8_TAP_0_2, (uint32_t)(int32_t)six_tap[0][3]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(153)] =
         VDPU121_FIELD(VDPU121_R153_VP8_TAP_0_3, (uint32_t)(int32_t)six_tap[0][4]) |
         VDPU121_FIELD(VDPU121_R153_VP8_TAP_1_0, (uint32_t)(int32_t)six_tap[1][1]) |
         VDPU121_FIELD(VDPU121_R153_VP8_TAP_1_1, (uint32_t)(int32_t)six_tap[1][2]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(154)] =
         VDPU121_FIELD(VDPU121_R154_VP8_TAP_1_2, (uint32_t)(int32_t)six_tap[1][3]) |
         VDPU121_FIELD(VDPU121_R154_VP8_TAP_1_3, (uint32_t)(int32_t)six_tap[1][4]) |
         VDPU121_FIELD(VDPU121_R154_VP8_TAP_2_0, (uint32_t)(int32_t)six_tap[2][1]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(155)] =
         VDPU121_FIELD(VDPU121_R155_VP8_TAP_2_1, (uint32_t)(int32_t)six_tap[2][2]) |
         VDPU121_FIELD(VDPU121_R155_VP8_TAP_2_2, (uint32_t)(int32_t)six_tap[2][3]) |
         VDPU121_FIELD(VDPU121_R155_VP8_TAP_2_3, (uint32_t)(int32_t)six_tap[2][4]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(156)] =
         VDPU121_FIELD(VDPU121_R156_VP8_TAP_3_0, (uint32_t)(int32_t)six_tap[3][1]) |
         VDPU121_FIELD(VDPU121_R156_VP8_TAP_3_1, (uint32_t)(int32_t)six_tap[3][2]) |
         VDPU121_FIELD(VDPU121_R156_VP8_TAP_3_2, (uint32_t)(int32_t)six_tap[3][3]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(157)] =
         VDPU121_FIELD(VDPU121_R157_VP8_TAP_3_3, (uint32_t)(int32_t)six_tap[3][4]) |
         VDPU121_FIELD(VDPU121_R157_VP8_TAP_4_0, (uint32_t)(int32_t)six_tap[4][1]) |
         VDPU121_FIELD(VDPU121_R157_VP8_TAP_4_1, (uint32_t)(int32_t)six_tap[4][2]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(158)] =
         VDPU121_FIELD(VDPU121_R158_VP8_TAP_4_2, (uint32_t)(int32_t)six_tap[4][3]) |
         VDPU121_FIELD(VDPU121_R158_VP8_TAP_4_3, (uint32_t)(int32_t)six_tap[4][4]) |
         VDPU121_FIELD(VDPU121_R158_VP8_TAP_5_0, (uint32_t)(int32_t)six_tap[5][1]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(125)] =
         VDPU121_FIELD(VDPU121_R125_VP8_TAP_5_1, (uint32_t)(int32_t)six_tap[5][2]) |
         VDPU121_FIELD(VDPU121_R125_VP8_TAP_5_2, (uint32_t)(int32_t)six_tap[5][3]) |
         VDPU121_FIELD(VDPU121_R125_VP8_TAP_5_3, (uint32_t)(int32_t)six_tap[5][4]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(126)] =
         VDPU121_FIELD(VDPU121_R126_VP8_TAP_6_0, (uint32_t)(int32_t)six_tap[6][1]) |
         VDPU121_FIELD(VDPU121_R126_VP8_TAP_6_1, (uint32_t)(int32_t)six_tap[6][2]) |
         VDPU121_FIELD(VDPU121_R126_VP8_TAP_6_2, (uint32_t)(int32_t)six_tap[6][3]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(127)] =
         VDPU121_FIELD(VDPU121_R127_VP8_TAP_6_3, (uint32_t)(int32_t)six_tap[6][4]) |
         VDPU121_FIELD(VDPU121_R127_VP8_TAP_7_0, (uint32_t)(int32_t)six_tap[7][1]) |
         VDPU121_FIELD(VDPU121_R127_VP8_TAP_7_1, (uint32_t)(int32_t)six_tap[7][2]);
      Img->R[VCODEC_VDPU121_IMG_INDEX(128)] =
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_7_2, (uint32_t)(int32_t)six_tap[7][3]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_7_3, (uint32_t)(int32_t)six_tap[7][4]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_2_M1, (uint32_t)(int32_t)six_tap[2][0]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_2_4, (uint32_t)(int32_t)six_tap[2][5]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_4_M1, (uint32_t)(int32_t)six_tap[4][0]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_4_4, (uint32_t)(int32_t)six_tap[4][5]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_6_M1, (uint32_t)(int32_t)six_tap[6][0]) |
         VDPU121_FIELD(VDPU121_R128_VP8_TAP_6_4, (uint32_t)(int32_t)six_tap[6][5]);
   }
}

/* 按表面号取原生缓冲地址。入口已核对过表面号（REJ_SURFACE），越界当作没有
 * 这块缓冲回 0，映像函数不读表外。 */
static uint32_t
surf_luma (const VCODEC_VP8_BUILD_IN *In, uint32_t Index)
{
   if (Index >= VCODEC_VDPU121_MAX_SURFACES)
      return 0u;
   return In->Surfaces[Index].Luma;
}

/* 参考帧的地址：号 0x7F（DXVA 的"无效"）与越界取当前帧。关键帧不读参考，
 * 帧间帧缺的参考写当前帧；有效而缺原生缓冲的号由入口拒绝，这里不再判。 */
static uint32_t
ref_luma (const VCODEC_VP8_BUILD_IN *In, uint32_t Index, uint32_t Cur)
{
   if (Index >= 0x7Fu)
      return Cur;
   return surf_luma(In, Index);
}

/*
 * 分区 0～7 的地址寄存器号：分区 0 装寄存器 64，1～5 装 140～144，6、7 装
 * 146、147；145 是控制分区的基准，不装分区。起始位按分区号落进寄存器 122、
 * 121 与 150 的对应字段（MPP 的 hal_vp8d_dct_partition_cfg 同一落位）。
 */
static const uint32_t part_reg[8] = { 64u, 140u, 141u, 142u, 143u, 144u, 146u, 147u };

void
vcodec_vp8_img (const VCODEC_VP8_BUILD_IN *In, const VCODEC_VP8_HDR *Hdr,
                const VCODEC_VDPU121_LAYOUT *L, VCODEC_VDPU121_IMG *Img)
{
   const DXVA_PicParams_VP8 *Pp;
   const DXVA_segmentation_VP8 *Seg;
   uint32_t Loc, PartCount, I;
   uint32_t Cabs, Cbase, StreamLen, Cur;

   /* 输入已核对过；这里只挡空指针，不写映像。 */
   if (Img == NULL || In == NULL || In->Pp == NULL || In->Slice == NULL ||
       Hdr == NULL || L == NULL)
      return;

   Pp = In->Pp;
   Seg = &Pp->stVP8Segments;
   vcodec_vdpu121_img_init(Img, VDPU121_DEC_MODE_VP8, L);
   vcodec_vp8_img_lfq(Pp, Img);

   /* 码流缓冲里帧的起点：DXVA 的帧可以不在缓冲起点（Loc 不为 0），一切帧内
    * 偏移先加 Loc 再做 8 字节对齐，寄存器要的是缓冲内的绝对地址。 */
   Loc = In->Slice->BSNALunitDataLocation;
   PartCount = Hdr->PartCount;

   /*
    * 分区地址与起始位：分区 i 在缓冲里的字节偏移是 Loc + PartOffset[i]，地
    * 址寄存器取 8 字节对齐的基准、起始位取余数的 8 倍。hdr_parse 保证分区数
    * 至多 8、偏移都在帧内，循环上限只挡表外的写入。
    */
   for (I = 0u; I < PartCount && I < 8u; I++) {
      uint32_t Abs = Loc + Hdr->PartOffset[I];
      uint32_t StartBit = (Abs & 7u) * 8u;

      Img->R[VCODEC_VDPU121_IMG_INDEX(part_reg[I])] = In->StreamGpu + (Abs & ~7u);
      switch (I) {
      case 0u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(122)] |=
            VDPU121_FIELD(VDPU121_R122_VP8_STRM_START_BIT, StartBit);
         break;
      case 1u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(121)] |=
            VDPU121_FIELD(VDPU121_R121_VP8_DCT1_START_BIT, StartBit);
         break;
      case 2u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(121)] |=
            VDPU121_FIELD(VDPU121_R121_VP8_DCT2_START_BIT, StartBit);
         break;
      case 3u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(150)] |=
            VDPU121_FIELD(VDPU121_R150_VP8_DCT3_START_BIT, StartBit);
         break;
      case 4u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(150)] |=
            VDPU121_FIELD(VDPU121_R150_VP8_DCT4_START_BIT, StartBit);
         break;
      case 5u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(150)] |=
            VDPU121_FIELD(VDPU121_R150_VP8_DCT5_START_BIT, StartBit);
         break;
      case 6u:
         Img->R[VCODEC_VDPU121_IMG_INDEX(150)] |=
            VDPU121_FIELD(VDPU121_R150_VP8_DCT6_START_BIT, StartBit);
         break;
      default:
         Img->R[VCODEC_VDPU121_IMG_INDEX(150)] |=
            VDPU121_FIELD(VDPU121_R150_VP8_DCT7_START_BIT, StartBit);
         break;
      }
   }

   /*
    * 控制分区（布尔解码器的续读位）：绝对位号 c = Loc × 8 + CtrlBit（CtrlBit
    * 自帧起点计），基准 cbase 取 8 字节对齐，寄存器 145 装基准的地址、寄存器
    * 122 的 STRM1_START_BIT 装基准内的位号，连同解出的布尔窗口与区间一起交
    * 硬件（MPP 的 stream_start_offset、stream_start_bit 同一算式）。
    */
   Cabs = Loc * 8u + Hdr->CtrlBit;
   Cbase = (Cabs >> 3) & ~7u;
   Img->R[VCODEC_VDPU121_IMG_INDEX(145)] = In->StreamGpu + Cbase;
   Img->R[VCODEC_VDPU121_IMG_INDEX(122)] |=
      VDPU121_FIELD(VDPU121_R122_VP8_STRM1_START_BIT, Cabs - Cbase * 8u) |
      VDPU121_FIELD(VDPU121_R122_VP8_BOOL_VALUE, Hdr->BoolValue) |
      VDPU121_FIELD(VDPU121_R122_VP8_BOOL_RANGE, Hdr->BoolRange);

   /*
    * 寄存器 124：STREAM1_LEN 自对齐基准数到第一分区终点再加 1（MPP 的写法，
    * 取上界；主线少 1），COEFFS_PART_AM 装分区数减 1。
    */
   Img->R[VCODEC_VDPU121_IMG_INDEX(124)] =
      VDPU121_FIELD(VDPU121_R124_VP8_STREAM1_LEN,
                    Loc + Hdr->FirstPartOffset + Hdr->FirstPartSize - Cbase + 1u) |
      VDPU121_FIELD(VDPU121_R124_VP8_COEFFS_PART_AM, PartCount - 1u);

   /*
    * 寄存器 51：全帧码流长度——各分区长度之和加分区大小表的 3 × (PartCount
    * − 1) 字节，对齐余数按分区 0 的起点算（MPP 的写法；主线按大小表起点）。
    */
   StreamLen = 0u;
   for (I = 0u; I < PartCount && I < 8u; I++)
      StreamLen += Hdr->PartSize[I];
   StreamLen += 3u * (PartCount - 1u) + ((Loc + Hdr->PartOffset[0]) & 7u);
   Img->R[VCODEC_VDPU121_IMG_INDEX(51)] =
      VDPU121_FIELD(VDPU121_R51_STREAM_LEN, StreamLen);

   /* 帧间帧置 pic_inter_e（关键帧不置；img_init 的时钟门控与超时位保留）。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(57)] |=
      VDPU121_FIELD(VDPU121_R57_PIC_INTER_E, (Hdr->KeyFrame != 0u) ? 0u : 1u);

   /* 61 概率表辅助块、63 当前帧的输出亮度地址。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(61)] = In->ProbGpu;
   Cur = surf_luma(In, Pp->CurrPic.Index7Bits);
   Img->R[VCODEC_VDPU121_IMG_INDEX(63)] = Cur;

   /*
    * 参考与符号偏置：关键帧不读参考，三个都写当前帧（当前帧总是已映射的地
    * 址，不越界；MPP 写"当前帧 + 宏块数"，主线按时间戳找不到时写当前帧，本
    * 库照主线）。帧间帧按三个索引取，136、137 的 bit0 是黄金帧、替代帧的符
    * 号偏置——地址寄存器的低位兼作标志，主线 cfg_ref 同此。
    */
   if (Hdr->KeyFrame != 0u) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(131)] = Cur;
      Img->R[VCODEC_VDPU121_IMG_INDEX(136)] = Cur;
      Img->R[VCODEC_VDPU121_IMG_INDEX(137)] = Cur;
   } else {
      Img->R[VCODEC_VDPU121_IMG_INDEX(131)] =
         ref_luma(In, Pp->lst_fb_idx.Index7Bits, Cur);
      Img->R[VCODEC_VDPU121_IMG_INDEX(136)] =
         ref_luma(In, Pp->gld_fb_idx.Index7Bits, Cur) |
         VDPU121_FIELD(VDPU121_R136_VP8_GOLDEN_SIGN_BIAS,
                       Pp->ref_frame_sign_bias_golden);
      Img->R[VCODEC_VDPU121_IMG_INDEX(137)] =
         ref_luma(In, Pp->alt_fb_idx.Index7Bits, Cur) |
         VDPU121_FIELD(VDPU121_R137_VP8_ALTREF_SIGN_BIAS,
                       Pp->ref_frame_sign_bias_altref);
   }

   /*
    * 寄存器 149：分段图地址按位或上分段使能（bit0）与段图更新（bit1），地
    * 址低位兼作标志，主线 cfg_buffers 同此。
    */
   Img->R[VCODEC_VDPU121_IMG_INDEX(149)] = In->SegmapGpu |
      VDPU121_FIELD(VDPU121_R149_VP8_SEGMENT_E, Seg->segmentation_enabled) |
      VDPU121_FIELD(VDPU121_R149_VP8_SEGMENT_UPD_E,
                    Seg->update_mb_segmentation_map);
}

/* 出一个原因码并填字段名与取值。入口开头把 Reg 与 SubCode 清 0，这两项只在
 * 写表拒绝里由 reject_wtab 填。 */
static uint32_t
reject (VCODEC_VP8_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 写表追加或核对失败：原因码归到 WTAB，字段名与取值取核对层的，另把出错条目
 * 的偏移与核对层的原因码带出去。 */
static uint32_t
reject_wtab (VCODEC_VP8_ERROR *Err, const VCODEC_WTAB_ERROR *WErr)
{
   if (Err != NULL) {
      Err->Reg     = WErr->Reg;
      Err->SubCode = WErr->Code;
   }
   return reject(Err, VCODEC_VP8_REJ_WTAB, WErr->Field, WErr->Value);
}

/* 表面号在表内且这一号有原生缓冲。当前表面用这个判；参考表面号小于 0x7F 时
 * 同样判，0x7F（DXVA 的"无效"）不取表、映像填当前帧。 */
static uint32_t
surf_ok (const VCODEC_VP8_BUILD_IN *In, uint32_t Index)
{
   return (Index < VCODEC_VDPU121_MAX_SURFACES && In->Surfaces[Index].Luma != 0u)
             ? 1u : 0u;
}

/*
 * 每帧一次的入口。判定次序（每条填原因码、字段名与取值）：
 *
 * 1. 指针：In、Pp、Slice、StreamCpu、Surfaces、ProbCpu、SegmapCpu、Priv 依次
 *    核，空的报 POINTER，字段名写空的那个参数。
 * 2. 片：wBadSliceChopping 非 0，或片的位置加片长越出码流缓冲（64 位算）报
 *    SLICE，字段名按片被切开或越界分别是 slice.bad_slice_chopping、
 *    slice.bytes_in_buffer。
 * 3. 宽高交 vcodec_vdpu121_layout；越界报 SIZE（pic.width 或 pic.height，值是
 *    像素数）；调用方给的分段图比布局要的小报同一码（segmap_size）。
 * 4. 码流地址不是 8 字节对齐、概率表或分段图地址不是 64 字节对齐报 ALIGN，
 *    字段名按各自参数。
 * 5. 帧头解析：帧长不足以容纳帧标记、版本未定义、起始码不符、第一分区越界、
 *    帧头越出第一分区、分区大小表或分区越出帧，原样返回解析层的原因码与出
 *    参（FRAME_SHORT～PARTITION）。
 * 6. 帧标记四项与 DXVA 不符报 TAG，依次核 frame_type（DXVA 0 是关键帧）、
 *    version、show_frame、first_part_size；字段名是 DXVA 的字段名，取值是码
 *    流里的值。
 * 7. 关键帧的宽或高与 DXVA 不符报 DIMENSION（width、height，值是码流里的值）。
 * 8. 当前表面没有原生缓冲报 SURFACE；帧间帧的三个参考里，号小于 0x7F 而没有
 *    原生缓冲的同样报 SURFACE（lst_fb_idx、gld_fb_idx、alt_fb_idx），0x7F 不
 *    拒绝，映像里填当前帧。
 * 9. 发出失败报 WTAB，SubCode 与 Reg 取写表出参。
 *
 * 不拒绝的比对：依次比 log2_nbr_of_dct_partitions 与
 * Log2Parts、filter_level、filter_type、sharpness_level、mb_no_coeff_skip、
 * base_qindex 与 YAcQi，第一个不符的写进出参的 Mismatch（DXVA 的字段名）与
 * 两侧的取值，全部相符时 Mismatch 为 NULL；寄存器一律取 DXVA 的值，比对只作
 * 诊断。
 *
 * 全部通过后关键帧把调用方给的整个分段图清 0（跨帧的图在关键帧重建，前提是
 * 调用方在关键帧之前 CPU 等本解码器上一个作业完成）、写概率表、算映像、发出
 * 写表，最后才填出参：拒绝与发给硬件失败都不留痕，写进辅助块的概率表与分段
 * 图在作业不提交时无害。
 */
uint32_t
vcodec_vp8_build (const VCODEC_VP8_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                  VCODEC_VP8_BUILD_OUT *Out, VCODEC_VP8_ERROR *Err)
{
   const DXVA_PicParams_VP8 *Pp;
   VCODEC_VP8_HDR        Hdr;
   VCODEC_VDPU121_LAYOUT L;
   VCODEC_VDPU121_IMG    Img;
   VCODEC_WTAB_ERROR     WErr;
   const char           *Mismatch = NULL;
   uint32_t              MismatchHdr = 0u, MismatchDxva = 0u;
   uint32_t              Width, Height, Loc, Ret;

   if (Err != NULL) {
      Err->Code    = VCODEC_VP8_OK;
      Err->Field   = NULL;
      Err->Value   = 0u;
      Err->Reg     = 0u;
      Err->SubCode = 0u;
   }

   /* 1. 指针 */
   if (In == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "in", 0u);
   if (In->Pp == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "pp", 0u);
   if (In->Slice == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "slice", 0u);
   if (In->StreamCpu == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "stream_cpu", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "surfaces", 0u);
   if (In->ProbCpu == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "prob_cpu", 0u);
   if (In->SegmapCpu == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "segmap_cpu", 0u);
   if (Priv == NULL)
      return reject(Err, VCODEC_VP8_REJ_POINTER, "priv", 0u);

   Pp = In->Pp;
   Loc = In->Slice->BSNALunitDataLocation;

   /* 2. 片：硬件按片的位置与长度读整帧，片被切开或越出码流缓冲都拒绝。 */
   if (In->Slice->wBadSliceChopping != 0u)
      return reject(Err, VCODEC_VP8_REJ_SLICE, "slice.bad_slice_chopping",
                    In->Slice->wBadSliceChopping);
   if ((uint64_t)Loc + (uint64_t)In->Slice->SliceBytesInBuffer >
       (uint64_t)In->StreamLength)
      return reject(Err, VCODEC_VP8_REJ_SLICE, "slice.bytes_in_buffer",
                    In->Slice->SliceBytesInBuffer);

   /* 3. 尺寸：宽高取 DXVA 的（DXVA 给本帧的编码宽高，帧间帧也有）。分段图是
    * 解码器级的一块，调用方分到的字节数不足以放布局要的图时拒绝。 */
   Width  = Pp->width;
   Height = Pp->height;
   if (vcodec_vdpu121_layout(Width, Height, &L) != VCODEC_VDPU121_OK) {
      if (Width < VCODEC_VDPU121_MIN_DIM || Width > VCODEC_VDPU121_MAX_WIDTH)
         return reject(Err, VCODEC_VP8_REJ_SIZE, "pic.width", Width);
      return reject(Err, VCODEC_VP8_REJ_SIZE, "pic.height", Height);
   }
   if (In->SegmapSize < L.SegmapSize)
      return reject(Err, VCODEC_VP8_REJ_SIZE, "segmap_size", In->SegmapSize);

   /* 4. 对齐 */
   if ((In->StreamGpu & 7u) != 0u)
      return reject(Err, VCODEC_VP8_REJ_ALIGN, "stream_gpu", In->StreamGpu);
   if ((In->ProbGpu & 63u) != 0u)
      return reject(Err, VCODEC_VP8_REJ_ALIGN, "prob_gpu", In->ProbGpu);
   if ((In->SegmapGpu & 63u) != 0u)
      return reject(Err, VCODEC_VP8_REJ_ALIGN, "segmap_gpu", In->SegmapGpu);

   /* 5. 帧头：码流指针加帧的位置，帧长取片的字节数。解析层的拒绝原样返回。 */
   memset(&Hdr, 0, sizeof(Hdr));
   Ret = vcodec_vp8_hdr_parse(In->StreamCpu + Loc,
                              In->Slice->SliceBytesInBuffer, &Hdr, Err);
   if (Ret != VCODEC_VP8_OK)
      return Ret;

   /* 6. 帧标记四项与 DXVA 比对，不符拒绝。frame_type 的码流侧按 DXVA 的取值
    * 换（0 是关键帧），其余三项两边同值。 */
   if (Pp->frame_type != ((Hdr.KeyFrame != 0u) ? 0u : 1u))
      return reject(Err, VCODEC_VP8_REJ_TAG, "frame_type",
                    (Hdr.KeyFrame != 0u) ? 0u : 1u);
   if (Pp->version != Hdr.Version)
      return reject(Err, VCODEC_VP8_REJ_TAG, "version", Hdr.Version);
   if (Pp->show_frame != Hdr.ShowFrame)
      return reject(Err, VCODEC_VP8_REJ_TAG, "show_frame", Hdr.ShowFrame);
   if (Pp->first_part_size != Hdr.FirstPartSize)
      return reject(Err, VCODEC_VP8_REJ_TAG, "first_part_size",
                    Hdr.FirstPartSize);

   /* 7. 关键帧的尺寸以码流为准，DXVA 对不上时拒绝。帧间帧不能改分辨率，DXVA
    * 的宽高只用来算布局。 */
   if (Hdr.KeyFrame != 0u) {
      if (Pp->width != Hdr.Width)
         return reject(Err, VCODEC_VP8_REJ_DIMENSION, "width", Hdr.Width);
      if (Pp->height != Hdr.Height)
         return reject(Err, VCODEC_VP8_REJ_DIMENSION, "height", Hdr.Height);
   }

   /* 8. 表面：当前表面必须有原生缓冲；帧间帧三个参考里号有效（小于 0x7F）的
    * 同样核。号 0x7F 是 DXVA 的"无效"，不拒绝，映像里填当前帧。 */
   if (surf_ok(In, Pp->CurrPic.Index7Bits) == 0u)
      return reject(Err, VCODEC_VP8_REJ_SURFACE, "CurrPic.Index7Bits",
                    Pp->CurrPic.Index7Bits);
   if (Hdr.KeyFrame == 0u) {
      if (Pp->lst_fb_idx.Index7Bits < 0x7Fu &&
          surf_ok(In, Pp->lst_fb_idx.Index7Bits) == 0u)
         return reject(Err, VCODEC_VP8_REJ_SURFACE, "lst_fb_idx",
                       Pp->lst_fb_idx.Index7Bits);
      if (Pp->gld_fb_idx.Index7Bits < 0x7Fu &&
          surf_ok(In, Pp->gld_fb_idx.Index7Bits) == 0u)
         return reject(Err, VCODEC_VP8_REJ_SURFACE, "gld_fb_idx",
                       Pp->gld_fb_idx.Index7Bits);
      if (Pp->alt_fb_idx.Index7Bits < 0x7Fu &&
          surf_ok(In, Pp->alt_fb_idx.Index7Bits) == 0u)
         return reject(Err, VCODEC_VP8_REJ_SURFACE, "alt_fb_idx",
                       Pp->alt_fb_idx.Index7Bits);
   }

   /* 不拒绝的比对：只报第一个不符的字段，两侧的取值一并给出。 */
   if (Pp->log2_nbr_of_dct_partitions != Hdr.Log2Parts) {
      Mismatch     = "log2_nbr_of_dct_partitions";
      MismatchHdr  = Hdr.Log2Parts;
      MismatchDxva = Pp->log2_nbr_of_dct_partitions;
   } else if (Pp->filter_level != Hdr.FilterLevel) {
      Mismatch     = "filter_level";
      MismatchHdr  = Hdr.FilterLevel;
      MismatchDxva = Pp->filter_level;
   } else if (Pp->filter_type != Hdr.FilterType) {
      Mismatch     = "filter_type";
      MismatchHdr  = Hdr.FilterType;
      MismatchDxva = Pp->filter_type;
   } else if (Pp->sharpness_level != Hdr.Sharpness) {
      Mismatch     = "sharpness_level";
      MismatchHdr  = Hdr.Sharpness;
      MismatchDxva = Pp->sharpness_level;
   } else if (Pp->mb_no_coeff_skip != Hdr.MbNoCoeffSkip) {
      Mismatch     = "mb_no_coeff_skip";
      MismatchHdr  = Hdr.MbNoCoeffSkip;
      MismatchDxva = Pp->mb_no_coeff_skip;
   } else if (Pp->base_qindex != Hdr.YAcQi) {
      Mismatch     = "base_qindex";
      MismatchHdr  = Hdr.YAcQi;
      MismatchDxva = Pp->base_qindex;
   }

   /* 关键帧重建分段图：整个调用方给的块清 0，不只清布局要的部分。 */
   if (Hdr.KeyFrame != 0u)
      memset(In->SegmapCpu, 0, In->SegmapSize);

   vcodec_vp8_probs_pack(Pp, In->ProbCpu);
   vcodec_vp8_img(In, &Hdr, &L, &Img);

   memset(&WErr, 0, sizeof(WErr));
   Ret = vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_VP8, Priv, In->ResvStart,
                             In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return reject_wtab(Err, &WErr);

   if (Out != NULL) {
      Out->Hdr          = Hdr;
      Out->Mismatch     = Mismatch;
      Out->MismatchHdr  = MismatchHdr;
      Out->MismatchDxva = MismatchDxva;
   }

   return VCODEC_VP8_OK;
}
