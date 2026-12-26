/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_NIR_MESH_SETUP_H
#define PANVK_NIR_MESH_SETUP_H

#include "panvk_nir_lower_mesh.h"

/* 驱动生成的准备内核：一次网格绘制开头由一个计算调用算出本次绘制的网格组数与批
 * 计划，写进 heap 起点的控制块（panvk_mesh_plan.h 的 struct panvk_mesh_ctrl）。
 *
 * 工作组 1×1×1，只有一个调用。两种模式由控制块的 mode 字决定：
 *   - PANVK_MESH_SETUP_DRAW：读控制块的 grid，按组数规则算本次绘制的组数，写
 *     total，再按命令流写进 plan_B 的一批组数写批计划；
 *   - PANVK_MESH_SETUP_AFTER_TASK：读任务主段原子加到 mesh_total 的组数，按 plan_B
 *     写批计划。
 * 批计划是批数 plan_n 与末批组数 plan_last，判定与 panvk_mesh_batch_plan 相同。
 * 直接绘制时 CPU 算同一份，不派发这个内核；间接绘制与任务批之后的批计划只在 GPU 上
 * 知道。
 *
 * sysval 只有 heap 描述符单元的地址，由调用方给的回调取：驱动取图形 sysval 的
 * mesh.heap_cell，离线单测给常数。其余参数都是控制块的字段，因此生成的 NIR 不依赖
 * PAN_ARCH。生成后不做驱动的预处理：调用方编译前要对它运行一次 preprocess_nir。
 *
 * 按驱动的方式编出来之后，着色器只读一个 8 字节的推常量字：图形 sysval 里
 * mesh.heap_cell 那一个（panvk_vX_shader_variants.c 的 panvk_mesh_load_sysval）。派发时只需
 * 写这 8 字节，取值是 heap 描述符单元的地址。
 *
 * 返回生成的 NIR；内存不够时为 NULL（nir_builder 无法创建着色器）。
 */
nir_shader *panvk_nir_build_mesh_setup(
   const struct nir_shader_compiler_options *options,
   const struct panvk_mesh_sysval_loader *loader);

#endif /* PANVK_NIR_MESH_SETUP_H */
