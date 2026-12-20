/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 填表入口的对外接口（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * pfnFillDDITable 与 pfnGetOptionalDDITables 的实现在 d3d12_ddi_tables.c：核对
 * 表类型与表大小、先填桩再按区覆盖、把命令列表表的运行时表句柄记进适配器对
 * 象。适配器入口（d3d12_adapter.c）的两个函数只做句柄检查后转交这里，与能力
 * 回答经 pfnGetCaps 转交 d3d12_caps_get 的写法相同。
 *
 * 表大小、DXGI 三版的选法与日志行见模块文档的 design.md 与 reference.md。
 *
 * 文档：D12-LOAD-DDI
 */

#ifndef D3D12_DDI_TABLES_H
#define D3D12_DDI_TABLES_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 命令列表表的表号个数：头文件的 D3D12DDI_COMMAND_LIST_TYPE 只有 DIRECT(0)
 * 与 BUNDLE(1)；微软示例驱动（CosUmd12Adapter.h 的 TableType、Adapter.cpp 的
 * FillDdiTable）按 Compute(0)、Render(1) 记两个运行时句柄。表号不小于本值时
 * 拒绝。 */
#define D3D12_DDI_COMMAND_LIST_TABLE_COUNT 2

/* 填表时记进适配器对象的状态：命令列表表按表号记录的运行时表句柄，三张视频命
 * 令列表表（表类型 12、14、21）各一个（表号只收 0）。设备以后经它们把命令列
 * 表表交给运行时（模块文档 design.md 的"待开发板确认"）。 */
struct d3d12_ddi_tables_state {
   D3D12DDI_HRTTABLE command_list[D3D12_DDI_COMMAND_LIST_TABLE_COUNT];
   D3D12DDI_HRTTABLE video_decode_list;
   D3D12DDI_HRTTABLE video_process_list;
   D3D12DDI_HRTTABLE video_encode_list;
   /* 建设备时运行时选的 DDI 构建号（版本档表的一档，d3d12_adapter.c 记下）。
    * 填表按它取核心表与命令列表表的期望大小与结构；0 表示还没有建设备（按
    * 最低档 0110 并写一行说明）。 */
   UINT build;
   /* 本适配器启用的视频扩展特性（VIDEO，特性 2）版本（0 表示还没有启用）。
    * 由 d3d12_ext_features.c 的 VIDEO 启用函数经
    * d3d12_adapter_record_video_feature_version 记下；填表按它取五张视频表的
    * 期望大小与结构（44 时设备视频、处理列表、编码列表是新版）。启用之前就要
    * 表时按 30 装并写一行说明。 */
   UINT video_feature_version;
};

/* pfnFillDDITable 的实现：把运行时给的一张表填满桩，再按固定次序调用十一个区
 * 的函数覆盖已实现的项（扩展特性表另经 d3d12_ext_features_install 装上四个真
 * 函数，渲染通道函数表另装上两个入口）。state 是适配器对象内嵌的记录区，不得为
 * 空。表类型不认识时返回 E_NOTIMPL；pTable 为空、表大小不是该类型的大小、命令列
 * 表表的表号不小于 D3D12_DDI_COMMAND_LIST_TABLE_COUNT 或视频命令列表表（表类型
 * 12、14、21）的表号不是 0 时返回 E_INVALIDARG。 */
HRESULT
d3d12_ddi_tables_fill(struct d3d12_ddi_tables_state *state,
                      D3D12DDI_TABLE_TYPE tableType, VOID *pTable,
                      SIZE_T tableSize, UINT uTableNum,
                      D3D12DDI_HRTTABLE hTable);

/* pfnGetOptionalDDITables 的实现：返回 0 张可选表（与微软示例驱动相同），
 * *puEntries 置 0；puEntries 为空时返回 E_INVALIDARG。视频表（设备视频、三类视
 * 频命令列表、三种队列类型的视频队列）也不在这里报：这个函数的语义没有原文，
 * 开发板实测运行时先调它（返回 0 张）、随后直接经 pfnFillDDITable 要表；报了而
 * 运行时按别的版本大小来要，填表返回 E_INVALIDARG 会让整个 D3D12 设备无法创建，
 * 不报的后果只是视频不可用。 */
HRESULT
d3d12_ddi_tables_get_optional(UINT32 *puEntries,
                              D3D12DDI_TABLE_REQUEST *pRequests);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DDI_TABLES_H */
