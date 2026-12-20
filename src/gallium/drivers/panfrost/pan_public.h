/*
 * Copyright (C) 2018 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_PUBLIC_H
#define PAN_PUBLIC_H

#ifdef __cplusplus
extern "C" {
#endif

struct pipe_screen;
struct pipe_screen_config;
struct renderonly;

#ifdef _WIN32
struct pan_kmod_dev;

/* Windows 建屏入口（不经 fd）。kmod_dev 由调用方建好（pan_wddm_kmod_dev_create /
 * _from_rt），所有权一经传入即归 gallium：成功后由 screen 销毁时毁它；失败时（含 OOM）
 * 也已在本函数内毁掉，调用方不得再碰它。ro 在 Windows 下传 NULL。
 * _from_rt 给的 xctx 归调用方：screen 销毁之后再调 pan_wddm_xport_d3dddi_ctx_free。
 */
struct pipe_screen *
panfrost_create_screen(struct pan_kmod_dev *kmod_dev,
                       const struct pipe_screen_config *config,
                       struct renderonly *ro);
#else
struct pipe_screen *
panfrost_create_screen(int fd, const struct pipe_screen_config *config,
                       struct renderonly *ro);
#endif

/* 打开本屏的盘上着色器缓存，已打开时不重复打开。非 Windows 上建屏时已经打开。
 * Windows 上建屏不打开，由没有运行时着色器缓存接口的前端在屏建好之后调一次：
 * D3D9（d3d10umd target 的 d3d10_panfrost.c，D3D9 建设备时）与 OpenCL
 *（pipe-loader 的 WDDM 后端），都在 debug_screen_wrap 之前调。
 * D3D10/11 用运行时的着色器缓存，不调它。pscreen 必须是 panfrost 屏本身，
 * 不能是 debug_screen_wrap 包过的屏。打不开时不缓存，原因写一次日志。 */
void
panfrost_screen_open_disk_cache(struct pipe_screen *pscreen);

#ifdef __cplusplus
}
#endif

#endif
