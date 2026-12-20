/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-CORE

/*
 * mirror_test 的 C 一侧：写表核对（pan_wddm_kmod_video.h 的静态内联）真的在 kmod
 * 头里，而那份头的声明与 d3d10umd 的镜像（VideoKmod.h）在同一个编译单元里放不下
 * （extern "C" 的函数不能按参数类型重载）。本文件在 C 里包含 kmod 的头、把核对包成
 * 一个两个编译单元都认的入口：table 按 void * 过来，核对只读表头前 16 字节。
 */

#include "pan_wddm_kmod_video_core.h"

int
pan_wddm_mirror_sub_priv_check(const void *table, uint32_t bytes)
{
   return pan_wddm_kmod_video_sub_priv_check((const RKG_VID_SUB_PRIV *)table,
                                             bytes, NULL, NULL)
             ? 1
             : 0;
}
