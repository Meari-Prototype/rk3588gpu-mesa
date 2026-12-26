/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_encode.h -- 编码前端的公共层，D3D12 与 PanVK（Vulkan Video）共用。两块：
 *
 * 1. 码率的帧级状态机：一路编码的模型（struct vcore_enc_rc）与一帧的进度
 *    （struct vcore_enc_rc_frame），接到编码库帧级模型（venc_rc.h）的四个接点上：
 *    configure（init / reinit）、frame_start、reencode、frame_end，另有丢帧 skip。
 *    次序与状态：
 *      - configure：模型没写过初值时 venc_rc_init，写过时 venc_rc_reinit（保留
 *        NextIRatio）；被拒时整份不动。
 *      - frame_start：先清本帧的两个标志，模型没写过初值时回 NOT_CONFIGURED；通过
 *        之后本帧"已开始"。
 *      - reencode：本帧没开始回 NOT_STARTED；已重编过一次回 LIMIT（第二遍为准）；
 *        库判定要重编时就地更新本帧决定并回 REENCODE，最多一次。
 *      - frame_end：本帧没开始回 NOT_STARTED；否则把 extra_bits 加进位数交给库，
 *        无论通过与否本帧都结束；库拒绝时模型不动。
 *      - skip：本帧已开始时结束它、不进模型。
 *    两端怎么用：
 *      - D3D12：模型放在编码器对象里，在编码器锁（SRWLOCK）内调；本帧进度在工作
 *        线程的栈上，一帧执行完即作废，extra_bits 取 0。
 *      - PanVK：两份结构按字节内嵌在会话的码率状态里，在会话的编码锁内、工作线程
 *        上调；extra_bits 取应用写在本帧之前的外部编码字节数乘 8。
 *    参数映射（应用的码率参数换成 VENC_RC_CFG）、线程判定、日志与整份回退都在
 *    两端各自的调用方。
 *
 * 2. H.264 POC 类型 2 片头改写的主机侧（vcore_enc_h264_poc2）：码流缓冲的 CPU
 *    映射是写合并（WC）、不经缓存，venc_h264_slice_poc2 逐位读片头与片数据，在映射
 *    上直接读每字节要多次不经缓存的读。所以先把片整段拷进调用方给的主机工作区，
 *    在工作区上改写，通过后整段拷到目标。工作区的上界：改写去掉片头的
 *    pic_order_cnt_lsb，RBSP 不会变长；重新转义时每个防竞争字节前面至少有两个零
 *    字节，n 字节的 RBSP 转义后不超过 n + n / 2 + 1 字节，取
 *    min(目标容量, 原长 + 原长 / 2 + 16)：超过目标容量的结果本来就装不下。
 *
 * 约束：
 *   - 纯 C，只包含 C 标准头与编码库的两个公开头（venc_rc.h、venc_h264.h），C 与
 *     C++ 都能包含。
 *   - 不分配内存、不访问设备、不写日志、不加锁；工作区由调用方分配，日志原文与
 *     计数在调用方。调用方按一路编码串行（D3D12 在编码器锁内，PanVK 在会话的编码
 *     锁内）。
 *   - 第二期的逐帧 runner（写表 → 提交 → 0xE0A → 重编循环 → 收尾）叠在这一层上。
 *     理由见 rk3588gpu-win/docs/video/d3d11-video/core/design.md 的"编码的码率状态
 *     与 POC 类型 2 改写（vcore_encode）"一节。
 */
// 文档：VID-D11V-CORE
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "venc_rc.h"
#include "venc_h264.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 一路编码的码率模型：D3D12 每个编码器一份，PanVK 每个会话一份。model 必须是第一个
 * 成员（偏移 0）：PanVK 的单测把会话里的字节区直接当 VENC_RC_STATE 读。 */
struct vcore_enc_rc {
   VENC_RC_STATE model;
   bool configured;              /* model 已按某份配置写过初值 */
};

/* 一帧的进度：D3D12 在工作线程栈上，PanVK 在会话里。 */
struct vcore_enc_rc_frame {
   VENC_RC_FRAME decision;       /* 交给 *_ENCODE_EXT 的 Rc、重编与帧结束 */
   bool started;                 /* frame_start 过，还没有 frame_end 或 skip */
   bool reencoded;               /* 本帧已重编一次 */
};

enum vcore_enc_rc_status {
   VCORE_ENC_RC_OK = 0,          /* 通过；reencode 时表示不重编 */
   VCORE_ENC_RC_REENCODE,        /* reencode：要重编，decision 的 Qp/Ratio/CurScaleQp 已更新 */
   VCORE_ENC_RC_LIMIT,           /* reencode：本帧已重编过一次，第二遍为准，decision 不动 */
   VCORE_ENC_RC_NOT_CONFIGURED,  /* frame_start：模型没有写过初值 */
   VCORE_ENC_RC_NOT_STARTED,     /* reencode / frame_end：本帧没有开始，或已结束、已丢 */
   VCORE_ENC_RC_REJECTED,        /* 编码库拒绝，原因在 *err */
   VCORE_ENC_RC_INPUT,           /* 指针为空 */
};

/* 以下函数的 err 都可为 NULL；非 NULL 时入口先置成 {VENC_RC_OK, NULL, 0}。指针入参
 * （err 之外）为空时回 VCORE_ENC_RC_INPUT，err 写 {VENC_RC_REJ_INPUT, 字段名, 0}，
 * 不动任何状态。 */

/* 整份清零：configured 为假，模型全 0。RC 为空时不做事。 */
void vcore_enc_rc_reset(struct vcore_enc_rc *rc);

/* 模型是否写过初值。RC 为空时回假。 */
bool vcore_enc_rc_configured(const struct vcore_enc_rc *rc);

/* 按 CFG 写模型：已配过时 venc_rc_reinit（保留 NextIRatio），否则 venc_rc_init。
 * 通过置 configured、回 OK；库拒绝回 REJECTED，*RC 整份不动。 */
enum vcore_enc_rc_status vcore_enc_rc_configure(struct vcore_enc_rc *rc,
                                                const VENC_RC_CFG *cfg,
                                                VENC_RC_ERROR *err);

/* 进度读回：没配过（或 RC 为空）回假；否则写模型的 FrameCount 与 LastQp（两个出参
 * 都可为 NULL）、回真。 */
bool vcore_enc_rc_progress(const struct vcore_enc_rc *rc, uint32_t *frames,
                           uint32_t *last_qp);

/* 只清 started、reencoded，不动 decision。F 为空时不做事。 */
void vcore_enc_rc_frame_reset(struct vcore_enc_rc_frame *f);

/* 帧开始。先 frame_reset(F)；没配过回 NOT_CONFIGURED，err 写
 * {VENC_RC_REJ_INPUT, "configured", 0}；调 venc_rc_frame_start，被拒回 REJECTED
 * （库已把 decision 清 0）；通过置 started、回 OK。RC_FRAME_TYPE 取 VENC_RC_FRAME_I
 * 或 VENC_RC_FRAME_P。 */
enum vcore_enc_rc_status vcore_enc_rc_frame_start(const struct vcore_enc_rc *rc,
                                                  struct vcore_enc_rc_frame *f,
                                                  uint32_t rc_frame_type,
                                                  VENC_RC_ERROR *err);

/* 单帧超标重编判定，第一遍执行完之后调。次序：
 *   1. 本帧没开始回 NOT_STARTED，err 写 {VENC_RC_REJ_INPUT, "started", 0}；
 *   2. 已重编过一次回 LIMIT，err 不写；
 *   3. venc_rc_reencode 拒绝回 REJECTED，decision 不动；
 *   4. 不需要重编回 OK，decision 不动；
 *   5. 需要重编时置 reencoded、回 REENCODE，decision 的 Qp/Ratio/CurScaleQp 已更新。 */
enum vcore_enc_rc_status vcore_enc_rc_reencode(const struct vcore_enc_rc *rc,
                                               struct vcore_enc_rc_frame *f,
                                               const VENC_RC_RESULT *result,
                                               VENC_RC_ERROR *err);

/* 帧结束：RESULT 是本帧最终一遍的结果，EXTRA_BITS 加进它的 FrameBits（PanVK 传
 * 外部编码字节数乘 8，D3D12 传 0）。本帧没开始回 NOT_STARTED，err 写
 * {VENC_RC_REJ_INPUT, "started", 0}；否则调 venc_rc_frame_end，无论通过与否都清
 * started；库拒绝回 REJECTED，模型不动。 */
enum vcore_enc_rc_status vcore_enc_rc_frame_end(struct vcore_enc_rc *rc,
                                                struct vcore_enc_rc_frame *f,
                                                const VENC_RC_RESULT *result,
                                                uint64_t extra_bits,
                                                VENC_RC_ERROR *err);

/* 丢帧：本帧已开始时清 started、回真（丢掉了一帧，不进模型）；否则（或 F 为空）
 * 回假。 */
bool vcore_enc_rc_skip(struct vcore_enc_rc_frame *f);

/* POC 类型 2 改写结果的长度上界：min(DST_CAP, SRC_LEN + SRC_LEN / 2 + 16)，按 64 位算。 */
uint32_t vcore_enc_h264_poc2_bound(uint32_t src_len, uint32_t dst_cap);

/* 主机工作区的字节数：SRC_LEN（片的副本在前）加 bound（改写结果在后），按 64 位算；
 * 超过 size_t 时（32 位进程）取 SIZE_MAX，调用方的分配必然失败。 */
size_t vcore_enc_h264_poc2_host_bytes(uint32_t src_len, uint32_t dst_cap);

/*
 * 把一个按 POC 类型 0 写出的片 NAL 改写成 POC 类型 2，按 HOST 分三种情况：
 *   - HOST 非空且 HOST_BYTES >= SRC_LEN：SRC 整段拷进 HOST 前段，在 HOST + SRC_LEN
 *     上改写，容量取 min(bound, HOST_BYTES - SRC_LEN)；通过后把 *DST_LEN 字节整段
 *     拷到 DST。DST 可以与 SRC 相同（原地改写映射上的片）。
 *   - HOST 非空但 HOST_BYTES < SRC_LEN：回 VENC_H264_POC2_REJ_BUFFER，err 的 Field
 *     写 "host"、Value 写 HOST_BYTES（截到 32 位）。
 *   - HOST 为空：直接 venc_h264_slice_poc2(PS, SRC, SRC_LEN, DST, DST_CAP, DST_LEN,
 *     WANT, ERR)；SRC 与 DST 重叠时由库按 REJ_INPUT 拒绝。
 * 返回值与 ERR 的其余语义同 venc_h264_slice_poc2（WANT 可为 NULL，ERR 可为 NULL）；
 * 不通过时 DST 不写（HOST 为空时以库的行为为准），*DST_LEN 写 0。
 */
uint32_t vcore_enc_h264_poc2(const VENC_H264_PS *ps, const uint8_t *src,
                             uint32_t src_len, uint8_t *dst, uint32_t dst_cap,
                             uint32_t *dst_len, const VENC_H264_REFMARK *want,
                             uint8_t *host, size_t host_bytes,
                             VENC_H264_POC2_ERROR *err);

#ifdef __cplusplus
}
#endif
