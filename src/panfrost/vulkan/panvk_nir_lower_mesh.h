/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_NIR_LOWER_MESH_H
#define PANVK_NIR_LOWER_MESH_H

#include <stdbool.h>

#include "panvk_mesh_layout.h"

struct nir_builder;
struct nir_def;
struct nir_shader;

/* 主段降低与光栅段生成要取的图形 sysval。
 *
 * 两处都收一个回调，由驱动在图形 sysval 缓冲里取值，由离线单测填常数。这样这两个
 * 降低文件不引用每架构编译的 panvk_graphics_sysvals，单测可以在主机上单独链接。
 *
 * 本次绘制与当前批的参数不在这里：它们由命令流写进 heap 起点的网格控制块
 * （panvk_mesh_plan.h 的 struct panvk_mesh_ctrl），降低时按字段偏移读全局内存。
 */
enum panvk_mesh_sysval {
   /* 本条 GPU 队列的 poly heap 描述符单元的 GPU 地址（struct poly_heap 的起点，
    * 64 位）。按 bit_size 64 取，降低时再按 base 字段的偏移读一次 heap 本体起点。 */
   PANVK_MESH_SYSVAL_HEAP_CELL,
};

typedef struct nir_def *(*panvk_mesh_sysval_load)(
   struct nir_builder *b, enum panvk_mesh_sysval sysval, unsigned bit_size,
   void *data);

struct panvk_mesh_sysval_loader {
   panvk_mesh_sysval_load load;
   void *data;
};

/* 把应用的网格着色器（nir_lower_io 之后、已经是 MESA_SHADER_MESH）降成计算着色器：
 * 数量进共享内存与槽头、工作组号按应用网格还原（有任务段时按任务记录还原）、输出写
 * 进 heap 上本组的输出槽、屏障补上全局内存的模式、首尾各加一条工作组屏障，末尾写
 * 顶点数数组与三个计数。
 *
 * has_task 是编译期的一条：管线带任务段时这一份网格着色器要从任务记录还原组号并读
 * payload，否则按控制块的 grid 还原、payload 读成 0。两种编成不同的二进制。
 *
 * 返回假时不保证 NIR 完整，*reject_reason 是英文原因串，由调用方写一行日志：输出
 * 上限超出 256 或为 0、工作组超过 128 个调用、读自己的输出、NV 网格的图元数输出、
 * 输出图元类型不是点线三角、输出槽超过 32 个、输出分量超过 32 位。
 *
 * 成功时 *layout_out 是这一份着色器的输出槽布局，主段与光栅段、命令录制共用它；
 * 本函数把各槽的分量类型与 16 位位填好。
 *
 * 调用前的要求：return 已由 nir_lower_returns 降掉（末块没有 return），输出已由
 * nir_lower_io 降成 store_per_vertex_output / store_per_primitive_output，
 * nir_shader_gather_info 已算出 outputs_written 与 per_primitive_outputs。任务
 * payload 的变量可以由调用方先降成显式偏移，也可以留给本函数：本函数对
 * nir_var_mem_task_payload 的显式化是幂等的，排位置的规则与任务主段相同。
 */
bool panvk_nir_lower_mesh_main(struct nir_shader *nir,
                               const struct panvk_mesh_sysval_loader *loader,
                               bool has_task,
                               struct panvk_mesh_layout *layout_out,
                               const char **reject_reason);

#endif /* PANVK_NIR_LOWER_MESH_H */
