/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的运动矢量投影段（VDPU981）。
 *
 * 规范 7.9 的运动场投影让解码器从参考帧的 mv 区取运动矢量，按 order hint 的
 * 距离折算到本帧。硬件按三组「投影参考帧」做这件事：每组给一个参考帧、该参考
 * 帧自己的七个参考的 order hint 与它自己的 order hint 之差，以及本帧到七个参考
 * 的双向距离。本段算出这些值并写进寄存器。
 *
 * 几处取值的来由：
 *   - 三组按 LAST、BWDREF、ALTREF2、ALTREF、LAST2 的次序挑。候选要可用（表面
 *     已提交、三个地址都不为 0）、mi 尺寸与本帧相同、不是帧内帧；BWDREF、
 *     ALTREF2、ALTREF 另要在本帧之后（get_relative_dist 大于 0）。
 *   - LAST 另有一条：它自己解码时记下的 ALTREF 的 order hint 等于本帧 GOLDEN
 *     参考的 order hint 时跳过。主线称这种情形为 LAST 是 GOLDEN 的叠加帧。
 *   - 一个计数从 2 起：LAST 存在减 1，其余四帧每选中一帧再减 1；ALTREF 与 LAST2
 *     只在它不小于 0 时才参选。因此最多选三帧，三组的数组够用。
 *   - 三组投影的开关在 coding.use_ref_frame_mvs 为 1、选中了该组、且该组当前帧
 *     到参考的距离在 ±31（规范的 MAX_FRAME_DISTANCE）之内时为 1。帧内帧不用
 *     参考帧的 mv，开关一律为 0。use_temporal3 是段图读 primary ref 的 mv 区，
 *     由分段段写，本段不碰那一位。
 *   - 三组的参考类型写选中参考的编号减 1（LAST 为 0、ALTREF 为 6）。没选中的组
 *     写 7，与主线、MPP 相同。
 *   - 三组偏移是「选中的参考帧自己的 order hint」与「它解码时七个参考的 order
 *     hint」之差；当前帧的两个距离是「本帧与参考」的正反两个方向。无效的参考
 *     写 0。距离是有符号的 9 位字段，按补码写。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_mfmv_reason[] = {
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
vcodec_av1_mfmv_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_MFMV_REJ_TOTAL)
      return av1_mfmv_reason[Code];
   return "?";
}

/* 字段与寄存器的拼接，只为本文件写得短一些。 */
#define FIELD(Reg, Name, Value)                                                \
   vcodec_av1_reg_field(Set, VDPU981_##Reg, VDPU981_##Name##_SHIFT,            \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 投影 1 的七个偏移在寄存器 20～26 各占一个，寄存器号按参考号递增。 */
#define MF1_REG(Ref)                                                           \
   (VDPU981_REG_MF1_LAST + (uint32_t)(Ref) * 4u)

/* 投影 2 的七个偏移分在三个寄存器：last 在 27，last2、last3、golden 在 47，
 * bwdref、交替参考 2、交替参考在 48。七个字段都是 9 位（VDPU981_MF2_LAST_WIDTH）。 */
static const struct {
   uint32_t     Reg;
   uint32_t     Shift;
} av1_mf2_field[VCODEC_AV1_REFS_PER_FRAME] = {
   { VDPU981_REG_MF2_LAST,   VDPU981_MF2_LAST_SHIFT },
   { VDPU981_REG_MF2_LAST2,  VDPU981_MF2_LAST2_SHIFT },
   { VDPU981_REG_MF2_LAST2,  VDPU981_MF2_LAST3_SHIFT },
   { VDPU981_REG_MF2_LAST2,  VDPU981_MF2_GOLDEN_SHIFT },
   { VDPU981_REG_MF2_BWDREF, VDPU981_MF2_BWDREF_SHIFT },
   { VDPU981_REG_MF2_BWDREF, VDPU981_MF2_ALTREF2_SHIFT },
   { VDPU981_REG_MF2_BWDREF, VDPU981_MF2_ALTREF_SHIFT },
};

/* 投影 3 的七个偏移与当前帧的两个距离同在一个寄存器，按参考号各占一个。 */
static const uint32_t av1_mf3_reg[VCODEC_AV1_REFS_PER_FRAME] = {
   VDPU981_REG_MV_LAST,
   VDPU981_REG_MV_LAST2,
   VDPU981_REG_MV_LAST3,
   VDPU981_REG_MV_GOLDEN,
   VDPU981_REG_MV_BWDREF,
   VDPU981_REG_MV_ALTREF2,
   VDPU981_REG_MV_ALTREF,
};

/* 七个参考里挑出的候选在 LAST～ALTREF 中的下标，挑选的次序见文件头。 */
#define MF_LAST    0u
#define MF_LAST2   1u
#define MF_GOLDEN  3u
#define MF_BWDREF  4u
#define MF_ALTREF2 5u
#define MF_ALTREF  6u

/* 一个参考的信息，按参考号（LAST～ALTREF 为 0～6）排。 */
typedef struct {
   uint32_t     Usable;      /* 表面可用，与参考帧段的判定相同 */
   uint32_t     Hint;        /* 参考自己的 order hint */
   uint32_t     MiCols;      /* 参考的 MI 列数，单位是 4 个像素 */
   uint32_t     MiRows;      /* 参考的 MI 行数 */
   uint32_t     Intra;       /* 参考是帧内帧 */
   const uint32_t *OrderHints; /* 参考解码时七个参考的 order hint */
} MFMV_REF;

/* 取一个参考的信息：槽号越界、纹理号无效或表面不可用时 Usable 为 0，其余字段
 * 都清 0。 */
static void
mfmv_ref (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *Frame,
          const VCODEC_AV1_SURFACE *Surfaces, uint32_t Ref, MFMV_REF *Out)
{
   const VCODEC_AV1_SURFACE *S;
   uint32_t Slot, Tex;

   memset(Out, 0, sizeof(*Out));
   Slot = Pp->frame_refs[Ref].Index;
   if (Slot >= VCODEC_AV1_NUM_REF_FRAMES)
      return;
   Tex = Pp->RefFrameMapTextureIndex[Slot];
   if (!vcodec_av1_ref_usable(Surfaces, Tex))
      return;

   S = &Surfaces[Tex];
   Out->Usable = 1u;
   Out->Hint = Frame->RefOrderHints[Slot];
   Out->MiCols = S->MiCols;
   Out->MiRows = S->MiRows;
   Out->Intra = (S->FrameType == VCODEC_AV1_FRAME_TYPE_KEY ||
                 S->FrameType == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY) ? 1u : 0u;
   Out->OrderHints = S->OrderHints;
}

/* 候选能否作为某一组投影的参考：可用、mi 尺寸与本帧相同、不是帧内帧。 */
static uint32_t
mfmv_candidate (const MFMV_REF *Ref, uint32_t MiCols, uint32_t MiRows)
{
   if (!Ref->Usable || Ref->Intra)
      return 0u;
   return (Ref->MiCols == MiCols && Ref->MiRows == MiRows) ? 1u : 0u;
}

uint32_t
vcodec_av1_mfmv_params (const DXVA_PicParams_AV1 *Pp,
                        const VCODEC_AV1_FRAME *Frame,
                        const VCODEC_AV1_SURFACE *Surfaces,
                        VCODEC_AV1_REG_SET *Set,
                        VCODEC_AV1_MFMV *Out,
                        VCODEC_LAYOUT_ERROR *Err)
{
   MFMV_REF Ref[VCODEC_AV1_REFS_PER_FRAME];
   uint32_t Selected[VCODEC_AV1_MF_GROUPS];
   uint32_t Use[VCODEC_AV1_MF_GROUPS];
   uint32_t CurMiCols, CurMiRows, CurHint, Bits, UseMvs, FrameIsIntra;
   uint32_t RefInd, I, G, Kind;
   int32_t RefStamp;
   int32_t CurOffset[VCODEC_AV1_REFS_PER_FRAME];
   int32_t CurROffset[VCODEC_AV1_REFS_PER_FRAME];

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_MFMV_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_MFMV_REJ_POINTER, "pp", 0u);
   if (Frame == NULL)
      return reject(Err, VCODEC_AV1_MFMV_REJ_POINTER, "frame", 0u);
   if (Surfaces == NULL)
      return reject(Err, VCODEC_AV1_MFMV_REJ_POINTER, "surfaces", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_MFMV_REJ_POINTER, "set", 0u);

   FrameIsIntra = (Pp->format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY ||
                   Pp->format.frame_type == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY) ?
                  1u : 0u;
   UseMvs = (Pp->coding.use_ref_frame_mvs && !FrameIsIntra) ? 1u : 0u;
   CurHint = Pp->order_hint;
   Bits = Pp->order_hint_bits;
   /* 本帧的 MI 网格与表面表同一口径：编码宽乘 2 个 4 像素单位。 */
   CurMiCols = vcodec_av1_mi_cols(Pp);
   CurMiRows = vcodec_av1_mi_rows(Pp);

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      mfmv_ref(Pp, Frame, Surfaces, I, &Ref[I]);
   /* 帧内帧不用参考帧的 mv：七个参考都按不可用处理，三组都不选、距离全 0。
    * 与参考帧段对帧内帧的处理一致。 */
   if (FrameIsIntra) {
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
         Ref[I].Usable = 0u;
   }

   /*
    * 挑三组投影的参考。LAST 存在就占掉一个计数，其余四帧每选中一帧再占一个；
    * ALTREF 与 LAST2 只在计数不小于 0 时才参选，因此最多三帧。
    */
   RefStamp = 2;
   RefInd = 0u;
   for (G = 0u; G < VCODEC_AV1_MF_GROUPS; G++) {
      Selected[G] = 0u;
      Use[G] = 0u;
   }

   if (Ref[MF_LAST].Usable) {
      /* GOLDEN 不可用时按 order hint 0 比，与主线相同；若 LAST 记下的 ALTREF
       * 的 order hint 也是 0，则 LAST 被当成叠加帧跳过。 */
      uint32_t Overlay = (Ref[MF_LAST].OrderHints[VCODEC_AV1_REF_ALTREF] ==
                          Ref[MF_GOLDEN].Hint) ? 1u : 0u;

      if (!Overlay && mfmv_candidate(&Ref[MF_LAST], CurMiCols, CurMiRows)) {
         Selected[RefInd++] = VCODEC_AV1_REF_LAST;
      }
      RefStamp--;
   }

   if (Ref[MF_BWDREF].Usable &&
       vcodec_av1_relative_dist(Ref[MF_BWDREF].Hint, CurHint, Bits) > 0 &&
       mfmv_candidate(&Ref[MF_BWDREF], CurMiCols, CurMiRows) &&
       RefInd < VCODEC_AV1_MF_GROUPS) {
      Selected[RefInd++] = VCODEC_AV1_REF_LAST + MF_BWDREF;
      RefStamp--;
   }

   if (Ref[MF_ALTREF2].Usable &&
       vcodec_av1_relative_dist(Ref[MF_ALTREF2].Hint, CurHint, Bits) > 0 &&
       mfmv_candidate(&Ref[MF_ALTREF2], CurMiCols, CurMiRows) &&
       RefInd < VCODEC_AV1_MF_GROUPS) {
      Selected[RefInd++] = VCODEC_AV1_REF_LAST + MF_ALTREF2;
      RefStamp--;
   }

   if (Ref[MF_ALTREF].Usable && RefStamp >= 0 &&
       vcodec_av1_relative_dist(Ref[MF_ALTREF].Hint, CurHint, Bits) > 0 &&
       mfmv_candidate(&Ref[MF_ALTREF], CurMiCols, CurMiRows) &&
       RefInd < VCODEC_AV1_MF_GROUPS) {
      Selected[RefInd++] = VCODEC_AV1_REF_LAST + MF_ALTREF;
      RefStamp--;
   }

   if (Ref[MF_LAST2].Usable && RefStamp >= 0 &&
       mfmv_candidate(&Ref[MF_LAST2], CurMiCols, CurMiRows) &&
       RefInd < VCODEC_AV1_MF_GROUPS) {
      Selected[RefInd++] = VCODEC_AV1_REF_LAST + MF_LAST2;
      RefStamp--;
   }

   /* 当前帧与七个参考的双向距离；无效的参考写 0。 */
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      if (Ref[I].Usable) {
         CurOffset[I] = vcodec_av1_relative_dist(CurHint, Ref[I].Hint, Bits);
         CurROffset[I] = vcodec_av1_relative_dist(Ref[I].Hint, CurHint, Bits);
      } else {
         CurOffset[I] = 0;
         CurROffset[I] = 0;
      }
   }

   /* 三组投影：开关、参考类型与七个偏移。没选中的组写 0 偏移与类型 7。 */
   for (G = 0u; G < VCODEC_AV1_MF_GROUPS; G++) {
      Kind = Selected[G];
      if (UseMvs && Kind != 0u) {
         int32_t Dist = CurOffset[Kind - VCODEC_AV1_REF_LAST];

         if (Dist <= VCODEC_AV1_MF_DISTANCE_MAX &&
             Dist >= -VCODEC_AV1_MF_DISTANCE_MAX)
            Use[G] = 1u;
      }

      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
         int32_t Offset = 0;

         if (Use[G]) {
            const MFMV_REF *Mf = &Ref[Kind - VCODEC_AV1_REF_LAST];

            Offset = vcodec_av1_relative_dist(Mf->Hint, Mf->OrderHints[I + 1u],
                                              Bits);
         }
         if (G == 0u)
            vcodec_av1_reg_field(Set, MF1_REG(I), VDPU981_MF1_OFFSET_SHIFT,
                                 VDPU981_MF1_OFFSET_WIDTH, (uint32_t)Offset);
         else if (G == 1u)
            vcodec_av1_reg_field(Set, av1_mf2_field[I].Reg,
                                 av1_mf2_field[I].Shift,
                                 VDPU981_MF2_LAST_WIDTH, (uint32_t)Offset);
         else
            vcodec_av1_reg_field(Set, av1_mf3_reg[I],
                                 VDPU981_MF3_OFFSET_SHIFT,
                                 VDPU981_MF3_OFFSET_WIDTH, (uint32_t)Offset);
         if (Out != NULL)
            Out->MfOffset[G][I] = Offset;
      }
   }

   FIELD(REG_MV_MODE, TEMPORAL_REF0, Use[0]);
   FIELD(REG_MV_MODE, TEMPORAL_REF1, Use[1]);
   FIELD(REG_MV_MODE, TEMPORAL_REF2, Use[2]);

   /* 参考类型：选中参考的编号减 1；没选中的组写 7。 */
   for (G = 0u; G < VCODEC_AV1_MF_GROUPS; G++) {
      uint32_t KindVal = 7u;

      if (Selected[G] != 0u)
         KindVal = Selected[G] - VCODEC_AV1_REF_LAST;
      if (G == 0u)
         FIELD(REG_FRAME_REFS, MF1_KIND, KindVal);
      else if (G == 1u)
         FIELD(REG_FRAME_REFS, MF2_KIND, KindVal);
      else
         FIELD(REG_FRAME_REFS, MF3_KIND, KindVal);
   }

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      vcodec_av1_reg_field(Set, av1_mf3_reg[I], VDPU981_CUR_ROFFSET_SHIFT,
                           VDPU981_CUR_ROFFSET_WIDTH,
                           (uint32_t)CurROffset[I]);
      vcodec_av1_reg_field(Set, av1_mf3_reg[I], VDPU981_CUR_OFFSET_SHIFT,
                           VDPU981_CUR_OFFSET_WIDTH, (uint32_t)CurOffset[I]);
   }

   if (Out != NULL) {
      for (G = 0u; G < VCODEC_AV1_MF_GROUPS; G++) {
         Out->UseTemporal[G] = Use[G];
         Out->MfKind[G] = Selected[G];
      }
      memcpy(Out->CurOffset, CurOffset, sizeof(CurOffset));
      memcpy(Out->CurROffset, CurROffset, sizeof(CurROffset));
   }

   return VCODEC_AV1_MFMV_OK;
}
