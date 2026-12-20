/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-X12-ISTAT
 */

/*
 * 改列表状态的命令签名的间接执行（模块文档
 * rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）。
 *
 * 命令签名带改列表状态的参数（根常量、三种根视图、顶点缓冲、索引缓冲、递增常量）
 * 时，一次 pfnExecuteIndirect 的每条命令要改的状态在 PanVK 里是 CPU 一侧打包的推常
 * 量块、顶点缓冲的驱动集与索引缓冲的寄存器，CPU 之外的循环改不了它们。因此这一支
 * 不在 GPU 上循环：本模块按签名把每条命令要改的状态解成一张补丁表
 * （d3d12_device.h 的 struct d3d12_istat_op），交给后端表的 cmd_draw_indirect_state
 * （图形）、cmd_draw_mesh_indirect_state（网格派发 DISPATCH_MESH 的图形签名）、
 * cmd_dispatch_indirect_state（计算）或 cmd_trace_rays_indirect_state（光线追踪派发），
 * 由 PanVK 在 CPU 上逐条展开，每条命令录制时在同一条子队列上按这张表把自己刚打包的
 * 块写成该条命令的取值。
 *
 * 补丁表按列表当前绑定点的根签名换算：图形命令按图形根签名，计算命令与光线追踪派发
 * 命令按计算根签名（D3D12 的光追用计算根签名）。
 * 根常量第 k 个值写进 push_constant_offset 加 DestOffset 加 k 的那个双字，根视图的
 * 低、高半各一项，递增常量一项。列表没有该绑定点的根签名，或根参数的下标、类型、
 * 范围与签名不符时写一行原因、跳过整次执行：签名建立时按签名带的根签名核对过一遍，
 * 执行时列表的根签名可以是另一个对象。
 *
 * 图形一支：顶点缓冲的项只留管线状态的顶点输入引用到、而且不是零绑定的槽，其余的槽
 * 在 PanVK 一侧既没有属性要改，也没有缓冲要改。这些槽同时经绘制前准备的覆盖参数
 * （d3d12_cmd_draw.h）按"已绑定"处理，属性不换成取零格式。签名带索引缓冲时，带索
 * 引绘制不要求列表上已经绑定了索引缓冲。顶点槽与索引缓冲的地址为 0 时的空视图、16
 * 位与 32 位两遍的图元重启开关也在交给后端的描述里（struct d3d12_istat_desc）：图元
 * 重启按管线状态的条带切断值与拓扑各算一次，空视图取设备级全零顶点缓冲。
 *
 * 计算一支：签名只带根参数与派发参数，补丁表里没有顶点与索引缓冲项，描述里这三项
 * 取值不填。派发参数与状态值可以是同一份参数缓冲的不同起点：没有计数缓冲时派发参数
 * 取每条命令的动作参数（起点是命令起点加动作偏移），带计数缓冲时取命令池里按计数改
 * 写过的临时缓冲（步长 12），状态值一律取参数缓冲里每条命令的起点与签名步长。
 *
 * 光线追踪派发一支：补丁表与计算一支同一套（光追的签名带不了顶点与索引缓冲项），
 * 动作参数是每条命令一份 104 字节的 D3D12_DISPATCH_RAYS_DESC，起点与步长的取法与计算
 * 一支相同（带计数缓冲时是整份改写的临时缓冲、步长 104）。后端换成
 * cmd_trace_rays_indirect_state：PanVK 一侧按条先把本条命令的状态值补进光追绑定点在用
 * 的同一份推常量块，再录一次间接光追派发，补丁因此落在每一条命令的 TraceRays 之前。
 *
 * 执行之后置脏（第 9 条）：图形一侧的顶点缓冲、索引缓冲、拓扑三个脏位与属性格式
 * 替换的记账，以及图形绑定点的推常量；计算与光线追踪派发两支都是计算绑定点的推常量
 * （两个绑定点共用同一块推常量区）。签名改过的绑定在 D3D12 一侧由运行时在执行之后
 * 经 DDI 调用复位，驱动内部记的"已交给 PanVK 的状态"要与之一致：下一次绘制与派发
 * 自己重刷这些状态，不沿用这次执行之后的取值。
 *
 * 本头不引 Vulkan 头：前端只存与传不透明指针（d3d12_device.h 的补丁表）。
 */

#ifndef D3D12_CMD_ISTAT_H
#define D3D12_CMD_ISTAT_H

#include "d3d12_adapter.h"
#include "d3d12_cmd_signature.h"
#include "d3d12_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;

/* pfnExecuteIndirect 的图形一支：签名改列表状态时的执行。调用方已按种类取到录制
 * 目标（d3d12_cmd_list_draw_target，不结束开着的渲染通道）、处理过 Bundle，并核对
 * 过签名是建出的对象、MaxCommandCount 不是 0、两个缓冲的放置与区间。indexed 由
 * 动作参数的种类给出（DRAW_INDEXED 为真）；arg_buffer 是参数缓冲的后端缓冲，
 * arg_offset 是它在其中的起始偏移（命令起点，已含 ArgumentBuffer 的偏移）；
 * count_buffer 与 count_offset 是计数缓冲（为空表示没有计数缓冲）；max_count 是
 * MaxCommandCount，stride 是签名的字节步长。动作参数的偏移取签名记下的值。
 *
 * 本函数按次序：按签名与列表的图形根签名算补丁表（写原因并跳过整次执行的情形见
 * 文件头）→ 绘制前的核对与刷新（d3d12_cmd_draw_prepare，带覆盖参数）→ 谓词区间开
 * → 后端表的 cmd_draw_indirect_state → 区间关 → 置脏 → 详细行。后端缺失或失败时按
 * d3d12_cmd_list_backend_failed 处理（进入出错态并经 pfnSetCommandListErrorCb 报
 * 一次）。 */
void
d3d12_cmd_istat_draw(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, const struct d3d12_cmd_signature *sig,
                     bool indexed, void *arg_buffer, uint64_t arg_offset,
                     void *count_buffer, uint64_t count_offset,
                     uint32_t max_count, uint32_t stride);

/* pfnExecuteIndirect 的计算一支：签名改列表状态时的执行。调用方已按种类取到录制
 * 目标（派发签名先结束开着的渲染通道）、处理过 Bundle，核对过签名是建出的对象与
 * MaxCommandCount 不是 0，做过计算准备（d3d12_cmd_compute_check 与
 * d3d12_cmd_compute_apply），有计数缓冲时已按计数把每条命令的派发参数改写进命令池
 * 的临时缓冲，并在谓词区间里调用本函数。
 *
 * args_buffer 与 args_offset、args_stride 是每条命令的派发参数（三个 32 位组数）在
 * 命令流里的来源与步长：没有计数缓冲时是参数缓冲、命令起点加动作偏移、签名步长；
 * 带计数缓冲时是上面那份临时缓冲、它的起点、12。state_buffer 与 state_offset、
 * stride 是带状态值的那一条命令的参数：总是参数缓冲、命令起点、签名步长。max_count
 * 是 MaxCommandCount。
 *
 * 本函数按次序：按签名与列表的计算根签名算补丁表（写原因并跳过整次执行的情形见
 * 文件头）→ 后端表的 cmd_dispatch_indirect_state → 置脏 → 详细行。后端缺失或失败时
 * 按 d3d12_cmd_list_backend_failed 处理（进入出错态并经 pfnSetCommandListErrorCb 报
 * 一次）。谓词区间由调用方开与关，本函数不碰谓词。 */
void
d3d12_cmd_istat_dispatch(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                         struct d3d12_cmd_list *list, struct d3d12_device *dev,
                         void *cmdbuf, const struct d3d12_cmd_signature *sig,
                         void *args_buffer, uint64_t args_offset,
                         uint32_t args_stride, void *state_buffer,
                         uint64_t state_offset, uint32_t stride,
                         uint32_t max_count);

/* pfnExecuteIndirect 的光线追踪派发一支：动作参数是 DISPATCH_RAYS、签名改列表状态时
 * 的执行。调用方已按种类取到录制目标（先结束开着的渲染通道）、处理过 Bundle，核对过
 * 签名是建出的对象与 MaxCommandCount 不是 0，核对了列表的当前管线状态是光追管线状态，
 * 有计数缓冲时已按计数把每条命令的动作参数整份改写进命令池的临时缓冲，并做过光追
 * 准备（上传计算根参数到光追绑定点、绑管线、设栈大小），在谓词区间里调用本函数。
 *
 * 补丁表照计算签名生成，根签名按列表当前的计算根签名换算：D3D12 的光追用计算根签名，
 * 签名的根签名与列表的对不上时写一行原因、跳过整次执行（与计算一支同一判据）。
 *
 * args_buffer 与 args_offset、args_stride 是每条命令的动作参数（一份 104 字节的
 * D3D12_DISPATCH_RAYS_DESC）在命令流里的来源与步长：没有计数缓冲时是参数缓冲、命令
 * 起点加动作偏移、签名步长；带计数缓冲时是上面那份临时缓冲、它的起点、104。
 * state_buffer 与 state_offset、stride 是带状态值的那一条命令的参数：总是参数缓冲、
 * 命令起点、签名步长。max_count 是 MaxCommandCount。
 *
 * 本函数按次序：算补丁表 → 后端表的 cmd_trace_rays_indirect_state（PanVK 一侧按条先
 * 把本条命令的状态值补进光追绑定点在用的推常量块，再录一次
 * vkCmdTraceRaysIndirect2KHR）→ 置脏 → 详细行。后端缺失或失败时按
 * d3d12_cmd_list_backend_failed 处理。谓词区间由调用方开与关，本函数不碰谓词。 */
void
d3d12_cmd_istat_rays(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                     struct d3d12_cmd_list *list, struct d3d12_device *dev,
                     void *cmdbuf, const struct d3d12_cmd_signature *sig,
                     void *args_buffer, uint64_t args_offset,
                     uint32_t args_stride, void *state_buffer,
                     uint64_t state_offset, uint32_t stride,
                     uint32_t max_count);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_ISTAT_H */
