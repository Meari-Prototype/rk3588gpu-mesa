/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TargetScreenStub.c -- 单测用的 target 层建屏与拆屏入口。
 *
 * 真实实现在 src/gallium/targets/d3d10umd/d3d10_gdi.c，编在 UMD 的 DLL 里，
 * 不在 libd3d10umd 中。前端的 Device.cpp、D3D9Adapter.cpp 与 D3D9State.cpp
 * 引用这两个入口（声明见 D3D9Private.h），链接 libd3d10umd 而不建设备的单测
 * 程序带上本文件满足链接。两个入口在这些单测里都不会被调用：建屏返回 NULL，
 * 拆屏什么也不做。
 * 文档：D3D
 */

#include <stdbool.h>
#include <stddef.h>

struct pipe_screen;

struct pipe_screen *
d3d10_create_device_screen(void *h_rt_adapter, const void *p_adapter_callbacks,
                           void *h_rt_device, const void *p_kt_callbacks,
                           bool open_disk_cache, void **cookie);
void
d3d10_destroy_device_screen(struct pipe_screen *screen, void *cookie);

struct pipe_screen *
d3d10_create_device_screen(void *h_rt_adapter, const void *p_adapter_callbacks,
                           void *h_rt_device, const void *p_kt_callbacks,
                           bool open_disk_cache, void **cookie)
{
   (void)h_rt_adapter;
   (void)p_adapter_callbacks;
   (void)h_rt_device;
   (void)p_kt_callbacks;
   (void)open_disk_cache;
   if (cookie != NULL)
      *cookie = NULL;
   return NULL;
}

void
d3d10_destroy_device_screen(struct pipe_screen *screen, void *cookie)
{
   (void)screen;
   (void)cookie;
}
