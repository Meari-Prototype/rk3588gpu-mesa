/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Meari
 */

#ifndef D3D10UMD_D3D9_TIMING_H
#define D3D10UMD_D3D9_TIMING_H

#include <stdint.h>

#include "util/os_time.h"
#include "util/u_debug.h"

/* 绘制计时的开关与取时。开关缺省关闭：打开后每次绘制多写一行日志、多读几次
 * 时钟，日志本身会改变帧时间，只在定位帧时间时打开。开关与日志行见
 * rk3588gpu-win/docs/d3d9/testing/apps/testing.md 的"绘制计时"一节。
 *
 * 同一个变量也打开 panfrost 的批次计时（panfrost/pan_batch_timing.h）：每提交
 * 一个批次写一行 "panfrost timing: batch ..."，把两次绘制之间的时间分成前端与
 * 运行时的工作、换帧缓冲本体、取批、建批、提交、等待、回收与缓冲对象。两边的
 * 文档：D9
 * 行按同一个开关成对出现，判读见同一节的"绘制计时"。 */
namespace d3d10umd_d9timing {

inline bool
Enabled()
{
   static int enabled = -1;

   if (enabled < 0)
      enabled = debug_get_bool_option("RK_UMD_D3D9_TIMING", false) ? 1 : 0;
   return enabled != 0;
}

inline uint64_t
NowNs()
{
   return os_time_get_nano();
}

/* 两个时刻之间的微秒数。调用方保证 end 不早于 start。 */
inline unsigned
ElapsedUs(uint64_t start_ns, uint64_t end_ns)
{
   return (unsigned)((end_ns - start_ns) / 1000u);
}

} /* namespace d3d10umd_d9timing */

#endif /* D3D10UMD_D3D9_TIMING_H */
