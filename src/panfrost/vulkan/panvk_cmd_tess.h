/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS

#ifndef PANVK_CMD_TESS_H
#define PANVK_CMD_TESS_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "panvk_macros.h"

struct panvk_cmd_buffer;
struct panvk_draw_info;
struct panvk_shader;

/* 细分直接绘制的参数缓冲与四块命令缓冲内存的地址。
 *
 * params 是 poly_tess_params 的地址，细分三段（外壳、细分器、域）都从图形 sysval
 * 的 poly.tess_params 取它。四块内存按 hk 的次序排在同一段里：外壳输出缓冲、
 * 坐标分配表、计数、输出绘制参数；细分器在前缀和那一步把索引缓冲从 poly heap
 * 里分出来，不在这四块里。
 */
struct panvk_tess_draw_addrs {
   uint64_t params;

   uint64_t tcs_buffer;
   uint64_t coord_allocs;
   uint64_t counts;
   uint64_t out_draws;

   /* poly heap 的描述符与堆起点：补丁坐标由细分器从堆里分，域着色器按
    * patch_coord_buffer（堆起点）加分配表里的偏移读。 */
   uint64_t heap;
   uint64_t heap_base;

   /* 每实例补丁数与补丁总数（已乘实例数），CPU 已知，供统计与核对用。 */
   uint32_t in_patches;
   uint32_t nr_patches;
};

/* 直接绘制时由 CPU 填 poly_tess_params，四块内存在命令缓冲内存里分，并把地址
 * 写进这次绘制的图形 sysval。tcs 与 tes 是绑定的两个阶段：外壳的一份给输出布局，
 * 两阶段合并后的信息给域、间隔、绕向与点模式。补丁控制点数取动态状态。
 *
 * 尺寸超过 32 位或命令缓冲内存分配失败时返回 false，调用方丢弃这次绘制；超限会
 * 限次写一行英文日志。设备级 poly heap 无法创建时同样返回 false。
 */
bool panvk_per_arch(cmd_tess_upload_direct_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *tcs, const struct panvk_shader *tes,
   struct panvk_tess_draw_addrs *out);

#endif
