/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的参考帧段（VDPU981）。
 *
 * 本段把标准 DXVA 的七个参考换成寄存器值：参考帧数、每个参考的地址、编码宽高与
 * 缩放值、参考的符号位，以及 skip 模式的两个参考。地址与宽高按表面表取：参考 i
 * 的 DPB 槽号是 frame_refs[i].Index，槽到纹理号的映射是 RefFrameMapTextureIndex，
 * 表面项给出三个 GPU 地址与编码宽高。
 *
 * 几处取值的来由：
 *   - 参考帧数是七个参考用到的不同帧缓冲数，按纹理号去重，只数表面可用的参考
 *     （已提交、三个地址都不为 0）；帧内块复制时只有当前帧一个参考。DPB 槽不是
 *     帧缓冲：关键帧刷新全部槽之后，七个槽装的是同一帧、同一个纹理号，计 1。
 *     MPP 与主线都按帧缓冲号去重计数；主线不看表面是否可用。
 *   - 缩放值是 14 位定点（1 倍是 16384）：水平按宽度、竖直按高度，算式是
 *     (参考宽 << 14 + 当前宽 / 2) / 当前宽，四舍五入。主线的两个寄存器写反了：
 *     竖直字段写宽度的缩放、水平字段写高度的缩放；MPP 与本库按字段名写。
 *   - 宽高都用编码宽高。DXVA 的 width 在超分辨率时是放大后的宽，而内部参考表面
 *     与解码都按水平下采样后的宽算，参考的缩放也按它（规范 5.9.9 的
 *     compute_image_size 与主线的 frame_refs 宽都是编码宽）。
 *   - 缩放字段是 16 位，参考与当前帧的尺寸比超过 4 倍时装不下；本库按原因拒绝，
 *     不静默截断。
 *   - 参考缩放的开关（寄存器 5 的 bit0）在用参考的帧上一律写 1，只有不用参考的
 *     帧内帧（KEY、INTRA_ONLY，不含帧内块复制）写 0。MPP 的 HAL 在同一处留了
 *     "Keep ref_scale_e always 1 for hw bug"，主线照实际缩放写；板上 Argon 的
 *     test656（七个参考都不缩放）写 0 时所有帧间帧的三个面全错、帧内帧正确，
 *     写 1 的那一路才是硬件要的取值。参考的缩放值本身仍按实际尺寸写，开关不表示
 *     "这七个参考都没缩放"。
 *   - 无效的参考（槽号越界、纹理号无效、表面没有提交过、地址为 0）填当前帧的
 *     地址与编码宽高，并在出参的缺失位图里置位：硬件对帧内帧与缺失的参考也会读
 *     这些寄存器，填 0 地址会让它读到未映射的地址。当前帧的地址由调用方在提交
 *     之前写进表面表，宽高取本帧的编码宽高，不取表面项里的旧值。
 *   - 帧内块复制时七个参考都是当前帧，参考帧数为 1，缺失位图为 0。
 *   - 帧内帧（KEY、INTRA_ONLY，且不是帧内块复制）不用参考：七个参考都按无效
 *     处理，参考帧数为 0、缺失位图为 0。DXVA 的 frame_refs 在这类帧没有意义，
 *     调用方填什么值都不影响结果。
 *   - skip 模式的两个参考取跨帧推导的 SkipModeFrame[2]（1～7）；不允许 skip 模式
 *     时写 1（LAST），与主线相同。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_refs_reason[] = {
   "OK",
   "POINTER",
   "CUR_ADDR",
   "SCALE",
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
vcodec_av1_refs_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_REFS_REJ_TOTAL)
      return av1_refs_reason[Code];
   return "?";
}

/* 字段与寄存器的拼接，只为本文件写得短一些。 */
#define FIELD(Reg, Name, Value)                                                \
   vcodec_av1_reg_field(Set, VDPU981_##Reg, VDPU981_##Name##_SHIFT,            \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 参考的尺寸与缩放寄存器的号由参考号算出，FIELD 只收常量名，这两处直接调
 * vcodec_av1_reg_field。 */
#define FIELD_AT(Reg, Name, Value)                                             \
   vcodec_av1_reg_field(Set, (Reg), VDPU981_##Name##_SHIFT,                    \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 参考 i 的符号位所在的寄存器与移位：0～3 在寄存器 59 的 bit28～31，4～6 在
 * 寄存器 9 的 bit2～4。 */
static const struct {
   uint32_t     Reg;
   uint32_t     Shift;
} av1_ref_sign_bias[VCODEC_AV1_REFS_PER_FRAME] = {
   { VDPU981_REG_SIGN_BIAS_LO, VDPU981_SIGN_BIAS_REF0_SHIFT },
   { VDPU981_REG_SIGN_BIAS_LO, VDPU981_SIGN_BIAS_REF1_SHIFT },
   { VDPU981_REG_SIGN_BIAS_LO, VDPU981_SIGN_BIAS_REF2_SHIFT },
   { VDPU981_REG_SIGN_BIAS_LO, VDPU981_SIGN_BIAS_REF3_SHIFT },
   { VDPU981_REG_FRAME_REFS, VDPU981_SIGN_BIAS_REF4_SHIFT },
   { VDPU981_REG_FRAME_REFS, VDPU981_SIGN_BIAS_REF5_SHIFT },
   { VDPU981_REG_FRAME_REFS, VDPU981_SIGN_BIAS_REF6_SHIFT },
};

/* 缩放值：(参考 << 14 + 当前 / 2) / 当前；当前为 0 时按 1 倍。 */
static uint32_t
ref_scale (uint32_t Ref, uint32_t Cur)
{
   if (Cur == 0u)
      return VCODEC_AV1_REF_SCALE_ONE;
   return (uint32_t)((((uint64_t)Ref << VCODEC_AV1_REF_SCALE_SHIFT) +
                      Cur / 2u) / Cur);
}

uint32_t
vcodec_av1_refs_params (const DXVA_PicParams_AV1 *Pp,
                        const VCODEC_AV1_FRAME *Frame,
                        const VCODEC_AV1_SURFACE *Surfaces,
                        VCODEC_AV1_REG_SET *Set,
                        VCODEC_AV1_REFS *Out,
                        VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t CurTex, CurWidth, CurHeight, Intrabc, FrameIsIntra;
   uint32_t RefFrames = 0u, ScaleEnabled = 0u, MissingMask = 0u;
   uint32_t Used = 0u, I, Slot, Tex, UseCur, RefW, RefH, Hor, Ver;
   uint32_t UsedTex[VCODEC_AV1_REFS_PER_FRAME];
   uint64_t CurLuma = 0u, CurChroma = 0u, CurMv = 0u;
   uint64_t Luma[VCODEC_AV1_REFS_PER_FRAME];
   uint64_t Chroma[VCODEC_AV1_REFS_PER_FRAME];
   uint64_t Mv[VCODEC_AV1_REFS_PER_FRAME];

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_REFS_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_REFS_REJ_POINTER, "pp", 0u);
   if (Frame == NULL)
      return reject(Err, VCODEC_AV1_REFS_REJ_POINTER, "frame", 0u);
   if (Surfaces == NULL)
      return reject(Err, VCODEC_AV1_REFS_REJ_POINTER, "surfaces", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_REFS_REJ_POINTER, "set", 0u);

   CurWidth = vcodec_av1_coded_width(Pp);
   CurHeight = Pp->height;
   Intrabc = (Pp->coding.intrabc != 0u) ? 1u : 0u;
   /* 帧内帧不用参考：DXVA 的 frame_refs 在这类帧没有意义，七个参考一律按无效
    * 处理。帧内块复制是帧内帧的特例，走下面的 Intrabc 分支。 */
   FrameIsIntra = (!Intrabc &&
                   (Pp->format.frame_type == VCODEC_AV1_FRAME_TYPE_KEY ||
                    Pp->format.frame_type ==
                    VCODEC_AV1_FRAME_TYPE_INTRA_ONLY)) ? 1u : 0u;

   /* 当前帧的内部参考表面：调用方在提交之前把三个地址写进表面表。 */
   CurTex = Pp->CurrPicTextureIndex;
   if (CurTex < VCODEC_AV1_SURFACE_COUNT) {
      CurLuma = Surfaces[CurTex].LumaAddr;
      CurChroma = Surfaces[CurTex].ChromaAddr;
      CurMv = Surfaces[CurTex].MvAddr;
   }

   /* 参考帧数：七个参考用到的不同帧缓冲（纹理号）数，只数可用的表面。同一帧
    * 占几个槽时只计一次，与 MPP、主线按帧缓冲去重相同。 */
   if (Intrabc) {
      RefFrames = 1u;
   } else if (!FrameIsIntra) {
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
         uint32_t J;

         Slot = Pp->frame_refs[I].Index;
         if (Slot >= VCODEC_AV1_NUM_REF_FRAMES)
            continue;
         Tex = Pp->RefFrameMapTextureIndex[Slot];
         if (!vcodec_av1_ref_usable(Surfaces, Tex))
            continue;
         for (J = 0u; J < Used; J++) {
            if (UsedTex[J] == Tex)
               break;
         }
         if (J == Used)
            UsedTex[Used++] = Tex;
      }
      RefFrames = Used;
   }
   FIELD(REG_PIC_INFO, PIC_REF_FRAMES, RefFrames);

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      UseCur = 1u;
      Luma[I] = CurLuma;
      Chroma[I] = CurChroma;
      Mv[I] = CurMv;
      RefW = CurWidth;
      RefH = CurHeight;

      if (!Intrabc && !FrameIsIntra) {
         Slot = Pp->frame_refs[I].Index;
         if (Slot < VCODEC_AV1_NUM_REF_FRAMES) {
            Tex = Pp->RefFrameMapTextureIndex[Slot];
            if (vcodec_av1_ref_usable(Surfaces, Tex)) {
               UseCur = 0u;
               Luma[I] = Surfaces[Tex].LumaAddr;
               Chroma[I] = Surfaces[Tex].ChromaAddr;
               Mv[I] = Surfaces[Tex].MvAddr;
               RefW = Surfaces[Tex].Width;
               RefH = Surfaces[Tex].Height;
            }
         }
      }

      /*
       * 缺失的参考填当前帧，并记进缺失位图；帧内块复制时七个参考本来就是当前
       * 帧，帧内帧不用参考，两者都不算缺失。当前帧的三个地址还没写进表面表时
       * 填不了，按原因拒绝：写 0 地址会让硬件读到未映射的地址。原因里写出为 0
       * 的那一项。入口另在开头无条件核对这三个地址，因为当前帧的三个地址总是
       * 以地址标志写进 65、99、133，即使七个参考全部有效。
       */
      if (UseCur) {
         if (!Intrabc && !FrameIsIntra)
            MissingMask |= 1u << I;
         if (CurLuma == 0u)
            return reject(Err, VCODEC_AV1_REFS_REJ_CUR_ADDR,
                          "surface.luma_addr", 0u);
         if (CurChroma == 0u)
            return reject(Err, VCODEC_AV1_REFS_REJ_CUR_ADDR,
                          "surface.chroma_addr", 0u);
         if (CurMv == 0u)
            return reject(Err, VCODEC_AV1_REFS_REJ_CUR_ADDR,
                          "surface.mv_addr", 0u);
      }

      Hor = ref_scale(RefW, CurWidth);
      Ver = ref_scale(RefH, CurHeight);
      /* 缩放字段是 16 位：参考与当前帧的尺寸比超过 4 倍时装不下。按原因拒绝，
       * 不静默截断。 */
      if (Hor > VCODEC_AV1_REF_SCALE_MAX)
         return reject(Err, VCODEC_AV1_REFS_REJ_SCALE, "ref.hor_scale", Hor);
      if (Ver > VCODEC_AV1_REF_SCALE_MAX)
         return reject(Err, VCODEC_AV1_REFS_REJ_SCALE, "ref.ver_scale", Ver);
      FIELD_AT(VDPU981_REF_DIM_REG(I), REF_HEIGHT, RefH);
      FIELD_AT(VDPU981_REF_DIM_REG(I), REF_WIDTH, RefW);
      FIELD_AT(VDPU981_REF_SCALE_REG(I), REF_VER_SCALE, Ver);
      FIELD_AT(VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE, Hor);
      vcodec_av1_reg_field(Set, av1_ref_sign_bias[I].Reg,
                           av1_ref_sign_bias[I].Shift, 1u,
                           Frame->RefFrameSignBias[I + 1u]);
   }

   /*
    * 参考缩放的开关：用参考的帧（帧间帧与帧内块复制）恒写 1，不用参考的帧内帧写 0。
    * 硬件在开关为 0 时对帧间帧的预测出错（见文件头的这一条），与七个参考是否真的
    * 缩放无关；缩放值本身仍逐个参考按尺寸写。
    */
   ScaleEnabled = (Intrabc != 0u || FrameIsIntra == 0u) ? 1u : 0u;
   FIELD(REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING, ScaleEnabled);

   /* skip 模式的两个参考：不允许时写 1（LAST），与主线相同。 */
   FIELD(REG_SKIP_REF0, SKIP_REF0,
         (Frame->SkipModeAllowed && Frame->SkipModeFrame[0] != 0u) ?
         Frame->SkipModeFrame[0] : 1u);
   FIELD(REG_SKIP_REF1, SKIP_REF1,
         (Frame->SkipModeAllowed && Frame->SkipModeFrame[1] != 0u) ?
         Frame->SkipModeFrame[1] : 1u);

   if (Out != NULL) {
      Out->RefFrames = RefFrames;
      Out->ScaleEnabled = ScaleEnabled;
      Out->MissingMask = MissingMask;
      Out->Intrabc = Intrabc;
      memcpy(Out->LumaAddr, Luma, sizeof(Luma));
      memcpy(Out->ChromaAddr, Chroma, sizeof(Chroma));
      memcpy(Out->MvAddr, Mv, sizeof(Mv));
   }

   return VCODEC_AV1_REFS_OK;
}
