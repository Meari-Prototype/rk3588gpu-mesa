/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DISP
 */

/*
 * 派发命令列表表项的对外接口（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/）。
 *
 * 本文件声明命令列表表的 pfnDispatch（下标 4，_0000 版原型：列表句柄加三维组
 * 数）。入口只在录制态起作用：经 d3d12_cmd_list.h 的派发入口取列表对象与设备、
 * 当前命令缓冲，核对管线状态与根签名摘要，经 d3d12_cmd_root.h 的
 * d3d12_root_apply_compute 把根参数上传进当前命令缓冲（绑定与推常量都走设备
 * 后端表），再经后端表的 cmd_bind_compute_shader 与 cmd_dispatch 录制。录制中
 * 后端失败经 d3d12_cmd_list_backend_failed 进入出错态并报一次。
 *
 * 内部计算着色器（随后的微模块）绑内部着色器之后经 d3d12_cmd_list.h 的重绑
 * 记账清空，下一次派发重新绑应用的着色器并重传根参数。
 *
 * 派发与间接执行（d3d12_cmd_indirect.c）共用"计算准备"的两步：
 * d3d12_cmd_compute_check 核对状态并交出编译结果与两份根参数状态，
 * d3d12_cmd_compute_apply 上传根参数并按重绑记账绑定编译结果。间接执行在两步
 * 之间可以插入内部计算着色器（它作废根参数状态、换掉绑着的着色器）。
 */

#ifndef D3D12_CMD_DISPATCH_H
#define D3D12_CMD_DISPATCH_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_device;
struct d3d12_root_heaps;
struct d3d12_root_state;

/* 计算准备的结果：当前管线状态、它的编译结果与两份根参数状态。 */
struct d3d12_cmd_compute {
   const void *pipeline;
   void *shader;
   struct d3d12_root_state *state;
   struct d3d12_root_heaps *heaps;
};

/* 计算准备的核对，次序固定：列表的计算根参数状态与着色器可见堆状态（列表没
 * 有建出时取不到）；当前管线状态已设且是建成的计算管线状态；列表已设根签名，
 * 且与管线状态的根签名摘要相符（d3d12_root_signature_matches_pipeline）。任一
 * 项不成立写一行原因（行首与计数键是 entry，行尾写 "the <what> is skipped"）、
 * 回假，不进入出错态；全部成立时填 *out 并回真。what 是日志里这次调用的名称
 * （"dispatch" 或 "indirect execution"）。 */
bool
d3d12_cmd_compute_check(const char *entry, const char *what,
                        struct d3d12_cmd_list *list,
                        struct d3d12_cmd_compute *out);

/* 计算准备的录制：经 d3d12_root_apply_compute 上传根参数；当前命令缓冲里绑着
 * 的不是这一份管线状态的编译结果时（第一次、换了管线状态，或内部计算着色器刚
 * 派过）经后端表的 cmd_bind_compute_shader 绑定，成功后记账。后端缺失或失败写
 * 一行原因、经 d3d12_cmd_list_backend_failed 报列表错误并回假；成功回真。 */
bool
d3d12_cmd_compute_apply(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                        const char *what, struct d3d12_cmd_list *list,
                        struct d3d12_device *dev, void *cmdbuf,
                        const struct d3d12_cmd_compute *compute);

/* pfnDispatch（下标 4）。按次序：
 *
 * 1. 按转换表核对录制态并取设备与当前命令缓冲。
 * 2. d3d12_cmd_compute_check：根参数状态、管线状态与根签名摘要四项（版本、
 *    参数个数、静态采样器个数、推常量双字数）的核对，不成立写一行原因、跳过。
 * 3. 任一维为 0 时什么也不做（不是错误）；任一维超过 65535 写一行原因、跳过。
 * 4. d3d12_cmd_compute_apply：上传根参数（堆代数、静态采样器集合与推常量的脏
 *    标记决定要不要经后端绑定与推常量），按重绑记账绑定编译结果；失败报列表
 *    错误（进入出错态并经 pfnSetCommandListErrorCb 报一次）、不派发。
 * 5. 经后端表的 cmd_dispatch 录一次派发，后端缺失或失败报列表错误。 */
void APIENTRY
d3d12_cmd_list_dispatch(D3D12DDI_HCOMMANDLIST hCommandList, UINT ThreadGroupCountX,
                        UINT ThreadGroupCountY, UINT ThreadGroupCountZ);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_DISPATCH_H */
