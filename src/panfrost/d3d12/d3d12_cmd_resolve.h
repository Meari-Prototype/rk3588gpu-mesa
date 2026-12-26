/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-RT-RSLV
 */

/*
 * 两个解析入口（模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/）。
 *
 * pfnResourceResolveSubresource（下标 14）与 pfnResourceResolveSubresourceRegion
 * （下标 54）把多采样的源子资源解析进单采样的目的子资源；方式 DECOMPRESS 时
 * 是解压（非原地录一次图像拷贝，原地什么也不录）。请求的换算、三条路的分派与
 * 拒绝在纯函数头 d3d12_resolve_rules.h，本文件只做解引用、日志与调后端表。
 *
 * 两个入口都没有返回值：参数不合法写一行原因、忽略这一次调用（同一原因只写
 * 第一次），不进出错态；后端缺失与失败按录制中的失败处理（列表进入出错态并经
 * pfnSetCommandListErrorCb 报一次）。公共的录制态核对在 d3d12_cmd_list_state.c 的
 * d3d12_cmd_list_recording_target，它在回真之前结束开着的渲染通道。
 *
 * 显式渲染通道结束时的解析（pfnEndRenderPass 按通道计划的清单逐项解析，
 * d3d12_cmd_rpass.c）经下面导出的公共主体交出同样的参数，predicate 传假：解析
 * 不受条件渲染控制。
 */

#ifndef D3D12_CMD_RESOLVE_H
#define D3D12_CMD_RESOLVE_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* pfnResourceResolveSubresource（下标 14，PFND3D12DDI_RESOURCERESOLVESUBRESOURCE）。
 * DDI 头没有参数名，按 API ID3D12GraphicsCommandList::ResolveSubresource 的
 * 次序：目的资源、目的子资源、源资源、源子资源、格式。等于"整个源子资源、
 * 目的 (0,0)、方式 AVERAGE"的 Region 版，两端子资源尺寸须相同；方式 AVERAGE
 * 只能用于非整数格式。目的不是单采样、两端格式不同族、子资源越界等写一行
 * 原因跳过。 */
void APIENTRY
d3d12_cmd_list_resolve_subresource(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HRESOURCE hDstResource,
                                   UINT DstSubresource,
                                   D3D12DDI_HRESOURCE hSrcResource,
                                   UINT SrcSubresource, DXGI_FORMAT Format);

/* pfnResourceResolveSubresourceRegion（下标 54，PFND3D12DDI_RESOURCERESOLVESUBRESOURCEREGION_0027）。
 * 源矩形为空表示整个源子资源；方式 MIN、MAX、AVERAGE 与 DECOMPRESS（采样器
 * 反馈两种方式写原因跳过）。目的坐标 DstX、DstY 与源矩形按纹素计；目的区域
 * 越出目的子资源、源矩形越出源子资源写原因跳过。pSrcRect 不是 const（DDI
 * 原型如此），本入口不改它。 */
void APIENTRY
d3d12_cmd_list_resolve_subresource_region(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDstResource,
   UINT DstSubresource, UINT DstX, UINT DstY, D3D12DDI_HRESOURCE hSrcResource,
   UINT SrcSubresource, D3D12DDI_RECT *pSrcRect, DXGI_FORMAT Format,
   D3D12DDI_RESOLVE_MODE ResolveMode);

/* 两个入口共用的解析主体，也供显式渲染通道结束时的清单逐项调用。参数与
 * pfnResourceResolveSubresourceRegion 相同（pSrcRect 为空表示整个源子资源；
 * whole 为真表示 ResolveSubresource 一路，要求两端子资源尺寸相同），mode 是
 * D3D12DDI_RESOLVE_MODE 的原值。predicate 为真时按现有写法开合谓词区间（两个
 * 表项入口传真）；为假时读都不读谓词状态，录进后端的调用与没有谓词时相同。
 * 没有返回值：拒绝写一行原因、跳过这一项，不进出错态。 */
void
d3d12_cmd_resolve_record(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                         D3D12DDI_HRESOURCE hDstResource, UINT DstSubresource,
                         UINT DstX, UINT DstY, D3D12DDI_HRESOURCE hSrcResource,
                         UINT SrcSubresource, const D3D12DDI_RECT *pSrcRect,
                         DXGI_FORMAT Format, uint32_t mode, bool whole,
                         bool predicate);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_RESOLVE_H */
