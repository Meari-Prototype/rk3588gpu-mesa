/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 编码每一帧的入口与结果判定。
 *
 * 入口每帧调用一次，做五件事：
 * - 按配置算布局与参数集。IDR 帧的 VPS、SPS 与 PPS 写在码流缓冲的开头，与基础段
 *   的两个语法寄存器（0x3B4、0x3B8）取自同一份字段，两边不会不一致。
 * - 把控制段与基础段（98 条）、调优段（1321 条）追加到同一张写表。两段合起来正好
 *   覆盖 HEVC 可写表的 1419 个偏移，各一次；一张表一帧写一遍，作业之间不残留
 *   上一个作业的值。
 * - 排好序并按内核的规则核对，再核对 1419 个偏移都在表里：某一段漏写一个偏移时
 *   按 TABLE 拒绝并给出缺的第一个偏移，不补 0。出表前就拿到偏移、取值与字段名。
 * - 码率出参可省：给了就按 venc_rc_hw_params_h265 算码率段，帧 QP 取码率决定的
 *   QP；不给时按固定 QP，写表与不开码率控制的写法逐字节相同。
 * - 给出本帧的片头字段与条数，供探针把码流解析回来比较。
 *
 * 结果判定拿内核读回的状态段判成败：0x02C 的完成位与错误位、0x4000 的字节数、
 * 0x402C 的溢出位，判定次序与 H.264 相同。通过时给出本帧码流的总长度并推进序列
 * 状态，不通过时只写原因，序列状态不动，调用方可以重试同一帧。
 *
 * 外部参数集入口（venc_h265_build_ext、venc_h265_finish_ext）给参数集由宿主写在
 * 码流开头的调用方用：写表与自写参数集时是同一份（同一个静态函数），不写参数集
 * 字节，POC 与参考由调用方逐帧给，结果判定不推进序列状态。
 *
 * POC：IDR 帧的片头写 0，其后每帧加一，按 65536 回绕（log2_max_pic_order_cnt_lsb
 * 是 16）；只有通过判定的帧推进 POC 与参考帧。
 *
 * 本层不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参
 * 给出字段名与取值，由调用方写拒绝原因。
 */

#include <string.h>

#include "venc_h265.h"
#include "venc_wtab.h"

/* 0x02C 的错误位：码流溢出、总线写满、写总线错、读总线错、看门狗与链表错。 */
#define VENC_H265_STATUS_ERROR_MASK   0x000003F0u
#define VENC_H265_STATUS_DONE         0x00000001u

/* 0x402C 的 bit0 是码流写指针溢出。 */
#define VENC_H265_STREAM_OVERFLOW     0x00000001u

/* sli_poc_lsb 的位宽是 16：log2_max_pic_order_cnt_lsb_minus4 是本库的 12。 */
#define VENC_H265_MAX_POC_LSB         (1u << (VENC_H265_LOG2_MAX_POC_LSB_MINUS4 + 4u))

/* 参数集的字节数上限：VPS、SPS 与 PPS 合计最多 72 字节（4096×2304），留近一倍
 * 余量；SPS 不带短期参考集与 VUI，字节数不随其它配置增长。 */
#define VENC_H265_PS_BUF_SIZE         128u

static const char *const build_reason[] = {
   "OK",
   "INPUT",
   "LAYOUT",
   "PS",
   "TYPE",
   "QP",
   "SEQ",
   "STREAM_MIN",
   "STREAM_HDR",
   "FRAME",
   "TABLE",
   "RC",
};

static const char *const finish_reason[] = {
   "OK",
   "INPUT",
   "INCOMPLETE",
   "ERROR",
   "LENGTH_ZERO",
   "LENGTH_MAX",
   "OVERFLOW",
};

static uint32_t
reject (VENC_H265_BUILD_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
      Err->Inner = 0u;
      Err->Detail = 0u;
   }
   return Code;
}

const char *
venc_h265_build_reason_name (uint32_t Code)
{
   if (Code < VENC_H265_BUILD_REJ_TOTAL)
      return build_reason[Code];
   return "?";
}

const char *
venc_h265_finish_reason_name (uint32_t Code)
{
   if (Code < VENC_H265_FINISH_REJ_TOTAL)
      return finish_reason[Code];
   return "?";
}

/* 把控制段与基础段的入参检查原因转到本层：内层码放 Inner，字段与取值原样带出。 */
static uint32_t
reject_frame (VENC_H265_BUILD_ERROR *Err, uint32_t Inner, const char *Field,
              uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = VENC_H265_BUILD_REJ_FRAME;
      Err->Field = Field;
      Err->Value = Value;
      Err->Inner = Inner;
      Err->Detail = 0u;
   }
   return VENC_H265_BUILD_REJ_FRAME;
}

/*
 * 一帧写表的公共步骤：把控制段与基础段、调优段追加到 Priv，排序并按内核的规则
 * 核对，再核对每个可写偏移都在表里，最后把参数集长度、条目数、地址条数、POC 的模
 * 与片头字段填进 Out。两条入口（venc_h265_build 与 venc_h265_build_ext）共用：
 * Frame 的字段已由各自的入口按自己的入参填好，本函数不看别的。
 */
static uint32_t
build_table (const VENC_H265_FRAME *Frame, VENC_WTAB_PRIV *Priv,
             uint64_t ResvStart, uint64_t ResvSize, VENC_H265_OUT *Out,
             uint32_t MaxPocLsb, VENC_H265_BUILD_ERROR *Err)
{
   VENC_H265_FRAME_ERROR FErr;
   VENC_H265_TUNE_ERROR TErr;
   VENC_WTAB_ERROR WErr;
   uint32_t Count;
   uint32_t Addresses = 0u;
   uint32_t Missing = 0u;
   uint32_t I;
   uint32_t Code;

   venc_wtab_init(Priv, VENC_WTAB_FMT_H265E);

   Code = venc_h265_frame_wtab(Frame, Priv, &FErr);
   if (Code != VENC_H265_FRAME_OK)
      return reject_frame(Err, Code, FErr.Field, FErr.Value);

   Code = venc_h265_tune_wtab(Frame, Priv, &TErr);
   if (Code != VENC_H265_TUNE_OK)
      return reject_frame(Err, Code, TErr.Field, TErr.Value);

   Code = venc_wtab_finish(Priv, ResvStart, ResvSize, &WErr);
   if (Code != VENC_WTAB_OK) {
      Code = reject(Err, VENC_H265_BUILD_REJ_TABLE,
                    (WErr.Field != NULL) ? WErr.Field : "table", WErr.Value);
      if (Err != NULL) {
         Err->Inner = WErr.Code;
         Err->Detail = WErr.Reg;
      }
      return Code;
   }

   /* 核对通过的写表升序、不重复、都可写；再要求每个可写偏移都在表里。缺的时候
    * 内层核对本身是通过的，Inner 写 VENC_WTAB_OK，Detail 是缺的第一个偏移。 */
   if (venc_wtab_complete(Priv, &Missing) == 0u) {
      Code = reject(Err, VENC_H265_BUILD_REJ_TABLE, "table.missing",
                    Priv->Count);
      if (Err != NULL) {
         Err->Inner = VENC_WTAB_OK;
         Err->Detail = Missing;
      }
      return Code;
   }

   Count = Priv->Count;
   for (I = 0u; I < Count; I++) {
      if ((Priv->Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u)
         Addresses++;
   }

   Out->HeaderLen = Frame->HeaderLen;
   Out->EntryCount = Count;
   Out->AddressCount = Addresses;
   Out->MaxPocLsb = MaxPocLsb;
   Out->Slice.NalType = venc_h265_nal_type(Frame->FrameType);
   Out->Slice.SliceType = venc_frame_is_intra(Frame->FrameType) ? 2u : 1u;
   Out->Slice.PocLsb = Frame->Poc & (MaxPocLsb - 1u);
   Out->Slice.Qp = Frame->Qp;
   Out->Slice.SliceQpDelta = (int32_t)Frame->Qp - (int32_t)VENC_H265_PIC_INIT_QP;

   return VENC_H265_BUILD_OK;
}

uint32_t
venc_h265_build (const VENC_H265_ENCODE *In, VENC_H265_OUT *Out,
                 VENC_H265_BUILD_ERROR *Err)
{
   VENC_H265_LAYOUT_ERROR LErr;
   VENC_H265_PS_ERROR PsErr;
   VENC_H265_FRAME Frame;
   VENC_RC_HW RcHw;
   VENC_RC_ERROR RcErr;
   VENC_H265_SEQ Seq;
   uint8_t PsBuf[VENC_H265_PS_BUF_SIZE];
   uint32_t HeaderLen;
   uint32_t Qp;
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H265_BUILD_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Inner = 0u;
      Err->Detail = 0u;
   }
   if (Out != NULL) {
      memset(Out, 0, sizeof(*Out));
   }

   if (In == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "encode", 0u);
   if (Out == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "out", 0u);
   if (In->Layout == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "layout", 0u);
   if (In->Ps == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "ps", 0u);
   if (In->Priv == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "priv", 0u);

   if (!venc_frame_type_ok(In->FrameType))
      return reject(Err, VENC_H265_BUILD_REJ_TYPE, "frame.type",
                    In->FrameType);
   /* 码率出参：帧类型须与入参相配（帧内帧对 I、P 帧对 P），帧 QP 取码率控制的
    * 决定。 */
   Qp = In->Qp;
   if (In->Rc != NULL) {
      if (In->Rc->FrameType != venc_frame_rc_type(In->FrameType)) {
         Code = reject(Err, VENC_H265_BUILD_REJ_RC, "rc.frame_type",
                       In->Rc->FrameType);
         if (Err != NULL)
            Err->Inner = VENC_RC_REJ_TYPE;
         return Code;
      }
      Qp = In->Rc->Qp;
   }
   if (Qp > 51u)
      return reject(Err, VENC_H265_BUILD_REJ_QP,
                    (In->Rc != NULL) ? "rc.qp" : "qp", Qp);

   /*
    * 序列状态：本帧写哪一份重建帧；非 IDR 帧（P 与 I）之前要有通过判定的 IDR，
    * POC 是片头 sli_poc_lsb 的 16 位取值。IDR 帧写进片头的 POC 是 0，入参的不看。
    */
   if (In->Seq.RecnIndex > 1u)
      return reject(Err, VENC_H265_BUILD_REJ_SEQ, "seq.recn",
                    In->Seq.RecnIndex);
   if (In->FrameType != VENC_H265_FRAME_IDR) {
      if (In->Seq.HaveIdr != 1u)
         return reject(Err, VENC_H265_BUILD_REJ_SEQ, "seq.have_idr",
                       In->Seq.HaveIdr);
      if (In->Seq.Poc >= VENC_H265_MAX_POC_LSB)
         return reject(Err, VENC_H265_BUILD_REJ_SEQ, "seq.poc", In->Seq.Poc);
   }

   Code = venc_h265_layout(In->Width, In->Height, In->Profile, In->SrcStride,
                           In->Layout, &LErr);
   if (Code != VENC_H265_LAYOUT_OK) {
      Code = reject(Err, VENC_H265_BUILD_REJ_LAYOUT, LErr.Field, LErr.Value);
      if (Err != NULL)
         Err->Inner = LErr.Code;
      return Code;
   }

   /* 参数集先写进本地缓冲：写表没有通过核对时不碰码流缓冲。 */
   Code = venc_h265_write_headers(In->Width, In->Height, In->Profile,
                                  In->LevelMin, PsBuf, sizeof(PsBuf), In->Ps,
                                  &PsErr);
   if (Code != VENC_H265_PS_OK) {
      Code = reject(Err, VENC_H265_BUILD_REJ_PS, PsErr.Field, PsErr.Value);
      if (Err != NULL)
         Err->Inner = PsErr.Code;
      return Code;
   }

   /* 码率段的取值按布局的 CTU 数（64×64）算；被拒时不写码流缓冲。 */
   if (In->Rc != NULL) {
      Code = venc_rc_hw_params_h265(In->Rc, In->Layout->CtbW,
                                    In->Layout->CtbH, &RcHw, &RcErr);
      if (Code != VENC_RC_OK) {
         Code = reject(Err, VENC_H265_BUILD_REJ_RC, RcErr.Field,
                       (uint32_t)RcErr.Value);
         if (Err != NULL)
            Err->Inner = RcErr.Code;
         return Code;
      }
   }

   HeaderLen = In->Ps->VpsLen + In->Ps->SpsLen + In->Ps->PpsLen;
   if (In->FrameType != VENC_H265_FRAME_IDR)
      HeaderLen = 0u;

   if ((uint64_t)In->StreamCap < In->Layout->StreamMin)
      return reject(Err, VENC_H265_BUILD_REJ_STREAM_MIN, "stream.cap",
                    In->StreamCap);
   /* 最小容量是宽 × 高 × 3 / 2 加 64 KiB，总装得下参数集，因此这里只判指针。 */
   if (In->FrameType == VENC_H265_FRAME_IDR && In->StreamCpu == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_STREAM_HDR, "stream.cpu", 0u);

   /* 控制段与基础段用 IDR 的片头字段：POC 是 0。 */
   Seq = In->Seq;
   if (In->FrameType == VENC_H265_FRAME_IDR)
      Seq.Poc = 0u;

   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = In->FrameType;
   Frame.Qp = Qp;
   Frame.Layout = In->Layout;
   Frame.Ps = In->Ps;
   Frame.Poc = Seq.Poc;
   Frame.RecnIndex = Seq.RecnIndex;
   Frame.SrcLuma = In->SrcLuma;
   Frame.SrcChroma = In->SrcChroma;
   Frame.Recn[0] = In->Recn[0];
   Frame.Recn[1] = In->Recn[1];
   Frame.Thumb[0] = In->Thumb[0];
   Frame.Thumb[1] = In->Thumb[1];
   Frame.Cmv[0] = In->Cmv[0];
   Frame.Cmv[1] = In->Cmv[1];
   Frame.Stream = In->Stream;
   Frame.StreamCap = In->StreamCap;
   Frame.HeaderLen = HeaderLen;
   Frame.Rc = (In->Rc != NULL) ? &RcHw : NULL;

   Code = build_table(&Frame, In->Priv, In->ResvStart, In->ResvSize, Out,
                      VENC_H265_MAX_POC_LSB, Err);
   if (Code != VENC_H265_BUILD_OK)
      return Code;

   /* 写表通过之后才写参数集：IDR 帧的码流开头是 VPS、SPS 与 PPS。 */
   if (In->FrameType == VENC_H265_FRAME_IDR)
      memcpy(In->StreamCpu, PsBuf, HeaderLen);

   return VENC_H265_BUILD_OK;
}

/*
 * 外部参数集入口：参数集由调用方写在码流开头，本入口不写参数集字节，片的 NAL 从
 * In->Stream 开始写。
 *
 * 判定的次序：入参的指针 → 布局 → 外部参数集 → 帧类型与 NonRef → QP 与码率出参 →
 * POC 与参考帧的 POC → 码率段的取值 → 两层写表、排序与本地核对、全覆盖判定。
 * 原因码与 venc_h265_build 共用一套；外部参数集的字段被拒时用 VENC_H265_BUILD_REJ_PS，内层码是
 * VENC_H265_EXT_*。
 */
uint32_t
venc_h265_build_ext (const VENC_H265_ENCODE_EXT *In, VENC_H265_OUT *Out,
                     VENC_H265_BUILD_ERROR *Err)
{
   VENC_H265_LAYOUT_ERROR LErr;
   VENC_H265_EXT_ERROR XErr;
   VENC_H265_FRAME Frame;
   VENC_RC_HW RcHw;
   VENC_RC_ERROR RcErr;
   uint32_t MaxPocLsb;
   uint32_t Qp;
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H265_BUILD_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Inner = 0u;
      Err->Detail = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (In == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "encode", 0u);
   if (Out == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "out", 0u);
   if (In->Layout == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "layout", 0u);
   if (In->Ps == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "ps", 0u);
   if (In->PsOut == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "ps_out", 0u);
   if (In->Priv == NULL)
      return reject(Err, VENC_H265_BUILD_REJ_INPUT, "priv", 0u);

   /* 布局：宽高与输入行距由调用方给，profile 取调用方给的参数集字段。 */
   Code = venc_h265_layout(In->Width, In->Height, In->Ps->Profile,
                           In->SrcStride, In->Layout, &LErr);
   if (Code != VENC_H265_LAYOUT_OK) {
      Code = reject(Err, VENC_H265_BUILD_REJ_LAYOUT, LErr.Field, LErr.Value);
      if (Err != NULL)
         Err->Inner = LErr.Code;
      return Code;
   }

   /* 外部参数集：字段由调用方给，本层核对后填出 VENC_H265_PS。被拒时按 PS 报，
    * 内层码是外部参数集的原因码。 */
   Code = venc_h265_ext_ps(In->Ps, In->Width, In->Height, In->PsOut, &XErr);
   if (Code != VENC_H265_EXT_OK) {
      Code = reject(Err, VENC_H265_BUILD_REJ_PS, XErr.Field, XErr.Value);
      if (Err != NULL)
         Err->Inner = XErr.Code;
      return Code;
   }

   /* 帧类型与是否作参考：IDR 必然作参考，给它 NonRef 为 1 按帧类型拒绝；P 帧与
    * 非 IDR 的帧内帧都可以不作参考。 */
   if (!venc_frame_type_ok(In->FrameType))
      return reject(Err, VENC_H265_BUILD_REJ_TYPE, "frame.type",
                    In->FrameType);
   if (In->FrameType == VENC_H265_FRAME_IDR && In->NonRef != 0u)
      return reject(Err, VENC_H265_BUILD_REJ_TYPE, "non_ref", In->NonRef);

   /* 码率出参：帧类型须与入参相配（帧内帧对 I、P 帧对 P），帧 QP 取码率控制的
    * 决定。 */
   Qp = In->Qp;
   if (In->Rc != NULL) {
      if (In->Rc->FrameType != venc_frame_rc_type(In->FrameType)) {
         Code = reject(Err, VENC_H265_BUILD_REJ_RC, "rc.frame_type",
                       In->Rc->FrameType);
         if (Err != NULL)
            Err->Inner = VENC_RC_REJ_TYPE;
         return Code;
      }
      Qp = In->Rc->Qp;
   }
   if (Qp > 51u)
      return reject(Err, VENC_H265_BUILD_REJ_QP,
                    (In->Rc != NULL) ? "rc.qp" : "qp", Qp);

   /*
    * 参考帧的 POC：片头的 delta_poc_s0_minus1 是当前 POC 减参考 POC 减一，取值
    * 0～2^15−1（7.4.8）。POC 由调用方逐帧给，库不猜回绕的结果：参考帧的 POC 必须
    * 小于当前的，差不超过 32768。
    */
   if (In->FrameType == VENC_H265_FRAME_P) {
      if (In->RefPoc >= In->Poc)
         return reject(Err, VENC_H265_BUILD_REJ_SEQ, "ref_poc", In->RefPoc);
      if (In->Poc - In->RefPoc > 0x8000u)
         return reject(Err, VENC_H265_BUILD_REJ_SEQ, "ref_poc", In->RefPoc);
   }

   /* 码率段的取值按布局的 CTU 数（64×64）算。 */
   if (In->Rc != NULL) {
      Code = venc_rc_hw_params_h265(In->Rc, In->Layout->CtbW,
                                    In->Layout->CtbH, &RcHw, &RcErr);
      if (Code != VENC_RC_OK) {
         Code = reject(Err, VENC_H265_BUILD_REJ_RC, RcErr.Field,
                       (uint32_t)RcErr.Value);
         if (Err != NULL)
            Err->Inner = RcErr.Code;
         return Code;
      }
   }

   /*
    * POC 的模取调用方的参数集：片头的 POC 低位按它取模。装进现有的帧写表入参：
    * RecnIndex 恒 0，本帧写的三块放下标 0、参考读的三块放下标 1 并另填三个追加
    * 字段（外部参数集入口逐块给）；HeaderLen 恒 0，参数集由调用方写在码流开头。
    */
   MaxPocLsb = 1u << (In->PsOut->Log2MaxPocLsbMinus4 + 4u);

   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = In->FrameType;
   Frame.Qp = Qp;
   Frame.Layout = In->Layout;
   Frame.Ps = In->PsOut;
   Frame.Poc = In->Poc;
   Frame.RecnIndex = 0u;
   Frame.SrcLuma = In->SrcLuma;
   Frame.SrcChroma = In->SrcChroma;
   Frame.Recn[0] = In->RecnWrite;
   Frame.Recn[1] = In->RecnRef;
   Frame.Thumb[0] = In->ThumbWrite;
   Frame.Thumb[1] = In->ThumbRef;
   Frame.Cmv[0] = In->CmvWrite;
   Frame.Cmv[1] = In->CmvRef;
   Frame.Stream = In->Stream;
   Frame.StreamCap = In->StreamCap;
   Frame.HeaderLen = 0u;
   Frame.Rc = (In->Rc != NULL) ? &RcHw : NULL;
   Frame.NonRef = In->NonRef;
   Frame.RefPoc = In->RefPoc;
   Frame.HasRefPoc = (In->FrameType == VENC_H265_FRAME_P) ? 1u : 0u;
   Frame.RecnRef = In->RecnRef;
   Frame.ThumbRef = In->ThumbRef;
   Frame.CmvRef = In->CmvRef;
   Frame.Roi = In->Roi;

   return build_table(&Frame, In->Priv, In->ResvStart, In->ResvSize, Out,
                      MaxPocLsb, Err);
}

static uint32_t
reject_finish (VENC_H265_FINISH_ERROR *Err, uint32_t Code, const char *Field,
               uint32_t Value, uint32_t Bits, uint32_t Limit)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
      Err->Bits = Bits;
      Err->Limit = Limit;
   }
   return Code;
}

/*
 * 状态段的判定：两条入口共用。Status 与 Out 的指针由各自的入口先判过；这里按
 * 0x02C 的完成位与错误位、0x4000 的字节数、0x402C 的溢出位判，通过时把本帧码流的
 * 总长度（HeaderLen 加 0x4000）写进 Out->FrameBytes。
 */
static uint32_t
finish_status (const VENC_H265_STATUS *Status, VENC_H265_OUT *Out,
               VENC_H265_FINISH_ERROR *Err)
{
   uint64_t Total;
   uint32_t Errors;

   /* POC 的模由入口通过时写进 Out；为 0 说明 Out 不是入口通过后的出参。 */
   if (Out->MaxPocLsb == 0u)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "out.max_poc_lsb",
                           0u, 0u, 0u);

   /* 完成位先于错误位：安全清除的 bit2 会与错误位一起出现，没有 bit0 就没有
    * 完成过一帧，不论错误位如何。 */
   if ((Status->Status & VENC_H265_STATUS_DONE) == 0u)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INCOMPLETE, "status.reg",
                           Status->Status, 0u, 0u);

   Errors = Status->Status & VENC_H265_STATUS_ERROR_MASK;
   if (Errors != 0u)
      return reject_finish(Err, VENC_H265_FINISH_REJ_ERROR, "status.reg",
                           Status->Status, Errors, 0u);

   if (Status->StreamBytes == 0u)
      return reject_finish(Err, VENC_H265_FINISH_REJ_LENGTH_ZERO,
                           "status.length", 0u, 0u, Status->StreamCap);

   Total = (uint64_t)Out->HeaderLen + (uint64_t)Status->StreamBytes;
   if (Total > (uint64_t)Status->StreamCap)
      return reject_finish(Err, VENC_H265_FINISH_REJ_LENGTH_MAX,
                           "status.length", Status->StreamBytes, 0u,
                           Status->StreamCap);

   if ((Status->WritePtr & VENC_H265_STREAM_OVERFLOW) != 0u)
      return reject_finish(Err, VENC_H265_FINISH_REJ_OVERFLOW,
                           "status.writeptr", Status->WritePtr, 0u,
                           Status->StreamCap);

   Out->FrameBytes = (uint32_t)Total;

   return VENC_H265_FINISH_OK;
}

uint32_t
venc_h265_finish (const VENC_H265_STATUS *Status, VENC_H265_OUT *Out,
                  VENC_H265_SEQ *Seq, VENC_H265_FINISH_ERROR *Err)
{
   uint32_t Code;

   if (Err != NULL) {
      Err->Code = VENC_H265_FINISH_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Bits = 0u;
      Err->Limit = 0u;
   }

   if (Status == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "status", 0u, 0u,
                           0u);
   if (Out == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "out", 0u, 0u, 0u);
   if (Seq == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "seq", 0u, 0u, 0u);

   Code = finish_status(Status, Out, Err);
   if (Code != VENC_H265_FINISH_OK)
      return Code;

   /*
    * 推进序列状态：下一帧写另一份重建帧；POC 加一，按 Out 的 MaxPocLsb（本库的
    * 参数集固定 65536）回绕（H.265 的 8.3.1：sli_poc_lsb 按模回绕）。IDR 帧之后
    * 的第一帧 POC 是 1，序列从此有可参考的帧。失败的帧不走这里：序列状态不动，
    * 调用方可以重试同一帧。
    */
   Seq->RecnIndex ^= 1u;
   if (Out->Slice.NalType == VENC_H265_NAL_IDR_W_RADL) {
      Seq->Poc = 1u;
      Seq->HaveIdr = 1u;
   } else {
      Seq->Poc = (Seq->Poc + 1u) % Out->MaxPocLsb;
   }

   return VENC_H265_FINISH_OK;
}

/*
 * 外部参数集入口的结果判定：判定的次序、原因码与 venc_h265_finish 相同。本入口的
 * 参数集由宿主写在码流开头，Out->HeaderLen 是 0，因此 FrameBytes 就是 0x4000 的
 * 读数。库不接收也不推进序列状态：POC 与重建帧由调用方逐帧给。
 */
uint32_t
venc_h265_finish_ext (const VENC_H265_STATUS *Status, VENC_H265_OUT *Out,
                      VENC_H265_FINISH_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VENC_H265_FINISH_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Bits = 0u;
      Err->Limit = 0u;
   }

   if (Status == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "status", 0u, 0u,
                           0u);
   if (Out == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "out", 0u, 0u, 0u);

   return finish_status(Status, Out, Err);
}

/*
 * 把一帧的结果换成码率控制 venc_rc_frame_end 的入参：实际位数是本帧码流的总长度
 * （Out->FrameBytes，IDR 帧含参数集）乘 8；QP 和是内核读回的 0x400C（各块 QP
 * 之和），原样传入；块数是平均 QP 的除数，取编码尺寸（宽、高各按 8 对齐）里的
 * 8×8 块数：硬件的 QP 和只累加编码尺寸里的块（开发板实测 1920×1080 固定 QP 10
 * 时 QP 和 324000，即 32400 块）。MPP 的 vepu580_h265_set_feedback 除以 CTU 数乘
 * 64（mb8_num，1920×1080 是 32640），宽或高不是 64 的倍数时比实际块数多，算出的
 * 平均 QP 偏小，本库不照它。Out 须是 venc_h265_finish 通过后的出参（FrameBytes
 * 非 0）。成功返回 VENC_H265_FINISH_OK；Err 可省。
 *
 * 位数按整条码流算，比厂商只算硬件写的部分多参数集的几十字节：码率约束的是整条
 * 码流。
 */
uint32_t
venc_h265_rc_result (const VENC_H265_OUT *Out, const VENC_H265_LAYOUT *Layout,
                     uint32_t QpSum, VENC_RC_RESULT *Res,
                     VENC_H265_FINISH_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VENC_H265_FINISH_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Bits = 0u;
      Err->Limit = 0u;
   }

   if (Out == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "out", 0u, 0u, 0u);
   if (Layout == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "layout", 0u, 0u,
                           0u);
   if (Res == NULL)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "result", 0u, 0u,
                           0u);
   /* 结果判定没有通过时 FrameBytes 是 0：没有码流长度，算不出位数。 */
   if (Out->FrameBytes == 0u)
      return reject_finish(Err, VENC_H265_FINISH_REJ_INPUT, "out.frame_bytes",
                           0u, 0u, 0u);

   Res->FrameBits = (uint64_t)Out->FrameBytes * 8u;
   Res->QpSum = QpSum;
   Res->QpBlocks = (Layout->CodedW / 8u) * (Layout->CodedH / 8u);

   return VENC_H265_FINISH_OK;
}
