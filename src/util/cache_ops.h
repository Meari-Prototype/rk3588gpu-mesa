/*
 * Copyright © 2025 Collabora Ltd.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef UTIL_CACHE_OPS_H
#define UTIL_CACHE_OPS_H

#include <stdbool.h>
#include <stddef.h>

#include "detect_arch.h"
#include "u_cpu_detect.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Returns true if we have cache operations available */
static inline bool
util_has_cache_ops(void)
{
   /* TODO: Port to MSVC if and when we have Windows hardware drivers that
    * need cache flushing ops.
    *
    * Windows 的用户态不能执行 `mrs ctr_el0` 与 `dc cvac`/`dc civac`，进程会以
    * STATUS_ILLEGAL_INSTRUCTION（0xC000001D）退出，所以 `_WIN32` 一律按"没有用户态
    * 缓存操作"回答，与 meson 在 Windows 上选
    * cache_ops_windows.c（粒度固定 64 字节、维护为空）是同一份结论。写 _WIN32
    * 而不是只写 _MSC_VER：不走 clang-cl 的 Windows 档（如来宾档）同样不能落到
    * 那几条指令上。
    */
#if defined(_MSC_VER) || defined(_WIN32)
   return false;
#endif

#if DETECT_ARCH_X86
   return util_get_cpu_caps()->has_sse2;
#elif DETECT_ARCH_X86_64 || DETECT_ARCH_AARCH64
   return true;
#else
   return false;
#endif
}

/** Returns the cache granularity
 *
 * This is the maximum number of bytes that may be overwritten as the result
 * of a cache flush or cache line eviction.  On big.LITTLE platforms, the
 * cache flush helpers may sometimes operate at a smaller granularity but may
 * also round up to at most util_cache_granularity().
 *
 * Vulkan drivers should return this as nonCoherentAtomSize.
 */
size_t util_cache_granularity(void);

/** Flushes a range to main memory */
void util_flush_range(void *start, size_t size);

/** Flushes a range to main memory and invalidates those cache lines */
void util_flush_inval_range(void *start, size_t size);

/** Flushes a range to main memory without fencing
 *
 * This is for the case where you have a lot of ranges to flush and want to
 * avoid unnecessary fencing.  In this case, call
 *
 *    util_pre_flush_fence()
 *    util_flush_range_no_fence()
 *    util_flush_range_no_fence()
 *    util_post_flush_fence()
 */
void util_flush_range_no_fence(void *start, size_t size);

/** Flushes a range to main memory and invalidates those cache lines without
 * fencing
 *
 * This is for the case where you have a lot of ranges to flush and invalidate
 * and want to avoid unnecessary fencing.  In this case, call
 *
 *    util_pre_flush_fence()
 *    util_flush_inval_range_no_fence()
 *    util_flush_range_no_fence()
 *    util_flush_inval_range_no_fence()
 *    util_post_flush_inval_fence()
 */
void util_flush_inval_range_no_fence(void *start, size_t size);

/** Fence between memory access and cache flush operations
 *
 * see util_flush_range_no_fence()
 */
void util_pre_flush_fence(void);

/** Fence between cache flush operations and memory access
 *
 * see util_flush_range_no_fence()
 */
void util_post_flush_fence(void);

/** Fence between cache invalidate operations and memory access
 *
 * see util_flush_inval_range_no_fence()
 */
void util_post_flush_inval_fence(void);

#ifdef __cplusplus
}
#endif

#endif /* UTIL_CACHE_OPS_H */
