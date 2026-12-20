/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VP9 的跨帧状态：每帧先按当前状态与 DXVA 图像参数算出全部跨帧取值（纯计
 * 算，不改状态），提交成功后再用本帧值更新状态；失败路径不动状态。
 *
 * 帧上下文的复位与选择按规范"与过去独立"（libvpx 的 vp9_setup_past_
 * independence，MPP 的解析器与规范一致）：这条规则只在帧内帧与容错帧上被
 * 调用，帧间帧不复位；帧内帧与容错帧一律用第 0 个上下文，reset_frame_
 * context 为 2 时复位的是帧头给出的那个上下文。读侧与写回的寄存器语义：
 * 所有 intraFlag 帧（关键帧与 intra_only）恒从缺省概率表解码（RdProbIdx = 0、
 * ProbFrameNum = 0，见规范 6.2/6.3 与 MPP 的 hal_vp9d_vdpu34x.c），不写回时
 * 保留槽原有的有效位与帧号供后续帧间帧切回；帧间帧上下文有效读该上下文、
 * 无效读缺省表并按 refresh_frame_context 置有效位，写回恒指向本帧上下文、
 * 写不写回由 prob_save_en 决定。容错帧强制
 * refresh_frame_context = 0、frame_parallel_decoding_mode = 1（码流里本来
 * 就不读这两位，标准 DXVA 由主机给值，库按规范自己强制）。
 *
 * 参考的表面号语义按标准 DXVA：frame_refs[k] 是表面号，与 CurrPic、
 * ref_frame_map[j] 同一号空间，编码宽高在 ref_frame_coded_width/height[8]
 * 里按槽取，同一表面占多槽取任一。帧内帧与帧间帧都查槽：MPP 的 HAL 在帧
 * 内帧上仍然写参考的行距、宽高与地址，只不写缩放。无效参考填当前帧尺寸与
 * 当前 colmv，不拒绝，只记缺失位图（帧内帧也记，写表层按它回退地址）。
 *
 * 尺寸界、缩放与位深只在帧间帧上核对；帧内帧不使用参考，宿主沿用旧
 * frame_refs 时参考可以是任意尺寸与位深，不核对。尺寸界按规范第 7.2.5 节：
 * 一个参考在界内指参考不大于本帧 2 倍、本帧不大于参考 16 倍，宽与高同时成
 * 立；三个参考里至少一个在界内即接受本帧（libvpx 的 setup_frame_size_with_refs
 * 与 FFmpeg 同；MPP 任一越界即拒，本库不照 MPP）。越界参考与缺失参考同样回
 * 退，另记越界位图报给调用方；找到槽的参考全部越界时拒绝。缩放寄存器 16
 * 位，这个界恰好把在界内参考的缩放值落在 1024～32768 之间。
 *
 * 位深按规范第 5.16 节须与本帧相同（libvpx、FFmpeg 不同即整帧拒绝；MPP 不
 * 处理）。库在状态里按表面号记最近一次解码的位深，不读调用方的表面表；位深
 * 为 0 的表面（本状态里还没有解码过，例如设备重建或解码器新建后宿主沿用旧表
 * 面）无从判定，不核对。次采样不核对：库只收 4:2:0。
 *
 * 段图两块轮换、上一帧信息与上一帧 colmv 的条件逐条对照 MPP 的 HAL。
 * reg075 在帧内帧上使用本帧的两个状态：段使能清 0、last_intra_only 置 1；
 * reg103 的 last_key_frame_flag 只在上一帧是真 KEY 帧（frame_type == 0）时为 1，
 * intra_only 帧（frame_type == 1, intra_only == 1）时为 0，不能与 reg075 的
 * last_intra_only 共用同一个状态字段。上一帧段使能照 MPP 保持：帧内帧按本帧取值，帧间帧
 * 一旦置 1 就保持到下一个帧内帧。帧号 1～0xffff 循环，与 MPP 解析器给帧号
 * 的范围相同（概率与段图的帧号字段是 16 位）。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_vp9.h"

static const char *const vp9_state_reason[] = {
   "OK",
   "POINTER",
   "SIZE",
   "REF_DIM",
   "REF_FORMAT",
};

const char *
vcodec_vp9_state_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP9_STATE_REJ_TOTAL)
      return vp9_state_reason[Code];
   return "?";
}

static uint32_t
reject (VCODEC_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 无效表面的两种写法：Index7Bits 为 127（bPicEntry 为 0x7F 或 0xFF）。 */
#define VP9_SURFACE_INVALID(s) ((s).Index7Bits == 127u)

/* 一帧是否帧内帧：关键帧或 intra_only 帧。 */
static uint32_t
is_intra (const DXVA_PicParams_VP9 *In)
{
   return (In->frame_type == 0u || In->intra_only != 0u) ? 1u : 0u;
}

/* 把 7 位补码打包：第 i 项在位 7i（reg094 的 4 × 7 位、reg075 低 14 位）。 */
static uint32_t
pack_deltas_7 (const int8_t *Deltas, uint32_t Count)
{
   uint32_t Packed = 0u;
   uint32_t i;

   for (i = 0u; i < Count; i++)
      Packed |= (uint32_t)(Deltas[i] & 0x7f) << (7u * i);
   return Packed;
}

/* 规范第 7.2.5 节的四个条件：2 × 本帧宽 ≥ 参考宽、2 × 本帧高 ≥ 参考高、本帧宽
 * ≤ 16 × 参考宽、本帧高 ≤ 16 × 参考高，同时成立才算在界内。宽不成立时返回 1，
 * 只高不成立时返回 2，在界内返回 0；拒绝时据此选字段名。 */
static uint32_t
ref_dim_fail (uint32_t Width, uint32_t Height, uint32_t RefWidth,
              uint32_t RefHeight)
{
   if (RefWidth > 2u * Width || Width > 16u * RefWidth)
      return 1u;
   if (RefHeight > 2u * Height || Height > 16u * RefHeight)
      return 2u;
   return 0u;
}

/* 缺失参考与越界参考共用的回退：宽高取本帧、缩放恰为 1、帧号 0。写表层另按
 * MissingMask | RefDimMask 把亮度与 colmv 地址回退到当前帧，参考行距、平面大小
 * 与宽高寄存器写 0，硬件的读取因此落在当前帧这块已分配的表面里。 */
static void
ref_fallback (VCODEC_VP9_FRAME *F, uint32_t Ref, const DXVA_PicParams_VP9 *In)
{
   F->RefWidth[Ref] = In->width;
   F->RefHeight[Ref] = In->height;
   F->ScaleHor[Ref] = 1u << 14;
   F->ScaleVer[Ref] = 1u << 14;
   F->RefFrameNum[Ref] = 0u;
}

/* 帧号往前走一号：1～0xffff 循环，0 表示还没有帧。 */
static uint16_t
next_frame_num (uint16_t Last)
{
   return (Last == VCODEC_VP9_FRAME_NUM_MAX) ? 1u : (uint16_t)(Last + 1u);
}

uint32_t
vcodec_vp9_state_init (VCODEC_VP9_STATE *State)
{
   if (State == NULL)
      return reject(NULL, VCODEC_VP9_STATE_REJ_POINTER, "state", 0u);

   memset(State, 0, sizeof(*State));
   State->SegIdFlip = 1u;
   State->LastRefDeltas[0] = 1;
   State->LastRefDeltas[1] = 0;
   State->LastRefDeltas[2] = -1;
   State->LastRefDeltas[3] = -1;
   State->LastModeDeltas[0] = 0;
   State->LastModeDeltas[1] = 0;
   return VCODEC_VP9_STATE_OK;
}

uint32_t
vcodec_vp9_state_frame (const DXVA_PicParams_VP9 *In,
                        const VCODEC_VP9_STATE *State, VCODEC_VP9_FRAME *Out,
                        VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t Valid[4];
   VCODEC_VP9_FRAME F;
   uint32_t Key, Intra, Er, Reset, EffRefresh, EffParallel, Ctx, CtxValid;
   uint32_t ReadValid;
   uint32_t SegRotate, Ref, Slot;

   if (Err != NULL) {
      Err->Code = VCODEC_VP9_STATE_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (In == NULL)
      return reject(Err, VCODEC_VP9_STATE_REJ_POINTER, "in", 0u);
   if (State == NULL)
      return reject(Err, VCODEC_VP9_STATE_REJ_POINTER, "state", 0u);
   if (In->width == 0u || In->height == 0u)
      return reject(Err, VCODEC_VP9_STATE_REJ_SIZE, "width", In->width);

   memset(&F, 0, sizeof(F));

   Key = (In->frame_type == 0u) ? 1u : 0u;
   Intra = is_intra(In);
   Er = (In->error_resilient_mode != 0u) ? 1u : 0u;
   Reset = In->reset_frame_context;

   /* 容错帧的两位强制（`refresh_frame_context` 与 `frame_parallel_decoding_mode`）：
    * 码流里不读，标准 DXVA 由库自己强制。 */
   EffRefresh = (Er != 0u) ? 0u : (In->refresh_frame_context != 0u);
   EffParallel = (Er != 0u) ? 1u : (In->frame_parallel_decoding_mode != 0u);

   /* 帧号（`FrameNum` 与 `ColFrameNum`）。 */
   F.FrameNum = next_frame_num(State->FrameNum);
   F.ColFrameNum = (State->ColFrameNum != 0u) ? State->ColFrameNum : F.FrameNum;

   /* 上下文号：帧内帧与容错帧一律第 0 个（`frame_context_idx` 为 0）。 */
   Ctx = (Intra != 0u || Er != 0u) ? 0u : In->frame_context_idx;
   F.Ctx = Ctx;

   /* 复位：只在帧内帧与容错帧上发生，先在本地副本里做，
    * commit 时才落进状态。 */
   memcpy(Valid, State->CtxValid, sizeof(Valid));
   if (Intra != 0u || Er != 0u) {
      if (Key != 0u || Er != 0u || Reset == 3u) {
         Valid[0] = 0u;
         Valid[1] = 0u;
         Valid[2] = 0u;
         Valid[3] = 0u;
      } else if (Reset == 2u) {
         Valid[In->frame_context_idx] = 0u;
      }
   }

   /* 概率表的读侧与写回：所有 intraFlag 帧（关键帧与 intra_only）恒从缺省概率
    * 表解码（规范 6.2/6.3）：硬件若同时看到 intra_only 与帧间保存概率表，熵解码
    * 会卡死到看门狗超时，因此 ReadValid 恒置 0；槽的有效位与帧号保留，供后续
    * 帧间帧切回。帧间帧有效读该上下文，无效读缺省表并把有效位按 refresh 置上；
    * 写回恒指向本帧上下文，写不写由 prob_save_en 决定。 */
   CtxValid = Valid[Ctx];
   ReadValid = (Intra != 0u) ? 0u : CtxValid;
   F.CtxValid = ReadValid;
   F.RdProbIdx = (ReadValid != 0u) ? Ctx + 1u : 0u;
   F.ProbFrameNum = (ReadValid != 0u) ? State->CtxFrameNum[Ctx] : 0u;
   F.WrProbIdx = Ctx + 1u;
   F.ProbSaveEn = EffRefresh;
   F.RefreshEn = (EffParallel != 0u) ? 0u : 1u;
   if (ReadValid == 0u)
      Valid[Ctx] |= EffRefresh;
   /* 该上下文本帧会被写回（无效重建或非并行解码）时，概率帧号记本帧号；其余
    * 三个上下文的帧号原样带到提交之后，下次读它们时经 reg099 交回。commit 整组
    * 覆盖状态，因此四项都要先取状态里的值。与 MPP 的 prob_ref_poc 相同：只改
    * 本帧上下文的一项。 */
   memcpy(F.CtxFrameNumNext, State->CtxFrameNum, sizeof(F.CtxFrameNumNext));
   if (Intra != 0u && EffRefresh == 0u && CtxValid == 1u) {
      /* intraFlag 帧不写回：保留槽原有的有效位与帧号，不被本帧帧号冲掉。 */
      Valid[Ctx] = CtxValid;
      F.CtxFrameNumNext[Ctx] = State->CtxFrameNum[Ctx];
   } else {
      F.CtxFrameNumNext[Ctx] = (CtxValid == 0u || EffParallel == 0u)
                                  ? F.FrameNum : State->CtxFrameNum[Ctx];
   }
   memcpy(F.CtxValidNext, Valid, sizeof(Valid));

   /* 参考（第 18、19、28 行），分两遍。
    *
    * 第一遍：表面号找槽，槽给编码宽高；无效或找不到槽填当前帧并记缺失位
    * 图，不拒绝。帧间帧上找到槽的参考按规范第 7.2.5 节的四个条件判在界内：
    * 越界的记 RefDimMask，在界内的算缩放。尺寸界与缩放只在帧间帧上算（MPP
    * 解析器与 libvpx 的 setup_frame_size_with_refs 都在帧间分支里），帧内帧
    * 的缩放保持 0，写表层在帧内帧上写 0。
    *
    * 第一遍之后按 libvpx 的次序判两条整帧拒绝：先尺寸——找到槽的参考至少
    * 一个、却没有一个在界内（规范要求至少一个在界内；三个都缺失属于宿主没
    * 给参考，照缺失参考处理，不在此列）；再位深——找到槽、状态里记有位深
    * 的参考（含越界参考）与本帧位深不同（规范第 5.16 节）。两条都成立时只
    * 报尺寸。
    *
    * 越界参考在符合规范的码流里不会被任何块用到（规范第 8.5.2.3 节），它
    * 的缩放算式值又可能超出 16 位缩放寄存器，因此与缺失参考同样回退。 */
   {
      uint32_t Surface[3];
      uint32_t FoundMask = 0u, FirstDim = 3u, FirstDimWhy = 0u;
      uint32_t BitDepth = 8u + In->BitDepthMinus8Luma;

      for (Ref = 0u; Ref < 3u; Ref++) {
         uint32_t Found = 0u, Why;

         Surface[Ref] = In->frame_refs[Ref].Index7Bits;
         if (VP9_SURFACE_INVALID(In->frame_refs[Ref]))
            Surface[Ref] = 127u;

         if (Surface[Ref] != 127u) {
            for (Slot = 0u; Slot < 8u; Slot++) {
               if (VP9_SURFACE_INVALID(In->ref_frame_map[Slot]))
                  continue;
               if (In->ref_frame_map[Slot].Index7Bits == Surface[Ref]) {
                  F.RefWidth[Ref] = In->ref_frame_coded_width[Slot];
                  F.RefHeight[Ref] = In->ref_frame_coded_height[Slot];
                  Found = 1u;
                  break;
               }
            }
         }

         if (Found == 0u) {
            F.MissingMask |= 1u << Ref;
            ref_fallback(&F, Ref, In);
            continue;
         }
         FoundMask |= 1u << Ref;
         if (Intra == 0u) {
            Why = ref_dim_fail(In->width, In->height, F.RefWidth[Ref],
                               F.RefHeight[Ref]);
            if (Why != 0u) {
               F.RefDimMask |= 1u << Ref;
               if (FirstDim == 3u) {
                  FirstDim = Ref;
                  FirstDimWhy = Why;
               }
            } else {
               F.ScaleHor[Ref] = (F.RefWidth[Ref] << 14) / In->width;
               F.ScaleVer[Ref] = (F.RefHeight[Ref] << 14) / In->height;
            }
         }
         F.RefFrameNum[Ref] = State->SurfaceFrameNum[Surface[Ref]];
      }

      if (Intra == 0u) {
         if (FoundMask != 0u && F.RefDimMask == FoundMask)
            return (FirstDimWhy == 1u)
                      ? reject(Err, VCODEC_VP9_STATE_REJ_REF_DIM,
                               "ref_frame_coded_width", F.RefWidth[FirstDim])
                      : reject(Err, VCODEC_VP9_STATE_REJ_REF_DIM,
                               "ref_frame_coded_height",
                               F.RefHeight[FirstDim]);
         for (Ref = 0u; Ref < 3u; Ref++) {
            uint32_t RefDepth;

            if (((FoundMask >> Ref) & 1u) == 0u)
               continue;
            RefDepth = State->SurfaceBitDepth[Surface[Ref]];
            if (RefDepth != 0u && RefDepth != BitDepth)
               return reject(Err, VCODEC_VP9_STATE_REJ_REF_FORMAT,
                             "ref_bit_depth", RefDepth);
         }
         for (Ref = 0u; Ref < 3u; Ref++) {
            if (((F.RefDimMask >> Ref) & 1u) != 0u)
               ref_fallback(&F, Ref, In);
         }
      }
   }

   /* 上一帧信息（第 20、22 行）：reg067～074、reg094 与 reg103 的
    * last_key_frame_flag 取状态里的上一帧真 KEY 标记（State->LastKey）；reg075 的
    * last_intra_only 取 State->LastIntraOnly，并在帧内帧上按 MPP 的赋值次序改用
    * 本帧状态：段使能清 0、last_intra_only 置 1。reg094 与 reg075 的 mode_deltas
    * 在帧内帧清 0。 */
   memcpy(F.LastFeatureMask, State->LastFeatureMask,
          sizeof(F.LastFeatureMask));
   memcpy(F.LastFeatureData, State->LastFeatureData,
          sizeof(F.LastFeatureData));
   F.LastAbsDelta = State->LastAbsDelta;
   F.SegEnLast = (Intra != 0u) ? 0u :
                 ((State->LastSegEnabled != 0u) ? 1u : 0u);
   F.ShowLast = (State->LastShowFrame != 0u) ? 1u : 0u;
   F.IntraOnlyLast = (Intra != 0u) ? 1u :
                     ((State->LastIntraOnly != 0u) ? 1u : 0u);
   F.SizeEq = (In->width == State->LastWidth &&
               In->height == State->LastHeight) ? 1u : 0u;
   F.RefDeltas28 = (Intra != 0u) ? 0u : pack_deltas_7(State->LastRefDeltas, 4u);
   F.ModeDeltas14 = (Intra != 0u) ? 0u : pack_deltas_7(State->LastModeDeltas, 2u);
   F.LastIntraOnlyFlag = (State->LastIntraOnly != 0u) ? 1u : 0u;
   F.LastKeyFlag = (State->LastKey != 0u) ? 1u : 0u;

   /* 段图轮换：四条件任一成立即翻转；本帧寄存器按翻转前的标志选块，轮换
    * 帧的 reg100 写 0。两块对称，要求的只是轮换帧的 reg169 在下一个轮换帧
    * 成为 reg168。本库标志为 1 时 reg168 取第 0 块、reg169 取第 1 块；MPP
    * 的 last_segid_flag 为 1 时 reg168 取 offset_segid_last 即第 1 块，物理
    * 块次序与本库相反，不影响结果。 */
   SegRotate = ((In->stVP9Segments.enabled != 0u &&
                 In->stVP9Segments.update_map != 0u) ||
                In->width != State->LastWidth ||
                In->height != State->LastHeight ||
                Intra != 0u || Er != 0u) ? 1u : 0u;
   F.SegRotate = SegRotate;
   F.SegUpdate = SegRotate;
   F.SegIdFrameNum = (SegRotate != 0u) ? 0u : State->SegIdFrameNum;
   F.SegBlockLast = 1u - State->SegIdFlip;
   F.SegBlockCur = State->SegIdFlip;

   /* 上一帧段图读全 0 区：规范第 7.2 节 setup_past_independence 在帧内帧与
    * 容错帧上把 PrevSegmentIds 清 0；宽高变化时 FFmpeg 丢掉段图参考、libvpx
    * 清 last_frame_seg_map，预测段号同样是 0。硬件没有"不读上一帧段图"的
    * 寄存器，按 reg168 读，这里让它读一块常为 0 的区域。本帧写出的段图仍然
    * 进轮换，下一张不满足这些条件的帧仍读它。 */
   F.SegLastZero = (Intra != 0u || Er != 0u ||
                    In->width != State->LastWidth ||
                    In->height != State->LastHeight) ? 1u : 0u;

   /* 上一帧 colmv（`PrevColmvAddr` 与 `ColmvSwap`）：MPP 在帧开始先把 pre_mv_base_addr 换成
    * mv_base_addr（最近一次输出的 colmv），再把 mv_base_addr 换成本帧。
    * 隐藏帧不把参考向前推进；初始 0 由写表层回退成当前 colmv。 */
   F.ColmvSwap = (Intra == 0u && Er == 0u &&
                  State->LastShowFrame != 0u) ? 1u : 0u;
   F.PrevColmvAddr = (F.ColmvSwap != 0u && State->LastColmvAddr != 0u)
                        ? State->LastColmvAddr : State->PrevColmvAddr;
   /* 帧内帧与容错帧不使用上一帧运动矢量（规范第 7.2.6 节 UsePrevFrameMvs
    * 的条件 d、e）：照 Linux 主线 rkvdec，reg170 指本帧输出面自己的 colmv，
    * 不指向任何一张更早的帧。PrevColmvAddr 的推进不变，仍由 commit 记下。 */
   F.ColmvSelf = (Intra != 0u || Er != 0u) ? 1u : 0u;

   if (Out != NULL)
      memcpy(Out, &F, sizeof(F));
   return VCODEC_VP9_STATE_OK;
}

void
vcodec_vp9_state_commit (const DXVA_PicParams_VP9 *In,
                         const VCODEC_VP9_SURFACE *Surfaces,
                         VCODEC_VP9_STATE *State,
                         const VCODEC_VP9_FRAME *Frame)
{
   uint32_t Curr, SegFlip, i;

   if (In == NULL || State == NULL || Frame == NULL)
      return;

   State->FrameNum = Frame->FrameNum;
   memcpy(State->CtxValid, Frame->CtxValidNext, sizeof(State->CtxValid));
   memcpy(State->CtxFrameNum, Frame->CtxFrameNumNext,
          sizeof(State->CtxFrameNum));
   if (In->show_frame != 0u)
      State->ColFrameNum = Frame->FrameNum;

   SegFlip = (Frame->SegRotate != 0u) ? (1u - State->SegIdFlip)
                                      : State->SegIdFlip;
   State->SegIdFlip = SegFlip;
   if (Frame->SegRotate != 0u)
      State->SegIdFrameNum = Frame->FrameNum;

   Curr = In->CurrPic.Index7Bits;
   if (Curr != 127u) {
      State->SurfaceFrameNum[Curr] = Frame->FrameNum;
      /* 位深随参考保存的是解码时的取值（规范第 8.10 节 RefBitDepth），之后的
       * 帧间帧按它核对参考。 */
      State->SurfaceBitDepth[Curr] = (uint8_t)(8u + In->BitDepthMinus8Luma);
      if (Surfaces != NULL) {
         /* 首次出表时 reg170 回退到当前帧；之后保存本帧决策使用的
          * pre_mv_base_addr，并另存本帧输出供下一帧选择。 */
         if (Frame->PrevColmvAddr != 0u)
            State->PrevColmvAddr = Frame->PrevColmvAddr;
         else if (State->PrevColmvAddr == 0u)
            State->PrevColmvAddr = Surfaces[Curr].ColmvAddress;
         State->LastColmvAddr = Surfaces[Curr].ColmvAddress;
      }
   }

   /* 上一帧信息用本帧值更新。段使能例外，照 MPP 的两步赋值：
    * 帧内帧先清 0 再取本帧值；帧间帧只在原值为 0 时取本帧值，置 1 后保持
    * 到下一个帧内帧。段关闭的帧不轮换段图，上一块段图在其后仍然有效。 */
   State->LastAbsDelta = In->stVP9Segments.abs_delta;
   for (i = 0u; i < 4u; i++)
      State->LastRefDeltas[i] = In->ref_deltas[i];
   for (i = 0u; i < 2u; i++)
      State->LastModeDeltas[i] = In->mode_deltas[i];
   for (i = 0u; i < 8u; i++) {
      State->LastFeatureMask[i] = In->stVP9Segments.feature_mask[i];
      State->LastFeatureData[i][0] = In->stVP9Segments.feature_data[i][0];
      State->LastFeatureData[i][1] = In->stVP9Segments.feature_data[i][1];
      State->LastFeatureData[i][2] = In->stVP9Segments.feature_data[i][2];
      State->LastFeatureData[i][3] = In->stVP9Segments.feature_data[i][3];
   }
   if (is_intra(In) != 0u || State->LastSegEnabled == 0u)
      State->LastSegEnabled = (In->stVP9Segments.enabled != 0u) ? 1u : 0u;
   State->LastShowFrame = (In->show_frame != 0u) ? 1u : 0u;
   State->LastWidth = In->width;
   State->LastHeight = In->height;
   State->LastIntraOnly = (uint8_t)is_intra(In);
   State->LastKey = (In->frame_type == 0u) ? 1u : 0u;
}
