/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * test-desc-64k.cpp 用的 v10 描述符解包函数（实现在 test-desc-64k-unpack.c）。
 * genxml 生成的解包宏把整数直接赋给枚举成员，只能按 C 编译，所以解包放在 C 文件
 * 里，解出的字段按整数交给 C++ 的单测核对。
 * 文档：VK-DEV-SPARS
 */

#ifndef TEST_DESC_64K_H
#define TEST_DESC_64K_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* GENERIC_PLANE 的布局字段 */
struct il64k_plane_fields {
   unsigned clump_ordering;
   uint64_t pointer;
   uint64_t size;
   uint32_t row_stride;
   uint64_t slice_stride;
   unsigned width, height;
};

/* RGB_RENDER_TARGET、ZS_TARGET 与 S_TARGET 的布局字段；write_format 只对深度、
 * 模板目标有意义，write_enable 只对颜色目标有意义 */
struct il64k_target_fields {
   unsigned block_format;
   unsigned msaa;
   unsigned write_format;
   unsigned write_enable;
   uint64_t base;
   uint64_t row_stride;
   uint64_t surface_stride;
};

/* v10 枚举值，供 C++ 一侧核对 */
unsigned il64k_v10_block_format_interleaved_64k(void);
unsigned il64k_v10_clump_ordering_interleaved_64k(void);
unsigned il64k_v10_msaa_single(void);
unsigned il64k_v10_zs_format_d32(void);
unsigned il64k_v10_s_format_s8(void);

/* 各描述符的字节数 */
unsigned il64k_v10_plane_size(void);
unsigned il64k_v10_rt_size(void);
unsigned il64k_v10_zs_target_size(void);
unsigned il64k_v10_s_target_size(void);

void il64k_v10_unpack_generic_plane(const void *payload,
                                    struct il64k_plane_fields *out);
void il64k_v10_unpack_rgb_rt(const void *payload,
                             struct il64k_target_fields *out);
void il64k_v10_unpack_zs_target(const void *payload,
                                struct il64k_target_fields *out);
void il64k_v10_unpack_s_target(const void *payload,
                               struct il64k_target_fields *out);

#ifdef __cplusplus
}
#endif

#endif
