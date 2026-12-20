/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 编码每一帧的控制段与基础段写表。
 *
 * 编码单元没有命令处理器：一次作业就是一张寄存器写表。本文件按一帧的配置、布局
 * 与片类型算出基础段（0x0280～0x03F4）的取值，连同码率段的固定 QP 取值
 *（0x1000～0x103C）与 OSD 的八个地址（0x3050～0x306C，不用，写普通值 0）按偏移
 * 升序追加到调用方的写表；控制段（0x0030～0x005C）与 H.264 共用一份写法，在
 * venc_common_frame.c 里由本文件调用。不写 0x304（双核握手由内核管）。条目的
 * 排序、核对与提交由调用方做。
 *
 * 取值照厂商驱动的每帧写值（只取事实，代码自写）：
 * - 语法：enc_stnd 取 HEVC（1）、当前帧作参考、带起始码；0x3B4、0x3B8 由参数集
 *   算出，与写进码流开头的 VPS/SPS/PPS 同源。本帧不作参考时当前帧作参考位写 0。
 * - 片头：NAL 类型 IDR 19（IDR_W_RADL）、P 1（TRAIL_R）、非 IDR 的帧内帧 21
 *   （CRA_NUT，D3D12 视频编码规范为 HEVC 的 I 帧给出的取值；厂商驱动的 HEVC 编码
 *   只把 IDR 编成帧内帧，h265e_get_nal_type 对帧内帧一律取 IDR_W_RADL，没有 CRA 的
 *   写法可照）；片类型帧内帧 2、P 片 1；
 *   SAO 两路取参数集的 sample_adaptive_offset_enabled_flag；跨片环路滤波取参数集
 *   的同名标志；片级色度 QP 偏移两项写 0；PPS 号取参数集的编号；TMVP 与去块覆盖
 *   关（参数集一包定的三件事）；CABAC 初始化开、合并候选上限 2（照 MPP 的缺省）。
 * - 参考集：SPS 不带短期参考集，P 帧片头的短期标志写 0，参考集由硬件按
 *   0x3C8～0x3D4 直接写在片头——本库只有一个负向参考，使用位与张数写在 0x3CC，
 *   POC 差减一取调用方给的参考帧 POC（不填时为 0，参考帧就是上一帧），帧内帧全 0：
 *   IDR 的片头没有参考集；CRA 的片头有 POC 低位与参考集（H.265 7.3.6.1），写空集
 *   （CRA 的 NumPicTotalCurr 须等于 pps_curr_pic_ref_enabled_flag，即 0，8.3.2），
 *   no_output_of_prior_pics_flag 写 0。
 * - 地址：输入三个（NV12 的第二、三笔都是色度起点）、重建写的头与体、参考读的
 *   头与体、同位运动矢量的写与读、缩略帧写与读、码流的四笔。体是头加 FBC 头的
 *   长度。帧内帧（IDR 与 I）不读参考，参考读、同位运动矢量读与缩略帧读都指向
 *   本帧，不写 0 地址。
 * - 运动搜索：粗搜索 384 × 256 像素起步，随图像收缩；细搜索固定 7 × 5；缓存的
 *   RAM 高度、宽度与行缓冲宽度照厂商提交前的重算（vepu580_h265_set_me_ram）；
 *   预测运动矢量的范围 P 帧 5 × 5、I 帧 0，候选 2 个。TMVP 关：0x374 的两位
 *   写 0，两份同位运动矢量缓冲的地址照 MPP 照给。
 * - 码率段固定 QP：九个 QP 调整量与九个偏差阈值写 0，八个 ROI 区的 QP 上下限
 *   都写本帧的 QP、QP 图的模式写 0；0x350～0x358 的三个寄存器与 H.264 固定 QP
 *   同一口径。有码率出参时这 15 条取码率出参的值（venc_rc_hw_params_h265 的
 *   出参，帧 QP 与码率决定是同一个）。
 * - 码流输入处理：NV12（格式号 6）有限范围、输出带色度；输入处理的 txa_en 写 1
 * （照厂商 gen 的写值，这一位的语义无资料），颜色转换与图片偏移不参与运算，
 *   写 0。
 *
 * 本层不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参
 * 给出字段名与取值，由调用方写拒绝原因。
 */

#include "venc_common_frame.h"
#include "venc_h265.h"
#include "venc_wtab.h"
#include "vepu580_regs.h"

static const char *const frame_reason[] = {
   "OK",
   "INPUT",
   "TYPE",
   "QP",
   "RECN",
   "STREAM",
   "ADDRESS",
   "BUFFER",
   "ROI",
};

static uint32_t
reject (VENC_H265_FRAME_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h265_frame_reason_name (uint32_t Code)
{
   if (Code < VENC_H265_FRAME_REJ_TOTAL)
      return frame_reason[Code];
   return "?";
}

/* 追加一条条目。表满时转成本层的原因码，Value 是当时的条目数。 */
static uint32_t
put_entry (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Value, uint32_t IsAddr,
           VENC_H265_FRAME_ERROR *Err)
{
   VENC_WTAB_ERROR Wtab;
   uint32_t        Code;

   if (IsAddr != 0u)
      Code = venc_wtab_add_addr(Priv, Reg, Value, &Wtab);
   else
      Code = venc_wtab_add(Priv, Reg, Value, &Wtab);

   if (Code == VENC_WTAB_OK)
      return VENC_H265_FRAME_OK;

   return reject(Err, VENC_H265_FRAME_REJ_BUFFER, "table", Wtab.Value);
}

/* 追加一条普通值、一条地址值；失败时直接返回原因码。 */
#define PUT_VALUE(Reg, Val)                                              \
   do {                                                                  \
      uint32_t Code_ = put_entry(Priv, (Reg), (Val), 0u, Err);           \
      if (Code_ != VENC_H265_FRAME_OK)                                   \
         return Code_;                                                   \
   } while (0)

#define PUT_ADDR(Reg, Val)                                               \
   do {                                                                  \
      uint32_t Code_ = put_entry(Priv, (Reg), (Val), 1u, Err);           \
      if (Code_ != VENC_H265_FRAME_OK)                                   \
         return Code_;                                                   \
   } while (0)

/*
 * 粗搜索的范围（32 像素块）：384 × 256 起步（厂商的 cime_w 11、cime_h 7 各加一
 * 乘 32 像素）；图像不比搜索窗口大多少（或本身很小）时把窗口收缩到图像的一半
 * 再对折。搜索窗口是范围的两倍，正负两个方向按 4 像素块取对称的较小者，寄存器
 * 按 32 像素一块写。返回水平与垂直的块数。
 */
static void
me_search_range (uint32_t Width, uint32_t Height,
                 uint32_t *BlockW, uint32_t *BlockV)
{
   uint32_t X = 12u * 32u;
   uint32_t Y = 8u * 32u;
   uint32_t NegX;
   uint32_t NegY;
   uint32_t PosX;
   uint32_t PosY;

   if (Width < X + 60u || Width <= 352u) {
      if (X > Width)
         X = Width;
      X = X / 4u * 2u;
   }
   if (Height < Y + 60u || Height <= 288u) {
      if (Y > Height)
         Y = Height;
      Y = Y / 4u * 2u;
   }

   /* 窗口的一半换算成 4 像素块：负方向照半宽整除，正方向让出一块，两个方向
    * 取对称的较小者；寄存器按 32 像素一块写。 */
   NegX = (X / 2u) / 4u;
   PosX = (X / 2u - 1u) / 4u;
   NegY = (Y / 2u) / 4u;
   PosY = (Y / 2u - 1u) / 4u;

   *BlockW = (NegX < PosX ? NegX : PosX) / 4u;
   *BlockV = (NegY < PosY ? NegY : PosY) / 4u;
}

/* 粗搜索缓存的容量（项）与一行 CTU 的高度（4 像素行），取自 MPP 的
 * vepu580_h265_set_me_ram。 */
#define VENC_H265_ME_RAM_CAP      2464u
#define VENC_H265_ME_CTU_4H       4u

/*
 * 粗搜索缓存的划分，照 MPP 的 vepu580_h265_set_me_ram（全局运动矢量 0、不开
 * tile）。厂商每帧先在 vepu580_h265_set_me_regs 里按宽分档写 RAM 高度与宽度，
 * 提交前再由 vepu580_h265_set_me_ram 整组重算并补上行缓冲宽度，写进硬件的是后
 * 者。行缓冲宽度是搜索窗口覆盖的 CTU 列数：全局运动矢量 0 时窗口左右都到图像
 * 边上，等于编码宽按 64 向上取整的列数。行缓冲宽度为 0 时粗搜索的行缓冲装不进
 * 参考帧的数据。
 *
 * CodedW 是编码宽（8 对齐），SrchW、SrchH 是粗搜索范围的寄存器值（32 像素
 * 块）。返回 RAM 高度、RAM 宽度、行缓冲宽度与 L2 标记；L2 标记 set_me_ram 不
 * 改，仍照 set_me_regs 按 64 对齐的宽分四档。
 */
static void
me_cache (uint32_t CodedW, uint32_t SrchW, uint32_t SrchH,
          uint32_t *RamaH, uint32_t *RamaMax, uint32_t *Linebuf,
          uint32_t *L2Tag)
{
   uint32_t Wd64 = (CodedW + 63u) / 64u;
   uint32_t SrchX = SrchW * 4u;
   uint32_t SrchY = SrchH * 4u;
   uint32_t WinW;
   uint32_t WinH;
   uint32_t WinMax;
   uint32_t Height = VENC_H265_ME_CTU_4H;
   uint32_t Row;

   /* 全局运动矢量 0：窗口的起始列按 0 截取、结束列按最后一列截取，行缓冲覆盖
    * 整行。 */
   *Linebuf = Wd64;

   /* 当前搜索窗口：两倍的搜索范围加一个块，按 16 像素列与 4 像素行的网格向上
    * 取整；行数另加一行 CTU，再按 4 行对齐作为 RAM 高度的上限。 */
   WinW = (2u * SrchX + 15u +
           ((SrchX % 16u != 0u) ? 16u - SrchX % 16u : 0u)) / 16u + 1u;
   WinH = (2u * SrchY + 3u +
           ((SrchY % 4u != 0u) ? 4u - SrchY % 4u : 0u)) / 4u +
          VENC_H265_ME_CTU_4H;
   WinMax = (WinH + 3u) / 4u * 4u;

   /* 行缓冲比窗口窄时，窗口按行缓冲截断。 */
   if (WinW > *Linebuf)
      WinW = *Linebuf;

   Row = WinH;
   while (Height < WinMax &&
          VENC_H265_ME_RAM_CAP >
          (Height - VENC_H265_ME_CTU_4H) * *Linebuf * 4u + Row * 4u * WinW) {
      Height += VENC_H265_ME_CTU_4H;
      Row = (Row > 2u * VENC_H265_ME_CTU_4H) ?
            Row - VENC_H265_ME_CTU_4H : VENC_H265_ME_CTU_4H;
   }

   /* 窗口只有一行 CTU 时多留一行给下一轮，这一行不占宽度。 */
   if (WinH == VENC_H265_ME_CTU_4H) {
      Height += VENC_H265_ME_CTU_4H;
      Row = 0u;
   }

   if (VENC_H265_ME_RAM_CAP <
       (Height - VENC_H265_ME_CTU_4H) * *Linebuf * 4u + Row * 4u * WinW)
      Height -= VENC_H265_ME_CTU_4H;

   *RamaH = Height;
   *RamaMax = (Height - VENC_H265_ME_CTU_4H) / VENC_H265_ME_CTU_4H * *Linebuf +
              WinW;

   if (Wd64 * 64u <= 512u)
      *L2Tag = 0u;
   else if (Wd64 * 64u <= 1024u)
      *L2Tag = 1u;
   else if (Wd64 * 64u <= 2048u)
      *L2Tag = 2u;
   else
      *L2Tag = 3u;
}

uint32_t
venc_h265_frame_wtab (const VENC_H265_FRAME *In, VENC_WTAB_PRIV *Priv,
                      VENC_H265_FRAME_ERROR *Err)
{
   VENC_H265_PS_REGS PsRegs;
   VENC_WTAB_ERROR Wtab;
   uint32_t BlockW, BlockV;
   uint32_t RamaH, RamaMax, Linebuf, L2Tag;
   uint32_t RecnWrite, RecnRef, RecnBodyWrite, RecnBodyRef;
   uint32_t ThumbWrite, ThumbRead;
   uint32_t CmvWrite, CmvRead;
   uint32_t RoiMin, RoiMax;
   uint32_t Ctus, Log2Ctu;
   uint32_t Intra;
   uint32_t Value;
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H265_FRAME_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (In == NULL)
      return reject(Err, VENC_H265_FRAME_REJ_INPUT, "frame", 0u);
   if (Priv == NULL)
      return reject(Err, VENC_H265_FRAME_REJ_INPUT, "priv", 0u);
   if (In->Layout == NULL)
      return reject(Err, VENC_H265_FRAME_REJ_INPUT, "layout", 0u);
   if (In->Ps == NULL)
      return reject(Err, VENC_H265_FRAME_REJ_INPUT, "ps", 0u);

   if (!venc_frame_type_ok(In->FrameType))
      return reject(Err, VENC_H265_FRAME_REJ_TYPE, "frame.type",
                    In->FrameType);
   if (In->Qp > 51u)
      return reject(Err, VENC_H265_FRAME_REJ_QP, "qp", In->Qp);
   /* 码率出参的帧 QP 与本帧的 QP 须相同：0x0300 与码率段取自同一个决定。 */
   if (In->Rc != NULL && In->Rc->PicQp != In->Qp)
      return reject(Err, VENC_H265_FRAME_REJ_QP, "rc.pic_qp", In->Rc->PicQp);
   if (In->RecnIndex > 1u)
      return reject(Err, VENC_H265_FRAME_REJ_RECN, "recn.index",
                    In->RecnIndex);
   if (In->StreamCap == 0u)
      return reject(Err, VENC_H265_FRAME_REJ_STREAM, "stream.cap",
                    In->StreamCap);
   if ((uint64_t)In->Stream + In->StreamCap - 1u > 0xFFFFFFFFull)
      return reject(Err, VENC_H265_FRAME_REJ_STREAM, "stream.cap",
                    In->StreamCap);

   /* ROI 的两个地址是编码核直接读的 32 位 IOVA：0 表示没有配置块，最低三位与码流
    * 写指针同样不可用（[推断]：MPP 每帧换 dma-buf 句柄，没有对齐要求的说明）。两个
    * 上下限是六个位宽的 QP 值，只在固定 QP 时用。 */
   if (In->Roi != NULL) {
      if (In->Roi->BaseAddr == 0u || (In->Roi->BaseAddr & 7u) != 0u)
         return reject(Err, VENC_H265_FRAME_REJ_ROI, "roi.base_addr",
                       In->Roi->BaseAddr);
      if (In->Roi->QpAddr == 0u || (In->Roi->QpAddr & 7u) != 0u)
         return reject(Err, VENC_H265_FRAME_REJ_ROI, "roi.qp_addr",
                       In->Roi->QpAddr);
      if (In->Roi->AreaQpMin > In->Roi->AreaQpMax)
         return reject(Err, VENC_H265_FRAME_REJ_ROI, "roi.area_min",
                       In->Roi->AreaQpMin);
      if (In->Roi->AreaQpMax > 51u)
         return reject(Err, VENC_H265_FRAME_REJ_ROI, "roi.area_max",
                       In->Roi->AreaQpMax);
   }

   /* 本帧写哪一份、参考读哪一份：帧内帧不读参考，三路读都指本帧。参考读的三块
    * 可以逐块给（外部参数集入口给这三项）；不给时按重建帧的编号取另一份。 */
   Intra = venc_frame_is_intra(In->FrameType);
   RecnWrite = In->Recn[In->RecnIndex];
   ThumbWrite = In->Thumb[In->RecnIndex];
   CmvWrite = In->Cmv[In->RecnIndex];
   if (Intra) {
      RecnRef = RecnWrite;
      ThumbRead = ThumbWrite;
      CmvRead = CmvWrite;
   } else {
      RecnRef = (In->RecnRef != 0u) ? In->RecnRef :
                In->Recn[In->RecnIndex ^ 1u];
      ThumbRead = (In->ThumbRef != 0u) ? In->ThumbRef :
                  In->Thumb[In->RecnIndex ^ 1u];
      CmvRead = (In->CmvRef != 0u) ? In->CmvRef :
                In->Cmv[In->RecnIndex ^ 1u];
   }

   /* 体在头之后；两个体与码流写起点都要装得进 32 位的地址。 */
   if ((uint64_t)RecnWrite + In->Layout->FbcHdrSize > 0xFFFFFFFFull)
      return reject(Err, VENC_H265_FRAME_REJ_ADDRESS, "recn.write",
                    RecnWrite);
   if ((uint64_t)RecnRef + In->Layout->FbcHdrSize > 0xFFFFFFFFull)
      return reject(Err, VENC_H265_FRAME_REJ_ADDRESS, "recn.read", RecnRef);
   if ((uint64_t)In->Stream + In->HeaderLen > 0xFFFFFFFFull)
      return reject(Err, VENC_H265_FRAME_REJ_ADDRESS, "stream.start",
                    In->Stream);

   RecnBodyWrite = RecnWrite + (uint32_t)In->Layout->FbcHdrSize;
   RecnBodyRef = RecnRef + (uint32_t)In->Layout->FbcHdrSize;

   /* CTU 数的 log2 上取整：一帧一个 CTU 时为 0（与 MPP 的 ceil(log2) 相同）。 */
   Ctus = In->Layout->CtbW * In->Layout->CtbH;
   Log2Ctu = 0u;
   while ((1u << Log2Ctu) < Ctus)
      Log2Ctu++;

   venc_h265_ps_regs(In->Ps, &PsRegs);
   me_search_range(In->Layout->Width, In->Layout->Height, &BlockW, &BlockV);
   me_cache(In->Layout->CodedW, BlockW, BlockV, &RamaH, &RamaMax, &Linebuf,
            &L2Tag);

   /* 控制段与 H.264 共用一份写法，见 venc_common_frame.c。写表满时换成自己的
    * "写表已满"，Value 是当时的条目数。看门狗的时限按编码宽高（8 对齐后）的
    * 像素数分档。 */
   Code = venc_common_ctrl_wtab(Priv, In->Layout->CodedW, In->Layout->CodedH,
                                &Wtab);
   if (Code != VENC_WTAB_OK)
      return reject(Err, VENC_H265_FRAME_REJ_BUFFER, "table", Wtab.Value);

   /* 基础段的地址：不带地址标志的写普通值 0。 */
   PUT_ADDR(VENC_580_REG_ADDR_SRC_LUMA, In->SrcLuma);
   PUT_ADDR(VENC_580_REG_ADDR_SRC_CHROMA, In->SrcChroma);
   PUT_ADDR(VENC_580_REG_ADDR_SRC_CHROMA2, In->SrcChroma);
   PUT_ADDR(VENC_580_REG_ADDR_REC_WRITE_HDR, RecnWrite);
   PUT_ADDR(VENC_580_REG_ADDR_REC_WRITE_BODY, RecnBodyWrite);
   PUT_ADDR(VENC_580_REG_ADDR_REF_READ_HDR, RecnRef);
   PUT_ADDR(VENC_580_REG_ADDR_REF_READ_BODY, RecnBodyRef);
   /* TMVP 关：两份同位运动矢量缓冲的地址照 MPP 照给，不写 0。 */
   PUT_ADDR(VENC_580_REG_ADDR_CMV_WRITE, CmvWrite);
   PUT_ADDR(VENC_580_REG_ADDR_CMV_READ, CmvRead);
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

   /*
    * 0x300：语法号 HEVC（1）、当前帧作参考、带起始码、本帧的 QP；参考过的图
    * 张数 P 帧 1、帧内帧 0；CTU 数的 log2 上取整。不作参考的帧把当前帧作参考位写 0
    * （照厂商驱动按片头的 non_reference_flag 取这一位）。不写 0x304。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SYN_STD_SHIFT,
                              VENC_580_SYN_STD_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_CUR_REF_SHIFT,
                              VENC_580_SYN_CUR_REF_MASK,
                              (In->NonRef != 0u) ? 0u : 1u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_ROI_EN_SHIFT,
                              VENC_580_SYN_ROI_EN_MASK,
                              (In->Roi != NULL) ? 1u : 0u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_SCP_SHIFT,
                              VENC_580_SYN_SCP_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_QP_SHIFT,
                              VENC_580_SYN_QP_MASK, In->Qp);
   Value = venc_reg_field_set(Value, VENC_580_SYN_PIC_TOTAL_SHIFT,
                              VENC_580_SYN_PIC_TOTAL_MASK, Intra ? 0u : 1u);
   Value = venc_reg_field_set(Value, VENC_580_SYN_CTU_LOG2_SHIFT,
                              VENC_580_SYN_CTU_LOG2_MASK, Log2Ctu);
   PUT_VALUE(VENC_580_REG_SYN, Value);

   /*
    * 0x310 尺寸（编码宽高按 8 取块数减一）、0x314 填充（编码宽高与配置宽高
    * 之差；两者都由布局算好）。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SIZE_WD8_M1_SHIFT,
                              VENC_580_SIZE_WD8_M1_MASK,
                              In->Layout->CodedW / 8u - 1u);
   Value = venc_reg_field_set(Value, VENC_580_SIZE_HD8_M1_SHIFT,
                              VENC_580_SIZE_HD8_M1_MASK,
                              In->Layout->CodedH / 8u - 1u);
   PUT_VALUE(VENC_580_REG_SIZE, Value);

   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_FILL_WIDTH_SHIFT,
                              VENC_580_FILL_WIDTH_MASK,
                              In->Layout->CodedW - In->Layout->Width);
   Value = venc_reg_field_set(Value, VENC_580_FILL_HEIGHT_SHIFT,
                              VENC_580_FILL_HEIGHT_MASK,
                              In->Layout->CodedH - In->Layout->Height);
   PUT_VALUE(VENC_580_REG_FILL, Value);

   /* 0x318：输入 NV12（格式号 6）、有限范围、输出带色度。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_SRC_FMT_CFMT_SHIFT,
                              VENC_580_SRC_FMT_CFMT_MASK,
                              VENC_H265_SRC_CFMT_NV12);
   Value = venc_reg_field_set(Value, VENC_580_SRC_FMT_RANGE_SHIFT,
                              VENC_580_SRC_FMT_RANGE_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_SRC_FMT_OUT_SHIFT,
                              VENC_580_SRC_FMT_OUT_MASK, 1u);
   PUT_VALUE(VENC_580_REG_SRC_FMT, Value);

   /* 色彩转换的三组系数与偏移、图片偏移：NV12 输入时不参与运算，写 0。输入
    * 处理写 txa_en 1（照厂商 gen 的写值，这一位的语义无资料）。 */
   PUT_VALUE(VENC_580_REG_CSC_Y, 0u);
   PUT_VALUE(VENC_580_REG_CSC_U, 0u);
   PUT_VALUE(VENC_580_REG_CSC_V, 0u);
   PUT_VALUE(VENC_580_REG_CSC_OFF, 0u);
   PUT_VALUE(VENC_580_REG_SRC_PROC,
             venc_reg_field_set(0u, VENC_580_SRC_PROC_TXA_SHIFT,
                                VENC_580_SRC_PROC_TXA_MASK, 1u));
   PUT_VALUE(VENC_580_REG_PIC_OFFSET, 0u);

   PUT_VALUE(VENC_580_REG_STRIDE_Y, In->Layout->StrideY);
   PUT_VALUE(VENC_580_REG_STRIDE_C, In->Layout->StrideC);

   /*
    * 码率的三个寄存器：没有码率出参时按固定 QP 写，码率控制与 AQ 都不开，QP
    * 上下限都取本帧的 QP，目标位数 0；有码率出参时取它的值（venc_rc_hw_params_h265
    * 的出参：开关与一行 CTU 数、QP 每行的变化范围与上下限、每块目标位数）。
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

   /* 运动搜索：粗搜索范围随图像收缩、细搜索固定 7 × 5、帧号差 1。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_CME_H_SHIFT,
                              VENC_580_ME_RANGE_CME_H_MASK, BlockW);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_CME_V_SHIFT,
                              VENC_580_ME_RANGE_CME_V_MASK, BlockV);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_RME_H_SHIFT,
                              VENC_580_ME_RANGE_RME_H_MASK,
                              VENC_H265_ME_RME_H);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_RME_V_SHIFT,
                              VENC_580_ME_RANGE_RME_V_MASK,
                              VENC_H265_ME_RME_V);
   Value = venc_reg_field_set(Value, VENC_580_ME_RANGE_FRAME_DELTA_SHIFT,
                              VENC_580_ME_RANGE_FRAME_DELTA_MASK, 1u);
   PUT_VALUE(VENC_580_REG_ME_RANGE, Value);

   /* 预测运动矢量的范围 P 帧 5 × 5、I 帧 0；矢量上限不开、候选 2 个；TMVP 关，
    * 两位写 0。 */
   Value = 0u;
   if (!Intra) {
      Value = venc_reg_field_set(Value, VENC_580_ME_CFG_PMV_H_SHIFT,
                                 VENC_580_ME_CFG_PMV_H_MASK, 5u);
      Value = venc_reg_field_set(Value, VENC_580_ME_CFG_PMV_V_SHIFT,
                                 VENC_580_ME_CFG_PMV_V_MASK, 5u);
   }
   Value = venc_reg_field_set(Value, VENC_580_ME_CFG_PMV_NUM_SHIFT,
                              VENC_580_ME_CFG_PMV_NUM_MASK, 2u);
   PUT_VALUE(VENC_580_REG_ME_CFG, Value);

   /* 粗搜索缓存的划分、L2 标记与行缓冲宽度，照 MPP 的 vepu580_h265_set_me_ram
    * 写最终值。 */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_RAMA_MAX_SHIFT,
                              VENC_580_ME_CACHE_RAMA_MAX_MASK, RamaMax);
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_RAMA_H_SHIFT,
                              VENC_580_ME_CACHE_RAMA_H_MASK, RamaH);
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_L2_TAG_SHIFT,
                              VENC_580_ME_CACHE_L2_TAG_MASK, L2Tag);
   Value = venc_reg_field_set(Value, VENC_580_ME_CACHE_LINEBUF_W_SHIFT,
                              VENC_580_ME_CACHE_LINEBUF_W_MASK, Linebuf);
   PUT_VALUE(VENC_580_REG_ME_CACHE, Value);

   PUT_VALUE(VENC_580_REG_GMV, 0u);

   /* 0x390：ROI 的三个使能。开 ROI 时 bit0 的 roi_qp_en 置 1（按 QP 调整），调整
    * 运动矢量与运动矢量的两位不开。 */
   PUT_VALUE(VENC_580_REG_ROI_EN, (In->Roi != NULL) ? 1u : 0u);

   /*
    * 0x3A0：RDO 配置。色度单独处理、帧间与帧内 CU 的分割开关、上下文自适应
    * 都开（帧间的开关取 MPP 的 0x06db、帧内取 0xf）；不用长期参考与缩放列表、
    * 不旁路 SATD。0x3A4 的帧内代价阈值厂商由参数段写，这里保持 0。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_CHRM_SPCL_SHIFT,
                              VENC_580_H265_RDO_CHRM_SPCL_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_CU_INTER_SHIFT,
                              VENC_580_H265_RDO_CU_INTER_MASK, 0x06dbu);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_CU_INTRA_SHIFT,
                              VENC_580_H265_RDO_CU_INTRA_MASK, 0xfu);
   Value = venc_reg_field_set(Value, VENC_580_H265_RDO_CCWA_EN_SHIFT,
                              VENC_580_H265_RDO_CCWA_EN_MASK, 1u);
   PUT_VALUE(VENC_580_H265_REG_RDO, Value);
   PUT_VALUE(VENC_580_REG_INTRA_COST, 0u);

   /* NAL 头：IDR 取 19（IDR_W_RADL），P 取 1（TRAIL_R），非 IDR 的帧内帧取 21
    *（CRA_NUT）。 */
   PUT_VALUE(VENC_580_H265_REG_NAL, venc_h265_nal_type(In->FrameType));

   /* 两个语法寄存器由参数集算出，与码流开头的 VPS/SPS/PPS 同源。 */
   PUT_VALUE(VENC_580_H265_REG_SPS, PsRegs.Sps);
   PUT_VALUE(VENC_580_H265_REG_PPS, PsRegs.Pps);

   /*
    * 片头前半：CABAC 初始化开、两个合并候选方向开（照 MPP 的缺省）；SAO 两路
    * 取参数集的 sample_adaptive_offset_enabled_flag、TMVP 关；
    * 片类型帧内帧 2、P 片 1；参考号的覆盖位照 MPP 的算法——参考号
    * 与 PPS 的缺省值比，I 片没有参考集取 0、比缺省的 1 小，写 1，P 片相等写 0；
    * PPS 号取参数集的 slice_pic_parameter_set_id（外部参数集入口可以不是 0），
    * 其余位 0。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_CABAC_INIT_SHIFT,
                              VENC_580_H265_SLICE_CABAC_INIT_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_MERGE_UP_SHIFT,
                              VENC_580_H265_SLICE_MERGE_UP_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_MERGE_LEFT_SHIFT,
                              VENC_580_H265_SLICE_MERGE_LEFT_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_REFIDX_OVRD_SHIFT,
                              VENC_580_H265_SLICE_REFIDX_OVRD_MASK,
                              Intra ? 1u : 0u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_SAO_CHROMA_SHIFT,
                              VENC_580_H265_SLICE_SAO_CHROMA_MASK,
                              In->Ps->SaoEnabled);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_SAO_LUMA_SHIFT,
                              VENC_580_H265_SLICE_SAO_LUMA_MASK,
                              In->Ps->SaoEnabled);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_PIC_OUT_SHIFT,
                              VENC_580_H265_SLICE_PIC_OUT_MASK, 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_TYPE_SHIFT,
                              VENC_580_H265_SLICE_TYPE_MASK,
                              Intra ? 2u : 1u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_PPS_ID_SHIFT,
                              VENC_580_H265_SLICE_PPS_ID_MASK, In->Ps->PpsId);
   PUT_VALUE(VENC_580_H265_REG_SLICE, Value);

   /*
    * 片头后半：去块覆盖位不出现（PPS 的覆盖位为 0），关闭位与两个偏移与 PPS
    * 相同（0）；片级色度 QP 偏移两项都写 0（PPS 声明了这两项，寄存器只有一项，
    * 厂商按它写片头的两个 se(v)）；跨片环路滤波取参数集的
    * pps_loop_filter_across_slices_enabled_flag；本帧的 QP 写在片头的 QP 字段
    *（片头的 slice_qp_delta 由硬件按它减 PPS 的 26 写出，QP 30 时是 4）；合并
    * 候选上限 2；同位参考来自 L0。
    */
   Value = 0u;
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_ID_LF_ACROSS_SHIFT,
                              VENC_580_H265_SLICE_ID_LF_ACROSS_MASK,
                              In->Ps->LoopFilterAcrossSlices);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_ID_CB_QP_OFFSET_SHIFT,
                              VENC_580_H265_SLICE_ID_CB_QP_OFFSET_MASK, 0u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_ID_QP_SHIFT,
                              VENC_580_H265_SLICE_ID_QP_MASK, In->Qp);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_ID_MAX_MERGE_SHIFT,
                              VENC_580_H265_SLICE_ID_MAX_MERGE_MASK, 2u);
   Value = venc_reg_field_set(Value, VENC_580_H265_SLICE_ID_COL_FROM_L0_SHIFT,
                              VENC_580_H265_SLICE_ID_COL_FROM_L0_MASK, 1u);
   PUT_VALUE(VENC_580_H265_REG_SLICE_ID, Value);

   /* POC 的低位：按参数集的 POC 位宽取模（自写参数集时
    * log2_max_pic_order_cnt_lsb 是 16，回绕在 65536）。 */
   PUT_VALUE(VENC_580_H265_REG_SLICE_POC,
             venc_reg_field_set(0u, VENC_580_H265_SLICE_POC_LSB_SHIFT,
                                VENC_580_H265_SLICE_POC_LSB_MASK,
                                In->Poc & ((1u << (In->Ps->Log2MaxPocLsbMinus4 +
                                                   4u)) - 1u)));

   /*
    * 参考集：SPS 不带短期参考集，短期标志写 0，参考集由硬件按这六笔直接写在
    * P 帧片头。本库只有一个负向参考：使用位与张数写在 0x3CC，POC 差减一按调用方
    * 给的参考帧 POC 算（不给时写 0，参考帧就是上一帧）；帧内帧六笔全 0：IDR 的
    * 片头没有参考集，CRA 的参考集是空集（两个张数 0）。
    */
   PUT_VALUE(VENC_580_H265_REG_REF_SET0, 0u);
   Value = 0u;
   if (!Intra) {
      Value = venc_reg_field_set(Value, VENC_580_H265_REF_USED_S0_SHIFT,
                                 VENC_580_H265_REF_USED_S0_MASK, 1u);
      Value = venc_reg_field_set(Value, VENC_580_H265_REF_NUM_NEG_SHIFT,
                                 VENC_580_H265_REF_NUM_NEG_MASK, 1u);
   }
   PUT_VALUE(VENC_580_H265_REG_REF_SET1, Value);
   Value = 0u;
   if (!Intra && In->HasRefPoc != 0u) {
      Value = venc_reg_field_set(Value, VENC_580_H265_REF_DLT_S0_M10_SHIFT,
                                 VENC_580_H265_REF_DLT_S0_M10_MASK,
                                 In->Poc - In->RefPoc - 1u);
   }
   PUT_VALUE(VENC_580_H265_REG_REF_SET2, Value);
   PUT_VALUE(VENC_580_H265_REG_REF_SET3, 0u);
   PUT_VALUE(VENC_580_H265_REG_REF_LT0, 0u);
   PUT_VALUE(VENC_580_H265_REG_REF_LT1, 0u);

   /* 不用 tile：tile 的开关与第一块的位置都写 0。 */
   PUT_VALUE(VENC_580_H265_REG_TILE_CFG, 0u);
   PUT_VALUE(VENC_580_H265_REG_TILE_POS, 0u);

   /*
    * 码率段（0x1000～0x103C）：九个 QP 调整量与九个偏差阈值，八个 ROI 区共用
    * 的 QP 上下限。没有码率出参时调整量与偏差阈值写 0、上下限取本帧的 QP（开了
    * ROI 时取它的两个值）；有码率出参时取它的值（帧的上下限已按 ROI 配置选过）。
    * QP 图的模式只在开 ROI 时写 1（不开时不配，写 0）。
    */
   RoiMin = (In->Rc != NULL) ? In->Rc->RoiQpMin :
            ((In->Roi != NULL) ? In->Roi->AreaQpMin : In->Qp);
   RoiMax = (In->Rc != NULL) ? In->Rc->RoiQpMax :
            ((In->Roi != NULL) ? In->Roi->AreaQpMax : In->Qp);
   if (In->Rc != NULL) {
      PUT_VALUE(VENC_580_REG_RC_ADJ0, In->Rc->Adj[0]);
      PUT_VALUE(VENC_580_REG_RC_ADJ1, In->Rc->Adj[1]);
      PUT_VALUE(VENC_580_REG_RC_BIAS0, In->Rc->Bias[0]);
      PUT_VALUE(VENC_580_REG_RC_BIAS1, In->Rc->Bias[1]);
      PUT_VALUE(VENC_580_REG_RC_BIAS2, In->Rc->Bias[2]);
      PUT_VALUE(VENC_580_REG_RC_BIAS3, In->Rc->Bias[3]);
      PUT_VALUE(VENC_580_REG_RC_BIAS4, In->Rc->Bias[4]);
      PUT_VALUE(VENC_580_REG_RC_BIAS5, In->Rc->Bias[5]);
      PUT_VALUE(VENC_580_REG_RC_BIAS6, In->Rc->Bias[6]);
      PUT_VALUE(VENC_580_REG_RC_BIAS7, In->Rc->Bias[7]);
      PUT_VALUE(VENC_580_REG_RC_BIAS8, In->Rc->Bias[8]);
   } else {
      PUT_VALUE(VENC_580_REG_RC_ADJ0, 0u);
      PUT_VALUE(VENC_580_REG_RC_ADJ1, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS0, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS1, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS2, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS3, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS4, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS5, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS6, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS7, 0u);
      PUT_VALUE(VENC_580_REG_RC_BIAS8, 0u);
   }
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
   PUT_VALUE(VENC_580_REG_RC_ROI_QP0, Value);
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
   PUT_VALUE(VENC_580_REG_RC_ROI_QP1, Value);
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
   PUT_VALUE(VENC_580_REG_RC_ROI_QP2, Value);
   Value = venc_reg_field_set(0u, VENC_580_RC_ROI_MAX7_SHIFT,
                              VENC_580_RC_ROI_MAX7_MASK, RoiMax);
   Value = venc_reg_field_set(Value, VENC_580_RC_ROI_QPMAP_MODE_SHIFT,
                              VENC_580_RC_ROI_QPMAP_MODE_MASK,
                              (In->Roi != NULL) ? 1u : 0u);
   PUT_VALUE(VENC_580_REG_RC_ROI_QP3, Value);

   /* OSD 的八个地址不用，按普通值 0 写；不带地址标志。 */
   PUT_VALUE(VENC_580_REG_ADDR_OSD0, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD1, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD2, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD3, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD4, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD5, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD6, 0u);
   PUT_VALUE(VENC_580_REG_ADDR_OSD7, 0u);

   return VENC_H265_FRAME_OK;
}
