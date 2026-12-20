/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 十张 DDI 表的按区填表接口（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 填表的次序：先 d3d12_ddi_stubs_* 把十张表全部填成桩，再按本文件列出的固定
 * 次序调用各区函数。各区只覆盖自己负责的项，没被覆盖的项保持桩。十一个区都有
 * 实现；某一区新增项时在自己的文件里加一处，各区的实现因此不改同一处。
 *
 * 区的划分与各区的实现模块（模块注册表见 ARCHITECTURE.md）：
 *   memory          堆、资源、驻留、GPU 地址              D12-MEM
 *   textures        格式能力与多重采样质量                D12-TEX-FMT
 *   descriptors     描述符堆、描述符拷贝、视图            D12-BIND
 *   root_signature  根签名                                D12-BIND
 *   pipelines       着色器与管线状态                      D12-DXIL
 *   command_lists   命令分配器、命令列表、命令录制        D12-CMD
 *   queues          命令队列、栅栏、时间戳                D12-QUE
 *   queries         时间戳查询堆与命令（D12-CMD-TSQ）；其余查询类型（D12-QRY）
 *   indirect        间接执行、元命令                      D12-CMD
 *   present         呈现与 DXGI 表                        D12-PRES
 *   video           视频能力查询、三类视频命令列表与队列  VID-D12V-DDI
 *
 * 注意：DXGI 表有 1.4、1.5、1.6.1 三版，struct d3d12_ddi_tables 里各有一个
 * 指针。填表时按运行时给的 tableSize 只设其中一个，其余为空；present 区写非
 * 空的那个。见模块文档 design.md 的"表大小"。
 *
 * 扩展特性表（0096 版，表类型 27）也在容器里：它的四项是"本驱动支持哪些扩展
 * 特性"的查询、启用与回调表登记，运行时在填表时直接要求。它不归十一个区中的
 * 任何一个：四个函数按登记表分派的真实现写在 d3d12_ext_features.c，填表入口在
 * 填桩之后经 d3d12_ext_features_install 装上。登记表现有三行：VIDEO（特性 2，
 * "报不报"取设备的三类判定）、着色器缓存（D3D12DDI_FEATURE_0021_SHADERCACHING，
 * 特性 4，恒报，回调表是表类型 10）与渲染通道（D3D12DDI_FEATURE_0043_RENDER_PASS，
 * 特性 10，"报不报"与 1006 的 RenderPassTier 同一判定）。特性不在登记表里、
 * 本设备不报或版本不在版本表里时启用返回 E_INVALIDARG；回调表登记按表类型找行，
 * 找不到也返回 E_INVALIDARG。视频扩展特性（VIDEO）报出后运行时才要五张视频表，
 * 视频表归 video 区。
 *
 * 渲染通道函数表（0053 版，表类型 20）同样不归十一个区：两项是
 * pfnBeginRenderPass 与 pfnEndRenderPass，实现在 d3d12_cmd_rpass.c，填表入口在
 * 桩与区之后经 d3d12_ddi_fill_render_pass 装上。不论扩展特性 10 是否报出都填满
 *
 * 文档：D12-LOAD-DDI
 * （运行时只在报出特性 10 之后才要这张表）。 */

#ifndef D3D12_DDI_AREAS_H
#define D3D12_DDI_AREAS_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 视频队列表的三种表类型（11 解码、13 处理、22 编码）：三种表类型共用同一个
 * 结构 D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 与同一份桩，执行入口按它是哪
 * 一类分派（[SDK: d3d12umddi.h 的 D3D12DDI_TABLE_TYPE]）。 */
enum d3d12_ddi_video_queue_type {
   D3D12_DDI_VIDEO_QUEUE_NONE = 0,
   D3D12_DDI_VIDEO_QUEUE_DECODE,
   D3D12_DDI_VIDEO_QUEUE_PROCESS,
   D3D12_DDI_VIDEO_QUEUE_ENCODE,
};

/* 填表时交给各区函数的十张表（DXGI 三版各一个指针，视频五张各一个指针，渲染
 * 通道函数表一个指针）。十三个指针指向运行时给的私有内存或填表入口的局部基表，
 * 由 pfnFillDDITable 填好桩后传入；DXGI 的三个指针只有一个非空。视频的五个指针
 * 按各自表类型的填表调用设置，本次没填的视频表为空；设备视频、处理列表与编码
 * 列表三张按基表（0082_0、0094 版）填，启用 44 时再由 d3d12_ddi_tables.c 的
 * 转换写进新版结构，因此这三个指针指向填表入口的局部基表；解码列表与视频队列
 * 两版相同，直接指向运行时的表。video_queue_type 只在填了视频队列表的那次有值，
 * 其余为 NONE。render_pass_0053 只在填表类型 20 的那次非空，由
 * d3d12_ddi_fill_render_pass 装上两个入口。 */
struct d3d12_ddi_tables {
   D3D12DDI_DEVICE_FUNCS_CORE_0109 *device_core;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *command_list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *command_queue;
   DXGI1_4_DDI_BASE_FUNCTIONS *dxgi_1_4;
   DXGI1_5_DDI_BASE_FUNCTIONS *dxgi_1_5;
   DXGI1_6_1_DDI_BASE_FUNCTIONS *dxgi_1_6_1;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *extended_features_0096;
   D3D12DDI_RENDER_PASS_FUNCS_0053 *render_pass_0053;
   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 *video_device;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 *video_decode_list;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 *video_process_list;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 *video_encode_list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 *video_queue;
   /* 本次填的视频队列表是解码、处理还是编码队列。 */
   enum d3d12_ddi_video_queue_type video_queue_type;
};

/* 各区按下面的次序调用。 */
void d3d12_ddi_area_memory(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_textures(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_descriptors(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_root_signature(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_pipelines(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_command_lists(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_queues(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_queries(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_indirect(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_present(const struct d3d12_ddi_tables *tables);
void d3d12_ddi_area_video(const struct d3d12_ddi_tables *tables);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DDI_AREAS_H */
