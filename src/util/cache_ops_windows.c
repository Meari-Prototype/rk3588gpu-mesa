/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Windows 的 util 缓存操作：粒度取固定值，缓存维护一律不在这里做。
 *
 * 为什么不是 cache_ops_aarch64.c：那个文件用 `mrs ctr_el0` 取粒度、用 `dc cvac` /
 * `dc civac` 做维护。Windows 的用户态执行这几条指令会以
 * STATUS_ILLEGAL_INSTRUCTION（0xC000001D）退出。
 * 为什么不是 cache_ops_null.c：那个文件的 util_cache_granularity() 回 0，
 * pan_kmod_queue_bo_map_sync() 与取整调用方按它对齐会除零或对齐到 0。
 *
 * 维护函数写成空操作而不是 UNREACHABLE：走到这里是调用方的缺陷（应当先看
 * util_has_cache_ops()），空操作最多丢一次维护，UNREACHABLE 会让进程直接退出。
 * Windows 上真正做维护的是内核：可缓存的分配由 WDDM 后端经 Escape 0xE12 交内核
 * 按地址做（pan_wddm_kmod.c 的 wddm_flush_bo_map_syncs）。
 */

#include "cache_ops.h"
#include "cache_ops_windows.h"

#include "util/macros.h"

size_t
util_cache_granularity(void)
{
   return util_cache_granularity_windows();
}

void
util_flush_range(UNUSED void *start, UNUSED size_t size)
{
}

void
util_flush_inval_range(UNUSED void *start, UNUSED size_t size)
{
}

void
util_flush_range_no_fence(UNUSED void *start, UNUSED size_t size)
{
}

void
util_flush_inval_range_no_fence(UNUSED void *start, UNUSED size_t size)
{
}

void
util_pre_flush_fence(void)
{
}

void
util_post_flush_fence(void)
{
}

void
util_post_flush_inval_fence(void)
{
}
