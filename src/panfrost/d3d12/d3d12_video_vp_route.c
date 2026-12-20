/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理的分流接入点（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 接口在 d3d12_video_vp.h：录制入口在每帧核对、查找表核对与取平面信息之后调用
 * 一次；本文件转调各硬件路径的预判，按帧参数、平面布局与处理器状态选出本帧的
 * 执行路径，并用 *why 交出这一路的说明供关键行与详细行使用。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_vp.h"

enum d3d12_video_vp_route
d3d12_video_vp_route_of(
   struct d3d12_device *dev, struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, bool lut_composite,
   const char **why)
{
   return d3d12_vp_rga3_route_check(dev, proc, out, in, n, planes,
                                    lut_composite, why);
}
