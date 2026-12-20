/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 十张 DDI 表的桩（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 本模块给设备核心、命令列表、命令队列、DXGI（DXGI 三版）、扩展特性与视频五张
 * 表（设备视频、解码/处理/编码三张命令列表、视频队列）的每一项装一个类型正确
 * 的桩：原型由编译器从表结构的成员类型推出，不做函数指针的强制转换。填表时先
 * 调用这里的十二个函数把表填满桩，再按固定次序调用
 * d3d12_ddi_areas.h 里各区的填表函数覆盖已实现的项。每个区在自己的文件里实现，
 * 没有单独的空实现文件；填表的调用方不改。桩只给真正没有实现的项；本驱动不支持、但答复确定的查询（例如节点映射、
 * 元命令枚举）在所属区写成真函数覆盖桩，不靠桩的通用返回值。视频表的永久桩
 * （名单 D3D12_DDI_VIDEO_PERMANENT_STUBS，21 项：运动估计、视频扩展命令与受
 * 保护会话）不属此类，能力报"不支持"，没有真函数覆盖它们。
 *
 * DXGI 表按 dxgiddi.h 的 1.4、1.5、1.6.1 三版各有一份名单与一份桩表：三版的槽
 * 位数与大小是前缀关系，但槽 9、16、20 的成员名或原型不同，不能共用一份名单。
 * 填表时按运行时给的 tableSize 选择版本，见模块文档 design.md 的"表大小"。视频
 * 队列表的解码、处理、编码三种表类型（11、13、22）共用一个结构
 * D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020，也共用一个填桩函数，是哪一类由填表
 * 的调用方记进容器（d3d12_ddi_areas.h）。
 *
 * 本接口只给驱动内部使用，是 C 接口（实现是 C++，d3d12_ddi_stubs.cpp）。
 *
 * 文档：D12-LOAD-DDI
 */

#ifndef D3D12_DDI_STUBS_H
#define D3D12_DDI_STUBS_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 把设备核心表的每一项填成桩（0109 版，124 项）。表不得为空。 */
void
d3d12_ddi_stubs_device_core(D3D12DDI_DEVICE_FUNCS_CORE_0109 *table);

/* 把命令列表表的每一项填成桩（0108 版，75 项）。表不得为空。 */
void
d3d12_ddi_stubs_command_list(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *table);

/* 把命令队列表的每一项填成桩（0001 版，7 项，其中两项是 void* 占位，置空）。
 * 表不得为空。 */
void
d3d12_ddi_stubs_command_queue(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *table);

/* 把 DXGI 表 1.4 版的每一项填成桩（21 项）。表不得为空。 */
void
d3d12_ddi_stubs_dxgi_1_4(DXGI1_4_DDI_BASE_FUNCTIONS *table);

/* 把 DXGI 表 1.5 版的每一项填成桩（22 项）。表不得为空。 */
void
d3d12_ddi_stubs_dxgi_1_5(DXGI1_5_DDI_BASE_FUNCTIONS *table);

/* 把 DXGI 表 1.6.1 版的每一项填成桩（22 项）。表不得为空。 */
void
d3d12_ddi_stubs_dxgi_1_6_1(DXGI1_6_1_DDI_BASE_FUNCTIONS *table);

/* 填扩展特性表（0096 版，4 项）：四项先填成桩，随后经
 * d3d12_ext_features_install_queries 装上两个查询
 * （pfnGetSupportedExtendedFeatures 与 pfnGetSupportedExtendedFeatureVersions）
 * 的真函数（扩展特性表没有对应的区，真函数在 d3d12_ext_features.c，按登记表
 * 回答）；开关与回调两项保持桩，填表入口在填桩之后再经
 * d3d12_ext_features_install 把四个函数都装上。表不得为空。 */
void
d3d12_ddi_stubs_extended_features_0096(
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *table);

/* 把设备视频表的每一项填成桩（0082_0 版，26 项）。表不得为空。 */
void
d3d12_ddi_stubs_video_device(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 *table);

/* 把视频解码命令列表表的每一项填成桩（0094 版，15 项）。表不得为空。 */
void
d3d12_ddi_stubs_video_decode_list(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 *table);

/* 把视频处理命令列表表的每一项填成桩（0094 版，15 项）。表不得为空。 */
void
d3d12_ddi_stubs_video_process_list(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 *table);

/* 把视频编码命令列表表的每一项填成桩（0094 版，18 项）。表不得为空。 */
void
d3d12_ddi_stubs_video_encode_list(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 *table);

/* 把视频队列表的每一项填成桩（0020 版，5 项）。解码、处理、编码三种表类型
 * （11、13、22）共用一个结构，也共用本函数；是哪一类由填表的调用方记进容器。
 * 表不得为空。 */
void
d3d12_ddi_stubs_video_queue(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 *table);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DDI_STUBS_H */
