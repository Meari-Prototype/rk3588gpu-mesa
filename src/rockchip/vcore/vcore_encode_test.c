/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_encode_test.c -- vcore_encode.h/.c 的主机单测（C 编译，证明 C 与 C++ 都能用
 * 这份头）。期望值一律先用直接调编码库（venc_rc_*、venc_h264_slice_poc2）的同一组
 * 输入算出，再与 vcore 接口的结果逐字节比较。
 *
 * 用例：
 *   1. 配置：首次走 init（模型与直接 venc_rc_init 相同）；换配置走 reinit（NextIRatio
 *      写成 123 后重配仍是 123，其余与直接 venc_rc_reinit 相同）；被拒（Mode 9）时
 *      整份字节不变、configured 不变、err.Code 为 MODE；
 *   2. 没配置就帧开始：NOT_CONFIGURED，started 为假，err.Field 为 "configured"；
 *   3. CBR 60 帧（4 Mbit/s、30/1、GOP 60、1920×1080、QpInit 自动、QP 10～51、
 *      QpDeltaIp 2，与 D3D12 的换算相同）：vcore 与直接调库两路并行，逐帧 Qp 与
 *      TargetBits 相等，60 帧后模型相等；
 *   4. 开发板实测的超标重编（D3D12 单测 case_rc_board_reencode 的同一组读数）：
 *      H.264 首个 I 帧帧 QP 24，首遍 1,467,872 字节回 REENCODE、帧 QP 33，再判回
 *      LIMIT 且仍为 33；HEVC 首遍 1,161,145 字节到 32。块数按两端的换算口径：
 *      H.264 8,160（120×68），HEVC 32,400（240×135）；
 *   5. 重编被拒（FrameBits 超上限 → REJ_BITS）：REJECTED，decision 不动，reencoded
 *      为假；没开始回 NOT_STARTED；
 *   6. 帧结束：没开始回 NOT_STARTED；extra_bits 800 与直接调库（FrameBits + 800）
 *      相同；库拒绝时 started 也被清、模型不动；
 *   7. 丢帧：开始后第一次回真、第二次回假；从没开始回假；
 *   8. 进度：没配回假；跑 N 帧后 frames == N、last_qp 等于最后一帧的帧 QP；
 *   9. POC 类型 2：两组向量（IDR CABAC 与 P CAVLC 移位）的三种工作区情形、原地
 *      改写、工作区不够、目标容量短 1 字节、参考标记不符，以及上界与工作区大小；
 *  10. 入参为空：各函数回 INPUT，不动状态。
 *
 * 向量出处：第 9 例的片 NAL 与参数集照抄编码库单测 src/rockchip/venc/venc_ext_test.c
 * 的 poc2_idr_cabac_*、poc2_p_cavlc_shift_*（poc2_cases 第 0、3 组）、poc2_groups 与
 * poc2_ps_default。第 4 例的读数取自 src/panfrost/d3d12/tests/d3d12_video_enc_exec_test.c
 * 的 case_rc_board_reencode（开发板 d3d12probe 实测）。
 *
 * 构建：src/rockchip/vcore/meson.build 的 rkvcore_encode（仅 x64 host）。
 * 文档：VID-D11V-CORE
 */

#include <stdio.h>
#include <string.h>

#include "vcore_encode.h"

static int g_pass;
static int g_fail;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (cond) {                                                              \
         g_pass++;                                                             \
      } else {                                                                 \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         g_fail++;                                                             \
      }                                                                        \
   } while (0)

/* PanVK 把会话里的字节区直接当 VENC_RC_STATE 读：模型必须在偏移 0。 */
_Static_assert(offsetof(struct vcore_enc_rc, model) == 0,
               "the model is the first member of struct vcore_enc_rc");

/* 1080p 的块数：H.264 是 16×16 宏块数，HEVC 是编码尺寸里的 8×8 块数。 */
#define H264_BLOCKS_1080P (120u * 68u)
#define HEVC_BLOCKS_1080P (240u * 135u)

/* 与 D3D12 的换算（d3d12_video_enc_rule_rc_cfg）相同的 CBR 配置：4 Mbit/s、30/1、
 * GOP 60、1920×1080、QpInit 自动、QP 10～51、QpDeltaIp 2。 */
static VENC_RC_CFG
cfg_cbr_1080p(void)
{
   VENC_RC_CFG cfg;

   memset(&cfg, 0, sizeof(cfg));
   cfg.Mode = VENC_RC_MODE_CBR;
   cfg.TargetBps = 4000000u;
   cfg.PeakBps = 0u;
   cfg.FpsNum = 30u;
   cfg.FpsDen = 1u;
   cfg.GopLen = 60u;
   cfg.QpInit = VENC_RC_QP_AUTO;
   cfg.QpMinI = 10u;
   cfg.QpMaxI = VENC_RC_QP_MAX;
   cfg.QpMinP = 10u;
   cfg.QpMaxP = VENC_RC_QP_MAX;
   cfg.QpDeltaIp = 2u;
   cfg.Width = 1920u;
   cfg.Height = 1080u;
   return cfg;
}

static void
err_poison(VENC_RC_ERROR *err)
{
   err->Code = 0xEEu;
   err->Field = "poison";
   err->Value = 0xEEu;
}

static bool
err_is_clear(const VENC_RC_ERROR *err)
{
   return err->Code == VENC_RC_OK && err->Field == NULL && err->Value == 0u;
}

static bool
err_is(const VENC_RC_ERROR *err, uint32_t code, const char *field)
{
   return err->Code == code && err->Field != NULL &&
          strcmp(err->Field, field) == 0;
}

/* 第 3 例与第 8 例的固定结果：围着目标位数摆动，QP 和按帧 QP 乘块数。 */
static VENC_RC_RESULT
result_of(const VENC_RC_FRAME *frame, unsigned index)
{
   VENC_RC_RESULT r;
   int64_t bits = frame->TargetBits + ((int64_t)(index % 7u) - 3) * 9000;

   if (bits < 8000)
      bits = 8000;
   r.FrameBits = (uint64_t)bits;
   r.QpSum = frame->Qp * H264_BLOCKS_1080P;
   r.QpBlocks = H264_BLOCKS_1080P;
   return r;
}

/* ---- 1. 配置 ---- */

static void
test_configure(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   VENC_RC_CFG cfg2 = cfg;
   VENC_RC_CFG bad = cfg;
   struct vcore_enc_rc rc, before;
   VENC_RC_STATE ref;
   VENC_RC_ERROR err;

   vcore_enc_rc_reset(&rc);
   CHECK(!vcore_enc_rc_configured(&rc), "reset leaves the model unconfigured");

   err_poison(&err);
   memset(&ref, 0, sizeof(ref));
   CHECK(venc_rc_init(&cfg, &ref, NULL) == VENC_RC_OK, "reference init");
   CHECK(vcore_enc_rc_configure(&rc, &cfg, &err) == VCORE_ENC_RC_OK,
         "first configure passes");
   CHECK(err_is_clear(&err), "err is cleared on entry and stays clear");
   CHECK(vcore_enc_rc_configured(&rc), "configure sets configured");
   CHECK(memcmp(&rc.model, &ref, sizeof(ref)) == 0,
         "the first configure is venc_rc_init");

   /* 换配置：reinit 保留 NextIRatio，其余与直接 venc_rc_reinit 相同。 */
   cfg2.TargetBps = 2000000u;
   rc.model.NextIRatio = 123;
   ref.NextIRatio = 123;
   CHECK(venc_rc_reinit(&cfg2, &ref, NULL) == VENC_RC_OK, "reference reinit");
   CHECK(vcore_enc_rc_configure(&rc, &cfg2, &err) == VCORE_ENC_RC_OK,
         "second configure passes");
   CHECK(rc.model.NextIRatio == 123, "reinit keeps NextIRatio (%d)",
         (int)rc.model.NextIRatio);
   CHECK(memcmp(&rc.model, &ref, sizeof(ref)) == 0,
         "the second configure is venc_rc_reinit");
   CHECK(rc.model.MeanBps == 2000000, "the second configure takes the new rate");

   /* 被拒：整份字节不变。 */
   bad.Mode = 9u;
   before = rc;
   CHECK(vcore_enc_rc_configure(&rc, &bad, &err) == VCORE_ENC_RC_REJECTED,
         "Mode 9 is rejected");
   CHECK(err.Code == VENC_RC_REJ_MODE, "err.Code is MODE (%u)", err.Code);
   CHECK(memcmp(&rc, &before, sizeof(rc)) == 0, "a rejected configure keeps *rc");
   CHECK(vcore_enc_rc_configured(&rc), "a rejected configure keeps configured");

   /* 没配过时被拒：configured 仍为假。 */
   vcore_enc_rc_reset(&rc);
   before = rc;
   CHECK(vcore_enc_rc_configure(&rc, &bad, &err) == VCORE_ENC_RC_REJECTED,
         "Mode 9 is rejected on a fresh model");
   CHECK(memcmp(&rc, &before, sizeof(rc)) == 0 && !vcore_enc_rc_configured(&rc),
         "a rejected first configure leaves the model unconfigured");
}

/* ---- 2. 没配置就帧开始 ---- */

static void
test_not_configured(void)
{
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f;
   VENC_RC_ERROR err;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   f.started = true;
   f.reencoded = true;
   err_poison(&err);
   CHECK(vcore_enc_rc_frame_start(&rc, &f, VENC_RC_FRAME_I, &err) ==
            VCORE_ENC_RC_NOT_CONFIGURED,
         "frame_start without a model is NOT_CONFIGURED");
   CHECK(!f.started && !f.reencoded, "frame_start clears both flags first");
   CHECK(err_is(&err, VENC_RC_REJ_INPUT, "configured"),
         "err is {REJ_INPUT, configured} (%u, %s)", err.Code,
         err.Field != NULL ? err.Field : "(null)");
}

/* ---- 3. CBR 60 帧 ---- */

static void
test_cbr_sequence(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f;
   VENC_RC_STATE ref;
   VENC_RC_FRAME ref_frame;
   unsigned i, qp_mismatch = 0u, bits_mismatch = 0u, status_bad = 0u;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   memset(&ref, 0, sizeof(ref));
   CHECK(vcore_enc_rc_configure(&rc, &cfg, NULL) == VCORE_ENC_RC_OK, "configure");
   CHECK(venc_rc_init(&cfg, &ref, NULL) == VENC_RC_OK, "reference init");

   for (i = 0; i < 60u; ++i) {
      const uint32_t type = i == 0u ? VENC_RC_FRAME_I : VENC_RC_FRAME_P;
      VENC_RC_RESULT r;

      if (vcore_enc_rc_frame_start(&rc, &f, type, NULL) != VCORE_ENC_RC_OK)
         status_bad++;
      if (venc_rc_frame_start(&ref, type, &ref_frame, NULL) != VENC_RC_OK)
         status_bad++;
      if (f.decision.Qp != ref_frame.Qp)
         qp_mismatch++;
      if (f.decision.TargetBits != ref_frame.TargetBits)
         bits_mismatch++;
      r = result_of(&ref_frame, i);
      if (vcore_enc_rc_frame_end(&rc, &f, &r, 0u, NULL) != VCORE_ENC_RC_OK)
         status_bad++;
      if (venc_rc_frame_end(&ref, &ref_frame, &r, NULL) != VENC_RC_OK)
         status_bad++;
   }
   CHECK(status_bad == 0u, "%u calls of the 60 frames failed", status_bad);
   CHECK(qp_mismatch == 0u, "%u frames have a different QP", qp_mismatch);
   CHECK(bits_mismatch == 0u, "%u frames have different target bits",
         bits_mismatch);
   CHECK(memcmp(&rc.model, &ref, sizeof(ref)) == 0,
         "the model after 60 frames is the library's");
   CHECK(rc.model.FrameCount == 60u, "60 frames ended (%u)", rc.model.FrameCount);
}

/* ---- 4. 开发板实测的超标重编 ---- */

static void
board_reencode_one(const char *name, uint64_t first_bytes, uint32_t first_qp,
                   uint64_t second_bytes, uint32_t second_qp, uint32_t blocks,
                   uint32_t want_qp0, uint32_t want_qp1)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f, kept;
   VENC_RC_STATE ref;
   VENC_RC_FRAME ref_frame;
   VENC_RC_RESULT r1, r2;
   VENC_RC_ERROR err;
   uint32_t need = 0u, frames = 0u, last_qp = 0u;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   memset(&ref, 0, sizeof(ref));
   CHECK(vcore_enc_rc_configure(&rc, &cfg, NULL) == VCORE_ENC_RC_OK,
         "%s: configure", name);
   CHECK(venc_rc_init(&cfg, &ref, NULL) == VENC_RC_OK, "%s: reference init", name);
   CHECK(vcore_enc_rc_frame_start(&rc, &f, VENC_RC_FRAME_I, NULL) ==
            VCORE_ENC_RC_OK,
         "%s: frame_start", name);
   CHECK(venc_rc_frame_start(&ref, VENC_RC_FRAME_I, &ref_frame, NULL) ==
            VENC_RC_OK,
         "%s: reference frame_start", name);
   CHECK(f.decision.Qp == ref_frame.Qp && f.decision.Qp == want_qp0,
         "%s: the first I frame QP is %u (library %u, board %u)", name,
         f.decision.Qp, ref_frame.Qp, want_qp0);

   r1.FrameBits = first_bytes * 8u;
   r1.QpSum = first_qp * blocks;
   r1.QpBlocks = blocks;
   r2.FrameBits = second_bytes * 8u;
   r2.QpSum = second_qp * blocks;
   r2.QpBlocks = blocks;

   /* 期望值：直接调库。 */
   CHECK(venc_rc_reencode(&ref, &ref_frame, &r1, &need, NULL) == VENC_RC_OK &&
            need == 1u,
         "%s: the library re-encodes the first pass", name);
   err_poison(&err);
   CHECK(vcore_enc_rc_reencode(&rc, &f, &r1, &err) == VCORE_ENC_RC_REENCODE,
         "%s: the first pass is REENCODE", name);
   CHECK(err_is_clear(&err), "%s: REENCODE leaves err clear", name);
   CHECK(f.reencoded && f.started, "%s: reencoded is set, the frame stays started",
         name);
   CHECK(memcmp(&f.decision, &ref_frame, sizeof(ref_frame)) == 0,
         "%s: the updated decision is the library's", name);
   CHECK(f.decision.Qp == want_qp1, "%s: the re-encode QP is %u, board %u", name,
         f.decision.Qp, want_qp1);

   /* 第二遍之后再判：LIMIT，decision 不动。 */
   kept = f;
   err_poison(&err);
   CHECK(vcore_enc_rc_reencode(&rc, &f, &r2, &err) == VCORE_ENC_RC_LIMIT,
         "%s: the second pass is LIMIT", name);
   CHECK(err_is_clear(&err), "%s: LIMIT leaves err clear", name);
   CHECK(memcmp(&f, &kept, sizeof(f)) == 0 && f.decision.Qp == want_qp1,
         "%s: LIMIT keeps the decision (QP %u)", name, f.decision.Qp);

   CHECK(venc_rc_frame_end(&ref, &ref_frame, &r2, NULL) == VENC_RC_OK,
         "%s: reference frame_end", name);
   CHECK(vcore_enc_rc_frame_end(&rc, &f, &r2, 0u, NULL) == VCORE_ENC_RC_OK,
         "%s: frame_end", name);
   CHECK(memcmp(&rc.model, &ref, sizeof(ref)) == 0,
         "%s: the model after the re-encoded frame is the library's", name);
   CHECK(vcore_enc_rc_progress(&rc, &frames, &last_qp) && frames == 1u &&
            last_qp == want_qp1,
         "%s: progress is %u frames, last QP %u", name, frames, last_qp);
}

static void
test_board_reencode(void)
{
   board_reencode_one("H.264", 1467872u, 34u, 855557u, 43u, H264_BLOCKS_1080P,
                      24u, 33u);
   board_reencode_one("HEVC", 1161145u, 35u, 636594u, 43u, HEVC_BLOCKS_1080P,
                      24u, 32u);
}

/* ---- 5. 重编被拒 ---- */

static void
test_reencode_rejected(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f, kept;
   VENC_RC_RESULT r;
   VENC_RC_ERROR err;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   CHECK(vcore_enc_rc_configure(&rc, &cfg, NULL) == VCORE_ENC_RC_OK, "configure");

   /* 没开始：NOT_STARTED，原因码不是 0（D3D12 会把它写进日志行）。 */
   r.FrameBits = 8000u;
   r.QpSum = 0u;
   r.QpBlocks = 0u;
   err_poison(&err);
   CHECK(vcore_enc_rc_reencode(&rc, &f, &r, &err) == VCORE_ENC_RC_NOT_STARTED,
         "reencode before frame_start is NOT_STARTED");
   CHECK(err_is(&err, VENC_RC_REJ_INPUT, "started"),
         "err is {REJ_INPUT, started}");

   CHECK(vcore_enc_rc_frame_start(&rc, &f, VENC_RC_FRAME_I, NULL) ==
            VCORE_ENC_RC_OK,
         "frame_start");
   kept = f;
   r.FrameBits = VENC_RC_FRAME_BITS_MAX + 1u;
   r.QpSum = 0u;
   r.QpBlocks = 0u; /* venc_rc_reencode 不核块数 */
   err_poison(&err);
   CHECK(vcore_enc_rc_reencode(&rc, &f, &r, &err) == VCORE_ENC_RC_REJECTED,
         "frame bits above the limit are REJECTED");
   CHECK(err_is(&err, VENC_RC_REJ_BITS, "result.frame_bits"),
         "err is {REJ_BITS, result.frame_bits} (%u, %s)", err.Code,
         err.Field != NULL ? err.Field : "(null)");
   CHECK(memcmp(&f.decision, &kept.decision, sizeof(f.decision)) == 0,
         "a rejected reencode keeps the decision");
   CHECK(!f.reencoded && f.started, "a rejected reencode does not count");

   /* 被拒之后仍可判一次（与 PanVK 原来相同：只有真正重编才置标志）。 */
   r.FrameBits = 8000u;
   CHECK(vcore_enc_rc_reencode(&rc, &f, &r, NULL) == VCORE_ENC_RC_OK,
         "a small first pass does not re-encode");
   CHECK(!f.reencoded && memcmp(&f.decision, &kept.decision,
                                sizeof(f.decision)) == 0,
         "OK keeps the decision");
}

/* ---- 6. 帧结束 ---- */

static void
test_frame_end(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f;
   VENC_RC_STATE ref, model_before;
   VENC_RC_FRAME ref_frame;
   VENC_RC_RESULT r, r_ref;
   VENC_RC_ERROR err;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   memset(&ref, 0, sizeof(ref));
   CHECK(vcore_enc_rc_configure(&rc, &cfg, NULL) == VCORE_ENC_RC_OK, "configure");
   CHECK(venc_rc_init(&cfg, &ref, NULL) == VENC_RC_OK, "reference init");

   r.FrameBits = 400000u;
   r.QpSum = 30u * H264_BLOCKS_1080P;
   r.QpBlocks = H264_BLOCKS_1080P;
   err_poison(&err);
   CHECK(vcore_enc_rc_frame_end(&rc, &f, &r, 0u, &err) == VCORE_ENC_RC_NOT_STARTED,
         "frame_end before frame_start is NOT_STARTED");
   CHECK(err_is(&err, VENC_RC_REJ_INPUT, "started"),
         "err is {REJ_INPUT, started}");
   CHECK(rc.model.FrameCount == 0u, "NOT_STARTED does not touch the model");

   /* extra_bits 800 与直接调库（FrameBits + 800）相同。 */
   CHECK(vcore_enc_rc_frame_start(&rc, &f, VENC_RC_FRAME_I, NULL) ==
            VCORE_ENC_RC_OK,
         "frame_start");
   CHECK(venc_rc_frame_start(&ref, VENC_RC_FRAME_I, &ref_frame, NULL) ==
            VENC_RC_OK,
         "reference frame_start");
   r_ref = r;
   r_ref.FrameBits += 800u;
   CHECK(venc_rc_frame_end(&ref, &ref_frame, &r_ref, NULL) == VENC_RC_OK,
         "reference frame_end");
   CHECK(vcore_enc_rc_frame_end(&rc, &f, &r, 800u, NULL) == VCORE_ENC_RC_OK,
         "frame_end with 800 extra bits");
   CHECK(memcmp(&rc.model, &ref, sizeof(ref)) == 0,
         "the extra bits go into the frame bits");
   CHECK(!f.started, "frame_end ends the frame");
   CHECK(vcore_enc_rc_frame_end(&rc, &f, &r, 0u, NULL) == VCORE_ENC_RC_NOT_STARTED,
         "a second frame_end is NOT_STARTED");

   /* 库拒绝：本帧也结束，模型不动。 */
   CHECK(vcore_enc_rc_frame_start(&rc, &f, VENC_RC_FRAME_P, NULL) ==
            VCORE_ENC_RC_OK,
         "frame_start of the next frame");
   model_before = rc.model;
   r.FrameBits = VENC_RC_FRAME_BITS_MAX + 1u;
   err_poison(&err);
   CHECK(vcore_enc_rc_frame_end(&rc, &f, &r, 0u, &err) == VCORE_ENC_RC_REJECTED,
         "frame bits above the limit are REJECTED");
   CHECK(err_is(&err, VENC_RC_REJ_BITS, "result.frame_bits"),
         "err is {REJ_BITS, result.frame_bits}");
   CHECK(!f.started, "a rejected frame_end still ends the frame");
   CHECK(memcmp(&rc.model, &model_before, sizeof(model_before)) == 0,
         "a rejected frame_end keeps the model");
}

/* ---- 7. 丢帧 ---- */

static void
test_skip(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f, never;
   VENC_RC_RESULT r;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   memset(&never, 0, sizeof(never));
   CHECK(!vcore_enc_rc_skip(&never), "skip of a frame never started is false");
   CHECK(vcore_enc_rc_configure(&rc, &cfg, NULL) == VCORE_ENC_RC_OK, "configure");
   CHECK(vcore_enc_rc_frame_start(&rc, &f, VENC_RC_FRAME_I, NULL) ==
            VCORE_ENC_RC_OK,
         "frame_start");
   CHECK(vcore_enc_rc_skip(&f), "the first skip of a started frame is true");
   CHECK(!f.started, "skip ends the frame");
   CHECK(!vcore_enc_rc_skip(&f), "the second skip is false");
   r.FrameBits = 400000u;
   r.QpSum = 0u;
   r.QpBlocks = H264_BLOCKS_1080P;
   CHECK(vcore_enc_rc_frame_end(&rc, &f, &r, 0u, NULL) == VCORE_ENC_RC_NOT_STARTED,
         "frame_end after skip is NOT_STARTED");
   CHECK(rc.model.FrameCount == 0u, "a skipped frame does not enter the model");
}

/* ---- 8. 进度 ---- */

static void
test_progress(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f;
   uint32_t frames = 77u, last_qp = 77u, qp = 0u;
   unsigned i;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   CHECK(!vcore_enc_rc_progress(&rc, &frames, &last_qp) && frames == 77u &&
            last_qp == 77u,
         "progress of an unconfigured model is false and writes nothing");
   CHECK(vcore_enc_rc_configure(&rc, &cfg, NULL) == VCORE_ENC_RC_OK, "configure");
   for (i = 0; i < 5u; ++i) {
      VENC_RC_RESULT r;

      CHECK(vcore_enc_rc_frame_start(&rc, &f,
                                     i == 0u ? VENC_RC_FRAME_I : VENC_RC_FRAME_P,
                                     NULL) == VCORE_ENC_RC_OK,
            "frame_start %u", i);
      qp = f.decision.Qp;
      r = result_of(&f.decision, i);
      CHECK(vcore_enc_rc_frame_end(&rc, &f, &r, 0u, NULL) == VCORE_ENC_RC_OK,
            "frame_end %u", i);
   }
   CHECK(vcore_enc_rc_progress(&rc, &frames, &last_qp) && frames == 5u &&
            last_qp == qp,
         "progress is %u frames (want 5), last QP %u (want %u)", frames, last_qp,
         qp);
   CHECK(vcore_enc_rc_progress(&rc, NULL, NULL), "both outputs may be NULL");
}

/* ---- 9. POC 类型 2 ---- */

/* venc_ext_test.c 的 poc2_idr_cabac_src/dst（poc2_cases 第 0 组）。 */
static const uint8_t poc2_idr_cabac_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB8, 0x02, 0x00, 0x07, 0xFF, 0x9C,
   0x00, 0x00, 0x05, 0x31, 0x00, 0x00, 0x03, 0x00, 0x7E, 0x80,
};

static const uint8_t poc2_idr_cabac_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB8, 0x02, 0x0F, 0xFF, 0x9C, 0x00,
   0x00, 0x05, 0x31, 0x00, 0x00, 0x03, 0x00, 0x7E, 0x80,
};

/* venc_ext_test.c 的 poc2_p_cavlc_shift_src/dst（poc2_cases 第 3 组）：位移之后新出现
 * 两个 00 00 0x，多两个防竞争字节，19 字节变 20 字节。 */
static const uint8_t poc2_p_cavlc_shift_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0xA0, 0xDA, 0x28, 0x00, 0x00,
   0x0D, 0x60, 0x00, 0x00, 0x10, 0x00, 0x0B, 0xC0,
};

static const uint8_t poc2_p_cavlc_shift_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0x1B, 0x45, 0x00, 0x00, 0x03,
   0x01, 0xAC, 0x00, 0x00, 0x03, 0x02, 0x00, 0x01, 0x78,
};

struct poc2_vec {
   const char *name;
   const uint8_t *src;
   uint32_t src_len;
   const uint8_t *dst;
   uint32_t dst_len;
   uint32_t log2_frame;   /* poc2_groups 的 Log2Frame */
   uint32_t log2_poc;     /* poc2_groups 的 Log2Poc */
   uint32_t entropy;      /* poc2_groups 的 Entropy */
};

static const struct poc2_vec poc2_vecs[] = {
   { "IDR CABAC", poc2_idr_cabac_src, (uint32_t)sizeof(poc2_idr_cabac_src),
     poc2_idr_cabac_dst, (uint32_t)sizeof(poc2_idr_cabac_dst), 4u, 5u, 1u },
   { "P CAVLC shift", poc2_p_cavlc_shift_src,
     (uint32_t)sizeof(poc2_p_cavlc_shift_src), poc2_p_cavlc_shift_dst,
     (uint32_t)sizeof(poc2_p_cavlc_shift_dst), 0u, 1u, 0u },
};

/* venc_ext_test.c 的 poc2_ps_default，再按组改两个长度位与熵编码。 */
static void
poc2_ps(VENC_H264_PS *ps, const struct poc2_vec *v)
{
   memset(ps, 0, sizeof(*ps));
   ps->Profile = VENC_H264_PROFILE_HIGH;
   ps->PocType = 2u;
   ps->Log2MaxFrameNumMinus4 = v->log2_frame;
   ps->Log2MaxPocLsbMinus4 = v->log2_poc;
   ps->EntropyMode = v->entropy;
   ps->DeblockPresent = 1u;
   ps->PpsId = 0u;
}

static bool
all_bytes(const uint8_t *p, size_t n, uint8_t value)
{
   size_t i;

   for (i = 0; i < n; ++i) {
      if (p[i] != value)
         return false;
   }
   return true;
}

static void
poc2_one(const struct poc2_vec *v)
{
   VENC_H264_PS ps;
   VENC_H264_POC2_ERROR err;
   uint8_t src[64], dst[64], host[256];
   uint32_t dst_len = 0u;
   size_t host_bytes;

   poc2_ps(&ps, v);

   /* 期望值的前提：库对同一输入给出同一结果。 */
   memset(dst, 0xAA, sizeof(dst));
   CHECK(venc_h264_slice_poc2(&ps, v->src, v->src_len, dst, sizeof(dst), &dst_len,
                              NULL, &err) == VENC_H264_POC2_OK &&
            dst_len == v->dst_len && memcmp(dst, v->dst, v->dst_len) == 0,
         "%s: the library reproduces the vector", v->name);

   /* src、dst 分开，加工作区。 */
   host_bytes = vcore_enc_h264_poc2_host_bytes(v->src_len, sizeof(dst));
   CHECK(host_bytes <= sizeof(host), "%s: the host area fits the test buffer",
         v->name);
   memset(dst, 0xAA, sizeof(dst));
   dst_len = 0u;
   CHECK(vcore_enc_h264_poc2(&ps, v->src, v->src_len, dst, sizeof(dst), &dst_len,
                             NULL, host, host_bytes, &err) == VENC_H264_POC2_OK,
         "%s: host, separate dst passes (%s)", v->name,
         venc_h264_poc2_reason_name(err.Code));
   CHECK(dst_len == v->dst_len && memcmp(dst, v->dst, v->dst_len) == 0,
         "%s: host, separate dst gives the vector (%u bytes, want %u)", v->name,
         dst_len, v->dst_len);
   CHECK(all_bytes(dst + v->dst_len, sizeof(dst) - v->dst_len, 0xAA),
         "%s: nothing is written past the result", v->name);

   /* dst 与 src 是同一块，加工作区：原地得到期望。 */
   memset(src, 0xAA, sizeof(src));
   memcpy(src, v->src, v->src_len);
   dst_len = 0u;
   CHECK(vcore_enc_h264_poc2(&ps, src, v->src_len, src, sizeof(src), &dst_len,
                             NULL, host, host_bytes, &err) == VENC_H264_POC2_OK,
         "%s: host, in place passes", v->name);
   CHECK(dst_len == v->dst_len && memcmp(src, v->dst, v->dst_len) == 0,
         "%s: host, in place gives the vector", v->name);

   /* 不给工作区，src 与 dst 不重叠：同样结果。 */
   memset(dst, 0xAA, sizeof(dst));
   dst_len = 0u;
   CHECK(vcore_enc_h264_poc2(&ps, v->src, v->src_len, dst, sizeof(dst), &dst_len,
                             NULL, NULL, 0u, &err) == VENC_H264_POC2_OK &&
            dst_len == v->dst_len && memcmp(dst, v->dst, v->dst_len) == 0,
         "%s: no host, separate dst gives the vector", v->name);

   /* 不给工作区且 dst == src：库按 REJ_INPUT 拒绝。 */
   memcpy(src, v->src, v->src_len);
   CHECK(vcore_enc_h264_poc2(&ps, src, v->src_len, src, sizeof(src), &dst_len,
                             NULL, NULL, 0u, &err) == VENC_H264_POC2_REJ_INPUT &&
            err.Code == VENC_H264_POC2_REJ_INPUT,
         "%s: no host, in place is REJ_INPUT", v->name);
   CHECK(memcmp(src, v->src, v->src_len) == 0,
         "%s: REJ_INPUT leaves the slice alone", v->name);

   /* 工作区小于片长：REJ_BUFFER，Field "host"，Value 是工作区的字节数。 */
   memset(dst, 0xCD, sizeof(dst));
   dst_len = 77u;
   CHECK(vcore_enc_h264_poc2(&ps, v->src, v->src_len, dst, sizeof(dst), &dst_len,
                             NULL, host, v->src_len - 1u, &err) ==
            VENC_H264_POC2_REJ_BUFFER,
         "%s: a host area shorter than the slice is REJ_BUFFER", v->name);
   CHECK(err.Code == VENC_H264_POC2_REJ_BUFFER && err.Field != NULL &&
            strcmp(err.Field, "host") == 0 && err.Value == v->src_len - 1u,
         "%s: err is {BUFFER, host, %u} (%u, %s, %u)", v->name, v->src_len - 1u,
         err.Code, err.Field != NULL ? err.Field : "(null)", err.Value);
   CHECK(dst_len == 0u && all_bytes(dst, sizeof(dst), 0xCD),
         "%s: REJ_BUFFER (host) writes no dst and *dst_len 0", v->name);

   /* 目标容量比结果短 1：REJ_BUFFER，dst 未写。 */
   memset(dst, 0xCD, sizeof(dst));
   dst_len = 77u;
   host_bytes = vcore_enc_h264_poc2_host_bytes(v->src_len, v->dst_len - 1u);
   CHECK(vcore_enc_h264_poc2(&ps, v->src, v->src_len, dst, v->dst_len - 1u,
                             &dst_len, NULL, host, host_bytes, &err) ==
            VENC_H264_POC2_REJ_BUFFER,
         "%s: a dst one byte short is REJ_BUFFER", v->name);
   CHECK(err.Value == v->dst_len,
         "%s: REJ_BUFFER reports the %u bytes needed (%u)", v->name, v->dst_len,
         err.Value);
   CHECK(dst_len == 0u && all_bytes(dst, sizeof(dst), 0xCD),
         "%s: REJ_BUFFER (dst) writes no dst and *dst_len 0", v->name);
}

static void
test_poc2(void)
{
   VENC_H264_PS ps;
   VENC_H264_REFMARK want;
   VENC_H264_POC2_ERROR err;
   uint8_t dst[64], host[256];
   uint32_t dst_len = 0u;
   size_t i;

   for (i = 0; i < sizeof(poc2_vecs) / sizeof(poc2_vecs[0]); ++i)
      poc2_one(&poc2_vecs[i]);

   /* 参考标记与片里的不符：IDR 片的 long_term_reference_flag 是 0，请求写 1
    * （照 venc_ext_test.c 的 test_poc2_refmark 逐项破坏 Want 的做法）。 */
   poc2_ps(&ps, &poc2_vecs[0]);
   memset(&want, 0, sizeof(want));
   CHECK(vcore_enc_h264_poc2(&ps, poc2_idr_cabac_src, sizeof(poc2_idr_cabac_src),
                             dst, sizeof(dst), &dst_len, &want, host,
                             sizeof(host), &err) == VENC_H264_POC2_OK &&
            dst_len == sizeof(poc2_idr_cabac_dst),
         "a matching want passes");
   want.LongTermReferenceFlag = 1u;
   memset(dst, 0xCD, sizeof(dst));
   CHECK(vcore_enc_h264_poc2(&ps, poc2_idr_cabac_src, sizeof(poc2_idr_cabac_src),
                             dst, sizeof(dst), &dst_len, &want, host,
                             sizeof(host), &err) == VENC_H264_POC2_REJ_REFMARK,
         "a want that differs from the slice is REJ_REFMARK (%s)",
         venc_h264_poc2_reason_name(err.Code));
   CHECK(err.Field != NULL && strcmp(err.Field, "long_term_reference_flag") == 0 &&
            err.Expected == 1u && err.Value == 0u,
         "REJ_REFMARK names long_term_reference_flag, expected 1 actual 0 (%s, "
         "%u, %u)",
         err.Field != NULL ? err.Field : "(null)", err.Expected, err.Value);
   CHECK(all_bytes(dst, sizeof(dst), 0xCD), "REJ_REFMARK writes no dst");

   /* 上界与工作区大小。 */
   CHECK(vcore_enc_h264_poc2_bound(100u, 1000u) == 166u, "bound(100, 1000)");
   CHECK(vcore_enc_h264_poc2_bound(100u, 120u) == 120u, "bound(100, 120)");
   CHECK(vcore_enc_h264_poc2_host_bytes(100u, 1000u) == 266u,
         "host_bytes(100, 1000)");
   CHECK(vcore_enc_h264_poc2_bound(0xFFFFFFFFu, 0xFFFFFFFFu) == 0xFFFFFFFFu,
         "bound is computed in 64 bits");
}

/* ---- 10. 入参为空 ---- */

static void
test_null_args(void)
{
   const VENC_RC_CFG cfg = cfg_cbr_1080p();
   struct vcore_enc_rc rc;
   struct vcore_enc_rc_frame f;
   VENC_RC_RESULT r;
   VENC_RC_ERROR err;

   vcore_enc_rc_reset(&rc);
   memset(&f, 0, sizeof(f));
   memset(&r, 0, sizeof(r));
   vcore_enc_rc_reset(NULL);
   vcore_enc_rc_frame_reset(NULL);
   CHECK(!vcore_enc_rc_configured(NULL), "configured(NULL) is false");
   CHECK(!vcore_enc_rc_progress(NULL, NULL, NULL), "progress(NULL) is false");
   CHECK(!vcore_enc_rc_skip(NULL), "skip(NULL) is false");
   CHECK(vcore_enc_rc_configure(NULL, &cfg, &err) == VCORE_ENC_RC_INPUT &&
            err_is(&err, VENC_RC_REJ_INPUT, "rc"),
         "configure(NULL rc)");
   CHECK(vcore_enc_rc_configure(&rc, NULL, &err) == VCORE_ENC_RC_INPUT &&
            err_is(&err, VENC_RC_REJ_INPUT, "cfg") && !rc.configured,
         "configure(NULL cfg)");
   CHECK(vcore_enc_rc_frame_start(NULL, &f, VENC_RC_FRAME_I, &err) ==
            VCORE_ENC_RC_INPUT,
         "frame_start(NULL rc)");
   CHECK(vcore_enc_rc_frame_start(&rc, NULL, VENC_RC_FRAME_I, &err) ==
            VCORE_ENC_RC_INPUT,
         "frame_start(NULL frame)");
   CHECK(vcore_enc_rc_reencode(&rc, &f, NULL, &err) == VCORE_ENC_RC_INPUT &&
            err_is(&err, VENC_RC_REJ_INPUT, "result"),
         "reencode(NULL result)");
   CHECK(vcore_enc_rc_frame_end(&rc, &f, NULL, 0u, &err) == VCORE_ENC_RC_INPUT &&
            err_is(&err, VENC_RC_REJ_INPUT, "result"),
         "frame_end(NULL result)");
   CHECK(vcore_enc_rc_frame_end(NULL, &f, &r, 0u, NULL) == VCORE_ENC_RC_INPUT,
         "frame_end(NULL rc) with NULL err");
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);

   test_configure();
   test_not_configured();
   test_cbr_sequence();
   test_board_reencode();
   test_reencode_rejected();
   test_frame_end();
   test_skip();
   test_progress();
   test_poc2();
   test_null_args();

   if (g_fail) {
      printf("rkvcore_encode: %d check(s) failed (%d passed)\n", g_fail, g_pass);
      return 1;
   }
   printf("rkvcore_encode: all %d checks passed\n", g_pass);
   return 0;
}
