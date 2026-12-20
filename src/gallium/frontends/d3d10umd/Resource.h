/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Resource.h --
 *    Functions that manipulate GPU resources.
 */

#ifndef RESOURCE_H
#define RESOURCE_H

#include "DriverIncludes.h"
#include "TileLayout.h"

struct Resource;
struct Device;

/* D11-OPT-TILE：平铺资源的块号空间（Tiled.cpp 填）。`packed_mips` /
 * `packed_tiles` 是 pfnGetMipPacking 的两个答案。预留段长不在这里：由 panfrost
 * 按自己的布局定（panfrost_wddm_tile_reservation_size）。 */
struct TiledLayoutResult {
   d3d10umd_tile::TextureTiling tiling;
   uint64_t total_tiles;
   uint32_t packed_mips;
   uint32_t packed_tiles;
};

/* 算平铺纹理的块号空间。`packed_bytes` 是打包 mip 那一段的字节数，取自建立
 * 之后 panfrost 的实际布局（TileLayout.h 的 PackedBytesFromImageLayout）；没有
 * 打包 mip 时忽略。判定的原因是 TileLayout.h 的 TileShapeVerdict；表中没有
 * 标准块形状、采样数不是 1 或 4、含模板、打包 mip 配数组大小大于 1 等都在
 * 这里拒绝。建立之前的判定用 TileLayout.h 的 CheckTexture2DTilingShape，不需要
 * 打包字节数。 */
d3d10umd_tile::TileShapeVerdict TiledTextureLayoutFor(
   unsigned dxgi_format, unsigned sample_count, unsigned width, unsigned height,
   unsigned mip_levels, unsigned array_size, uint64_t packed_bytes,
   struct TiledLayoutResult *result);

/* 平铺缓冲的块数：按字节向上取整到 64 KiB，没有打包 mip。 */
void TiledBufferLayoutFor(uint64_t size_bytes, struct TiledLayoutResult *result);

/* 走 panfrost 的私有入口建一段只有 GPU 地址的平铺纹理；失败返回 NULL（原因
 * 由 panfrost 写）。`out_va` 是预留段的起点，段长由 panfrost 按自己的布局定。 */
struct pipe_resource *TiledCreateTextureResource(
   struct pipe_screen *screen, const struct pipe_resource *templat,
   uint64_t *out_va);

/* 走 panfrost 的私有入口建一段只有 GPU 地址的平铺缓冲：线性布局，一个
 * 64 KiB 块是一段连续地址，段长是块数 × 64 KiB。 */
struct pipe_resource *TiledCreateBufferResource(
   struct pipe_screen *screen, const struct pipe_resource *templat,
   uint64_t *out_va);

/* pfnGetMipPacking 的实现。不是平铺资源时返回 0 并写一行原因。 */
void TiledGetMipPacking(const struct Resource *resource, unsigned *pNumPackedMips,
                        unsigned *pNumTilesForPackedMips);

/* pfnUpdateTileMappings 的实现（Tiled.cpp）：解析区域与范围、写映射表，再按
 * 块到地址段生成页表更新。拒绝与失败经 pfnSetErrorCb 返回 E_OUTOFMEMORY，并写
 * 对象、字段与取值。 */
void TiledUpdateTileMappings(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hTiledResource,
   UINT NumTiledResourceRegions,
   __in_opt const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
      *pTiledResourceRegionStartCoords,
   __in_opt const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTiledResourceRegionSizes,
   D3D10DDI_HRESOURCE hTilePool, UINT NumRanges,
   __in_opt const UINT *pRangeFlags,
   __in_opt const UINT *pTilePoolStartOffsets,
   __in_opt const UINT *pRangeTileCounts, UINT Flags);

/* pfnCopyTileMappings 的实现（Tiled.cpp）：把源资源一段区域的映射拷到目的
 * 资源，源与目的可以重叠；页表更新失败时目的表恢复成调用前的样子。 */
void TiledCopyTileMappings(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDestTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pDestRegionStartCoord,
   D3D10DDI_HRESOURCE hSourceTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pSourceRegionStartCoord,
   __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTileRegionSize, UINT Flags);

/* pfnResizeTilePool 的实现（Tiled.cpp）：增长时复用旧段或新建分配，缩小时
 * 只降可用大小并放掉没有映射引用的段。 */
void TiledResizeTilePool(D3D10DDI_HDEVICE hDevice,
                         D3D10DDI_HRESOURCE hTilePool,
                         UINT64 NewSizeInBytes);

/* pfnTiledResourceBarrier 的实现（Tiled.cpp）：提交待执行批次并加内存屏障。 */
void TiledResourceBarrier(struct pipe_context *pipe);

/* 平铺池的让出与收回（Tiled.cpp）：池按全部分配处理，平铺资源本身不让出。
 * 建好但从未映射、也从未调整过的池没有池状态，按建池时的那一块分配处理。 */
unsigned TiledPoolAllocationCount(const struct Resource *pool);
unsigned TiledPoolOffer(struct pipe_context *pipe, struct Resource *pool,
                        unsigned priority);
unsigned TiledPoolReclaim(struct Resource *pool);

/* 呈现用的线性中转分配（UmdPolicy.h 的 PRESENT_ROUTE_RESOLVE_CB）：按宽高与格式
 * 经 pfnAllocateCb 建一份设备分配（不属于任何运行时资源），资源级私有数据是
 * RKG_SURF_PRIV 表面描述，再经 resource_from_handle 自有导入成单级单层单采样的
 * 二维线性纹理。内核的 Blt 类呈现按分配的表面记录读线性内存，多采样的后备缓冲
 * 解析进这一份之后才能交 pfnPresentCb（DxgiFns.cpp 的 PresentResolve）。
 * *out_allocation 回分配句柄（交帧用），失败返回 NULL 并把原因写进 *why。调用方
 * 用 pipe_resource_reference(NULL) 放掉资源，分配随它一起销毁。 */
struct pipe_resource *
ResourceCreatePresentResolve(struct Device *device, unsigned width,
                             unsigned height, enum pipe_format format,
                             unsigned dxgi_format, uint32_t *out_allocation,
                             const char **why);

/* 资源建立后的收尾：定下块号空间并写进资源（tiled_total_tiles、
 * tiled_packed_mips、tiled_packed_tiles）。平铺纹理取 panfrost 的实际布局，由它
 * 算打包块数，再与块号空间逐级核对；然后用一次重复映射把 panfrost 定下的整个
 * 预留段映到占位分配。返回 0 成功；任一步失败时写一行 CreateTiledResource
 * 原因并返回非 0，调用方放掉资源并拒绝建立。 */
int TiledResourceFinishCreate(struct pipe_context *pipe,
                              struct Resource *resource);

/* 资源销毁前等空闲并放掉映射表。预留由调用方随后 unref 资源时放掉。 */
void TiledResourceDestroy(struct pipe_context *pipe, struct Resource *resource);

/* pfnCopyTiles：平铺资源与线性缓冲之间的 64 KiB 块拷贝，经 CPU 做；方向由
 * Flags 给出，NULL 块读为 0、写丢弃。 */
void TiledCopyTiles(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pTileRegionStartCoord,
   __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTileRegionSize,
   D3D10DDI_HRESOURCE hBuffer, UINT64 BufferStartOffsetInBytes, UINT Flags);

/* pfnUpdateTiles：应用内存到平铺资源的 64 KiB 块拷贝，经 CPU 做；NULL 块写
 * 丢弃。 */
void TiledUpdateTiles(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDestTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
      *pDestTileRegionStartCoord,
   __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pDestTileRegionSize,
   __in const void *pSourceTileData, UINT Flags);

SIZE_T APIENTRY CalcPrivateResourceSize(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_CREATERESOURCE *pCreateResource);

/* D11-OPT-UMA：WDDM 2.0 起的建资源入口（PFND3D11DDI_CREATERESOURCE，与 11.x
 * 同类型）。结构比 11.x 多 TextureLayout 字段 [SDK: um/d3d10umddi.h]，
 * 只有接口不低于 2.0 的运行时才填它；2.0 起的设备函数表用本入口
 * （DeviceFuncsWddm.cpp 的 FillDeviceFuncsWddm2_0 覆盖 pfnCreateResource），
 * 11.x 与 10.x 的表走 CreateResource11 / CreateResource，不读这个字段。 */
void APIENTRY CreateResource11Wddm2_0(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,
   D3D10DDI_HRESOURCE hResource,
   D3D10DDI_HRTRESOURCE hRTResource);

void APIENTRY CreateResource(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_CREATERESOURCE *pCreateResource,
   D3D10DDI_HRESOURCE hResource,
   D3D10DDI_HRTRESOURCE hRTResource);

SIZE_T APIENTRY CalcPrivateOpenedResourceSize(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_OPENRESOURCE *pOpenResource);

void APIENTRY OpenResource(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_OPENRESOURCE *pOpenResource,
   D3D10DDI_HRESOURCE hResource,
   D3D10DDI_HRTRESOURCE hRTResource);

void APIENTRY DestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource);

/* 资源最小细节级别（11.0 新增段，定义在 Resource.cpp），Device.cpp 的
 * FillDeviceFuncs11_1 填进 11.1 表 [SDK: um/d3d10umddi.h]。 */
void APIENTRY SetResourceMinLOD(D3D10DDI_HDEVICE hDevice,
                                D3D10DDI_HRESOURCE hResource, FLOAT MinLOD);

void APIENTRY ResourceMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                 UINT SubResource, D3D10_DDI_MAP DDIMap, UINT Flags,
                 __out D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource);

void APIENTRY ResourceUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                   UINT SubResource);

void APIENTRY ResourceCopy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDstResource,
                  D3D10DDI_HRESOURCE hSrcResource);

void APIENTRY ResourceCopyRegion(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                        UINT DstSubResource, UINT DstX, UINT DstY, UINT DstZ,
                        D3D10DDI_HRESOURCE hSrcResource, UINT SrcSubResource,
                        __in_opt const D3D10_DDI_BOX *pSrcBox);

void APIENTRY ResourceResolveSubResource(D3D10DDI_HDEVICE hDevice,
                                D3D10DDI_HRESOURCE hDstResource,
                                UINT DstSubResource,
                                D3D10DDI_HRESOURCE hSrcResource,
                                UINT SrcSubResource,
                                DXGI_FORMAT ResolveFormat);

BOOL APIENTRY ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice,
                           D3D10DDI_HRESOURCE hResource);

void APIENTRY ResourceReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,
                                  D3D10DDI_HRESOURCE hResource);

void APIENTRY ResourceUpdateSubResourceUP(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
   UINT DstSubResource, __in_opt const D3D10_DDI_BOX *pDstBox,
   __in const void *pSysMemUP, UINT RowPitch, UINT DepthPitch);

#endif   /* RESOURCE_H */
