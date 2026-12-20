/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的表面表与跨帧推导（VDPU981）。
 *
 * 标准 DXVA 只给本帧的图像参数与 8 个 DPB 槽到纹理号的映射，不给每个参考帧
 * 解码时的 order hint、OrderHints[8]、frame_type 与 mi 尺寸，也不给
 * ref_frame_sign_bias、skip_mode_frame[2]、coded_lossless、last_active_seg、
 * preskip_segid。调用方在每帧提交成功后用 vcodec_av1_surface_commit 把本帧的
 * 这些元数据写进表面表；下一帧用 vcodec_av1_state_derive 按表面表重建
 * RefOrderHint[]，再按规范算出上述取值。
 *
 * 推导的规则：
 *   - get_relative_dist（规范 5.9.3）：order_hint_bits 为 0 时返回 0；否则
 *     m = 1 << (order_hint_bits − 1)，diff 按 2^32 取模，(diff & (m−1)) −
 *     (diff & m) 作有符号返回，跨 2^bits 的回绕自动落在 −m～m−1。
 *   - ref_frame_sign_bias 与 OrderHints（规范 5.9.2 末尾）：帧内帧全 0；其余
 *     帧对 LAST～ALTREF 七个参考，hint 取自 RefOrderHint[ref_frame_idx[i]]，
 *     符号位 = get_relative_dist(hint, OrderHint) > 0。frame_refs[i].Index 就是
 *     ref_frame_idx[i]（DPB 槽），RefFrameMapTextureIndex[槽] 给纹理号。
 *   - skip_mode_frame（规范 5.9.22）：FrameIsIntra、reference_select 为 0、
 *     order_hint_bits 为 0 或没有前向参考时不允许；否则在有效参考里找最近的前向
 *     （dist < 0）与后向（dist > 0）参考，没有后向时再找次近的前向，两块取下标
 *     较小者为 SkipModeFrame[0]、较大者为 [1]，值加 LAST_FRAME。reference_select
 *     取 DXVA 的 coding.reference_mode；coding.skip_mode 是块级用的
 *     skip_mode_present，不参与本推导，由写表层决定是否使用这两帧。
 *   - coded_lossless（规范 5.9.2）：base_q_idx 加各段 ALT_Q 后都得 0，且五个
 *     delta_q 都为 0；ALT_Q 只在 segmentation.enabled 为 1 时生效。
 *   - last_active_seg、preskip_segid（规范 5.9.14）：遍历八个段的八个 feature，
 *     有任一 feature 的段号即 last_active_seg；feature 号 ≥ SEG_LVL_REF_FRAME
 *     时 preskip_segid 置 1；segmentation.enabled 为 0 时两者都是 0。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_state_reason[] = {
   "OK",
   "POINTER",
};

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

const char *
vcodec_av1_state_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_STATE_REJ_TOTAL)
      return av1_state_reason[Code];
   return "?";
}

int32_t
vcodec_av1_relative_dist (uint32_t A, uint32_t B, uint32_t OrderHintBits)
{
   uint32_t Diff, M, Bits = OrderHintBits;

   if (Bits == 0u)
      return 0;
   if (Bits > VCODEC_AV1_ORDER_HINT_BITS_MAX)
      Bits = VCODEC_AV1_ORDER_HINT_BITS_MAX;
   M = 1u << (Bits - 1u);
   Diff = A - B;                 /* 负数用补码，低 m 位即模 2^bits 的差 */
   return (int32_t)((Diff & (M - 1u)) - (Diff & M));
}

/* 重建 RefOrderHint[槽]：槽经 RefFrameMapTextureIndex 找到纹理号，纹理号对应的
 * 表面有效时取它的 OrderHint；无效槽为 0，并在 ValidMask 里不置位。 */
static void
rebuild_ref_order_hints (const DXVA_PicParams_AV1 *Pp,
                         const VCODEC_AV1_SURFACE *Surfaces,
                         uint32_t RefOrderHints[VCODEC_AV1_NUM_REF_FRAMES],
                         uint32_t *ValidMask)
{
   uint32_t Slot, Tex;

   *ValidMask = 0u;
   for (Slot = 0u; Slot < VCODEC_AV1_NUM_REF_FRAMES; Slot++) {
      RefOrderHints[Slot] = 0u;
      Tex = Pp->RefFrameMapTextureIndex[Slot];
      if (Tex >= VCODEC_AV1_SURFACE_COUNT)
         continue;
      if (!Surfaces[Tex].Valid)
         continue;
      RefOrderHints[Slot] = Surfaces[Tex].OrderHint;
      *ValidMask |= 1u << Slot;
   }
}

/* 规范 5.9.22 的 skip_mode_params：先找前向与后向，没有后向时找次近的前向。 */
static void
derive_skip_mode (const DXVA_PicParams_AV1 *Pp,
                  const uint32_t RefOrderHints[VCODEC_AV1_NUM_REF_FRAMES],
                  uint32_t ValidMask, uint32_t Bits, uint32_t CurHint,
                  uint32_t FrameIsIntra, uint32_t RefSelect,
                  uint32_t EnableOH, VCODEC_AV1_FRAME *F)
{
   int ForwardIdx = -1, BackwardIdx = -1, SecondForwardIdx = -1;
   uint32_t ForwardHint = 0u, BackwardHint = 0u, SecondForwardHint = 0u;
   uint32_t i, Slot, Hint;
   int32_t Dist;

   F->SkipModeAllowed = 0u;
   F->SkipModeFrame[0] = 0u;
   F->SkipModeFrame[1] = 0u;

   if (FrameIsIntra || RefSelect == 0u || EnableOH == 0u)
      return;

   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      Slot = Pp->frame_refs[i].Index;
      if (Slot >= VCODEC_AV1_NUM_REF_FRAMES ||
          ((ValidMask >> Slot) & 1u) == 0u)
         continue;                    /* 无效参考不参与前后参考的挑选 */
      Hint = RefOrderHints[Slot];
      Dist = vcodec_av1_relative_dist(Hint, CurHint, Bits);
      if (Dist < 0) {
         if (ForwardIdx < 0 ||
             vcodec_av1_relative_dist(Hint, ForwardHint, Bits) > 0) {
            ForwardIdx = (int)i;
            ForwardHint = Hint;
         }
      } else if (Dist > 0) {
         if (BackwardIdx < 0 ||
             vcodec_av1_relative_dist(Hint, BackwardHint, Bits) < 0) {
            BackwardIdx = (int)i;
            BackwardHint = Hint;
         }
      }
   }

   if (ForwardIdx < 0)
      return;
   if (BackwardIdx >= 0) {
      F->SkipModeAllowed = 1u;
      F->SkipModeFrame[0] = VCODEC_AV1_REF_LAST +
         (uint32_t)(ForwardIdx < BackwardIdx ? ForwardIdx : BackwardIdx);
      F->SkipModeFrame[1] = VCODEC_AV1_REF_LAST +
         (uint32_t)(ForwardIdx > BackwardIdx ? ForwardIdx : BackwardIdx);
      return;
   }

   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      Slot = Pp->frame_refs[i].Index;
      if (Slot >= VCODEC_AV1_NUM_REF_FRAMES ||
          ((ValidMask >> Slot) & 1u) == 0u)
         continue;
      Hint = RefOrderHints[Slot];
      if (vcodec_av1_relative_dist(Hint, ForwardHint, Bits) < 0) {
         if (SecondForwardIdx < 0 ||
             vcodec_av1_relative_dist(Hint, SecondForwardHint, Bits) > 0) {
            SecondForwardIdx = (int)i;
            SecondForwardHint = Hint;
         }
      }
   }
   if (SecondForwardIdx < 0)
      return;
   F->SkipModeAllowed = 1u;
   F->SkipModeFrame[0] = VCODEC_AV1_REF_LAST +
      (uint32_t)(ForwardIdx < SecondForwardIdx ? ForwardIdx : SecondForwardIdx);
   F->SkipModeFrame[1] = VCODEC_AV1_REF_LAST +
      (uint32_t)(ForwardIdx > SecondForwardIdx ? ForwardIdx : SecondForwardIdx);
}

uint32_t
vcodec_av1_state_derive (const DXVA_PicParams_AV1 *Pp,
                         const VCODEC_AV1_SURFACE *Surfaces,
                         VCODEC_AV1_FRAME *Out,
                         VCODEC_LAYOUT_ERROR *Err)
{
   VCODEC_AV1_FRAME F;
   uint32_t RefOrderHints[VCODEC_AV1_NUM_REF_FRAMES];
   uint32_t ValidMask;
   uint32_t Bits, CurHint, EnableOH, FrameIsIntra, RefSelect;
   uint32_t i, Slot, Hint, Seg, Feat, QIndex, SlotValid;
   int32_t Q;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_STATE_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_STATE_REJ_POINTER, "pp", 0u);
   if (Surfaces == NULL)
      return reject(Err, VCODEC_AV1_STATE_REJ_POINTER, "surfaces", 0u);

   memset(&F, 0, sizeof(F));

   Bits = Pp->order_hint_bits;
   CurHint = Pp->order_hint;
   EnableOH = (Bits != 0u) ? 1u : 0u;
   FrameIsIntra = (Pp->format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY ||
                   Pp->format.frame_type == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY)
                      ? 1u : 0u;
   RefSelect = (Pp->coding.reference_mode != 0u) ? 1u : 0u;

   rebuild_ref_order_hints(Pp, Surfaces, RefOrderHints, &ValidMask);
   memcpy(F.RefOrderHints, RefOrderHints, sizeof(RefOrderHints));
   F.RefValidMask = ValidMask;

   /* 规范 5.9.2：OrderHints[refFrame] 与 RefFrameSignBias[refFrame]。帧内帧的
    * 这一段在规范里不执行，这里显式清 0，与主线对帧内帧的处理一致。 */
   if (!FrameIsIntra) {
      for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
         uint32_t RefFrame = VCODEC_AV1_REF_LAST + i;

         Slot = Pp->frame_refs[i].Index;
         /* 无效或未提交的参考：OrderHints 与符号位都取 0，与主线对无效帧
          * 的处理一致；有效帧的 order hint 即使是 0 也仍然算符号位。 */
         SlotValid = (Slot < VCODEC_AV1_NUM_REF_FRAMES &&
                      ((ValidMask >> Slot) & 1u) != 0u) ? 1u : 0u;
         Hint = SlotValid ? RefOrderHints[Slot] : 0u;
         F.OrderHints[RefFrame] = Hint;
         F.RefFrameSignBias[RefFrame] =
            (SlotValid && EnableOH &&
             vcodec_av1_relative_dist(Hint, CurHint, Bits) > 0) ? 1u : 0u;
      }
   }

   derive_skip_mode(Pp, RefOrderHints, ValidMask, Bits, CurHint,
                    FrameIsIntra, RefSelect, EnableOH, &F);

   /* 规范 5.9.2 的 CodedLossless：五个 delta_q 全 0，且八段的 qindex 全 0。
    * qindex = Clip3(0, 255, base_q_idx + FeatureData[段][ALT_Q])，只有
    * segmentation.enabled 为 1 且该段 ALT_Q 有效时才加。 */
   F.CodedLossless = 1u;
   if (Pp->quantization.y_dc_delta_q != 0 ||
       Pp->quantization.u_dc_delta_q != 0 ||
       Pp->quantization.u_ac_delta_q != 0 ||
       Pp->quantization.v_dc_delta_q != 0 ||
       Pp->quantization.v_ac_delta_q != 0)
      F.CodedLossless = 0u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS && F.CodedLossless; Seg++) {
      QIndex = Pp->quantization.base_qindex;
      if (Pp->segmentation.enabled &&
          (Pp->segmentation.feature_mask[Seg].mask &
           (1u << VCODEC_AV1_SEG_LVL_ALT_Q)) != 0u) {
         Q = (int32_t)Pp->quantization.base_qindex +
             (int32_t)Pp->segmentation.feature_data[Seg]
                                                   [VCODEC_AV1_SEG_LVL_ALT_Q];
         if (Q < 0)
            Q = 0;
         if (Q > 255)
            Q = 255;
         QIndex = (uint32_t)Q;
      }
      if (QIndex != 0u)
         F.CodedLossless = 0u;
   }

   /* 规范 5.9.14 的 LastActiveSegId 与 SegIdPreSkip。feature 号从 0 起，
    * SEG_LVL_REF_FRAME 为 5，规范用 >= 5；segmentation.enabled 为 0 时
    * FeatureEnabled 全 0，两个结果都是 0。 */
   F.LastActiveSegId = 0u;
   F.SegIdPreSkip = 0u;
   if (Pp->segmentation.enabled) {
      for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
         for (Feat = 0u; Feat < VCODEC_AV1_SEG_LVL_MAX; Feat++) {
            if ((Pp->segmentation.feature_mask[Seg].mask & (1u << Feat)) == 0u)
               continue;
            F.LastActiveSegId = Seg;
            if (Feat >= VCODEC_AV1_SEG_LVL_REF_FRAME)
               F.SegIdPreSkip = 1u;
         }
      }
   }

   if (Out != NULL)
      memcpy(Out, &F, sizeof(F));
   return VCODEC_AV1_STATE_OK;
}

void
vcodec_av1_surface_commit (const DXVA_PicParams_AV1 *Pp,
                           VCODEC_AV1_SURFACE *Surfaces,
                           const VCODEC_AV1_FRAME *Frame,
                           uint64_t LumaAddr, uint64_t ChromaAddr,
                           uint64_t MvAddr, uint8_t *Cdf)
{
   VCODEC_AV1_SURFACE *S;
   uint32_t Tex;

   if (Pp == NULL || Surfaces == NULL || Frame == NULL)
      return;
   Tex = Pp->CurrPicTextureIndex;
   if (Tex >= VCODEC_AV1_SURFACE_COUNT)
      return;

   S = &Surfaces[Tex];
   S->LumaAddr = LumaAddr;
   S->ChromaAddr = ChromaAddr;
   S->MvAddr = MvAddr;
   /* 宽取 DXVA 的 width：超分辨率时是放大后的宽。VDPU981 写入 DPB 的是放大后
    * 的宽度，下一帧作为参考时 REF_WIDTH / REF_HOR_SCALE 按它算；MiCols 仍按
    * 水平下采样后的编码宽算。 */
   S->Width = Pp->width;
   S->Height = Pp->height;
   S->BitDepth = Pp->bitdepth;
   S->FrameType = Pp->format.frame_type;
   S->OrderHint = Pp->order_hint;
   memcpy(S->OrderHints, Frame->OrderHints, sizeof(S->OrderHints));
   /* MI 网格按编码宽高算（规范 5.9.9 的 compute_image_size）：超分辨率时宽是
    * 水平下采样后的宽，不是 DXVA 的 width（放大后的宽）。 */
   S->MiCols = vcodec_av1_mi_cols(Pp);
   S->MiRows = vcodec_av1_mi_rows(Pp);
   S->Valid = 1u;
   S->Cdf = Cdf;
}
