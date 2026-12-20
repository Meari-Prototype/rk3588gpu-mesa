/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreVpHw.h --
 *    视频处理的执行层：把一次通过分流判定的处理交给 RGA3。
 *
 *    三个入口（D3D11 的 VideoVpBlt、D3D9 的 VideoProcessBlt 与 VideoProcessBltHD）
 *    在逐层准备与 alpha 填充的判定之后调本层。本层由四步组成：
 *      · 由一次的绘制描述（VideoCoreVpBltDesc）填分流判定的中立描述
 *        （VideoCoreVpHwRouteOf，纯函数，单测直接调）；
 *      · 按判定通过时的请求写表（rga3_build）；
 *      · 按 3D → RGA3 → 3D 的次序提交（提交前的等待、提交、提交之后的等待）；
 *      · 输出表面按"被外部写过"处理、每块表面记一次作业跟踪、计数与日志。
 *
 *    判定只在 vcore_rga3_route 一处，本层不另做判断：它只把绘制描述换成中立描述、
 *    按判定结果提交，或在任何一步不成立时回"交 GPU"，由入口在 GPU 上画。
 *    系统页面与资源寿命的保证在表面一侧（VideoCoreVp.h 的跟踪槽与
 *    VideoResource 的 map_va），本层只记下本作业的上下文与栅栏值。
 *
 *    本头只给 C++ 文件包含，不需要 D3D 的头：绑定的各字段由入口按自己的设备填。
 * 文档：VID-D11V-RGA
 */
#pragma once

#include <stdint.h>

#include "VideoCoreVp.h"

struct pipe_context;
struct pan_kmod_dev;
struct VideoNodeCtx;
struct VideoCoreLostSink;

/* 一次调用的结果。HANDLED：作业已提交，输出由 RGA3 写，入口直接回成功；
 * USE_GPU：这一次没有交硬件（原因已写日志，或已计在 counters 的某一项），入口照
 * 起点在 GPU 上画；LOST：设备丢失，已按解码的规则上报，入口按起点的失败处理。 */
enum VideoCoreVpHwResult {
   VIDEO_VP_HW_HANDLED = 0,
   VIDEO_VP_HW_USE_GPU,
   VIDEO_VP_HW_LOST,
};

/* 一次调用的绑定。ctx 是单元 7 的上下文（只在路径可能交硬件时取，否则为空）；
 * disabled 指向设备的停用标志（提交失败且不是设备丢失时置位）；allowed 与 node
 * 是分流判定第 1 步的两项读数；lost 是设备丢失的上报口（与解码同一份，可为空）。
 * counters 的一份计数属于调用方，本层只记。 */
struct VideoCoreVpHwBind {
   struct pipe_context           *pipe;
   struct pan_kmod_dev           *dev;
   struct VideoNodeCtx           *ctx;
   bool                          *disabled;
   bool                           allowed;
   bool                           node;
   struct VideoCoreVpCounters    *counters;
   const struct VideoCoreLostSink *lost;
};

/* 由一次的绘制描述填分流判定的中立描述（纯逻辑：不访问设备、不分配内存、不写
 * 日志）。desc 的每一层给出输入的表面与几何、流状态、平面 alpha 与像素 alpha；
 * 输出一侧给出格式、表面、输出目标矩形与 alpha 填充。拦截到层数超出中立描述的
 * 上限等无法表达的情形时返回 false（调用方按"交 GPU"处理）。 */
bool
VideoCoreVpHwRouteOf(const struct VideoCoreVpHwBind *bind,
                     const struct VideoCoreVpBltDesc *desc,
                     struct vcore_rga3_route_in *out);

/* 交一次视频处理：判定、写表、3D → RGA3 → 3D 的次序、提交、跟踪与计数。
 * 返回 HANDLED 时 desc 的输出表面已由 RGA3 写过（入口不再画）；其余两种返回值
 * 见 VideoCoreVpHwResult。 */
enum VideoCoreVpHwResult
VideoCoreVpHwBlt(const struct VideoCoreVpHwBind *bind,
                 const struct VideoCoreVpBltDesc *desc);
