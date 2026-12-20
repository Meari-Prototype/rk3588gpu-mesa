/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-TILE-COPY
 */

/*
 * CopyTiles 的前端入口（模块文档 rk3588gpu-win/docs/d3d12/tiled/copy-tiles/）。
 *
 * pfnCopyTiles（命令列表表下标 12）在保留资源的标准块与一个线性缓冲之间按块
 * 拷贝。线性缓冲里第 i 块从 BufferStartOffsetInBytes + 65536 × i 起，块内按规范
 * 的线性布局排（D3D11 功能规范 5.9.3.3）：纹理块是块宽 × 块高个纹素逐行紧排，
 * 缓冲块是 64 KiB 字节。
 *
 * - 纹理一侧：每块一个区域，行长取块宽、图像高度取块高（按纹素计），图像一侧取
 *   该块裁到 mip 尺寸之后的像素盒；全部区域在一次 cmd_copy_buffer_to_image 或
 *   cmd_copy_image_to_buffer 里交下。做法同 vkd3d-proton 的
 *   d3d12_command_list_CopyTiles。
 * - 缓冲一侧：每块一次 cmd_copy_buffer，最后一块按保留缓冲的实际字节数截短。
 *
 * 块号与每块的像素盒、缓冲偏移由 d3d12_tile_rules.h 的 d3d12_tile_copy_plan 算；
 * 本模块在它前后加方向、采样数与线性缓冲区间的核对（d3d12_cmd_tile_copy_prepare，
 * 纯函数，单测直接调用）。
 */

#ifndef D3D12_CMD_TILE_COPY_H
#define D3D12_CMD_TILE_COPY_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#include "d3d12_tile_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 一次 CopyTiles 的计划。items 指向调用方给的数组，前 count 项有效。 */
struct d3d12_cmd_tile_copy_plan {
   /* 真为线性缓冲到保留资源（LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE），假为
    * 保留资源到线性缓冲（SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER 或两个方向位
    * 都不带，与 vkd3d-proton 同一判法）。 */
   bool to_resource;
   /* 带 NO_HAZARD：省去拷贝之前的那一次传输屏障。 */
   bool no_hazard;
   /* 保留资源是缓冲。 */
   bool is_buffer;
   /* 纹理一侧的 D3D12_IMAGE_ASPECT_*：带深度模板标志的取深度，其余取颜色。 */
   uint32_t aspect;
   /* 纹理一侧缓冲区域的行长与图像高度（纹素），等于标准块的宽与高。 */
   uint32_t row_length;
   uint32_t image_height;
   uint32_t count;
   struct d3d12_tile_copy_item *items;
};

/* 一次 CopyTiles 的参数核对与计划，判定次序：
 *   1. Flags：未知位、两个方向位同时带时拒绝；
 *   2. 采样数：资源描述的 SampleDesc.Count 或块形状的采样数大于 1 时拒绝（规范
 *      的线性布局按采样交错，PanVK 的缓冲与图像拷贝没有这种排法）；
 *   3. d3d12_tile_copy_plan：区域越界、BufferStartOffsetInBytes 不是 65536 的
 *      整数倍、访问打包块时拒绝；
 *   4. 每块在线性缓冲里触及的区间 [buffer_offset, buffer_offset + valid_bytes)
 *      不得越过 buffer_size（线性缓冲描述的 Width）。
 * items 的容量 cap 须不小于 pRegionSize->NumTiles。通过时返回 1 并填 *out；拒绝时
 * 返回 0，*err 写出字段、取值与原因。不写日志、不分配。 */
int
d3d12_cmd_tile_copy_prepare(const D3D12DDIARG_CREATERESOURCE_0109 *tiled_desc,
                            const struct d3d12_tile_space *space,
                            const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                            const D3D12DDI_TILE_REGION_SIZE *size,
                            uint64_t buffer_offset, uint64_t buffer_size,
                            D3D12DDI_TILE_COPY_FLAGS flags,
                            struct d3d12_tile_copy_item *items, uint32_t cap,
                            struct d3d12_cmd_tile_copy_plan *out,
                            struct d3d12_texture_rules_error *err);

/* pfnCopyTiles（下标 12，PFND3D12DDI_COPYTILES）：列表句柄、保留资源、区域起点
 * 与大小、线性缓冲、线性缓冲里的起始字节偏移与拷贝标志。
 *
 * 次序：第一次调用写入参行（之后在详细开关下写）→ 录制态核对（
 * d3d12_cmd_list_dispatch_target，结束开着的渲染通道）→ 两端资源（hResource 是
 * 建出的保留资源、hBuffer 是建出的缓冲且有后端缓冲）→ 计划
 * （d3d12_cmd_tile_copy_prepare）→ 不带 NO_HAZARD 时录一次传输屏障 → 谓词区间
 * 里录拷贝 → 再录一次传输屏障。屏障是拷贝阶段的传输写到拷贝阶段的传输读写，与
 * COPY_DEST、COPY_SOURCE 两种状态的换算相同：前一次让此前写同一资源的拷贝先完成，
 * 后一次让本次的写先于此后的拷贝。
 *
 * 入口没有返回值：参数不合法写一行原因（对象、字段与取值）、跳过这一次调用，同一
 * 原因只写第一次；后端缺失、后端失败与区域数组分配失败进入出错态并经
 * pfnSetCommandListErrorCb 报一次。 */
VOID APIENTRY
d3d12_cmd_list_copy_tiles(D3D12DDI_HCOMMANDLIST hCommandList,
                          D3D12DDI_HRESOURCE hResource,
                          const D3D12DDI_TILED_RESOURCE_COORDINATE *pRegionStartCoord,
                          const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
                          D3D12DDI_HRESOURCE hBuffer,
                          UINT64 BufferStartOffsetInBytes,
                          D3D12DDI_TILE_COPY_FLAGS Flags);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_TILE_COPY_H */
