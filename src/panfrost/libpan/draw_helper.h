/*
 * Copyright 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <stdatomic.h>
#include <stdint.h>
#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"

#pragma once

#if (PAN_ARCH == 6 || PAN_ARCH == 7)
/* Keep in sync with panvk_varying_buf_id */
enum panlib_varying_buf_id {
   PANLIB_VARY_BUF_GENERAL,
   PANLIB_VARY_BUF_POSITION,
   PANLIB_VARY_BUF_PSIZ,

   /* Keep last */
   PANLIB_VARY_BUF_MAX,
};

struct libpan_draw_helper_index_min_max_result {
    uint32_t min;
    uint32_t max;
};

struct libpan_draw_helper_varying_buf_info {
    uint64_t address;
    uint32_t size;
    atomic_uint offset;
};

struct libpan_draw_helper_attrib_buf_info {
    uint32_t divisor;
    uint32_t stride;
    bool per_instance;
};

struct libpan_draw_helper_attrib_info {
    uint32_t base_offset;

    /* When the attribute is per instance, the stride otherwise 0 */
    uint32_t stride;
};
#endif

#if PAN_ARCH >= 10
/*始实例修正内核（draw_helper.cl 的 panlib_istat_instance_offsets）的参数：按位
 * 置号掩码把驱动集里这些属性的 Offset（字 2）加上"起始实例 × 步长"（字 4，取驱动
 * 集里刚补进去的运行期值），按 32 位取模。一个线程执行一次。
 *
 * 字段的次序与类型和内核的参数逐个相同，四项排完正好 24 字节、没有填充；生成的
 * panlib_istat_instance_offsets_args 与它同布局，派发时填那一份。 */
struct libpan_istat_instance_offsets_args {
    /* 驱动集的 GPU 地址。 */
    uint64_t driver_set;

    /* 本条命令的绘制参数地址（已加参数缓冲里这一条命令的偏移）。起始实例在
     * VkDrawIndirectCommand 的字 3（偏移 12）、VkDrawIndexedIndirectCommand 的
     * 字 4（偏移 16），按 0算。 */
    uint64_t draw_params;

    /* 要修正的属性位置号：位 i 置 1 表示位置号 i。 */
    uint32_t attrib_mask;

    /* 绘制带索引时为真：起始实例取第 4 个字，否则取第 3 个。 */
    uint32_t indexed;
};
#endif
