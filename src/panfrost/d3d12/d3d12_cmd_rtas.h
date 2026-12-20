/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/*
 * 加速结构命令列表表项的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * 本文件声明命令列表表的三个加速结构入口（下标 60～62，_0054 版原型）：
 * pfnBuildRaytracingAccelerationStructure、pfnEmitRaytracingAccelerationStructure-
 * PostbuildInfo 与 pfnCopyRaytracingAccelerationStructure 各把一次调用录进当前
 * 命令缓冲，并保留运行时交来的入参行；核对、地址换算与调后端表的说明见
 * d3d12_cmd_rtas.c 的文件头。
 *
 * 三个入口的拒绝都写一行原因、不录命令，不进入出错态；后端调用失败经
 * pfnSetCommandListErrorCb 报一次并进入出错态（d3d12_cmd_list.h 的
 * d3d12_cmd_list_backend_failed）。拒绝与后端失败都不经 pfnSetErrorCb 报错：
 * 经 pfnSetErrorCb 报错会移除设备（见 d3d12_state_objects.c 文件头的说明）。
 * 日志里的命令列表是句柄的私有指针。
 *
 * 光线追踪管线的两个入口（pfnSetPipelineState1 与 pfnDispatchRays，下标 63、
 * 64）不在本文件：声明与实现在 d3d12_cmd_rays.h 与 d3d12_cmd_rays.c。
 */

#ifndef D3D12_CMD_RTAS_H
#define D3D12_CMD_RTAS_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnBuildRaytracingAccelerationStructure（下标 60）：入参是目标地址、构建输入
 * （顶层结构给实例描述数组的地址，底层结构给几何描述的数组或指针数组）、源与
 * 草稿地址、内联构建后信息的个数与各项。入参为 NULL 时写一行原因。 */
void APIENTRY
d3d12_cmd_rtas_build(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 *pDesc);

/* pfnEmitRaytracingAccelerationStructurePostbuildInfo（下标 61）：入参是一份
 * 构建后信息描述（类型与目标地址）、源加速结构的个数与源地址数组的地址。
 * 入参为 NULL 时写一行原因。 */
void APIENTRY
d3d12_cmd_rtas_emit_postbuild_info(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_0054
      *pDesc);

/* pfnCopyRaytracingAccelerationStructure（下标 62）：入参是目标与源地址、拷贝
 * 模式。入参为 NULL 时写一行原因。 */
void APIENTRY
d3d12_cmd_rtas_copy(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_COPY_RAYTRACING_ACCELERATION_STRUCTURE_0054 *pDesc);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_RTAS_H */
