/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * MPEG-1/2 的寄存器映像与每帧一次的入口：模式判定（寄存器 53 的格式号）与
 * 图像层、码流位置、参考选择各位的算式；入口按次序核对输入、把跨帧的量化表
 * 更新到状态副本、算布局与映像、写出量化表、发出写表，只在成功时写回状态。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。映像是纯函
 * 数，假定输入已经入口核对过（指针、模式、图像结构、片表、对齐、表面都合
 * 法），不出错、没有拒绝出口；对空指针与没有片只做不崩溃的处理，不写映像。
 *
 * 算式的依据（写法与两份参考的对照）在
 * rk3588gpu-win/docs/video/decode-regs/legacy/reference.md 与 design.md 的 MPEG-1/2 映像节
 * 与入口节。
 */

#include <string.h>

#include "vcodec_mpeg2.h"
#include "vcodec_wtab.h"

/*
 * 模式与图像层判成寄存器 53 的格式号。DXVA 说明页：wBitstreamPCEelements 对
 * 非 MPEG-2 码流不用且为 0，因此 BOTH 时 PCE 的 picture_structure（bit13:12）
 * 为 0 判 MPEG-1、非 0 判 MPEG-2。Pp 只在 Mode 为 BOTH 时读。
 * Mode 不是三个模式常量之一时入口先拒绝（REJ_MODE），到这里按 MPEG-2 处理，
 * 不产生表外的格式号。
 */
uint32_t
vcodec_mpeg2_dec_mode (uint32_t Mode, const DXVA_PictureParameters *Pp)
{
   if (Mode == VCODEC_MPEG2_MODE_MPEG1)
      return VDPU121_DEC_MODE_MPEG1;
   if (Mode == VCODEC_MPEG2_MODE_BOTH) {
      if (Pp != NULL && ((Pp->wBitstreamPCEelements >> 12) & 3u) == 0u)
         return VDPU121_DEC_MODE_MPEG1;
      return VDPU121_DEC_MODE_MPEG2;
   }
   return VDPU121_DEC_MODE_MPEG2;
}

/* 按表面号取原生缓冲地址。入口已核对过表面号（REJ_SURFACE），越界当作没有
 * 这块缓冲返回 0，映像函数不读表外。 */
static uint32_t
surf_luma (const VCODEC_MPEG2_BUILD_IN *In, uint32_t Index)
{
   if (Index >= VCODEC_VDPU121_MAX_SURFACES)
      return 0;
   return In->Surfaces[Index].Luma;
}

/*
 * 由 DXVA 输入算寄存器映像。次序：先 img_init 写公共段与宏块数，再写本格式
 * 的图像层（寄存器 50、51、52、57）、码流位置（61、63、64）、扫描与 PCE 各位
 * （120、122）、参考（131、134、135、148）与矢量精度（136）。
 *
 * 布局 L 由调用方按帧高算出：场图（bPicStructure 1 或 2）的宏块高按整帧计，
 * 一幅场图一次作业，两场写同一个原生缓冲，底场（bPicStructure 2）的输出地址
 * 加一行的字节数（L->Pitch）。硬件自己从第一片的起始码往下解片头与宏块，库不
 * 用 wMBbitOffset、wQuantizerScaleCode、wNumberMBsInSlice。
 */
void
vcodec_mpeg2_img (const VCODEC_MPEG2_BUILD_IN *In, uint32_t DecMode,
                  const VCODEC_VDPU121_LAYOUT *L, VCODEC_VDPU121_IMG *Img)
{
   const DXVA_PictureParameters *Pp;
   uint32_t FieldPic;
   uint32_t Pce, Fcodes, Loc, Base, End, StreamLen;
   uint32_t IsMpeg1, Intra, Bpred, Cur;
   uint32_t Fwd, Bwd, Ref0, Ref1;
   uint32_t Tff, Alt, Fpfd, Ivlc, Idc, Cmv, Qst, Acc, Fh, Fv, Bh, Bv;

   /* 输入已核对过；这里只挡空指针与没有片的输入，不写映像。 */
   if (Img == NULL || In == NULL || In->Pp == NULL ||
       In->Slices == NULL || In->SliceCount == 0u || L == NULL)
      return;

   Pp = In->Pp;
   vcodec_vdpu121_img_init(Img, DecMode, L);

   /* 场图（bPicStructure 1 顶场、2 底场）的宏块高按整帧计，宏块数在 img_init
    * 里由 L 写进寄存器 120。 */
   FieldPic = (Pp->bPicStructure != 3u) ? 1u : 0u;

   IsMpeg1 = (DecMode == VDPU121_DEC_MODE_MPEG1) ? 1u : 0u;
   Intra = Pp->bPicIntra ? 1u : 0u;
   Bpred = Pp->bPicBackwardPrediction ? 1u : 0u;
   Pce = Pp->wBitstreamPCEelements;
   Fcodes = Pp->wBitstreamFcodes;

   /* 寄存器 50：关后处理（去块与 advanced 预测），两份参考相同。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(50)] =
      VDPU121_FIELD(VDPU121_R50_FILTERING_DIS, 1u);

   /* 寄存器 51：码流长度从第一片位置按 8 字节对齐的基准算到各片末尾的最大
    * 值（DXVA 的第一片不一定在缓冲偏移 0）；INIT_QP 用量化表初值，两份参考
    * 相同。 */
   Loc = In->Slices[0].dwSliceDataLocation;
   Base = Loc & ~7u;
   End = 0u;
   for (uint32_t i = 0; i < In->SliceCount; i++) {
      uint32_t Tail = In->Slices[i].dwSliceDataLocation +
                      In->Slices[i].dwSliceBitsInBuffer / 8u;
      if (Tail > End)
         End = Tail;
   }
   StreamLen = End - Base;
   Img->R[VCODEC_VDPU121_IMG_INDEX(51)] =
      VDPU121_FIELD(VDPU121_R51_STREAM_LEN, StreamLen) |
      VDPU121_FIELD(VDPU121_R51_INIT_QP, 1u);

   /* 寄存器 52：错误隐藏从 0 号宏块起，预取阈值 8，两份参考相同。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(52)] =
      VDPU121_FIELD(VDPU121_R52_APF_THRESHOLD, 8u);

   /*
    * 寄存器 57：图像类型各位。
    * - pic_interlace_e：DXVA 不给 progressive_sequence，按 progressive_frame
    *   （PCE bit3）与 bPicStructure 推断——MPEG-2 时 progressive_frame 为 0
    *   或场图写 1，MPEG-1 时为 0（MPEG-1 没有隔行）。
    * - pic_fieldmode_e：场图；pic_topfield_e：顶场；pic_b_e：B 图；
    *   pic_inter_e：非 I 图。参考选择与场序见下面寄存器 131～148 一段。
    */
   uint32_t Interlace = 0u;
   if (!IsMpeg1) {
      uint32_t ProgressiveFrame = (Pce >> 3) & 1u;
      if (ProgressiveFrame == 0u || FieldPic)
         Interlace = 1u;
   }
   Img->R[VCODEC_VDPU121_IMG_INDEX(57)] |=
      VDPU121_FIELD(VDPU121_R57_PIC_INTERLACE_E, Interlace) |
      VDPU121_FIELD(VDPU121_R57_PIC_FIELDMODE_E, FieldPic) |
      VDPU121_FIELD(VDPU121_R57_PIC_B_E, Bpred) |
      VDPU121_FIELD(VDPU121_R57_PIC_INTER_E, Intra ? 0u : 1u) |
      VDPU121_FIELD(VDPU121_R57_PIC_TOPFIELD_E,
                    (Pp->bPicStructure == 1u) ? 1u : 0u);

   /* 寄存器 61：量化表辅助缓冲（256 字节）的地址。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(61)] = In->QtableGpu;

   /* 寄存器 63：输出亮度地址；底场加一行的字节数（色度隐含在整帧之后）。 */
   Cur = surf_luma(In, Pp->wDecodedPictureIndex);
   Img->R[VCODEC_VDPU121_IMG_INDEX(63)] =
      Cur + ((Pp->bPicStructure == 2u) ? L->Pitch : 0u);

   /* 寄存器 64：码流地址，从第一片位置的 8 字节对齐基准起。 */
   Img->R[VCODEC_VDPU121_IMG_INDEX(64)] = In->StreamGpu + Base;

   /*
    * 寄存器 120 与 122 的 PCE 各位：MPEG-1 的 PCE 为 0（DXVA 说明页），按
    * MPEG-1 的缺省写——frame_pred_frame_dct 为 1，其余位全 0；MPEG-2 直接取
    * PCE 的对应位（intra_dc_precision bit15:14、picture_structure bit13:12、
    * frame_pred_frame_dct bit10、concealment_motion_vectors bit9、q_scale_type
    * bit8、intra_vlc_format bit7、alternate_scan bit6、progressive_frame
    * bit3）。宏块数已由 img_init 写好。
    *
    * 场图的 top_field_first（寄存器 120 bit5）不取 PCE bit11：ISO/IEC 13818-2
    * 第 6.3.10 节规定场图的这一位为 0，它表达不了"这对场哪一场先"，而硬件要的
    * 正是场对的次序——VDPU121 没有色度地址寄存器，底场的色度起始行由硬件按
    * 这一位自己算，写错了亮度对、色度错。MPP 的解析器同样把码流这一位读掉不用，
    * 按自己数的场序写 1 或 0（`ext-src/rockchip-mpp/mpp/codec/dec/m2v/m2vd_parser.c`
    * 第 795-807 行），主线由 `top_field_first` 位加图像结构判"是不是第一场"
    * （`rockchip_vpu2_hw_mpeg2_dec.c` 第 125-148 行）。这里按 DXVA 已经给全的两
    * 项推同一个结论：第一场是顶场就是顶场先（1），第一场是底场就是底场先（0），
    * 第二场取同一场对的同一个值——即"是顶场"与"是第二场"异或。帧图仍取码流
    * 原值（帧图的这一位就是场序，第 6.3.10 节只把场图钉成 0）。
    */
   if (IsMpeg1) {
      Tff = 0u;
      Alt = 0u;
      Fpfd = 1u;
      Ivlc = 0u;
      Idc = 0u;
      Cmv = 0u;
      Qst = 0u;
   } else {
      Tff = FieldPic ? (((Pp->bPicStructure == 1u) ? 1u : 0u) ^
                        ((Pp->bSecondField != 0u) ? 1u : 0u))
                     : ((Pce >> 11) & 1u);
      Alt = (Pce >> 6) & 1u;
      Fpfd = (Pce >> 10) & 1u;
      Ivlc = (Pce >> 7) & 1u;
      Idc = (Pce >> 14) & 3u;
      Cmv = (Pce >> 9) & 1u;
      Qst = (Pce >> 8) & 1u;
   }
   Img->R[VCODEC_VDPU121_IMG_INDEX(120)] |=
      VDPU121_FIELD(VDPU121_R120_M2_TOPFIELDFIRST_E, Tff) |
      VDPU121_FIELD(VDPU121_R120_M2_ALT_SCAN_E, Alt);
   Img->R[VCODEC_VDPU121_IMG_INDEX(122)] =
      VDPU121_FIELD(VDPU121_R122_M2_FRAME_PRED_DCT, Fpfd) |
      VDPU121_FIELD(VDPU121_R122_M2_INTRA_VLC_TAB, Ivlc) |
      VDPU121_FIELD(VDPU121_R122_M2_INTRA_DC_PREC, Idc) |
      VDPU121_FIELD(VDPU121_R122_M2_CON_MV_E, Cmv) |
      VDPU121_FIELD(VDPU121_R122_M2_QSCALE_TYPE, Qst) |
      VDPU121_FIELD(VDPU121_R122_M2_STRM_START_BIT, (Loc & 7u) * 8u);

   /*
    * 参考选择（寄存器 131、148 前向，134、135 后向）：缺失的参考填当前帧。
    * I 图四个参考都是当前帧；帧图与 B 图 131 = 148 = 前向；P 图第二场的场图
    * 分顶底——顶场 131 = 前向、148 = 当前帧，底场 131 = 当前帧、148 = 前向
    * （主线用 TOP_FIELD_FIRST 判第几场，DXVA 直接给 bSecondField，两者等价；
    * I 图的第二场按同一条写，结果四个都是当前帧）。后向参考只有 B 图取
    * wBackwardRefPictureIndex，其余都是当前帧。
    */
   Fwd = Intra ? Cur : surf_luma(In, Pp->wForwardRefPictureIndex);
   Bwd = Bpred ? surf_luma(In, Pp->wBackwardRefPictureIndex) : Cur;
   if (!Intra && !Bpred && Pp->bSecondField && FieldPic) {
      if (Pp->bPicStructure == 1u) {
         Ref0 = Fwd;
         Ref1 = Cur;
      } else {
         Ref0 = Cur;
         Ref1 = Fwd;
      }
   } else {
      Ref0 = Fwd;
      Ref1 = Fwd;
   }
   Img->R[VCODEC_VDPU121_IMG_INDEX(131)] = Ref0;
   Img->R[VCODEC_VDPU121_IMG_INDEX(148)] = Ref1;
   Img->R[VCODEC_VDPU121_IMG_INDEX(134)] = Bwd;
   Img->R[VCODEC_VDPU121_IMG_INDEX(135)] = Bwd;

   /*
    * 寄存器 136：矢量精度与 f_code。mv_accuracy 两方向 MPEG-2 都为 1，MPEG-1
    * 在 bMVprecisionAndChromaRelation == 2（全像素精度）时都为 0、否则为 1
    * （DXVA 只有这一个相关字段，全像素标志按它推断）。f_code：MPEG-2 依次取
    * wBitstreamFcodes 的四个半字节（前向水平、前向垂直、后向水平、后向垂
    * 直）；MPEG-1 的 f_code 已按 MPEG-2 布局复制好，前向水平与垂直都取
    * bit15:12、后向都取 bit7:4。alt_scan_flag_e 与寄存器 120 的 alt_scan 同
    * 一位，两处都写。
    */
   if (IsMpeg1) {
      Acc = (Pp->bMVprecisionAndChromaRelation == 2u) ? 0u : 1u;
      Fh = (Fcodes >> 12) & 0xFu;
      Fv = Fh;
      Bh = (Fcodes >> 4) & 0xFu;
      Bv = Bh;
   } else {
      Acc = 1u;
      Fh = (Fcodes >> 12) & 0xFu;
      Fv = (Fcodes >> 8) & 0xFu;
      Bh = (Fcodes >> 4) & 0xFu;
      Bv = Fcodes & 0xFu;
   }
   Img->R[VCODEC_VDPU121_IMG_INDEX(136)] =
      VDPU121_FIELD(VDPU121_R136_M2_MV_ACCURACY_BWD, Acc) |
      VDPU121_FIELD(VDPU121_R136_M2_MV_ACCURACY_FWD, Acc) |
      VDPU121_FIELD(VDPU121_R136_M2_FCODE_BWD_VER, Bv) |
      VDPU121_FIELD(VDPU121_R136_M2_FCODE_BWD_HOR, Bh) |
      VDPU121_FIELD(VDPU121_R136_M2_FCODE_FWD_VER, Fv) |
      VDPU121_FIELD(VDPU121_R136_M2_FCODE_FWD_HOR, Fh) |
      VDPU121_FIELD(VDPU121_R136_M2_ALT_SCAN_FLAG_E, Alt);
}

/* 出一个原因码，并填字段名与取值。入口开头把 Reg 与 SubCode 清 0，这两个只
 * 在写表拒绝里由 reject_wtab 填。 */
static uint32_t
reject (VCODEC_MPEG2_ERROR *Err, uint32_t Code, const char *Field,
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
reject_wtab (VCODEC_MPEG2_ERROR *Err, const VCODEC_WTAB_ERROR *WErr)
{
   if (Err != NULL) {
      Err->Reg     = WErr->Reg;
      Err->SubCode = WErr->Code;
   }
   return reject(Err, VCODEC_MPEG2_REJ_WTAB, WErr->Field, WErr->Value);
}

/* 表面号在表内且这一号有原生缓冲。入口按这个判当前与参考表面；越界与 0 地址
 * 都在这里拒绝，映像函数不再判。 */
static uint32_t
surf_ok (const VCODEC_MPEG2_BUILD_IN *In, uint32_t Index)
{
   return (Index < VCODEC_VDPU121_MAX_SURFACES && In->Surfaces[Index].Luma != 0u)
             ? 1u : 0u;
}

/*
 * 每帧一次的入口。判定次序（每条填原因码、字段名与取值）：
 *
 * 1. 指针：In、Pp、Slices、Surfaces、QtableCpu、State、Priv 依次核，空的报
 *    POINTER，字段名写空的那个参数。
 * 2. Mode 不在三个模式常量之内报 MODE。
 * 3. bChromaFormat 不是 1（4:2:0）报 CHROMA：原生布局的色度按 4:2:0 紧跟亮度
 *    （半帧大小），别的色度格式没有对应的读法。
 * 4. bPicStructure 不在 1～3 报 STRUCTURE；MPEG-1 只有帧图，bPicStructure 为
 *    1、2 的场图报同一码。
 * 5. 宽 = (wPicWidthInMBminus1 + 1) × 16、帧高 = (wPicHeightInMBminus1 + 1) ×
 *    16（场图乘 2）交 vcodec_vdpu121_layout；越界报 SIZE，宽度越界时字段名是
 *    pic.width、否则 pic.height，取值是像素数。
 * 6. 片表：片数为 0 报 SLICE_COUNT；逐片核 wBadSliceChopping（SLICE_CHOP）、
 *    bStartCodeBitOffset（START_BIT）、位长是 8 的倍数、片末不越过 StreamLength
 *    与片位置不递减（后三条 SLICE_RANGE，字段名按位长或位置）。
 * 7. 码流地址 8 字节对齐（硬件从 64 位对齐的窗口起读，不足 8 字节的部分由起始
 *    位补），量化表地址 64 字节对齐（推断，与辅助块的大小取整一致），否则
 *    ALIGN。
 * 8. 表面：当前表面号不小于 128 或没有原生缓冲报 SURFACE；P 与 B 图的前向、
 *    B 图的后向同样核。I 图的参考号是 DXVA 的 0xFFFF（"没有这个参考"），不
 *    取表。
 * 9. 发出：写表核对不通过报 WTAB，SubCode 与 Reg 取核对层的出参。
 *
 * 全部通过后把状态复制一份、按本帧的 Qm 更新副本、算映像、把副本抄成量化表、
 * 发出写表，最后才把副本写回 State：拒绝与发给硬件失败都不留痕，下一帧不会沿
 * 用没发出去的矩阵。量化表在发出之前写进 QtableCpu：发出失败时作业槽的辅助块
 * 不会提交，写了也无害。
 */
uint32_t
vcodec_mpeg2_build (const VCODEC_MPEG2_BUILD_IN *In, VCODEC_MPEG2_STATE *State,
                    RKG_VID_SUB_PRIV *Priv, VCODEC_MPEG2_ERROR *Err)
{
   const DXVA_PictureParameters *Pp;
   VCODEC_MPEG2_STATE    Copy;
   VCODEC_VDPU121_LAYOUT L;
   VCODEC_VDPU121_IMG    Img;
   VCODEC_WTAB_ERROR     WErr;
   uint32_t DecMode, FieldPic, Intra, Width, Height, Format;
   uint32_t Prev, Ret, i;

   if (Err != NULL) {
      Err->Code    = VCODEC_MPEG2_OK;
      Err->Field   = NULL;
      Err->Value   = 0u;
      Err->Reg     = 0u;
      Err->SubCode = 0u;
   }

   /* 1. 指针 */
   if (In == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "in", 0u);
   if (In->Pp == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "pp", 0u);
   if (In->Slices == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "slices", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "surfaces", 0u);
   if (In->QtableCpu == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "qtable_cpu", 0u);
   if (State == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "state", 0u);
   if (Priv == NULL)
      return reject(Err, VCODEC_MPEG2_REJ_POINTER, "priv", 0u);

   Pp = In->Pp;

   /* 2～4. 模式、色度、图像结构 */
   if (In->Mode != VCODEC_MPEG2_MODE_MPEG2 &&
       In->Mode != VCODEC_MPEG2_MODE_MPEG1 &&
       In->Mode != VCODEC_MPEG2_MODE_BOTH)
      return reject(Err, VCODEC_MPEG2_REJ_MODE, "mode", In->Mode);

   if (Pp->bChromaFormat != 1u)
      return reject(Err, VCODEC_MPEG2_REJ_CHROMA, "pp.chroma_format",
                    Pp->bChromaFormat);

   if (Pp->bPicStructure != 1u && Pp->bPicStructure != 2u &&
       Pp->bPicStructure != 3u)
      return reject(Err, VCODEC_MPEG2_REJ_STRUCTURE, "pp.pic_structure",
                    Pp->bPicStructure);

   /* 格式号在核过图像结构之后定，下面的尺寸、映像与格式号都按它算。 */
   DecMode = vcodec_mpeg2_dec_mode(In->Mode, Pp);
   FieldPic = (Pp->bPicStructure != 3u) ? 1u : 0u;
   Intra = Pp->bPicIntra ? 1u : 0u;

   if (DecMode == VDPU121_DEC_MODE_MPEG1 && FieldPic)
      return reject(Err, VCODEC_MPEG2_REJ_STRUCTURE, "pp.pic_structure",
                    Pp->bPicStructure);

   /* 5. 尺寸。宽与帧高都从 Pp 算：MPEG-1/2 的宏块固定 16x16，场图按整帧布
    * 局（一幅场图一次作业，两场写同一个原生缓冲）。 */
   Width  = ((uint32_t)Pp->wPicWidthInMBminus1 + 1u) * 16u;
   Height = ((uint32_t)Pp->wPicHeightInMBminus1 + 1u) * 16u;
   if (FieldPic)
      Height *= 2u;

   if (vcodec_vdpu121_layout(Width, Height, &L) != VCODEC_VDPU121_OK) {
      if (Width < VCODEC_VDPU121_MIN_DIM || Width > VCODEC_VDPU121_MAX_WIDTH)
         return reject(Err, VCODEC_MPEG2_REJ_SIZE, "pic.width", Width);
      return reject(Err, VCODEC_MPEG2_REJ_SIZE, "pic.height", Height);
   }

   /* 6. 片表。硬件从第一片的起始码顺序往下解，片表只用来求码流的起止：片被
    * 切开、起始位不为 0、位长不是整字节、片末越过码流、片位置递减都拒绝。 */
   if (In->SliceCount == 0u)
      return reject(Err, VCODEC_MPEG2_REJ_SLICE_COUNT, "slice_count", 0u);

   Prev = In->Slices[0].dwSliceDataLocation;
   for (i = 0u; i < In->SliceCount; i++) {
      const DXVA_SliceInfo *Si = &In->Slices[i];

      if (Si->wBadSliceChopping != 0u)
         return reject(Err, VCODEC_MPEG2_REJ_SLICE_CHOP,
                       "slice.bad_slice_chopping", Si->wBadSliceChopping);
      if (Si->bStartCodeBitOffset != 0u)
         return reject(Err, VCODEC_MPEG2_REJ_START_BIT,
                       "slice.start_code_bit_offset", Si->bStartCodeBitOffset);
      if ((Si->dwSliceBitsInBuffer % 8u) != 0u)
         return reject(Err, VCODEC_MPEG2_REJ_SLICE_RANGE,
                       "slice.bits_in_buffer", Si->dwSliceBitsInBuffer);
      if ((uint64_t)Si->dwSliceDataLocation +
             (uint64_t)(Si->dwSliceBitsInBuffer / 8u) >
          (uint64_t)In->StreamLength)
         return reject(Err, VCODEC_MPEG2_REJ_SLICE_RANGE,
                       "slice.data_location", Si->dwSliceDataLocation);
      if (i != 0u && Si->dwSliceDataLocation < Prev)
         return reject(Err, VCODEC_MPEG2_REJ_SLICE_RANGE,
                       "slice.data_location", Si->dwSliceDataLocation);
      Prev = Si->dwSliceDataLocation;
   }

   /* 7. 对齐 */
   if ((In->StreamGpu & 7u) != 0u)
      return reject(Err, VCODEC_MPEG2_REJ_ALIGN, "stream_gpu", In->StreamGpu);
   if ((In->QtableGpu & 63u) != 0u)
      return reject(Err, VCODEC_MPEG2_REJ_ALIGN, "qtable_gpu", In->QtableGpu);

   /* 8. 表面：当前表面必须有原生缓冲；P 与 B 的前向、B 的后向同样。 */
   if (surf_ok(In, Pp->wDecodedPictureIndex) == 0u)
      return reject(Err, VCODEC_MPEG2_REJ_SURFACE, "pp.decoded_picture_index",
                    Pp->wDecodedPictureIndex);
   if (!Intra && surf_ok(In, Pp->wForwardRefPictureIndex) == 0u)
      return reject(Err, VCODEC_MPEG2_REJ_SURFACE, "pp.forward_ref_index",
                    Pp->wForwardRefPictureIndex);
   if (Pp->bPicBackwardPrediction &&
       surf_ok(In, Pp->wBackwardRefPictureIndex) == 0u)
      return reject(Err, VCODEC_MPEG2_REJ_SURFACE, "pp.backward_ref_index",
                    Pp->wBackwardRefPictureIndex);

   /* 9. 状态副本 → 量化表更新 → 映像 → 写出量化表 → 发出，成功才写回状态。
    * 布局在尺寸核对里已算好（一幅作业只用一份 L）。 */
   Copy = *State;
   vcodec_mpeg2_qm_update(&Copy, In->Qm);

   vcodec_mpeg2_img(In, DecMode, &L, &Img);
   vcodec_mpeg2_qm_write(&Copy, In->QtableCpu);

   Format = (DecMode == VDPU121_DEC_MODE_MPEG1) ? VCODEC_WTAB_FMT_MPEG1
                                                : VCODEC_WTAB_FMT_MPEG2;

   memset(&WErr, 0, sizeof(WErr));
   Ret = vcodec_vdpu121_emit(&Img, (uint16_t)Format, Priv, In->ResvStart,
                             In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return reject_wtab(Err, &WErr);

   *State = Copy;

   return VCODEC_MPEG2_OK;
}
