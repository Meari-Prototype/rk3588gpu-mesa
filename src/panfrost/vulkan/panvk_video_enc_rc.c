/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_rc.c --
 *     Vulkan 视频编码的码率控制：把应用的码率参数换算成编码库的配置
 *     （panvk_video_enc_rc_cfg），并把会话的码率状态接到编码库帧级模型的四个接点上
 *     （CONTROL 记录、帧开始、帧结束与重编、失败的帧）。
 *
 *     会话的码率状态是 panvk_video_enc.h 的 struct panvk_video_enc_rc_state：前半是
 *     应用给的值，由录制一段复制进记录、由 CONTROL 记录的执行一段记进会话；后半是
 *     vcore 编码公共层的 struct vcore_enc_rc（模型状态）与 struct vcore_enc_rc_frame
 *     （执行一帧的进度），只有本文件读写。两份结构按字节容量内嵌在那个结构里
 *     （PANVK_VIDEO_ENC_RC_MODEL_BYTES），因为本头不能带编码库与 vcore 的头，而会话
 *     对象由 panvk_video_enc_session.c 一次分配、拆会话只 memset 那块状态（不释放
 *     额外分配）。本文件的编译期核对保证两份结构装得下。
 *
 *     模型与本帧进度的推进（init / reinit、帧开始、重编最多一次、帧结束、丢帧）在
 *     vcore 的 vcore_encode（rockchip/vcore/vcore_encode.h，与 D3D12 共用）；本文件
 *     负责换算、线程判定、日志与整份回退。
 *
 *     换算的取值与拒绝次序与 D3D12 一侧的换算表（rk3588gpu-win/docs/video/d3d12-video/encoder/reference.md 的
 *     "码率参数的换算"）一致：QpDeltaIp 取 MPP 编码工具的缺省 2，QpInit 取自动。
 *
 *
 *     四个接点都只许在工作线程上调（CONTROL 与一帧都在工作线程的任务里执行）：接点
 *     在编码锁里读写会话的码率状态，而同一份状态由提交线程只读不写。调用线程不在
 *     工作线程上时回 -EINVAL 并写一行原因。队列还没有绑定工作线程时（建会话之后、
 *     第一次执行之前）不判定，主机单测因此不必建队列。
 *
 *     失败的帧不进模型：执行没走完的帧调 skip，
 *     不调帧结束；单帧超标的重编最多两遍，重编之后交第二遍的结果。
 */

#define PANVK_VIDEO_DEVICE_IMPL 1

/* vk_wddm_sync.h 与 kmod 的视频头会带进 windows.h / d3dkmthk.h，两个宏必须先于任何
 * 可能引入它们的头（照 panvk_video_enc_session.c 的文件头）。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "c11/threads.h"

#include "vk_video.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "venc_rc.h"
#include "rockchip/vcore/vcore_encode.h"

#include "panvk_device.h"
#include "panvk_video.h"
#include "panvk_video_enc.h"
#include "panvk_video_queue.h"
/* 库的缺省 QP 范围（MPP 编码工具的 10～51，与 D3D12 一侧的换算表相同）：应用不给
 * useMinQp、useMaxQp 时用它，I 帧与 P 帧同值。 */
#define RC_QP_DEFAULT_MIN 10u

/* I 帧比 P 帧低的 QP：MPP 编码工具的缺省值 2，与 D3D12 一侧相同。 */
#define RC_QP_DELTA_IP 2u

/* 模型状态在会话里的位置：开头是 struct vcore_enc_rc，其后按 8 字节对齐放本帧的进度
 * struct vcore_enc_rc_frame。容量对不上时在下面报错，那时先改
 * PANVK_VIDEO_ENC_RC_MODEL_BYTES。 */
#define RC_FRAME_OFFSET ((sizeof(struct vcore_enc_rc) + 7u) & ~(size_t)7u)

static_assert(RC_FRAME_OFFSET + sizeof(struct vcore_enc_rc_frame) <=
                 PANVK_VIDEO_ENC_RC_MODEL_BYTES,
              "PANVK_VIDEO_ENC_RC_MODEL_BYTES 装不下 vcore 的码率模型与本帧的进度");
/* 会话里的字节区按 uint64_t 对齐（8 字节）：两份结构的对齐都不能超过它。 */
static_assert(_Alignof(struct vcore_enc_rc) <= 8u &&
                 _Alignof(struct vcore_enc_rc_frame) <= 8u,
              "vcore 的码率模型与本帧的进度要求超过 8 字节的对齐");
/* 单测把会话里的字节区直接当 VENC_RC_STATE 读：模型状态必须在偏移 0。 */
static_assert(offsetof(struct vcore_enc_rc, model) == 0,
              "struct vcore_enc_rc 的模型状态不在偏移 0");

/* 拒绝、忽略与失败的原因。同一原因只在进程里写第一次全文，此后只计数；不同的原因
 * 各占一项，避免一种原因的日志把另一种盖掉（与 panvk_video_enc_session.c 同一做法）。
 * 空指针按字段分开：会话、出参与本帧的决定缺哪一项是不同的事实，合在一项时后出现的
 * 那种永远写不出行。 */
enum rc_reason {
   RC_REASON_NOT_WORKER = 0,
   RC_REASON_NO_SESSION,          /* 会话指针为空 */
   RC_REASON_NO_ENC_STATE,        /* 会话没有编码状态（解码会话或已拆） */
   RC_REASON_NO_RECORDED,         /* CONTROL 的录制状态为空 */
   RC_REASON_NO_QP,               /* 帧开始：qp 出参为空 */
   RC_REASON_NO_FRAME,            /* 帧开始：本帧决定的出参为空 */
   RC_REASON_NO_RESULT,           /* 帧结束：结果为空 */
   RC_REASON_NO_REENCODE_QP,      /* 重编：qp 出参为空 */
   RC_REASON_NO_REENCODE_RESULT,  /* 重编：结果为空 */
   RC_REASON_CFG_NO_RC,           /* 换算：码率状态为空（驱动自己的一致性） */
   RC_REASON_CFG_NO_CFG,          /* 换算：配置出参为空（同上） */
   RC_REASON_CFG_MODE,
   RC_REASON_CFG_LAYER,
   RC_REASON_CFG_BITRATE,
   RC_REASON_CFG_PEAK,
   RC_REASON_CFG_FPS_NUM_ZERO,    /* 帧率分子为 0 */
   RC_REASON_CFG_FPS_DEN_ZERO,    /* 帧率分母为 0 */
   RC_REASON_CFG_FPS_DEN_MAX,     /* 帧率分母超过 65535 */
   RC_REASON_CFG_FPS_BELOW_ONE,   /* 帧率小于 1 帧/秒 */
   RC_REASON_CFG_QP_MIN,          /* minQp 的两项越界 */
   RC_REASON_CFG_QP_MAX,          /* maxQp 的两项越界 */
   RC_REASON_CFG_CHECK,
   RC_REASON_CFG_VIRTUAL_BUFFER,
   RC_REASON_CONTROL_MODEL,
   RC_REASON_CONTROL_INIT,
   RC_REASON_FRAME_TYPE,
   RC_REASON_FRAME_QP,
   RC_REASON_CONSTANT_QP,
   RC_REASON_MODEL_NONE,
   RC_REASON_FRAME_START,
   RC_REASON_FRAME_END,
   RC_REASON_FRAME_ORDER,
   RC_REASON_REENCODE,
   RC_REASON_REENCODE_LIMIT,
   RC_REASON_SKIP,
   RC_REASON_COUNT,
};

static uint32_t rc_reason_count[RC_REASON_COUNT];

static bool
rc_reason_first(enum rc_reason reason)
{
   return p_atomic_inc_return(&rc_reason_count[reason]) == 1;
}

/* ---- 日志 ---------------------------------------------------------- */

/* 本驱动一侧的拒绝：对象、字段、取值与一句原因。 */
static void
rc_refuse(enum rc_reason reason, const char *entry,
          struct panvk_video_session *session, const char *field,
          int64_t value, const char *why)
{
   if (!rc_reason_first(reason))
      return;
   mesa_logw("panvk: %s: refused (object=rate control session %p field=%s "
             "value=%" PRId64 "; %s)",
             entry, (void *)session, field, value, why);
}

/* 编码库的拒绝：另写原因码与短名，字段与取值取自库的出参。 */
static void
rc_refuse_lib(enum rc_reason reason, const char *entry,
              struct panvk_video_session *session,
              const struct VENC_RC_ERROR *err, uint32_t code, const char *why)
{
   const char *field = err != NULL && err->Field != NULL ? err->Field : "config";
   uint64_t value = err != NULL ? err->Value : 0ull;

   if (!rc_reason_first(reason))
      return;
   if (session != NULL) {
      mesa_logw("panvk: %s: refused (object=rate control session %p field=%s "
                "value=%" PRIu64 " code=%u (%s); %s)",
                entry, (void *)session, field, value, (unsigned)code,
                venc_rc_reason_name(code), why);
   } else {
      mesa_logw("panvk: video encode rate control: refused (object=recording "
                "field=%s value=%" PRIu64 " code=%u (%s); %s)",
                field, value, (unsigned)code, venc_rc_reason_name(code), why);
   }
}

/* 录制一侧的拒绝（不使用会话）：写字段、取值与原因，出参按库的原因码填。 */
static enum panvk_video_enc_rc_cfg_result
rc_refuse_cfg(enum rc_reason reason, struct VENC_RC_ERROR *err, uint32_t code,
              const char *field, uint64_t value, const char *why)
{
   if (err != NULL) {
      err->Code = code;
      err->Field = field;
      err->Value = value;
   }
   if (rc_reason_first(reason)) {
      mesa_logw("panvk: video encode rate control: refused (object=recording "
                "field=%s value=%" PRIu64 " code=%u (%s); %s)",
                field, value, (unsigned)code, venc_rc_reason_name(code), why);
   }
   return PANVK_VIDEO_ENC_RC_CFG_REJECTED;
}

/* ---- 状态与模型 ---------------------------------------------------- */

/* 会话的码率状态；解码会话与已拆的会话为 NULL。 */
static struct panvk_video_enc_rc_state *
rc_of(struct panvk_video_session *session)
{
   if (session == NULL || session->enc == NULL)
      return NULL;
   return panvk_video_enc_session_rc(session);
}

static struct vcore_enc_rc *
rc_model(struct panvk_video_enc_rc_state *rc)
{
   return (struct vcore_enc_rc *)(void *)rc->model;
}

static const struct vcore_enc_rc *
rc_model_const(const struct panvk_video_enc_rc_state *rc)
{
   return (const struct vcore_enc_rc *)(const void *)rc->model;
}

static struct vcore_enc_rc_frame *
rc_frame(struct panvk_video_enc_rc_state *rc)
{
   return (struct vcore_enc_rc_frame *)(void *)((uint8_t *)rc->model +
                                                RC_FRAME_OFFSET);
}

static const struct vcore_enc_rc_frame *
rc_frame_const(const struct panvk_video_enc_rc_state *rc)
{
   return (const struct vcore_enc_rc_frame *)(const void *)(
      (const uint8_t *)rc->model + RC_FRAME_OFFSET);
}

/* 会话的码率状态是否走库的模型：CBR、VBR 且模型写过初值。DEFAULT 与 DISABLED 不进
 * 库的模型。 */
static bool
rc_has_model(const struct panvk_video_enc_rc_state *rc)
{
   return rc != NULL && vcore_enc_rc_configured(rc_model_const(rc)) &&
          (rc->mode == PANVK_VIDEO_ENC_RC_CBR ||
           rc->mode == PANVK_VIDEO_ENC_RC_VBR);
}

bool
panvk_video_enc_rc_model_ready(const struct panvk_video_enc_rc_state *rc)
{
   return rc != NULL && vcore_enc_rc_configured(rc_model_const(rc));
}

bool
panvk_video_enc_rc_frame_started(const struct panvk_video_enc_rc_state *rc)
{
   return rc != NULL && rc_frame_const(rc)->started;
}

/* 接点是否在工作线程上：队列绑定了工作线程之后判定，未绑定时不判定（见文件开头的
 * 说明）。失败时写一行原因。 */
static bool
rc_on_worker(struct panvk_video_session *session, const char *entry)
{
   struct panvk_video_queue *queue = session->queue;

   if (queue == NULL || !queue->worker.thread_created ||
       thrd_equal(thrd_current(), queue->worker.thread))
      return true;
   if (rc_reason_first(RC_REASON_NOT_WORKER)) {
      mesa_loge("panvk: %s: refused (object=rate control session %p queue %p; "
                "this entry runs on the worker thread only, the call is not on "
                "the worker thread)",
                entry, (void *)session, (void *)queue);
   }
   return false;
}

/* ---- 换算 ---------------------------------------------------------- */

/* 一对 QP（I 与 P 两项）是否都在 0～51；不合格时写出那一项的字段名与取值。 */
static bool
rc_qp_pair_ok(int32_t qp_i, int32_t qp_p, const char *field_i,
              const char *field_p, const char **out_field, int64_t *out_value)
{
   if (qp_i < 0 || qp_i > (int32_t)VENC_RC_QP_MAX) {
      *out_field = field_i;
      *out_value = qp_i;
      return false;
   }
   if (qp_p < 0 || qp_p > (int32_t)VENC_RC_QP_MAX) {
      *out_field = field_p;
      *out_value = qp_p;
      return false;
   }
   return true;
}

enum panvk_video_enc_rc_cfg_result
panvk_video_enc_rc_cfg(const struct panvk_video_enc_rc_state *rc,
                       uint32_t width, uint32_t height,
                       struct VENC_RC_CFG *cfg, struct VENC_RC_ERROR *err)
{
   VENC_RC_ERROR lib_err;
   const char *field = "config";
   int64_t value = 0;
   uint32_t min_i;
   uint32_t min_p;
   uint32_t max_i;
   uint32_t max_p;
   uint32_t code;

   if (err != NULL) {
      err->Code = VENC_RC_OK;
      err->Field = NULL;
      err->Value = 0;
   }
   /* 被拒时配置不留半份值：录制一侧按错误位处理，不把任何字段写进记录。 */
   if (cfg != NULL)
      memset(cfg, 0, sizeof(*cfg));
   if (rc == NULL) {
      /* 驱动自己的一致性：录制一段不会给出空指针。 */
      return rc_refuse_cfg(RC_REASON_CFG_NO_RC, err, VENC_RC_REJ_INPUT, "rc",
                           0, "the rate control state is missing");
   }
   if (cfg == NULL) {
      return rc_refuse_cfg(RC_REASON_CFG_NO_CFG, err, VENC_RC_REJ_INPUT, "cfg",
                           0, "the configuration output is missing");
   }

   /* DEFAULT 与 DISABLED 不进库的模型：前者取会话的固定 QP，后者取每帧的
    * constantQp，两者都没有码率配置。 */
   if (rc->mode == PANVK_VIDEO_ENC_RC_DEFAULT ||
       rc->mode == PANVK_VIDEO_ENC_RC_DISABLED)
      return PANVK_VIDEO_ENC_RC_CFG_FIXED_QP;

   if (rc->mode != PANVK_VIDEO_ENC_RC_CBR &&
       rc->mode != PANVK_VIDEO_ENC_RC_VBR) {
      return rc_refuse_cfg(RC_REASON_CFG_MODE, err, VENC_RC_REJ_MODE,
                           "rateControlMode", (uint64_t)rc->mode,
                           "the mode is not one of the four modes this driver "
                           "records");
   }

   /* 流级码率模式按一层配置：能力报的 maxRateControlLayers 是 1，换算只读第 0 层。 */
   if (rc->layer_count != 1u) {
      return rc_refuse_cfg(RC_REASON_CFG_LAYER, err, VENC_RC_REJ_INPUT,
                           "layerCount", rc->layer_count,
                           "CBR and VBR take exactly one rate control layer");
   }

   if (rc->average_bitrate < VENC_RC_BPS_MIN ||
       rc->average_bitrate > VENC_RC_BPS_MAX) {
      return rc_refuse_cfg(RC_REASON_CFG_BITRATE, err, VENC_RC_REJ_BITRATE,
                           "averageBitrate", rc->average_bitrate,
                           "the average bitrate is outside the range of the "
                           "encoder library");
   }

   /* 只有 VBR 看峰值：CBR 的峰值就是目标码率，库不看 PeakBps。 */
   if (rc->mode == PANVK_VIDEO_ENC_RC_VBR &&
       (rc->peak_bitrate < rc->average_bitrate ||
        rc->peak_bitrate > VENC_RC_BPS_MAX)) {
      return rc_refuse_cfg(RC_REASON_CFG_PEAK, err, VENC_RC_REJ_PEAK,
                           "maxBitrate", rc->peak_bitrate,
                           "the peak bitrate is below the average bitrate or "
                           "outside the range of the encoder library");
   }

   /* 帧率是分数，收 0 以外的值、分母不超过 65535、帧率不小于 1 帧/秒（与库的
    * venc_rc_check_config 同一口径，先在这里拒绝，日志写应用给的两个取值）。 */
   if (rc->frame_rate_num == 0u) {
      return rc_refuse_cfg(RC_REASON_CFG_FPS_NUM_ZERO, err, VENC_RC_REJ_FPS,
                           "frameRateNumerator", 0,
                           "the frame rate numerator is zero");
   }
   if (rc->frame_rate_den == 0u) {
      return rc_refuse_cfg(RC_REASON_CFG_FPS_DEN_ZERO, err, VENC_RC_REJ_FPS,
                           "frameRateDenominator", 0,
                           "the frame rate denominator is zero");
   }
   if (rc->frame_rate_den > VENC_RC_FPS_DEN_MAX) {
      return rc_refuse_cfg(RC_REASON_CFG_FPS_DEN_MAX, err, VENC_RC_REJ_FPS,
                           "frameRateDenominator", rc->frame_rate_den,
                           "the frame rate denominator is above 65535");
   }
   if (rc->frame_rate_num < rc->frame_rate_den) {
      return rc_refuse_cfg(RC_REASON_CFG_FPS_BELOW_ONE, err, VENC_RC_REJ_FPS,
                           "frameRateNumerator", rc->frame_rate_num,
                           "the frame rate is below one frame per second");
   }

   /* 宏块 QP 的上下限：应用给了 useMinQp、useMaxQp 时取第 0 层 minQp、maxQp 的 I 与
    * P 两项，否则两者都取库的缺省 10～51。 */
   min_i = RC_QP_DEFAULT_MIN;
   min_p = RC_QP_DEFAULT_MIN;
   max_i = VENC_RC_QP_MAX;
   max_p = VENC_RC_QP_MAX;
   if (rc->use_min_qp) {
      if (!rc_qp_pair_ok(rc->min_qp_i, rc->min_qp_p, "minQp.qpI",
                         "minQp.qpP", &field, &value)) {
         return rc_refuse_cfg(RC_REASON_CFG_QP_MIN, err, VENC_RC_REJ_QP, field,
                              (uint64_t)value,
                              "a minimum QP of the layer is outside 0 to 51");
      }
      min_i = (uint32_t)rc->min_qp_i;
      min_p = (uint32_t)rc->min_qp_p;
   }
   if (rc->use_max_qp) {
      if (!rc_qp_pair_ok(rc->max_qp_i, rc->max_qp_p, "maxQp.qpI",
                         "maxQp.qpP", &field, &value)) {
         return rc_refuse_cfg(RC_REASON_CFG_QP_MAX, err, VENC_RC_REJ_QP, field,
                              (uint64_t)value,
                              "a maximum QP of the layer is outside 0 to 51");
      }
      max_i = (uint32_t)rc->max_qp_i;
      max_p = (uint32_t)rc->max_qp_p;
   }

   cfg->Mode = rc->mode == PANVK_VIDEO_ENC_RC_CBR ? VENC_RC_MODE_CBR
                                                  : VENC_RC_MODE_PEAK_VBR;
   cfg->TargetBps = (uint32_t)rc->average_bitrate;
   cfg->PeakBps = rc->mode == PANVK_VIDEO_ENC_RC_VBR
                     ? (uint32_t)rc->peak_bitrate
                     : 0u;
   cfg->FpsNum = rc->frame_rate_num;
   cfg->FpsDen = rc->frame_rate_den;
   cfg->GopLen = rc->gop_length;
   cfg->QpInit = VENC_RC_QP_AUTO;
   cfg->QpMinI = min_i;
   cfg->QpMinP = min_p;
   cfg->QpMaxI = max_i;
   cfg->QpMaxP = max_p;
   cfg->QpDeltaIp = RC_QP_DELTA_IP;
   /* 低延迟的缓冲时长：本实现的两种模式是 CBR 与峰值受限 VBR，都不用它。 */
   cfg->BufferMs = 0u;
   cfg->Width = width;
   cfg->Height = height;

   /* 应用的虚拟缓冲只对库的低延迟模式有意义：写了也只记一行日志，不进配置。 */
   if (rc->virtual_buffer_ms != 0u &&
       rc_reason_first(RC_REASON_CFG_VIRTUAL_BUFFER)) {
      mesa_logi("panvk: video encode rate control: ignored (object=recording "
                "field=virtualBufferSizeInMs value=%u; only the low delay modes "
                "of the encoder library use it, CBR and VBR do not)",
                (unsigned)rc->virtual_buffer_ms);
   }

   lib_err.Code = VENC_RC_OK;
   lib_err.Field = NULL;
   lib_err.Value = 0;
   code = venc_rc_check_config(cfg, &lib_err);
   if (code != VENC_RC_OK) {
      if (err != NULL)
         *err = lib_err;
      rc_refuse_lib(RC_REASON_CFG_CHECK, NULL, NULL, &lib_err, code,
                    "the encoder library rejects the converted rate control "
                    "configuration");
      return PANVK_VIDEO_ENC_RC_CFG_REJECTED;
   }
   return PANVK_VIDEO_ENC_RC_CFG_MODEL;
}

/* ---- CONTROL 记录 -------------------------------------------------- */

int
panvk_video_enc_rc_control(struct panvk_video_session *session,
                           const struct panvk_video_enc_rc_state *recorded,
                           const struct VENC_RC_CFG *cfg)
{
   struct panvk_video_enc_rc_state *rc;
   struct panvk_video_enc_rc_state before;
   VENC_RC_ERROR err;
   bool want_model;

   if (session == NULL) {
      rc_refuse(RC_REASON_NO_SESSION, "vkCmdControlVideoCodingKHR", NULL,
                "session", 0, "the session is missing");
      return -EINVAL;
   }
   if (recorded == NULL) {
      rc_refuse(RC_REASON_NO_RECORDED, "vkCmdControlVideoCodingKHR", session,
                "recorded", 0,
                "the recorded rate control state is missing");
      return -EINVAL;
   }
   if (!rc_on_worker(session, "vkCmdControlVideoCodingKHR"))
      return -EINVAL;
   rc = rc_of(session);
   if (rc == NULL) {
      rc_refuse(RC_REASON_NO_ENC_STATE, "vkCmdControlVideoCodingKHR", session,
                "session", 0,
                "the session has no encode state, so it carries no rate control");
      return -EINVAL;
   }

   /* 配置与模式必须成套：DEFAULT、DISABLED 没有配置，CBR、VBR 必须有。 */
   want_model = recorded->mode == PANVK_VIDEO_ENC_RC_CBR ||
                recorded->mode == PANVK_VIDEO_ENC_RC_VBR;
   if (want_model != (cfg != NULL)) {
      rc_refuse(RC_REASON_CONTROL_MODEL, "vkCmdControlVideoCodingKHR", session,
                "rateControlMode", (int64_t)recorded->mode,
                cfg == NULL
                   ? "the mode needs a rate control configuration and none was "
                     "recorded"
                   : "the mode has no rate control model and a configuration "
                     "was recorded");
      return -EINVAL;
   }

   /* 记下调用前的整份状态：初始化被拒时整份回退。参数部分、模型状态与本帧的进度
    * 三项要一起回退——只回退参数会把先前的模型与"本帧已开始"的标志留在被清过的
    * 状态上，此后这个会话就没有模型了（venc_rc.h 的注释只保证 venc_rc_init 自己
    * 不动状态，模型之外的清理是本函数的）。 */
   before = *rc;
   memcpy(rc, recorded, PANVK_VIDEO_ENC_RC_PARAMS_BYTES);
   vcore_enc_rc_frame_reset(rc_frame(rc));

   if (!want_model) {
      /* 模型与本帧进度一起清零：configured、started 随之为假，本帧决定也清零。 */
      memset(rc->model, 0, sizeof(rc->model));
      return 0;
   }

   /* 此前有模型时是改码率：照 MPP 在旧模型上重建，保留 I 帧附加修正（见
    * venc_rc_reinit）；此前没有模型时按新序列写初值。vcore_enc_rc_configure 按模型的
    * configured 选两者，被拒时模型不动。 */
   if (vcore_enc_rc_configure(rc_model(rc), cfg, &err) != VCORE_ENC_RC_OK) {
      *rc = before;
      rc_refuse_lib(RC_REASON_CONTROL_INIT, "vkCmdControlVideoCodingKHR",
                    session, &err, err.Code,
                    "the rate control model and the frame the session was "
                    "encoding keep the state from the previous CONTROL record");
      return -EINVAL;
   }
   return 0;
}

/* ---- 帧开始 -------------------------------------------------------- */

int
panvk_video_enc_rc_frame_start(struct panvk_video_session *session,
                               uint32_t frame_type, int32_t constant_qp,
                               uint32_t *qp, struct VENC_RC_FRAME **frame)
{
   struct panvk_video_enc_rc_state *rc;
   VENC_RC_ERROR err;

   if (qp == NULL) {
      rc_refuse(RC_REASON_NO_QP, "vkCmdEncodeVideoKHR", session, "qp", 0,
                "the frame QP output is missing");
      return -EINVAL;
   }
   if (frame == NULL) {
      rc_refuse(RC_REASON_NO_FRAME, "vkCmdEncodeVideoKHR", session, "frame", 0,
                "the frame decision output is missing");
      return -EINVAL;
   }
   if (session == NULL) {
      rc_refuse(RC_REASON_NO_SESSION, "vkCmdEncodeVideoKHR", NULL, "session", 0,
                "the session is missing");
      return -EINVAL;
   }
   if (!rc_on_worker(session, "vkCmdEncodeVideoKHR"))
      return -EINVAL;
   rc = rc_of(session);
   if (rc == NULL) {
      rc_refuse(RC_REASON_NO_ENC_STATE, "vkCmdEncodeVideoKHR", session,
                "session", 0,
                "the session has no encode state, so it carries no rate control");
      return -EINVAL;
   }
   if (!venc_frame_type_ok(frame_type)) {
      rc_refuse(RC_REASON_FRAME_TYPE, "vkCmdEncodeVideoKHR", session,
                "frame_type", (int64_t)frame_type,
                "the frame type is not IDR, P or a non-IDR intra frame");
      return -EINVAL;
   }

   /* 上一帧的进度作废：本帧还没有结束，也没有重编过。 */
   vcore_enc_rc_frame_reset(rc_frame(rc));

   if (rc->mode == PANVK_VIDEO_ENC_RC_DEFAULT) {
      if (rc->qp < 0 || rc->qp > (int32_t)VENC_RC_QP_MAX) {
         rc_refuse(RC_REASON_FRAME_QP, "vkCmdEncodeVideoKHR", session, "qp",
                   rc->qp, "the fixed QP of the DEFAULT mode is outside 0 to 51");
         return -EINVAL;
      }
      *qp = (uint32_t)rc->qp;
      *frame = NULL;
      return 0;
   }

   if (rc->mode == PANVK_VIDEO_ENC_RC_DISABLED) {
      if (constant_qp < 0 || constant_qp > (int32_t)VENC_RC_QP_MAX) {
         rc_refuse(RC_REASON_CONSTANT_QP, "vkCmdEncodeVideoKHR", session,
                   "constantQp", constant_qp,
                   "the constant QP of the slice is outside 0 to 51");
         return -EINVAL;
      }
      *qp = (uint32_t)constant_qp;
      *frame = NULL;
      return 0;
   }

   if (!rc_has_model(rc)) {
      rc_refuse(RC_REASON_MODEL_NONE, "vkCmdEncodeVideoKHR", session, "mode",
                (int64_t)rc->mode,
                "the rate control model is not initialized, no CONTROL record "
                "with a rate control configuration has run");
      return -EINVAL;
   }

   if (vcore_enc_rc_frame_start(rc_model(rc), rc_frame(rc),
                                venc_frame_rc_type(frame_type), &err) !=
       VCORE_ENC_RC_OK) {
      rc_refuse_lib(RC_REASON_FRAME_START, "vkCmdEncodeVideoKHR", session, &err,
                    err.Code, "the rate control model rejects this frame");
      return -EINVAL;
   }
   *qp = rc_frame(rc)->decision.Qp;
   *frame = &rc_frame(rc)->decision;
   return 0;
}

/* ---- 帧结束 -------------------------------------------------------- */

int
panvk_video_enc_rc_frame_end(struct panvk_video_session *session,
                             const struct VENC_RC_RESULT *result,
                             uint32_t preceding_bytes)
{
   struct panvk_video_enc_rc_state *rc;
   enum vcore_enc_rc_status status;
   VENC_RC_ERROR err;

   if (result == NULL) {
      rc_refuse(RC_REASON_NO_RESULT, "vkCmdEncodeVideoKHR", session, "result",
                0, "the frame result is missing");
      return -EINVAL;
   }
   if (session == NULL) {
      rc_refuse(RC_REASON_NO_SESSION, "vkCmdEncodeVideoKHR", NULL, "session", 0,
                "the session is missing");
      return -EINVAL;
   }
   if (!rc_on_worker(session, "vkCmdEncodeVideoKHR"))
      return -EINVAL;
   rc = rc_of(session);
   if (rc == NULL) {
      rc_refuse(RC_REASON_NO_ENC_STATE, "vkCmdEncodeVideoKHR", session,
                "session", 0,
                "the session has no encode state, so it carries no rate control");
      return -EINVAL;
   }

   /* DEFAULT 与 DISABLED 没有模型，结果不进任何状态。 */
   if (!rc_has_model(rc))
      return 0;

   /* 应用写在本帧之前的外部编码字节数按 8 位计入位数（一帧一位组的结果只算本帧写出
    * 的部分，库的窗口要的是本帧带的全部位数）。无论通过与否本帧都结束。 */
   status = vcore_enc_rc_frame_end(rc_model(rc), rc_frame(rc), result,
                                   (uint64_t)preceding_bytes * 8u, &err);
   if (status == VCORE_ENC_RC_NOT_STARTED) {
      rc_refuse(RC_REASON_FRAME_ORDER, "vkCmdEncodeVideoKHR", session, "frame",
                rc_frame(rc)->decision.FrameIndex,
                "the frame was not started, or it was already ended or skipped");
      return -EINVAL;
   }
   if (status != VCORE_ENC_RC_OK) {
      rc_refuse_lib(RC_REASON_FRAME_END, "vkCmdEncodeVideoKHR", session, &err,
                    err.Code, "the rate control model keeps the state from before "
                              "this frame");
      return -EINVAL;
   }
   return 0;
}

/* ---- 超标重编 ------------------------------------------------------ */

int
panvk_video_enc_rc_reencode(struct panvk_video_session *session,
                            const struct VENC_RC_RESULT *result,
                            uint32_t *qp)
{
   struct panvk_video_enc_rc_state *rc;
   enum vcore_enc_rc_status status;
   VENC_RC_ERROR err;

   if (result == NULL) {
      rc_refuse(RC_REASON_NO_REENCODE_RESULT, "vkCmdEncodeVideoKHR", session,
                "result", 0,
                "the frame result of the re-encode is missing");
      return -EINVAL;
   }
   if (qp == NULL) {
      rc_refuse(RC_REASON_NO_REENCODE_QP, "vkCmdEncodeVideoKHR", session, "qp",
                0, "the QP output of the re-encode is missing");
      return -EINVAL;
   }
   if (session == NULL) {
      rc_refuse(RC_REASON_NO_SESSION, "vkCmdEncodeVideoKHR", NULL, "session", 0,
                "the session is missing");
      return -EINVAL;
   }
   if (!rc_on_worker(session, "vkCmdEncodeVideoKHR"))
      return -EINVAL;
   rc = rc_of(session);
   if (rc == NULL) {
      rc_refuse(RC_REASON_NO_ENC_STATE, "vkCmdEncodeVideoKHR", session,
                "session", 0,
                "the session has no encode state, so it carries no rate control");
      return -EINVAL;
   }

   if (!rc_has_model(rc))
      return 0;

   /* 判定次序在 vcore_enc_rc_reencode：本帧没开始、已重编过一次（重编最多两遍：第一遍
    * 加一次重编，再判一次会让 QP 在同一个结果上叠加）、库拒绝、不需要重编、要重编。 */
   status = vcore_enc_rc_reencode(rc_model(rc), rc_frame(rc), result, &err);
   switch (status) {
   case VCORE_ENC_RC_REENCODE:
      /* 库已就地更新本帧的决定（Qp、Ratio、CurScaleQp），第二遍用新的帧 QP。 */
      *qp = rc_frame(rc)->decision.Qp;
      return 1;
   case VCORE_ENC_RC_OK:
      return 0;
   case VCORE_ENC_RC_LIMIT:
      rc_refuse(RC_REASON_REENCODE_LIMIT, "vkCmdEncodeVideoKHR", session,
                "frame", rc_frame(rc)->decision.FrameIndex,
                "the frame was already re-encoded once, the second pass stands");
      return 0;
   case VCORE_ENC_RC_REJECTED:
      /* 判定被拒时保留第一遍：QP 不动，也不重编（与 D3D12 一侧相同）。 */
      rc_refuse_lib(RC_REASON_REENCODE, "vkCmdEncodeVideoKHR", session, &err,
                    err.Code, "the first pass stands");
      return 0;
   default:
      /* NOT_STARTED（入参已核过，INPUT 走不到）。 */
      rc_refuse(RC_REASON_FRAME_ORDER, "vkCmdEncodeVideoKHR", session, "frame",
                rc_frame(rc)->decision.FrameIndex,
                "the frame was not started, or it was already ended or skipped");
      return -EINVAL;
   }
}

/* ---- 失败的帧 ------------------------------------------------------ */

int
panvk_video_enc_rc_skip(struct panvk_video_session *session, const char *step)
{
   struct panvk_video_enc_rc_state *rc;

   if (session == NULL) {
      rc_refuse(RC_REASON_NO_SESSION, "vkCmdEncodeVideoKHR", NULL, "session", 0,
                "the session is missing");
      return -EINVAL;
   }
   if (!rc_on_worker(session, "vkCmdEncodeVideoKHR"))
      return -EINVAL;
   rc = rc_of(session);
   if (rc == NULL) {
      rc_refuse(RC_REASON_NO_ENC_STATE, "vkCmdEncodeVideoKHR", session,
                "session", 0,
                "the session has no encode state, so it carries no rate control");
      return -EINVAL;
   }

   if (!rc_has_model(rc) || !vcore_enc_rc_skip(rc_frame(rc)))
      return 0;

   if (rc_reason_first(RC_REASON_SKIP)) {
      mesa_logw("panvk: vkCmdEncodeVideoKHR: rate control skip (object=rate "
                "control session %p frame %u; %s failed, the frame is not fed "
                "into the rate control model)",
                (void *)session, (unsigned)rc_frame(rc)->decision.FrameIndex,
                step != NULL ? step : "the encode");
   }
   return 0;
}
