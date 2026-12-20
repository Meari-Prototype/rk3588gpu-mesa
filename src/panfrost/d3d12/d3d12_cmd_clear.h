/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-UCLR
 */

/*
 * 缓冲 UAV 清除两个命令列表表项的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/commands/uav-clear/）。
 *
 * 本文件声明命令列表表的 pfnClearUnorderedAccessViewUint（下标 5）与
 * pfnClearUnorderedAccessViewFloat（下标 6），两者同用 _0003 版原型：GPU 句柄、
 * CPU 句柄、资源、四个值、矩形个数与矩形数组。GPU 句柄是运行时让应用把描述符
 * 放进当前着色器可见堆的，本驱动只按 CPU 句柄取回 16 字节视图参数
 * （d3d12_descriptor_heap.h 的 d3d12_descriptor_view_from_cpu_handle）。
 *
 * 两个入口共用一条路径（d3d12_cmd_clear.c 的 d3d12_cmd_clear_run）：
 * 1. 经 d3d12_cmd_list.h 的派发入口按转换表核对录制态，取列表对象、设备与当前
 *    命令缓冲。
 * 2. 由 CPU 句柄取回视图参数。参数全零的视图没有写过：纹理的 UAV 视图与写入
 *    空描述符的视图都落在这一种（纹理视图归 D12-DRAW-TUCLR），写一行原因、跳过。
 * 3. 规则头（d3d12_uav_clear_rules.h）核对视图并求元素的图案；资源须是建出的
 *    缓冲，且视图的元素窗口放得进它的 Width——放不进说明交下来的资源不是视图
 *    所属的那一个，写一行原因、跳过。
 * 4. 每个矩形（个数为 0 时取整个视图）先按规则头换算成相对视图起点的字节区间，
 *    加上首元素的字节偏移再算一次计划：图案只有一个字、区间按 4 字节对齐且长度
 *    放得进 32 位时经后端表的 cmd_fill_buffer 填；其余经内部计算着色器
 *    clear_buffer（d3d12_internal_shader.h 的派发助手，线程数是触碰的字数）。
 *    内部着色器之后列表的计算状态标为要重绑，下一次应用的派发重新绑定与重传。
 *
 * 参数不合法写一行原因、忽略这一次调用，不进入出错态；后端缺失与后端失败按
 * 录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 */

#ifndef D3D12_CMD_CLEAR_H
#define D3D12_CMD_CLEAR_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnClearUnorderedAccessViewUint（下标 5）。按次序：
 *
 * 1. 录制态核对与设备、命令缓冲的取用同其余录制入口；不是录制态时按转换表
 *    拒绝，不写原因以外的任何命令。
 * 2. CPU 句柄为空、不在 CBV_SRV_UAV 堆里或读出全零的视图参数（没有写过的描述符
 *    与纹理视图）时写一行原因、跳过。
 * 3. 视图类别不是三种 UAV 之一、原始视图的元素字节数不是 4、结构化视图的格式
 *    不是 UNKNOWN 或步长为 0、类型化视图的格式与元素字节数不符时，规则头写
 *    原因、跳过。
 * 4. 资源句柄为空、不是建出的缓冲或视图的元素窗口越过它的 Width 时写一行
 *    原因、跳过。
 * 5. 四个值按视图类别换成一个元素的图案：原始与结构化按 R32_UINT 取第一个值，
 *    类型化按格式逐分量截断。矩形个数为 0 时清整个视图。
 * 6. 每段区间按规则头算出的计划录：走填充时经后端表的 cmd_fill_buffer 填一个
 *    32 位图案，否则派发内部计算着色器的 clear_buffer。区间为空时什么也不录。
 *
 * 后端缺失或后端失败进入出错态并报一次，其后不再处理余下的矩形。 */
void APIENTRY
d3d12_cmd_list_clear_unordered_access_view_uint(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
   D3D12DDI_HRESOURCE hDrvResource, const UINT Values[4], UINT NumRects,
   const D3D12DDI_RECT *pRects);

/* pfnClearUnorderedAccessViewFloat（下标 6）。参数、录制态与资源的核对同上；
 * 四个值按视图的 pipe 格式经 util 的打包函数换算并钳到格式的范围。只收类型化
 * 视图：原始与结构化视图没有格式，纯整数格式（_UINT、_SINT）也不收，两者都
 * 写一行原因、跳过。 */
void APIENTRY
d3d12_cmd_list_clear_unordered_access_view_float(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
   D3D12DDI_HRESOURCE hDrvResource, const FLOAT Values[4], UINT NumRects,
   const D3D12DDI_RECT *pRects);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_CLEAR_H */
