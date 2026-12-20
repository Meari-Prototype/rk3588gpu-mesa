/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_TIMEBASE_H
#define PAN_TIMEBASE_H

#include <stdint.h>

#define PAN_TIMEBASE_NSEC_PER_SEC UINT64_C(1000000000)

/* GPU 计数器换算成纳秒。
 *
 * 输入是命令流里写下的硬件计数器值（KMD 的 GPU_TIMESTAMP 计数，频率是开机取的
 * CNTFRQ_EL0 / QPC 频率，本板 24 MHz；见 rk3588gpu-win/driver/device.c 的
 * CsfTimebasePick），freq 是同一个计数器的频率。D3D 的 TIMESTAMP 查询结果就是这个
 * 纳秒值，TIMESTAMP_DISJOINT 报的频率是每秒 1e9 个计数（见 pan_context.c 的
 * get_query_result），应用按 时间戳差 / 频率 得秒数。
 *
 * 先除后乘。写成 (gpu_time * 1e9) / freq 时，计数器值超过 2^64 / 1e9（24 MHz 下约 12
 * 分钟、10 MHz 下约 30 分钟）就溢出，纳秒值回绕，D3D 的两次时间戳会读成倒退。计数器
 * 从开机算起，开发板很容易越过。先除后乘把余数单独换算，余数 < freq，乘 1e9 不溢出。
 *
 * freq 为 0 表示 KMD 没报时间基，此时没有换算依据：返回 0（Release 版 assert 不生效，
 * 原样做除法会让调用进程除零崩掉）。
 */
static inline uint64_t
pan_timebase_to_ns(uint64_t freq, uint64_t gpu_time)
{
   if (freq == 0)
      return 0;

   return (gpu_time / freq) * PAN_TIMEBASE_NSEC_PER_SEC +
          ((gpu_time % freq) * PAN_TIMEBASE_NSEC_PER_SEC) / freq;
}

#endif /* PAN_TIMEBASE_H */
