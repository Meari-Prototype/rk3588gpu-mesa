/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264

/*
 * H.264 编码每一帧的基础段写表。
 *
 * 编码单元没有命令处理器：一次作业就是一张寄存器写表。本文件按一帧的配置、布局
 * 与序列状态算出基础段（0x0280～0x03F4）的取值，按偏移升序追加到调用方的写表；
 * 控制段（0x0030～0x005C）与 HEVC 共用一份写法，在 venc_common_frame.c 里由本
 * 文件调用；OSD 的八个地址不用，按普通值 0 写在这里，OSD 的其余偏移由调优段写。
 * 条目的排序、核对与提交由调用方做。
 *
 * 取值照厂商驱动同名设置的语义（只取事实，代码自写）：
 * - 基础段：语法（H.264、当前帧作参考、带起始码、QP）、尺寸与填充、输入格式、
 *   两个行距、码率的三个寄存器（固定 QP，或按码率出参）、片切分关闭、运动搜索、
 *   语法字段与片头（含去块号与两个偏移）。不作参考的帧（In->NonRef 为 1）把
 *   0x300 的当前帧作参考位与 0x3B0 的 nal_ref_idc 都写 0；IDR 帧例外，NonRef 为 1
 *   也照样写 1 与 3（7.4.1 要求 IDR 的 nal_ref_idc 不为 0）。
 * - 地址：输入三个（NV12 的第二、三笔都是色度起点）、重建写的头与体、参考读的
 *   头与体、缩略帧写与读、码流的四笔。体是头加 FBC 头的长度。帧内帧（IDR 与非
 *   IDR 的 I）不读参考，参考读与缩略帧读都指向本帧，不写 0 地址。
 * - 帧类型：片头的 nal_unit_type 只有 IDR 帧写 5，P 帧与非 IDR 的帧内帧写 1；
 *   slice_type 帧内帧写 2、P 帧写 0；idr_pic_id 只有 IDR 帧写本帧的值，其余写
 *   0xFFFF（7.3.3：只有 IdrPicFlag 为 1 的片头有这个字段）。厂商驱动的 H.264
 *   编码只把 IDR 编成帧内帧（mpp_enc_refs.c 的 is_intra 取 is_idr），非 IDR 的帧内
 *   帧没有厂商写法可照，三个字段按 setup_vepu580_codec 的同名寄存器与上述条款写。
 * - 颜色转换的三组系数与一个偏移在输入是 NV12 时不参与运算，写 0。
 * - 帧内代价的两个阈值与模式判决的开关照厂商按 profile、level 与熵编码给出的
 *   取值，它们与 QP 无关。
 *
 * 运动搜索的粗搜索范围先按 level 给出上限，再按图像尺寸收缩；被搜索的像素范围
 * 不超出硬件的行缓冲（176 × 112 像素）。缓存的划分按厂商的算式，全局运动矢量取
 * 0：行缓冲覆盖整行，RAM 的高度从一行起加，直到覆盖当前搜索窗口或到达容量上限。
 *
 * 本层不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参给出
 * 字段名与取值，由调用方写拒绝原因。
 */

#include "venc_common_frame.h"
#include "venc_h264.h"
#include "venc_wtab.h"
#include "vepu580_regs.h"

/* 粗搜索的行缓冲（像素）：搜索窗口不超出它。 */
#define VENC_H264_ME_WIN_W        176u
#define VENC_H264_ME_WIN_H        112u

/* 粗搜索范围的上限（4 像素块）：水平 44、垂直 28；level 1.0 的垂直只有 12
 * （1b 档也是 12，本库不选它）。 */
#define VENC_H264_ME_BLK_W_MAX    44u
#define VENC_H264_ME_BLK_H_MAX    28u
#define VENC_H264_ME_BLK_H_LOW    12u

/* 细搜索的范围固定 7 × 5（4 像素块）。 */
#define VENC_H264_ME_RME_H        7u
#define VENC_H264_ME_RME_V        5u

/* 粗搜索 RAM 的容量，以每行 4 个字节为单位。 */
#define VENC_H264_ME_RAM_CAP      2464u

/* 粗搜索缓存的高度按一行（一个 4 像素块高）增减。 */
#define VENC_H264_ME_CTU_4H       1u

static const char *const frame_reason[] = {
   "OK",
   "INPUT",
   "TYPE",
   "QP",
   "DEBLOCK",
   "RECN",
   "SEQ",
   "STREAM",
   "ADDRESS",
   "BUFFER",
   "ROI",
   "REFMARK",
};

static uint32_t
reject (VENC_H264_FRAME_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h264_frame_reason_name (uint32_t Code)
{
   if (Code < VENC_H264_FRAME_REJ_TOTAL)
      return frame_reason[Code];
   return "?";
}

/* 追加一条条目。表满时转成本层的原因码，Value 是当时的条目数。 */
static uint32_t
put_entry (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Value, uint32_t IsAddr,
           VENC_H264_FRAME_ERROR *Err)
{
   VENC_WTAB_ERROR Wtab;
   uint32_t        Code;

   if (IsAddr != 0u)
      Code = venc_wtab_add_addr(Priv, Reg, Value, &Wtab);
   else
      Code = venc_wtab_add(Priv, Reg, Value, &Wtab);

   if (Code == VENC_WTAB_OK)
      return VENC_H264_FRAME_OK;

   return reject(Err, VENC_H264_FRAME_REJ_BUFFER, "table", Wtab.Value);
}

/* 追加一条普通值、一条地址值；失败时直接返回原因码。 */
#define PUT_VALUE(Reg, Val)                                              \
   do {                                                                  \
      uint32_t Code_ = put_entry(Priv, (Reg), (Val), 0u, Err);           \
      if (Code_ != VENC_H264_FRAME_OK)                                   \
         return Code_;                                                   \
   } while (0)

#define PUT_ADDR(Reg, Val)                                               \
   do {                                                                  \
      uint32_t Code_ = put_entry(Priv, (Reg), (Val), 1u, Err);           \
      if (Code_ != VENC_H264_FRAME_OK)                                   \
         return Code_;                                                   \
   } while (0)

/*
 * 粗搜索的范围（4 像素块）。H64 是高度按 64 像素对齐后的值：厂商按它算垂直方向
 * 的可用块数。垂直方向的上限按 level 分两档：level 1.0 与 1b 取 12 块，其余档取
 * 28 块（本库的 level 选档不会选到 1b，只判 1.0）。上限之后还要受硬件的行缓冲
 * （176 × 112 像素）与图像高度限制。一帧不超过 49 个宏块时按 Table A-1 选到 1.0，
 * 64×64 与 66×66 就是这种情况。返回水平与垂直的块数。
 */
static void
me_search_range (uint32_t LevelIdc, uint32_t MbsW, uint32_t H64,
                 uint32_t *BlockW, uint32_t *BlockV)
{
   uint32_t W = VENC_H264_ME_BLK_W_MAX;
   uint32_t H = VENC_H264_ME_BLK_H_MAX;

   if (LevelIdc == 10u)
      H = VENC_H264_ME_BLK_H_LOW;

   /* 搜索窗口不超出硬件的行缓冲。 */
   if (VENC_H264_ME_WIN_W < W * 4u)
      W = VENC_H264_ME_WIN_W / 4u;
   if (VENC_H264_ME_WIN_H < H * 4u)
      H = VENC_H264_ME_WIN_H / 4u;

   /* 再按图像本身收缩：水平按宏块数的两倍（取奇数上界），垂直按 64 对齐的高度。 */
   if ((W / 4u) * 2u > (MbsW * 2u + 1u) / 2u)
      W = (MbsW * 2u + 1u) / 2u / 2u * 4u;

   if (H / 4u > H64 / 128u * 4u)
      H = H64 / 128u * 16u;

   *BlockW = W / 4u;
   *BlockV = H / 4u;
}

/*
 * 粗搜索缓存的划分。全局运动矢量取 0 时行缓冲覆盖整行，宽度是按 64 像素对齐的
 * 宽除以 64；RAM 的高度从一行起加，直到覆盖当前搜索窗口或到达 2464 项的容量，
 * RAM 的宽度是已放下的行（每行 Linebuf 列）加首行的窗口宽度。
 */
static void
me_cache (uint32_t SrchW, uint32_t SrchH, uint32_t Linebuf,
          uint32_t *RamaH, uint32_t *RamaMax)
{
   uint32_t WinW;
   uint32_t WinH;
   uint32_t Height = VENC_H264_ME_CTU_4H;
   uint32_t Row;

   /* 当前搜索窗口：两倍的搜索范围加一个块，按 16 像素与 4 像素的网格向上取整。 */
   WinW = (2u * SrchW + 15u +
           ((SrchW % 16u != 0u) ? 16u - SrchW % 16u : 0u)) / 16u + 1u;
   WinH = (2u * SrchH + 3u +
           ((SrchH % 4u != 0u) ? 4u - SrchH % 4u : 0u)) / 4u + 1u;

   Row = WinH;

   /* 行缓冲比窗口窄时，窗口按行缓冲截断。 */
   if (WinW > Linebuf)
      WinW = Linebuf;

   while (Height < WinH &&
          VENC_H264_ME_RAM_CAP >
          (Height - VENC_H264_ME_CTU_4H) * Linebuf * 4u +
          Row * 4u * WinW) {
      Height += VENC_H264_ME_CTU_4H;
      Row = (Row > 2u * VENC_H264_ME_CTU_4H) ?
            Row - VENC_H264_ME_CTU_4H : VENC_H264_ME_CTU_4H;
   }

   /* 只有一行时多留一行给下一轮，这一行不占宽度。 */
   if (WinH == VENC_H264_ME_CTU_4H) {
      Height += VENC_H264_ME_CTU_4H;
      Row = 0u;
   }

   if (VENC_H264_ME_RAM_CAP <
       (Height - VENC_H264_ME_CTU_4H) * Linebuf * 4u + Row * 4u * WinW)
      Height -= VENC_H264_ME_CTU_4H;

   *RamaH = Height;
   *RamaMax = (Height - VENC_H264_ME_CTU_4H) / VENC_H264_ME_CTU_4H * Linebuf +
              WinW;
}

uint32_t
venc_h264_frame_wtab (const VENC_H264_FRAME *In, VENC_WTAB_PRIV *Priv,
                      VENC_H264_FRAME_ERROR *Err)
{
   VENC_H264_PS_REGS PsRegs;
   VENC_WTAB_ERROR Wtab;
   uint32_t W16, H16;
   uint32_t BlockW, BlockV;
   uint32_t Linebuf, RamaH, RamaMax;
   uint32_t RecnWrite, RecnRef, RecnBodyWrite, RecnBodyRef;
   uint32_t ThumbWrite, ThumbRead;
   uint32_t Intra;
   uint32_t Value;
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H264_FRAME_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (In == NULL)
      return reject(Err, VENC_H264_FRAME_REJ_INPUT, "frame", 0u);
   if (Priv == NULL)
      return reject(Err, VENC_H264_FRAME_REJ_INPUT, "priv", 0u);
   if (In->Layout == NULL)
      return reject(Err, VENC_H264_FRAME_REJ_INPUT, "layout", 0u);
   if (In->Ps == NULL)
      return reject(Err, VENC_H264_FRAME_REJ_INPUT, "ps", 0u);
   if (In->Seq == NULL)
      return reject(Err, VENC_H264_FRAME_REJ_INPUT, "seq", 0u);

   if (!venc_frame_type_ok(In->FrameType))
      return reject(Err, VENC_H264_FRAME_REJ_TYPE, "frame.type",
                    In->FrameType);
   if (In->Qp > 51u)
      return reject(Err, VENC_H264_FRAME_REJ_QP, "qp", In->Qp);
   /* 码率出参的帧 QP 与本帧的 QP 须相同：0x0300 与码率段取自同一个决定。 */
   if (In->Rc != NULL && In->Rc->PicQp != In->Qp)
      return reject(Err, VENC_H264_FRAME_REJ_QP, "rc.pic_qp",
                    In->Rc->PicQp);
   /* disable_deblocking_filter_idc：0 全开、1 全关、2 只在片边界关。两个偏移是
    * 四位补码，取值 -6～6。 */
   if (In->DeblockIdc > 2u)
      return reject(Err, VENC_H264_FRAME_REJ_DEBLOCK, "deblock.idc",
                    In->DeblockIdc);
   if (In->DeblockBeta < -6 || In->DeblockBeta > 6)
      return reject(Err, VENC_H264_FRAME_REJ_DEBLOCK, "deblock.beta",
                    (uint32_t)In->DeblockBeta);
   if (In->DeblockAlpha < -6 || In->DeblockAlpha > 6)
      return reject(Err, VENC_H264_FRAME_REJ_DEBLOCK, "deblock.alpha",
                    (uint32_t)In->DeblockAlpha);
   if (In->Seq->RecnIndex > 1u)
      return reject(Err, VENC_H264_FRAME_REJ_RECN, "seq.recn",
                    In->Seq->RecnIndex);
   /* frame_num 与 poc_lsb 是 16 位，按 65536 回绕；idr_pic_id 也是 16 位。 */
   if (In->Seq->FrameNum > 0xFFFFu)
      return reject(Err, VENC_H264_FRAME_REJ_SEQ, "seq.frame_num",
                    In->Seq->FrameNum);
   if (In->Seq->PocLsb > 0xFFFFu)
      return reject(Err, VENC_H264_FRAME_REJ_SEQ, "seq.poc_lsb",
                    In->Seq->PocLsb);
   if (In->Seq->IdrPicId > 0xFFFFu)
      return reject(Err, VENC_H264_FRAME_REJ_SEQ, "seq.idr_pic_id",
                    In->Seq->IdrPicId);
   if (In->StreamCap == 0u)
      return reject(Err, VENC_H264_FRAME_REJ_STREAM, "stream.cap",
                    In->StreamCap);
   if ((uint64_t)In->Stream + In->StreamCap - 1u > 0xFFFFFFFFull)
      return reject(Err, VENC_H264_FRAME_REJ_STREAM, "stream.cap",
                    In->StreamCap);

   /* ROI 的两个地址是编码核直接读的 32 位 IOVA：0 表示没有配置块，最低三位与码流
    * 写指针同样不可用（[推断]：MPP 每帧换 dma-buf 句柄，没有对齐要求的说明）。两个
    * 上下限是六个位宽的 QP 值，只在固定 QP 时用。 */
   if (In->Roi != NULL) {
      if (In->Roi->BaseAddr == 0u || (In->Roi->BaseAddr & 7u) != 0u)
         return reject(Err, VENC_H264_FRAME_REJ_ROI, "roi.base_addr",
                       In->Roi->BaseAddr);
      if (In->Roi->QpAddr == 0u || (In->Roi->QpAddr & 7u) != 0u)
         return reject(Err, VENC_H264_FRAME_REJ_ROI, "roi.qp_addr",
                       In->Roi->QpAddr);
      if (In->Roi->AreaQpMin > In->Roi->AreaQpMax)
         return reject(Err, VENC_H264_FRAME_REJ_ROI, "roi.area_min",
                       In->Roi->AreaQpMin);
      if (In->Roi->AreaQpMax > 51u)
         return reject(Err, VENC_H264_FRAME_REJ_ROI, "roi.area_max",
                       In->Roi->AreaQpMax);
   }

   /* 参考列表修改与参考标记（TRM:19483-19703；MPP hal_h264e_vepu580.c:956-1123）：
    * 仅核对硬件字段位宽与帧类型相容性；全 0 或指针为 NULL 时寄存器取值与原写法相同。 */
   if (In->RefMark != NULL) {
      const VENC_H264_REFMARK *Rm = In->RefMark;
      uint32_t I;

      if (Rm->NoOutputOfPriorPics > 1u)
         return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.no_output",
                       Rm->NoOutputOfPriorPics);
      if (Rm->LongTermReferenceFlag > 1u)
         return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.long_term",
                       Rm->LongTermReferenceFlag);
      if (Rm->Adaptive > 1u)
         return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.adaptive",
                       Rm->Adaptive);
      if (Rm->L0Mod.Flag > 1u)
         return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.l0_mod.flag",
                       Rm->L0Mod.Flag);
      if (Rm->L0Mod.Flag != 0u) {
         if (In->FrameType != VENC_H264_FRAME_P)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                          "refmark.l0_mod.flag", Rm->L0Mod.Flag);
         if (Rm->L0Mod.Idc > 2u)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                          "refmark.l0_mod.idc", Rm->L0Mod.Idc);
         if (Rm->L0Mod.Num > 0xFFFFu)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                          "refmark.l0_mod.num", Rm->L0Mod.Num);
      }
      if (In->FrameType == VENC_H264_FRAME_IDR) {
         if (Rm->Adaptive != 0u)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.adaptive",
                          Rm->Adaptive);
         if (Rm->MmcoCount != 0u)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                          "refmark.mmco_count", Rm->MmcoCount);
      } else {
         if (Rm->NoOutputOfPriorPics != 0u)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.no_output",
                          Rm->NoOutputOfPriorPics);
         if (Rm->LongTermReferenceFlag != 0u)
            return reject(Err, VENC_H264_FRAME_REJ_REFMARK, "refmark.long_term",
                          Rm->LongTermReferenceFlag);
         if (In->NonRef != 0u) {
            if (Rm->Adaptive != 0u)
               return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                             "refmark.adaptive", Rm->Adaptive);
            if (Rm->MmcoCount != 0u)
               return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                             "refmark.mmco_count", Rm->MmcoCount);
         } else if (Rm->Adaptive == 0u) {
            if (Rm->MmcoCount != 0u)
               return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                             "refmark.mmco_count", Rm->MmcoCount);
         } else {
            if (Rm->MmcoCount > VENC_H264_MAX_MMCO)
               return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                             "refmark.mmco_count", Rm->MmcoCount);
            for (I = 0u; I < Rm->MmcoCount; I++) {
               uint32_t Op = Rm->Mmco[I].Op;

               if (Op < 1u || Op > 6u)
                  return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                                "refmark.mmco.op", Op);
               if (Rm->Mmco[I].Param > 0xFFFFu)
                  return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                                "refmark.mmco.param", Rm->Mmco[I].Param);
               if (Op == 5u && Rm->Mmco[I].Param != 0u)
                  return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                                "refmark.mmco.param", Rm->Mmco[I].Param);
               if (Op == 3u) {
                  if (Rm->Mmco[I].LtIdx > 0xFu)
                     return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                                   "refmark.mmco.lt_idx", Rm->Mmco[I].LtIdx);
               } else if (Rm->Mmco[I].LtIdx != 0u) {
                  return reject(Err, VENC_H264_FRAME_REJ_REFMARK,
                                "refmark.mmco.lt_idx", Rm->Mmco[I].LtIdx);
               }
            }
         }
      }
   }

   /* 尺寸：0x310 与 0x314 用 16 对齐后的宽高。 */
   W16 = (In->Layout->Width + VENC_H264_DIM_ALIGN - 1u) &
         ~(VENC_H264_DIM_ALIGN - 1u);
   H16 = In->Layout->AlignH;

   /* 本帧写哪一份重建帧、参考读哪一份：帧内帧不读参考，参考读也指本帧。 */
   Intra = venc_frame_is_intra(In->FrameType);
   RecnWrite = In->Recn[In->Seq->RecnIndex];
   RecnRef = Intra ? RecnWrite : In->Recn[In->Seq->RecnIndex ^ 1u];
   ThumbWrite = In->Thumb[In->Seq->RecnIndex];
   ThumbRead = Intra ? ThumbWrite : In->Thumb[In->Seq->RecnIndex ^ 1u];

   /* 体在头之后；两个体与码流上界都要装得进 32 位的地址。 */
   if ((uint64_t)RecnWrite + In->Layout->FbcHdrSize > 0xFFFFFFFFull)
      return reject(Err, VENC_H264_FRAME_REJ_ADDRESS, "recn.write",
                    RecnWrite);
   if ((uint64_t)RecnRef + In->Layout->FbcHdrSize > 0xFFFFFFFFull)
      return reject(Err, VENC_H264_FRAME_REJ_ADDRESS, "recn.read", RecnRef);
   if ((uint64_t)In->Stream + In->HeaderLen > 0xFFFFFFFFull)
      return reject(Err, VENC_H264_FRAME_REJ_ADDRESS, "stream.start",
                    In->Stream);

   RecnBodyWrite = RecnWrite + (uint32_t)In->Layout->FbcHdrSize;
   RecnBodyRef = RecnRef + (uint32_t)In->Layout->FbcHdrSize;

   venc_h264_ps_regs(In->Ps, &PsRegs);
   me_search_range(In->Ps->LevelIdc,
                   (In->Layout->Width + VENC_H264_DIM_ALIGN - 1u) /
                   VENC_H264_DIM_ALIGN,
                   (H16 + VENC_H264_FBC_W_ALIGN - 1u) &
                   ~(VENC_H264_FBC_W_ALIGN - 1u),
                   &BlockW, &BlockV);
   Linebuf = In->Layout->AlignW / VENC_H264_FBC_W_ALIGN;
   me_cache(BlockW * 4u, BlockV * 4u, Linebuf, &RamaH, &RamaMax);

   /* 控制段与 HEVC 共用一份写法，见 venc_common_frame.c。写表满时换成自己的
    * "写表已满"，Value 是当时的条目数。 */
   Code = venc_common_ctrl_wtab(Priv, W16, H16, &Wtab);
   if (Code != VENC_WTAB_OK)
      return reject(Err, VENC_H264_FRAME_REJ_BUFFER, "table", Wtab.Value);

   /* 基础段的地址：不带地址标志的写普通值 0。 */
   PUT_ADDR(VENC_580_REG_ADDR_SRC_LUMA, In->SrcLuma);
   PUT_ADDR(VENC_580_REG_ADDR_SRC_CHROMA, In->SrcChroma);
   PUT_ADDR(VENC_580_REG_ADDR_SRC_CHROMA2, In->SrcChroma);
   PUT_ADDR(VENC_580_REG_ADDR_REC_WRITE_HDR, RecnWrite);
   PUT_ADDR(VENC_580_REG_ADDR_REC_WRITE_BODY, RecnBodyWrite);
   PUT_ADDR(VENC_580_REG_ADDR_REF_READ_HDR, RecnRef);
   PUT_ADDR(VENC_580_REG_ADDR_REF_READ_BODY, RecnBodyRef);
   PUT_VALUE(VENC_580_REG_ADDR_CMV_WRITE, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_CMV_READ, 0u);
   PUT_ADDR(VENC_580_REG_ADDR_THUMB_WRITE, ThumbWrite);
   PUT_ADDR(VENC_580_REG_ADDR_THUMB_READ, ThumbRead);
   PUT_VALUE(VENC_580_REG_ADDR_MEI_WRITE, 0u);
   PUT_ADDR(VENC_580_REG_ADDR_STREAM_TOP, In->Stream + In->StreamCap - 1u);
   PUT_ADDR(VENC_580_REG_ADDR_STREAM_BOTTOM, In->Stream);
   PUT_ADDR(VENC_580_REG_ADDR_STREAM_READ, In->Stream);
   PUT_ADDR(VENC_580_REG_ADDR_STREAM_START, In->Stream + In->HeaderLen);
   PUT_VALUE(VENC_580_REG_ADDR_LPF_WRITE, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_LPF_READ, 0u);
   /* ROI 的两块缓冲：开时带地址标志写两块地址，不开时写普通值 0。 */
   if (In->Roi != NULL) {
      PUT_ADDR(VENC_580_REG_ADDR_ROI, In->Roi->BaseAddr);
      PUT_ADDR(VENC_580_REG_ADDR_ROI_QP, In->Roi->QpAddr);
   } else {
      PUT_VALUE(VENC_580_REG_ADDR_ROI, 0u);
      PUT_VALUE(VENC_580_REG_ADDR_ROI_QP, 0u);
   }
   PUT_VALUE(VENC_580_REG_ADDR_ROI_AMV, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_ROI_MV, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_EBUF_TOP, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_EBUF_BOTTOM, 0u);

   /* 0x300：H.264（语法号 0）、当前帧作参考、带起始码、QP；其余开关关。不作参考
    * 的帧把当前帧作参考位写 0（照厂商驱动的 setup_vepu580_codec，它按片头的
    * nal_reference_idc 取这一位）；IDR 帧一律作参考，NonRef 为 1 也写 1（7.4.1，
    * 见 VENC_H264_FRAME_IS_REF）。开 ROI 时 bit1 的 roi_en 置 1。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SYN_CUR_REF_SHIFT,
                              VENC_580_SYN_CUR_REF_MASK,
                              VENC_H264_FRAME_IS_REF(In->FrameType, In->NonRef));
   Value = venc_reg_field_set(Value, VENC_580_SYN_ROI_EN_SHIFT,
                              VENC_580_SYN_ROI_EN_MASK,
                              (In->Roi != NULL) ? 1u : 0u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_SCP_SHIFT,
                              VENC_580_SYN_SCP_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_QP_SHIFT,
                              VENC_580_SYN_QP_MASK, In->Qp);
   PUT_VALUE(VENC_580_REG_SYN, Value);

   /* 0x310 尺寸（16 对齐后按 8 取块数减一）、0x314 填充。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SIZE_WD8_M1_SHIFT,
                              VENC_580_SIZE_WD8_M1_MASK,
                              W16 / 8u - 1u);
   Value = venc_reg_field_set(Value, VENC_580_SIZE_HD8_M1_SHIFT,
                              VENC_580_SIZE_HD8_M1_MASK,
                              H16 / 8u - 1u);
   PUT_VALUE(VENC_580_REG_SIZE, Value);

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_FILL_WIDTH_SHIFT,
                              VENC_580_FILL_WIDTH_MASK,
                              W16 - In->Layout->Width);
   Value = venc_reg_field_set(Value, VENC_580_FILL_HEIGHT_SHIFT,
                              VENC_580_FILL_HEIGHT_MASK,
                              H16 - In->Layout->Height);
   PUT_VALUE(VENC_580_REG_FILL, Value);

   /* 0x318：输入 NV12（格式号 6）、有限范围、输出带色度。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SRC_FMT_CFMT_SHIFT,
                              VENC_580_SRC_FMT_CFMT_MASK,
                              VENC_H264_SRC_CFMT_NV12);
   Value = venc_reg_field_set(Value, VENC_580_SRC_FMT_RANGE_SHIFT,
                              VENC_580_SRC_FMT_RANGE_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_SRC_FMT_OUT_SHIFT,
                              VENC_580_SRC_FMT_OUT_MASK, 1u);
   PUT_VALUE(VENC_580_REG_SRC_FMT, Value);

   /* 色彩转换的三组系数与偏移、输入处理、图片偏移：NV12 输入时都不参与运算。 */
   PUT_VALUE(VENC_580_REG_CSC_Y, 0u);
   PUT_VALUE(VENC_580_REG_CSC_U, 0u);
   PUT_VALUE(VENC_580_REG_CSC_V, 0u);
   PUT_VALUE(VENC_580_REG_CSC_OFF, 0u);
   PUT_VALUE(VENC_580_REG_SRC_PROC, 0u);
   PUT_VALUE(VENC_580_REG_PIC_OFFSET, 0u);

   PUT_VALUE(VENC_580_REG_STRIDE_Y, In->Layout->StrideY);
   PUT_VALUE(VENC_580_REG_STRIDE_C, In->Layout->StrideC);

   /*
    * 码率：没有码率出参时按固定 QP 写，码率控制与 AQ 都不开，QP 上下限都取本帧
    * 的 QP，目标位数 0；有码率出参时三个寄存器取它的值。
    */
   if (In->Rc != NULL) {
      PUT_VALUE(VENC_580_REG_RC, In->Rc->Rc);
      PUT_VALUE(VENC_580_REG_RC_QP, In->Rc->RcQp);
      PUT_VALUE(VENC_580_REG_RC_TARGET, In->Rc->RcTarget);
   } else {
      PUT_VALUE(VENC_580_REG_RC, 0u);
      Value = 0u;
      Value = venc_reg_field_set(Value, VENC_580_RC_QP_MAX_SHIFT,
                                 VENC_580_RC_QP_MAX_MASK, In->Qp);
      Value = venc_reg_field_set(Value, VENC_580_RC_QP_MIN_SHIFT,
                                 VENC_580_RC_QP_MIN_MASK, In->Qp);
      PUT_VALUE(VENC_580_REG_RC_QP, Value);
      PUT_VALUE(VENC_580_REG_RC_TARGET, 0u);
   }

   /* 一帧一片：片切分的开关、方式、按块、刷出与片数上限都写 0。 */
   PUT_VALUE(VENC_580_REG_SLICE_SPLIT, 0u);
   PUT_VALUE(VENC_580_REG_SLICE_BYTES, 0u);
   PUT_VALUE(VENC_580_REG_SLICE_CTUS, 0u);

   /* 运动搜索：范围、配置与缓存；全局运动矢量取 0。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_CME_H_SHIFT,
                              VENC_580_ME_RANGE_CME_H_MASK, BlockW);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_CME_V_SHIFT,
                              VENC_580_ME_RANGE_CME_V_MASK, BlockV);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_RME_H_SHIFT,
                              VENC_580_ME_RANGE_RME_H_MASK,
                              VENC_H264_ME_RME_H);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_RME_V_SHIFT,
                              VENC_580_ME_RANGE_RME_V_MASK,
                              VENC_H264_ME_RME_V);
   PUT_VALUE(VENC_580_REG_ME_RANGE, Value);

   /* 预测运动矢量的范围：I 帧 0、P 帧 5；候选 2 个；矢量上限按 level 取 0、1、2。 */
   Value = 0u;
   if (!Intra) {
      Value = venc_reg_field_set(Value, VENC_580_ME_CFG_PMV_H_SHIFT,
                                 VENC_580_ME_CFG_PMV_H_MASK, 5u);
      Value = venc_reg_field_set(Value, VENC_580_ME_CFG_PMV_V_SHIFT,
                                 VENC_580_ME_CFG_PMV_V_MASK, 5u);
   }
   Value = venc_reg_field_set(Value, VENC_580_ME_CFG_MV_LIMIT_SHIFT,
                              VENC_580_ME_CFG_MV_LIMIT_MASK,
                              (In->Ps->LevelIdc > 20u) ? 2u :
                              ((In->Ps->LevelIdc >= 11u) ? 1u : 0u));
   Value = venc_reg_field_set(Value, VENC_580_ME_CFG_PMV_NUM_SHIFT,
                              VENC_580_ME_CFG_PMV_NUM_MASK, 2u);
   PUT_VALUE(VENC_580_REG_ME_CFG, Value);

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
                              VENC_580_ME_CACHE_RAMA_MAX_MASK, RamaMax);
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_RAMA_H_SHIFT,
                              VENC_580_ME_CACHE_RAMA_H_MASK, RamaH);
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
                              VENC_580_ME_CACHE_LINEBUF_W_MASK, Linebuf);
   PUT_VALUE(VENC_580_REG_ME_CACHE, Value);

   PUT_VALUE(VENC_580_REG_GMV, 0u);

   /* 0x390：ROI 的三个使能。开 ROI 时 bit0 的 roi_qp_en 置 1（按 QP 调整），
    * 调整运动矢量与运动矢量的两位不开。 */
   PUT_VALUE(VENC_580_REG_ROI_EN, (In->Roi != NULL) ? 1u : 0u);

   /*
    * 模式判决的开关：Baseline 且 level 不超过 3.0 时用矩形块；Baseline 的 CAVLC
    * 限制码字长度；色度单独处理、上下文自适应、自适应变换与帧内自适应变换都开；
    * 缩放列表取 PPS 的 flag，本库不写缩放矩阵，为 0。
    */
   Value = 0u;
   if (In->Ps->Profile == VENC_H264_PROFILE_BASELINE && In->Ps->LevelIdc <= 30u)
      Value = venc_reg_field_set(Value, VENC_580_RDO_RECT_SIZE_SHIFT,
                                 VENC_580_RDO_RECT_SIZE_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_INTER_4X4_SHIFT,
                              VENC_580_RDO_INTER_4X4_MASK, 1u);
   if (In->Ps->Profile < VENC_H264_PROFILE_MAIN && In->Ps->EntropyMode == 0u)
      Value = venc_reg_field_set(Value, VENC_580_RDO_VLC_LIMIT_SHIFT,
                                 VENC_580_RDO_VLC_LIMIT_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_CHROMA_SPECIAL_SHIFT,
                              VENC_580_RDO_CHROMA_SPECIAL_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_CCWA_EN_SHIFT,
                              VENC_580_RDO_CCWA_EN_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATR_EN_SHIFT,
                              VENC_580_RDO_ATR_EN_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_RDO_ATF_INTRA_EN_SHIFT,
                              VENC_580_RDO_ATF_INTRA_EN_MASK, 1u);
   PUT_VALUE(VENC_580_REG_RDO, Value);

   /* 帧内代价的两个阈值：亮度 9、色度 63，与 QP 无关。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_INTRA_COST_Y_SHIFT,
                              VENC_580_INTRA_COST_Y_MASK, 9u);
   Value = venc_reg_field_set(Value, VENC_580_INTRA_COST_C_SHIFT,
                              VENC_580_INTRA_COST_C_MASK, 63u);
   PUT_VALUE(VENC_580_REG_INTRA_COST, Value);

   /* 片头的语法字段：NAL 头、参数集的三个与九个字段、片类型与帧号。不作参考的帧
    * nal_ref_idc 写 0（厂商驱动同样按片头的 nal_reference_idc 写这个字段）；IDR 帧
    * 一律写 3，NonRef 为 1 也不写 0（7.4.1：IDR 的 nal_ref_idc 不为 0，POC 2 改写器
    * 也按这一条拒收）。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_NAL_REFERENCE_SHIFT,
                              VENC_580_NAL_REFERENCE_MASK,
                              (VENC_H264_FRAME_IS_REF(In->FrameType, In->NonRef) !=
                               0u) ? VENC_H264_NAL_REF_IDC : 0u);
   Value = venc_reg_field_set(Value, VENC_580_NAL_TYPE_SHIFT,
                              VENC_580_NAL_TYPE_MASK,
                              venc_h264_nal_type(In->FrameType));
   PUT_VALUE(VENC_580_REG_NAL, Value);

   PUT_VALUE(VENC_580_REG_SPS, PsRegs.Sps);
   PUT_VALUE(VENC_580_REG_PPS, PsRegs.Pps);

   /* 片类型：I 片写 2、P 片写 0；PPS 号取参数集的 pic_parameter_set_id（外部参数集
    * 入口可以不是 0）；CABAC 的起始上下文与覆盖标志都写 0。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SLICE_TYPE_SHIFT,
                              VENC_580_SLICE_TYPE_MASK,
                              venc_h264_slice_type(In->FrameType));
   Value = venc_reg_field_set(Value, VENC_580_SLICE_PPS_ID_SHIFT,
                              VENC_580_SLICE_PPS_ID_MASK, In->Ps->PpsId);
   Value = venc_reg_field_set(Value, VENC_580_SLICE_FRAME_NUM_SHIFT,
                              VENC_580_SLICE_FRAME_NUM_MASK,
                              In->Seq->FrameNum);
   PUT_VALUE(VENC_580_REG_SLICE, Value);

   /*
    * 片头后半：IDR 帧写 idr_pic_id；非 IDR 帧的片头没有这个字段，厂商驱动给 P 片
    * 写全 1，本库对 P 帧与非 IDR 的帧内帧都写 0xFFFF。POC 低位三种帧都写。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SLICE_ID_IDR_PIC_SHIFT,
                              VENC_580_SLICE_ID_IDR_PIC_MASK,
                              (In->FrameType == VENC_H264_FRAME_IDR) ?
                              In->Seq->IdrPicId : 0xFFFFu);
   Value = venc_reg_field_set(Value, VENC_580_SLICE_ID_POC_LSB_SHIFT,
                              VENC_580_SLICE_ID_POC_LSB_MASK,
                              In->Seq->PocLsb);
   PUT_VALUE(VENC_580_REG_SLICE_ID, Value);

   /* 0x03C4（VEPU580_SYNT_SLI2_H264）：去块三项加至多 1 条参考列表 0 修改。
    * 对照 RK3588 TRM 第 1 卷第 5 章 part1-ch05-vpu.txt:19483-19513 与
    * MPP hal_h264e_vepu580.c:953-984。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SLICE_REF_BETA_OFFSET_SHIFT,
                              VENC_580_SLICE_REF_BETA_OFFSET_MASK,
                              (uint32_t)In->DeblockBeta);
   Value = venc_reg_field_set(Value, VENC_580_SLICE_REF_ALPHA_OFFSET_SHIFT,
                              VENC_580_SLICE_REF_ALPHA_OFFSET_MASK,
                              (uint32_t)In->DeblockAlpha);
   Value = venc_reg_field_set(Value, VENC_580_SLICE_REF_DEBLOCK_IDC_SHIFT,
                              VENC_580_SLICE_REF_DEBLOCK_IDC_MASK,
                              In->DeblockIdc);
   if (In->RefMark != NULL && In->RefMark->L0Mod.Flag != 0u) {
      Value = venc_reg_field_set(Value, VENC_580_SLICE_REF_LIST0_RODR_SHIFT,
                                 VENC_580_SLICE_REF_LIST0_RODR_MASK, 1u);
      Value = venc_reg_field_set(Value, VENC_580_SLICE_REF_RODR_PIC_IDX_SHIFT,
                                 VENC_580_SLICE_REF_RODR_PIC_IDX_MASK,
                                 In->RefMark->L0Mod.Idc);
      Value = venc_reg_field_set(Value, VENC_580_SLICE_REF_RODR_PIC_NUM_SHIFT,
                                 VENC_580_SLICE_REF_RODR_PIC_NUM_MASK,
                                 In->RefMark->L0Mod.Num);
   }
   PUT_VALUE(VENC_580_REG_SLICE_REF, Value);

   /* 0x03C8/0x03CC/0x03D0（VEPU580_SYNT_REFM0/1/2_H264）：参考标记与至多 3 条 MMCO。
    * 对照 RK3588 TRM 第 1 卷第 5 章 part1-ch05-vpu.txt:19528-19703 与
    * MPP hal_h264e_vepu580.c:986-1123；mmco4_pre 保持 0。 */
   {
      uint32_t Mark0 = 0u;
      uint32_t Mark1 = 0u;
      uint32_t Mark2 = 0u;

      if (In->RefMark != NULL) {
         const VENC_H264_REFMARK *Rm = In->RefMark;

         if (In->FrameType == VENC_H264_FRAME_IDR) {
            Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_NO_OUTPUT_SHIFT,
                                       VENC_580_MARK0_NO_OUTPUT_MASK,
                                       Rm->NoOutputOfPriorPics);
            Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_LONG_TERM_SHIFT,
                                       VENC_580_MARK0_LONG_TERM_MASK,
                                       Rm->LongTermReferenceFlag);
         } else if (In->NonRef == 0u && Rm->Adaptive != 0u) {
            Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_ADAPTIVE_SHIFT,
                                       VENC_580_MARK0_ADAPTIVE_MASK, 1u);
            if (Rm->MmcoCount >= 1u) {
               Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_OP0_SHIFT,
                                          VENC_580_MARK0_OP0_MASK,
                                          Rm->Mmco[0].Op);
               Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_ARG0_SHIFT,
                                          VENC_580_MARK0_ARG0_MASK,
                                          Rm->Mmco[0].Param);
               Mark2 = venc_reg_field_set(Mark2, VENC_580_MARK2_LONG_IDX0_SHIFT,
                                          VENC_580_MARK2_LONG_IDX0_MASK,
                                          Rm->Mmco[0].LtIdx);
            }
            if (Rm->MmcoCount >= 2u) {
               Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_OP1_SHIFT,
                                          VENC_580_MARK0_OP1_MASK,
                                          Rm->Mmco[1].Op);
               Mark1 = venc_reg_field_set(Mark1, VENC_580_MARK1_ARG1_SHIFT,
                                          VENC_580_MARK1_ARG1_MASK,
                                          Rm->Mmco[1].Param);
               Mark2 = venc_reg_field_set(Mark2, VENC_580_MARK2_LONG_IDX1_SHIFT,
                                          VENC_580_MARK2_LONG_IDX1_MASK,
                                          Rm->Mmco[1].LtIdx);
            }
            if (Rm->MmcoCount >= 3u) {
               Mark0 = venc_reg_field_set(Mark0, VENC_580_MARK0_OP2_SHIFT,
                                          VENC_580_MARK0_OP2_MASK,
                                          Rm->Mmco[2].Op);
               Mark1 = venc_reg_field_set(Mark1, VENC_580_MARK1_ARG2_SHIFT,
                                          VENC_580_MARK1_ARG2_MASK,
                                          Rm->Mmco[2].Param);
               Mark2 = venc_reg_field_set(Mark2, VENC_580_MARK2_LONG_IDX2_SHIFT,
                                          VENC_580_MARK2_LONG_IDX2_MASK,
                                          Rm->Mmco[2].LtIdx);
            }
         }
      }
      PUT_VALUE(VENC_580_REG_MARK0, Mark0);
      PUT_VALUE(VENC_580_REG_MARK1, Mark1);
      PUT_VALUE(VENC_580_REG_MARK2, Mark2);
   }
   PUT_VALUE(VENC_580_REG_MARK_HEVC, 0u);
   PUT_VALUE(VENC_580_REG_LONG_REF0, 0u);
   PUT_VALUE(VENC_580_REG_LONG_REF1, 0u);

   /* 片配置：厂商的 sli_crs_en 置 1，运动矢量上限的阈值与开关不动；片位置 0。 */
   Value = venc_reg_field_set(0u, VENC_580_SLICE_CFG_CRS_EN_SHIFT,
                              VENC_580_SLICE_CFG_CRS_EN_MASK, 1u);
   PUT_VALUE(VENC_580_REG_SLICE_CFG, Value);
   PUT_VALUE(VENC_580_REG_TILE, 0u);

   /* OSD 的八个地址不用，按普通值 0 写；不带地址标志。 */
   PUT_VALUE(VENC_580_REG_ADDR_OSD0, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD1, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD2, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD3, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD4, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD5, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD6, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD7, 0u);

   return VENC_H264_FRAME_OK;
}
