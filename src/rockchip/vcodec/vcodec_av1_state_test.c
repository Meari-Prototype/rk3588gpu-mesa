/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU981 写表库的主机单测之一（rkvcodec_av1_state）：表面表与跨帧推导
 * （vcodec_av1_state.c）、参考帧段（vcodec_av1_refs.c）与运动矢量投影段
 * （vcodec_av1_mfmv.c）。期望值的来历与覆盖范围写在各节节首。共用的
 * failures、CHECK、取字段宏与底稿函数在 vcodec_av1_test.h；其余各节见
 * vcodec_av1_test.c 的文件头。
 * 文档：VID-REG-AV1
 */

#include "vcodec_av1_test.h"

/* ------------------------------------------------------------------ *
 * 表面表与跨帧推导（vcodec_av1_state.c）的主机单测。期望值按 AV1 规范
 * 5.9.2、5.9.3、5.9.14、5.9.22 手算，覆盖 order_hint_bits 0、7、8、order
 * hint 回绕、skip mode 有与没有前后参考，以及 SDK 结构里“未定、未指定”一类
 * 取值逐个输入。
 * ------------------------------------------------------------------ */

/* 把纹理号 Tex 的表面置成一份已提交、order hint 为 Hint 的有效表面。 */
static void
set_state_surface (VCODEC_AV1_SURFACE *Surfaces, uint32_t Tex,
                   uint32_t Hint)
{
   memset(&Surfaces[Tex], 0, sizeof(Surfaces[Tex]));
   Surfaces[Tex].Width = 352u;
   Surfaces[Tex].Height = 288u;
   Surfaces[Tex].BitDepth = VCODEC_AV1_BIT_DEPTH_8;
   Surfaces[Tex].OrderHint = Hint;
   Surfaces[Tex].Valid = 1u;
}

/* 规范 5.9.3 的 get_relative_dist：手算的回绕与不回绕取值。 */
static void
test_state_relative_dist (void)
{
   uint32_t Bits;

   CHECK(vcodec_av1_relative_dist(10u, 250u, 0u) == 0, "bits0 a");
   CHECK(vcodec_av1_relative_dist(250u, 10u, 0u) == 0, "bits0 b");

   CHECK(vcodec_av1_relative_dist(10u, 5u, 8u) == 5, "bits8 +5");
   CHECK(vcodec_av1_relative_dist(5u, 10u, 8u) == -5, "bits8 -5");
   CHECK(vcodec_av1_relative_dist(100u, 100u, 8u) == 0, "bits8 zero");
   CHECK(vcodec_av1_relative_dist(10u, 250u, 8u) == 16, "bits8 wrap +16");
   CHECK(vcodec_av1_relative_dist(250u, 10u, 8u) == -16, "bits8 wrap -16");
   CHECK(vcodec_av1_relative_dist(0u, 255u, 8u) == 1, "bits8 wrap +1");
   CHECK(vcodec_av1_relative_dist(255u, 0u, 8u) == -1, "bits8 wrap -1");

   CHECK(vcodec_av1_relative_dist(2u, 125u, 7u) == 5, "bits7 wrap +5");
   CHECK(vcodec_av1_relative_dist(125u, 2u, 7u) == -5, "bits7 wrap -5");
   CHECK(vcodec_av1_relative_dist(30u, 100u, 7u) == 58, "bits7 wrap +58");
   CHECK(vcodec_av1_relative_dist(100u, 30u, 7u) == -58, "bits7 wrap -58");

   /* 2～8 位：相邻两个 order hint 的差是 +1 与 −1。 */
   for (Bits = 2u; Bits <= VCODEC_AV1_ORDER_HINT_BITS_MAX; Bits++) {
      CHECK(vcodec_av1_relative_dist(1u, 0u, Bits) == 1, "bits%u +1", Bits);
      CHECK(vcodec_av1_relative_dist(0u, 1u, Bits) == -1, "bits%u -1", Bits);
   }
   /* 1 位时 m = 1，两个方向都是 −1，是规范的退化情形。 */
   CHECK(vcodec_av1_relative_dist(1u, 0u, 1u) == -1, "bits1 degenerate a");
   CHECK(vcodec_av1_relative_dist(0u, 1u, 1u) == -1, "bits1 degenerate b");
   /* 超出 0～8 的取值按 8 处理，位移不越界。 */
   CHECK(vcodec_av1_relative_dist(10u, 250u, 200u) == 16, "bits clamped");
}

/* 规范 5.9.2：七个参考的 OrderHints 与 RefFrameSignBias 手算组合。 */
static void
test_state_sign_bias (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   VCODEC_LAYOUT_ERROR E;
   static const uint32_t Hints[8] = {
      80u, 90u, 120u, 70u, 110u, 100u, 200u, 0u
   };
   /* dist(hint, 100)：−20、−10、+20、−30、+10、0、+100，故符号位是
    * 0、0、1、0、1、0、1。 */
   static const uint32_t Want[7] = { 0u, 0u, 1u, 0u, 1u, 0u, 1u };
   uint32_t i, j;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      set_state_surface(Surfaces, 20u + i, Hints[i]);

   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, &E) ==
         VCODEC_AV1_STATE_OK, "derive ok");
   CHECK(E.Code == VCODEC_AV1_STATE_OK && E.Field == NULL && E.Value == 0u,
         "err cleared on success");
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + i] == Hints[i],
            "orderhints[%u] = %u, want %u", VCODEC_AV1_REF_LAST + i,
            F.OrderHints[VCODEC_AV1_REF_LAST + i], Hints[i]);
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == Want[i],
            "bias[%u] = %u, want %u", VCODEC_AV1_REF_LAST + i,
            F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i], Want[i]);
   }
   CHECK(F.OrderHints[VCODEC_AV1_REF_INTRA] == 0u &&
         F.RefFrameSignBias[VCODEC_AV1_REF_INTRA] == 0u, "intra slot zero");
   CHECK(F.RefValidMask == 0xFFu, "all eight slots valid");
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      CHECK(F.RefOrderHints[i] == Hints[i], "reforderhints[%u]", i);

   /* order_hint_bits 为 0：符号位全 0，但参考的 order hint 仍从表面表读出。 */
   Pp.order_hint_bits = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "bits0 derive");
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == 0u,
            "bits0 bias[%u]", i);
      CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + i] == Hints[i],
            "bits0 orderhints[%u]", i);
   }
   CHECK(F.SkipModeAllowed == 0u, "bits0 skip not allowed");

   /* 帧内帧（KEY 与 INTRA_ONLY）：符号位与 OrderHints 全 0。 */
   for (i = 0u; i < 2u; i++) {
      Pp.order_hint_bits = 8u;
      Pp.format.frame_type = i == 0u ? VCODEC_AV1_FRAME_TYPE_KEY
                                     : VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "intra derive %u", i);
      CHECK(F.RefValidMask == 0xFFu, "intra still rebuilds DPB %u", i);
      for (j = 0u; j < VCODEC_AV1_REFS_PER_FRAME; j++) {
         CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + j] == 0u,
               "intra bias[%u]", j);
         CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + j] == 0u,
               "intra orderhints[%u]", j);
      }
      CHECK(F.SkipModeAllowed == 0u, "intra skip not allowed %u", i);
   }
}

/* order hint 回绕：8 位与 7 位各一组，只放有效的参考槽。 */
static void
test_state_sign_bias_wrap (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint32_t i;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.order_hint = 10u;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
   Pp.RefFrameMapTextureIndex[0] = 20u;
   Pp.RefFrameMapTextureIndex[1] = 21u;
   set_state_surface(Surfaces, 20u, 250u);
   set_state_surface(Surfaces, 21u, 20u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "wrap8 derive");
   /* dist(250, 10) = −16 是前向、dist(20, 10) = +10 是后向。 */
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST] == 0u, "wrap8 bias0");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + 1u] == 1u, "wrap8 bias1");
   CHECK(F.OrderHints[VCODEC_AV1_REF_LAST] == 250u, "wrap8 hint0");
   CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + 1u] == 20u, "wrap8 hint1");
   CHECK(F.RefValidMask == 0x03u, "wrap8 valid mask");
   for (i = 2u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == 0u,
            "wrap8 invalid bias[%u]", i);

   /* 7 位，当前 hint 100：hint 30 跨过 127 后是前进 58，符号位为 1。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.order_hint_bits = 7u;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
   Pp.RefFrameMapTextureIndex[0] = 20u;
   set_state_surface(Surfaces, 20u, 30u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "wrap7 derive");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST] == 1u, "wrap7 bias0");
   CHECK(F.OrderHints[VCODEC_AV1_REF_LAST] == 30u, "wrap7 hint0");
   CHECK(F.RefValidMask == 0x01u, "wrap7 valid mask");
   /* 无效槽的符号位必须是 0：hint 0 相对 100 在 7 位下 dist 为 +28，
    * 若不判有效会被错当成后向参考。 */
   for (i = 1u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == 0u,
            "wrap7 invalid bias[%u]", i);

   /* 有效表面即使 order hint 为 0 也正常算：当前 hint 250 时 dist(0, 250)
    * 为 +6，符号位为 1，与无效参考区分开。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.order_hint = 250u;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
   Pp.RefFrameMapTextureIndex[0] = 20u;
   set_state_surface(Surfaces, 20u, 0u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "valid zero hint derive");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST] == 1u,
         "valid zero hint bias");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + 1u] == 0u,
         "invalid ref beside valid zero hint");
}

/* 把七个 DPB 槽置成 Hints，ValidBits 的位 i 表示槽 i 是否有效。 */
static void
skip_setup (DXVA_PicParams_AV1 *Pp, VCODEC_AV1_SURFACE *Surfaces,
            const uint32_t *Hints, uint32_t ValidBits)
{
   uint32_t i;

   make_state_pp(Pp);
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp->RefFrameMapTextureIndex[i] =
         (i < VCODEC_AV1_REFS_PER_FRAME && ((ValidBits >> i) & 1u) != 0u)
            ? (UCHAR)(20u + i) : (UCHAR)VCODEC_AV1_INVALID_TEXTURE;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      if (((ValidBits >> i) & 1u) != 0u)
         set_state_surface(Surfaces, 20u + i, Hints[i]);
}

/* 一组 skip mode 用例：期望是否允许与两个 refFrame 值。 */
static void
check_skip (const char *Name, const uint32_t *Hints, uint32_t ValidBits,
            uint32_t WantAllowed, uint32_t Want0, uint32_t Want1)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;

   memset(Surfaces, 0, sizeof(Surfaces));
   skip_setup(&Pp, Surfaces, Hints, ValidBits);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "%s: derive", Name);
   CHECK(F.SkipModeAllowed == WantAllowed, "%s: allowed %u, want %u", Name,
         F.SkipModeAllowed, WantAllowed);
   CHECK(F.SkipModeFrame[0] == Want0, "%s: frame0 %u, want %u", Name,
         F.SkipModeFrame[0], Want0);
   CHECK(F.SkipModeFrame[1] == Want1, "%s: frame1 %u, want %u", Name,
         F.SkipModeFrame[1], Want1);
}

/* 规范 5.9.22：手算的前向与后向参考组合。 */
static void
test_state_skip_mode (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F, FBase;
   static const uint32_t A[7] = { 80u, 90u, 120u, 70u, 110u, 100u, 60u };
   static const uint32_t B[7] = { 80u, 90u, 0u, 0u, 0u, 0u, 0u };
   static const uint32_t C[7] = {
      110u, 120u, 130u, 140u, 150u, 160u, 170u
   };
   static const uint32_t G[7] = { 250u, 20u, 0u, 0u, 0u, 0u, 0u };
   static const uint32_t H[7] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u };
   uint32_t i;

   /* A：前向下标 1（hint 90）、后向下标 4（hint 110），两块是 LAST2 与
    * BWDREF，即 2 与 5。 */
   check_skip("forward+backward", A, 0x7Fu, 1u, 2u, 5u);
   /* B：只有两个前向参考，次近前向是下标 0，两块是 LAST 与 LAST2。 */
   check_skip("two forward", B, 0x03u, 1u, 1u, 2u);
   /* C：七个参考全是后向，没有前向，skip mode 不允许。 */
   check_skip("no forward", C, 0x7Fu, 0u, 0u, 0u);
   /* H：没有有效参考，不允许。 */
   check_skip("no valid refs", H, 0x00u, 0u, 0u, 0u);

   /* 帧内帧、reference_select 为 0、order_hint_bits 为 0 各一组。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "intra derive");
   CHECK(F.SkipModeAllowed == 0u, "intra skip not allowed");

   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   Pp.coding.reference_mode = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "reference_select0 derive");
   CHECK(F.SkipModeAllowed == 0u, "reference_select0 skip not allowed");

   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   Pp.order_hint_bits = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "bits0 derive");
   CHECK(F.SkipModeAllowed == 0u, "bits0 skip not allowed");

   /* coding.skip_mode 是块级的 skip_mode_present，不参与本推导。 */
   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &FBase, NULL) ==
         VCODEC_AV1_STATE_OK, "base derive");
   for (i = 0u; i < 2u; i++) {
      Pp.coding.skip_mode = i;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "skip_mode%u derive", i);
      CHECK(memcmp(&F, &FBase, sizeof(F)) == 0,
            "skip_mode%u does not change derivation", i);
   }

   /* G：8 位回绕，当前 hint 10。hint 250 是前向（dist −16）、hint 20 是
    * 后向（dist +10），两块是 LAST 与 LAST2。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   skip_setup(&Pp, Surfaces, G, 0x03u);
   Pp.order_hint = 10u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "wrap derive");
   CHECK(F.SkipModeAllowed == 1u && F.SkipModeFrame[0] == 1u &&
         F.SkipModeFrame[1] == 2u, "wrap frames");
}

/* 规范 5.9.2 的 CodedLossless：手算的量化与分段组合。 */
static void
test_state_coded_lossless (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint32_t Seg;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);

#define LOSSLESS_IS(Want, Name)                                                \
   do {                                                                       \
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==               \
            VCODEC_AV1_STATE_OK, "%s: derive", Name);                         \
      CHECK(F.CodedLossless == (Want), "%s: lossless %u, want %u", Name,       \
            F.CodedLossless, (uint32_t)(Want));                                \
   } while (0)

   Pp.quantization.base_qindex = 0u;
   LOSSLESS_IS(1u, "base0");
   Pp.quantization.base_qindex = 1u;
   LOSSLESS_IS(0u, "base1");

   /* 五个 delta_q 逐个非零。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.y_dc_delta_q = 1;
   LOSSLESS_IS(0u, "y_dc_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.u_dc_delta_q = -1;
   LOSSLESS_IS(0u, "u_dc_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.u_ac_delta_q = 1;
   LOSSLESS_IS(0u, "u_ac_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.v_dc_delta_q = 1;
   LOSSLESS_IS(0u, "v_dc_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.v_ac_delta_q = 1;
   LOSSLESS_IS(0u, "v_ac_delta_q");

   /* 段 3 的 ALT_Q：base 0 + 5 得 5，不是无损；−32768 截断到 0，是无损。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[3].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = 5;
   LOSSLESS_IS(0u, "alt_q +5");
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = -32768;
   LOSSLESS_IS(1u, "alt_q clipped to 0");
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = 32767;
   LOSSLESS_IS(0u, "alt_q clipped to 255");

   /* 八段全开 ALT_Q：base 10 + (−10) 都得 0，是无损；一段 −9 得 1，不是。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 10u;
   Pp.segmentation.enabled = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
      Pp.segmentation.feature_mask[Seg].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_Q] = -10;
   }
   LOSSLESS_IS(1u, "all segments offset -10");
   Pp.segmentation.feature_data[5][VCODEC_AV1_SEG_LVL_ALT_Q] = -9;
   LOSSLESS_IS(0u, "one segment qindex 1");

   /* segmentation.enabled 为 0 时 feature_mask 不生效。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.segmentation.feature_mask[3].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = 5;
   LOSSLESS_IS(1u, "disabled segmentation ignored");

   /* 分段 feature 全开、feature_data 两端，且 base 为 0：仍然无损。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.segmentation.enabled = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++)
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
   LOSSLESS_IS(1u, "all features on, base0");

#undef LOSSLESS_IS
}

/* 规范 5.9.14 的 LastActiveSegId 与 SegIdPreSkip。 */
static void
test_state_seg_ids (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint32_t Seg;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);

#define SEG_IS(WantLast, WantPre, Name)                                        \
   do {                                                                       \
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==               \
            VCODEC_AV1_STATE_OK, "%s: derive", Name);                         \
      CHECK(F.LastActiveSegId == (WantLast), "%s: last %u, want %u", Name,     \
            F.LastActiveSegId, (uint32_t)(WantLast));                          \
      CHECK(F.SegIdPreSkip == (WantPre), "%s: preskip %u, want %u", Name,      \
            F.SegIdPreSkip, (uint32_t)(WantPre));                              \
   } while (0)

   SEG_IS(0u, 0u, "no features");

   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[3].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
   SEG_IS(3u, 0u, "segment 3 alt_q");

   /* feature 号 5（SEG_LVL_REF_FRAME）按规范 >= 5 置 preskip。 */
   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[5].mask =
      1u << VCODEC_AV1_SEG_LVL_REF_FRAME;
   SEG_IS(5u, 1u, "segment 5 ref_frame");

   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[6].mask = 1u << 4u;   /* ALT_LF_V */
   SEG_IS(6u, 0u, "segment 6 feature 4");

   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[7].mask = 1u << 7u;   /* GLOBALMV */
   SEG_IS(7u, 1u, "segment 7 globalmv");

   /* 号最大的段优先；全开时 last 为 7、preskip 为 1。 */
   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++)
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
   SEG_IS(7u, 1u, "all features on");

   /* enabled 为 0：两个结果都是 0。 */
   make_state_pp(&Pp);
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++)
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
   SEG_IS(0u, 0u, "all features but disabled");

#undef SEG_IS
}

/* vcodec_av1_surface_commit：只写当前纹理号那一项，mi 尺寸手算。 */
static void
test_state_commit (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint8_t Cdf[VCODEC_AV1_CDF_COPY_SIZE];
   static const struct {
      uint32_t W, H, C, R;
   } MiCases[] = {
      { 64u, 64u, 16u, 16u },
      { 66u, 66u, 18u, 18u },
      { 196u, 196u, 50u, 50u },
      { 352u, 288u, 88u, 72u },
      { 1920u, 1080u, 480u, 270u },
      { 4096u, 2304u, 1024u, 576u },
   };
   uint32_t i;

   memset(Surfaces, 0, sizeof(Surfaces));
   memset(Cdf, 0x5A, sizeof(Cdf));
   make_state_pp(&Pp);
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      set_state_surface(Surfaces, 20u + i, 80u + i * 10u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "derive before commit");

   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 0x1000u, 0x2000u, 0x3000u,
                             Cdf);
   CHECK(Surfaces[10].LumaAddr == 0x1000u, "commit luma");
   CHECK(Surfaces[10].ChromaAddr == 0x2000u, "commit chroma");
   CHECK(Surfaces[10].MvAddr == 0x3000u, "commit mv");
   CHECK(Surfaces[10].Width == 352u && Surfaces[10].Height == 288u,
         "commit dims");
   CHECK(Surfaces[10].BitDepth == VCODEC_AV1_BIT_DEPTH_8, "commit depth");
   CHECK(Surfaces[10].FrameType == VCODEC_AV1_FRAME_TYPE_INTER,
         "commit frame type");
   CHECK(Surfaces[10].OrderHint == 100u, "commit order hint");
   CHECK(memcmp(Surfaces[10].OrderHints, F.OrderHints,
                sizeof(F.OrderHints)) == 0, "commit order hints");
   CHECK(Surfaces[10].MiCols == 88u && Surfaces[10].MiRows == 72u,
         "commit mi 352x288");
   CHECK(Surfaces[10].Valid == 1u, "commit valid");
   CHECK(Surfaces[10].Cdf == Cdf, "commit cdf pointer");
   /* 邻近表面与其它字段不动。 */
   CHECK(Surfaces[11].Valid == 0u && Surfaces[11].LumaAddr == 0u,
         "commit leaves other surface untouched");
   CHECK(Surfaces[20].OrderHint == 80u, "commit leaves reference untouched");

   /* mi 尺寸按规范 compute_image_size 手算的一组边界尺寸。 */
   for (i = 0u; i < sizeof(MiCases) / sizeof(MiCases[0]); i++) {
      memset(Surfaces, 0, sizeof(Surfaces));
      make_state_pp(&Pp);
      Pp.width = MiCases[i].W;
      Pp.height = MiCases[i].H;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "mi derive %u", i);
      vcodec_av1_surface_commit(&Pp, Surfaces, &F, 0u, 0u, 0u, NULL);
      CHECK(Surfaces[10].MiCols == MiCases[i].C,
            "mi cols %ux%u = %u, want %u", MiCases[i].W, MiCases[i].H,
            Surfaces[10].MiCols, MiCases[i].C);
      CHECK(Surfaces[10].MiRows == MiCases[i].R,
            "mi rows %ux%u = %u, want %u", MiCases[i].W, MiCases[i].H,
            Surfaces[10].MiRows, MiCases[i].R);
      CHECK(Surfaces[10].Cdf == NULL, "commit null cdf %u", i);
   }

   /* 超分辨率：表面宽记 DXVA 的 width（放大后的 352，硬件写 DPB 的宽）；高不受
    * 影响。MI 网格仍按编码宽 313 算。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.coding.superres = 1u;
   Pp.superres_denom = 9u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "derive before superres");
   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[10].Width == 352u, "commit superres width %u",
         Surfaces[10].Width);
   CHECK(Surfaces[10].Height == 288u, "commit superres height %u",
         Surfaces[10].Height);
   /* MI 网格也按编码宽算：313 宽是 2 × ceil(313 / 8) = 80 列，高不变。 */
   CHECK(Surfaces[10].MiCols == 80u, "commit superres mi cols %u",
         Surfaces[10].MiCols);
   CHECK(Surfaces[10].MiRows == 72u, "commit superres mi rows %u",
         Surfaces[10].MiRows);

   /* 无效纹理号、空指针：什么也不做。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "derive before no-ops");
   Pp.CurrPicTextureIndex = VCODEC_AV1_INVALID_TEXTURE;
   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[0].Valid == 0u, "invalid texture no-op");
   Pp.CurrPicTextureIndex = 200u;
   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[0].Valid == 0u, "out-of-range texture no-op");
   Pp.CurrPicTextureIndex = 10u;
   vcodec_av1_surface_commit(NULL, Surfaces, &F, 1u, 2u, 3u, Cdf);
   vcodec_av1_surface_commit(&Pp, NULL, &F, 1u, 2u, 3u, Cdf);
   vcodec_av1_surface_commit(&Pp, Surfaces, NULL, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[10].Valid == 0u, "null argument no-op");
}

/* 推导结果与一组手算的无关字段无关：SDK 里“未定、未指定”一类取值逐个输入。 */
static void
check_unspecified_same (const char *Name, const DXVA_PicParams_AV1 *Pp,
                        VCODEC_AV1_SURFACE *Surfaces,
                        const VCODEC_AV1_FRAME *Base)
{
   VCODEC_AV1_FRAME F;

   CHECK(vcodec_av1_state_derive(Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "%s: derive", Name);
   CHECK(memcmp(&F, Base, sizeof(F)) == 0, "%s: output changed", Name);
}

static void
test_state_unspecified (void)
{
   DXVA_PicParams_AV1 Pp, Base;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME FBase;
   uint32_t i, v;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      set_state_surface(Surfaces, 20u + i, 80u + i * 10u);
   memcpy(&Base, &Pp, sizeof(Base));
   CHECK(vcodec_av1_state_derive(&Base, Surfaces, &FBase, NULL) ==
         VCODEC_AV1_STATE_OK, "base derive");

   /* 逐个把 推导不读的字段设成非缺省值，推导结果逐字节不变。 */
#define SAME(Name) check_unspecified_same(Name, &Pp, Surfaces, &FBase)
   memcpy(&Pp, &Base, sizeof(Pp));
   Pp.seq_profile = 2u;
   Pp.bitdepth = 12u;
   Pp.max_width = 4096u;
   Pp.max_height = 2304u;
   Pp.superres_denom = 16u;
   Pp.format.mono_chrome = 1u;
   Pp.format.subsampling_x = 0u;
   Pp.format.subsampling_y = 0u;
   Pp.format.show_frame = 1u;
   Pp.format.showable_frame = 1u;
   Pp.format.Reserved = 1u;
   Pp.coding.use_128x128_superblock = 1u;
   Pp.coding.screen_content_tools = 1u;
   Pp.coding.intrabc = 1u;
   Pp.coding.tx_mode = 3u;
   Pp.coding.disable_cdf_update = 1u;
   Pp.coding.skip_mode = 1u;
   Pp.coding.Reserved = 31u;
   Pp.CurrPicTextureIndex = 120u;
   Pp.tiles.cols = 64u;
   Pp.tiles.rows = 64u;
   Pp.tiles.context_update_id = 0xFFFFu;
   Pp.interp_filter = 4u;
   Pp.quantization.delta_q_present = 1u;
   Pp.quantization.delta_q_res = 3u;
   Pp.quantization.qm_y = 0xFFu;
   Pp.quantization.qm_u = 15u;
   Pp.quantization.qm_v = 0u;
   Pp.cdef.bits = 3u;
   Pp.cdef.damping = 3u;
   Pp.loop_filter.delta_lf_res = 3u;
   Pp.loop_filter.frame_restoration_type[0] = 3u;
   Pp.loop_filter.log2_restoration_unit_size[0] = 8u;
   Pp.segmentation.update_map = 1u;
   Pp.segmentation.update_data = 1u;
   Pp.segmentation.temporal_update = 1u;
   Pp.film_grain.apply_grain = 1u;
   Pp.film_grain.num_y_points = 14u;
   Pp.film_grain.ar_coeff_lag = 3u;
   Pp.Reserved32Bits = 0xDEADBEEFu;
   Pp.StatusReportFeedbackNumber = 0x12345678u;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      Pp.frame_refs[i].width = 1920u;
      Pp.frame_refs[i].height = 1080u;
      Pp.frame_refs[i].wmmat[0] = -12345;
      Pp.frame_refs[i].wminvalid = 1u;
      Pp.frame_refs[i].wmtype = 3u;
      Pp.frame_refs[i].Reserved16Bits = 0xFFFFu;
   }
   SAME("unrelated fields");
#undef SAME

   /* Reserved 与 StatusReportFeedbackNumber 取 0 与非 0，输出都不变。 */
   memcpy(&Pp, &Base, sizeof(Pp));
   Pp.Reserved32Bits = 0u;
   Pp.StatusReportFeedbackNumber = 0u;
   check_unspecified_same("reserved zero", &Pp, Surfaces, &FBase);
   Pp.Reserved32Bits = 0xFFFFFFFFu;
   Pp.StatusReportFeedbackNumber = 0xFFFFFFFFu;
   check_unspecified_same("reserved nonzero", &Pp, Surfaces, &FBase);

   /* SDK 枚举逐个输入：这些字段在推导中不读，推导结果不变，且不产生拒绝。 */
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.coding.tx_mode = v;
      check_unspecified_same("tx_mode", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 4u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.interp_filter = (UCHAR)v;
      check_unspecified_same("interp_filter", &Pp, Surfaces, &FBase);
   }
   for (v = 8u; v <= 17u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.superres_denom = (UCHAR)v;
      check_unspecified_same("superres_denom", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.seq_profile = (UCHAR)v;
      check_unspecified_same("seq_profile", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 7u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.primary_ref_frame = (UCHAR)v;
      check_unspecified_same("primary_ref_frame", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.quantization.delta_q_res = v;
      check_unspecified_same("delta_q_res", &Pp, Surfaces, &FBase);
   }

   /* 建议：下面这些字段 推导不读，同样逐个输入一遍，判据是
    * 输出逐字节不变。 */
   for (v = 0u; v <= 1u; v++) {
      uint32_t y;

      for (y = 0u; y <= 1u; y++) {
         memcpy(&Pp, &Base, sizeof(Pp));
         Pp.format.subsampling_x = (UCHAR)v;
         Pp.format.subsampling_y = (UCHAR)y;
         check_unspecified_same("subsampling", &Pp, Surfaces, &FBase);
      }
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.cdef.bits = (UCHAR)v;
      check_unspecified_same("cdef.bits", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.loop_filter.frame_restoration_type[0] = (UCHAR)v;
      Pp.loop_filter.frame_restoration_type[1] = (UCHAR)v;
      Pp.loop_filter.frame_restoration_type[2] = (UCHAR)v;
      check_unspecified_same("restoration_type", &Pp, Surfaces, &FBase);
   }
   for (v = 6u; v <= 8u; v++) {
      uint32_t i2;

      memcpy(&Pp, &Base, sizeof(Pp));
      for (i2 = 0u; i2 < 3u; i2++)
         Pp.loop_filter.log2_restoration_unit_size[i2] = (USHORT)v;
      check_unspecified_same("lr_unit_size", &Pp, Surfaces, &FBase);
   }
   /* 颗粒的亮点数取 0 与越界值（规范的上限是 14）。 */
   memcpy(&Pp, &Base, sizeof(Pp));
   Pp.film_grain.num_y_points = 0u;
   check_unspecified_same("num_y_points 0", &Pp, Surfaces, &FBase);
   Pp.film_grain.num_y_points = 15u;
   check_unspecified_same("num_y_points 15", &Pp, Surfaces, &FBase);
   Pp.film_grain.num_y_points = 255u;
   check_unspecified_same("num_y_points 255", &Pp, Surfaces, &FBase);

   /* 推导读的字段也逐个输入一遍，只要求通过且结果确定，重点是不崩溃、
    * 不写越界：frame_type 0～3、order_hint_bits 0～8、frame_refs[i].Index
    * 0～7 与越界、RefFrameMapTextureIndex 0xFF。 */
   for (v = 0u; v <= 3u; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.format.frame_type = v;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "frame_type %u derive", v);
   }
   for (v = 0u; v <= VCODEC_AV1_ORDER_HINT_BITS_MAX; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.order_hint_bits = (UCHAR)v;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "order_hint_bits %u derive", v);
   }
   /* order_hint_bits 大于 8 时按 8 处理：从推导入口再核一次，两个取值的结果
    * 逐字节相同（skip mode 等字段都不变）。 */
   {
      VCODEC_AV1_FRAME F8, F200;

      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.order_hint_bits = VCODEC_AV1_ORDER_HINT_BITS_MAX;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F8, NULL) ==
            VCODEC_AV1_STATE_OK, "bits 8 derive");
      Pp.order_hint_bits = 200u;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F200, NULL) ==
            VCODEC_AV1_STATE_OK, "bits 200 derive");
      CHECK(memcmp(&F8, &F200, sizeof(F8)) == 0, "bits 200 differs from bits 8");
      CHECK(F200.SkipModeAllowed == F8.SkipModeAllowed, "bits 200 skip mode");
   }
   for (v = 0u; v <= 9u; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.frame_refs[0].Index = (UCHAR)v;   /* 8、9 越界 */
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "frame_refs index %u derive", v);
   }
   for (v = 200u; v <= 255u; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.frame_refs[0].Index = (UCHAR)v;   /* 200～255 越界 */
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "frame_refs index %u derive", v);
   }
   {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
         Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "all 0xFF refs derive");
      CHECK(F.RefValidMask == 0u, "all 0xFF refs valid mask");
      CHECK(F.SkipModeAllowed == 0u, "all 0xFF refs skip not allowed");
   }
}

/* 原因码与空指针：给出对象、字段与取值。 */
static void
test_state_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   VCODEC_LAYOUT_ERROR E;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);

   CHECK(strcmp(vcodec_av1_state_reason_name(VCODEC_AV1_STATE_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_av1_state_reason_name(VCODEC_AV1_STATE_REJ_POINTER),
                "POINTER") == 0, "POINTER name");
   CHECK(vcodec_av1_state_reason_name(VCODEC_AV1_STATE_REJ_TOTAL)[0] == '?',
         "unknown name");

   CHECK(vcodec_av1_state_derive(NULL, Surfaces, &F, &E) ==
         VCODEC_AV1_STATE_REJ_POINTER, "null pp");
   CHECK(E.Code == VCODEC_AV1_STATE_REJ_POINTER &&
         strcmp(E.Field, "pp") == 0 && E.Value == 0u, "null pp reason");
   CHECK(vcodec_av1_state_derive(&Pp, NULL, &F, &E) ==
         VCODEC_AV1_STATE_REJ_POINTER, "null surfaces");
   CHECK(E.Code == VCODEC_AV1_STATE_REJ_POINTER &&
         strcmp(E.Field, "surfaces") == 0 && E.Value == 0u,
         "null surfaces reason");
   /* Out 可省，省时只做核对。 */
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, NULL, &E) ==
         VCODEC_AV1_STATE_OK, "null out ok");
   CHECK(E.Code == VCODEC_AV1_STATE_OK, "null out err cleared");
}

/* ------------------------------------------------------------------ *
 * 参考帧段（vcodec_av1_refs.c）的主机单测。期望值按规范 5.9.9 的编码宽与
 * 主线 set_reference_frames 的算式手算，覆盖七个参考、缺失参考、帧内块复制、
 * 超分辨率（352/9）、符号位与 skip 模式的两个参考。
 * ------------------------------------------------------------------ */

/* 一份帧间帧与它的表面表：七个参考依次用槽 0～6，槽的纹理号 20～27，每个参考
 * 表面 352×288、三个地址按纹理号区分；当前帧的纹理号 10，三个地址已写好，
 * 元数据仍是上一帧的（Valid 为 0）。 */
static void
make_refs_pp (DXVA_PicParams_AV1 *Pp, VCODEC_AV1_SURFACE *Surfaces)
{
   uint32_t I;

   make_state_pp(Pp);
   memset(Surfaces, 0, sizeof(VCODEC_AV1_SURFACE_TABLE));
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      set_state_surface(Surfaces, 20u + I, 80u + I * 10u);
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++) {
      Surfaces[20u + I].LumaAddr = 0x10000000u + (uint64_t)(20u + I) * 0x10000u;
      Surfaces[20u + I].ChromaAddr = Surfaces[20u + I].LumaAddr + 0x8000u;
      Surfaces[20u + I].MvAddr = Surfaces[20u + I].LumaAddr + 0xC000u;
   }
   Surfaces[10].LumaAddr = 0x20000000u;
   Surfaces[10].ChromaAddr = 0x20008000u;
   Surfaces[10].MvAddr = 0x2000C000u;
   Surfaces[10].Valid = 0u;
}

/* 运行一次参考帧段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_refs (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *Frame,
          const VCODEC_AV1_SURFACE *Surfaces, VCODEC_AV1_REG_SET *Set,
          VCODEC_AV1_REFS *Out, VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_refs_params(Pp, Frame, Surfaces, Set, Out, Err);
}

/* 七个参考都有效：参考帧数、宽高、1 倍的缩放、地址、符号位与 skip 参考。 */
static void
test_refs_basic (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "refs derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "refs ok");

   CHECK(Out.RefFrames == 7u, "ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == 0u, "no missing ref");
   CHECK(Out.Intrabc == 0u, "not intrabc");
   /* 七个参考都没缩放，但这是帧间帧：缩放的开关按硬件的缺陷恒写 1（见
    * vcodec_av1_refs.c 文件头），与缩放值本身是否为 1 倍无关。 */
   CHECK(Out.ScaleEnabled == 1u, "inter scaling switch on");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 7u, "reg ref frames");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 1u,
         "reg scaling switch on");

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_HEIGHT) == 288u,
            "ref %u height", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_WIDTH) == 352u,
            "ref %u width", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_VER_SCALE) ==
            VCODEC_AV1_REF_SCALE_ONE, "ref %u ver scale", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE) ==
            VCODEC_AV1_REF_SCALE_ONE, "ref %u hor scale", I);
      CHECK(Out.LumaAddr[I] == 0x10000000u + (uint64_t)(20u + I) * 0x10000u,
            "ref %u luma addr", I);
      CHECK(Out.ChromaAddr[I] == Out.LumaAddr[I] + 0x8000u,
            "ref %u chroma addr", I);
      CHECK(Out.MvAddr[I] == Out.LumaAddr[I] + 0xC000u, "ref %u mv addr", I);
   }

   /* 符号位：七个槽的 order hint 是 80、90、100、110、120、130、140，当前
    * 100，8 位；比当前大的四个槽是 3～6。 */
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF0) == 0u, "bias 0");
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF1) == 0u, "bias 1");
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF2) == 0u, "bias 2");
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF3) == 1u, "bias 3");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SIGN_BIAS_REF4) == 1u, "bias 4");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SIGN_BIAS_REF5) == 1u, "bias 5");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SIGN_BIAS_REF6) == 1u, "bias 6");
   CHECK(Set.Value[VDPU981_REG_SIGN_BIAS_LO >> 2] == 0x80000000u,
         "sign bias word 0x%08X", Set.Value[VDPU981_REG_SIGN_BIAS_LO >> 2]);
   CHECK(Set.Value[VDPU981_REG_FRAME_REFS >> 2] == 0x1Cu,
         "sign bias high word 0x%08X",
         Set.Value[VDPU981_REG_FRAME_REFS >> 2]);

   /* skip 模式的两个参考：最近前向是槽 1、最近后向是槽 3，得 2 与 4。 */
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 2u, "skip ref 0");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 4u, "skip ref 1");
   CHECK(Set.Value[VDPU981_REG_SKIP_REF0 >> 2] == 0x08000000u,
         "skip ref 0 word");
   CHECK(Set.Value[VDPU981_REG_SKIP_REF1 >> 2] == 0x10000000u,
         "skip ref 1 word");
}

/* 无效的参考填当前帧并记进缺失位图：表面未提交、地址为 0、纹理号无效、槽号
 * 越界各一例；当前帧的地址为 0 时按原因拒绝。 */
static void
test_refs_missing (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   VCODEC_LAYOUT_ERROR E;

   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "missing derive");

   /* 参考 2 的表面没有提交过。 */
   S[22].Valid = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing one");
   CHECK(Out.RefFrames == 6u, "missing one ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == (1u << 2), "missing one mask 0x%X",
         Out.MissingMask);
   CHECK(Out.LumaAddr[2] == 0x20000000u, "missing luma is current");
   CHECK(Out.ChromaAddr[2] == 0x20008000u, "missing chroma is current");
   CHECK(Out.MvAddr[2] == 0x2000C000u, "missing mv is current");
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(2u), REF_WIDTH) == 352u,
         "missing width is current");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(2u), REF_HOR_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "missing no scaling");

   /* 参考 3 的表面已提交但亮度地址为 0。 */
   S[23].LumaAddr = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing zero addr");
   CHECK(Out.MissingMask == ((1u << 2) | (1u << 3)), "missing zero mask 0x%X",
         Out.MissingMask);
   CHECK(Out.RefFrames == 5u, "missing zero ref frames %u", Out.RefFrames);

   /* 参考 4 的槽映射到无效纹理号。 */
   Pp.RefFrameMapTextureIndex[4] = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing texture");
   CHECK(Out.MissingMask == ((1u << 2) | (1u << 3) | (1u << 4)),
         "missing texture mask 0x%X", Out.MissingMask);
   CHECK(Out.RefFrames == 4u, "missing texture ref frames %u", Out.RefFrames);

   /* 参考 5 的槽号是 0xFF，参考 6 的槽号是 8。 */
   Pp.frame_refs[5].Index = VCODEC_AV1_INVALID_TEXTURE;
   Pp.frame_refs[6].Index = 8u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing slot");
   CHECK(Out.MissingMask == 0x7Cu, "missing slot mask 0x%X", Out.MissingMask);
   CHECK(Out.RefFrames == 2u, "missing slot ref frames %u", Out.RefFrames);

   /* 当前帧的亮度地址为 0：缺失参考填不了，按原因拒绝并清 0 出参。 */
   S[10].LumaAddr = 0u;
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_CUR_ADDR,
         "no current luma");
   CHECK(strcmp(E.Field, "surface.luma_addr") == 0, "no current luma field %s",
         E.Field);
   CHECK(E.Value == 0u, "no current luma value");
   CHECK(Out.RefFrames == 0u && Out.LumaAddr[0] == 0u, "reject clears out");

   S[10].LumaAddr = 0x20000000u;
   S[10].ChromaAddr = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_CUR_ADDR,
         "no current chroma");
   CHECK(strcmp(E.Field, "surface.chroma_addr") == 0,
         "no current chroma field %s", E.Field);
   S[10].ChromaAddr = 0x20008000u;
   S[10].MvAddr = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_CUR_ADDR,
         "no current mv");
   CHECK(strcmp(E.Field, "surface.mv_addr") == 0, "no current mv field %s",
         E.Field);
}

/* 帧内块复制：七个参考都是当前帧，参考帧数为 1，缺失位图为 0。 */
static void
test_refs_intrabc (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   make_refs_pp(&Pp, S);
   Pp.coding.intrabc = 1u;
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      Pp.frame_refs[I].Index = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "intrabc derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "intrabc ok");

   CHECK(Out.Intrabc == 1u, "intrabc flag");
   CHECK(Out.RefFrames == 1u, "intrabc ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == 0u, "intrabc no missing");
   CHECK(Out.ScaleEnabled == 1u, "intrabc scaling switch on");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 1u, "intrabc reg frames");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 1u,
         "intrabc reg scaling switch");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(Out.LumaAddr[I] == 0x20000000u, "intrabc ref %u luma", I);
      CHECK(Out.ChromaAddr[I] == 0x20008000u, "intrabc ref %u chroma", I);
      CHECK(Out.MvAddr[I] == 0x2000C000u, "intrabc ref %u mv", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_WIDTH) == 352u,
            "intrabc ref %u width", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE) ==
            VCODEC_AV1_REF_SCALE_ONE, "intrabc ref %u scale", I);
   }
   CHECK(Set.Value[VDPU981_REG_SIGN_BIAS_LO >> 2] == 0u, "intrabc bias low");
   CHECK(Set.Value[VDPU981_REG_FRAME_REFS >> 2] == 0u, "intrabc bias high");
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 1u, "intrabc skip ref 0");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 1u, "intrabc skip ref 1");
}

/* 超分辨率：当前帧 352 宽、分母 9，编码宽 313；参考的宽高按编码宽算缩放，
 * 缺失的参考填当前帧的编码宽。 */
static void
test_refs_superres (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   make_refs_pp(&Pp, S);
   Pp.coding.superres = 1u;
   Pp.superres_denom = 9u;
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      S[20u + I].Width = 313u;
   S[21].Width = 352u;    /* 槽 1 的表面是放大后的宽 */
   S[23].Height = 144u;   /* 槽 3 的表面是半个高 */
   S[22].Valid = 0u;      /* 槽 2 缺失，填当前帧 */
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "superres derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "superres ok");

   CHECK(Out.ScaleEnabled == 1u, "superres scaling on");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 1u,
         "superres reg scaling");

   /* 参考 0 的编码宽与当前帧相同：1 倍。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(0u), REF_WIDTH) == 313u,
         "superres ref0 width");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "superres ref0 scale");
   /* 参考 1 是 352 宽：(352 << 14 + 313 / 2) / 313 = 18425。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(1u), REF_WIDTH) == 352u,
         "superres ref1 width");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(1u), REF_HOR_SCALE) == 18425u,
         "superres ref1 hor scale %u",
         REGVAL_AT(Set, VDPU981_REF_SCALE_REG(1u), REF_HOR_SCALE));
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(1u), REF_VER_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "superres ref1 ver scale");
   /* 参考 3 是半个高：(144 << 14 + 288 / 2) / 288 = 8192。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(3u), REF_VER_SCALE) == 8192u,
         "superres ref3 ver scale %u",
         REGVAL_AT(Set, VDPU981_REF_SCALE_REG(3u), REF_VER_SCALE));
   /* 缺失的参考 2 填当前帧的编码宽 313，缩放 1 倍。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(2u), REF_WIDTH) == 313u,
         "superres missing width");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(2u), REF_HOR_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "superres missing scale");
}

/*
 * 参考帧数按不同纹理号计，不按不同槽计。第一例是探针内置段
 * av1-1-b8-01-size-66x66 第 1 帧（关键帧之后第 1 帧）的实测输入：七个参考的
 * Index 依次是 0～6，八个槽的 RefFrameMapTextureIndex 都是 0（vdecprobe -dump
 * 的 "ref[i] slot=i tex=0" 七行），只计 1。MPP 对同一输入写 1。
 */
static void
test_refs_texture_count (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   /* 七个槽、同一个纹理号 0：参考帧数 1，七个参考都取纹理号 0 的地址。 */
   make_refs_pp(&Pp, S);
   set_state_surface(S, 0u, 80u);
   S[0].LumaAddr = 0x30000000u;
   S[0].ChromaAddr = 0x30008000u;
   S[0].MvAddr = 0x3000C000u;
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      Pp.RefFrameMapTextureIndex[I] = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "tex count derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count same ok");
   CHECK(Out.RefFrames == 1u, "tex count same ref frames %u", Out.RefFrames);
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 1u,
         "tex count same reg %u", REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES));
   CHECK(Out.MissingMask == 0u, "tex count same no missing");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      CHECK(Out.LumaAddr[I] == 0x30000000u, "tex count same ref %u luma", I);

   /* 七个槽的纹理号两两不同（20～26）：参考帧数 7。 */
   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "tex count distinct derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count distinct ok");
   CHECK(Out.RefFrames == 7u, "tex count distinct ref frames %u",
         Out.RefFrames);

   /* 两两不同、其中参考 2 的表面没有提交过：不可用的不计，参考帧数 6。 */
   S[22].Valid = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count unusable ok");
   CHECK(Out.RefFrames == 6u, "tex count unusable ref frames %u",
         Out.RefFrames);
   CHECK(Out.MissingMask == (1u << 2), "tex count unusable mask 0x%X",
         Out.MissingMask);

   /* 混合：槽 0～6 的纹理号是 20、20、20、21、21、22、23，纹理号 23 不可用：
    * 可用的不同纹理号是 20、21、22，参考帧数 3，参考 6 缺失。 */
   make_refs_pp(&Pp, S);
   Pp.RefFrameMapTextureIndex[0] = 20u;
   Pp.RefFrameMapTextureIndex[1] = 20u;
   Pp.RefFrameMapTextureIndex[2] = 20u;
   Pp.RefFrameMapTextureIndex[3] = 21u;
   Pp.RefFrameMapTextureIndex[4] = 21u;
   Pp.RefFrameMapTextureIndex[5] = 22u;
   Pp.RefFrameMapTextureIndex[6] = 23u;
   S[23].Valid = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "tex count mixed derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count mixed ok");
   CHECK(Out.RefFrames == 3u, "tex count mixed ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == (1u << 6), "tex count mixed mask 0x%X",
         Out.MissingMask);
}

/* SDK 里“未定、未指定”一类取值：槽号 0～7 与越界、纹理号 0xFF、当前纹理号
 * 0xFF、skip 模式的两个参考取两端。 */
static void
test_refs_unspecified (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t Slot, I;

   /* 七个参考都指向同一个槽：参考帧数为 1，地址是该槽的表面。 */
   for (Slot = 0u; Slot < VCODEC_AV1_NUM_REF_FRAMES; Slot++) {
      make_refs_pp(&Pp, S);
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
         Pp.frame_refs[I].Index = (UCHAR)Slot;
      CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "slot %u derive", Slot);
      CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
            "slot %u ok", Slot);
      CHECK(Out.RefFrames == 1u, "slot %u ref frames %u", Slot, Out.RefFrames);
      CHECK(Out.MissingMask == 0u, "slot %u no missing", Slot);
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
         CHECK(Out.LumaAddr[I] ==
               0x10000000u + (uint64_t)(20u + Slot) * 0x10000u,
               "slot %u ref %u luma", Slot, I);
      }
   }

   /* 当前纹理号是 0xFF、七个参考都有效：不读当前帧，通过。 */
   make_refs_pp(&Pp, S);
   Pp.CurrPicTextureIndex = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "no current derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "no current ok");
   CHECK(Out.RefFrames == 7u && Out.MissingMask == 0u, "no current refs");
   CHECK(Out.LumaAddr[0] == 0x10000000u + 20u * 0x10000u, "no current luma");

   /* skip 模式的两个参考取两端：{7, 1}；不允许时写 1。 */
   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "skip derive");
   F.SkipModeAllowed = 1u;
   F.SkipModeFrame[0] = 7u;
   F.SkipModeFrame[1] = 1u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "skip ends ok");
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 7u, "skip end 7");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 1u, "skip end 1");
   F.SkipModeAllowed = 0u;
   F.SkipModeFrame[0] = 7u;
   F.SkipModeFrame[1] = 1u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "skip not allowed ok");
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 1u, "skip not allowed 0");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 1u, "skip not allowed 1");
}

/* 空指针、可省的出参、返回原因码时清 0，以及原因码的短名。 */
static void
test_refs_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   VCODEC_LAYOUT_ERROR E;

   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "reason derive");

   CHECK(vcodec_av1_refs_params(NULL, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "null pp field %s", E.Field);
   CHECK(vcodec_av1_refs_params(&Pp, NULL, S, &Set, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null frame");
   CHECK(strcmp(E.Field, "frame") == 0, "null frame field %s", E.Field);
   CHECK(vcodec_av1_refs_params(&Pp, &F, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null surfaces");
   CHECK(strcmp(E.Field, "surfaces") == 0, "null surfaces field %s", E.Field);
   CHECK(vcodec_av1_refs_params(&Pp, &F, S, NULL, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null set");
   CHECK(strcmp(E.Field, "set") == 0, "null set field %s", E.Field);

   CHECK(run_refs(&Pp, &F, S, &Set, NULL, NULL) == VCODEC_AV1_REFS_OK,
         "null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_refs_params(NULL, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_REFS_REJ_POINTER, "out cleared");
   CHECK(Out.RefFrames == 0u && Out.ScaleEnabled == 0u && Out.MissingMask == 0u &&
         Out.MvAddr[6] == 0u, "out cleared fields");

   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_OK), "OK") == 0,
         "reason name ok");
   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_REJ_POINTER),
                "POINTER") == 0, "reason name pointer");
   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_REJ_CUR_ADDR),
                "CUR_ADDR") == 0, "reason name cur addr");
   CHECK(strcmp(vcodec_av1_refs_reason_name(99u), "?") == 0,
         "reason name unknown");
}

/* ------------------------------------------------------------------ *
 * 参考帧段的帧内帧与缩放上限（vcodec_av1_refs.c）。
 * ------------------------------------------------------------------ */

/* 帧内帧（KEY、INTRA_ONLY）不用参考：七个参考都按无效处理，参考帧数为 0、
 * 缺失位图为 0，地址与宽高填当前帧；frame_refs 填无效值与填乱值结果相同。 */
static void
test_refs_intra (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I, Type;

   for (Type = 0u; Type < 2u; Type++) {
      uint32_t FrameType = (Type == 0u) ? VCODEC_AV1_FRAME_TYPE_KEY :
                                          VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;

      /* 七个参考全无效（槽号 0xFF）。 */
      make_refs_pp(&Pp, S);
      Pp.format.frame_type = FrameType;
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
         Pp.frame_refs[I].Index = VCODEC_AV1_INVALID_TEXTURE;
      CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "intra %u derive", FrameType);
      CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
            "intra %u ok", FrameType);
      CHECK(Out.RefFrames == 0u, "intra %u ref frames %u", FrameType,
            Out.RefFrames);
      CHECK(Out.MissingMask == 0u, "intra %u no missing", FrameType);
      CHECK(Out.Intrabc == 0u, "intra %u not intrabc", FrameType);
      CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 0u,
            "intra %u reg frames", FrameType);
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
         CHECK(Out.LumaAddr[I] == 0x20000000u, "intra %u ref %u luma",
               FrameType, I);
         CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_WIDTH) == 352u,
               "intra %u ref %u width", FrameType, I);
         CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE) ==
               VCODEC_AV1_REF_SCALE_ONE, "intra %u ref %u scale", FrameType, I);
      }
      CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 0u,
            "intra %u no scaling", FrameType);

      /* 七个参考填乱值（槽号 0～6、表面都有效）：结果不变。 */
      make_refs_pp(&Pp, S);
      Pp.format.frame_type = FrameType;
      CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "intra garbage %u derive", FrameType);
      CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
            "intra garbage %u ok", FrameType);
      CHECK(Out.RefFrames == 0u && Out.MissingMask == 0u,
            "intra garbage %u refs", FrameType);
      CHECK(Out.LumaAddr[0] == 0x20000000u, "intra garbage %u luma",
            FrameType);
   }
}

/* 缩放上限：参考与当前帧的尺寸比超过 4 倍时 16 位字段装不下，按原因拒绝；
 * 4 倍以内正常写。 */
static void
test_refs_scale_limit (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   VCODEC_LAYOUT_ERROR E;
   uint32_t I;

   /* 当前帧 64×64、参考 352×288：(352 << 14 + 32) / 64 = 90112。 */
   make_refs_pp(&Pp, S);
   Pp.width = 64u;
   Pp.height = 64u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "scale derive");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_SCALE,
         "scale reject");
   CHECK(strcmp(E.Field, "ref.hor_scale") == 0, "scale field %s", E.Field);
   CHECK(E.Value == 90112u, "scale value %u", E.Value);
   CHECK(Out.RefFrames == 0u && Out.LumaAddr[0] == 0u, "scale clears out");

   /* 宽 64 与当前帧相同、高 288：(288 << 14 + 32) / 64 = 73728，竖直超上限。 */
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      S[20u + I].Width = 64u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_SCALE,
         "scale vert reject");
   CHECK(strcmp(E.Field, "ref.ver_scale") == 0, "scale vert field %s", E.Field);
   CHECK(E.Value == 73728u, "scale vert value %u", E.Value);

   /* 参考 255×64：(255 << 14 + 32) / 64 = 65280，在上限内。 */
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++) {
      S[20u + I].Width = 255u;
      S[20u + I].Height = 64u;
   }
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_OK,
         "scale under limit ok");
   CHECK(Out.ScaleEnabled == 1u, "scale under limit enabled");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE) == 65280u,
         "scale under limit hor %u",
         REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE));
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_VER_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "scale under limit ver");

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_REJ_SCALE),
                "SCALE") == 0, "scale reason name");
}

/* ------------------------------------------------------------------ *
 * 运动矢量投影段（vcodec_av1_mfmv.c）的主机单测。期望值按主线 set_other_frames
 * 的挑选次序与 get_relative_dist 手算，覆盖三组都选中、叠加帧、帧内参考、mi
 * 尺寸不同、距离超上限、参考缺失、order hint 关闭、帧内帧与原因码。
 * ------------------------------------------------------------------ */

/* 9 位有符号字段的期望值：负数取低 9 位。 */
#define MF9(v) ((uint32_t)(v) & 0x1FFu)

/* 投影 1 的七个偏移各占一个寄存器，号从 20 起。 */
#define MF1REG(I) (VDPU981_REG_MF1_LAST + (uint32_t)(I) * 4u)

/* 投影 3 的七个偏移与两个距离的寄存器：184～188，再到 257、262。 */
static const uint32_t MvReg[7] = {
   VDPU981_REG_MV_LAST, VDPU981_REG_MV_LAST2, VDPU981_REG_MV_LAST3,
   VDPU981_REG_MV_GOLDEN, VDPU981_REG_MV_BWDREF, VDPU981_REG_MV_ALTREF2,
   VDPU981_REG_MV_ALTREF,
};

/* 一份帧间帧与它的表面表：七个参考依次用槽 0～6、纹理号 20～26，当前帧纹理号
 * 10；参考表面的 order hint、OrderHints、mi 尺寸与帧类型由各用例改。 */
static void
make_mfmv_pp (DXVA_PicParams_AV1 *Pp, VCODEC_AV1_SURFACE_TABLE S)
{
   uint32_t I;

   make_state_pp(Pp);
   Pp->coding.use_ref_frame_mvs = 1u;
   memset(S, 0, sizeof(VCODEC_AV1_SURFACE_TABLE));
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      S[20u + I].Width = 352u;
      S[20u + I].Height = 288u;
      S[20u + I].MiCols = 88u;
      S[20u + I].MiRows = 72u;
      S[20u + I].BitDepth = VCODEC_AV1_BIT_DEPTH_8;
      S[20u + I].FrameType = VCODEC_AV1_FRAME_TYPE_INTER;
      S[20u + I].OrderHint = 90u;
      S[20u + I].Valid = 1u;
      S[20u + I].LumaAddr = 0x10000000u + (uint64_t)(20u + I) * 0x10000u;
      S[20u + I].ChromaAddr = S[20u + I].LumaAddr + 0x8000u;
      S[20u + I].MvAddr = S[20u + I].LumaAddr + 0xC000u;
   }
   S[10].LumaAddr = 0x20000000u;
   S[10].ChromaAddr = 0x20008000u;
   S[10].MvAddr = 0x2000C000u;
}

/* 写一个参考表面的 order hint 与它解码时七个参考的 order hint。 */
static void
set_mfmv_hint (VCODEC_AV1_SURFACE *S, uint32_t Hint, const uint32_t *Hints)
{
   S->OrderHint = Hint;
   memcpy(S->OrderHints, Hints, sizeof(S->OrderHints));
}

/* 运行一次运动矢量投影段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_mfmv (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *Frame,
          const VCODEC_AV1_SURFACE *Surfaces, VCODEC_AV1_REG_SET *Set,
          VCODEC_AV1_MFMV *Out, VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_mfmv_params(Pp, Frame, Surfaces, Set, Out, Err);
}

/* 三组都选中：当前 hint 100、8 位，七个参考的 hint 是 90、80、70、110、120、
 * 130、60；LAST、BWDREF、ALTREF2 入选，三组偏移与两个距离逐项手算。 */
static void
test_mfmv_basic (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   static const uint32_t OhLast[8] = { 0u, 85u, 75u, 65u, 105u, 115u, 125u, 55u };
   static const uint32_t OhBwd[8] = { 0u, 110u, 100u, 90u, 130u, 140u, 150u, 80u };
   static const uint32_t OhAlt2[8] = { 0u, 120u, 110u, 100u, 140u, 150u, 160u, 90u };
   static const int32_t Mf1[7] = { 5, 15, 25, -15, -25, -35, 35 };
   static const int32_t Mf2[7] = { 10, 20, 30, -10, -20, -30, 40 };
   static const int32_t Mf3[7] = { 10, 20, 30, -10, -20, -30, 40 };
   static const int32_t Cur[7] = { 10, 20, 30, -10, -20, -30, 40 };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   set_mfmv_hint(&S[20], Hint[0], OhLast);
   set_mfmv_hint(&S[24], Hint[4], OhBwd);
   set_mfmv_hint(&S[25], Hint[5], OhAlt2);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "mfmv derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "mfmv ok");

   /* 三组选中 LAST（1）、BWDREF（5）、ALTREF2（6），开关全开。 */
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 1u, "mfmv use %u %u %u", Out.UseTemporal[0],
         Out.UseTemporal[1], Out.UseTemporal[2]);
   CHECK(Out.MfKind[0] == VCODEC_AV1_REF_LAST, "mfmv kind0 %u", Out.MfKind[0]);
   CHECK(Out.MfKind[1] == 5u, "mfmv kind1 %u", Out.MfKind[1]);
   CHECK(Out.MfKind[2] == 6u, "mfmv kind2 %u", Out.MfKind[2]);
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF0) == 1u, "mfmv reg use0");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF1) == 1u, "mfmv reg use1");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF2) == 1u, "mfmv reg use2");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u, "mfmv reg use3");

   /* 参考类型：LAST 写 0、BWDREF 写 4、ALTREF2 写 5。 */
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 0u, "mfmv reg kind0");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 4u, "mfmv reg kind1");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 5u, "mfmv reg kind2");

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(REGVAL_AT(Set, MF1REG(I), MF1_OFFSET) == MF9(Mf1[I]),
            "mfmv mf1 %u = %u", I, REGVAL_AT(Set, MF1REG(I), MF1_OFFSET));
      CHECK(Out.MfOffset[0][I] == Mf1[I], "mfmv out mf1 %u", I);
      CHECK(Out.MfOffset[1][I] == Mf2[I], "mfmv out mf2 %u", I);
      CHECK(Out.MfOffset[2][I] == Mf3[I], "mfmv out mf3 %u", I);
      CHECK(Out.CurOffset[I] == Cur[I], "mfmv out cur %u", I);
      CHECK(Out.CurROffset[I] == -Cur[I], "mfmv out rcur %u", I);
      CHECK(REGVAL_AT(Set, MvReg[I], CUR_OFFSET) == MF9(Cur[I]),
            "mfmv cur %u", I);
      CHECK(REGVAL_AT(Set, MvReg[I], CUR_ROFFSET) == MF9(-Cur[I]),
            "mfmv rcur %u", I);
      CHECK(REGVAL_AT(Set, MvReg[I], MF3_OFFSET) == MF9(Mf3[I]),
            "mfmv mf3 %u", I);
   }

   /* 投影 2 的七个偏移分在三个寄存器：27 的 bit22 是 last，47 的三段是 last2、
    * last3、golden，48 的三段是 bwdref、交替参考 2、交替参考。 */
   CHECK(REGVAL(Set, REG_MF2_LAST, MF2_LAST) == MF9(Mf2[0]),
         "mfmv mf2 last");
   CHECK(REGVAL(Set, REG_MF2_LAST2, MF2_LAST2) == MF9(Mf2[1]),
         "mfmv mf2 last2");
   CHECK(REGVAL(Set, REG_MF2_LAST2, MF2_LAST3) == MF9(Mf2[2]),
         "mfmv mf2 last3");
   CHECK(REGVAL(Set, REG_MF2_LAST2, MF2_GOLDEN) == MF9(Mf2[3]),
         "mfmv mf2 golden");
   CHECK(REGVAL(Set, REG_MF2_BWDREF, MF2_BWDREF) == MF9(Mf2[4]),
         "mfmv mf2 bwdref");
   CHECK(REGVAL(Set, REG_MF2_BWDREF, MF2_ALTREF2) == MF9(Mf2[5]),
         "mfmv mf2 altref2");
   CHECK(REGVAL(Set, REG_MF2_BWDREF, MF2_ALTREF) == MF9(Mf2[6]),
         "mfmv mf2 altref");

   /* 本段不写 use_temporal3 与 tile 的字段：Set 里原有的位保留。 */
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_MV_MODE >> 2] = 0x00001001u;   /* bit0 与 bit12 */
   CHECK(vcodec_av1_mfmv_params(&Pp, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_MFMV_OK, "mfmv keep ok");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 1u, "mfmv keeps use3");
   CHECK((Set.Value[VDPU981_REG_MV_MODE >> 2] & 0x1000u) != 0u,
         "mfmv keeps tile field");
}

/* 叠加帧：LAST 自己记下的 ALTREF 的 order hint 等于本帧 GOLDEN 的 hint 时跳过
 * LAST；计数照减一次（LAST 存在就减），第二、三组是 BWDREF 与 ALTREF2，第三组
 * 之后计数为负，ALTREF 与 LAST2 都不参选。 */
static void
test_mfmv_overlay (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   static const uint32_t OhLast[8] = { 0u, 85u, 75u, 65u, 105u, 115u, 125u, 110u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   set_mfmv_hint(&S[20], Hint[0], OhLast);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "overlay derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "overlay ok");

   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 0u,
         "overlay kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 0u, "overlay use");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 4u, "overlay reg kind0");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 5u, "overlay reg kind1");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 7u, "overlay reg kind2");
   /* 第三组没选中：偏移全 0，投影 3 的偏移也是 0。 */
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(REGVAL_AT(Set, MvReg[I], MF3_OFFSET) == 0u, "overlay mf3 %u", I);
      CHECK(Out.MfOffset[2][I] == 0, "overlay out mf3 %u", I);
   }
}

/* LAST 选中、BWDREF 不入选，ALTREF2 与 ALTREF 都在本帧之后：三组依次是 LAST、
 * ALTREF2、ALTREF。BWDREF 的 order hint 在本帧之前，因此不参选。 */
static void
test_mfmv_altref_groups (void)
{
   static const uint32_t Hint[7] = { 90u, 60u, 70u, 110u, 80u, 120u, 130u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "altref groups derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "altref groups ok");

   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 6u && Out.MfKind[2] == 7u,
         "altref groups kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 1u, "altref groups use");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 0u &&
         REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 5u &&
         REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 6u,
         "altref groups reg kinds");
}

/* 参考不能当投影源：帧内参考、mi 尺寸不同、表面缺失、槽号越界、纹理号 0xFF
 * 各一例；SWITCH 按帧间处理。 */
static void
test_mfmv_reject_refs (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   /* LAST 是帧内帧：不入选，但计数照减，第二、三组是 BWDREF 与 ALTREF2。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[20].FrameType = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "intra ref derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "intra ref ok");
   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 0u,
         "intra ref kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);

   /* BWDREF 的 mi 尺寸与本帧不同：跳过它，LAST、ALTREF2 入选；ALTREF 不在本帧
    * 之后，LAST2 作为第三组入选。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[24].MiCols = 176u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "mi derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "mi ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 6u && Out.MfKind[2] == 2u,
         "mi kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);

   /* LAST 的槽号越界（8）：LAST 不可用，BWDREF、ALTREF2、LAST2 入选。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.frame_refs[0].Index = 8u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "slot derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "slot ok");
   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 2u,
         "slot kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);

   /* 槽 0 的纹理号是 0xFF：LAST 不可用，结果与槽号越界相同。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.RefFrameMapTextureIndex[0] = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "texture derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "texture ok");
   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 2u,
         "texture kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);

   /* 当前帧是 SWITCH（3）：按帧间处理，三组正常选 LAST、BWDREF、ALTREF2。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_SWITCH;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "switch derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "switch ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 5u && Out.MfKind[2] == 6u,
         "switch kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 1u, "switch use");

   /* 只有 LAST 与 GOLDEN 可用：其余五个参考的表面未提交，距离写 0，第二、三组
    * 不选。GOLDEN 保持可用，否则它的 order hint 按 0 比，会把 LAST 当成叠加帧。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[21].Valid = 0u;
   S[22].Valid = 0u;
   S[24].Valid = 0u;
   S[25].Valid = 0u;
   S[26].Valid = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "missing derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "missing ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 0u && Out.MfKind[2] == 0u,
         "missing kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.CurOffset[0] == 10 && Out.CurOffset[1] == 0,
         "missing cur %d %d", Out.CurOffset[0], Out.CurOffset[1]);
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 7u &&
         REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 7u, "missing reg kinds");

   /* GOLDEN 也不可用：它的 order hint 按 0 比，而 LAST 记下的 ALTREF 的 order
    * hint 也是 0，LAST 被当成叠加帧跳过，三组都不选。 */
   S[23].Valid = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "golden missing derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "golden missing ok");
   CHECK(Out.MfKind[0] == 0u && Out.MfKind[1] == 0u && Out.MfKind[2] == 0u,
         "golden missing kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 0u && Out.UseTemporal[1] == 0u,
         "golden missing use");

   /* 帧内帧：三组都不选，类型写 7、开关全 0，距离也全 0。 */
   make_mfmv_pp(&Pp, S);
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "intra frame derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "intra frame ok");
   CHECK(Out.MfKind[0] == 0u && Out.MfKind[1] == 0u && Out.MfKind[2] == 0u,
         "intra frame kinds");
   CHECK(Out.UseTemporal[0] == 0u && Out.UseTemporal[1] == 0u &&
         Out.UseTemporal[2] == 0u, "intra frame use");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 7u &&
         REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 7u &&
         REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 7u, "intra frame reg kinds");
   CHECK(Out.CurOffset[0] == 0 && Out.CurROffset[0] == 0,
         "intra frame cur");
}

/* 开关与距离的两端：use_ref_frame_mvs 为 0、order hint 关闭、距离超过 ±31。 */
static void
test_mfmv_switch (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   /* use_ref_frame_mvs 为 0：三组开关全 0，参考类型照写，偏移全 0。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.coding.use_ref_frame_mvs = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "off derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "off ok");
   CHECK(Out.UseTemporal[0] == 0u && Out.UseTemporal[1] == 0u &&
         Out.UseTemporal[2] == 0u, "off use");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 5u && Out.MfKind[2] == 6u,
         "off kinds");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(Out.MfOffset[0][I] == 0 && Out.MfOffset[1][I] == 0 &&
            Out.MfOffset[2][I] == 0, "off offsets %u", I);
      CHECK(REGVAL_AT(Set, MF1REG(I), MF1_OFFSET) == 0u, "off reg mf1 %u", I);
   }

   /* order hint 关闭：距离全 0，BWDREF 等不算在本帧之后，LAST 与 LAST2 入选
    * （计数在 LAST 之后还剩 1，即 2 − 1），两组的距离都是 0，开关都为 1。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.order_hint_bits = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "bits0 derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "bits0 ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 2u && Out.MfKind[2] == 0u,
         "bits0 kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 0u, "bits0 use");
   CHECK(Out.CurOffset[0] == 0 && Out.CurROffset[0] == 0, "bits0 cur");

   /* LAST 的当前距离是 +40，超过 ±31：第一组开关为 0，类型仍写 0。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[20].OrderHint = 60u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "far derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "far ok");
   CHECK(Out.CurOffset[0] == 40, "far cur %d", Out.CurOffset[0]);
   CHECK(Out.UseTemporal[0] == 0u, "far use0");
   CHECK(Out.MfKind[0] == 1u, "far kind0");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 0u, "far reg kind0");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      CHECK(REGVAL_AT(Set, MF1REG(I), MF1_OFFSET) == 0u, "far mf1 %u", I);
}

/* 空指针、可省的出参、返回原因码时清 0，以及原因码的短名。 */
static void
test_mfmv_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   VCODEC_LAYOUT_ERROR E;

   make_mfmv_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "mfmv reason derive");

   CHECK(vcodec_av1_mfmv_params(NULL, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "mfmv null pp field %s", E.Field);
   CHECK(vcodec_av1_mfmv_params(&Pp, NULL, S, &Set, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null frame");
   CHECK(strcmp(E.Field, "frame") == 0, "mfmv null frame field %s", E.Field);
   CHECK(vcodec_av1_mfmv_params(&Pp, &F, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null surfaces");
   CHECK(strcmp(E.Field, "surfaces") == 0, "mfmv null surfaces field %s",
         E.Field);
   CHECK(vcodec_av1_mfmv_params(&Pp, &F, S, NULL, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null set");
   CHECK(strcmp(E.Field, "set") == 0, "mfmv null set field %s", E.Field);

   CHECK(run_mfmv(&Pp, &F, S, &Set, NULL, NULL) == VCODEC_AV1_MFMV_OK,
         "mfmv null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_mfmv_params(NULL, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv out cleared");
   CHECK(Out.MfKind[0] == 0u && Out.CurOffset[6] == 0, "mfmv out cleared fields");

   CHECK(strcmp(vcodec_av1_mfmv_reason_name(VCODEC_AV1_MFMV_OK), "OK") == 0,
         "mfmv reason name ok");
   CHECK(strcmp(vcodec_av1_mfmv_reason_name(VCODEC_AV1_MFMV_REJ_POINTER),
                "POINTER") == 0, "mfmv reason name pointer");
   CHECK(strcmp(vcodec_av1_mfmv_reason_name(99u), "?") == 0,
         "mfmv reason name unknown");
}

int
main (void)
{
   test_state_relative_dist();
   test_state_sign_bias();
   test_state_sign_bias_wrap();
   test_state_skip_mode();
   test_state_coded_lossless();
   test_state_seg_ids();
   test_state_commit();
   test_state_unspecified();
   test_state_reason();
   test_refs_basic();
   test_refs_missing();
   test_refs_intrabc();
   test_refs_superres();
   test_refs_unspecified();
   test_refs_texture_count();
   test_refs_reason();
   test_refs_intra();
   test_refs_scale_limit();
   test_mfmv_basic();
   test_mfmv_overlay();
   test_mfmv_altref_groups();
   test_mfmv_reject_refs();
   test_mfmv_switch();
   test_mfmv_reason();

   if (failures) {
      printf("vcodec_av1_state: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1_state: all passed\n");
   return 0;
}
