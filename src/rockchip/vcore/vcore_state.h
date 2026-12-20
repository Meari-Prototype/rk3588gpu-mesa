/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_state.h --
 *    D3D11、D3D9 与 D3D12 三侧共用的两组纯函数：0xE08 VIDEO_STATE 的信封与读数，
 *    以及能力查询的汇总行。
 *
 *    第一组：0xE08 的请求缓冲（信封头加当前版本的出参）、通道返回之后从同一块缓冲
 *    取读数、把出参换成 VideoCaps.h 门槛判定要的五项读数。两侧只在转义通道上不同：
 *    D3D11 经运行时的 pfnEscapeCb，D3D9 经 D3DKMTEscape，D3D12 经适配器上的
 *    D3DKMTEscape；信封头与出参的位置只在本头写一次。
 *
 *    第二组：汇总行"video: caps summary ..."的拼法。D3D11 每设备写一次，D3D9 每
 *    适配器一次并在行首加前缀，D3D12 同 D3D9。两个列表（报了的行与没报的行）与整
 *    行都由本头的纯函数给出，调用方只填读数；节点一段（VideoCaps.h 的
 *    VideoNodeMapText）由调用方拼好传进来。
 *
 *    依赖：标准头、VideoCaps.h（五项读数的类型、门槛、profile 表与原因短词）与主
 *    仓库契约头 rk3588gpu_wddm.h（转义信封与 rkgpu_video_state）。VideoCaps.h 用
 *    dxva.h，包含本头之前先有 <windows.h>（驱动侧经 State.h）。本头只给 C++ 文件
 *    包含；D3D12 的 C 前端经 vcore_c.h 的外壳调这两组。
 */
// 文档：VID-D11V-CORE
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "VideoCaps.h"
#include "rk3588gpu_wddm.h"

/* ---- VIDEO_STATE ---- */

/* 一次 0xE08 读回的 VIDEO_STATE：ok 表示通道与信封都成功且内核回填不少于版本 1
 * 的出参长度；ok 时 state 是五项读数，否则全 0。nt、status 与 backfill 是读回时
 * 的原值（汇总行与失败行用）。 */
struct VideoCoreVideoState
{
   bool     ok;
   uint32_t nt;
   uint32_t status;
   uint32_t backfill;
   d3d10umd_vidcaps::VideoState state;
};

/* 把一次 VIDEO_STATE 出参换成上面的读数。vs 是读回的出参（调用方按自己的通道取
 * 到，可为 NULL）；nt 是转义通道的返回值（S_OK 记 0），status 是信封 status，
 * backfill 是内核回填的出参字节数。门槛：通道与信封都成功，且回填不少于版本 1
 * 的出参长度（64 字节）。纯函数。 */
inline void
VideoCoreParseVideoState(const rkgpu_video_state *vs, uint32_t backfill,
                         uint32_t nt, uint32_t status,
                         struct VideoCoreVideoState *out)
{
   out->ok = false;
   out->nt = nt;
   out->status = status;
   out->backfill = backfill;
   out->state.Size = 0;
   out->state.Version = 0;
   out->state.Nodes = 0;
   out->state.VideoEnable = 0;
   out->state.Running = 0;
   if (!vs || nt != 0u || status != 0u ||
       backfill < (uint32_t)d3d10umd_vidcaps::VIDEO_STATE_V1_SIZE)
      return;
   out->ok = true;
   out->state.Size = vs->Size;
   out->state.Version = vs->Version;
   out->state.Nodes = vs->Nodes;
   out->state.VideoEnable = vs->VideoEnable;
   out->state.Running = vs->Running;
}

/* 0xE08 的请求缓冲：信封头（RKGPU_ESC_ARGS_OFFSET 字节）加契约头当前版本的出参
 * （sizeof(rkgpu_video_state)），按 8 字节取整。内核在出参容量不足时按版本逐档
 * 回退；读数的解析只看前五项与回填长度，与版本无关。 */
enum {
   VIDEO_CORE_E08_BUF_WORDS =
      (RKGPU_ESC_ARGS_OFFSET + sizeof(rkgpu_video_state) + 7) / 8
};

/* 填 0xE08 VIDEO_STATE 的请求：公开级、只读、入参 0 字节，出参从偏移
 * RKGPU_ESC_ARGS_OFFSET 起，成功时内核回填 args_size = 写出的字节数（契约头
 * rk3588gpu_wddm.h 的转义信封）。buf 是 VIDEO_CORE_E08_BUF_WORDS 个 64 位字。两侧
 * 只在转义通道上不同：D3D11 经运行时的 pfnEscapeCb，D3D9 经 D3DKMTEscape；都不
 * 置 HardwareAccess（不是 Level 2 码），不定位到上下文。 */
inline void
VideoCoreVideoStateRequest(uint64_t *buf)
{
   const uint32_t total_size = (uint32_t)(VIDEO_CORE_E08_BUF_WORDS * sizeof(uint64_t));
   memset(buf, 0, total_size);
   rkgpu_esc_hdr *h = (rkgpu_esc_hdr *)buf;
   h->magic = RKGPU_ESC_MAGIC;
   h->abi = RKGPU_WDDM_ABI_VERSION;
   h->total_size = total_size;
   h->args_size = 0;
   h->status = 0;
   h->code = RKGPU_ESC_VIDEO_STATE;
   h->user_tag = 0;
}

/* 通道返回之后从同一块缓冲取读数（门槛见 VideoCoreParseVideoState）。nt 是通道
 * 的返回值（成功记 0）。 */
inline void
VideoCoreVideoStateReply(const uint64_t *buf, uint32_t nt,
                         struct VideoCoreVideoState *out)
{
   const rkgpu_esc_hdr *h = (const rkgpu_esc_hdr *)buf;
   VideoCoreParseVideoState(
      (const rkgpu_video_state *)((const uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET),
      h->args_size, nt, (uint32_t)h->status, out);
}

/* ---- 能力查询的汇总行 ----
 * 两侧在第一次能力查询时各写一行 "video: caps summary ..."（D3D11 每设备一次，
 * D3D9 每适配器一次，D3D9 在行首另加 "d3d9ddi: "）。行的拼法只在这里：两个
 * 列表与整行都由下面两个纯函数给出，两侧只填读数。 */

/* 汇总行的输入：两个专利开关的短词与取值（短词取 VideoCaps.h 的
 * SwitchKindText）、0xE08 的五项读数与 NT 码、信封 status 两个原值、节点映射的
 * 一段（VideoCaps.h 的 VideoNodeMapText 拼好），以及 VideoCoreCapsLists 拼好的
 * 两个列表。 */
struct VideoCoreCapsSummary {
   const char *h264_switch;
   unsigned    h264_value;
   const char *hevc_switch;
   unsigned    hevc_value;
   bool        e08_ok;
   unsigned    e08_nt;
   unsigned    e08_status;
   unsigned    size;
   unsigned    version;
   unsigned    nodes;
   unsigned    video_enable;
   unsigned    running;
   const char *node_map;      /* "node-map VDPU381=1 ..." 或 "node-map not-read (...)"；NULL 写 not-read */
   const char *reported;      /* "H.264;VP9 Profile 0" 形式；空串 = 一行都没报 */
   const char *not_reported;  /* "HEVC Main:switch-off" 形式；空串 = 没有没报的行 */
};

/* 按 profile 计划拼两个列表：报了的行写编码名，没报的行写"编码名:原因"，各项
 * 以 ';' 分隔。容量不够时截断（以 0 结尾），截断之后的项不再写。
 * reported_cap 与 not_reported_cap 不为 0。 */
inline void
VideoCoreCapsLists(const d3d10umd_vidcaps::ProfilePlan &plan, char *reported,
                   size_t reported_cap, char *not_reported,
                   size_t not_reported_cap)
{
   size_t ro = 0, un = 0;

   reported[0] = '\0';
   not_reported[0] = '\0';
   for (int i = 0; i < d3d10umd_vidcaps::CODEC_COUNT; ++i) {
      const d3d10umd_vidcaps::RowDecision &dec = plan.rows[i];
      char *dst = dec.reported ? reported : not_reported;
      size_t *dn = dec.reported ? &ro : &un;
      const size_t cap = dec.reported ? reported_cap : not_reported_cap;
      /* room 在写分隔号之后再按剩余容量算：先按"含将写的 ';'"预占一位，
       * 保证写 ';' 后仍有位置给内容或结尾 0，不会把 0 写到 [cap]。 */
      const size_t used = *dn + (*dn != 0 ? 1u : 0u);
      if (used + 1 > cap)
         break;
      if (*dn != 0)
         dst[(*dn)++] = ';';
      const int room = (int)(cap - *dn);
      *dn += (size_t)snprintf(dst + *dn, (size_t)room, "%s%s%s",
                              d3d10umd_vidcaps::PROFILE_TABLE[i].enc,
                              dec.reported ? "" : ":",
                              dec.reported ? ""
                                           : d3d10umd_vidcaps::ProfileReasonText(
                                                dec.status));
   }
}

/* 汇总行正文（不带调用方的前缀与换行）："video: caps summary h264-switch=...
 * reported=[...] not-reported=[...]"。0xE08 读不到时 e08=read-failed 并带 NT 与
 * status 两个原值；开关短词为 NULL 时写 not-read。返回 snprintf 的结果（截断时
 * 可能不小于 cap）；cap 为 0 时不写。 */
inline int
VideoCoreCapsSummaryLine(const VideoCoreCapsSummary &s, char *buf, size_t cap)
{
   char e08fail[64];
   const char *reported = s.reported ? s.reported : "";
   const char *not_reported = s.not_reported ? s.not_reported : "";

   e08fail[0] = '\0';
   if (!s.e08_ok)
      snprintf(e08fail, sizeof e08fail, " e08-nt=0x%08x e08-status=0x%08x",
               s.e08_nt, s.e08_status);
   return snprintf(buf, cap,
                   "video: caps summary h264-switch=%s(%u) hevc-switch=%s(%u) "
                   "e08=%s%s size=%u ver=%u nodes=%u video-enable=%u running=%u "
                   "%s reported=[%s] not-reported=[%s]",
                   s.h264_switch ? s.h264_switch : "not-read",
                   s.h264_value,
                   s.hevc_switch ? s.hevc_switch : "not-read",
                   s.hevc_value,
                   s.e08_ok ? "read" : "read-failed", e08fail,
                   s.size, s.version, s.nodes, s.video_enable, s.running,
                   s.node_map ? s.node_map : "node-map not-read (not given)",
                   reported, not_reported);
}
