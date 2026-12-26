/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoKmod.h --
 *    D3D11 视频（Video*.cpp）与 D3D9 视频（D3D9Video*.cpp）取 kmod 与 panfrost 视频
 *    入口的一个入口头，只做包含：
 *      pan_wddm_fence.h            监视栅栏 struct pan_wddm_fence 与读、GPU 等、GPU 信号；
 *      pan_wddm_kmod_video.h       视频上下文、命令缓冲、32 位映射、提交与 CPU 等栅栏；
 *      pan_wddm_kmod_video_core.h  由单步入口组成的一层（建拆节点上下文、映射、接力、
 *                                  写表提交与 CPU 等栅栏），回调表与节点上下文结构；
 *      pan_wddm_video.h            panfrost 的视频取数口（由屏取 kmod 设备、平面与
 *                                  光栅表面在分配里的位置、状态保存与还原）。
 *    四个头只含标准头与主仓库契约头（rk3588gpu_wddm.h，目录由构建选项
 *    rk3588gpu-driver-dir 给），都带 extern "C" 守卫：前端与 kmod、panfrost 的 C 定义
 *    共用同一份类型与原型，编译器核签名，不再有镜像。纯软件档由 meson 编入
 *    PanfrostStubs.c 的空实现（返回 NULL / -ENOSYS）。
 *
 *    每个视频节点（节点 1 VDPU381：H.264、HEVC、VP9；节点 2 VDPU981：AV1）在一台
 *    设备上各有一份上下文、一块命令缓冲与一条监视栅栏；公共层（VideoCore.h 的
 *    VideoNodeCtx）按 struct pan_wddm_kmod_video_core_ctx 的布局持有它（static_assert
 *    逐字段锁住），建与拆在 kmod 的 C 层（pan_wddm_kmod_video_core.c）。
 * 文档：VID-D11V-CORE
 */
#pragma once

#include "panfrost/lib/kmod/pan_wddm_fence.h"
#include "panfrost/lib/kmod/pan_wddm_kmod_video.h"
#include "panfrost/lib/kmod/pan_wddm_kmod_video_core.h"
#include "gallium/drivers/panfrost/pan_wddm_video.h"
