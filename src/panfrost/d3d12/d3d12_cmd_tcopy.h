/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-DRAW-TCOPY
 */

/*
 * 纹理拷贝的前端入口（模块文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/）。
 *
 * pfnCopyTextureRegion（命令列表表下标 10）按两端的布局分三种组合录一次拷贝
 * （同 vkd3d-proton）：纹理到缓冲经设备后端表的 cmd_copy_image_to_buffer，缓冲
 * 到纹理经 cmd_copy_buffer_to_image，纹理到纹理经 cmd_copy_image。缓冲一侧是
 * 两种足迹（物理与虚拟）之一，纹理一侧的布局是 SELECT_SUBRESOURCE；两端都是
 * 缓冲足迹或表外布局时写原因跳过。足迹换算与三种计划的纯函数在
 * d3d12_tcopy_rules.h。
 *
 * 入口没有返回值：参数不合法写一行原因、跳过（同一原因只写第一次），录制中
 * 后端缺失与失败进入出错态并经 pfnSetCommandListErrorCb 报一次。公共的录制态
 * 核对在 d3d12_cmd_list_state.c 的 d3d12_cmd_list_recording_target，它在回真之前结束
 * 开着的渲染通道。
 */

#ifndef D3D12_CMD_TCOPY_H
#define D3D12_CMD_TCOPY_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;

/* pfnCopyTextureRegion（下标 10，PFND3D12DDI_COPYTEXTUREREGION_0003）：列表
 * 句柄、目的缓冲放置、目的放置资源、目的 x/y/z、源缓冲放置、源放置资源、源
 * 方框。纹理一侧的子资源下标取它的缓冲放置的 Offset，缓冲一侧足迹的起点（字节
 * 偏移）取它的缓冲放置的 Offset。
 * - 目的是缓冲：DstX、DstY、DstZ 是足迹内按纹素计的目的位置，缓冲偏移 = 起点
 *   + DstZ × 片距 + (DstY ÷ 块高) × 行距 + (DstX ÷ 块宽) × 块字节数；源方框只
 *   决定图像偏移与大小。
 * - 源是缓冲：源方框是足迹内的区域，决定缓冲偏移；DstX、DstY、DstZ 是图像偏移。
 * - 两端都是纹理：源方框与 DstX、DstY、DstZ 分别是两端的图像偏移，两端块字节数
 *   不同且 aspect 相同时写原因跳过。
 * 三种组合的坐标系与 vkd3d-proton 相同。 */
void APIENTRY
d3d12_cmd_list_copy_texture_region(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDIARG_BUFFER_PLACEMENT *pDstBuffer,
   D3D12DDIARG_PLACED_RESOURCE DstPlacedResource, UINT DstX, UINT DstY,
   UINT DstZ, const D3D12DDIARG_BUFFER_PLACEMENT *pSrcBuffer,
   D3D12DDIARG_PLACED_RESOURCE SrcPlacedResource,
   const D3D12DDI_BOX *pSrcBox);

/* 内部设备是否启用了 maintenance8（后端表 gfx_caps 的同名项）：深度或模板平面
 * 与颜色之间的图像拷贝要它（d3d12_tcopy_formats_copyable）。CopyTextureRegion
 * 与 CopyResource（d3d12_cmd_copy.c）共用。后端表没有 gfx_caps 或取不到时回
 * 假，这类拷贝写原因跳过，原因行写出取值。 */
bool
d3d12_cmd_tcopy_maintenance8(struct d3d12_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_TCOPY_H */
