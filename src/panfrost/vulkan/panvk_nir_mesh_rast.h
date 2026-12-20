/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_NIR_MESH_RAST_H
#define PANVK_NIR_MESH_RAST_H

#include <stdbool.h>
#include <stdint.h>

#include "panvk_nir_lower_mesh.h"

struct nir_shader;
struct nir_shader_compiler_options;

/* 生成网格着色器的光栅段：硬件顶点着色器，每个顶点按顶点号从 poly heap 上的输出槽
 * 取一个图元的角，写 varying。
 *
 * 顶点号先在本批各组的顶点数数组（主段末尾写、命令流随后派发前缀和）上二分查找本组
 * 的组号，再由本地号拆出图元与角；槽区起点、顶点数数组起点与本批组数从 heap 起点的
 * 网格控制块读（panvk_mesh_plan.h）。本批压缩后的顶点数是这一段被派发的顶点数。
 *
 * layout 是主段降低时得到并记下分量类型的布局（panvk_mesh_layout.h）；主段、光栅段
 * 与命令录制共用它。options 是顶点阶段的 NIR 编译选项。loader 取 heap 描述符单元的
 * 地址，与主段用同一个回调。
 *
 * view_mask 是渲染的视图掩码，0 表示不是多视图渲染。不为 0 时每个输出按掩码的每一位
 * 各写一份按视图的输出，位置只在控制块的 view_index 等于该视图时有效（见实现文件
 * 开头的说明）。
 *
 * 名字取调用方给的 name，驱动用 "mesh-rast"。
 *
 * 生成后不做驱动的预处理：调用方编译前要对它运行一次 pan_preprocess_nir（与几何
 * 着色器的光栅段相同）。
 */
nir_shader *panvk_nir_build_mesh_rast(
   const struct panvk_mesh_layout *layout,
   const struct nir_shader_compiler_options *options,
   const struct panvk_mesh_sysval_loader *loader, uint32_t view_mask,
   const char *name);

#endif /* PANVK_NIR_MESH_RAST_H */
