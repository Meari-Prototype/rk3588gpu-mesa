/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 0114 档命令列表表的应用句柄入口（模块文档
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 的"应用句柄入口"一节）。
 *
 * 运行时从 0114 档起把 39 个高频录制入口的原型改成"应用对象句柄加原有参数"
 * （[SDK: d3d12umddi.h 的 D3D12DDI_API_H* 与 PFND3D12DDI_*_0114]），应用在运行时
 * 绕开自身时直接调用这些入口。本模块把应用句柄换成驱动句柄，再转调同一槽位的
 * 现有函数；入口由 C++ 模板按成员的函数指针类型生成（实现是 C++，
 * d3d12_ddi_bypass.cpp）。
 *
 * 基表同一槽位的函数从进程内的"命令列表基表快照"取：填 0114 档的命令列表表时
 * 先调用 d3d12_ddi_bypass_snapshot 把本次填好的基表复制进快照，再由
 * d3d12_ddi_bypass_fill_0114 把同型项与换型项写进运行时给的表。运行时拿到表之
 * 后才调用入口，入口读到的快照已写好。
 *
 * 本接口只供驱动内部使用，是 C 接口。
 *
 * 文档：D12-LOAD-DDI
 */

#ifndef D3D12_DDI_BYPASS_H
#define D3D12_DDI_BYPASS_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 把本次填好的命令列表基表（0108 版，已填桩与十一区）复制进快照。填 0114 档
 * 的命令列表表之前调用，之后入口从同一槽位调用这些函数。base 不得为空。 */
void
d3d12_ddi_bypass_snapshot(const D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *base);

/* 把目标表按 0114 档装好：36 个同型项逐项复制基表，39 个换型项装本模块的入
 * 口，新增项为 0。target 是运行时给的表，调用方已按表大小清零（本函数只写项，
 * 不再清零）；base 不得为空（换型入口另有快照，调用方先调
 * d3d12_ddi_bypass_snapshot）。 */
void
d3d12_ddi_bypass_fill_0114(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 *target,
                           const D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *base);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DDI_BYPASS_H */
