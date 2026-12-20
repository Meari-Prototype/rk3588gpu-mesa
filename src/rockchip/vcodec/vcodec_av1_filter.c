/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的分段、环路滤波、CDEF 与环路恢复段（VDPU981）。
 *
 * 分段把八个段的量化、滤波级差值、参考帧、跳过与全局运动换成每段的参数寄存
 * 器，另写分段的三个开关、量化差值的符号位、当前帧最后使用的段号，以及段图
 * 的读地址。环路滤波写四个基准级、锐度、参考与模式的调整、关闭位、基准级是否
 * 大于 32，以及 delta lf 的三项。CDEF 写开关、阻尼、强度组数与四组强度；环路
 * 恢复写三个平面的方式与单位。五类行缓冲（去块数据、去块控制、CDEF、超分辨率、
 * 环路恢复）的地址取解码器级块的起点加块内偏移。
 *
 * 几处取值的来由：
 *   - 每段的量化与滤波级差值都是有符号的。量化只存绝对值，符号按段号记在
 *     寄存器 12 的八位里（bit s 对应段 s）；滤波级差值直接写补码，七位字段。
 *     参考实现在这里取了绝对值，负的滤波级差值因此变成正的；本库保留符号。
 *   - 参考帧 feature 只在 frame_type 非 0 时写，取值是 feature_data 加 1（0
 *     表示该段不指定参考帧）。跳过与全局运动是开关，feature 有效时写 1。
 *   - 每段还有一个滤波基准级（段参数寄存器的 bit8～13），参考实现写 0，本库
 *     也写 0：分段只调整基准级，基准级本身由环路滤波那一段给。
 *   - last_active_seg 是 feature 有效的最大段号，preskip_segid 表示有段用了
 *     feature 5～7（参考帧、跳过、全局运动）。两者按规范 5.9.14；preskip_segid
 *     由帧头段按同一推导写进寄存器 5 的 bit20，本段不重复写。
 *   - 段图读地址是 primary ref 表面的 mv 区：分段启用且 primary_ref_frame 不是
 *     7 时，硬件从上一帧的 mv 区读段图，同时置 use_temporal3_mvs（寄存器 11 的
 *     bit0）。帧内帧与错误恢复帧的 primary_ref_frame 必为 7，走不到这一支。
 *     primary ref 的 MI 网格与本帧不同时，规范 6.8.2 的
 *     load_previous_segment_ids 令上一帧的段号全部为 0：不读该表面（按本帧网格
 *     读较小的 mv 区会越界、读到错的段号），段图读地址改为解码器级块里的全 0
 *     段图区（由入口填地址），
 *     use_temporal3_mvs 写 0。段图读地址仍然标地址标志、不写 0：分段启用、
 *     update_map 为 0 或 temporal_update 为 1 时硬件要读上一帧的段号，寄存器 81
 *     为 0 时会去读地址 0。
 *   - 环路滤波的关闭位在亮度两个基准级都为 0 时置 1；基准级大于 32 只看亮度
 *     竖直那一级。参考与模式的调整只在 delta 启用、不是无损、且不允许帧内块
 *     复制时写，其余情形写 0（规范：无损与帧内块复制时不做这些调整）。
 *   - CDEF 的启用条件照参考实现：强度组数、阻尼与第 0 组的四个强度全为 0 时
 *     关闭。每组的强度按组号移位；主强度是四位字段，次级强度是两位字段，DXVA
 *     给的是规范编码后的取值（3 表示规范里的 4），原样写。
 *   - 环路恢复的方式按规范的 FrameRestorationType 原样写：0 不用（NONE）、1 维纳
 *     （WIENER）、2 自导向（SGRPROJ）、3 可切换（SWITCHABLE）；DXVA 给的就是这一
 *     次序。单位按主线：三个平面都不用恢复（规范的 UsesLr 为 0）时都写 3；否则每个
 *     平面写 log2 − 5，即 1 + lr_unit_shift（亮度）与 1 + lr_unit_shift −
 *     lr_uv_shift（色度），32、64、128、256 像素写 0～3。亮度 64、lr_uv_shift 为 1
 *     时色度单位是 32，写 0。log2 不在 5～8 是规范不允许的取值，按原因拒绝。
 *   - 五类行缓冲总在本帧用到，地址无条件给出；左列的五类缓冲本库不分配。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_filter_reason[] = {
   "OK",
   "POINTER",
   "MISSING_REF",
   "LR_UNIT",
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
vcodec_av1_filter_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_FILTER_REJ_TOTAL)
      return av1_filter_reason[Code];
   return "?";
}

/* 字段与寄存器的拼接，只为本文件写得短一些。 */
#define FIELD(Reg, Name, Value)                                                \
   vcodec_av1_reg_field(Set, VDPU981_##Reg, VDPU981_##Name##_SHIFT,            \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 段参数与段差值寄存器的号由段号算出，FIELD 只收常量名，这两处直接调
 * vcodec_av1_reg_field。 */
#define FIELD_AT(Reg, Name, Value)                                             \
   vcodec_av1_reg_field(Set, (Reg), VDPU981_##Name##_SHIFT,                    \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 环路恢复单位越界时写进出参的字段名，按亮度、U、V。 */
static const char *const lr_unit_field[3] = {
   "loop_filter.log2_restoration_unit_size[0]",
   "loop_filter.log2_restoration_unit_size[1]",
   "loop_filter.log2_restoration_unit_size[2]",
};

/* 取值的上下限：量化 0～255，滤波级差值 −63～63。 */
static int32_t
clip_i32 (int32_t Value, int32_t Low, int32_t High)
{
   if (Value < Low)
      return Low;
   if (Value > High)
      return High;
   return Value;
}

uint32_t
vcodec_av1_filter_params (const DXVA_PicParams_AV1 *Pp,
                          const VCODEC_AV1_FRAME *Frame,
                          const VCODEC_AV1_SURFACE *Surfaces,
                          VCODEC_AV1_REG_SET *Set,
                          VCODEC_AV1_FILTER *Out,
                          VCODEC_LAYOUT_ERROR *Err)
{
   int32_t SegVal[VCODEC_AV1_MAX_SEGMENTS][VCODEC_AV1_SEG_LVL_MAX];
   uint32_t Seg, Feature, FrameType, FrameIsIntra, ErrorResilient;
   uint32_t SegQuantSign = 0u, LastActiveSeg = 0u, Temporal3;
   uint32_t SegMapUsed = 0u, SegMapZero = 0u, LfDelta;
   uint64_t SegMapAddr = 0u;
   uint32_t Level[4];

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_FILTER_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "pp", 0u);
   if (Frame == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "frame", 0u);
   if (Surfaces == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "surfaces", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "set", 0u);

   FrameType = Pp->format.frame_type;
   FrameIsIntra = (FrameType == VCODEC_AV1_FRAME_TYPE_KEY ||
                   FrameType == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY) ? 1u : 0u;
   ErrorResilient = vcodec_av1_frame_error_resilient(Pp);

   /*
    * 段图读地址：分段启用且 primary_ref_frame 不是 7 时，段图在 primary ref
    * 的 mv 区里。表面没有提交过时读不出段图，按缺失参考拒绝，原因里写出纹理号
    * 或无效的那一项。该表面的 MI 网格与本帧不同时按规范 6.8.2 的
    * load_previous_segment_ids 取全 0 段号，地址由入口改成全 0 段图区。
    */
   if (Pp->segmentation.enabled &&
       Pp->primary_ref_frame < VCODEC_AV1_REFS_PER_FRAME) {
      uint32_t Slot = Pp->frame_refs[Pp->primary_ref_frame].Index;
      uint32_t Tex;

      if (Slot >= VCODEC_AV1_NUM_REF_FRAMES)
         return reject(Err, VCODEC_AV1_FILTER_REJ_MISSING_REF,
                       "frame_refs.index", Slot);
      Tex = Pp->RefFrameMapTextureIndex[Slot];
      if (Tex >= VCODEC_AV1_SURFACE_COUNT)
         return reject(Err, VCODEC_AV1_FILTER_REJ_MISSING_REF,
                       "RefFrameMapTextureIndex", Tex);
      if (!Surfaces[Tex].Valid)
         return reject(Err, VCODEC_AV1_FILTER_REJ_MISSING_REF,
                       "surface.valid", Surfaces[Tex].Valid);
      if (Surfaces[Tex].MvAddr == 0u)
         return reject(Err, VCODEC_AV1_FILTER_REJ_MISSING_REF,
                       "surface.mv_addr", 0u);
      SegMapUsed = 1u;
      if (Surfaces[Tex].MiCols == vcodec_av1_mi_cols(Pp) &&
          Surfaces[Tex].MiRows == vcodec_av1_mi_rows(Pp))
         SegMapAddr = Surfaces[Tex].MvAddr;
      else
         SegMapZero = 1u;
   }
   Temporal3 = (SegMapUsed && !SegMapZero && !FrameIsIntra &&
                !ErrorResilient) ? 1u : 0u;
   FIELD(REG_MV_MODE, TEMPORAL_REF3, Temporal3);

   /* 分段的三个开关。update_data 没有对应的寄存器：段数据总是从本帧的参数
    * 寄存器读。 */
   FIELD(REG_SEG_FLAGS, SEGMENT_ENABLE, Pp->segmentation.enabled);
   FIELD(REG_SEG_FLAGS, SEGMENT_UPDATE, Pp->segmentation.update_map);
   FIELD(REG_SEG_FLAGS, SEGMENT_TEMPORAL_UPDATE,
         Pp->segmentation.temporal_update);

   /* 每段的八个 feature。未启用分段时全部为 0。 */
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
      for (Feature = 0u; Feature < VCODEC_AV1_SEG_LVL_MAX; Feature++)
         SegVal[Seg][Feature] = 0;
   }
   if (Pp->segmentation.enabled) {
      for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
         uint32_t Mask = Pp->segmentation.feature_mask[Seg].mask;
         const SHORT *Data = Pp->segmentation.feature_data[Seg];

         if (Mask & (1u << VCODEC_AV1_SEG_LVL_ALT_Q)) {
            int32_t Q = Data[VCODEC_AV1_SEG_LVL_ALT_Q];

            SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_Q] =
               clip_i32((Q < 0) ? -Q : Q, 0, 255);
            if (Q < 0)
               SegQuantSign |= 1u << Seg;
         }
         if (Mask & (1u << VCODEC_AV1_SEG_LVL_ALT_LF_Y_V))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_Y_V] =
               clip_i32(Data[VCODEC_AV1_SEG_LVL_ALT_LF_Y_V], -63, 63);
         if (Mask & (1u << VCODEC_AV1_SEG_LVL_ALT_LF_Y_H))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_Y_H] =
               clip_i32(Data[VCODEC_AV1_SEG_LVL_ALT_LF_Y_H], -63, 63);
         if (Mask & (1u << VCODEC_AV1_SEG_LVL_ALT_LF_U))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_U] =
               clip_i32(Data[VCODEC_AV1_SEG_LVL_ALT_LF_U], -63, 63);
         if (Mask & (1u << VCODEC_AV1_SEG_LVL_ALT_LF_V))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_V] =
               clip_i32(Data[VCODEC_AV1_SEG_LVL_ALT_LF_V], -63, 63);
         if (FrameType != VCODEC_AV1_FRAME_TYPE_KEY &&
             (Mask & (1u << VCODEC_AV1_SEG_LVL_REF_FRAME)))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_REF_FRAME] =
               Data[VCODEC_AV1_SEG_LVL_REF_FRAME] + 1;
         if (Mask & (1u << VCODEC_AV1_SEG_LVL_REF_SKIP))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_REF_SKIP] = 1;
         if (Mask & (1u << VCODEC_AV1_SEG_LVL_REF_GLOBALMV))
            SegVal[Seg][VCODEC_AV1_SEG_LVL_REF_GLOBALMV] = 1;
      }

      /* 规范 5.9.14：当前帧最后使用的段号是 feature 有效的最大段号。 */
      for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
         for (Feature = 0u; Feature < VCODEC_AV1_SEG_LVL_MAX; Feature++) {
            if (Pp->segmentation.feature_mask[Seg].mask & (1u << Feature))
               LastActiveSeg = Seg;
         }
      }
   }
   FIELD(REG_LAST_ACTIVE_SEG, LAST_ACTIVE_SEG, LastActiveSeg);
   FIELD(REG_CB_LAYOUT, SEG_QUANT_SIGN, SegQuantSign);

   /* 每段的参数与滤波级差值。段 0～3 的参数在寄存器 14～17、段 4、5 在 18、
    * 19、段 6、7 在 31、32；差值 1～3 与全局运动在段号对应的差值寄存器。 */
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
      uint32_t ParamReg = VDPU981_SEG_PARAM_REG(Seg);
      uint32_t DeltaReg = VDPU981_SEG_DELTA_REG(Seg);

      FIELD_AT(ParamReg, SEG_QUANT, SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_Q]);
      FIELD_AT(ParamReg, SEG_SKIP, SegVal[Seg][VCODEC_AV1_SEG_LVL_REF_SKIP]);
      FIELD_AT(ParamReg, SEG_REF_FRAME,
               SegVal[Seg][VCODEC_AV1_SEG_LVL_REF_FRAME]);
      FIELD_AT(ParamReg, SEG_LF_DELTA0,
               SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_Y_V]);
      FIELD_AT(DeltaReg, SEG_LF_DELTA1,
               SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_Y_H]);
      FIELD_AT(DeltaReg, SEG_LF_DELTA2,
               SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_U]);
      FIELD_AT(DeltaReg, SEG_LF_DELTA3,
               SegVal[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_V]);
      FIELD_AT(DeltaReg, SEG_GLOBAL_MV,
               SegVal[Seg][VCODEC_AV1_SEG_LVL_REF_GLOBALMV]);
   }

   /* 环路滤波：关闭位、基准级是否大于 32、锐度、四个基准级。 */
   Level[0] = Pp->loop_filter.filter_level[0];
   Level[1] = Pp->loop_filter.filter_level[1];
   Level[2] = Pp->loop_filter.filter_level_u;
   Level[3] = Pp->loop_filter.filter_level_v;

   FIELD(REG_MODE, MODE_FILTER_OFF,
         (Level[0] == 0u && Level[1] == 0u) ? 1u : 0u);
   FIELD(REG_FRAME_FLAGS, FLAG_LF_BASE_GT32, (Level[0] > 32u) ? 1u : 0u);
   FIELD(REG_LF_ADJ, LF_SHARPNESS, Pp->loop_filter.sharpness_level);

   /* 四个基准级在段 0～3 的参数寄存器的高 6 位（bit26～31），与每段的量化
    * 同寄存器。 */
   FIELD_AT(VDPU981_SEG_PARAM_REG(0u), SEG14_LF_LEVEL_Y_VERT, Level[0]);
   FIELD_AT(VDPU981_SEG_PARAM_REG(1u), SEG15_LF_LEVEL_Y_HORZ, Level[1]);
   FIELD_AT(VDPU981_SEG_PARAM_REG(2u), SEG16_LF_LEVEL_U, Level[2]);
   FIELD_AT(VDPU981_SEG_PARAM_REG(3u), SEG17_LF_LEVEL_V, Level[3]);

   /* 参考与模式的调整：delta 启用、不是无损、不允许帧内块复制时写，其余写
    * 0。参考 0～3 在寄存器 59、4、5 在 30、6、7 在 49。 */
   LfDelta = (Pp->loop_filter.mode_ref_delta_enabled &&
              !Frame->CodedLossless && !Pp->coding.intrabc) ? 1u : 0u;
   if (LfDelta) {
      FIELD(REG_LF_ADJ_REF0123, LF_REF_ADJ_0, Pp->loop_filter.ref_deltas[0]);
      FIELD(REG_LF_ADJ_REF0123, LF_REF_ADJ_1, Pp->loop_filter.ref_deltas[1]);
      FIELD(REG_LF_ADJ_REF0123, LF_REF_ADJ_2, Pp->loop_filter.ref_deltas[2]);
      FIELD(REG_LF_ADJ_REF0123, LF_REF_ADJ_3, Pp->loop_filter.ref_deltas[3]);
      FIELD(REG_LF_ADJ, LF_REF_ADJ_4, Pp->loop_filter.ref_deltas[4]);
      FIELD(REG_LF_ADJ, LF_REF_ADJ_5, Pp->loop_filter.ref_deltas[5]);
      /* 参考 6、7 在量化矩阵级 V 的下半：bit0～6 是 6、bit7～13 是 7（主线的
       * av1_filt_ref_adj_6 是这一寄存器的 bit0～6）。MPP 的 HAL 把两个参考写反
       * (ref_deltas[6] 进 bit7～13)；板上 A/B 过按 MPP 的次序写的那一版，两段
       * 的整段 MD5 与逐帧分面摘要都与缺省相同，所以按主线的次序写。 */
      FIELD(REG_QM_LEVEL_V, LF_REF_ADJ_6, Pp->loop_filter.ref_deltas[6]);
      FIELD(REG_QM_LEVEL_V, LF_REF_ADJ_7, Pp->loop_filter.ref_deltas[7]);
      FIELD(REG_LF_ADJ, LF_MODE_ADJ_0, Pp->loop_filter.mode_deltas[0]);
      FIELD(REG_LF_ADJ, LF_MODE_ADJ_1, Pp->loop_filter.mode_deltas[1]);
   }

   /* delta lf：开关、是否按平面分别调整、步长的对数。 */
   FIELD(REG_FRAME_FLAGS, FLAG_DELTA_LF,
         Pp->loop_filter.delta_lf_present);
   FIELD(REG_FRAME_FLAGS, FLAG_DELTA_LF_MULTI,
         Pp->loop_filter.delta_lf_multi);
   FIELD(REG_FRAME_FLAGS, DELTA_LF_RES_LOG, Pp->loop_filter.delta_lf_res);

   if (Out != NULL) {
      Out->SegMapUsed = SegMapUsed;
      Out->SegMapAddr = SegMapAddr;
      Out->LastActiveSegId = LastActiveSeg;
      Out->SegQuantSign = SegQuantSign;
      Out->LfDeltaApplied = LfDelta;
      Out->FilteringDisabled = (Level[0] == 0u && Level[1] == 0u) ? 1u : 0u;
      Out->SegMapZero = SegMapZero;
   }

   return VCODEC_AV1_FILTER_OK;
}

uint32_t
vcodec_av1_filter_cdef_lr (const DXVA_PicParams_AV1 *Pp,
                           const VCODEC_AV1_DEC_BLOCK *Dec,
                           uint64_t DecAddr,
                           VCODEC_AV1_REG_SET *Set,
                           VCODEC_AV1_CDEF_LR *Out,
                           VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t Bits, Groups, I, Enabled;
   uint32_t LumaPri = 0u, LumaSec = 0u, ChromaPri = 0u, ChromaSec = 0u;
   uint32_t LrType = 0u, LrUnit = 0u, UsesLr;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_FILTER_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "pp", 0u);
   if (Dec == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "dec", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_FILTER_REJ_POINTER, "set", 0u);

   /*
    * CDEF：强度组数决定用几组。每组的两个强度按组号移位，主强度四位、次级强度
    * 两位。组数之外的组不读。DXVA 的次级强度是规范编码后的两位取值，3 表示
    * 规范里的 4，原样写。
    */
   Bits = Pp->cdef.bits & 3u;
   Groups = 1u << Bits;
   for (I = 0u; I < Groups; I++) {
      LumaPri |= (uint32_t)(Pp->cdef.y_strengths[I].primary & 0xFu) << (I * 4u);
      LumaSec |= (uint32_t)(Pp->cdef.y_strengths[I].secondary & 3u) << (I * 2u);
      ChromaPri |= (uint32_t)(Pp->cdef.uv_strengths[I].primary & 0xFu) <<
                   (I * 4u);
      ChromaSec |= (uint32_t)(Pp->cdef.uv_strengths[I].secondary & 3u) <<
                   (I * 2u);
   }

   /* 启用条件照参考实现：组数、阻尼与第 0 组的四个强度全为 0 时关闭。 */
   Enabled = !(Bits == 0u && Pp->cdef.damping == 0u &&
               Pp->cdef.y_strengths[0].primary == 0u &&
               Pp->cdef.y_strengths[0].secondary == 0u &&
               Pp->cdef.uv_strengths[0].primary == 0u &&
               Pp->cdef.uv_strengths[0].secondary == 0u);

   /*
    * 环路恢复：方式按 FrameRestorationType（0 NONE、1 WIENER、2 SGRPROJ、
    * 3 SWITCHABLE）原样写，每个平面两位。单位：三个平面都不用恢复时都写 3（与
    * 主线相同）；否则每个平面写 log2 − 5（32 像素写 0），与主线的
    * 1 + lr_unit_shift − lr_uv_shift 相同。单位先核对完再写寄存器，拒绝时 Set
    * 不动。
    */
   UsesLr = 0u;
   for (I = 0u; I < 3u; I++) {
      if (Pp->loop_filter.frame_restoration_type[I] != 0u)
         UsesLr = 1u;
   }
   for (I = 0u; I < 3u; I++) {
      uint32_t Log2 = Pp->loop_filter.log2_restoration_unit_size[I];
      uint32_t Unit = 3u;

      if (UsesLr) {
         if (Log2 < 5u || Log2 > 8u)
            return reject(Err, VCODEC_AV1_FILTER_REJ_LR_UNIT,
                          lr_unit_field[I], Log2);
         Unit = Log2 - 5u;
      }
      LrType |= (uint32_t)(Pp->loop_filter.frame_restoration_type[I] & 3u) <<
                (I * 2u);
      LrUnit |= Unit << (I * 2u);
   }

   FIELD(REG_FRAME_FLAGS, FLAG_ENABLE_CDEF, Enabled);
   FIELD(REG_CDEF_GRAIN, CDEF_DAMPING, Pp->cdef.damping);
   FIELD(REG_CDEF_GRAIN, CDEF_BITS, Bits);
   FIELD(REG_CDEF_LUMA_PRI, CDEF_LUMA_PRI, LumaPri);
   FIELD(REG_CDEF_CHROMA_PRI, CDEF_CHROMA_PRI, ChromaPri);
   FIELD(REG_CDEF_SEC, CDEF_LUMA_SEC, LumaSec);
   FIELD(REG_CDEF_SEC, CDEF_CHROMA_SEC, ChromaSec);

   FIELD(REG_LR_KIND, LR_KIND, LrType);
   FIELD(REG_LR_UNIT, LR_UNIT, LrUnit);

   if (Out != NULL) {
      Out->CdefEnabled = Enabled;
      Out->LrType = LrType;
      Out->LrUnit = LrUnit;
      Out->DbDataAddr = DecAddr + Dec->DbData.Offset;
      Out->DbCtrlAddr = DecAddr + Dec->DbCtrl.Offset;
      Out->CdefAddr = DecAddr + Dec->Cdef.Offset;
      Out->SrAddr = DecAddr + Dec->Sr.Offset;
      Out->LrAddr = DecAddr + Dec->Lr.Offset;
   }

   return VCODEC_AV1_FILTER_OK;
}
