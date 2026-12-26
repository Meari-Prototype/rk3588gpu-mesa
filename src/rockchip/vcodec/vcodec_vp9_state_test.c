/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VP9 跨帧状态（vcodec_vp9_state.c）的主机单测（rkvcodec_vp9_state）。
 * 本程序单独链接、单独计数，failures 与 CHECK 与 vcodec_vp9_test.c 的写法相同。
 * 寄存器定义、布局、概率表、上下文块与差分表的用例在 vcodec_vp9_test.c，
 * 写表入口的用例在 vcodec_vp9_build_test.c。
 * 文档：VID-REG-VP9
 */

#include <stdio.h>
#include <string.h>

#include "vdpu381_vp9_regs.h"
#include "vcodec_vp9.h"
#include "vcodec_wtab.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* ---- 跨帧状态（vcodec_vp9_state.c）---- */

/* VP9 跨帧状态的取值按 SDK 结构逐字段给（开发板实测见后文的码流用例）；
 * 无效表面用两种写法各输入一遍（Index7Bits 127 即 bPicEntry 0x7F，与
 * bPicEntry 0xFF）。 */

/* 一帧帧间显示帧的底稿：320×240，当前表面 3，参考全部无效。 */
static void
pic_default (DXVA_PicParams_VP9 *P)
{
   memset(P, 0, sizeof(*P));
   P->width = 320u;
   P->height = 240u;
   P->frame_type = 1u;
   P->show_frame = 1u;
   P->CurrPic.bPicEntry = 3u;
   memset(P->ref_frame_map, 0xFF, sizeof(P->ref_frame_map));
   memset(P->frame_refs, 0xFF, sizeof(P->frame_refs));
}

static void
state_ok (uint32_t Code)
{
   CHECK(Code == VCODEC_VP9_STATE_OK, "state call returned %u (%s)", Code,
         vcodec_vp9_state_reason_name(Code));
}

/* 底稿状态：四个上下文全有效、帧号各不相同、帧号计数 100、段图标志 1、
 * 上一帧 320×240 且显示。 */
static void
state_busy (VCODEC_VP9_STATE *S)
{
   state_ok(vcodec_vp9_state_init(S));
   S->CtxValid[0] = 1u;
   S->CtxValid[1] = 1u;
   S->CtxValid[2] = 1u;
   S->CtxValid[3] = 1u;
   S->CtxFrameNum[0] = 10u;
   S->CtxFrameNum[1] = 20u;
   S->CtxFrameNum[2] = 30u;
   S->CtxFrameNum[3] = 40u;
   S->FrameNum = 100u;
   S->LastWidth = 320u;
   S->LastHeight = 240u;
   S->LastShowFrame = 1u;
}

static void
test_state_init (void)
{
   VCODEC_VP9_STATE S;
   unsigned i;
   static const int8_t RefInit[4] = { 1, 0, -1, -1 };
   static const int8_t ModeInit[2] = { 0, 0 };

   CHECK(vcodec_vp9_state_init(NULL) == VCODEC_VP9_STATE_REJ_POINTER,
         "init(NULL) = %u", vcodec_vp9_state_init(NULL));

   memset(&S, 0xA5u, sizeof(S));
   state_ok(vcodec_vp9_state_init(&S));

   CHECK(S.SegIdFlip == 1u, "seg flip init %u", S.SegIdFlip);
   CHECK(S.PrevColmvAddr == 0u && S.LastColmvAddr == 0u,
         "colmv init %llu/%llu", (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);
   CHECK(S.FrameNum == 0u, "frame num init %u", S.FrameNum);
   CHECK(S.ColFrameNum == 0u && S.SegIdFrameNum == 0u,
         "col/segid init %u %u", S.ColFrameNum, S.SegIdFrameNum);
   for (i = 0u; i < 4u; i++)
      CHECK(S.CtxValid[i] == 0u, "ctx %u valid init %u", i, S.CtxValid[i]);
   for (i = 0u; i < 4u; i++)
      CHECK(S.CtxFrameNum[i] == 0u, "ctx %u frame num init %u", i,
            S.CtxFrameNum[i]);
   for (i = 0u; i < 128u; i++)
      CHECK(S.SurfaceFrameNum[i] == 0u, "surface %u frame num init %u", i,
            S.SurfaceFrameNum[i]);
   CHECK(memcmp(S.LastRefDeltas, RefInit, 4u) == 0,
         "ref deltas init = %d %d %d %d", S.LastRefDeltas[0],
         S.LastRefDeltas[1], S.LastRefDeltas[2], S.LastRefDeltas[3]);
   CHECK(memcmp(S.LastModeDeltas, ModeInit, 2u) == 0, "mode deltas init");
   CHECK(S.LastShowFrame == 0u && S.LastIntraOnly == 0u &&
            S.LastKey == 0u && S.LastSegEnabled == 0u,
         "last flags init %u %u %u %u", S.LastShowFrame, S.LastIntraOnly,
         S.LastKey, S.LastSegEnabled);
}

/*
 * 上下文复位全组合：关键帧、容错帧、intra_only 帧、
 * 普通帧间帧 × reset_frame_context 0～3。复位语义按规范（libvpx 的
 * setup_past_independence，MPP 解析器同式）：复位只发生在帧内帧与容错帧
 * 上；关键帧与容错帧四个全无效；intra_only 帧为 2 时只复位帧头给出的
 * frame_context_idx 那一个，为 0、1 不动；帧间帧任何 reset 值都不复位。
 * 帧内帧与容错帧一律用第 0 个上下文。
 */
static void
test_state_ctx_reset (void)
{
   static const struct {
      const char *Name;
      uint32_t KeyFrame;
      uint32_t IntraOnly;
      uint32_t Er;
   } Kinds[] = {
      { "key", 1u, 0u, 0u },
      { "error-resilient", 0u, 0u, 1u },
      { "intra-only", 0u, 1u, 0u },
      { "inter", 0u, 0u, 0u },
   };
   unsigned Kind, Reset;

   for (Kind = 0u; Kind < 4u; Kind++) {
      for (Reset = 0u; Reset < 4u; Reset++) {
         VCODEC_VP9_STATE S;
         VCODEC_VP9_FRAME F;
         DXVA_PicParams_VP9 P;
         uint32_t Ctx = (Kind == 3u) ? 2u : 0u;
         uint32_t ResetAll = (Kind == 0u || Kind == 1u ||
                              (Kind == 2u && Reset == 3u)) ? 1u : 0u;
         uint32_t ResetOne = (Kind == 2u && Reset == 2u) ? 1u : 0u;
         uint32_t Before[4];
         uint32_t ExpCtxValid, ExpRdIdx, ExpProbNum;
         unsigned i;

         state_busy(&S);
         pic_default(&P);
         /* frame_type 为 0 是关键帧、1 是帧间帧（SDK 的位定义）。 */
         P.frame_type = (Kinds[Kind].KeyFrame != 0u) ? 0u : 1u;
         P.intra_only = Kinds[Kind].IntraOnly;
         P.error_resilient_mode = Kinds[Kind].Er;
         P.reset_frame_context = Reset;
         P.frame_context_idx = 2u;
         P.refresh_frame_context = 1u;
         state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));

         /* 复位后的本地有效位（读侧用），提交后有效位再加 refresh。 */
         memcpy(Before, S.CtxValid, sizeof(Before));
         if (ResetAll != 0u) {
            Before[0] = 0u;
            Before[1] = 0u;
            Before[2] = 0u;
            Before[3] = 0u;
         } else if (ResetOne != 0u) {
            Before[2] = 0u;
         }

         /* 所有 intraFlag 帧（关键帧与 intra_only）恒从缺省概率表解码，哪怕
          * 上下文槽仍有效；帧间帧才按槽有效位读该上下文。 */
         ExpCtxValid = (Kind == 2u) ? 0u : Before[Ctx];
         ExpRdIdx = (ExpCtxValid != 0u) ? Ctx + 1u : 0u;
         ExpProbNum = (ExpCtxValid != 0u) ? S.CtxFrameNum[Ctx] : 0u;
         for (i = 0u; i < 4u; i++) {
            uint32_t Exp = Before[i];

            /* 无效的当前上下文按 refresh 置回有效；容错帧 refresh 强制
             * 0，保持无效。 */
            if (i == Ctx && Exp == 0u && Kind != 1u)
               Exp = 1u;
            CHECK(F.CtxValidNext[i] == Exp,
                  "%s reset %u: ctx %u valid next %u expected %u",
                  Kinds[Kind].Name, Reset, i, F.CtxValidNext[i], Exp);
         }
         CHECK(F.Ctx == Ctx, "%s reset %u: ctx %u expected %u",
               Kinds[Kind].Name, Reset, F.Ctx, Ctx);
         CHECK(F.CtxValid == ExpCtxValid, "%s reset %u: ctx valid %u exp %u",
               Kinds[Kind].Name, Reset, F.CtxValid, ExpCtxValid);
         CHECK(F.RdProbIdx == ExpRdIdx, "%s reset %u: rd idx %u exp %u",
               Kinds[Kind].Name, Reset, F.RdProbIdx, ExpRdIdx);
         CHECK(F.ProbFrameNum == ExpProbNum,
               "%s reset %u: prob frame num %u exp %u", Kinds[Kind].Name,
               Reset, F.ProbFrameNum, ExpProbNum);
         CHECK(F.WrProbIdx == Ctx + 1u, "%s reset %u: wr idx %u",
               Kinds[Kind].Name, Reset, F.WrProbIdx);
         /* 容错帧强制 refresh = 0，写回使能为 0；其余帧照主机的 refresh。 */
         CHECK(F.ProbSaveEn == (Kind == 1u ? 0u : 1u),
               "%s reset %u: save en %u", Kinds[Kind].Name, Reset,
               F.ProbSaveEn);
      }
   }

   /* intra_only 帧 reset 0、1 不复位且读第 0 个上下文：
    * 第 0 个上下文无效时读缺省表，refresh = 0 时保持无效。 */
   {
      VCODEC_VP9_STATE S;
      VCODEC_VP9_FRAME F;
      DXVA_PicParams_VP9 P;

      state_busy(&S);
      S.CtxValid[0] = 0u;
      pic_default(&P);
      P.intra_only = 1u;
      P.reset_frame_context = 0u;
      P.frame_context_idx = 2u;
      P.refresh_frame_context = 0u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.Ctx == 0u && F.CtxValid == 0u && F.RdProbIdx == 0u,
            "intra reset0 invalid ctx0: ctx %u valid %u rd %u", F.Ctx,
            F.CtxValid, F.RdProbIdx);
      CHECK(F.ProbFrameNum == 0u, "intra reset0 prob frame num %u",
            F.ProbFrameNum);
      CHECK(F.CtxValidNext[0] == 0u && F.CtxValidNext[2] == 1u,
            "intra reset0: next0 %u next2 %u", F.CtxValidNext[0],
            F.CtxValidNext[2]);
   }

   /* inter -> intra_only(reset_ctx=0, refresh=0) -> inter：intra_only 帧恒读缺省
    * 概率表（RdProbIdx=0、ProbFrameNum=0），不写回时槽 0 的有效位与帧号保留，
    * 后续帧间帧读回原上下文（帧号为帧间帧写回的那一帧，而非 intra_only 帧）。 */
   {
      VCODEC_VP9_STATE S;
      VCODEC_VP9_FRAME F;
      DXVA_PicParams_VP9 P;
      uint32_t SavedNum;

      state_busy(&S);
      pic_default(&P);
      P.frame_context_idx = 0u;
      P.refresh_frame_context = 1u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u,
            "inter before intra: valid %u rd %u", F.CtxValid, F.RdProbIdx);
      vcodec_vp9_state_commit(&P, NULL, &S, &F);
      SavedNum = S.CtxFrameNum[0];
      CHECK(S.CtxValid[0] == 1u && SavedNum == F.FrameNum,
            "inter commit: valid %u num %u (frame %u)", S.CtxValid[0],
            SavedNum, F.FrameNum);

      pic_default(&P);
      P.intra_only = 1u;
      P.reset_frame_context = 0u;
      P.refresh_frame_context = 0u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 0u && F.RdProbIdx == 0u && F.ProbFrameNum == 0u,
            "intra_only(reset0, refresh0) must read default: valid %u rd %u "
            "num %u", F.CtxValid, F.RdProbIdx, F.ProbFrameNum);
      CHECK(F.CtxValidNext[0] == 1u && F.CtxFrameNumNext[0] == SavedNum,
            "intra_only(reset0, refresh0) must keep ctx0: valid %u num %u "
            "(want 1, %u)", F.CtxValidNext[0], F.CtxFrameNumNext[0],
            SavedNum);
      vcodec_vp9_state_commit(&P, NULL, &S, &F);
      CHECK(S.CtxValid[0] == 1u && S.CtxFrameNum[0] == SavedNum,
            "after intra_only commit: valid %u num %u (want 1, %u)",
            S.CtxValid[0], S.CtxFrameNum[0], SavedNum);

      pic_default(&P);
      P.frame_context_idx = 0u;
      P.refresh_frame_context = 0u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u &&
               F.ProbFrameNum == SavedNum,
            "inter after intra_only must reuse ctx0: valid %u rd %u num %u "
            "(want 1, 1, %u)", F.CtxValid, F.RdProbIdx, F.ProbFrameNum,
            SavedNum);
   }
}

/* 容错帧的强制（第 8 行）：refresh_frame_context 与
 * frame_parallel_decoding_mode 由库强制为 0 与 1，主机给 1 也一样。 */
static void
test_state_er_forced (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;

   state_busy(&S);
   S.CtxValid[0] = 0u;
   pic_default(&P);
   P.error_resilient_mode = 1u;
   P.refresh_frame_context = 1u;
   P.frame_parallel_decoding_mode = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.Ctx == 0u, "er ctx %u", F.Ctx);
   CHECK(F.ProbSaveEn == 0u, "er save en %u", F.ProbSaveEn);
   CHECK(F.RefreshEn == 0u, "er refresh en %u", F.RefreshEn);
   CHECK(F.CtxValidNext[0] == 0u, "er ctx0 stays invalid: %u",
         F.CtxValidNext[0]);

   /* 非容错帧的两位照主机给的值。 */
   pic_default(&P);
   P.refresh_frame_context = 0u;
   P.frame_parallel_decoding_mode = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ProbSaveEn == 0u && F.RefreshEn == 0u,
         "parallel frame: save %u refresh %u", F.ProbSaveEn, F.RefreshEn);
   pic_default(&P);
   P.refresh_frame_context = 1u;
   P.frame_parallel_decoding_mode = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ProbSaveEn == 1u && F.RefreshEn == 1u,
         "serial frame: save %u refresh %u", F.ProbSaveEn, F.RefreshEn);
}

/* 普通帧间帧的上下文选择：frame_context_idx 0～3 逐个用，有效时读该上下
 * 文，无效时读缺省表并置有效位、记帧号。 */
static void
test_state_ctx_select (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   unsigned Ctx;

   for (Ctx = 0u; Ctx < 4u; Ctx++) {
      state_busy(&S);
      S.CtxValid[Ctx] = 0u;
      pic_default(&P);
      P.frame_context_idx = Ctx;
      P.refresh_frame_context = 1u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.Ctx == Ctx, "invalid ctx %u: got %u", Ctx, F.Ctx);
      CHECK(F.CtxValid == 0u && F.RdProbIdx == 0u && F.ProbFrameNum == 0u,
            "invalid ctx %u reads default: valid %u rd %u num %u", Ctx,
            F.CtxValid, F.RdProbIdx, F.ProbFrameNum);
      CHECK(F.CtxValidNext[Ctx] == 1u, "invalid ctx %u set by refresh: %u",
            Ctx, F.CtxValidNext[Ctx]);
      CHECK(F.WrProbIdx == Ctx + 1u, "invalid ctx %u wr idx %u", Ctx,
            F.WrProbIdx);
   }
   for (Ctx = 0u; Ctx < 4u; Ctx++) {
      state_busy(&S);
      pic_default(&P);
      P.frame_context_idx = Ctx;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 1u && F.RdProbIdx == Ctx + 1u,
            "valid ctx %u: valid %u rd %u", Ctx, F.CtxValid, F.RdProbIdx);
      CHECK(F.ProbFrameNum == S.CtxFrameNum[Ctx],
            "valid ctx %u prob frame num %u exp %u", Ctx, F.ProbFrameNum,
            S.CtxFrameNum[Ctx]);
   }
}

/* 段图轮换四条件逐一：enabled 且 update_map、尺寸变化、
 * 帧内帧、容错帧。基准是不满足任何条件的帧间帧。 */
static void
test_state_seg_rotate (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;

   /* 基准：轮换标志 1，MPP 的 reg168 用第 0 块、reg169 用第 1 块。 */
   state_busy(&S);
   S.SegIdFrameNum = 88u;
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegUpdate == 0u && F.SegRotate == 0u,
         "baseline rotates: update %u", F.SegUpdate);
   CHECK(F.SegIdFrameNum == 88u, "baseline segid num %u", F.SegIdFrameNum);
   CHECK(F.SegBlockLast == 0u && F.SegBlockCur == 1u,
         "baseline blocks %u %u", F.SegBlockLast, F.SegBlockCur);

   /* enabled 且 update_map：缺 update_map 不轮换，两者都 1 才轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.stVP9Segments.enabled = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 0u, "enabled without update_map rotates");
   P.stVP9Segments.update_map = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u && F.SegUpdate == 1u,
         "enabled+update_map: rotate %u update %u", F.SegRotate, F.SegUpdate);
   CHECK(F.SegIdFrameNum == 0u, "rotation segid num %u", F.SegIdFrameNum);
   CHECK(F.SegBlockLast == 0u && F.SegBlockCur == 1u,
         "rotation blocks use pre-flip flag: %u %u", F.SegBlockLast,
         F.SegBlockCur);

   /* 尺寸变化：宽或高不同即轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.height = 241u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "height change rotates");
   CHECK(F.SizeEq == 0u, "height change size eq %u", F.SizeEq);
   state_busy(&S);
   pic_default(&P);
   P.width = 321u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "width change rotates");

   /* 帧内帧（关键帧或 intra_only）轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "key frame rotates");
   state_busy(&S);
   pic_default(&P);
   P.intra_only = 1u;
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "intra_only frame rotates");

   /* 容错帧轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.error_resilient_mode = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "error resilient rotates");

   /* 轮换提交后标志翻转，下一帧按翻转后的标志选块；段图帧号记轮换帧。 */
   state_busy(&S);
   S.FrameNum = 40u;
   pic_default(&P);
   P.stVP9Segments.enabled = 1u;
   P.stVP9Segments.update_map = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.SegIdFlip == 0u && S.SegIdFrameNum == 41u,
         "after rotation: flip %u segid num %u", S.SegIdFlip, S.SegIdFrameNum);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 0u, "frame after rotation rotates again");
   CHECK(F.SegBlockLast == 1u && F.SegBlockCur == 0u,
         "blocks after rotation %u %u", F.SegBlockLast, F.SegBlockCur);
   CHECK(F.SegIdFrameNum == 41u, "segid num after rotation %u",
         F.SegIdFrameNum);
}

/* 帧号计数 1～0xffff 循环与四个帧号寄存器的取值（第 26 行）。 */
static void
test_state_frame_num (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.FrameNum == 1u, "first frame num %u", F.FrameNum);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.FrameNum == 1u, "committed frame num %u", S.FrameNum);
   CHECK(S.SurfaceFrameNum[3] == 1u, "surface 3 frame num %u",
         S.SurfaceFrameNum[3]);

   /* 帧号循环：0xffff 之后回到 1。 */
   S.FrameNum = 0xffffu;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.FrameNum == 1u, "wrapped frame num %u", F.FrameNum);

   /* col 帧号（reg098）：还没有显示帧时取当前帧号，有显示帧后锁存。 */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ColFrameNum == F.FrameNum, "no show frame: col num %u vs %u",
         F.ColFrameNum, F.FrameNum);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.ColFrameNum == 0u, "hidden frame latched col num %u",
         S.ColFrameNum);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ColFrameNum == F.FrameNum, "after hidden: col num %u vs %u",
         F.ColFrameNum, F.FrameNum);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.ColFrameNum == 2u, "show frame latched col num %u", S.ColFrameNum);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ColFrameNum == 2u, "latched col num %u", F.ColFrameNum);

   /* 参考帧号（reg095～097）：取参考表面最近一次解码的帧号。 */
   Surfs[5].ColmvAddress = 0x5000u;
   pic_default(&P);
   P.CurrPic.bPicEntry = 5u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.SurfaceFrameNum[5] == 3u, "surface 5 frame num %u",
         S.SurfaceFrameNum[5]);
   pic_default(&P);
   P.frame_refs[0].bPicEntry = 5u;
   P.ref_frame_map[2].bPicEntry = 5u;
   P.ref_frame_coded_width[2] = 640u;
   P.ref_frame_coded_height[2] = 480u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.RefFrameNum[0] == 3u, "ref 0 frame num %u", F.RefFrameNum[0]);

   /* 无效 CurrPic（Index7Bits 127，bPicEntry 0xFF 同义）的提交：帧间显示帧
    * 本应换置 colmv，但帧号正常前进，表面帧号不记、上一帧 colmv 不换置。 */
   S.SurfaceFrameNum[127] = 0x5A5Au;
   Surfs[127].ColmvAddress = 0xBAD00000ull;
   P.CurrPic.bPicEntry = 0xFFu;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(F.ColmvSwap == 1u && S.FrameNum == 4u &&
            S.SurfaceFrameNum[127] == 0x5A5Au &&
            S.PrevColmvAddr == 0x5000u,
         "invalid curr pic commit: swap %u num %u surf num %u colmv %llu",
         F.ColmvSwap, S.FrameNum, S.SurfaceFrameNum[127],
         (unsigned long long)S.PrevColmvAddr);
}

/* 参考与缩放（第 18、19、28 行）：无效参考的两种写法、找不到槽、同一表面
 * 占多槽、缩放恰在边界与越界。 */
static void
test_state_refs (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_LAYOUT_ERROR Err;

   /* 三个参考全部无效：缺失位图 7，填当前帧尺寸，缩放恰为 1。 */
   state_busy(&S);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.MissingMask == 7u, "all invalid: mask %u", F.MissingMask);
   for (unsigned Ref = 0u; Ref < 3u; Ref++) {
      CHECK(F.RefWidth[Ref] == 320u && F.RefHeight[Ref] == 240u,
            "all invalid ref %u dims %ux%u", Ref, F.RefWidth[Ref],
            F.RefHeight[Ref]);
      CHECK(F.ScaleHor[Ref] == (1u << 14) && F.ScaleVer[Ref] == (1u << 14),
            "all invalid ref %u scale %u %u", Ref, F.ScaleHor[Ref],
            F.ScaleVer[Ref]);
      CHECK(F.RefFrameNum[Ref] == 0u, "all invalid ref %u num %u", Ref,
            F.RefFrameNum[Ref]);
   }

   /* bPicEntry 0x7F（Index7Bits 127、AssociatedFlag 0）同样无效。 */
   state_busy(&S);
   pic_default(&P);
   P.frame_refs[0].bPicEntry = 0x7Fu;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK((F.MissingMask & 1u) == 1u, "bPicEntry 0x7F counts as invalid: %u",
         F.MissingMask);

   /* 有效参考：表面号找槽取编码宽高；同一表面占两槽取任一。缺失帧号取
    * 该表面最近一次解码的帧号。 */
   state_busy(&S);
   S.SurfaceFrameNum[5] = 77u;
   pic_default(&P);
   P.frame_refs[0].bPicEntry = 5u;
   P.ref_frame_map[2].bPicEntry = 5u;
   P.ref_frame_coded_width[2] = 640u;
   P.ref_frame_coded_height[2] = 480u;
   P.ref_frame_map[4].bPicEntry = 5u;
   P.ref_frame_coded_width[4] = 640u;
   P.ref_frame_coded_height[4] = 480u;
   P.frame_refs[2].bPicEntry = 9u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK((F.MissingMask & 1u) == 0u, "valid ref 0 flagged missing: %u",
         F.MissingMask);
   CHECK(F.RefWidth[0] == 640u && F.RefHeight[0] == 480u,
         "valid ref 0 dims %ux%u", F.RefWidth[0], F.RefHeight[0]);
   CHECK(F.ScaleHor[0] == 32768u && F.ScaleVer[0] == 32768u,
         "valid ref 0 scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);
   CHECK(F.RefFrameNum[0] == 77u, "valid ref 0 frame num %u",
         F.RefFrameNum[0]);
   CHECK((F.MissingMask & 4u) == 4u, "unmapped surface flagged missing: %u",
         F.MissingMask);
   CHECK(F.RefWidth[2] == 320u && F.RefHeight[2] == 240u,
         "unmapped ref dims %ux%u", F.RefWidth[2], F.RefHeight[2]);

   /* 缩放恰在边界与越界（第 19 行）：本帧 1024×256，参考恰 2 倍、恰 1/2、
    * 本帧恰为参考 16 倍都收；超出 2 倍、不足 1/16 拒绝。 */
   state_busy(&S);
   pic_default(&P);
   P.width = 1024u;
   P.height = 256u;
   P.frame_refs[0].bPicEntry = 1u;
   P.ref_frame_map[0].bPicEntry = 1u;
   P.ref_frame_coded_width[0] = 2048u;
   P.ref_frame_coded_height[0] = 512u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(F.ScaleHor[0] == 32768u && F.ScaleVer[0] == 32768u,
         "2x ref scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);
   P.ref_frame_coded_width[0] = 512u;
   P.ref_frame_coded_height[0] = 128u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(F.ScaleHor[0] == 8192u && F.ScaleVer[0] == 8192u,
         "1/2 ref scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);
   P.ref_frame_coded_width[0] = 64u;
   P.ref_frame_coded_height[0] = 16u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(F.ScaleHor[0] == 1024u && F.ScaleVer[0] == 1024u,
         "1/16 ref scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);

   P.ref_frame_coded_width[0] = 2049u;
   P.ref_frame_coded_height[0] = 512u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL && strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 2049u,
         "over 2x width: code %u field %s value %u",
         vcodec_vp9_state_frame(&P, &S, &F, &Err), Err.Field, Err.Value);
   P.ref_frame_coded_width[0] = 63u;
   P.ref_frame_coded_height[0] = 16u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 63u,
         "under 1/16 width rejected: field %s value %u", Err.Field, Err.Value);
   P.ref_frame_coded_width[0] = 2048u;
   P.ref_frame_coded_height[0] = 513u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_height") == 0 &&
            Err.Value == 513u,
         "over 2x height rejected: field %s value %u", Err.Field, Err.Value);
   P.ref_frame_coded_width[0] = 64u;
   P.ref_frame_coded_height[0] = 15u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_height") == 0 &&
            Err.Value == 15u,
         "under 1/16 height rejected: field %s value %u", Err.Field,
         Err.Value);
}

/*
 * 帧内帧的参考：关键帧把分辨率从 1920×1080 降到 640×360（超过 2 倍），宿主
 * 沿用上一帧的 frame_refs（三个参考都指向 1920×1080 的表面 5，FFmpeg 的
 * dxva2_vp9 与 Chromium 都会这样填）。帧内帧正常查槽、取参考宽高与帧号，
 * 不核尺寸界、不算缩放；同一组参考放在帧间帧上按尺寸界拒绝。intra_only
 * 帧与关键帧相同。帧内帧上无效参考仍记进内部的缺失位图（写表层回退地址）。
 */
static void
test_state_intra_refs (void)
{
   VCODEC_VP9_STATE    S;
   VCODEC_VP9_FRAME    F;
   DXVA_PicParams_VP9  P;
   VCODEC_LAYOUT_ERROR Err;
   unsigned            Ref, Kind;

   for (Kind = 0u; Kind < 2u; Kind++) {
      state_busy(&S);
      S.SurfaceFrameNum[5] = 55u;
      pic_default(&P);
      P.width = 640u;
      P.height = 360u;
      if (Kind == 0u) {
         P.frame_type = 0u;
      } else {
         P.intra_only = 1u;
         P.show_frame = 0u;
      }
      P.ref_frame_map[0].bPicEntry = 5u;
      P.ref_frame_coded_width[0] = 1920u;
      P.ref_frame_coded_height[0] = 1080u;
      for (Ref = 0u; Ref < 3u; Ref++)
         P.frame_refs[Ref].bPicEntry = 5u;

      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) == VCODEC_VP9_STATE_OK,
            "intra kind %u downscale: rejected %s field %s value %u", Kind,
            vcodec_vp9_state_reason_name(Err.Code),
            Err.Field != NULL ? Err.Field : "(null)", Err.Value);
      CHECK(F.MissingMask == 0u, "intra kind %u: mask %u", Kind,
            F.MissingMask);
      for (Ref = 0u; Ref < 3u; Ref++) {
         CHECK(F.RefWidth[Ref] == 1920u && F.RefHeight[Ref] == 1080u,
               "intra kind %u ref %u dims %ux%u", Kind, Ref, F.RefWidth[Ref],
               F.RefHeight[Ref]);
         CHECK(F.ScaleHor[Ref] == 0u && F.ScaleVer[Ref] == 0u,
               "intra kind %u ref %u scale %u %u", Kind, Ref,
               F.ScaleHor[Ref], F.ScaleVer[Ref]);
         CHECK(F.RefFrameNum[Ref] == 55u, "intra kind %u ref %u num %u",
               Kind, Ref, F.RefFrameNum[Ref]);
      }
   }

   /* 同一组参考在帧间帧上：1920 超过 640 的 2 倍，拒绝。 */
   state_busy(&S);
   pic_default(&P);
   P.width = 640u;
   P.height = 360u;
   P.ref_frame_map[0].bPicEntry = 5u;
   P.ref_frame_coded_width[0] = 1920u;
   P.ref_frame_coded_height[0] = 1080u;
   for (Ref = 0u; Ref < 3u; Ref++)
      P.frame_refs[Ref].bPicEntry = 5u;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 1920u,
         "inter downscale: field %s value %u",
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);

   /* 关键帧上参考全部无效：内部缺失位图 7，缩放保持写表层回退用的 1<<14。 */
   state_busy(&S);
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.MissingMask == 7u, "key all invalid: internal mask %u",
         F.MissingMask);

   /* 两个指针为空时字段名分别写 in 与 state。 */
   CHECK(vcodec_vp9_state_frame(NULL, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER &&
            Err.Field != NULL && strcmp(Err.Field, "in") == 0,
         "null in: field %s", Err.Field != NULL ? Err.Field : "(null)");
   CHECK(vcodec_vp9_state_frame(&P, NULL, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER &&
            Err.Field != NULL && strcmp(Err.Field, "state") == 0,
         "null state: field %s", Err.Field != NULL ? Err.Field : "(null)");
}

/*
 * 上一帧段使能照 MPP 保持（hal_vp9d_vdpu34x.c 的两步赋值：帧内帧先清 0，
 * 提交时只在标志为 0 时取本帧的 enabled）：关键帧段关 → 帧间帧段开 → 两帧
 * 段关的帧间帧仍读到 1 → 下一个关键帧 reg075 读到 0，提交时取它自己的
 * enabled → 段关的关键帧提交后回到 0。
 */
static void
test_state_seg_sticky (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   static const struct {
      uint8_t Key;
      uint8_t Enabled;
      uint8_t ExpectRegister;   /* 本帧 reg075 位 16 */
      uint8_t ExpectCommitted;  /* 提交后的 LastSegEnabled */
   } Seq[] = {
      { 1u, 0u, 0u, 0u },
      { 0u, 1u, 0u, 1u },
      { 0u, 0u, 1u, 1u },
      { 0u, 0u, 1u, 1u },
      { 1u, 1u, 0u, 1u },
      { 0u, 0u, 1u, 1u },
      { 1u, 0u, 0u, 0u },
      { 0u, 0u, 0u, 0u },
   };
   unsigned i;

   state_ok(vcodec_vp9_state_init(&S));
   for (i = 0u; i < sizeof(Seq) / sizeof(Seq[0]); i++) {
      pic_default(&P);
      P.frame_type = (Seq[i].Key != 0u) ? 0u : 1u;
      P.stVP9Segments.enabled = Seq[i].Enabled;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.SegEnLast == Seq[i].ExpectRegister,
            "seg sticky frame %u: reg075 seg en %u expected %u", i,
            F.SegEnLast, Seq[i].ExpectRegister);
      vcodec_vp9_state_commit(&P, NULL, &S, &F);
      CHECK(S.LastSegEnabled == Seq[i].ExpectCommitted,
            "seg sticky frame %u: committed %u expected %u", i,
            S.LastSegEnabled, Seq[i].ExpectCommitted);
   }
}

/* 上一帧信息与段图、colmv 的跨帧流转（第 20、22、23 行）。 */
static void
test_state_last_info (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));
   Surfs[3].ColmvAddress = 0x12345600ull;
   Surfs[4].ColmvAddress = 0x12345A00ull;

   /* 第一帧（帧间显示）：reg075、reg094 取初值，尺寸相同标志 0，colmv
    * 不换置（上一帧未显示）。 */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.CurrPic.bPicEntry = 3u;
   P.ref_deltas[0] = 1;
   P.ref_deltas[1] = 0;
   P.ref_deltas[2] = -1;
   P.ref_deltas[3] = -1;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ShowLast == 0u && F.IntraOnlyLast == 0u && F.SegEnLast == 0u,
         "first frame last flags %u %u %u", F.ShowLast, F.IntraOnlyLast,
         F.SegEnLast);
   CHECK(F.SizeEq == 0u, "first frame size eq %u", F.SizeEq);
   CHECK(F.RefDeltas28 == 0x0FFFC001u,
         "first frame ref deltas 0x%x", F.RefDeltas28);
   CHECK(F.ModeDeltas14 == 0u, "first frame mode deltas %u", F.ModeDeltas14);
   CHECK(F.PrevColmvAddr == 0u, "first frame prev colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
   CHECK(F.ColmvSwap == 0u, "first frame colmv swap %u", F.ColmvSwap);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastShowFrame == 1u && S.LastWidth == 320u && S.LastHeight == 240u,
         "committed last info %u %u %u", S.LastShowFrame, S.LastWidth,
         S.LastHeight);
   CHECK(S.PrevColmvAddr == 0x12345600ull,
         "first frame initializes prev colmv to the current surface: %llu",
         (unsigned long long)S.PrevColmvAddr);

   /* 第二帧：上一帧显示且尺寸相同；寄存器仍取第一帧的 delta，参考 colmv
    * 仍取第一帧；当前帧的地址只记为最近输出，供下一帧使用。 */
   pic_default(&P);
   P.CurrPic.bPicEntry = 4u;
   P.ref_deltas[0] = -3;
   P.ref_deltas[1] = -2;
   P.ref_deltas[2] = 1;
   P.ref_deltas[3] = 0;
   P.mode_deltas[0] = -1;
   P.mode_deltas[1] = 5;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ShowLast == 1u && F.SizeEq == 1u, "second frame %u %u", F.ShowLast,
         F.SizeEq);
   CHECK(F.RefDeltas28 == 0x0FFFC001u, "second frame ref deltas 0x%x",
         F.RefDeltas28);
   CHECK(F.ModeDeltas14 == 0u, "second frame mode deltas 0x%x",
         F.ModeDeltas14);
   CHECK(F.ColmvSwap == 1u, "second frame colmv swap %u", F.ColmvSwap);
   CHECK(F.PrevColmvAddr == 0x12345600ull,
         "second frame reads the first frame colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x12345600ull,
         "second frame keeps the first frame as its colmv reference: %llu",
         (unsigned long long)S.PrevColmvAddr);
   CHECK(S.LastColmvAddr == 0x12345A00ull,
         "second frame records its own colmv for the next frame: %llu",
         (unsigned long long)S.LastColmvAddr);
   CHECK(S.LastRefDeltas[0] == -3 && S.LastRefDeltas[1] == -2 &&
            S.LastRefDeltas[2] == 1 && S.LastRefDeltas[3] == 0,
         "committed ref deltas %d %d %d %d", S.LastRefDeltas[0],
         S.LastRefDeltas[1], S.LastRefDeltas[2], S.LastRefDeltas[3]);
   CHECK(S.LastModeDeltas[0] == -1 && S.LastModeDeltas[1] == 5,
         "committed mode deltas %d %d", S.LastModeDeltas[0],
         S.LastModeDeltas[1]);

   /* 第三帧（帧间）：此时寄存器取第二帧提交的 delta，4 × 7 位与 2 × 7 位
    * 各打包一次（-3 为 0x7D、-2 为 0x7E、-1 为 0x7F）。 */
   pic_default(&P);
   P.CurrPic.bPicEntry = 4u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.RefDeltas28 == 0x00007F7Du, "third frame ref deltas 0x%x",
         F.RefDeltas28);
   CHECK(F.ModeDeltas14 == 0x000002FFu, "third frame mode deltas 0x%x",
         F.ModeDeltas14);
   CHECK(F.PrevColmvAddr == 0x12345A00ull,
         "third frame advances to the second frame colmv: %llu",
         (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);

   /* 第四帧是关键帧：reg094 与 mode_deltas 写 0；reg075 的
    * last_intra_only 按本帧置 1，reg103 的 last_key_frame_flag 仍取上一帧
    * 的值（0），colmv 不换置；提交后上一帧帧内置 1。 */
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.RefDeltas28 == 0u && F.ModeDeltas14 == 0u,
         "intra frame deltas %u %u", F.RefDeltas28, F.ModeDeltas14);
   CHECK(F.IntraOnlyLast == 1u && F.LastIntraOnlyFlag == 0u &&
         F.LastKeyFlag == 0u,
         "intra frame reg075/reg103 flags %u/%u/%u",
         F.IntraOnlyLast, F.LastIntraOnlyFlag, F.LastKeyFlag);
   CHECK(F.ColmvSwap == 0u, "intra frame colmv swap %u", F.ColmvSwap);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastIntraOnly == 1u && S.LastKey == 1u,
         "committed last intra/key %u/%u", S.LastIntraOnly, S.LastKey);
   CHECK(S.PrevColmvAddr == 0x12345A00ull,
         "intra frame keeps prev colmv %llu", (unsigned long long)S.PrevColmvAddr);

   /* 第五帧 intra_only：上一帧是 KEY，reg103 的 last_key_frame_flag 为 1；
    * 上一帧的段 feature 掩码与数据随提交更新并在下一帧输出。 */
   pic_default(&P);
   P.intra_only = 1u;
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 1u, "intra_only last key flag %u",
         F.LastKeyFlag);
   P.stVP9Segments.enabled = 1u;
   P.stVP9Segments.update_map = 1u;
   P.stVP9Segments.abs_delta = 1u;
   P.stVP9Segments.feature_mask[2] = 0x1u;
   P.stVP9Segments.feature_data[2][0] = -40;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastAbsDelta == 0u, "feature abs delta from state %u",
         F.LastAbsDelta);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 0u && S.LastIntraOnly == 1u,
         "committed intra_only last key/intra %u/%u", S.LastKey,
         S.LastIntraOnly);
   CHECK(S.LastSegEnabled == 1u && S.LastAbsDelta == 1u,
         "committed seg %u %u", S.LastSegEnabled, S.LastAbsDelta);
   CHECK(S.LastFeatureMask[2] == 0x1u && S.LastFeatureData[2][0] == -40,
         "committed feature mask/data %u %d", S.LastFeatureMask[2],
         S.LastFeatureData[2][0]);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegEnLast == 1u, "seg en last %u", F.SegEnLast);
   CHECK(F.LastFeatureMask[2] == 0x1u && F.LastFeatureData[2][0] == -40,
         "frame feature mask/data %u %d", F.LastFeatureMask[2],
         F.LastFeatureData[2][0]);
   CHECK(F.LastAbsDelta == 1u, "frame abs delta %u", F.LastAbsDelta);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);

   /* 段已启用后的关键帧：MPP 的 hal_vp9d_vdpu34x.c 在写 reg075 前把
    * segmentation_enable_lstframe 清 0、last_intra_only 置 1；reg103 仍取
    * 上一帧（这里的帧间帧）状态。 */
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegEnLast == 0u && F.IntraOnlyLast == 1u &&
         F.LastIntraOnlyFlag == 0u && F.LastKeyFlag == 0u,
         "key after segmentation: reg075 seg/intra %u/%u reg103 key %u/%u",
         F.SegEnLast, F.IntraOnlyLast, F.LastIntraOnlyFlag, F.LastKeyFlag);
}

/* reg103 bit30（LastKeyFlag）与 reg075 bit18（IntraOnlyLast）的区分：
 *   ① KEY（frame_type=0）-> inter：LastKeyFlag=1，IntraOnlyLast=1；
 *   ② intra_only（frame_type=1, intra_only=1）-> inter：LastKeyFlag=0，
 *      IntraOnlyLast=1；
 *   ③ inter -> inter：两者都是 0。 */
static void
test_state_last_key_vs_intra_only (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));

   /* ① KEY -> inter */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 1u && S.LastIntraOnly == 1u,
         "last key->inter state key/intra %u/%u", S.LastKey, S.LastIntraOnly);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 1u && F.IntraOnlyLast == 1u,
         "last key->inter flags key=%u intra=%u", F.LastKeyFlag,
         F.IntraOnlyLast);

   /* ② intra_only -> inter */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.frame_type = 1u;
   P.intra_only = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 0u && S.LastIntraOnly == 1u,
         "last intra_only->inter state key/intra %u/%u", S.LastKey,
         S.LastIntraOnly);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 0u && F.IntraOnlyLast == 1u,
         "last intra_only->inter flags key=%u intra=%u", F.LastKeyFlag,
         F.IntraOnlyLast);

   /* ③ inter -> inter */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 0u && S.LastIntraOnly == 0u,
         "last inter->inter state key/intra %u/%u", S.LastKey,
         S.LastIntraOnly);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 0u && F.IntraOnlyLast == 0u,
         "last inter->inter flags key=%u intra=%u", F.LastKeyFlag,
         F.IntraOnlyLast);
}

/* 关键帧、隐藏帧、显示帧的 colmv 次序：MPP 的 pre_mv_base_addr 只在上一帧
 * 显示时取最近一次输出的地址，隐藏帧自己的地址不能提前变成参考。 */
static void
test_state_colmv_hidden (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));
   Surfs[0].ColmvAddress = 0x1000u;
   Surfs[1].ColmvAddress = 0x2000u;
   Surfs[2].ColmvAddress = 0x3000u;
   state_ok(vcodec_vp9_state_init(&S));

   pic_default(&P);
   P.frame_type = 0u;
   P.CurrPic.bPicEntry = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0u, "first key has no colmv fallback yet");
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x1000u && S.LastColmvAddr == 0x1000u,
         "key initializes colmv state %llu/%llu",
         (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);

   pic_default(&P);
   P.show_frame = 0u;
   P.CurrPic.bPicEntry = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0x1000u && F.ColmvSwap == 1u,
         "hidden frame reads key colmv %llu", (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x1000u && S.LastColmvAddr == 0x2000u,
         "hidden commit keeps reference but records output %llu/%llu",
         (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);

   pic_default(&P);
   P.CurrPic.bPicEntry = 2u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0x1000u && F.ColmvSwap == 0u,
         "frame after hidden still reads key colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x1000u && S.LastColmvAddr == 0x3000u,
         "shown commit records its output %llu/%llu",
         (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);

   pic_default(&P);
   P.CurrPic.bPicEntry = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0x3000u && F.ColmvSwap == 1u,
         "frame after a shown frame advances colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
}

/*
 * 一张帧的帧头取值（用于真实输入的跨帧单测）：帧型、容错、显示、段的三个
 * 开关、宽高与 refresh_frame_flags；三个参考固定取 ref_frame_idx 0、1、2。
 */
typedef struct {
   uint8_t  Key;
   uint8_t  ErrorRes;
   uint8_t  Show;
   uint8_t  Seg;
   uint8_t  UpdateMap;
   uint8_t  Temporal;
   uint16_t Width;
   uint16_t Height;
   uint8_t  Refresh;
} HDR_ROW;

/*
 * libvpx 一致性码流 vp90-2-21-resize_inter_320x180_5_1-2.webm 第 0～10 帧的非
 * 压缩头，按 VP9 规范第 6.2 节逐帧解析该码流（本机
 * ext-src/libvpx-vp9-resize/vp90-2-21-resize_inter_320x180_5_1-2.webm）的
 * 非压缩头所得：全部帧容错，第 0 帧关键帧，第 1～9 帧开段且
 * update_map、temporal_update 都为 1（自适应量化的循环刷新），第 10 帧变到
 * 160×90、关段、refresh 0x03。开发板实测第 0～7 帧通过、第 8 帧起输出不同。
 */
static const HDR_ROW hdr_resize_320x180[11] = {
   { 1u, 1u, 1u, 0u, 0u, 0u, 320u, 180u, 0xFFu },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 0u, 0u, 0u, 160u,  90u, 0x03u },
};

/*
 * libvpx 一致性码流 vp90-2-09-aq2.webm 第 0、1 帧的非压缩头，按 VP9 规范
 * 第 6.2 节逐帧解析该码流（本机 ext-src/libvpx-vp9-full/vp90-2-09-aq2.webm）
 * 的非压缩头所得：第 0 帧关键帧、不容错、开段且 update_map 1；第 1 帧是不容错的隐藏帧间帧，开段且
 * update_map、temporal_update 都为 1，用上一帧段号作预测（这份码流里这样的帧
 * 是第 1、15、29、43、69、81 帧），refresh 0x04。开发板实测 100 帧逐帧通过。
 */
static const HDR_ROW hdr_aq2[2] = {
   { 1u, 0u, 1u, 1u, 1u, 0u, 352u, 240u, 0xFFu },
   { 0u, 0u, 0u, 1u, 1u, 1u, 352u, 240u, 0x04u },
};

/*
 * 按帧头逐帧过 state_frame 与 commit 的模拟：八个参考槽记表面号与编码宽高，
 * 本帧取第一张不被任何槽占用的表面（与探针 vdecprobe 的表面选取相同；
 * 320×180 一段由此得到第 8 帧输出 surface[2]、LAST 为 surface[1]、GOLDEN 与
 * ALTREF 为 surface[0]，与开发板实测的诊断行一致）。
 */
typedef struct {
   VCODEC_VP9_STATE   State;
   VCODEC_VP9_SURFACE Surfs[128];
   uint32_t           SlotSurf[8];
   uint32_t           SlotW[8];
   uint32_t           SlotH[8];
} HDR_SIM;

static void
hdr_sim_init (HDR_SIM *M)
{
   uint32_t i;

   memset(M, 0, sizeof(*M));
   state_ok(vcodec_vp9_state_init(&M->State));
   for (i = 0u; i < 8u; i++)
      M->SlotSurf[i] = 127u;
   for (i = 0u; i < 128u; i++) {
      M->Surfs[i].YAddress = 0x30000000ull + 0x100000ull * i;
      M->Surfs[i].ColmvAddress = 0x30080000ull + 0x100000ull * i;
   }
}

/* 按模拟的槽填一帧的 DXVA（留在 P），不算决策、不提交；返回本帧的表面号。 */
static uint32_t
hdr_sim_pic (const HDR_SIM *M, const HDR_ROW *R, DXVA_PicParams_VP9 *P)
{
   uint32_t Curr, i, j;

   for (Curr = 0u; Curr < 127u; Curr++) {
      for (j = 0u; j < 8u; j++) {
         if (M->SlotSurf[j] == Curr)
            break;
      }
      if (j == 8u)
         break;
   }

   pic_default(P);
   P->width = R->Width;
   P->height = R->Height;
   P->frame_type = (R->Key != 0u) ? 0u : 1u;
   P->show_frame = R->Show;
   P->error_resilient_mode = R->ErrorRes;
   P->CurrPic.bPicEntry = (UCHAR)Curr;
   P->stVP9Segments.enabled = R->Seg;
   P->stVP9Segments.update_map = R->UpdateMap;
   P->stVP9Segments.temporal_update = R->Temporal;
   for (i = 0u; i < 8u; i++) {
      if (M->SlotSurf[i] != 127u) {
         P->ref_frame_map[i].bPicEntry = (UCHAR)M->SlotSurf[i];
         P->ref_frame_coded_width[i] = M->SlotW[i];
         P->ref_frame_coded_height[i] = M->SlotH[i];
      }
   }
   if (R->Key == 0u) {
      for (i = 0u; i < 3u; i++)
         P->frame_refs[i].bPicEntry = (UCHAR)M->SlotSurf[i];
   }
   return Curr;
}

/* 一帧：填 DXVA（留在 P）、算本帧决策（出参 F），之后提交并刷新槽。 */
static void
hdr_sim_frame (HDR_SIM *M, const HDR_ROW *R, DXVA_PicParams_VP9 *P,
               VCODEC_VP9_FRAME *F)
{
   uint32_t Curr, i;

   Curr = hdr_sim_pic(M, R, P);
   state_ok(vcodec_vp9_state_frame(P, &M->State, F, NULL));
   vcodec_vp9_state_commit(P, M->Surfs, &M->State, F);
   for (i = 0u; i < 8u; i++) {
      if (((R->Refresh >> i) & 1u) != 0u) {
         M->SlotSurf[i] = Curr;
         M->SlotW[i] = R->Width;
         M->SlotH[i] = R->Height;
      }
   }
}

/*
 * 与过去独立的帧上 reg168 读全 0 段图区、reg170 指本帧 colmv（真实输入）：
 *   - 320×180 一段的第 0～10 帧全是容错帧，SegLastZero 与 ColmvSelf 都为 1，
 *     段图照旧每帧轮换。第 7、8 帧开段且 update_map、temporal_update 都为 1；
 *     第 8 帧的表面与开发板诊断行相同。
 *   - 同一段第 10 帧：容错且宽高从 320×180 变到 160×90，SegLastZero 为 1，
 *     缩放为 2 倍。
 *   - aq2 第 1 帧：不容错、尺寸不变，reg168 取关键帧写出的那一块（关键帧
 *     的 reg169 块号），reg170 取关键帧的 colmv。
 */
static void
test_state_past_independence (void)
{
   static HDR_SIM M;
   VCODEC_VP9_FRAME F, Key;
   DXVA_PicParams_VP9 P;
   uint32_t i;

   hdr_sim_init(&M);
   for (i = 0u; i < 11u; i++) {
      hdr_sim_frame(&M, &hdr_resize_320x180[i], &P, &F);
      CHECK(F.SegLastZero == 1u, "resize 320x180 frame %u: seg last zero %u",
            i, F.SegLastZero);
      CHECK(F.ColmvSelf == 1u, "resize 320x180 frame %u: colmv self %u", i,
            F.ColmvSelf);
      CHECK(F.SegRotate == 1u, "resize 320x180 frame %u: rotate %u", i,
            F.SegRotate);
      if (i == 8u) {
         CHECK(P.CurrPic.Index7Bits == 2u && P.frame_refs[0].Index7Bits == 1u &&
               P.frame_refs[1].Index7Bits == 0u &&
               P.frame_refs[2].Index7Bits == 0u,
               "resize 320x180 frame 8: curr %u refs %u/%u/%u",
               P.CurrPic.Index7Bits, P.frame_refs[0].Index7Bits,
               P.frame_refs[1].Index7Bits, P.frame_refs[2].Index7Bits);
      }
      if (i == 10u) {
         CHECK(F.SizeEq == 0u && P.width == 160u && P.height == 90u,
               "resize 320x180 frame 10: size eq %u (%ux%u)", F.SizeEq,
               P.width, P.height);
         CHECK(F.ScaleHor[0] == 32768u && F.ScaleVer[0] == 32768u,
               "resize 320x180 frame 10: scale %u/%u", F.ScaleHor[0],
               F.ScaleVer[0]);
      }
   }

   hdr_sim_init(&M);
   hdr_sim_frame(&M, &hdr_aq2[0], &P, &Key);
   CHECK(Key.SegLastZero == 1u && Key.ColmvSelf == 1u,
         "aq2 frame 0 (key): seg last zero %u colmv self %u", Key.SegLastZero,
         Key.ColmvSelf);
   hdr_sim_frame(&M, &hdr_aq2[1], &P, &F);
   CHECK(F.SegLastZero == 0u && F.ColmvSelf == 0u,
         "aq2 frame 1: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   CHECK(F.SegBlockLast == Key.SegBlockCur,
         "aq2 frame 1: reg168 block %u, key frame wrote block %u",
         F.SegBlockLast, Key.SegBlockCur);
   CHECK(F.PrevColmvAddr == M.Surfs[0].ColmvAddress && F.ColmvSwap == 1u,
         "aq2 frame 1: prev colmv 0x%llX swap %u",
         (unsigned long long)F.PrevColmvAddr, F.ColmvSwap);

   /* 设想值：不容错的帧间帧只改宽或高（上一帧 320×240）时读全 0 区，colmv
    * 仍照上一帧；尺寸不变时都不改；intra_only 帧两项都为 1。 */
   state_busy(&M.State);
   pic_default(&P);
   P.width = 321u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 1u && F.ColmvSelf == 0u,
         "width change: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   pic_default(&P);
   P.height = 239u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 1u && F.ColmvSelf == 0u,
         "height change: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 0u && F.ColmvSelf == 0u,
         "same size inter: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   pic_default(&P);
   P.intra_only = 1u;
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 1u && F.ColmvSelf == 1u,
         "intra_only: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
}

/*
 * 同一码流第 11 帧的非压缩头：VP9 规范第 6.2 节解析该码流所得（解析脚本逐帧
 * 打印的第 11 帧）：容错、显示、关段，160×90，refresh 0x01，三个参考取
 * ref_frame_idx 0、1、2，其中槽 0、1 是第 10 帧写的 160×90，槽 2 仍是关键帧
 * 写的 320×180。
 */
static const HDR_ROW hdr_resize_320x180_f11 =
   { 0u, 1u, 1u, 0u, 0u, 0u, 160u, 90u, 0x01u };

/* 八个槽的编码宽高全部改为 W×H（设想值用）。 */
static void
pic_all_slots_dims (DXVA_PicParams_VP9 *P, uint32_t W, uint32_t H)
{
   uint32_t i;

   for (i = 0u; i < 8u; i++) {
      P->ref_frame_coded_width[i] = W;
      P->ref_frame_coded_height[i] = H;
   }
}

/*
 * 参考尺寸按规范第 7.2.5 节"至少一个在界内"与参考位深（第 5.16 节）。
 * 真实输入是 vp90-2-21-resize_inter_320x180_5_1-2 第 0～11 帧的帧头
 * （hdr_resize_320x180 与 hdr_resize_320x180_f11）：第 10 帧本帧 160×90、三个
 * 参考 320×180；第 11 帧 LAST、GOLDEN 160×90，ALTREF 320×180。缩放期望与寄
 * 存器对照台对这份码流的 -scan 读数相同（第 10 帧 reg088～093 全为 0x8000；第
 * 11 帧 reg088～091 为 0x4000、reg092～093 为 0x8000，与 MPP 无差异）。其余
 * 用例在第 11 帧上改槽的宽高、表面号或状态里的位深，标明"设想值"。
 */
static void
test_state_ref_dim_depth (void)
{
   static HDR_SIM M;
   static VCODEC_VP9_STATE Snapshot;
   VCODEC_VP9_FRAME F, Real;
   DXVA_PicParams_VP9 P;
   VCODEC_LAYOUT_ERROR Err;
   uint32_t i, Ref, Outputs[11];

   /* 真实：第 0～10 帧依次提交；第 10 帧接受、没有越界参考、缩放 2 倍。 */
   hdr_sim_init(&M);
   for (i = 0u; i < 11u; i++) {
      hdr_sim_frame(&M, &hdr_resize_320x180[i], &P, &F);
      Outputs[i] = P.CurrPic.Index7Bits;
   }
   CHECK(F.RefDimMask == 0u && F.MissingMask == 0u,
         "real frame 10: ref dim 0x%X missing 0x%X", F.RefDimMask,
         F.MissingMask);
   for (Ref = 0u; Ref < 3u; Ref++)
      CHECK(F.ScaleHor[Ref] == 0x8000u && F.ScaleVer[Ref] == 0x8000u,
            "real frame 10 ref %u: scale 0x%X/0x%X", Ref, F.ScaleHor[Ref],
            F.ScaleVer[Ref]);

   /* 真实：各输出面提交后记 8 位（profile 0 的 BitDepthMinus8Luma 为 0）。 */
   for (i = 0u; i < 11u; i++)
      CHECK(M.State.SurfaceBitDepth[Outputs[i]] == 8u,
            "real frame %u: surface %u bit depth %u", i, Outputs[i],
            M.State.SurfaceBitDepth[Outputs[i]]);

   /* 真实：第 11 帧接受，LAST、GOLDEN 缩放 1 倍、ALTREF 2 倍。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &Real, &Err) ==
            VCODEC_VP9_STATE_OK,
         "real frame 11: rejected %s field %s value %u",
         vcodec_vp9_state_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   CHECK(Real.RefDimMask == 0u && Real.MissingMask == 0u,
         "real frame 11: ref dim 0x%X missing 0x%X", Real.RefDimMask,
         Real.MissingMask);
   CHECK(Real.ScaleHor[0] == 0x4000u && Real.ScaleVer[0] == 0x4000u &&
            Real.ScaleHor[1] == 0x4000u && Real.ScaleVer[1] == 0x4000u &&
            Real.ScaleHor[2] == 0x8000u && Real.ScaleVer[2] == 0x8000u,
         "real frame 11: scale 0x%X/0x%X 0x%X/0x%X 0x%X/0x%X",
         Real.ScaleHor[0], Real.ScaleVer[0], Real.ScaleHor[1],
         Real.ScaleVer[1], Real.ScaleHor[2], Real.ScaleVer[2]);

   /* 设想值：ALTREF 所在槽 2 的编码宽改为 336（> 2 × 160），只宽越界；再把
    * 宽改回、高改为 181（> 2 × 90），只高越界。两种都接受，ALTREF 按缺失参
    * 考回退，LAST、GOLDEN 与真实用例逐值相同。 */
   for (i = 0u; i < 2u; i++) {
      hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
      if (i == 0u)
         P.ref_frame_coded_width[2] = 336u;
      else
         P.ref_frame_coded_height[2] = 181u;
      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
               VCODEC_VP9_STATE_OK,
            "altref %s out of range: rejected %s field %s value %u",
            (i == 0u) ? "width" : "height",
            vcodec_vp9_state_reason_name(Err.Code),
            Err.Field != NULL ? Err.Field : "(null)", Err.Value);
      CHECK(F.RefDimMask == 0x4u && F.MissingMask == 0u,
            "altref %s out of range: ref dim 0x%X missing 0x%X",
            (i == 0u) ? "width" : "height", F.RefDimMask, F.MissingMask);
      CHECK(F.RefWidth[2] == 160u && F.RefHeight[2] == 90u &&
               F.ScaleHor[2] == 0x4000u && F.ScaleVer[2] == 0x4000u &&
               F.RefFrameNum[2] == 0u,
            "altref %s out of range: fallback %ux%u scale 0x%X/0x%X num %u",
            (i == 0u) ? "width" : "height", F.RefWidth[2], F.RefHeight[2],
            F.ScaleHor[2], F.ScaleVer[2], F.RefFrameNum[2]);
      for (Ref = 0u; Ref < 2u; Ref++)
         CHECK(F.RefWidth[Ref] == Real.RefWidth[Ref] &&
                  F.RefHeight[Ref] == Real.RefHeight[Ref] &&
                  F.ScaleHor[Ref] == Real.ScaleHor[Ref] &&
                  F.ScaleVer[Ref] == Real.ScaleVer[Ref] &&
                  F.RefFrameNum[Ref] == Real.RefFrameNum[Ref],
               "altref %s out of range: ref %u differs from the real frame",
               (i == 0u) ? "width" : "height", Ref);
   }

   /* 设想值：八个槽都改为 336×180，三个参考全部越界：拒绝，字段与取值是
    * 第一个越界参考（LAST）的宽；状态不变。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   pic_all_slots_dims(&P, 336u, 180u);
   Snapshot = M.State;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 336u,
         "all refs out of range: code %u field %s value %u", Err.Code,
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   CHECK(memcmp(&Snapshot, &M.State, sizeof(Snapshot)) == 0,
         "all refs out of range: state changed");

   /* 设想值：LAST 缺失（Index7Bits 127），GOLDEN、ALTREF 越界：找到槽的参考
    * 全部越界，拒绝，字段与取值是 GOLDEN 的宽。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   pic_all_slots_dims(&P, 336u, 180u);
   P.frame_refs[0].bPicEntry = 0x7Fu;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 336u,
         "last missing, others out of range: code %u field %s value %u",
         Err.Code, Err.Field != NULL ? Err.Field : "(null)", Err.Value);

   /* 设想值：三个参考都缺失：照缺失参考接受（宿主没给参考不属于尺寸界）。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   pic_all_slots_dims(&P, 336u, 180u);
   for (Ref = 0u; Ref < 3u; Ref++)
      P.frame_refs[Ref].bPicEntry = 0xFFu;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.MissingMask == 0x7u && F.RefDimMask == 0u,
         "all refs missing: missing 0x%X ref dim 0x%X", F.MissingMask,
         F.RefDimMask);

   /* 设想值：LAST 表面的位深记为 10：拒绝（REF_FORMAT），状态不变；三个参考
    * 表面的位深都为 0（本状态里没有解码过）：不核对，接受。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   Snapshot = M.State;
   M.State.SurfaceBitDepth[P.frame_refs[0].Index7Bits] = 10u;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_FORMAT &&
            Err.Field != NULL && strcmp(Err.Field, "ref_bit_depth") == 0 &&
            Err.Value == 10u,
         "last 10-bit: code %u (%s) field %s value %u", Err.Code,
         vcodec_vp9_state_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   for (Ref = 0u; Ref < 3u; Ref++)
      M.State.SurfaceBitDepth[P.frame_refs[Ref].Index7Bits] = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   M.State = Snapshot;

   /* 设想值：关键帧上参考给任意尺寸（4096×16）与位深（10）：帧内帧不核对，
    * 接受，越界位图为 0。 */
   hdr_sim_pic(&M, &hdr_resize_320x180[0], &P);
   pic_all_slots_dims(&P, 4096u, 16u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      P.frame_refs[Ref].bPicEntry = P.ref_frame_map[0].bPicEntry;
      M.State.SurfaceBitDepth[P.frame_refs[Ref].Index7Bits] = 10u;
   }
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_OK && F.RefDimMask == 0u,
         "key frame with odd refs: code %u field %s ref dim 0x%X", Err.Code,
         Err.Field != NULL ? Err.Field : "(null)", F.RefDimMask);
   M.State = Snapshot;

   CHECK(strcmp(vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_REF_FORMAT),
                "REF_FORMAT") == 0 &&
            strcmp(vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_TOTAL),
                   "?") == 0,
         "state reason names: %s %s",
         vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_REF_FORMAT),
         vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_TOTAL));
}

/* 上下文跨帧的读与写回：关键帧建上下文 0，之后的帧间帧读它；上下文 2 建
 * 立前读缺省表；用过上下文 2 之后再回到上下文 0，帧号仍是它自己最近写回的
 * 那一帧；从未建立的上下文 1 读缺省表。 */
static void
test_state_ctx_persist (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;

   state_ok(vcodec_vp9_state_init(&S));

   /* 帧一（关键帧，refresh = 1）：读缺省表，上下文 0 由 refresh 置有效。 */
   pic_default(&P);
   P.frame_type = 0u;
   P.refresh_frame_context = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.Ctx == 0u && F.CtxValid == 0u && F.RdProbIdx == 0u,
         "key frame reads default: %u %u %u", F.Ctx, F.CtxValid, F.RdProbIdx);
   CHECK(F.WrProbIdx == 1u && F.ProbSaveEn == 1u, "key write back %u %u",
         F.WrProbIdx, F.ProbSaveEn);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxValid[0] == 1u && S.CtxFrameNum[0] == 1u,
         "after key: ctx0 valid %u num %u", S.CtxValid[0], S.CtxFrameNum[0]);

   /* 帧二（帧间，上下文 0）：读上下文 0，帧号取关键帧的。 */
   pic_default(&P);
   P.frame_context_idx = 0u;
   P.refresh_frame_context = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u && F.ProbFrameNum == 1u,
         "inter reads ctx0: %u %u %u", F.CtxValid, F.RdProbIdx,
         F.ProbFrameNum);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxFrameNum[0] == 2u, "ctx0 num after inter %u", S.CtxFrameNum[0]);

   /* 帧三（帧间，上下文 2，refresh = 0）：无效读缺省表，保持无效。 */
   pic_default(&P);
   P.frame_context_idx = 2u;
   P.refresh_frame_context = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.Ctx == 2u && F.CtxValid == 0u, "ctx2 invalid: %u %u", F.Ctx,
         F.CtxValid);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxValid[2] == 0u, "ctx2 stays invalid %u", S.CtxValid[2]);
   /* 本帧只动上下文 2：上下文 0 的帧号仍是帧二的。 */
   CHECK(S.CtxFrameNum[0] == 2u, "ctx0 num kept across ctx2 frame %u",
         S.CtxFrameNum[0]);

   /* 帧四（帧间，上下文 2，refresh = 1）：仍无效，提交后有效、帧号记本帧。 */
   pic_default(&P);
   P.frame_context_idx = 2u;
   P.refresh_frame_context = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 0u && F.CtxFrameNumNext[2] == F.FrameNum,
         "ctx2 rebuild: valid %u next num %u", F.CtxValid,
         F.CtxFrameNumNext[2]);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxValid[2] == 1u && S.CtxFrameNum[2] == 4u,
         "after rebuild: ctx2 valid %u num %u", S.CtxValid[2],
         S.CtxFrameNum[2]);

   /* 帧五（帧间，上下文 2）：读上下文 2，帧号取帧四的。 */
   pic_default(&P);
   P.frame_context_idx = 2u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 1u && F.RdProbIdx == 3u && F.ProbFrameNum == 4u,
         "ctx2 reads back: %u %u %u", F.CtxValid, F.RdProbIdx,
         F.ProbFrameNum);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);

   /* 帧六（帧间，回到上下文 0）：上下文 0 在帧三至帧五没有被写回，reg099 交回
    * 帧二记下的帧号 2。期望值按 MPP 的 prob_ref_poc 逐帧模拟得出（MPP 的
    * hal_vp9d_vdpu34x.c 第 548～597 行；帧一至帧五的读数与上面的断言相同）。 */
   pic_default(&P);
   P.frame_context_idx = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u && F.ProbFrameNum == 2u,
         "ctx0 reads back after ctx2 frames: %u %u %u", F.CtxValid,
         F.RdProbIdx, F.ProbFrameNum);
   CHECK(F.CtxFrameNumNext[2] == 5u && F.CtxFrameNumNext[0] == 6u,
         "next nums: ctx2 %u ctx0 %u", F.CtxFrameNumNext[2],
         F.CtxFrameNumNext[0]);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);

   /* 帧七（帧间，上下文 1 从未建立）：读缺省表，reg099 写 0。 */
   pic_default(&P);
   P.frame_context_idx = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 0u && F.RdProbIdx == 0u && F.ProbFrameNum == 0u,
         "ctx1 never built: %u %u %u", F.CtxValid, F.RdProbIdx,
         F.ProbFrameNum);
}

/* 失败路径不改状态（事务性）：指针与参考尺寸两种拒绝，逐字节比对状态。 */
static void
test_state_no_change_on_fail (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_STATE Snapshot;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_LAYOUT_ERROR Err;

   state_busy(&S);
   Snapshot = S;

   CHECK(vcodec_vp9_state_frame(NULL, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER,
         "null input code %u", vcodec_vp9_state_frame(NULL, &S, &F, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "null input touched state");

   pic_default(&P);
   P.frame_refs[0].bPicEntry = 1u;
   P.ref_frame_map[0].bPicEntry = 1u;
   P.ref_frame_coded_width[0] = 4096u;
   P.ref_frame_coded_height[0] = 240u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM,
         "bad ref dims code %u", vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "ref reject touched state");

   CHECK(vcodec_vp9_state_frame(&P, NULL, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER,
         "null state code %u", vcodec_vp9_state_frame(&P, NULL, &F, &Err));
   pic_default(&P);
   CHECK(vcodec_vp9_state_frame(&P, &S, NULL, &Err) == VCODEC_VP9_STATE_OK,
         "null out still checks: %u",
         vcodec_vp9_state_frame(&P, &S, NULL, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "null out touched state");

   /* 成功路径之后 commit 才动状态：commit 前状态仍是快照。 */
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "frame touched state");
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) != 0, "commit did not change state");
}

int
main (void)
{
   test_state_init();
   test_state_ctx_reset();
   test_state_er_forced();
   test_state_ctx_select();
   test_state_seg_rotate();
   test_state_frame_num();
   test_state_refs();
   test_state_intra_refs();
   test_state_seg_sticky();
   test_state_last_info();
   test_state_last_key_vs_intra_only();
   test_state_colmv_hidden();
   test_state_past_independence();
   test_state_ref_dim_depth();
   test_state_ctx_persist();
   test_state_no_change_on_fail();

   if (failures) {
      printf("vcodec_vp9_state: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp9_state: all passed\n");
   return 0;
}
