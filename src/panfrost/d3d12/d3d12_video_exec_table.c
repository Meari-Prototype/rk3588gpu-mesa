/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V
 */

/*
 * 视频命令队列的执行器表（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 每个记录种类（d3d12_video_cmd.h）一行：种类的名字与执行一条载荷的入口。执行器
 * （d3d12_video_exec.c）按记录的种类取本表那一行，载荷就是该条记录的载荷。
 *
 * 本包实现五行：伴随段一行调 d3d12_video_exec_companion，按"主上下文信号 P、
 * 伴随队列等 P、提交命令缓冲、伴随队列信号 Q、主上下文等 Q"的次序走一段；立即
 * 写入、结束查询与汇集查询数据三行调 d3d12_video_aux.c 的同名执行入口，按记录的
 * 载荷写详细行（命令已录在伴随段的命令缓冲里，这三行不再提命令）；设谓词一行
 * 同样只写详细行，谓词值的快照已经录在伴随段里。编码一帧与解析编码元数据两行的
 * 实现读物理设备的 kmod 设备、编在 PanVK 一侧的库里，本表经设备后端表的视频子表
 * （d3d12_video_backend.h 的 enc_encode_frame 与 enc_resolve_metadata）调用，表项
 * 为空（不带 PanVK 的档）时按未实现处理。其余各行是"未实现"执行器：返回 E_NOTIMPL 并写一行种类名，执行器据此停在
 * 一条并把设备置为已移除。三个"已实现"常量（d3d12_video_rules.h）都为 1，三类
 * 记录在正常路径上就会建出。
 *
 * 后续各包把自己那一行换成实现，只改自己那一行：解码一帧与处理一帧等。
 */

#include "d3d12_video_exec.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_backend.h"

/* 一条未实现的执行器：写一行种类名（同一类的这一行只写第一次）并返回 E_NOTIMPL。 */
static HRESULT
video_exec_unimplemented(const char *name)
{
   d3d12_log_once("pfnExecuteCommandLists", name,
                  "pfnExecuteCommandLists: the video executor for %s is not "
                  "implemented: the record is not executed, return E_NOTIMPL "
                  "(0x80004001)", name);
   return E_NOTIMPL;
}

static HRESULT
video_exec_decode_frame(struct d3d12_video_exec *ex, const void *payload)
{
   (void)ex;
   (void)payload;
   return video_exec_unimplemented("DECODE_FRAME");
}

/* 本批设备的视频子表。ex 或 ex->dev 为空时没有设备可取子表：写一行原因（种类名、
 * 执行器与设备的取值）、经 *out_hr 交 E_INVALIDARG（与 PanVK 一侧实现收到空执行器
 * 时的返回码相同）并回空。设备在而没有后端表或视频子表时回空、*out_hr 不动。 */
static const struct d3d12_video_backend *
video_exec_backend(const struct d3d12_video_exec *ex, const char *name,
                   HRESULT *out_hr)
{
   if (ex == NULL || ex->dev == NULL) {
      d3d12_log_once("pfnExecuteCommandLists", "video exec without executor",
                     "pfnExecuteCommandLists: cannot execute %s: executor %p, "
                     "device %p; return E_INVALIDARG (0x80070057)",
                     name, (const void *)ex,
                     ex != NULL ? (const void *)ex->dev : NULL);
      *out_hr = E_INVALIDARG;
      return NULL;
   }
   return ex->dev->backend != NULL ? ex->dev->backend->video : NULL;
}

/* 编码一帧：录制时已把记录展开成"输入拷贝伴随段、编码记录、元数据伴随段"，
 * 本行只把编码记录交给延后段。编码执行侧读物理设备的 kmod 设备，编在 PanVK 一侧
 * 的库里，经视频子表的 enc_encode_frame 调用；表项为空（不带 PanVK 的档）时按
 * 未实现处理（与其它视频入口的无 PanVK 构建同一做法）。 */
static HRESULT
video_exec_encode_frame(struct d3d12_video_exec *ex, const void *payload)
{
   HRESULT hr = E_NOTIMPL;
   const struct d3d12_video_backend *video =
      video_exec_backend(ex, "ENCODE_FRAME", &hr);

   if (video != NULL && video->enc_encode_frame != NULL)
      return video->enc_encode_frame(ex, payload);
   if (hr == E_INVALIDARG)
      return hr;
   return video_exec_unimplemented("ENCODE_FRAME");
}

/* 解析编码元数据：与编码一帧同一做法，经视频子表的 enc_resolve_metadata 调用，
 * 表项为空时按未实现处理。 */
static HRESULT
video_exec_resolve_encoder_metadata(struct d3d12_video_exec *ex,
                                    const void *payload)
{
   HRESULT hr = E_NOTIMPL;
   const struct d3d12_video_backend *video =
      video_exec_backend(ex, "RESOLVE_ENCODER_METADATA", &hr);

   if (video != NULL && video->enc_resolve_metadata != NULL)
      return video->enc_resolve_metadata(ex, payload);
   if (hr == E_INVALIDARG)
      return hr;
   return video_exec_unimplemented("RESOLVE_ENCODER_METADATA");
}

static HRESULT
video_exec_write_buffer_immediate(struct d3d12_video_exec *ex,
                                  const void *payload)
{
   return d3d12_video_aux_exec_write_buffer_immediate(ex, payload);
}

static HRESULT
video_exec_begin_query(struct d3d12_video_exec *ex, const void *payload)
{
   (void)ex;
   (void)payload;
   return video_exec_unimplemented("BEGIN_QUERY");
}

static HRESULT
video_exec_end_query(struct d3d12_video_exec *ex, const void *payload)
{
   return d3d12_video_aux_exec_end_query(ex, payload);
}

/* 汇集查询数据一行的入口（d3d12_video_aux.c 的解析一节，声明在 d3d12_video_aux.h）。 */
static HRESULT
video_exec_resolve_query_data(struct d3d12_video_exec *ex, const void *payload)
{
   return d3d12_video_aux_exec_resolve_query_data(ex, payload);
}

static HRESULT
video_exec_set_predication(struct d3d12_video_exec *ex, const void *payload)
{
   return d3d12_video_aux_exec_set_predication(ex, payload);
}

/* 一段伴随段：载荷是这一段取用的命令缓冲数组与条数。一条记录一段，连续几条
 * 不合并。等的是本段的段起点 P。 */
static HRESULT
video_exec_companion(struct d3d12_video_exec *ex, const void *payload)
{
   const struct d3d12_video_cmd_companion *segment = payload;

   if (segment == NULL || segment->count == 0 ||
       segment->count > D3D12_VIDEO_CMD_COMPANION_CMDBUFS) {
      D3D12_LOG_ONCE("invalid companion record",
                     "pfnExecuteCommandLists: a companion segment record is "
                     "invalid: count=%u, the limit is %u, the record is not "
                     "executed", segment != NULL ? (unsigned)segment->count : 0u,
                     D3D12_VIDEO_CMD_COMPANION_CMDBUFS);
      return E_INVALIDARG;
   }

   return d3d12_video_exec_companion(ex, segment->cmdbufs,
                                     (uint32_t)segment->count,
                                     D3D12_VIDEO_WAIT_SEG_START);
}

/* 表按记录种类的取值取下标，下标 0 不用。本表不声明为 const：单测把某一行换成
 * 自己的执行器（例如换掉 DECODE_FRAME 核对接力），后续各包在源码里换自己那一行。 */
struct d3d12_video_exec_ops
   d3d12_video_exec_table[D3D12_VIDEO_EXEC_TABLE_ROWS] = {
      [D3D12_VIDEO_CMD_COMPANION] = {"COMPANION", video_exec_companion},
      [D3D12_VIDEO_CMD_DECODE_FRAME] = {"DECODE_FRAME", video_exec_decode_frame},
      [D3D12_VIDEO_CMD_ENCODE_FRAME] = {"ENCODE_FRAME", video_exec_encode_frame},
      [D3D12_VIDEO_CMD_RESOLVE_ENCODER_METADATA] =
         {"RESOLVE_ENCODER_METADATA", video_exec_resolve_encoder_metadata},
      [D3D12_VIDEO_CMD_WRITE_BUFFER_IMMEDIATE] =
         {"WRITE_BUFFER_IMMEDIATE", video_exec_write_buffer_immediate},
      [D3D12_VIDEO_CMD_BEGIN_QUERY] = {"BEGIN_QUERY", video_exec_begin_query},
      [D3D12_VIDEO_CMD_END_QUERY] = {"END_QUERY", video_exec_end_query},
      [D3D12_VIDEO_CMD_RESOLVE_QUERY_DATA] =
         {"RESOLVE_QUERY_DATA", video_exec_resolve_query_data},
      [D3D12_VIDEO_CMD_SET_PREDICATION] =
         {"SET_PREDICATION", video_exec_set_predication},
   };
