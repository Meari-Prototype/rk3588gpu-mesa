/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * MPEG-4 Part 2（含 H.263 短头）的量化表、B-VOP 时间比值、寄存器映像与每帧
 * 一次的入口：128 字节辅助缓冲的写出、三个比值的计算、由 DXVA 输入算整份映
 * 像、按次序核对输入并发出写表，入口原因码的短名。
 *
 * 本层不分配内存、不写日志、没有全局可写状态（缺省表是只读的）。量化表一律
 * 光栅次序：硬件按 8x8 行优先读寄存器 61 指向的 128 字节，DXVA 的矩阵按 Z 字
 * 形次序给出，写缓冲前用公共的 vcodec_vdpu121_zigzag 重排。MPP 对次序两处不
 * 一致——自定义矩阵按码流次序原样交（mpg4d_parser.c 的 mpg4d_set_intra_matrix、
 * mpg4d_set_inter_matrix 逐项直抄），缺省表却是光栅次序（hal_m4vd_com.c 的
 * default_intra_matrix、default_inter_matrix）——本库一律取光栅，与缺省表一
 * 致；本机没有自定义量化表的 MPEG-4 码流，上板验证不到。
 */

#include <string.h>

#include "vcodec_mpeg4.h"

/* MPEG-4 Part 2 的缺省量化矩阵，光栅次序，取 MPP hal_m4vd_com.c 的
 * default_intra_matrix、default_inter_matrix（只取常量作事实）。 */
static const uint8_t mpeg4_default_intra[64] = {
   8, 17, 18, 19, 21, 23, 25, 27,
   17, 18, 19, 21, 23, 25, 27, 28,
   20, 21, 22, 23, 24, 26, 28, 30,
   21, 22, 23, 24, 26, 28, 30, 32,
   22, 23, 24, 26, 28, 30, 32, 35,
   23, 24, 26, 28, 30, 32, 35, 38,
   25, 26, 28, 30, 32, 35, 38, 41,
   27, 28, 30, 32, 35, 38, 41, 45,
};

static const uint8_t mpeg4_default_inter[64] = {
   16, 17, 18, 19, 20, 21, 22, 23,
   17, 18, 19, 20, 21, 22, 23, 24,
   18, 19, 20, 21, 22, 23, 24, 25,
   19, 20, 21, 22, 23, 24, 26, 27,
   20, 21, 22, 23, 25, 26, 27, 28,
   21, 22, 23, 24, 26, 27, 28, 30,
   22, 23, 24, 26, 27, 28, 30, 31,
   23, 24, 25, 27, 28, 30, 31, 33,
};

/* 短名表按下标对齐原因码：POINTER 对 REJ_POINTER，余同。 */
static const char *const mpeg4_reason[] = {
   "OK",
   "POINTER",
   "SIZE",
   "VOP_TYPE",
   "TOOL",
   "QUANT",
   "NOT_CODED",
   "QMATRIX",
   "SLICE_COUNT",
   "SLICE_RANGE",
   "SLICE_CHOP",
   "TRB",
   "ALIGN",
   "SURFACE",
   "WTAB",
};

/* 写 128 字节量化表。quant_type = 1 且矩阵交来时按 Z 字形重排（矩阵第 i 项
 * 进光栅的 zigzag[i] 位，字只取低 8 位），否则写缺省表；两种情形帧内第 0 项
 * 都强制 8——MPEG-4 的量化矩阵扩展不传帧内第 0 项，MPP 的
 * mpg4d_set_intra_matrix 同此强制。合规性（quant_type = 1 必须交矩阵、两张
 * 标志都为 1）由入口判，这里不判。Pp 或 Out 为 NULL 时什么也不做。 */
void
vcodec_mpeg4_qtable (const DXVA_PicParams_MPEG4_PART2 *Pp, const DXVA_QmatrixData *Qm,
                     uint8_t Out[VCODEC_MPEG4_QTABLE_SIZE])
{
   if (Pp == NULL || Out == NULL)
      return;

   if (Pp->quant_type && Qm != NULL) {
      for (uint32_t i = 0; i < 64u; i++) {
         Out[vcodec_vdpu121_zigzag[i]] = (uint8_t)Qm->Qmatrix[0][i];
         Out[64u + vcodec_vdpu121_zigzag[i]] = (uint8_t)Qm->Qmatrix[1][i];
      }
   } else {
      memcpy(Out, mpeg4_default_intra, 64u);
      memcpy(Out + 64u, mpeg4_default_inter, 64u);
   }
   Out[0] = 8;
}

/* B-VOP 的三个时间比值，算式照 MPP hal_m4vd_vdpu2.c 的
 * vdpu2_mpg4d_setup_regs_by_syntax B-VOP 一支：
 *   D0  = (TRB << 27 + (TRD − 1)) / TRD
 *   D1  = ((2·TRB + 1) << 27 + 2·TRD) / (2·TRD + 1)
 *   Dm1 = ((2·TRB − 1) << 27 + 2·(TRD − 1)) / (2·TRD − 1)
 * MPP 的 MPP_DIV 是截断除法（mpp_common.h），向上取整的效果来自分子里的
 * (TRD − 1) 等项。中间值用 64 位：左移 27 位后分子可达 2^60，32 位会回绕。
 * 调用方保证 0 < Trb < Trd（入口拒绝其余取值——比值装不进 27 位字段），
 * 前提不成立时三个出参全写 0，避免除零。 */
void
vcodec_mpeg4_trb_ratios (uint32_t Trb, uint32_t Trd, uint32_t *D0, uint32_t *Dm1, uint32_t *D1)
{
   uint64_t trb = Trb;
   uint64_t trd = Trd;

   if (D0)
      *D0 = 0;
   if (Dm1)
      *Dm1 = 0;
   if (D1)
      *D1 = 0;
   if (trb == 0 || trd == 0 || trb >= trd)
      return;

   if (D0)
      *D0 = (uint32_t)(((trb << 27) + (trd - 1)) / trd);
   if (D1)
      *D1 = (uint32_t)((((2u * trb + 1u) << 27) + 2u * trd) / (2u * trd + 1u));
   if (Dm1)
      *Dm1 = (uint32_t)((((2u * trb - 1u) << 27) + 2u * (trd - 1u)) / (2u * trd - 1u));
}

/* 按表面号取原生缓冲地址。入口已核对过表面号（REJ_SURFACE），越界当作没有
 * 这块缓冲返回 0，映像函数不读表外。 */
static uint32_t
surf_luma (const VCODEC_MPEG4_BUILD_IN *In, uint32_t Index)
{
   if (Index >= VCODEC_VDPU121_MAX_SURFACES)
      return 0;
   return In->Surfaces[Index].Luma;
}

/* 寄存器 136 的 PREV_PIC_TYPE：参考表面最近解进的是 P 型 VOP（VopType == 1）
 * 时写 1。前端按表面号记 VopType，本库只读；VopType 为 2（B）的表面作参考
 * 不会出现（B-VOP 不作参考），按 == 1 判得 0。号越界返回 0，同 surf_luma。 */
static uint32_t
surf_prev_pic (const VCODEC_MPEG4_BUILD_IN *In, uint32_t Index)
{
   if (Index >= VCODEC_VDPU121_MAX_SURFACES)
      return 0;
   return (In->Surfaces[Index].VopType == 1u) ? 1u : 0u;
}

/*
 * 由 DXVA 输入算寄存器映像。次序：先 img_init 写公共段与宏块数，再写本格式
 * 的图像层（寄存器 50、51、52）、插值系数（59、153）、码流与缓冲地址（61、
 * 62、63、64）、宽高余数与场序（120）、码流起始位与图像层标志（122）、参考
 * 选择（131、134、135、148）、矢量精度（136）与 B-VOP 比值（137～139）。
 *
 * 映像是纯函数，假定输入已经入口核对过（指针、VOP 类型、工具位、量化、尺寸、
 * 量化矩阵、片表、B-VOP 比值、对齐、表面都合法），不出错、没有拒绝出口；对
 * 空指针与没有片只做不崩溃的处理，不写映像。
 */
void
vcodec_mpeg4_img (const VCODEC_MPEG4_BUILD_IN *In, const VCODEC_VDPU121_LAYOUT *L,
                  VCODEC_VDPU121_IMG *Img)
{
   const DXVA_PicParams_MPEG4_PART2 *Pp;
   const DXVA_SliceInfo *Slice;
   uint32_t H263, Type, B, Base, StartBit, Cur, Fwd, Bwd, Prev, Fcf, Fcb, Rnd;
   uint32_t D0, Dm1, D1;

   /* 输入已核对过；这里只挡空指针与没有片的输入，不写映像。 */
   if (Img == NULL || In == NULL || In->Pp == NULL ||
       In->Slices == NULL || In->SliceCount == 0u || L == NULL)
      return;

   Pp = In->Pp;
   Slice = &In->Slices[0];
   H263 = Pp->short_video_header ? 1u : 0u;
   vcodec_vdpu121_img_init(Img, H263 ? VDPU121_DEC_MODE_H263 : VDPU121_DEC_MODE_MPEG4, L);

   /* VOP 类型：0 I、1 P、2 B；3（S-VOP）入口已拒绝，到这里只剩三种。H.263
    * 短头没有 B-VOP，入口对短头的 Type 2 报 VOP_TYPE，所以下面的 B 分支在短
    * 头不可达；若把它放进来，134、135 会按后向参考取地址，与短头"134、135
    * 写当前帧"的写法不一致，入口必须拒绝这一组合。 */
   Type = Pp->vop_coding_type;

   /*
    * 宏块数据起点：dwSliceDataLocation 是片数据在码流缓冲里的字节偏移，
    * bStartCodeBitOffset 与 wMBbitOffset 是片内自片头起的位偏移，三者相加得
    * 第一片宏块数据的绝对位号。MPP 的码流位置由解析器消耗的位数算出
    * （hal_m4vd_vdpu2.c 的 consumed_bytes_align、start_bit_offset、
    * left_bytes），DXVA 规范没有写码流缓冲从哪里起，这个算式按 DXVA_SliceInfo
    * 的通用语义推断，上板由解码探针检验：硬件要 8 字节对齐的基地址（寄存器
    * 64）加 64 位窗口内的起始位（寄存器 122），长度从基准算到缓冲末尾（寄存
    * 器 51）。
    */
   B = Slice->dwSliceDataLocation * 8u + Slice->bStartCodeBitOffset +
       Slice->wMBbitOffset;
   Base = (B >> 3) & ~7u;
   StartBit = B - Base * 8u;

   /* 寄存器 50：关去块（两种格式相同，MPP 两支都写 filtering_dis）。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(50)] =
      VDPU121_FIELD(VDPU121_R50_FILTERING_DIS, 1u);

   /* 寄存器 51：码流长度从 8 字节对齐的基准算到缓冲末尾；INIT_QP 用 vop_quant
    * （MPP 两支同此）。长度入口已核过不越界（SLICE_RANGE）。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(51)] =
      VDPU121_FIELD(VDPU121_R51_STREAM_LEN, In->StreamLength - Base) |
      VDPU121_FIELD(VDPU121_R51_INIT_QP, Pp->vop_quant);

   /* 寄存器 52：错误隐藏起点 0 号宏块、预取阈值 1，MPP 两支相同。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(52)] =
      VDPU121_FIELD(VDPU121_R52_APF_THRESHOLD, 1u);

   /* 寄存器 59、153：MPEG-4 的四分之一像素插值系数 −1、3、−6、20，两种格式
    * 相同（MPP 的 H.263 一支写同一组）；10 位有符号字段先转 uint32_t 再按字
    * 段宽截断，即补码低位。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(59)] =
      VDPU121_FIELD(VDPU121_R59_M4_PFLT_TAP0, (uint32_t)(int32_t)-1) |
      VDPU121_FIELD(VDPU121_R59_M4_PFLT_TAP1, 3u) |
      VDPU121_FIELD(VDPU121_R59_M4_PFLT_TAP2, (uint32_t)(int32_t)-6);
   Img->R[VCODEC_VDPU121_IMG_INDEX(153)] =
      VDPU121_FIELD(VDPU121_R153_M4_PFLT_TAP3, 20u);

   /* 寄存器 63、64：输出亮度地址与码流基地址。 */
   Cur = surf_luma(In, Pp->wDecodedPictureIndex);
   Img->R[VCODEC_VDPU121_IMG_INDEX(63)] = Cur;
   Img->R[VCODEC_VDPU121_IMG_INDEX(64)] = In->StreamGpu + Base;

   /*
    * 寄存器 57：图像类型各位。pic_inter_e 非帧内（MPEG-4 的 P 与 B、H.263 的
    * P）；pic_b_e、write_mvs_e、pic_interlace_e 只在 MPEG-4 写——H.263 短头
    * 没有 B-VOP 与场自适应，MPP 的 H.263 一支不写这几位，写运动矢量的开关也
    * 不开（H.263 的运动矢量只画在帧存里，没有直接模式缓冲）。
    */
   Img->R[VCODEC_VDPU121_IMG_INDEX(57)] |=
      VDPU121_FIELD(VDPU121_R57_PIC_INTER_E, (Type != 0u) ? 1u : 0u);
   if (!H263) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(57)] |=
         VDPU121_FIELD(VDPU121_R57_PIC_B_E, (Type == 2u) ? 1u : 0u) |
         VDPU121_FIELD(VDPU121_R57_WRITE_MVS_E, (Type == 1u) ? 1u : 0u) |
         VDPU121_FIELD(VDPU121_R57_PIC_INTERLACE_E, Pp->interlaced);
   }

   /*
    * 寄存器 61、62：量化表与直接模式运动矢量缓冲。H.263 短头不用这两样（短
    * 头固定 8x8 量化、没有直接模式），MPP 的 H.263 一支不写，映像保持 0。
    * 量化表三种 VOP 都写（与 MPEG-4 的 P-VOP 同一写法，硬件每幅图都读表）。
    */
   if (!H263) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(61)] = In->QtableGpu;
      Img->R[VCODEC_VDPU121_IMG_INDEX(62)] = In->DirectMvGpu;
   }

   /*
    * 寄存器 120：MPEG-4 写顶场先（只在隔行时有效，逐行清 0）；H.263 写宽高
    * 对 16 的余数——短头的图像尺寸可以不是 16 的倍数，硬件按余数补边（MPP 的
    * H.263 一支同此）。MPEG-4 一支不写余数：DXVA 不给 DivX 版本，没有按版本
    * 开关余数的依据。
    */
   if (H263) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(120)] |=
         VDPU121_FIELD(VDPU121_R120_M4_MB_WIDTH_OFF, Pp->vop_width & 15u) |
         VDPU121_FIELD(VDPU121_R120_M4_MB_HEIGHT_OFF, Pp->vop_height & 15u);
   } else {
      Img->R[VCODEC_VDPU121_IMG_INDEX(120)] |=
         VDPU121_FIELD(VDPU121_R120_M4_TOPFIELDFIRST_E,
                       Pp->interlaced ? Pp->top_field_first : 0u);
   }

   /*
    * 寄存器 122：MPEG-4 写 vop_time_increment_resolution、intra_dc_vlc_thr、
    * quant_type 与同步标记；H.263 短头只写同步标记与起始位——DXVA 规范说短
    * 头时 vop_time_increment_resolution 应为 0，写 0 不信入参。起始位是宏块数据起点在 64 位窗口内的位号。
    */
   if (H263) {
      Img->R[VCODEC_VDPU121_IMG_INDEX(122)] =
         VDPU121_FIELD(VDPU121_R122_M4_SYNC_MARKERS_EN, 1u) |
         VDPU121_FIELD(VDPU121_R122_M4_STREAM_START_BIT, StartBit);
   } else {
      Img->R[VCODEC_VDPU121_IMG_INDEX(122)] =
         VDPU121_FIELD(VDPU121_R122_M4_VOP_TIME_INCR,
                       Pp->vop_time_increment_resolution) |
         VDPU121_FIELD(VDPU121_R122_M4_INTRADC_VLC_THR, Pp->intra_dc_vlc_thr) |
         VDPU121_FIELD(VDPU121_R122_M4_QUANT_TYPE_1_EN, Pp->quant_type) |
         VDPU121_FIELD(VDPU121_R122_M4_SYNC_MARKERS_EN, 1u) |
         VDPU121_FIELD(VDPU121_R122_M4_STREAM_START_BIT, StartBit);
   }

   /*
    * 参考选择：前向参考进 131、148（顶、底场来源），后向参考进 134、135。
    * I-VOP 不读参考（DXVA 规范：I-VOP 的两个参考号必须是 0xFFFF），四个寄存
    * 器都写当前帧；P-VOP 的后向寄存器写当前帧（与 MPEG-2 的 P 图同一写法，
    * 不留地址 0）；B-VOP 三个寄存器都按号取。H.263 没有 B-VOP，前向寄存器
    * P-VOP 取前向参考、I-VOP 写当前帧（MPP 的 H.263 一支同此，缺参考填当前
    * 帧）。
    */
   Fwd = (Type != 0u) ? surf_luma(In, Pp->wForwardRefPictureIndex) : Cur;
   Bwd = (Type == 2u) ? surf_luma(In, Pp->wBackwardRefPictureIndex) : Cur;
   Img->R[VCODEC_VDPU121_IMG_INDEX(131)] = Fwd;
   Img->R[VCODEC_VDPU121_IMG_INDEX(148)] = Fwd;
   Img->R[VCODEC_VDPU121_IMG_INDEX(134)] = Bwd;
   Img->R[VCODEC_VDPU121_IMG_INDEX(135)] = Bwd;

   /*
    * 寄存器 136：矢量精度与上一参考类型。prev_pic_type：MPP 读解析器记下的
    * prev_coding_type，本库没有跨帧状态，按参考表面的 VopType 判——P-VOP 取
    * 前向表面的、B-VOP 取后向表面的、I-VOP 写 0。f_code：I-VOP 硬件不读运动
    * 矢量仍要合法值，写 1；P-VOP 前向四个半字节取 vop_fcode_forward；B-VOP
    * 前向取 vop_fcode_forward、后向取 vop_fcode_backward。rounding：B-VOP 的
    * 舍入由硬件按直接模式固定，不取码流的 vop_rounding_type。H.263 短头：
    * rounding 写 0，f_code 前向写 1（MPP 的 H.263 一支同此），后向与四分之一
    * 样本、交替扫描不写。
    */
   if (H263) {
      Prev = (Type == 1u) ? surf_prev_pic(In, Pp->wForwardRefPictureIndex) : 0u;
      Img->R[VCODEC_VDPU121_IMG_INDEX(136)] =
         VDPU121_FIELD(VDPU121_R136_M4_PREV_PIC_TYPE, Prev) |
         VDPU121_FIELD(VDPU121_R136_M4_FCODE_FWD_VER, 1u) |
         VDPU121_FIELD(VDPU121_R136_M4_FCODE_FWD_HOR, 1u);
   } else {
      if (Type == 1u)
         Prev = surf_prev_pic(In, Pp->wForwardRefPictureIndex);
      else if (Type == 2u)
         Prev = surf_prev_pic(In, Pp->wBackwardRefPictureIndex);
      else
         Prev = 0u;
      Fcf = (Type == 0u) ? 1u : Pp->vop_fcode_forward;
      Fcb = (Type == 2u) ? Pp->vop_fcode_backward : 0u;
      Rnd = (Type == 2u) ? 0u : Pp->vop_rounding_type;
      Img->R[VCODEC_VDPU121_IMG_INDEX(136)] =
         VDPU121_FIELD(VDPU121_R136_M4_PREV_PIC_TYPE, Prev) |
         VDPU121_FIELD(VDPU121_R136_M4_ROUNDING, Rnd) |
         VDPU121_FIELD(VDPU121_R136_M4_QUARTER_SAMPLE, Pp->quarter_sample) |
         VDPU121_FIELD(VDPU121_R136_M4_FCODE_BWD_VER, Fcb) |
         VDPU121_FIELD(VDPU121_R136_M4_FCODE_BWD_HOR, Fcb) |
         VDPU121_FIELD(VDPU121_R136_M4_FCODE_FWD_VER, Fcf) |
         VDPU121_FIELD(VDPU121_R136_M4_FCODE_FWD_HOR, Fcf) |
         VDPU121_FIELD(VDPU121_R136_M4_ALT_SCAN_FLAG_E,
                       Pp->alternate_vertical_scan_flag);
   }

   /*
    * 寄存器 137～139：B-VOP 的三个时间比值，DXVA 的 TRB[0]、TRD[0]（渐进
    * B-VOP 只用第 0 对，规范原文）。H.263 短头没有 B-VOP，不写。
    */
   if (!H263 && Type == 2u) {
      vcodec_mpeg4_trb_ratios(Pp->TRB[0], Pp->TRD[0], &D0, &Dm1, &D1);
      Img->R[VCODEC_VDPU121_IMG_INDEX(137)] = D0;
      Img->R[VCODEC_VDPU121_IMG_INDEX(138)] = Dm1;
      Img->R[VCODEC_VDPU121_IMG_INDEX(139)] = D1;
   }
}

/* 出一个原因码，并填字段名与取值。入口开头把 Reg 与 SubCode 清 0，这两个只
 * 在写表拒绝里由 reject_wtab 填。 */
static uint32_t
reject (VCODEC_MPEG4_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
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
reject_wtab (VCODEC_MPEG4_ERROR *Err, const VCODEC_WTAB_ERROR *WErr)
{
   if (Err != NULL) {
      Err->Reg     = WErr->Reg;
      Err->SubCode = WErr->Code;
   }
   return reject(Err, VCODEC_MPEG4_REJ_WTAB, WErr->Field, WErr->Value);
}

/* 表面号在表内且这一号有原生缓冲。入口按这个判当前与参考表面；越界与 0 地址
 * 都在这里拒绝，映像函数不再判。 */
static uint32_t
surf_ok (const VCODEC_MPEG4_BUILD_IN *In, uint32_t Index)
{
   return (Index < VCODEC_VDPU121_MAX_SURFACES && In->Surfaces[Index].Luma != 0u)
              ? 1u : 0u;
}

/*
 * 每帧一次的入口。判定次序（每条填原因码、字段名与取值）：
 *
 * 1. 指针：In、Pp、Slices、Surfaces、Priv 依次核，空的报 POINTER，字段名写
 *    空的那个参数；MPEG-4（非短头）时 QtableCpu 为空报同一码（H.263 不用量
 *    化表，空的不算）。
 * 2. vop_coded 为 0（N-VOP）报 NOT_CODED：N-VOP 不起作业，由调用方拷前向参
 *    考。
 * 3. vop_coding_type 为 3（S-VOP），或短头时为 2（B）报 VOP_TYPE。
 * 4. MPEG-4 的 sprite_enable、data_partitioned、reversible_vlc、
 *    reduced_resolution_vop_enable 任一非 0 报 TOOL，字段名是第一个非 0 的
 *    那个：硬件没有对应的寄存器写法。
 * 5. vop_quant 不在 1～31 报 QUANT。
 * 6. vop_width、vop_height 交 vcodec_vdpu121_layout，越界报 SIZE，字段名按
 *    宽或高是 pic.width、pic.height，取值是像素数。
 * 7. MPEG-4 且 quant_type 为 1 时，Qm 为空或 bNewQmatrix[0]、[1] 有 0 报
 *    QMATRIX：规范要求每幅图显式交两张亮度矩阵，库没有跨帧状态。
 * 8. 片表：片数为 0 报 SLICE_COUNT；逐片核 wBadSliceChopping 报 SLICE_CHOP；
 *    第一片的 bStartCodeBitOffset 大于 7、宏块数据起点 B / 8 已达到或越过
 *    StreamLength、或某片的末尾（位置加位长向上取整到字节）越过 StreamLength
 *    报 SLICE_RANGE。
 * 9. B-VOP 的 TRD[0] 为 0、TRB[0] 为 0 或 TRB[0] 不小于 TRD[0] 报 TRB：比值
 *    装不进 27 位字段，MPP 的 2·time_bp − 1 在 32 位无符号下回绕。
 * 10. 码流地址不是 8 字节对齐；MPEG-4 时量化表或直接模式缓冲地址不是 64 字节
 *    对齐，报 ALIGN。
 * 11. 当前表面、P 与 B 的前向、B 的后向表面号不小于 128 或没有原生缓冲报
 *    SURFACE。I-VOP 的参考号是 DXVA 的 0xFFFF（"没有这个参考"），不取表；
 *    H.263 没有 B-VOP，只核当前与前向。
 * 12. 发出失败报 WTAB，SubCode 与 Reg 取核对层的出参。
 *
 * 全部通过后算布局、写量化表（H.263 不写）、算映像、发出写表，成功时才填出
 * 参的格式号与本帧 VopType：拒绝与发给硬件失败都不改调用方的出参。量化表写
 * 在发出之前：作业不提交时作业槽的辅助块不会进硬件，写了也无害。
 */
uint32_t
vcodec_mpeg4_build (const VCODEC_MPEG4_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                    VCODEC_MPEG4_BUILD_OUT *Out, VCODEC_MPEG4_ERROR *Err)
{
   const DXVA_PicParams_MPEG4_PART2 *Pp;
   VCODEC_VDPU121_LAYOUT L;
   VCODEC_VDPU121_IMG    Img;
   VCODEC_WTAB_ERROR     WErr;
   uint64_t              B;
   uint32_t              H263, Type, Width, Height, Ret;
   uint16_t              Format;

   if (Err != NULL) {
      Err->Code    = VCODEC_MPEG4_OK;
      Err->Field   = NULL;
      Err->Value   = 0u;
      Err->Reg     = 0u;
      Err->SubCode = 0u;
   }

   /* 1. 指针 */
   if (In == NULL)
      return reject(Err, VCODEC_MPEG4_REJ_POINTER, "in", 0u);
   if (In->Pp == NULL)
      return reject(Err, VCODEC_MPEG4_REJ_POINTER, "pp", 0u);
   if (In->Slices == NULL)
      return reject(Err, VCODEC_MPEG4_REJ_POINTER, "slices", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_MPEG4_REJ_POINTER, "surfaces", 0u);
   if (Priv == NULL)
      return reject(Err, VCODEC_MPEG4_REJ_POINTER, "priv", 0u);

   Pp = In->Pp;
   H263 = Pp->short_video_header ? 1u : 0u;
   if (!H263 && In->QtableCpu == NULL)
      return reject(Err, VCODEC_MPEG4_REJ_POINTER, "qtable_cpu", 0u);

   /* 2～3. N-VOP 与 VOP 类型 */
   Type = Pp->vop_coding_type;
   if (Pp->vop_coded == 0u)
      return reject(Err, VCODEC_MPEG4_REJ_NOT_CODED, "pp.vop_coded",
                    Pp->vop_coded);
   if (Type == 3u || (H263 && Type == 2u))
      return reject(Err, VCODEC_MPEG4_REJ_VOP_TYPE, "pp.vop_coding_type",
                    Pp->vop_coding_type);

   /* 4. 硬件没有寄存器写法的工具位，只在 MPEG-4 判（短头没有这些头）。 */
   if (!H263) {
      if (Pp->sprite_enable != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_TOOL, "pp.sprite_enable",
                       Pp->sprite_enable);
      if (Pp->data_partitioned != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_TOOL, "pp.data_partitioned",
                       Pp->data_partitioned);
      if (Pp->reversible_vlc != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_TOOL, "pp.reversible_vlc",
                       Pp->reversible_vlc);
      if (Pp->reduced_resolution_vop_enable != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_TOOL,
                       "pp.reduced_resolution_vop_enable",
                       Pp->reduced_resolution_vop_enable);
   }

   /* 5. 量化 */
   if (Pp->vop_quant < 1u || Pp->vop_quant > 31u)
      return reject(Err, VCODEC_MPEG4_REJ_QUANT, "pp.vop_quant",
                    Pp->vop_quant);

   /* 6. 尺寸 */
   Width  = Pp->vop_width;
   Height = Pp->vop_height;
   if (vcodec_vdpu121_layout(Width, Height, &L) != VCODEC_VDPU121_OK) {
      if (Width < VCODEC_VDPU121_MIN_DIM || Width > VCODEC_VDPU121_MAX_WIDTH)
         return reject(Err, VCODEC_MPEG4_REJ_SIZE, "pic.width", Width);
      return reject(Err, VCODEC_MPEG4_REJ_SIZE, "pic.height", Height);
   }

   /* 7. 量化矩阵：MPEG-4 的 quant_type = 1 必须每帧显式交两张亮度矩阵。 */
   if (!H263 && Pp->quant_type == 1u) {
      if (In->Qm == NULL)
         return reject(Err, VCODEC_MPEG4_REJ_QMATRIX, "qm", 0u);
      if (In->Qm->bNewQmatrix[0] == 0u)
         return reject(Err, VCODEC_MPEG4_REJ_QMATRIX, "qm.bNewQmatrix[0]", 0u);
      if (In->Qm->bNewQmatrix[1] == 0u)
         return reject(Err, VCODEC_MPEG4_REJ_QMATRIX, "qm.bNewQmatrix[1]", 0u);
   }

   /* 8. 片表：硬件从第一片的起始码顺序往下解，片表只用来求宏块数据起点与
    * 码流末尾；片被切开、起始位越界、起点或片末越过码流都拒绝。 */
   if (In->SliceCount == 0u)
      return reject(Err, VCODEC_MPEG4_REJ_SLICE_COUNT, "slice_count", 0u);

   for (uint32_t i = 0u; i < In->SliceCount; i++) {
      const DXVA_SliceInfo *Si = &In->Slices[i];

      if (Si->wBadSliceChopping != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_SLICE_CHOP,
                       "slice.bad_slice_chopping", Si->wBadSliceChopping);
   }

   if (In->Slices[0].bStartCodeBitOffset > 7u)
      return reject(Err, VCODEC_MPEG4_REJ_SLICE_RANGE,
                    "slice.start_code_bit_offset",
                    In->Slices[0].bStartCodeBitOffset);

   B = (uint64_t)In->Slices[0].dwSliceDataLocation * 8u +
       In->Slices[0].bStartCodeBitOffset + In->Slices[0].wMBbitOffset;
   if (B / 8u >= (uint64_t)In->StreamLength)
      return reject(Err, VCODEC_MPEG4_REJ_SLICE_RANGE, "slice.mb_bit_offset",
                    In->Slices[0].wMBbitOffset);

   for (uint32_t i = 0u; i < In->SliceCount; i++) {
      const DXVA_SliceInfo *Si = &In->Slices[i];
      uint64_t Tail = (uint64_t)Si->dwSliceDataLocation +
                      ((uint64_t)Si->dwSliceBitsInBuffer + 7u) / 8u;

      if (Tail > (uint64_t)In->StreamLength)
         return reject(Err, VCODEC_MPEG4_REJ_SLICE_RANGE,
                       "slice.data_location", Si->dwSliceDataLocation);
   }

   /* 9. B-VOP 的时间比值前提。 */
   if (!H263 && Type == 2u) {
      if (Pp->TRD[0] == 0u)
         return reject(Err, VCODEC_MPEG4_REJ_TRB, "pp.trd", 0u);
      if (Pp->TRB[0] == 0u)
         return reject(Err, VCODEC_MPEG4_REJ_TRB, "pp.trb", Pp->TRB[0]);
      if (Pp->TRB[0] >= Pp->TRD[0])
         return reject(Err, VCODEC_MPEG4_REJ_TRB, "pp.trb", Pp->TRB[0]);
   }

   /* 10. 对齐 */
   if ((In->StreamGpu & 7u) != 0u)
      return reject(Err, VCODEC_MPEG4_REJ_ALIGN, "stream_gpu", In->StreamGpu);
   if (!H263) {
      if ((In->QtableGpu & 63u) != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_ALIGN, "qtable_gpu",
                       In->QtableGpu);
      if ((In->DirectMvGpu & 63u) != 0u)
         return reject(Err, VCODEC_MPEG4_REJ_ALIGN, "direct_mv_gpu",
                       In->DirectMvGpu);
   }

   /* 11. 表面：当前表面必须有原生缓冲；P 与 B 的前向、B 的后向同样。 */
   if (surf_ok(In, Pp->wDecodedPictureIndex) == 0u)
      return reject(Err, VCODEC_MPEG4_REJ_SURFACE, "pp.decoded_picture_index",
                    Pp->wDecodedPictureIndex);
   if (Type != 0u && surf_ok(In, Pp->wForwardRefPictureIndex) == 0u)
      return reject(Err, VCODEC_MPEG4_REJ_SURFACE, "pp.forward_ref_index",
                    Pp->wForwardRefPictureIndex);
   if (Type == 2u && surf_ok(In, Pp->wBackwardRefPictureIndex) == 0u)
      return reject(Err, VCODEC_MPEG4_REJ_SURFACE, "pp.backward_ref_index",
                    Pp->wBackwardRefPictureIndex);

   /* 12. 量化表（短头不写）→ 映像 → 发出，成功才填出参。布局在尺寸核对里
    * 已算好，一幅作业只用一份 L。 */
   if (!H263)
      vcodec_mpeg4_qtable(Pp, In->Qm, In->QtableCpu);

   vcodec_mpeg4_img(In, &L, &Img);

   Format = H263 ? (uint16_t)VCODEC_WTAB_FMT_H263
                 : (uint16_t)VCODEC_WTAB_FMT_MPEG4;

   memset(&WErr, 0, sizeof(WErr));
   Ret = vcodec_vdpu121_emit(&Img, Format, Priv, In->ResvStart, In->ResvSize,
                             &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return reject_wtab(Err, &WErr);

   if (Out != NULL) {
      Out->Format  = Format;
      Out->VopType = (uint8_t)Type;
   }

   return VCODEC_MPEG4_OK;
}

/* 原因码在短名表内时返回表里的串，未知码返回 "?"。 */
const char *
vcodec_mpeg4_reason_name (uint32_t Code)
{
   if (Code < VCODEC_MPEG4_REJ_TOTAL)
      return mpeg4_reason[Code];
   return "?";
}
