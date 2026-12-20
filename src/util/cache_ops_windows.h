/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

#ifndef UTIL_CACHE_OPS_WINDOWS_H
#define UTIL_CACHE_OPS_WINDOWS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Windows 上的缓存维护：用户态一条缓存指令都不执行。
 *
 * 1. ARM64 的用户态不能读 CTR_EL0，也不能执行 DC CVAC/DC CIVAC：这两类指令在 EL0
 *    上要 SCTLR_EL1.UCI/UCT 一类开关放行，Windows 不放行。执行的结果是进程以
 *    STATUS_ILLEGAL_INSTRUCTION（0xC000001D）退出——开发板读数里 llama.cpp、ncnn
 *    只要枚举 Vulkan 设备就退出（连 CPU 一档也是），整条 Vulkan 线都是这个原因。
 * 2. 缓存维护在 Windows 上归 VidMm 与内核驱动。可缓存（DXGK_ALLOCATIONINFOFLAGS
 *    的 Cached）的光圈段分配，用户态在映射边界请内核按地址做：WDDM 后端经
 *    Escape 0xE12 交内核（见 pan_wddm_kmod.c 的 wddm_flush_bo_map_syncs），与 Linux
 *    上 panthor 把 DRM_IOCTL_PANTHOR_BO_SYNC 交给内核是同一个位置。
 *
 * 因此本平台 util 一侧只有一样东西有意义：缓存粒度。它只用于取整（非一致原子大小、
 * 映射边界的对齐），不产生任何指令。固定 64 字节的出处：
 *   - RK3588 是 4×Cortex-A76 + 4×Cortex-A55。
 *   - 两颗核复位值下 CTR_EL0 的 CWG（[27:24]）与 DminLine（[19:16]）都是 0b0100，
 *     即 4 << 4 = 64 字节。字段编码见 Arm ARM DDI0487 D17.2.31（CTR_EL0），复位值
 *     见 Cortex-A76 TRM（100798）与 Cortex-A55 TRM（101398）的 Cache Type Register
 *     一节。两者是这颗芯片上唯一会跑驱动代码的核。
 *   - 同一块板上的 Linux arm64 内核 cache_line_size() 也报 64。
 * 取固定值还有一个理由：所有核的粒度相同，64 是上界，按它取整不会把改动扩到一行
 * 以外（CTR_EL0.CWG 在 big.LITTLE 上取各核最大值，取 64 与那个做法一致）。
 */
#define UTIL_CACHE_OPS_WINDOWS_GRANULE 64u

/* 固定粒度（只用于取整；见上） */
static inline size_t
util_cache_granularity_windows(void)
{
   return (size_t)UTIL_CACHE_OPS_WINDOWS_GRANULE;
}

/*
 * Windows 构建里没有用户态缓存操作。与 cache_ops.h 的 util_has_cache_ops() 在
 * _WIN32 下的结论是同一份：调用方（pan_kmod_can_sync_bo_map_from_userland 等）
 * 据此改走内核一侧，所以任何一个调用点都不会走到 no-op 的 flush。
 */
static inline bool
util_has_user_cache_ops_windows(void)
{
   return false;
}

#ifdef __cplusplus
}
#endif

#endif /* UTIL_CACHE_OPS_WINDOWS_H */
