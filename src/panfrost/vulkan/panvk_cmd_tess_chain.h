/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS

#ifndef PANVK_CMD_TESS_CHAIN_H
#define PANVK_CMD_TESS_CHAIN_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "panvk_macros.h"

struct panvk_cmd_buffer;
struct panvk_draw_info;
struct panvk_shader;
struct panvk_tess_draw_addrs;

/* 软件顶点着色器、外壳与域着色器共用的 poly_vertex_params：从应用的顶点/索引
 * 缓冲取控制点，软件顶点着色器写进命令缓冲内存里的顶点输出缓冲。地址写进图形
 * sysval 的 poly.vertex_params，所以要在 prepare_draw 打包推常量之前调用。
 *
 * 输出缓冲尺寸超过 32 位、或命令缓冲内存分不出来时返回 false，调用方丢弃这次
 * 绘制；两种原因都限次写一行英文日志。
 */
bool panvk_per_arch(cmd_tess_upload_vertex_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs);

/* 细分直接绘制的派发链：软件顶点着色器写控制点，外壳着色器按补丁运行，细分器先数
 * 索引数、前缀和从 heap 分索引缓冲并写输出绘制参数、再带计数生成索引。rast 由
 * 绘制入口在计算之后发，按细分器给出的 u32 索引间接绘制。
 *
 * tcs 可以为 NULL：Vulkan 允许管线里只有域着色器，但本次实现丢弃这种绘制，
 * panvk_tess_fill_direct_params 已经返回 false，调用方不会再进这里。tes 必须非空。
 * addrs 要整份：六段地址（poly_tess_params、四块命令缓冲内存、poly heap 的描述符与
 * 起点）都由 cmd_tess_upload_direct_params 填，细分转储按它们拷快照，缺一段就跳过
 * 并写原因。返回 false 表示这次绘制不发 rast：补丁数为 0，或 heap 无法创建（已写
 * 原因日志）。
 */
bool panvk_per_arch(cmd_tess_launch_chain)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *tcs,
   const struct panvk_shader *tes, const struct panvk_shader *sw_vs,
   const struct panvk_draw_info *draw,
   const struct panvk_tess_draw_addrs *addrs);

/* RK_VK_TESS_DIAG=2：解读本命令缓冲留下的细分器输出快照并写日志，随后清空记录。
 * 在命令缓冲重置或销毁、内存池回收之前调用。Vulkan 规定重置与销毁时命令缓冲不在
 * 执行中，快照此时已写完；设备丢失时快照停在丢失前拷到的内容。
 */
void panvk_per_arch(cmd_tess_dump_flush)(struct panvk_cmd_buffer *cmdbuf);

#endif
