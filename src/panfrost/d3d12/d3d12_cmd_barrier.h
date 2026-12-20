/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲与全局屏障的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/commands/buffer-barriers/）。
 *
 * 本文件声明命令列表表的 pfnResourceBarrier（下标 17，_0022 版原型）。入口
 * 只在录制态起作用：经 d3d12_cmd_list_dispatch_target 按转换表核对并取列表、
 * 设备与当前命令缓冲，把一次调用的全部屏障项合成一条全局屏障交设备后端表的
 * cmd_barrier；判定与换算在 d3d12_barrier_rules.h，按列表所属的队列取着色器
 * 阶段。录制中后端失败经
 * d3d12_cmd_list_backend_failed 进入出错态并报一次。
 *
 * 文档：D12-CMD-BBAR
 */

#ifndef D3D12_CMD_BARRIER_H
#define D3D12_CMD_BARRIER_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnResourceBarrier（下标 17，_0022 版原型）。Count 个屏障项逐个判定（一个
 * 被拒不影响其余），合法的完整屏障按四个掩码并入合成；最后合成条数非 0 时
 * 经后端表的 cmd_barrier 录一条全局屏障，为 0 时什么也不录。判定规则：
 *
 * - 标志（四类一致）：未知位、BEGIN_ONLY 与 END_ONLY 同置写一行原因、跳过该
 *   项；BEGIN_ONLY 什么也不做；END_ONLY 与 0030 起的 ATOMIC_COPY、ALIASING
 *   两位按完整屏障做（两位只记进详细行）。
 * - 转换（Type=0）：资源须是建出的缓冲或纹理，不是建出的资源写一行原因、不
 *   计入；纹理的 Subresource 收 0xFFFFFFFF（全部）与小于子资源个数的下标，
 *   其余写一行原因、不计入。前后状态按 d3d12_barrier_rules.h 换算成源与目的
 *   的阶段与访问（与着色器有关的状态取列表所属队列的着色器阶段）。
 * - UAV（Type=2）：资源可为空；两侧都按 UNORDERED_ACCESS 换算（图形列表含
 *   光栅化前的着色器与片元着色器，计算列表只含计算着色器）。别名（Type=1）
 *   与区间（Type=3）：固定按全部阶段的内存写到读写，资源与区间不细分。
 * - Type 在 0～3 之外：写一行原因、跳过该项。
 *
 * Count 为 0 什么也不录；pBarriers 为空而 Count 非 0 写一行原因、整次跳过。
 * 参数不合法只跳过这一次调用，不进入出错态；后端缺失或 cmd_barrier 失败
 * 进入出错态并经 pfnSetCommandListErrorCb 报一次。 */
void APIENTRY
d3d12_cmd_list_resource_barrier(D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
                                const D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_BARRIER_H */
