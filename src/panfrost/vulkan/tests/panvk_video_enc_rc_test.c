/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频编码码率控制的主机单测（panvk_video_enc_rc.c）：应用的码率参数换算成编码库的
 * 配置，以及 CONTROL 记录、帧开始、帧结束与重编、失败的帧四个接点。
 *
 * 会话用最小的对象：struct panvk_video_session 只填 enc（一个
 * struct panvk_video_enc_session），码率状态取码率规则的初值（DEFAULT 与
 * VENC_RC_CQP_DEFAULT_QP），队列为 NULL。接点在没有绑定工作线程的队列时不判定线程，
 * 所以这里不需要建设备与队列；编码锁由调用方持，本文件不取。
 *
 * 入参照 venc_rc_test.c 的序列用例（同一内容模型：QP 每小 6 位数翻倍、I 帧是同复杂度
 * P 帧的 5 倍、1080p 与复杂度 5000 的 P 帧约 5.7 万位）与它的开发板实测用例
 * （d3d12probe 1920×1080、4 Mbit/s、30 帧/秒、GOP 60 的 H.264：首遍 1,467,872 字节、
 * avg_qp 34，重编后帧 QP 24 → 33）。
 *
 * 用例：
 *   1. 参考脚本第 8 节的九例：六例的换算结果逐字段（DEFAULT、DISABLED 没有配置，
 *      CBR 4 Mbit/s 30/1 GOP 60、VBR 4/6 Mbit/s 30000/1001、CBR 2 Mbit/s GOP 0），
 *      三例的拒绝原因与字段（码率 999、峰值小于平均、分母 70000）。
 *   2. useMinQp、useMaxQp 两条路径（I 与 P 分别写）、超界的 QP、下限大于上限。
 *   3. 虚拟缓冲只记日志（配置里的 BufferMs 仍为 0）；层数不是 1 与表外的模式被拒。
 *   4. DISABLED 的 constantQp 0、51、52、-1 与帧类型的未定值 3。
 *   5. DEFAULT 回 26；模型没有初值时被拒；CONTROL 的配置与模式不成套时被拒；
 *      初始化被拒时会话保持原状态（这一例从 DEFAULT 起步，还没有模型）；会话已有
 *      可用模型时初始化被拒整份回退（模型、参数与本帧的进度，下一帧的决定与那条
 *      合法 CONTROL 之后完全相同）。
 *   6. 两条 60 帧的序列（CBR 4 Mbit/s 30/1 GOP 60、VBR 4/6 Mbit/s 30000/1001 GOP 60）
 *      与直接调编码库的同一配置逐帧对照（帧 QP、目标位数、QP 上下限、比例与序号）。
 *   7. 重编一次、不再重编（最多两遍）与不重编；重编之后交第二遍的结果。
 *   8. 前置的外部编码字节数按 8 位计入位数（与库拿到加上去的位数时逐帧相同）。
 *   9. 失败的帧不进帧结束：skip 之后帧结束被拒，下一帧的决定与"那一帧不存在"相同。
 *   10. RESET 之后回 DEFAULT 与 26。
 *   11. 拒绝原因按实际原因分桶后每桶各一例：换算的码率状态与配置出参为空、会话为空、
 *      会话没有编码状态、CONTROL 的录制状态为空、帧开始的 qp 与 frame 出参为空、
 *      帧结束的结果为空、重编的结果与 qp 出参为空。CONFIG 一侧其余桶在 1～3 里各一例
 *      （minQp 与 maxQp 各一例、帧率的分子 0 与分母 0、分母过大、帧率小于 1 帧/秒各
 *      一例）。
 */

/* 会话对象的结构在 panvk_video.h 的实现段里，看它要先打开
 * PANVK_VIDEO_DEVICE_IMPL（与 panvk_video_enc_queue_test.c 同一做法）。 */
// 文档：VID-VKV-ENC
#define PANVK_VIDEO_DEVICE_IMPL 1

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "venc_rc.h"

#include "panvk_video.h"
#include "panvk_video_enc.h"

static int failures;

#define CHECK(cond)                                                    \
   do {                                                                \
      if (!(cond)) {                                                   \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         failures++;                                                   \
      }                                                                \
   } while (0)

#define CHECK_EQ(name, got, want)                                      \
   do {                                                                \
      int64_t got_ = (int64_t)(got);                                   \
      int64_t want_ = (int64_t)(want);                                 \
      if (got_ != want_) {                                             \
         printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__,        \
                __LINE__, name, (long long)got_, (long long)want_);    \
         failures++;                                                   \
      }                                                                \
   } while (0)

/* ------------------------------------------------------------------ */
/* 最小的会话                                                          */
/* ------------------------------------------------------------------ */

struct test_session {
   struct panvk_video_session session;
   struct panvk_video_enc_session enc;
};

static struct test_session g_session;

/* 会话只填编码状态与码率初值，其余全 0（没有设备、队列与视频对象）。 */
static struct panvk_video_session *
session_reset (void)
{
   memset(&g_session, 0, sizeof(g_session));
   g_session.enc.rc.mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   g_session.enc.rc.qp = VENC_RC_CQP_DEFAULT_QP;
   g_session.session.enc = &g_session.enc;
   return &g_session.session;
}

/* 录制时填的那份码率状态：CBR 与 VBR 的取值由调用方改。 */
static void
record_cbr (struct panvk_video_enc_rc_state *rc)
{
   memset(rc, 0, sizeof(*rc));
   rc->mode = PANVK_VIDEO_ENC_RC_CBR;
   rc->layer_count = 1u;
   rc->average_bitrate = 4000000u;
   rc->peak_bitrate = 4000000u;
   rc->frame_rate_num = 30u;
   rc->frame_rate_den = 1u;
   rc->gop_length = 60u;
   rc->idr_period = 60u;
}

/* 换算一次并把拒绝的三项一起核掉：返回值、原因码与字段名；zeroed 非 0 时另核
 * 配置是否全 0。 */
static void
check_refuse_at (int line, enum panvk_video_enc_rc_cfg_result got,
                 const VENC_RC_ERROR *err, uint32_t code, const char *field,
                 uint64_t value, const VENC_RC_CFG *cfg, int zeroed)
{
   const uint8_t *bytes = (const uint8_t *)cfg;
   int nonzero = 0;
   size_t i;

   if (got != PANVK_VIDEO_ENC_RC_CFG_REJECTED || err->Code != code ||
       err->Value != value || err->Field == NULL ||
       strcmp(err->Field, field) != 0) {
      printf("FAIL %s:%d: got %s field %s value %llu, want %s field %s value "
             "%llu\n",
             __FILE__, line,
             got == PANVK_VIDEO_ENC_RC_CFG_REJECTED ? "rejected"
                : got == PANVK_VIDEO_ENC_RC_CFG_MODEL ? "model" : "fixed qp",
             err->Field != NULL ? err->Field : "(null)",
             (unsigned long long)err->Value, venc_rc_reason_name(code), field,
             (unsigned long long)value);
      failures++;
   }

   /* 本驱动自己拒绝时配置全 0（录制一侧按错误位处理，不把半份值写进记录）；
    * 库的 check_config 拒绝时配置是换算完的整份，只是库不收。 */
   if (zeroed != 0) {
      for (i = 0; i < sizeof(*cfg); i++)
         nonzero |= bytes[i];
      if (nonzero != 0) {
         printf("FAIL %s:%d: the rejected configuration is not zeroed\n",
                __FILE__, line);
         failures++;
      }
   }
}

/* 换算一次都要核：宽高与 QP 差的固定项，其余由调用方核。 */
static void
check_cfg_common (int line, const VENC_RC_CFG *cfg, uint32_t width,
                  uint32_t height)
{
   if (cfg->Width != width || cfg->Height != height ||
       cfg->QpInit != VENC_RC_QP_AUTO || cfg->QpDeltaIp != 2u ||
       cfg->BufferMs != 0u) {
      printf("FAIL %s:%d: width %u height %u qp_init %d qp_delta_ip %u "
             "buffer_ms %u\n", __FILE__, line, (unsigned)cfg->Width,
             (unsigned)cfg->Height, (int)cfg->QpInit,
             (unsigned)cfg->QpDeltaIp, (unsigned)cfg->BufferMs);
      failures++;
   }
}

#define CHECK_REFUSE(got, err, code, field, value, cfg) \
   check_refuse_at(__LINE__, (got), (err), (code), (field), (value), (cfg), 1)
/* 库的 check_config 拒绝：配置已换算完，不作全 0 的要求。 */
#define CHECK_REFUSE_LIB(got, err, code, field, value, cfg) \
   check_refuse_at(__LINE__, (got), (err), (code), (field), (value), (cfg), 0)
#define CHECK_CFG_COMMON(cfg, w, h) check_cfg_common(__LINE__, (cfg), (w), (h))

/* ------------------------------------------------------------------ */
/* 1～3：换算                                                          */
/* ------------------------------------------------------------------ */

static void
test_cfg (void)
{
   struct panvk_video_enc_rc_state rc;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   enum panvk_video_enc_rc_cfg_result got;

   /* 每一例都从同一份 CBR 记录出发，只改要比对的字段；配置先填成垃圾。 */
   record_cbr(&rc);
   memset(&cfg, 0xAA, sizeof(cfg));
   memset(&err, 0xAA, sizeof(err));

   /* 1：DEFAULT 与 DISABLED 不进库的模型，没有配置。 */
   rc.mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_FIXED_QP);
   CHECK(cfg.Mode == 0u && cfg.TargetBps == 0u && cfg.FpsNum == 0u);

   record_cbr(&rc);
   rc.mode = PANVK_VIDEO_ENC_RC_DISABLED;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_FIXED_QP);
   CHECK(cfg.Mode == 0u && cfg.TargetBps == 0u && cfg.FpsNum == 0u);

   /* 2：CBR 4 Mbit/s、30/1、GOP 60（脚本第 8 节的第 3 例）。 */
   record_cbr(&rc);
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("mode", cfg.Mode, VENC_RC_MODE_CBR);
   CHECK_EQ("target_bps", cfg.TargetBps, 4000000u);
   CHECK_EQ("peak_bps", cfg.PeakBps, 0u);
   CHECK_EQ("fps_num", cfg.FpsNum, 30u);
   CHECK_EQ("fps_den", cfg.FpsDen, 1u);
   CHECK_EQ("gop_len", cfg.GopLen, 60u);
   CHECK_EQ("qp_min_i", cfg.QpMinI, 10u);
   CHECK_EQ("qp_min_p", cfg.QpMinP, 10u);
   CHECK_EQ("qp_max_i", cfg.QpMaxI, 51u);
   CHECK_EQ("qp_max_p", cfg.QpMaxP, 51u);
   CHECK_CFG_COMMON(&cfg, 1920u, 1080u);

   /* 3：VBR 4 Mbit/s 平均、6 Mbit/s 峰值、30000/1001（第 4 例）。 */
   record_cbr(&rc);
   rc.mode = PANVK_VIDEO_ENC_RC_VBR;
   rc.peak_bitrate = 6000000u;
   rc.frame_rate_num = 30000u;
   rc.frame_rate_den = 1001u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("mode", cfg.Mode, VENC_RC_MODE_PEAK_VBR);
   CHECK_EQ("target_bps", cfg.TargetBps, 4000000u);
   CHECK_EQ("peak_bps", cfg.PeakBps, 6000000u);
   CHECK_EQ("fps_num", cfg.FpsNum, 30000u);
   CHECK_EQ("fps_den", cfg.FpsDen, 1001u);
   CHECK_EQ("gop_len", cfg.GopLen, 60u);
   CHECK_CFG_COMMON(&cfg, 1920u, 1080u);

   /* 4：CBR 2 Mbit/s、GOP 0（只有首帧是 I 帧，第 5 例）。 */
   record_cbr(&rc);
   rc.average_bitrate = 2000000u;
   rc.gop_length = 0u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("target_bps", cfg.TargetBps, 2000000u);
   CHECK_EQ("gop_len", cfg.GopLen, 0u);
   CHECK_CFG_COMMON(&cfg, 1920u, 1080u);

   /* 5：码率 999（第 6 例）、峰值小于平均（第 7 例）、分母 70000（第 8 例）、
    * 码率 800,000,001（第 9 例）。 */
   record_cbr(&rc);
   rc.average_bitrate = 999u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_BITRATE, "averageBitrate", 999u, &cfg);

   record_cbr(&rc);
   rc.mode = PANVK_VIDEO_ENC_RC_VBR;
   rc.peak_bitrate = 3000000u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_PEAK, "maxBitrate", 3000000u, &cfg);

   record_cbr(&rc);
   rc.frame_rate_den = 70000u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_FPS, "frameRateDenominator", 70000u,
                &cfg);

   record_cbr(&rc);
   rc.average_bitrate = 800000001u;
   rc.peak_bitrate = 800000001u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_BITRATE, "averageBitrate", 800000001u,
                &cfg);

   /* 6：帧率的三项（分子 0、分母 0、帧率小于 1 帧/秒）。 */
   record_cbr(&rc);
   rc.frame_rate_num = 0u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_FPS, "frameRateNumerator", 0u, &cfg);

   record_cbr(&rc);
   rc.frame_rate_den = 0u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_FPS, "frameRateDenominator", 0u, &cfg);

   record_cbr(&rc);
   rc.frame_rate_num = 15u;
   rc.frame_rate_den = 30u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_FPS, "frameRateNumerator", 15u, &cfg);

   /* 7：层数不是 1（能力报的 maxRateControlLayers 是 1）与表外的模式。 */
   record_cbr(&rc);
   rc.layer_count = 2u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_INPUT, "layerCount", 2u, &cfg);

   record_cbr(&rc);
   rc.mode = (enum panvk_video_enc_rc_mode)4; /* 四种模式之外的取值 */
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_MODE, "rateControlMode", 4u, &cfg);

   /* 8：空指针是驱动自己的一致性，仍按拒绝处理（两项各一例）。 */
   got = panvk_video_enc_rc_cfg(NULL, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_INPUT, "rc", 0u, &cfg);

   record_cbr(&rc);
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, NULL, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_REJECTED);
   CHECK_EQ("cfg missing code", err.Code, VENC_RC_REJ_INPUT);
   CHECK_EQ("cfg missing value", err.Value, 0u);
   CHECK(err.Field != NULL && strcmp(err.Field, "cfg") == 0);

   /* 9：虚拟缓冲只有库的低延迟模式用：写了配置里的 BufferMs 仍为 0。 */
   record_cbr(&rc);
   rc.virtual_buffer_ms = 100u;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("buffer_ms", cfg.BufferMs, 0u);
}

static void
test_cfg_qp (void)
{
   struct panvk_video_enc_rc_state rc;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   enum panvk_video_enc_rc_cfg_result got;

   /* 1：两条路径都给了：I 与 P 分别写。 */
   record_cbr(&rc);
   rc.use_min_qp = true;
   rc.min_qp_i = 20;
   rc.min_qp_p = 22;
   rc.use_max_qp = true;
   rc.max_qp_i = 40;
   rc.max_qp_p = 45;
   got = panvk_video_enc_rc_cfg(&rc, 1280u, 720u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("qp_min_i", cfg.QpMinI, 20u);
   CHECK_EQ("qp_min_p", cfg.QpMinP, 22u);
   CHECK_EQ("qp_max_i", cfg.QpMaxI, 40u);
   CHECK_EQ("qp_max_p", cfg.QpMaxP, 45u);
   CHECK_CFG_COMMON(&cfg, 1280u, 720u);

   /* 2：只给下限：上限取库的缺省 51。 */
   record_cbr(&rc);
   rc.use_min_qp = true;
   rc.min_qp_i = 20;
   rc.min_qp_p = 22;
   got = panvk_video_enc_rc_cfg(&rc, 1280u, 720u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("qp_min_i", cfg.QpMinI, 20u);
   CHECK_EQ("qp_min_p", cfg.QpMinP, 22u);
   CHECK_EQ("qp_max_i", cfg.QpMaxI, 51u);
   CHECK_EQ("qp_max_p", cfg.QpMaxP, 51u);

   /* 3：只给上限：下限取库的缺省 10。 */
   record_cbr(&rc);
   rc.use_max_qp = true;
   rc.max_qp_i = 40;
   rc.max_qp_p = 45;
   got = panvk_video_enc_rc_cfg(&rc, 1280u, 720u, &cfg, &err);
   CHECK(got == PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK_EQ("qp_min_i", cfg.QpMinI, 10u);
   CHECK_EQ("qp_min_p", cfg.QpMinP, 10u);
   CHECK_EQ("qp_max_i", cfg.QpMaxI, 40u);
   CHECK_EQ("qp_max_p", cfg.QpMaxP, 45u);

   /* 4：超界的 QP 与"未定"的负值，写出的是哪一项。 */
   record_cbr(&rc);
   rc.use_min_qp = true;
   rc.min_qp_i = 52;
   rc.min_qp_p = 10;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_QP, "minQp.qpI", 52u, &cfg);

   record_cbr(&rc);
   rc.use_min_qp = true;
   rc.min_qp_i = 10;
   rc.min_qp_p = -1;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_QP, "minQp.qpP",
                (uint64_t)(int64_t)-1, &cfg);

   record_cbr(&rc);
   rc.use_max_qp = true;
   rc.max_qp_i = 40;
   rc.max_qp_p = 60;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE(got, &err, VENC_RC_REJ_QP, "maxQp.qpP", 60u, &cfg);

   /* 5：下限大于上限：库的 check_config 拒绝，字段与取值是库的。 */
   record_cbr(&rc);
   rc.use_min_qp = true;
   rc.min_qp_i = 40;
   rc.min_qp_p = 40;
   rc.use_max_qp = true;
   rc.max_qp_i = 30;
   rc.max_qp_p = 30;
   got = panvk_video_enc_rc_cfg(&rc, 1920u, 1080u, &cfg, &err);
   CHECK_REFUSE_LIB(got, &err, VENC_RC_REJ_QP, "qp_min_i", 40u, &cfg);
}

/* ------------------------------------------------------------------ */
/* 4～5：CONTROL 与两种固定 QP 的模式                                  */
/* ------------------------------------------------------------------ */

static void
test_control (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   struct panvk_video_enc_rc_state *rc = &g_session.enc.rc;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   VENC_RC_ERROR lib_err;
   uint32_t qp = 99u;
   VENC_RC_FRAME *frame = NULL;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);

   /* 1：配置与模式不成套的两种情形。 */
   CHECK(panvk_video_enc_rc_control(session, &recorded, NULL) == -EINVAL);
   CHECK(rc->mode == PANVK_VIDEO_ENC_RC_DEFAULT);

   recorded.mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == -EINVAL);
   CHECK(rc->mode == PANVK_VIDEO_ENC_RC_DEFAULT);

   /* 2：模型还没有初值时帧开始被拒（模式是 CBR，但 CONTROL 没运行过）。 */
   record_cbr(&recorded);
   rc->mode = PANVK_VIDEO_ENC_RC_CBR;
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == -EINVAL);
   CHECK(frame == NULL);

   /* 3：初始化被拒时会话保持原状态（记录里的码率无效，库的 venc_rc_init 拒绝）。
    * 这一例从 DEFAULT 起步，会话还没有模型，只核得到参数部分与两个标志没有留下被拒
    * 记录的值；"已有可用模型时整份回退"在 test_control_reject_keeps_model 里。 */
   rc->mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   rc->qp = VENC_RC_CQP_DEFAULT_QP;
   memset(&cfg, 0, sizeof(cfg));
   cfg.Mode = VENC_RC_MODE_CBR;
   cfg.TargetBps = 999u;
   cfg.FpsNum = 30u;
   cfg.FpsDen = 1u;
   cfg.QpInit = VENC_RC_QP_AUTO;
   cfg.QpMaxI = 51u;
   cfg.QpMaxP = 51u;
   cfg.Width = 1920u;
   cfg.Height = 1080u;
   lib_err.Code = VENC_RC_OK;
   CHECK(venc_rc_check_config(&cfg, &lib_err) == VENC_RC_REJ_BITRATE);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == -EINVAL);
   CHECK(rc->mode == PANVK_VIDEO_ENC_RC_DEFAULT);
   CHECK(rc->qp == VENC_RC_CQP_DEFAULT_QP);
   CHECK(!panvk_video_enc_rc_model_ready(rc));

   /* 4：合法的 CONTROL 之后模型可用。 */
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK(panvk_video_enc_rc_model_ready(rc));
   CHECK_EQ("mode", (int64_t)rc->mode, PANVK_VIDEO_ENC_RC_CBR);
   CHECK_EQ("average_bitrate", rc->average_bitrate, 4000000u);

   /* 同一份记录再运行一次：模型重新写初值，第一帧的决定与第一次相同。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK(frame != NULL);
   CHECK_EQ("first frame qp", qp, frame->Qp);
   CHECK(panvk_video_enc_rc_skip(session, "test") == 0);
}

/*
 * CONTROL 被拒时整份回退：会话已有一个可用的模型，来一条 venc_rc_init 被拒的
 * CONTROL 之后，参数、模型与本帧的进度都保持调用前的样子，下一帧的决定与那条合法
 * CONTROL 之后完全相同。test_control 第 3 例从 DEFAULT 起步（还没有模型），测不到
 * 这一条。
 */
static void
test_control_reject_keeps_model (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   struct panvk_video_enc_rc_state next_record;
   VENC_RC_CFG cfg;
   VENC_RC_CFG bad;
   VENC_RC_ERROR err;
   VENC_RC_ERROR lib_err;
   VENC_RC_RESULT result;
   VENC_RC_FRAME *frame = NULL;
   uint32_t qp = 0u;
   uint32_t qp_ok;
   int64_t target_ok;

   /* 1：一条合法 CONTROL（CBR 4 Mbit/s、30 帧/秒、GOP 60）之后模型可用；首帧的决定
    * 即之后的参照。skip 结束本帧但不推进模型，与"这一帧不存在"相同。 */
   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK(panvk_video_enc_rc_model_ready(&g_session.enc.rc));
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK(frame != NULL);
   qp_ok = qp;
   target_ok = frame->TargetBits;
   CHECK(panvk_video_enc_rc_skip(session, "test") == 0);

   /* 2：再来一条 CONTROL：记录是另一条 CBR（2 Mbit/s、GOP 30），配置的码率被库拒
    * （venc_rc_init 在写状态之前返回）。 */
   record_cbr(&next_record);
   next_record.average_bitrate = 2000000u;
   next_record.peak_bitrate = 2000000u;
   next_record.gop_length = 30u;
   memset(&bad, 0, sizeof(bad));
   bad.Mode = VENC_RC_MODE_CBR;
   bad.TargetBps = 999u;
   bad.FpsNum = 30u;
   bad.FpsDen = 1u;
   bad.QpInit = VENC_RC_QP_AUTO;
   bad.QpMaxI = 51u;
   bad.QpMaxP = 51u;
   bad.Width = 1920u;
   bad.Height = 1080u;
   lib_err.Code = VENC_RC_OK;
   CHECK(venc_rc_check_config(&bad, &lib_err) == VENC_RC_REJ_BITRATE);
   CHECK(panvk_video_enc_rc_control(session, &next_record, &bad) == -EINVAL);

   /* 3：模型与参数回到那条合法 CONTROL 的样子，不是被拒的那条记录的 2 Mbit/s。 */
   CHECK(panvk_video_enc_rc_model_ready(&g_session.enc.rc));
   CHECK_EQ("mode after rejected CONTROL", (int64_t)g_session.enc.rc.mode,
            PANVK_VIDEO_ENC_RC_CBR);
   CHECK_EQ("average_bitrate after rejected CONTROL",
            g_session.enc.rc.average_bitrate, 4000000u);
   CHECK_EQ("gop_length after rejected CONTROL", g_session.enc.rc.gop_length, 60u);

   /* 4：下一帧的决定与那条合法 CONTROL 之后的第一帧完全相同：QP 与参考位数。 */
   frame = NULL;
   qp = 99u;
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK(frame != NULL);
   if (frame == NULL)
      return;
   CHECK_EQ("qp after rejected CONTROL", qp, qp_ok);
   CHECK_EQ("frame qp after rejected CONTROL", frame->Qp, qp_ok);
   CHECK_EQ("target after rejected CONTROL", frame->TargetBits, target_ok);

   /* 5：本帧已经开始时被拒的 CONTROL 也不清掉本帧的进度（整份回退含"本帧已开始"），
    * 帧结束仍能交结果。 */
   session = session_reset();
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK(panvk_video_enc_rc_frame_started(&g_session.enc.rc));
   CHECK(panvk_video_enc_rc_control(session, &next_record, &bad) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_started(&g_session.enc.rc));
   memset(&result, 0, sizeof(result));
   result.FrameBits = 866666u;
   result.QpSum = qp * 8160u;
   result.QpBlocks = 8160u;
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);
}

/* 在会话上编一帧并交结果：帧 QP 乘 8160 个块作 QP 和。 */
static void
rebuild_frame (struct panvk_video_session *session, uint32_t frame_type,
               uint64_t frame_bits)
{
   VENC_RC_FRAME *frame = NULL;
   VENC_RC_RESULT result;
   uint32_t qp = 0u;

   CHECK(panvk_video_enc_rc_frame_start(session, frame_type, 0, &qp, &frame) ==
         0);
   memset(&result, 0, sizeof(result));
   result.FrameBits = frame_bits;
   result.QpSum = (uint64_t)qp * 8160u;
   result.QpBlocks = 8160u;
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);
}

/*
 * 改码率的 CONTROL 在原有模型上重建，保留 I 帧附加修正：CBR 4 Mbit/s、1080p、GOP 60
 * 编 IDR（开发板实测 d3d12probe 的 H.264 IDR 11,742,976 位）与一个 P 帧（200000
 * 位），附加修正截到 256；改 2 Mbit/s 的 CONTROL 之后模型里仍是 256，其余与直接
 * 按新配置写初值的模型相同（期望值由 venc_rc_ref.py 的 reinit_state 算出）。会话
 * 先经 DEFAULT 的 CONTROL 去掉模型时，再来的 CBR 按新序列写初值，附加修正为 0。
 */
static void
test_control_rebuild_keeps_next_i_ratio (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_STATE *model = (VENC_RC_STATE *)g_session.enc.rc.model;
   VENC_RC_STATE fresh;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   rebuild_frame(session, VENC_FRAME_IDR, 11742976u);
   rebuild_frame(session, VENC_FRAME_P, 200000u);
   CHECK_EQ("NextIRatio before the change", model->NextIRatio, 256);

   recorded.average_bitrate = 2000000u;
   recorded.peak_bitrate = 2000000u;
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK(panvk_video_enc_rc_model_ready(&g_session.enc.rc));
   CHECK_EQ("NextIRatio after the change", model->NextIRatio, 256);
   CHECK_EQ("FirstFrame after the change", model->FirstFrame, 1u);
   memset(&fresh, 0, sizeof(fresh));
   CHECK(venc_rc_init(&cfg, &fresh, NULL) == VENC_RC_OK);
   fresh.NextIRatio = 256;
   CHECK(memcmp(model, &fresh, sizeof(fresh)) == 0);

   /* 经 DEFAULT 去掉模型之后再开 CBR：没有可沿用的模型，附加修正从 0 起。 */
   recorded.mode = PANVK_VIDEO_ENC_RC_DEFAULT;
   CHECK(panvk_video_enc_rc_control(session, &recorded, NULL) == 0);
   CHECK(!panvk_video_enc_rc_model_ready(&g_session.enc.rc));
   recorded.mode = PANVK_VIDEO_ENC_RC_CBR;
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK_EQ("NextIRatio after DEFAULT", model->NextIRatio, 0);
}

/*
 * 每个原因桶各一例：拒绝与失败按实际原因分开之后，每种原因都要走到一次，日志才有
 * 机会写出各自的字段与取值。这一组是空指针与会话缺失的桶；CONFIG 一侧的桶在
 * test_cfg 与 test_cfg_qp 里各一例。本测试没有捕获日志的口，断言的是拒绝本身。
 */
static void
test_refuse_entries (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   VENC_RC_RESULT result;
   VENC_RC_FRAME *frame = (VENC_RC_FRAME *)(void *)1;
   uint32_t qp = 0u;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   memset(&result, 0, sizeof(result));

   /* 1：会话为空（四个接点各一次）。 */
   CHECK(panvk_video_enc_rc_control(NULL, &recorded, &cfg) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_start(NULL, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_end(NULL, &result, 0u) == -EINVAL);
   CHECK(panvk_video_enc_rc_reencode(NULL, &result, &qp) == -EINVAL);
   CHECK(panvk_video_enc_rc_skip(NULL, "test") == -EINVAL);

   /* 2：CONTROL 的录制状态为空。 */
   CHECK(panvk_video_enc_rc_control(session, NULL, &cfg) == -EINVAL);

   /* 3：帧开始的 qp 与 frame 出参为空。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, NULL,
                                        &frame) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp, NULL) ==
         -EINVAL);

   /* 4：帧结束与重编的结果为空、重编的 qp 出参为空。 */
   CHECK(panvk_video_enc_rc_frame_end(session, NULL, 0u) == -EINVAL);
   CHECK(panvk_video_enc_rc_reencode(session, NULL, &qp) == -EINVAL);
   CHECK(panvk_video_enc_rc_reencode(session, &result, NULL) == -EINVAL);

   /* 5：会话没有编码状态（解码会话与已拆的会话都是 enc 为空）。 */
   g_session.session.enc = NULL;
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == -EINVAL);
   CHECK(panvk_video_enc_rc_reencode(session, &result, &qp) == -EINVAL);
   CHECK(panvk_video_enc_rc_skip(session, "test") == -EINVAL);
}

static void
test_fixed_qp (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state *rc = &g_session.enc.rc;
   VENC_RC_RESULT result;
   uint32_t qp = 99u;
   VENC_RC_FRAME *frame = (VENC_RC_FRAME *)(void *)1;

   memset(&result, 0, sizeof(result));

   /* 1：DEFAULT 回会话的固定 QP 26，没有本帧的决定。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("default qp", qp, VENC_RC_CQP_DEFAULT_QP);
   CHECK_EQ("default qp", qp, 26u);
   CHECK(frame == NULL);
   /* 没有模型：帧结束、重编与 skip 都不做事也不报错。 */
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);
   CHECK(panvk_video_enc_rc_reencode(session, &result, &qp) == 0);
   CHECK(panvk_video_enc_rc_skip(session, "test") == 0);

   /* 2：DISABLED 的 constantQp：0 与 51 收，52 与 -1 拒。 */
   rc->mode = PANVK_VIDEO_ENC_RC_DISABLED;
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("constant qp 0", qp, 0u);
   CHECK(frame == NULL);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 51, &qp,
                                        &frame) == 0);
   CHECK_EQ("constant qp 51", qp, 51u);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 52, &qp,
                                        &frame) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, -1, &qp,
                                        &frame) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);

   /* 3：帧类型的未定值（3）与表外的模式都被拒。 */
   CHECK(panvk_video_enc_rc_frame_start(session, 3u, 26, &qp, &frame) ==
         -EINVAL);
   rc->mode = (enum panvk_video_enc_rc_mode)9;
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_P, 26, &qp,
                                        &frame) == -EINVAL);

   /* 4：空指针按拒绝处理。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_P, 26, NULL,
                                        &frame) == -EINVAL);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_P, 26, &qp, NULL) ==
         -EINVAL);
   CHECK(panvk_video_enc_rc_frame_end(session, NULL, 0u) == -EINVAL);
   CHECK(panvk_video_enc_rc_reencode(session, NULL, &qp) == -EINVAL);
}

/* ------------------------------------------------------------------ */
/* 6～8：60 帧的序列、重编、前置字节                                   */
/* ------------------------------------------------------------------ */

/*
 * 一帧的实际位数：与 venc_rc_test.c 的序列用例同一内容模型（QP 每小 6 位数翻倍、
 * I 帧是同复杂度 P 帧的 5 倍），1080p、复杂度 5000 的 P 帧约 5.7 万位。
 */
static const uint64_t pow6[6] = { 256u, 287u, 323u, 362u, 406u, 456u };

static uint64_t
model_bits (uint32_t qp, uint32_t type, uint64_t complexity)
{
   uint32_t e = 51u - qp;
   uint64_t v = (complexity * pow6[e % 6u]) << (e / 6u);

   v >>= 8;
   if (type == VENC_RC_FRAME_I)
      v *= 5u;
   return v;
}

/* 一条 60 帧序列的一行：帧 QP、目标位数与实际的位数。 */
struct seq_row {
   uint32_t qp;
   int64_t target;
   uint64_t bits;
};

/* 记录里的帧类型：GOP 60 时第 0 帧是 IDR，其余是 P。 */
static uint32_t
seq_frame_type (uint32_t index)
{
   return index == 0u ? VENC_FRAME_IDR : VENC_FRAME_P;
}

/* 一条 60 帧的序列：本驱动的接点运行一遍，直接调编码库的同一配置运行一遍，逐帧对照。
 * 两边的实际位数用同一内容模型，帧结束时也带同样的 QP 和与块数。 */
static void
check_sequence (const char *name, const struct panvk_video_enc_rc_state *recorded,
                const VENC_RC_CFG *cfg)
{
   static struct seq_row rows[60];
   static VENC_RC_STATE lib_state;
   struct panvk_video_session *session = session_reset();
   VENC_RC_FRAME lib_frame;
   VENC_RC_RESULT result;
   VENC_RC_FRAME *frame = NULL;
   uint32_t qp = 0u;
   uint32_t i;
   uint32_t mbs;

   CHECK(panvk_video_enc_rc_control(session, recorded, cfg) == 0);
   CHECK(venc_rc_init(cfg, &lib_state, NULL) == VENC_RC_OK);
   mbs = lib_state.Mbs16;

   for (i = 0u; i < 60u; i++) {
      uint32_t type = seq_frame_type(i);
      uint32_t rc_type = venc_frame_rc_type(type);

      CHECK(panvk_video_enc_rc_frame_start(session, type, 0, &qp, &frame) == 0);
      CHECK(venc_rc_frame_start(&lib_state, rc_type, &lib_frame, NULL) ==
            VENC_RC_OK);

      if (frame == NULL || qp != lib_frame.Qp ||
          frame->TargetBits != lib_frame.TargetBits ||
          frame->QpMin != lib_frame.QpMin ||
          frame->QpMax != lib_frame.QpMax ||
          frame->RcEnable != lib_frame.RcEnable ||
          frame->FrameType != lib_frame.FrameType ||
          frame->FrameIndex != lib_frame.FrameIndex ||
          frame->Ratio != lib_frame.Ratio ||
          frame->CurScaleQp != lib_frame.CurScaleQp ||
          frame->NextIRatio != lib_frame.NextIRatio ||
          frame->Penalty != lib_frame.Penalty) {
         printf("FAIL %s: frame %u differs from the encoder library: qp %u "
                "target %lld frame type %u index %u\n",
                name, i, qp, (long long)(frame != NULL ? frame->TargetBits : 0),
                frame != NULL ? frame->FrameType : 0u,
                frame != NULL ? frame->FrameIndex : 0u);
         failures++;
         return;
      }

      rows[i].qp = qp;
      rows[i].target = frame->TargetBits;
      rows[i].bits = model_bits(qp, rc_type, 5000u);

      /* 前置的外部编码字节数这一条序列用 0；帧结束传入的位数两边相同。 */
      result.FrameBits = rows[i].bits;
      result.QpSum = qp * mbs;
      result.QpBlocks = mbs;
      CHECK(venc_rc_frame_end(&lib_state, &lib_frame, &result, NULL) ==
            VENC_RC_OK);
      CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);
   }

   /* 60 帧的位数和贴住码率预算（4 Mbit/s、30 帧/秒时 60 帧是 8,000,000 位），
    * 与库的测试用例对 2 Mbit/s 核的同一条性质相同：相差不超过 10%。 */
   if (cfg->TargetBps == 4000000u && cfg->FpsNum == 30u && cfg->FpsDen == 1u) {
      uint64_t total = 0u;

      for (i = 0u; i < 60u; i++)
         total += rows[i].bits;
      if (total * 10u < 8000000ull * 9u || total * 10u > 8000000ull * 11u) {
         printf("FAIL %s: %llu bits in 60 frames, the budget of 4 Mbit/s at "
                "30 frames per second is 8,000,000\n",
                name, (unsigned long long)total);
         failures++;
      }
   }
}

static void
test_sequences (void)
{
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;

   /* 1：开发板实测的同一配置（1920×1080、4 Mbit/s、30 帧/秒、GOP 60）。 */
   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   check_sequence("CBR 4 Mbit/s 30/1 GOP 60", &recorded, &cfg);

   /* 2：峰值受限的 VBR、分数帧率 30000/1001、1080p。 */
   record_cbr(&recorded);
   recorded.mode = PANVK_VIDEO_ENC_RC_VBR;
   recorded.average_bitrate = 4000000u;
   recorded.peak_bitrate = 6000000u;
   recorded.frame_rate_num = 30000u;
   recorded.frame_rate_den = 1001u;
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   check_sequence("VBR 4/6 Mbit/s 30000/1001 GOP 60", &recorded, &cfg);
}

/*
 * 单帧超标重编：第一遍的位数用开发板实测 d3d12probe venc_h264_cbr 的取值
 * （1920×1080、4 Mbit/s、30 帧/秒、GOP 60：1,467,872 字节、avg_qp 34），重编后的
 * 帧 QP 与 venc_rc_test.c 的同一用例相同（24 → 33）。另核不再重编（最多两遍）、
 * 不超标时不重编。
 */
static void
test_reencode (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   VENC_RC_RESULT result;
   VENC_RC_FRAME *frame = NULL;
   uint32_t qp = 0u;
   uint32_t mbs = 120u * 68u; /* 1920×1080 的 16×16 宏块数 */
   uint32_t qp_second;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);

   /* 1：首帧 QP 24（库对首个 I 帧按目标位数查表的结果），首遍 1,467,872 字节
    * （avg_qp 34）超标，重编后的帧 QP 33。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("first pass qp", qp, 24u);
   result.FrameBits = 1467872ull * 8ull;
   result.QpSum = 34u * mbs;
   result.QpBlocks = mbs;
   CHECK(panvk_video_enc_rc_reencode(session, &result, &qp) == 1);
   CHECK_EQ("reencode qp", qp, 33u);
   CHECK(frame != NULL);
   CHECK_EQ("frame qp", frame->Qp, 33u);
   CHECK_EQ("frame ratio", frame->Ratio, 576);
   CHECK_EQ("frame cur scale qp", frame->CurScaleQp, 2240);

   /* 2：再判一次不重编（最多两遍），QP 不动。 */
   qp_second = qp;
   CHECK(panvk_video_enc_rc_reencode(session, &result, &qp) == 0);
   CHECK_EQ("qp after the second verdict", qp, qp_second);

   /* 3：第二遍 855,557 字节（avg_qp 43）进帧结束，本帧完成。 */
   result.FrameBits = 855557ull * 8ull;
   result.QpSum = 43u * mbs;
   result.QpBlocks = mbs;
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);

   /* 4：之后的 P 帧每帧 2,720 字节，不超标：不重编。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_P, 0, &qp,
                                        &frame) == 0);
   CHECK(frame != NULL);
   CHECK_EQ("frame index", frame->FrameIndex, 1u);
   result.FrameBits = 2720ull * 8ull;
   result.QpSum = (qp + 6u <= 51u ? qp + 6u : 51u) * mbs;
   result.QpBlocks = mbs;
   CHECK(panvk_video_enc_rc_reencode(session, &result, &qp) == 0);
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == 0);
}

/*
 * 前置的外部编码字节数：本驱动把 result 的位数加上 precedingExternallyEncodedBytes
 * × 8 交给库，库拿到的是加上去的位数。两条会话各运行一帧，第二帧的决定相同。
 */
static void
test_preceding_bytes (void)
{
   struct panvk_video_session *session;
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   static VENC_RC_STATE lib_state;
   VENC_RC_FRAME lib_frame;
   VENC_RC_RESULT result;
   VENC_RC_FRAME *frame = NULL;
   uint32_t qp = 0u;
   uint32_t qp_lib = 0u;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);

   /* 本驱动：前置 100 字节，本帧写出 20,000 位。 */
   session = session_reset();
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   result.FrameBits = 20000u;
   result.QpSum = (qp + 2u) * 8160u;
   result.QpBlocks = 8160u;
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 100u) == 0);

   /* 编码库：位数加上 100 × 8 位。 */
   CHECK(venc_rc_init(&cfg, &lib_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&lib_state, VENC_RC_FRAME_I, &lib_frame, NULL) ==
         VENC_RC_OK);
   qp_lib = lib_frame.Qp;
   result.FrameBits = 20000u + 100u * 8u;
   CHECK(venc_rc_frame_end(&lib_state, &lib_frame, &result, NULL) ==
         VENC_RC_OK);
   /* 两边的模型逐字节相同：库拿到的位数含前置的 100 × 8 位。只比第二帧的决定时，
    * 800 位的差可能落在同一个 QP 档里，漏加前置字节也比不出来。 */
   CHECK(memcmp(g_session.enc.rc.model, &lib_state, sizeof(lib_state)) == 0);

   /* 第二帧的决定两边相同。 */
   CHECK(venc_rc_frame_start(&lib_state, VENC_RC_FRAME_P, &lib_frame, NULL) ==
         VENC_RC_OK);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_P, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("second frame qp", qp, lib_frame.Qp);
   CHECK_EQ("second frame target", frame->TargetBits, lib_frame.TargetBits);
   CHECK(qp_lib == 24u); /* 与重编用例的第一帧同一配置 */
}

/* ------------------------------------------------------------------ */
/* 9～10：失败的帧与 RESET                                             */
/* ------------------------------------------------------------------ */

static void
test_skip (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   static VENC_RC_STATE lib_state;
   VENC_RC_FRAME lib_frame;
   VENC_RC_RESULT result;
   VENC_RC_FRAME *frame = NULL;
   uint32_t qp = 0u;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);

   /* 1：一帧开始之后写表失败：skip 之后帧结束被拒，这一帧不进模型。 */
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("frame index", frame->FrameIndex, 0u);
   CHECK(panvk_video_enc_rc_skip(session, "build") == 0);
   result.FrameBits = 866666u;
   result.QpSum = 24u * 8160u;
   result.QpBlocks = 8160u;
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == -EINVAL);

   /* 2：下一帧的帧开始拿到与"那一帧不存在"相同的决定。 */
   CHECK(venc_rc_init(&cfg, &lib_state, NULL) == VENC_RC_OK);
   CHECK(venc_rc_frame_start(&lib_state, VENC_RC_FRAME_I, &lib_frame, NULL) ==
         VENC_RC_OK);
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("frame index after skip", frame->FrameIndex, 0u);
   CHECK_EQ("qp after skip", qp, lib_frame.Qp);
   CHECK_EQ("target after skip", frame->TargetBits, lib_frame.TargetBits);

   /* 3：skip 之后再 skip 什么都不做；没有帧在运行时帧结束也不做事。 */
   CHECK(panvk_video_enc_rc_skip(session, "submit") == 0);
   CHECK(panvk_video_enc_rc_skip(session, "submit") == 0);
   CHECK(panvk_video_enc_rc_frame_end(session, &result, 0u) == -EINVAL);
}

static void
test_reset (void)
{
   struct panvk_video_session *session = session_reset();
   struct panvk_video_enc_rc_state recorded;
   VENC_RC_CFG cfg;
   VENC_RC_ERROR err;
   VENC_RC_FRAME *frame = NULL;
   uint32_t qp = 0u;

   record_cbr(&recorded);
   CHECK(panvk_video_enc_rc_cfg(&recorded, 1920u, 1080u, &cfg, &err) ==
         PANVK_VIDEO_ENC_RC_CFG_MODEL);
   CHECK(panvk_video_enc_rc_control(session, &recorded, &cfg) == 0);
   CHECK(panvk_video_enc_rc_model_ready(&g_session.enc.rc));
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK(frame != NULL);

   /* RESET：返回 DEFAULT 与 26，模型清空（会话一侧的实现，当前入口）。 */
   panvk_video_enc_session_reset(session);
   CHECK_EQ("mode after reset", (int64_t)g_session.enc.rc.mode,
            PANVK_VIDEO_ENC_RC_DEFAULT);
   CHECK_EQ("qp after reset", g_session.enc.rc.qp, VENC_RC_CQP_DEFAULT_QP);
   CHECK(!panvk_video_enc_rc_model_ready(&g_session.enc.rc));

   frame = (VENC_RC_FRAME *)(void *)1;
   CHECK(panvk_video_enc_rc_frame_start(session, VENC_FRAME_IDR, 0, &qp,
                                        &frame) == 0);
   CHECK_EQ("qp after reset", qp, 26u);
   CHECK(frame == NULL);
}

int
main (void)
{
   test_cfg();
   test_cfg_qp();
   test_control();
   test_control_reject_keeps_model();
   test_control_rebuild_keeps_next_i_ratio();
   test_refuse_entries();
   test_fixed_qp();
   test_sequences();
   test_reencode();
   test_preceding_bytes();
   test_skip();
   test_reset();

   if (failures != 0) {
      printf("panvk_video_enc_rc: %d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_video_enc_rc: all checks passed\n");
   return 0;
}
