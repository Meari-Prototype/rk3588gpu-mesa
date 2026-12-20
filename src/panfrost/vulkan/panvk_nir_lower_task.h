/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_NIR_LOWER_TASK_H
#define PANVK_NIR_LOWER_TASK_H

#include <stdbool.h>
#include <stdint.h>

#include "panvk_nir_lower_mesh.h"

struct nir_shader;

/* 把应用的任务着色器降成计算着色器：payload 放进 heap 上的任务记录、任务工作组号
 * 按应用的任务网格还原、EmitMeshTasksEXT 写记录头与两个计数。
 *
 * 所用的 sysval 只有 PANVK_MESH_SYSVAL_HEAP_CELL，其余参数是 heap 起点上的网格
 * 控制块 struct panvk_mesh_ctrl 的字段，条文与偏移见 panvk_mesh_plan.h。heap 的
 * 起点取自 poly_heap 描述符单元的 base 字段，与网格主段、光栅段同一处。
 *
 * 降低之后的对应关系：
 *    - payload 变量 → 全局内存：heap 起点 + task_off + 批内任务组号 × task_stride
 *      + 记录头 16 字节 + 载荷内偏移。读、写与原子操作都换，原子操作落成全局
 *      内存的原子。
 *    - gl_WorkGroupID → 线性号 task_first + 派发的工作组号 .x，按控制块的 grid
 *      还原成三轴组号；gl_GlobalInvocationID 随之按应用的组号重算。
 *    - gl_NumWorkGroups → 控制块的 grid。
 *    - gl_DrawID、gl_ViewIndex → 控制块的 draw_id、view_index。
 *    - EmitMeshTasksEXT → 工作组屏障（等 payload 写完）之后由 0 号调用按组数规则
 *      算派生的组数，写本组的记录头并原子加到 mesh_total；task_inv_addr 不为 0
 *      时再把本工作组的调用数原子加到该地址。这一步之后的代码由
 *      nir_lower_task_shader 删去，EmitMeshTasksEXT 之后的代码不执行。
 *
 * 返回假时不保证 NIR 完整，*reject_reason 是英文原因串，由调用方写一行日志：
 * payload 超过 16384 字节、工作组超过 128 个调用、读写自己的输出变量。
 *
 * 成功时 *payload_B_out 是应用的 payload 字节数（没有 payload 时是 0），命令录制
 * 按它算任务记录的步长。
 *
 * 调用前的要求：return 已由 nir_lower_returns 降掉，工作组大小已经算好，
 * nir_shader_gather_info 已经算出 outputs_written 与 workgroup_size。payload 变量
 * 可以由调用方先降成显式偏移（与 RADV 相同），也可以留给本函数：本函数对
 * nir_var_mem_task_payload 的显式化是幂等的。
 */
bool panvk_nir_lower_task_main(nir_shader *nir,
                               const struct panvk_mesh_sysval_loader *loader,
                               uint32_t *payload_B_out,
                               const char **reject_reason);

#endif /* PANVK_NIR_LOWER_TASK_H */
