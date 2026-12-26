/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-API
 *
 * D3D12 前端可以调用的 PanVK 函数。D3D12 前端与 PanVK 在同一份 DLL 里（模块
 * 文档 rk3588gpu-win/docs/d3d12/backend/static-link/），两侧之间仅用本头文件通信：前端不引用
 * PanVK 的内部头，PanVK 一侧的实现在 src/panfrost/vulkan/panvk_d3d12_*.c。
 *
 * 分节：一节对应一个模块文档，节内先写这一节的调用规则与约束，再写这一节声明的
 * 函数。各模块在自己的节里加函数，不加到别人的节里。各节的声明在表里写的子头
 * panvk_d3d12_api_<x>.h，本头按各节在下面的先后包含它们；各模块改自己那一节的
 * 子头。新增一节时加一个子头（或并进相邻一节的子头），在本表与下面的包含各加
 * 一行。当前有：
 *
 *   节                         文档号        实现文件                     子头
 *   设备                        D12-PVK-DEV   panvk_d3d12_device.c        panvk_d3d12_api_device.h
 *   着色器能力                  D12-SM6       panvk_d3d12_device.c        panvk_d3d12_api_device.h
 *   内存                        D12-MEM-INTOP panvk_d3d12_memory.c        panvk_d3d12_api_memory.h
 *   着色器                      D12-DXIL-HOOK panvk_d3d12_shader.c        panvk_d3d12_api_shader.h
 *                               D12-DXIL-LOWER
 *   着色器缓存                  D12-CACH      panvk_d3d12_shader_cache.c  panvk_d3d12_api_cache.h
 *   图形着色器                  D12-GSH-COMP  panvk_d3d12_gfx_shader.c    panvk_d3d12_api_shader.h
 *   管线                        D12-INTG-TOOL panvk_d3d12_shader.c        panvk_d3d12_api_shader.h
 *   绑定                        D12-BIND-HTAB panvk_d3d12_bind.c          panvk_d3d12_api_bind.h
 *                               D12-PVK-API
 *   队列                        D12-QUE-QUEUE panvk_d3d12_queue.c         panvk_d3d12_api_queue.h
 *                               D12-QUE-SUB
 *                               D12-QUE-TS
 *                               D12-PRES-FLIP
 *   命令                        D12-CMD-HOOK  panvk_d3d12_cmd.c           panvk_d3d12_api_cmd.h
 *                                             panvk_d3d12_cmd_shader.c
 *   绘制                        D12-RT-PASS   panvk_d3d12_draw.c          panvk_d3d12_api_draw.h
 *                                             panvk_d3d12_draw_shader.c
 *                               D12-DRAW-DRAW
 *                               D12-DRAW-DYN
 *                               D12-RT-RSLV
 *                               D12-DRAW-TCOPY
 *                               D12-DRAW-TUCLR
 *                               D12-PVK-API
 *   纹理                        D12-TEX-INTOP panvk_d3d12_image.c         panvk_d3d12_api_texture.h
 *                               D12-TEX-TVIEW panvk_d3d12_view.c
 *                               D12-PVK-API
 *   呈现                        D12-PRES-DXGI panvk_d3d12_present.c       panvk_d3d12_api_present.h
 *                               D12-PRES-FLIP panvk_d3d12_present_kit.c
 *   稀疏                        D12-TILE-RSVD panvk_d3d12_sparse.c        panvk_d3d12_api_sparse.h
 *                               D12-TILE-MAP
 *   光线追踪                    D12-ADV-RT    panvk_d3d12_rt.c            panvk_d3d12_api_rt.h
 *   光追管线                    D12-ADV-RT    panvk_d3d12_rt_pipeline.c   panvk_d3d12_api_rt.h
 *
 * PanVK 核心（csf/、各架构文件）也要用的两块——命令一节的间接执行补丁表与结构、
 * 强制采样数的纯函数——在 panvk_d3d12_core.h，本头在最前面包含它；核心只包含那个
 * 小头，不包含本头。
 *
 * 全局规则（每一节都适用）：
 *
 * - 本头仅声明已经实现的函数。计划中的函数不加进来：声明了却没有实现，调用方在
 *   链接期才发现，而链接期的失败点离出错的地方很远。
 * - 调用方可以读 PanVK 对象的字段，以只读的方式使用对象。D3D12 前端写这些字段
 *   或改 PanVK 现有函数的行为，会使 Vulkan 驱动那一档随之改变，而 Vulkan 驱动
 *   的行为不变是这条链路的验收要求。需要改对象时，由 PanVK 一侧在这一节里加一个
 *   函数完成改动，前端不直接写字段。
 * - 函数名以 panvk_d3d12_internal_ 开头；参数与返回值一律用 PanVK 自己的类型，
 *   前端不再另立一套。
 * - VkResult 原样返回。折算成 HRESULT 是 D3D12 前端的事：内存不足折算成
 *   E_OUTOFMEMORY，其余折算成 E_FAIL，规则见文档 rk3588gpu-win/docs/d3d12/backend/device-mode/。
 *   队列的提交与拆除两项例外：设备丢失与超时分别折算成 DXGI_ERROR_DEVICE_REMOVED
 *   与 DXGI_ERROR_WAIT_TIMEOUT，见队列一节。
 * - 失败时 PanVK 一侧已经写出原因（对象、字段与取值）。调用方不重复写原因，仅写
 *   步名与返回码。
 * - 所有权：create 与 destroy 成对，谁建谁拆。把对象交出去之后由接收方拆，交出方
 *   此后不得再拆。
 * - 函数按调用方的线程调用，本头不引入加锁约定；需要加锁的函数在自己的注释里写。
 * - 实现在 Windows 档（PAN_WDDM）编出。本头不为此加条件编译：其它平台没有调用方。
 */

#ifndef PANVK_D3D12_H
#define PANVK_D3D12_H

/* PanVK 核心也要用的两块（间接执行补丁表、强制采样数的纯函数）。放在最前：两份
 * 内部接口单测只包含本头，因此顺带核对它自给自足。 */
#include "panvk_d3d12_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Vulkan 的句柄与枚举（VkResult、VkDeviceMemory、VkDescriptorSetLayout、
 * VkShaderStageFlagBits 等）。仅取类型，不引 PanVK 的内部头：本头要能单独
 * 包含，C 与 C++ 都能编译。 */
#include "vulkan/vulkan_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* PanVK 的对象与 panfrost 的内核设备。本头仅把它们装进指针与形参表里，不解引用，
 * 因此前置声明即可。 */
struct pan_kmod_dev;
struct pan_kmod_vm;
struct nir_shader;
struct panvk_d3d12_queue;
struct panvk_device;
struct panvk_instance;
struct panvk_physical_device;
struct panvk_shader;
/* 一次提交的标记数据（lib/kmod/pan_wddm_markers.h）。仅按指针使用，本头不引
 * kmod 的内部头。 */
struct pan_wddm_submit_markers;
/* Vulkan 运行时的队列（PanVK GPU 队列的第一个成员）。仅按指针使用。 */
struct vk_queue;
/* Vulkan 运行时的特性表（vk_physical_device 的 supported_features、vk_device 的
 * enabled_features 都是这一类型）。仅按指针使用，不解引用。 */
struct vk_features;
/* Vulkan 运行时的序列化缓冲（util/blob.h，blob.c）。仅按指针使用，不解引用。 */
struct blob;

/* 各节的声明，按原来在本头里的先后（不是上面总表的次序）包含；子头只经本头包含。 */
#include "panvk_d3d12_api_device.h"
#include "panvk_d3d12_api_memory.h"
#include "panvk_d3d12_api_shader.h"
#include "panvk_d3d12_api_bind.h"
#include "panvk_d3d12_api_queue.h"
#include "panvk_d3d12_api_cmd.h"
#include "panvk_d3d12_api_draw.h"
#include "panvk_d3d12_api_texture.h"
#include "panvk_d3d12_api_present.h"
#include "panvk_d3d12_api_cache.h"
#include "panvk_d3d12_api_sparse.h"
#include "panvk_d3d12_api_rt.h"

#ifdef __cplusplus
}
#endif

#endif /* PANVK_D3D12_H */
