/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_encode.c -- 编码前端的公共层：码率的帧级状态机与 H.264 POC 类型 2 片头改写
 * 的主机侧，D3D12 与 PanVK 共用（接口与次序见 vcore_encode.h）。
 *
 * 状态机逐条照 PanVK 原有的四个接点：配置被拒时整份不动；帧开始先清本帧的两个
 * 标志；重编最多一次，库拒绝时保留第一遍；帧结束无论通过与否都结束本帧。日志、
 * 线程判定与整份回退留在调用方。不访问设备、不写日志、不分配内存。
 */
// 文档：VID-D11V-CORE

#include <string.h>

#include "vcore_encode.h"

/* err 的入口值：{VENC_RC_OK, NULL, 0}。 */
static void
rc_err_clear(VENC_RC_ERROR *err)
{
   if (err == NULL)
      return;
   err->Code = VENC_RC_OK;
   err->Field = NULL;
   err->Value = 0u;
}

/* 本层自己的拒绝：原因码 VENC_RC_REJ_INPUT（不是 0：调用方会把它写进日志行），
 * 字段名说明缺的是哪一项。 */
static void
rc_err_input(VENC_RC_ERROR *err, const char *field)
{
   if (err == NULL)
      return;
   err->Code = VENC_RC_REJ_INPUT;
   err->Field = field;
   err->Value = 0u;
}

void
vcore_enc_rc_reset(struct vcore_enc_rc *rc)
{
   if (rc == NULL)
      return;
   memset(rc, 0, sizeof(*rc));
}

bool
vcore_enc_rc_configured(const struct vcore_enc_rc *rc)
{
   return rc != NULL && rc->configured;
}

enum vcore_enc_rc_status
vcore_enc_rc_configure(struct vcore_enc_rc *rc, const VENC_RC_CFG *cfg,
                       VENC_RC_ERROR *err)
{
   uint32_t code;

   rc_err_clear(err);
   if (rc == NULL) {
      rc_err_input(err, "rc");
      return VCORE_ENC_RC_INPUT;
   }
   if (cfg == NULL) {
      rc_err_input(err, "cfg");
      return VCORE_ENC_RC_INPUT;
   }
   /* 已有模型时是改码率：照 MPP 保留 I 帧附加修正（venc_rc_reinit）。两个库函数
    * 被拒时都不动状态。 */
   code = rc->configured ? venc_rc_reinit(cfg, &rc->model, err)
                         : venc_rc_init(cfg, &rc->model, err);
   if (code != VENC_RC_OK)
      return VCORE_ENC_RC_REJECTED;
   rc->configured = true;
   return VCORE_ENC_RC_OK;
}

bool
vcore_enc_rc_progress(const struct vcore_enc_rc *rc, uint32_t *frames,
                      uint32_t *last_qp)
{
   if (!vcore_enc_rc_configured(rc))
      return false;
   if (frames != NULL)
      *frames = rc->model.FrameCount;
   if (last_qp != NULL)
      *last_qp = rc->model.LastQp;
   return true;
}

void
vcore_enc_rc_frame_reset(struct vcore_enc_rc_frame *f)
{
   if (f == NULL)
      return;
   f->started = false;
   f->reencoded = false;
}

enum vcore_enc_rc_status
vcore_enc_rc_frame_start(const struct vcore_enc_rc *rc,
                         struct vcore_enc_rc_frame *f, uint32_t rc_frame_type,
                         VENC_RC_ERROR *err)
{
   rc_err_clear(err);
   if (rc == NULL) {
      rc_err_input(err, "rc");
      return VCORE_ENC_RC_INPUT;
   }
   if (f == NULL) {
      rc_err_input(err, "frame");
      return VCORE_ENC_RC_INPUT;
   }
   /* 上一帧的进度作废：本帧还没有结束，也没有重编过。 */
   vcore_enc_rc_frame_reset(f);
   if (!rc->configured) {
      rc_err_input(err, "configured");
      return VCORE_ENC_RC_NOT_CONFIGURED;
   }
   /* venc_rc_frame_start 不改状态，被拒时把 decision 清 0。 */
   if (venc_rc_frame_start(&rc->model, rc_frame_type, &f->decision, err) !=
       VENC_RC_OK)
      return VCORE_ENC_RC_REJECTED;
   f->started = true;
   return VCORE_ENC_RC_OK;
}

enum vcore_enc_rc_status
vcore_enc_rc_reencode(const struct vcore_enc_rc *rc,
                      struct vcore_enc_rc_frame *f,
                      const VENC_RC_RESULT *result, VENC_RC_ERROR *err)
{
   uint32_t need = 0u;

   rc_err_clear(err);
   if (rc == NULL) {
      rc_err_input(err, "rc");
      return VCORE_ENC_RC_INPUT;
   }
   if (f == NULL) {
      rc_err_input(err, "frame");
      return VCORE_ENC_RC_INPUT;
   }
   if (result == NULL) {
      rc_err_input(err, "result");
      return VCORE_ENC_RC_INPUT;
   }
   if (!f->started) {
      rc_err_input(err, "started");
      return VCORE_ENC_RC_NOT_STARTED;
   }
   /* 重编最多两遍：第一遍加一次重编。再判一次会让 QP 在同一个结果上叠加。 */
   if (f->reencoded)
      return VCORE_ENC_RC_LIMIT;
   /* 只读状态；被拒或不需要重编时 decision 不动。 */
   if (venc_rc_reencode(&rc->model, &f->decision, result, &need, err) !=
       VENC_RC_OK)
      return VCORE_ENC_RC_REJECTED;
   if (need == 0u)
      return VCORE_ENC_RC_OK;
   f->reencoded = true;
   return VCORE_ENC_RC_REENCODE;
}

enum vcore_enc_rc_status
vcore_enc_rc_frame_end(struct vcore_enc_rc *rc, struct vcore_enc_rc_frame *f,
                       const VENC_RC_RESULT *result, uint64_t extra_bits,
                       VENC_RC_ERROR *err)
{
   VENC_RC_RESULT copy;
   uint32_t code;

   rc_err_clear(err);
   if (rc == NULL) {
      rc_err_input(err, "rc");
      return VCORE_ENC_RC_INPUT;
   }
   if (f == NULL) {
      rc_err_input(err, "frame");
      return VCORE_ENC_RC_INPUT;
   }
   if (result == NULL) {
      rc_err_input(err, "result");
      return VCORE_ENC_RC_INPUT;
   }
   if (!f->started) {
      rc_err_input(err, "started");
      return VCORE_ENC_RC_NOT_STARTED;
   }
   copy = *result;
   copy.FrameBits += extra_bits;
   code = venc_rc_frame_end(&rc->model, &f->decision, &copy, err);
   /* 无论通过与否本帧都结束：被拒时模型不动，下一帧从这一帧之前的状态开始。 */
   f->started = false;
   return code == VENC_RC_OK ? VCORE_ENC_RC_OK : VCORE_ENC_RC_REJECTED;
}

bool
vcore_enc_rc_skip(struct vcore_enc_rc_frame *f)
{
   if (f == NULL || !f->started)
      return false;
   f->started = false;
   return true;
}

uint32_t
vcore_enc_h264_poc2_bound(uint32_t src_len, uint32_t dst_cap)
{
   uint64_t bound = (uint64_t)src_len + src_len / 2u + 16u;

   return bound < dst_cap ? (uint32_t)bound : dst_cap;
}

size_t
vcore_enc_h264_poc2_host_bytes(uint32_t src_len, uint32_t dst_cap)
{
   const uint64_t total =
      (uint64_t)src_len + vcore_enc_h264_poc2_bound(src_len, dst_cap);

   /* 32 位进程里超过 size_t 时取 SIZE_MAX：调用方的分配必然失败，按分配失败处理。 */
   return total > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)total;
}

uint32_t
vcore_enc_h264_poc2(const VENC_H264_PS *ps, const uint8_t *src,
                    uint32_t src_len, uint8_t *dst, uint32_t dst_cap,
                    uint32_t *dst_len, const VENC_H264_REFMARK *want,
                    uint8_t *host, size_t host_bytes,
                    VENC_H264_POC2_ERROR *err)
{
   size_t room;
   uint32_t cap;
   uint32_t code;

   /* 没有工作区，或入参缺项（由库按 REJ_INPUT 拒绝并写字段名）：直接交给库。 */
   if (host == NULL || ps == NULL || src == NULL || dst == NULL ||
       dst_len == NULL)
      return venc_h264_slice_poc2(ps, src, src_len, dst, dst_cap, dst_len, want,
                                  err);

   if (host_bytes < src_len) {
      *dst_len = 0u;
      if (err != NULL) {
         err->Code = VENC_H264_POC2_REJ_BUFFER;
         err->Field = "host";
         err->Value = (uint32_t)host_bytes;
         err->Expected = 0u;
      }
      return VENC_H264_POC2_REJ_BUFFER;
   }

   /* 片的副本在前、改写结果在后，两段不重叠；dst 只在通过之后整段写一次。 */
   cap = vcore_enc_h264_poc2_bound(src_len, dst_cap);
   room = host_bytes - src_len;
   if (room < cap)
      cap = (uint32_t)room;
   memcpy(host, src, src_len);
   code = venc_h264_slice_poc2(ps, host, src_len, host + src_len, cap, dst_len,
                               want, err);
   if (code == VENC_H264_POC2_OK)
      memcpy(dst, host + src_len, *dst_len);
   return code;
}
