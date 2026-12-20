/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeviceFuncsWddm.cpp --
 *    D11-OPT：WDDM 1.3、2.0、2.1、
 *    2.2、2.6 五档设备函数表的填表，与换签名入口的适配。
 *
 *    1.3 表（D3DWDDM1_3DDI_DEVICEFUNCS）的前部与 11.1 表（D3D11_1DDI_DEVICEFUNCS）
 *    同名同序同偏移，只在尾部多 9 项，两个槽换签名：
 *      - pfnCheckMultisampleQualityLevels：多一个 Flags（平铺资源位）；
 *      - pfnRelocateDeviceFuncs：参数是 1.3 表的指针。
 *    所以填表先调 Device.cpp 的 FillDeviceFuncs11_1（11.1 表已经在用的那批实现），
 *    再覆盖这两个槽、补 9 个新槽。前部同序由本文件的 static_assert(offsetof)
 *    逐组核对，项数由 sizeof 核对；不把旧签名的函数强转进新槽。
 *
 *    9 个新槽：GetMipPacking 接平铺资源（Tiled.cpp 回答每切片的打包 mip 数与
 *    打包块数）；UpdateTileMappings 接 Tiled.cpp 的解析、映射表与页表更新；
 *    CopyTileMappings、CopyTiles、UpdateTiles、TiledResourceBarrier、
 *    ResizeTilePool 五个也已接上（CopyTiles、UpdateTiles 经 CPU 在平铺资源与
 *    线性缓冲之间按 64 KiB 块拷贝）；SetMarker、SetMarkerMode 两个标记入口不
 *    支持时间戳标记，类型 137 返回 0，记一行原因后不做事。
 *
 *    2.0 表（D3DWDDM2_0DDI_DEVICEFUNCS）的前部与 1.3 表同名同序同偏移，尾部
 *    多 4 项（SetHardwareProtection、GetResourceLayout、RetrieveShaderComment、
 *    SetHardwareProtectionState），另有 12 个槽换签名（SRV / RTV / UAV 三组的
 *    大小与建立、光栅状态的大小与建立、查询的大小与建立、pfnFlush、
 *    pfnRelocateDeviceFuncs）。前五组由本文件拷旧结构后调 11.x 实现；pfnFlush
 *    只认 3D 上下文（其余取值写原因后返回 FALSE）；重定位通知不做事。GetResourceLayout
 *    按 panfrost 的布局回答（线性资源报 ROW_MAJOR 与逐子资源的偏移与行距，其余
 *    报 UNDEFINED）；受保护内容与着色器注释尚未实现，按"拒绝要写原因"记一行。
 *    建资源槽换成 CreateResource11Wddm2_0：2.0 起的结构多 TextureLayout 字段
 *    [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATERESOURCE 的 TextureLayout]，只有这个入口读它。
 *    2.1 表（D3DWDDM2_1DDI_DEVICEFUNCS）在 2.0 表的 168 项之后加 2 项
 *    （pfnAcquireResource、pfnReleaseResource，WDDM 2.1 的同步令牌），
 *    pfnRelocateDeviceFuncs 换成 2.1 表的指针。运行时把 ID3D11DeviceContext4::Wait
 *    与呈现批处理交成这两个入口；它们先交出此前的工作，再经设备回调表的
 *    pfnAcquireResourceCb / pfnReleaseResourceCb 把令牌和本设备的渲染上下文交给运行时，
 *    运行时在这个上下文上排 GPU 等待或发信号（SyncTokenToRuntime）。
 *    2.2 表再加 4 项着色器缓存会话入口（ShaderCache.cpp：能力类型 155 回
 *    TRUE，运行时会创建缓存会话；入口接会话的生命周期，序列化由后续小节接上）；
 *    2.6 表再加 2 项扫描输出入口（按资源布局回答扫描时序，判定在 ScanoutCaps.h
 *    的纯函数；准备入口只提交未提交的渲染）。
 *    每档先 memset 整张表、调前一张的填表入口，再补新槽与换签名的重定位入口；
 *    前部同序与项数由本文件的 static_assert(offsetof/sizeof) 逐档核对，不把旧
 *    签名强转进新槽。
 *
 *    DXGI 基础函数表不在本文件填：CreateDevice 在设备表之后调 DxgiFns.cpp 的
 *    FillDxgiBaseFunctions 整张填一次（2.1 起的接口判 1.5 表，2.2 之后判 1.6.1）。
 *
 *    换签名的适配：Flags 为 0 时转 10.x 实现（答案与 11.x 路径逐值相同）；带
 *    TILED_RESOURCE 位时是平铺资源的查询，转 Device.cpp 的
 *    CheckTiledMultisampleQualityLevels（1 与 4 个采样下可平铺的格式返回 1 档）。
 *    RelocateDeviceFuncs 只接新参数类型，函数体为空（与 11.1 的那个空实现同）。
 * 文档：D11-OPT-DDI2X
 */

#include "Device.h"
#include "Debug.h"
#include "DxgiFns.h"
#include "Resource.h"
#include "ResourceModifier.h"
#include "ScanoutCaps.h"
#include "State.h"
#include "UmdPolicy.h"

#include "drm-uapi/drm_fourcc.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 视频格式资源判定（VideoResource.cpp 定义）。WDDM 2.0 的
 * 建视图入口用它决定要不要绕过下面那段"PlaneSlice 非 0 一律拒绝"——视频资源不按
 * PlaneSlice 选平面，平面由视图格式在 VideoFormat.h 的兼容表里选，交给下层 11.x
 * 入口（CreateShaderResourceView11 / CreateRenderTargetView /
 * CreateUnorderedAccessView）里的 VideoViewResolve 分流处理。 */
extern "C" int VideoResourceIsVideo(D3D10DDI_HRESOURCE hDrvResource);
SIZE_T APIENTRY CalcPrivateShaderResourceViewSize11(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView);
void APIENTRY CreateShaderResourceView11(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView,
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView);
SIZE_T APIENTRY CalcPrivateRenderTargetViewSize(
   D3D10DDI_HDEVICE hDevice,
   const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreateRenderTargetView);
void APIENTRY CreateRenderTargetView(
   D3D10DDI_HDEVICE hDevice,
   const D3D10DDIARG_CREATERENDERTARGETVIEW *pCreateRenderTargetView,
   D3D10DDI_HRENDERTARGETVIEW hRenderTargetView,
   D3D10DDI_HRTRENDERTARGETVIEW hRTRenderTargetView);
SIZE_T APIENTRY CalcPrivateUnorderedAccessViewSize(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *pCreateUnorderedAccessView);
void APIENTRY CreateUnorderedAccessView(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *pCreateUnorderedAccessView,
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,
   D3D11DDI_HRTUNORDEREDACCESSVIEW hRTUnorderedAccessView);
SIZE_T APIENTRY CalcPrivateRasterizerStateSize11_1(
   D3D10DDI_HDEVICE hDevice,
   const D3D11_1_DDI_RASTERIZER_DESC *pRasterizerDesc);
void APIENTRY CreateRasterizerState11_1(
   D3D10DDI_HDEVICE hDevice,
   const D3D11_1_DDI_RASTERIZER_DESC *pRasterizerDesc,
   D3D10DDI_HRASTERIZERSTATE hRasterizerState,
   D3D10DDI_HRTRASTERIZERSTATE hRTRasterizerState);
SIZE_T APIENTRY CalcPrivateQuerySize(
   D3D10DDI_HDEVICE hDevice,
   const D3D10DDIARG_CREATEQUERY *pCreateQuery);
void APIENTRY CreateQuery(
   D3D10DDI_HDEVICE hDevice,
   const D3D10DDIARG_CREATEQUERY *pCreateQuery,
   D3D10DDI_HQUERY hQuery,
   D3D10DDI_HRTQUERY hRTQuery);
BOOL APIENTRY FlushWddm2_0(D3D10DDI_HDEVICE hDevice, UINT ContextType,
                           UINT FlushFlags);

/* D11-OPT-CACHE：2.2 的 4 个运行时着色器缓存会话入口（ShaderCache.cpp）。 */
SIZE_T APIENTRY CalcPrivateShaderCacheSessionSizeWddm2_2(D3D10DDI_HDEVICE hDevice);
void APIENTRY CreateShaderCacheSessionWddm2_2(
   D3D10DDI_HDEVICE hDevice, D3DWDDM2_2DDI_HCACHESESSION hCacheSession,
   D3DWDDM2_2DDI_HRTCACHESESSION hRTCacheSession);
void APIENTRY DestroyShaderCacheSessionWddm2_2(
   D3D10DDI_HDEVICE hDevice, D3DWDDM2_2DDI_HCACHESESSION hCacheSession);
void APIENTRY SetShaderCacheSessionWddm2_2(
   D3D10DDI_HDEVICE hDevice, D3DWDDM2_2DDI_HCACHESESSION hCacheSession);

#if D3D11DDI_MINOR_HEADER_VERSION >= 6
#define WDDM2_0_PLANE_SLICE(view) ((view).PlaneSlice)
#else
#define WDDM2_0_PLANE_SLICE(view) ((view).PlaneIndex)
#endif

/* 表前部同名同序：逐组核对两张表的对应成员在同一偏移。组界按 WDK 头的
 * 频段注释与新增段的分界取。 */
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP),
              "1.3 table: high-frequency group starts at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnIaSetIndexBuffer) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnIaSetIndexBuffer),
              "1.3 table: high-frequency group ends at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnDrawIndexedInstanced) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnDrawIndexedInstanced),
              "1.3 table: middle-frequency group starts at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnResourceResolveSubresource) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnResourceResolveSubresource),
              "1.3 table: middle-frequency group ends at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnResourceMap) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnResourceMap),
              "1.3 table: infrequent group starts at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnSetTextFilterSize) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnSetTextFilterSize),
              "1.3 table: 10.x part ends at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnResourceConvert) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnResourceConvert),
              "1.3 table: 10.1 entries start at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS,
                       pfnDrawIndexedInstancedIndirect) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnDrawIndexedInstancedIndirect),
              "1.3 table: 11.0 entries start at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnDiscard) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnDiscard),
              "1.3 table: 11.1 entries start at the same offset");
static_assert(offsetof(D3D11_1DDI_DEVICEFUNCS, pfnClearView) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnClearView),
              "1.3 table: the 11.1 table ends with the same entry");

/* 1.3 的 9 个新槽紧跟 11.1 表的最后一个成员；整张表正好多 9 个指针。 */
static_assert(offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnUpdateTileMappings) ==
              sizeof(D3D11_1DDI_DEVICEFUNCS),
              "1.3 table: the new entries start right after the 11.1 table");
static_assert(sizeof(D3DWDDM1_3DDI_DEVICEFUNCS) -
                 sizeof(D3D11_1DDI_DEVICEFUNCS) ==
              9 * sizeof(((D3DWDDM1_3DDI_DEVICEFUNCS *)0)->pfnSetMarker),
              "1.3 table: 9 new entries");

static_assert(d3d10umd_policy::WDDM20_CONSERVATIVE_RASTERIZATION_OFF ==
                 (unsigned)D3DWDDM2_0DDI_CONSERVATIVE_RASTERIZATION_OFF,
              "WDDM 2.0 conservative rasterization value drift");
static_assert(d3d10umd_policy::WDDM20_CONTEXTTYPE_ALL ==
                 (unsigned)D3DWDDM2_0DDI_CONTEXTTYPE_ALL &&
                 d3d10umd_policy::WDDM20_CONTEXTTYPE_3D ==
                 (unsigned)D3DWDDM2_0DDI_CONTEXTTYPE_3D,
              "WDDM 2.0 context type value drift");
static_assert(d3d10umd_policy::WDDM20_CONTEXTTYPE_COMPUTE ==
                 (unsigned)D3DWDDM2_0DDI_CONTEXTTYPE_COMPUTE &&
                 d3d10umd_policy::WDDM20_CONTEXTTYPE_COPY ==
                    (unsigned)D3DWDDM2_0DDI_CONTEXTTYPE_COPY &&
                 d3d10umd_policy::WDDM20_CONTEXTTYPE_VIDEO ==
                    (unsigned)D3DWDDM2_0DDI_CONTEXTTYPE_VIDEO,
              "WDDM 2.0 context type bits");
static_assert((unsigned)D3D10DDIRESOURCE_BUFFER ==
                 d3d10umd_policy::WDDM20_RESOURCE_DIMENSION_BUFFER,
              "D3D10DDIRESOURCE_BUFFER value drift");
static_assert((unsigned)D3D10DDIRESOURCE_TEXTURE1D ==
                 d3d10umd_policy::WDDM20_RESOURCE_DIMENSION_TEXTURE1D,
              "D3D10DDIRESOURCE_TEXTURE1D value drift");
static_assert((unsigned)D3D10DDIRESOURCE_TEXTURE2D ==
                 d3d10umd_policy::WDDM20_RESOURCE_DIMENSION_TEXTURE2D,
              "D3D10DDIRESOURCE_TEXTURE2D value drift");
static_assert((unsigned)D3D10DDIRESOURCE_TEXTURE3D ==
                 d3d10umd_policy::WDDM20_RESOURCE_DIMENSION_TEXTURE3D,
              "D3D10DDIRESOURCE_TEXTURE3D value drift");
static_assert((unsigned)D3D10DDIRESOURCE_TEXTURECUBE ==
                 d3d10umd_policy::WDDM20_RESOURCE_DIMENSION_TEXTURECUBE,
              "D3D10DDIRESOURCE_TEXTURECUBE value drift");
static_assert((unsigned)D3D11DDIRESOURCE_BUFFEREX ==
                 d3d10umd_policy::WDDM20_RESOURCE_DIMENSION_BUFFEREX,
              "D3D11DDIRESOURCE_BUFFEREX value drift");

static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP),
              "2.0 table: high-frequency group starts at the same offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnIaSetIndexBuffer) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnIaSetIndexBuffer),
              "2.0 table: high-frequency group ends at the same offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnDrawIndexedInstanced) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnDrawIndexedInstanced),
              "2.0 table: middle-frequency group starts at the same offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnResourceResolveSubresource) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnResourceResolveSubresource),
              "2.0 table: middle-frequency group ends at the same offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnResourceMap) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnResourceMap),
              "2.0 table: infrequent group starts at the same offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnCalcPrivateShaderResourceViewSize) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnCalcPrivateShaderResourceViewSize),
              "2.0 table: SRV group offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnCalcPrivateRenderTargetViewSize) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnCalcPrivateRenderTargetViewSize),
              "2.0 table: RTV group offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnCalcPrivateUnorderedAccessViewSize) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnCalcPrivateUnorderedAccessViewSize),
              "2.0 table: UAV group offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnCalcPrivateRasterizerStateSize) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnCalcPrivateRasterizerStateSize),
              "2.0 table: rasterizer group offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnCalcPrivateQuerySize) ==
              offsetof(D3DWDDM1_3DDI_DEVICEFUNCS,
                       pfnCalcPrivateQuerySize),
              "2.0 table: query group offset");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnSetHardwareProtection) ==
              sizeof(D3DWDDM1_3DDI_DEVICEFUNCS),
              "2.0 table: WDDM 2.0 entries start after the 1.3 table");
static_assert(sizeof(D3DWDDM2_0DDI_DEVICEFUNCS) -
                 sizeof(D3DWDDM1_3DDI_DEVICEFUNCS) ==
              4 * sizeof(((D3DWDDM2_0DDI_DEVICEFUNCS *)0)->pfnSetHardwareProtection),
              "2.0 table: four new entries");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnRetrieveShaderComment) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnGetResourceLayout) +
                 sizeof(((D3DWDDM2_0DDI_DEVICEFUNCS *)0)->pfnGetResourceLayout),
              "2.0 table: resource layout and shader comment order");
static_assert(offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnSetHardwareProtectionState) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnRetrieveShaderComment) +
                 sizeof(((D3DWDDM2_0DDI_DEVICEFUNCS *)0)->pfnRetrieveShaderComment),
              "2.0 table: hardware protection state is last");

/* 2.1 表：前 168 项与 2.0 表同名同序；两个同步令牌入口紧跟其后。 */
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP),
              "2.1 table: high-frequency group starts at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnIaSetIndexBuffer) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnIaSetIndexBuffer),
              "2.1 table: high-frequency group ends at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnDrawIndexedInstanced) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnDrawIndexedInstanced),
              "2.1 table: middle-frequency group starts at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnResourceMap) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnResourceMap),
              "2.1 table: infrequent group starts at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnClearView) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnClearView),
              "2.1 table: 11.1 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnUpdateTileMappings) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnUpdateTileMappings),
              "2.1 table: 1.3 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnSetHardwareProtection) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS, pfnSetHardwareProtection),
              "2.1 table: 2.0 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS,
                       pfnSetHardwareProtectionState) ==
              offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,
                       pfnSetHardwareProtectionState),
              "2.1 table: the 2.0 table ends at the same entry");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnAcquireResource) ==
              sizeof(D3DWDDM2_0DDI_DEVICEFUNCS),
              "2.1 table: the new entries start after the 2.0 table");
static_assert(sizeof(D3DWDDM2_1DDI_DEVICEFUNCS) -
                 sizeof(D3DWDDM2_0DDI_DEVICEFUNCS) ==
              2 * sizeof(((D3DWDDM2_1DDI_DEVICEFUNCS *)0)->pfnAcquireResource),
              "2.1 table: two new entries");
static_assert(offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnReleaseResource) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnAcquireResource) +
                 sizeof(((D3DWDDM2_1DDI_DEVICEFUNCS *)0)->pfnAcquireResource),
              "2.1 table: acquire then release");

/* 2.2 表：前 170 项与 2.1 表同名同序；4 项着色器缓存会话入口紧跟其后。 */
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP),
              "2.2 table: high-frequency group starts at the same offset");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnResourceMap) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnResourceMap),
              "2.2 table: infrequent group starts at the same offset");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnClearView) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnClearView),
              "2.2 table: 11.1 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnUpdateTileMappings) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnUpdateTileMappings),
              "2.2 table: 1.3 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnSetHardwareProtection) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnSetHardwareProtection),
              "2.2 table: 2.0 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnAcquireResource) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnAcquireResource),
              "2.2 table: 2.1 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnReleaseResource) ==
              offsetof(D3DWDDM2_1DDI_DEVICEFUNCS, pfnReleaseResource),
              "2.2 table: the 2.1 table ends at the same entry");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS,
                       pfnCalcPrivateShaderCacheSessionSize) ==
              sizeof(D3DWDDM2_1DDI_DEVICEFUNCS),
              "2.2 table: the new entries start after the 2.1 table");
static_assert(sizeof(D3DWDDM2_2DDI_DEVICEFUNCS) -
                 sizeof(D3DWDDM2_1DDI_DEVICEFUNCS) ==
              4 * sizeof(((D3DWDDM2_2DDI_DEVICEFUNCS *)0)->pfnCalcPrivateShaderCacheSessionSize),
              "2.2 table: four new entries");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnCreateShaderCacheSession) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS,
                       pfnCalcPrivateShaderCacheSessionSize) +
                 sizeof(((D3DWDDM2_2DDI_DEVICEFUNCS *)0)->pfnCalcPrivateShaderCacheSessionSize),
              "2.2 table: cache session entries are appended in order");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnDestroyShaderCacheSession) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnCreateShaderCacheSession) +
                 sizeof(((D3DWDDM2_2DDI_DEVICEFUNCS *)0)->pfnCreateShaderCacheSession),
              "2.2 table: cache session entries are appended in order");
static_assert(offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnSetShaderCacheSession) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnDestroyShaderCacheSession) +
                 sizeof(((D3DWDDM2_2DDI_DEVICEFUNCS *)0)->pfnDestroyShaderCacheSession),
              "2.2 table: cache session entries are appended in order");

/* 2.6 表：前 174 项与 2.2 表同名同序；2 项扫描输出入口紧跟其后。 */
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS,
                       pfnDefaultConstantBufferUpdateSubresourceUP),
              "2.6 table: high-frequency group starts at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnResourceMap) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnResourceMap),
              "2.6 table: infrequent group starts at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnClearView) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnClearView),
              "2.6 table: 11.1 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnUpdateTileMappings) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnUpdateTileMappings),
              "2.6 table: 1.3 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnSetHardwareProtection) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnSetHardwareProtection),
              "2.6 table: 2.0 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnAcquireResource) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnAcquireResource),
              "2.6 table: 2.1 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS,
                       pfnCalcPrivateShaderCacheSessionSize) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS,
                       pfnCalcPrivateShaderCacheSessionSize),
              "2.6 table: 2.2 entries start at the same offset");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnSetShaderCacheSession) ==
              offsetof(D3DWDDM2_2DDI_DEVICEFUNCS, pfnSetShaderCacheSession),
              "2.6 table: the 2.2 table ends at the same entry");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnQueryScanoutCaps) ==
              sizeof(D3DWDDM2_2DDI_DEVICEFUNCS),
              "2.6 table: the new entries start after the 2.2 table");
static_assert(sizeof(D3DWDDM2_6DDI_DEVICEFUNCS) -
                 sizeof(D3DWDDM2_2DDI_DEVICEFUNCS) ==
              2 * sizeof(((D3DWDDM2_6DDI_DEVICEFUNCS *)0)->pfnQueryScanoutCaps),
              "2.6 table: two new entries");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS,
                       pfnPrepareScanoutTransformation) ==
              offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnQueryScanoutCaps) +
                 sizeof(((D3DWDDM2_6DDI_DEVICEFUNCS *)0)->pfnQueryScanoutCaps),
              "2.6 table: query caps then prepare transformation");

static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_1 ==
                 D3DWDDM2_1_DDI_INTERFACE_VERSION,
              "WDDM 2.1 interface value drift");
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_2 ==
                 D3DWDDM2_2_DDI_INTERFACE_VERSION,
              "WDDM 2.2 interface value drift");
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_6 ==
                 D3DWDDM2_6_DDI_INTERFACE_VERSION,
              "WDDM 2.6 interface value drift");

/* 扫描输出的标志位在纯逻辑头里写死（ScanoutCaps.h 不能包含 WDK 头），这里与 DDI
 * 的枚举对齐 */
static_assert(d3d10umd_scanout_caps::FLAG_NONE ==
                 D3DWDDM2_6DDI_SCANOUT_FLAG_NONE,
              "scanout flag NONE drift");
static_assert(d3d10umd_scanout_caps::FLAG_TRANSFORMATION_REQUIRED ==
                 D3DWDDM2_6DDI_SCANOUT_FLAG_TRANSFORMATION_REQUIRED,
              "scanout flag TRANSFORMATION_REQUIRED drift");
static_assert(d3d10umd_scanout_caps::FLAG_TRANSFORMATION_DESIRED ==
                 D3DWDDM2_6DDI_SCANOUT_FLAG_TRANSFORMATION_DESIRED,
              "scanout flag TRANSFORMATION_DESIRED drift");
static_assert(d3d10umd_scanout_caps::FLAG_UNPREDICTABLE_TIMING ==
                 D3DWDDM2_6DDI_SCANOUT_FLAG_UNPREDICTABLE_TIMING,
              "scanout flag UNPREDICTABLE_TIMING drift");


/* 桩的限频关键行：前 3 次全打，之后每 1024 次一行（d3d10umd_log_slot；计数器
 * 竞争无害）。行首是入口名，后面写该入口的关键参数与拒绝的原因，便于在开发板
 * 直接看出运行时为什么认为驱动支持了平铺资源。 */
static void
StubLog(unsigned *counter, const char *entry, const char *fmt, ...)
{
   if (!d3d10umd_log_slot(counter))
      return;

   char args[224];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(args, sizeof args, fmt, ap);
   va_end(ap);
   DebugPrintf("%s #%u: %s\n", entry, *counter, args);
}


/* RelocateDeviceFuncs 的 1.3 签名：参数类型不同，函数体与 11.1 相同——装了加锁的
 * 转发时按新位置重填。 */
static void APIENTRY
RelocateDeviceFuncsWddm1_3(D3D10DDI_HDEVICE hDevice,
                           __in struct D3DWDDM1_3DDI_DEVICEFUNCS *pDeviceFunctions)
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}

/* WDK 2.0 的独立签名。 */
static void APIENTRY
RelocateDeviceFuncsWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   __in struct D3DWDDM2_0DDI_DEVICEFUNCS *pDeviceFunctions)
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}

/* 2.1 / 2.2 / 2.6 的重定位通知只换了参数类型，函数体同上。 */
static void APIENTRY
RelocateDeviceFuncsWddm2_1(
   D3D10DDI_HDEVICE hDevice,
   __in struct D3DWDDM2_1DDI_DEVICEFUNCS *pDeviceFunctions)
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}

static void APIENTRY
RelocateDeviceFuncsWddm2_2(
   D3D10DDI_HDEVICE hDevice,
   __in struct D3DWDDM2_2DDI_DEVICEFUNCS *pDeviceFunctions)
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}

static void APIENTRY
RelocateDeviceFuncsWddm2_6(
   D3D10DDI_HDEVICE hDevice,
   __in struct D3DWDDM2_6DDI_DEVICEFUNCS *pDeviceFunctions)
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}


/* CheckMultisampleQualityLevels 的 1.3 签名：多一个 Flags。0 = 普通查询，与
 * 10.x / 11.x 的答案相同；D3DWDDM1_3DDI_CHECK_MULTISAMPLE_QUALITY_LEVELS_TILED_RESOURCE
 * = 平铺资源的查询。其它位是未定义取值，返回 0 档并写原因。 */
static void APIENTRY
CheckMultisampleQualityLevelsWddm1_3(D3D10DDI_HDEVICE hDevice,
                                     DXGI_FORMAT Format,
                                     UINT SampleCount,
                                     UINT Flags,
                                     __out UINT *pNumQualityLevels)
{
   LOG_ENTRYPOINT();

   switch (d3d10umd_policy::MultisampleFlagsVerdictFor(Flags)) {
   case d3d10umd_policy::MSAA_FLAGS_TILED:
      /* 平铺资源的查询：1 与 4 个采样下可平铺的格式返回 1 档。 */
      CheckTiledMultisampleQualityLevels(hDevice, Format, SampleCount,
                                         pNumQualityLevels);
      return;
   case d3d10umd_policy::MSAA_FLAGS_REJECT_UNDEFINED: {
      static unsigned log_cnt = 0;
      StubLog(&log_cnt, "CheckMultisampleQualityLevels",
              "REJECT undefined Flags value (only 0 and the TILED_RESOURCE "
              "bit are defined): fmt=%u samples=%u flags=0x%x -> 0 quality "
              "levels", (unsigned)Format, SampleCount, Flags);
      *pNumQualityLevels = 0;
      return;
   }
   case d3d10umd_policy::MSAA_FLAGS_PLAIN:
   default:
      break;
   }

   CheckMultisampleQualityLevels(hDevice, Format, SampleCount, pNumQualityLevels);
}


/* ---- 平铺资源的 7 个入口：转 Tiled.cpp 的实现（限制见文件头）。 ---- */

static void APIENTRY
UpdateTileMappingsWddm1_3(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hTiledResource,
   UINT NumTiledResourceRegions,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
      *pTiledResourceRegionStartCoords,
   __in_opt const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTiledResourceRegionSizes,
   D3D10DDI_HRESOURCE hTilePool,
   UINT NumRanges,
   __in_opt const UINT *pRangeFlags,
   __in_opt const UINT *pTilePoolStartOffsets,
   __in_opt const UINT *pRangeTileCounts,
   UINT Flags)
{
   LOG_ENTRYPOINT();

   TiledUpdateTileMappings(hDevice, hTiledResource, NumTiledResourceRegions,
                           pTiledResourceRegionStartCoords,
                           pTiledResourceRegionSizes, hTilePool, NumRanges,
                           pRangeFlags, pTilePoolStartOffsets,
                           pRangeTileCounts, Flags);
}

static void APIENTRY
CopyTileMappingsWddm1_3(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hDestTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pDestRegionStartCoord,
   D3D10DDI_HRESOURCE hSourceTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pSourceRegionStartCoord,
   __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTileRegionSize,
   UINT Flags)
{
   LOG_ENTRYPOINT();

   TiledCopyTileMappings(hDevice, hDestTiledResource, pDestRegionStartCoord,
                         hSourceTiledResource, pSourceRegionStartCoord,
                         pTileRegionSize, Flags);
}

static void APIENTRY
CopyTilesWddm1_3(D3D10DDI_HDEVICE hDevice,
                 D3D10DDI_HRESOURCE hTiledResource,
                 __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
                    *pTileRegionStartCoord,
                 __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTileRegionSize,
                 D3D10DDI_HRESOURCE hBuffer,
                 UINT64 BufferStartOffsetInBytes,
                 UINT Flags)
{
   LOG_ENTRYPOINT();

   TiledCopyTiles(hDevice, hTiledResource, pTileRegionStartCoord,
                  pTileRegionSize, hBuffer, BufferStartOffsetInBytes, Flags);
}

static void APIENTRY
UpdateTilesWddm1_3(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hDestTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
      *pDestTileRegionStartCoord,
   __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pDestTileRegionSize,
   __in const void *pSourceTileData,
   UINT Flags)
{
   LOG_ENTRYPOINT();

   TiledUpdateTiles(hDevice, hDestTiledResource, pDestTileRegionStartCoord,
                    pDestTileRegionSize, pSourceTileData, Flags);
}

static void APIENTRY
TiledResourceBarrierWddm1_3(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HANDLETYPE TiledResourceAccessBeforeBarrierHandleType,
   __in_opt void *hTiledResourceAccessBeforeBarrier,
   D3D11DDI_HANDLETYPE TiledResourceAccessAfterBarrierHandleType,
   __in_opt void *hTiledResourceAccessAfterBarrier)
{
   LOG_ENTRYPOINT();

   (void)TiledResourceAccessBeforeBarrierHandleType;
   (void)hTiledResourceAccessBeforeBarrier;
   (void)TiledResourceAccessAfterBarrierHandleType;
   (void)hTiledResourceAccessAfterBarrier;
   TiledResourceBarrier(CastPipeContext(hDevice));
}

static void APIENTRY
GetMipPackingWddm1_3(D3D10DDI_HDEVICE hDevice,
                     D3D10DDI_HRESOURCE hTiledResource,
                     __out UINT *pNumPackedMips,
                     __out UINT *pNumTilesForPackedMips)
{
   LOG_ENTRYPOINT();

   TiledGetMipPacking(CastResource(hTiledResource), pNumPackedMips,
                      pNumTilesForPackedMips);
}

static void APIENTRY
ResizeTilePoolWddm1_3(D3D10DDI_HDEVICE hDevice,
                      D3D10DDI_HRESOURCE hTilePool,
                      UINT64 NewSizeInBytes)
{
   LOG_ENTRYPOINT();

   TiledResizeTilePool(hDevice, hTilePool, NewSizeInBytes);
}


/* ---- 两个标记入口：不支持时间戳标记（能力类型 137 返回 0），不做事。 ---- */

static void APIENTRY
SetMarkerWddm1_3(D3D10DDI_HDEVICE hDevice)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "SetMarker",
           "no-op: timestamp markers not supported (type 137 answers 0)");
}

static void APIENTRY
SetMarkerModeWddm1_3(D3D10DDI_HDEVICE hDevice,
                     D3DWDDM1_3DDI_MARKER_TYPE Type,
                     UINT Flags)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "SetMarkerMode",
           "no-op: timestamp markers not supported (type 137 answers 0): "
           "type=%u flags=0x%x", (unsigned)Type, Flags);
}


static void
RejectWddm20Input(D3D10DDI_HDEVICE hDevice, const char *entry,
                  const void *resource, const void *object,
                  const char *field, unsigned value, const char *reason,
                  unsigned *counter)
{
   if (d3d10umd_log_slot(counter)) {
      DebugPrintf("%s #%u: REJECT resource=%p object=%p %s=%u: %s\n",
                  entry, *counter, resource, object, field, value, reason);
   }
   SetError(hDevice, E_OUTOFMEMORY);
}

static void
CopyWddm20ShaderResourceView(
   const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *src,
   D3D11DDIARG_CREATESHADERRESOURCEVIEW *dst)
{
   memset(dst, 0, sizeof *dst);
   dst->hDrvResource = src->hDrvResource;
   dst->Format = src->Format;
   dst->ResourceDimension = src->ResourceDimension;

   switch (src->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      dst->Buffer = src->Buffer;
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
      dst->Tex1D = src->Tex1D;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      dst->Tex2D.MostDetailedMip = src->Tex2D.MostDetailedMip;
      dst->Tex2D.FirstArraySlice = src->Tex2D.FirstArraySlice;
      dst->Tex2D.MipLevels = src->Tex2D.MipLevels;
      dst->Tex2D.ArraySize = src->Tex2D.ArraySize;
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      dst->Tex3D = src->Tex3D;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      dst->TexCube = src->TexCube;
      break;
   case D3D11DDIRESOURCE_BUFFEREX:
      dst->BufferEx = src->BufferEx;
      break;
   default:
      break;
   }
}

static void
CopyWddm20RenderTargetView(
   const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW *src,
   D3D10DDIARG_CREATERENDERTARGETVIEW *dst)
{
   memset(dst, 0, sizeof *dst);
   dst->hDrvResource = src->hDrvResource;
   dst->Format = src->Format;
   dst->ResourceDimension = src->ResourceDimension;

   switch (src->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      dst->Buffer = src->Buffer;
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
      dst->Tex1D = src->Tex1D;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      dst->Tex2D.MipSlice = src->Tex2D.MipSlice;
      dst->Tex2D.FirstArraySlice = src->Tex2D.FirstArraySlice;
      dst->Tex2D.ArraySize = src->Tex2D.ArraySize;
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      dst->Tex3D = src->Tex3D;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      dst->TexCube = src->TexCube;
      break;
   default:
      break;
   }
}

static void
CopyWddm20UnorderedAccessView(
   const D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW *src,
   D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *dst)
{
   memset(dst, 0, sizeof *dst);
   dst->hDrvResource = src->hDrvResource;
   dst->Format = src->Format;
   dst->ResourceDimension = src->ResourceDimension;

   switch (src->ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      dst->Buffer = src->Buffer;
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
      dst->Tex1D = src->Tex1D;
      break;
   case D3D10DDIRESOURCE_TEXTURE2D:
      dst->Tex2D.MipSlice = src->Tex2D.MipSlice;
      dst->Tex2D.FirstArraySlice = src->Tex2D.FirstArraySlice;
      dst->Tex2D.ArraySize = src->Tex2D.ArraySize;
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      dst->Tex3D = src->Tex3D;
      break;
   default:
      break;
   }
}

static void
CopyWddm20RasterizerDesc(const D3DWDDM2_0DDI_RASTERIZER_DESC *src,
                         D3D11_1_DDI_RASTERIZER_DESC *dst)
{
   memset(dst, 0, sizeof *dst);
   dst->FillMode = src->FillMode;
   dst->CullMode = src->CullMode;
   dst->FrontCounterClockwise = src->FrontCounterClockwise;
   dst->DepthBias = src->DepthBias;
   dst->DepthBiasClamp = src->DepthBiasClamp;
   dst->SlopeScaledDepthBias = src->SlopeScaledDepthBias;
   dst->DepthClipEnable = src->DepthClipEnable;
   dst->ScissorEnable = src->ScissorEnable;
   dst->MultisampleEnable = src->MultisampleEnable;
   dst->AntialiasedLineEnable = src->AntialiasedLineEnable;
   dst->ForcedSampleCount = src->ForcedSampleCount;
}

static SIZE_T APIENTRY
CalcPrivateShaderResourceViewSizeWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView)
{
   LOG_ENTRYPOINT_RATELIMITED();
   D3D11DDIARG_CREATESHADERRESOURCEVIEW adapted;
   CopyWddm20ShaderResourceView(pCreateSRView, &adapted);
   return CalcPrivateShaderResourceViewSize11(hDevice, &adapted);
}

static void APIENTRY
CreateShaderResourceViewWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView,
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;

   if (!d3d10umd_policy::Wddm20ShaderResourceDimensionSupported(
          (unsigned)pCreateSRView->ResourceDimension)) {
      RejectWddm20Input(
         hDevice, "CreateShaderResourceViewWddm2_0",
         pCreateSRView->hDrvResource.pDrvPrivate,
         hShaderResourceView.pDrvPrivate, "ResourceDimension",
         (unsigned)pCreateSRView->ResourceDimension,
         "the view dimension is not handled by the 11.x implementation",
         &reject_count);
      return;
   }
   if (pCreateSRView->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
       !VideoResourceIsVideo(pCreateSRView->hDrvResource) &&
       !d3d10umd_policy::Wddm20PlaneSliceSupported(
          WDDM2_0_PLANE_SLICE(pCreateSRView->Tex2D))) {
      RejectWddm20Input(
         hDevice, "CreateShaderResourceViewWddm2_0",
         pCreateSRView->hDrvResource.pDrvPrivate,
         hShaderResourceView.pDrvPrivate, "PlaneSlice",
         WDDM2_0_PLANE_SLICE(pCreateSRView->Tex2D),
         "the 11.x implementation has no plane selection", &reject_count);
      return;
   }

   D3D11DDIARG_CREATESHADERRESOURCEVIEW adapted;
   CopyWddm20ShaderResourceView(pCreateSRView, &adapted);
   CreateShaderResourceView11(hDevice, &adapted, hShaderResourceView,
                              hRTShaderResourceView);
}

static SIZE_T APIENTRY
CalcPrivateRenderTargetViewSizeWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW *pCreateRTView)
{
   LOG_ENTRYPOINT_RATELIMITED();
   D3D10DDIARG_CREATERENDERTARGETVIEW adapted;
   CopyWddm20RenderTargetView(pCreateRTView, &adapted);
   return CalcPrivateRenderTargetViewSize(hDevice, &adapted);
}

static void APIENTRY
CreateRenderTargetViewWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW *pCreateRTView,
   D3D10DDI_HRENDERTARGETVIEW hRenderTargetView,
   D3D10DDI_HRTRENDERTARGETVIEW hRTRenderTargetView)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;

   if (!d3d10umd_policy::Wddm20RenderTargetDimensionSupported(
          (unsigned)pCreateRTView->ResourceDimension)) {
      RejectWddm20Input(
         hDevice, "CreateRenderTargetViewWddm2_0",
         pCreateRTView->hDrvResource.pDrvPrivate,
         hRenderTargetView.pDrvPrivate, "ResourceDimension",
         (unsigned)pCreateRTView->ResourceDimension,
         "the view dimension is not handled by the 11.x implementation",
         &reject_count);
      return;
   }
   if (pCreateRTView->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
       !VideoResourceIsVideo(pCreateRTView->hDrvResource) &&
       !d3d10umd_policy::Wddm20PlaneSliceSupported(
          WDDM2_0_PLANE_SLICE(pCreateRTView->Tex2D))) {
      RejectWddm20Input(
         hDevice, "CreateRenderTargetViewWddm2_0",
         pCreateRTView->hDrvResource.pDrvPrivate,
         hRenderTargetView.pDrvPrivate, "PlaneSlice",
         WDDM2_0_PLANE_SLICE(pCreateRTView->Tex2D),
         "the 11.x implementation has no plane selection", &reject_count);
      return;
   }

   D3D10DDIARG_CREATERENDERTARGETVIEW adapted;
   CopyWddm20RenderTargetView(pCreateRTView, &adapted);
   CreateRenderTargetView(hDevice, &adapted, hRenderTargetView,
                          hRTRenderTargetView);
}

static SIZE_T APIENTRY
CalcPrivateUnorderedAccessViewSizeWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW *pCreateUAV)
{
   LOG_ENTRYPOINT_RATELIMITED();
   D3D11DDIARG_CREATEUNORDEREDACCESSVIEW adapted;
   CopyWddm20UnorderedAccessView(pCreateUAV, &adapted);
   return CalcPrivateUnorderedAccessViewSize(hDevice, &adapted);
}

static void APIENTRY
CreateUnorderedAccessViewWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW *pCreateUAV,
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,
   D3D11DDI_HRTUNORDEREDACCESSVIEW hRTUnorderedAccessView)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;

   if (!d3d10umd_policy::Wddm20UnorderedAccessDimensionSupported(
          (unsigned)pCreateUAV->ResourceDimension)) {
      RejectWddm20Input(
         hDevice, "CreateUnorderedAccessViewWddm2_0",
         pCreateUAV->hDrvResource.pDrvPrivate,
         hUnorderedAccessView.pDrvPrivate, "ResourceDimension",
         (unsigned)pCreateUAV->ResourceDimension,
         "the view dimension is not handled by the 11.x implementation",
         &reject_count);
      return;
   }
   if (pCreateUAV->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
       !VideoResourceIsVideo(pCreateUAV->hDrvResource) &&
       !d3d10umd_policy::Wddm20PlaneSliceSupported(
          WDDM2_0_PLANE_SLICE(pCreateUAV->Tex2D))) {
      RejectWddm20Input(
         hDevice, "CreateUnorderedAccessViewWddm2_0",
         pCreateUAV->hDrvResource.pDrvPrivate,
         hUnorderedAccessView.pDrvPrivate, "PlaneSlice",
         WDDM2_0_PLANE_SLICE(pCreateUAV->Tex2D),
         "the 11.x implementation has no plane selection", &reject_count);
      return;
   }

   D3D11DDIARG_CREATEUNORDEREDACCESSVIEW adapted;
   CopyWddm20UnorderedAccessView(pCreateUAV, &adapted);
   CreateUnorderedAccessView(hDevice, &adapted, hUnorderedAccessView,
                             hRTUnorderedAccessView);
}

static SIZE_T APIENTRY
CalcPrivateRasterizerStateSizeWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDI_RASTERIZER_DESC *pRasterizerDesc)
{
   LOG_ENTRYPOINT_RATELIMITED();
   D3D11_1_DDI_RASTERIZER_DESC adapted;
   CopyWddm20RasterizerDesc(pRasterizerDesc, &adapted);
   return CalcPrivateRasterizerStateSize11_1(hDevice, &adapted);
}

static void APIENTRY
CreateRasterizerStateWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDI_RASTERIZER_DESC *pRasterizerDesc,
   D3D10DDI_HRASTERIZERSTATE hRasterizerState,
   D3D10DDI_HRTRASTERIZERSTATE hRTRasterizerState)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;

   if (!d3d10umd_policy::Wddm20ConservativeRasterizationSupported(
          (unsigned)pRasterizerDesc->ConservativeRasterizationMode)) {
      RejectWddm20Input(
         hDevice, "CreateRasterizerStateWddm2_0", NULL,
         hRasterizerState.pDrvPrivate, "ConservativeRasterizationMode",
         (unsigned)pRasterizerDesc->ConservativeRasterizationMode,
         "conservative rasterization is not implemented", &reject_count);
      return;
   }

   D3D11_1_DDI_RASTERIZER_DESC adapted;
   CopyWddm20RasterizerDesc(pRasterizerDesc, &adapted);
   CreateRasterizerState11_1(hDevice, &adapted, hRasterizerState,
                             hRTRasterizerState);
}

static SIZE_T APIENTRY
CalcPrivateQuerySizeWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATEQUERY *pCreateQuery)
{
   LOG_ENTRYPOINT_RATELIMITED();
   D3D10DDIARG_CREATEQUERY adapted = {};
   adapted.Query = pCreateQuery->Query;
   adapted.MiscFlags = pCreateQuery->MiscFlags;
   return CalcPrivateQuerySize(hDevice, &adapted);
}

static void APIENTRY
CreateQueryWddm2_0(
   D3D10DDI_HDEVICE hDevice,
   const D3DWDDM2_0DDIARG_CREATEQUERY *pCreateQuery,
   D3D10DDI_HQUERY hQuery,
   D3D10DDI_HRTQUERY hRTQuery)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;

   if (!d3d10umd_policy::Wddm20ContextTypeServed(pCreateQuery->ContextType)) {
      RejectWddm20Input(
         hDevice, "CreateQueryWddm2_0", NULL, hQuery.pDrvPrivate,
         "ContextType", pCreateQuery->ContextType,
         d3d10umd_policy::Wddm20ContextTypeRejectReason(pCreateQuery->ContextType),
         &reject_count);
      return;
   }

   D3D10DDIARG_CREATEQUERY adapted = {};
   adapted.Query = pCreateQuery->Query;
   adapted.MiscFlags = pCreateQuery->MiscFlags;
   CreateQuery(hDevice, &adapted, hQuery, hRTQuery);
}

static void APIENTRY
SetHardwareProtectionWddm2_0(D3D10DDI_HDEVICE hDevice,
                              D3D10DDI_HRESOURCE hResource, BOOL Protected)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;
   (void)hDevice;
   StubLog(&reject_count, "SetHardwareProtection",
           "REJECT object=%p field=Protected value=%u: no hardware content "
           "protection",
           hResource.pDrvPrivate, (unsigned)Protected);
}

static void APIENTRY
SetHardwareProtectionStateWddm2_0(D3D10DDI_HDEVICE hDevice,
                                   BOOL HwProtectionEnable)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;
   StubLog(&reject_count, "SetHardwareProtectionState",
           "REJECT object=%p field=HwProtectionEnable value=%u: "
           "no hardware content protection",
           hDevice.pDrvPrivate, (unsigned)HwProtectionEnable);
}

static HRESULT APIENTRY
RetrieveShaderCommentWddm2_0(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   WCHAR *pBuffer, SIZE_T *pCharacterCountIncludingNullTerminator)
{
   LOG_ENTRYPOINT();
   static unsigned reject_count = 0;
   const unsigned long long character_count =
      pCharacterCountIncludingNullTerminator
         ? (unsigned long long)*pCharacterCountIncludingNullTerminator : 0ull;
   (void)hDevice;
   (void)pBuffer;
   StubLog(&reject_count, "RetrieveShaderComment",
           "REJECT object=%p field=CharacterCountIncludingNullTerminator "
           "value=%llu: shader comments are not retained; returning E_NOTIMPL",
           hShader.pDrvPrivate, character_count);
   return E_NOTIMPL;
}

/* WDDM 2.0 的资源布局查询（PFND3DWDDM2_0DDI_GETRESOURCELAYOUT，[SDK:
 * um/d3d10umddi.h 的 PFND3DWDDM2_0DDI_GETRESOURCELAYOUT]）。按 panfrost 的布局回答：
 *   - 线性资源（修饰符是 DRM_FORMAT_MOD_LINEAR，含 ROW_MAJOR 建出来的默认
 *     纹理与共享路线导入的资源）报 ROW_MAJOR，并逐子资源填 BaseOffset /
 *     RowPitch / DepthPitch。三个值取自屏的 resource_get_param（panfrost 的
 *     OFFSET / STRIDE 就是 pan_image_get_wsi_offset / _row_pitch）；层间偏移按
 *     panfrost 的层步长（pan_layout.c 的 array_stride_B）加。
 *   - 其余（平铺、AFBC、软件屏）报 UNDEFINED 与全 0：没有 D3D 认识的布局。
 * 分配句柄取资源上记的 KMT 句柄：只有共享路线（前端自建分配）有，设备分配的
 * 资源为 0。标准交错不支持，pMipLevelSwizzleTransition 恒 0。 */
static void APIENTRY
GetResourceLayoutWddm2_0(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
   UINT SubresourceCount, D3DKMT_HANDLE *pAllocation,
   D3DWDDM2_0DDI_TEXTURE_LAYOUT *pTextureLayout,
#if D3D11DDI_MINOR_HEADER_VERSION >= 6
   UINT *pMipLevelSwizzleTransition,
#endif
   D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT *pSubresourceLayouts)
{
   LOG_ENTRYPOINT();

   Device *device = CastDevice(hDevice);
   struct pipe_screen *screen = device ? device->screen : NULL;
   Resource *resource = hResource.pDrvPrivate ? CastResource(hResource) : NULL;
   struct pipe_resource *pres = resource ? resource->resource : NULL;
   const unsigned mip_levels = resource && resource->MipLevels ? resource->MipLevels : 1u;
   const uint64_t modifier = ResourceModifierOf(screen, pres);
   bool linear = false;
   unsigned layout = d3d10umd_policy::DDI_TL_UNDEFINED;

   /* 缓冲没有纹理布局：布局字段对缓冲没有意义，报 UNDEFINED。软件档与查不到修饰符时
    * 按线性（ResourceModifier.h）。 */
   if (pres)
      linear = !resource->buffer && modifier == DRM_FORMAT_MOD_LINEAR;
   if (linear)
      layout = d3d10umd_policy::DDI_TL_ROW_MAJOR;

   if (pAllocation)
      *pAllocation = resource ? resource->hAllocation : 0;
   if (pTextureLayout)
      *pTextureLayout = (D3DWDDM2_0DDI_TEXTURE_LAYOUT)layout;
#if D3D11DDI_MINOR_HEADER_VERSION >= 6
   if (pMipLevelSwizzleTransition)
      *pMipLevelSwizzleTransition = 0;
#endif

   if (pSubresourceLayouts) {
      memset(pSubresourceLayouts, 0,
             SubresourceCount * sizeof *pSubresourceLayouts);

      if (linear && pres && screen && screen->resource_get_param) {
         uint64_t offsets[15] = {0};
         uint64_t pitches[15] = {0};
         unsigned heights[15] = {0};
         const unsigned levels = mip_levels < 15u ? mip_levels : 15u;
         /* 压缩格式的行距按块算，高也折成块高（pan_mod.c 的
          * mip_extent_el.height = DIV_ROUND_UP(pixel_height, blockheight)）。 */
         const unsigned block_height = util_format_get_blockheight(pres->format);

         for (unsigned l = 0; l < levels; ++l) {
            uint64_t v = 0;

            if (screen->resource_get_param(screen, NULL, pres, 0, 0, l,
                                           PIPE_RESOURCE_PARAM_OFFSET, 0, &v))
               offsets[l] = v;
            if (screen->resource_get_param(screen, NULL, pres, 0, 0, l,
                                           PIPE_RESOURCE_PARAM_STRIDE, 0, &v))
               pitches[l] = v;
            heights[l] = DIV_ROUND_UP(u_minify(pres->height0, l), block_height);
         }

         /* 层步长取 panfrost 布局给出的值（PIPE_RESOURCE_PARAM_LAYER_STRIDE，
          * 含层对齐与显式层距），前端不重算。取不到时只有第 0 层的出参可信：
          * 单层资源仍然回答，多层资源的其余层留 0 并写一行原因。 */
         uint64_t layer_stride = 0;
         const bool have_layer_stride =
            screen->resource_get_param(screen, NULL, pres, 0, 0, 0,
                                       PIPE_RESOURCE_PARAM_LAYER_STRIDE, 0,
                                       &layer_stride);
         if (!have_layer_stride && pres->array_size > 1) {
            static unsigned stride_log = 0;
            if (d3d10umd_log_slot(&stride_log)) {
               DebugPrintf("GetResourceLayout #%u: object=%p array=%u: the driver "
                           "reports no layer stride, layers above 0 are left zero\n",
                           stride_log, hResource.pDrvPrivate, pres->array_size);
            }
         }

         for (UINT i = 0; i < SubresourceCount; ++i) {
            const unsigned level = i % mip_levels;
            const unsigned layer = i / mip_levels;

            if (i >= resource->NumSubResources || level >= levels ||
                (layer > 0 && !have_layer_stride))
               continue;

            const d3d10umd_policy::SubresourceLayout sl =
               d3d10umd_policy::LinearSubresourceLayout(
                  layer, offsets[level], pitches[level], heights[level],
                  layer_stride);

            pSubresourceLayouts[i].BaseOffset = sl.base_offset;
            pSubresourceLayouts[i].RowPitch = sl.row_pitch;
            pSubresourceLayouts[i].DepthPitch = sl.depth_pitch;
         }
      }
   }

   static unsigned layout_log_count = 0;
   if (d3d10umd_log_slot(&layout_log_count)) {
      DebugPrintf("GetResourceLayout #%u: object=%p hAllocation=0x%x "
                  "TextureLayout=%u modifier=0x%llx SubresourceCount=%u "
                  "mips=%u: %s\n", layout_log_count, hResource.pDrvPrivate,
                  resource ? (unsigned)resource->hAllocation : 0u, layout,
                  (unsigned long long)modifier, SubresourceCount, mip_levels,
                  linear ? "linear layout reported (row-major)"
                         : "no D3D layout (undefined; panfrost private layout)");
   }
}

/* ---- WDDM 2.1 的两个同步令牌入口：把令牌与本设备的上下文交给运行时。 ---- */

/* 渲染所用的运行时上下文（pan_context.c；纯软件构建由 DxgiFns.cpp 的 /alternatename 落到空实现，
 * 返回 NULL）。 */
extern "C" void *panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

/* 运行时把 ID3D11DeviceContext4::Wait 交成 AcquireResource（资源为空），呈现批处理在交帧前后也用
 * 这一对入口（UmdPolicy.h 的 SyncTokenPlan）。两个入口都先交出此前记下的工作：取用时它们不该排在
 * 等待之后，放开时信号要在它们之后。再经 pfnAcquireResourceCb / pfnReleaseResourceCb 把令牌和本设备
 * 唯一的渲染上下文交给运行时，运行时在这个上下文上排 GPU 等待或发信号。交不了时写一行原因，入口
 * 仍然返回（void）。 */
static void
SyncTokenToRuntime(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, HANDLE hSyncToken,
                   bool acquire, unsigned *log_cnt)
{
   Device *pDevice = CastDevice(hDevice);
   const char *name = acquire ? "AcquireResource" : "ReleaseResource";
   PFND3DDDI_SYNCTOKENCB cb = acquire ? pDevice->KTCallbacks.pfnAcquireResourceCb
                                      : pDevice->KTCallbacks.pfnReleaseResourceCb;
   HANDLE hctx = NULL;
   unsigned plan;

   /* 与 Device.cpp 的 Flush 入口相同的两步（那个入口是文件内的 static）：没丢失时冲批，
    * 再按检查点查一次设备丢失。 */
   if (!pDevice->DeviceLost)
      pDevice->pipe->flush(pDevice->pipe, NULL, 0);
   CheckDeviceLost(pDevice, name, true);
   if (!pDevice->DeviceLost)
      hctx = (HANDLE)panfrost_wddm_context_runtime_hcontext(pDevice->pipe);
   plan = d3d10umd_policy::SyncTokenPlan(pDevice->DeviceLost != FALSE, cb != NULL, hctx != NULL);
   if (plan != d3d10umd_policy::SYNC_TOKEN_TO_RUNTIME) {
      if (d3d10umd_log_slot(log_cnt)) {
         DebugPrintf("%s #%u: SKIP object=%p field=%s value=%p resource=%p token=%p: %s\n", name, *log_cnt,
                     hDevice.pDrvPrivate,
                     plan == d3d10umd_policy::SYNC_TOKEN_NO_CALLBACK
                        ? (acquire ? "pfnAcquireResourceCb" : "pfnReleaseResourceCb")
                        : (plan == d3d10umd_policy::SYNC_TOKEN_NO_CONTEXT ? "runtime context" : "DeviceLost"),
                     plan == d3d10umd_policy::SYNC_TOKEN_NO_CALLBACK ? (void *)cb : (void *)hctx,
                     hResource.pDrvPrivate, (void *)hSyncToken, d3d10umd_policy::SyncTokenSkipReason(plan));
      }
      return;
   }

   D3DDDICB_SYNCTOKEN st;
   memset(&st, 0, sizeof(st));
   st.hSyncToken = hSyncToken;
   st.BroadcastContextCount = 1;
   st.BroadcastContextArray = &hctx;
   const HRESULT hr = cb(pDevice->hDevice, &st);
   if (FAILED(hr) || d3d10umd_log_slot(log_cnt)) {
      DebugPrintf("%s #%u: resource=%p token=%p context=%p -> %s hr=0x%08lx\n", name, *log_cnt,
                  hResource.pDrvPrivate, (void *)hSyncToken, (void *)hctx,
                  acquire ? "pfnAcquireResourceCb" : "pfnReleaseResourceCb", (unsigned long)hr);
   }
}

static void APIENTRY
AcquireResourceWddm2_1(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                       HANDLE hSyncToken)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   SyncTokenToRuntime(hDevice, hResource, hSyncToken, true, &log_cnt);
}

static void APIENTRY
ReleaseResourceWddm2_1(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                       HANDLE hSyncToken)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   SyncTokenToRuntime(hDevice, hResource, hSyncToken, false, &log_cnt);
}


/* ---- WDDM 2.2 的 4 个着色器缓存会话入口在 ShaderCache.cpp。 ---- */


/* ---- WDDM 2.6 的两个扫描输出入口：按资源布局回答扫描时序。 ---- */

/* 扫描输出变换要求显示硬件在扫描时做旋转 / 缩放一类的变换。本驱动的显示路径由
 * 内核按分配呈现，建资源时已按内核报告的窗口类别选好布局（线性或 AFBC），两种
 * 布局都能直接扫描，因此从不置 TRANSFORMATION_REQUIRED 与 TRANSFORMATION_DESIRED。
 * pfnQueryScanoutCaps 只回答扫描时序是否可预测：AFBC 的超级块由解码器提前取，
 * 置 UNPREDICTABLE_TIMING；线性不置位（ScanoutCaps.h 的判定次序）。
 * pfnPrepareScanoutTransformation 在本驱动不应被调到（不要求、不希望变换）；
 * 被调到时做恒等变换唯一要做的事：把设备上未提交的命令提交（不等 GPU），让
 * 翻页拿到的资源内容是最新的，再写一行原因。资源与呈现状态都不动。 */

/* 把 DDI 参数与资源收成纯函数的输入。资源句柄为空时其余字段留 0；有资源时
 * 取它的 DXGI 格式、pipe_resource 的 mip 数与层数、有没有 KMT 分配，以及 panfrost
 * 报的 DRM 修饰符（ResourceModifier.h；查不到时按线性）。 */
static d3d10umd_scanout_caps::Input
ScanoutCapsInputFor(struct Device *device, D3D10DDI_HRESOURCE hResource,
                    UINT Subresource,
                    D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId, UINT PlaneIdx)
{
   d3d10umd_scanout_caps::Input in = {};

   in.subresource = Subresource;
   in.vidpn_source = (unsigned)VidPnSourceId;
   in.plane = PlaneIdx;
   in.resource_handle = hResource.pDrvPrivate != NULL;
   if (!in.resource_handle)
      return in;

   Resource *resource = CastResource(hResource);
   struct pipe_resource *pres = resource->resource;

   /* 子资源的范围是 mip 数 × 层数。层数为 0 时按单层算，与纯函数的口径一致。 */
   in.mip_levels = pres ? (unsigned)pres->last_level + 1u : resource->MipLevels;
   in.array_size = pres && pres->array_size ? (unsigned)pres->array_size : 1u;
   in.has_allocation = resource->hAllocation != 0;
   in.format = (unsigned)resource->Format;
   in.modifier = ResourceModifierOf(device ? device->screen : NULL, pres);
   return in;
}

/* 每种回答第一次写全行（设备、资源、子资源、源号、平面、格式、修饰符、标志、
 * 原因），之后只计数，计数每 1024 次写一行汇总。计数器按回答分类各一个，竞争
 * 无害（最多多写或少写一行）。 */
static void
ScanoutCapsLog(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
               const d3d10umd_scanout_caps::Input &in,
               const d3d10umd_scanout_caps::Answer &answer)
{
   static unsigned counts[d3d10umd_scanout_caps::REASON_COUNT];
   const char *reason = d3d10umd_scanout_caps::ReasonName(answer.reason);
   const unsigned n = ++counts[answer.reason];

   if (n == 1) {
      DebugPrintf("QueryScanoutCaps #1: device=%p resource=%p subresource=%u "
                  "VidPnSourceId=%d plane=%u format=%u modifier=0x%llx flags=0x%x "
                  "reason=\"%s\"\n",
                  hDevice.pDrvPrivate, hResource.pDrvPrivate, in.subresource,
                  (int)in.vidpn_source, in.plane, in.format,
                  (unsigned long long)in.modifier, answer.flags, reason);
   } else if ((n & 1023u) == 0u) {
      DebugPrintf("QueryScanoutCaps #%u: same answer as the first line for reason "
                  "\"%s\" (flags=0x%x): device=%p resource=%p subresource=%u "
                  "VidPnSourceId=%d plane=%u\n",
                  n, reason, answer.flags, hDevice.pDrvPrivate,
                  hResource.pDrvPrivate, in.subresource, (int)in.vidpn_source,
                  in.plane);
   }
}

static void APIENTRY
QueryScanoutCapsWddm2_6(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT Subresource,
   D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId, UINT PlaneIdx,
   __out D3DWDDM2_6DDI_SCANOUT_FLAGS *pFlags)
{
   LOG_ENTRYPOINT_RATELIMITED();

   Device *device = CastDevice(hDevice);
   const d3d10umd_scanout_caps::Input in =
      ScanoutCapsInputFor(device, hResource, Subresource, VidPnSourceId, PlaneIdx);
   d3d10umd_scanout_caps::Answer answer = {};
   /* pFlags 为空时不写标志，纯函数回"pFlags is NULL" */
   const d3d10umd_scanout_caps::Answer logged =
      d3d10umd_scanout_caps::ScanoutCapsFor(in, pFlags ? &answer : NULL);

   if (pFlags)
      *pFlags = (D3DWDDM2_6DDI_SCANOUT_FLAGS)answer.flags;
   ScanoutCapsLog(hDevice, hResource, in, logged);
}

static void APIENTRY
PrepareScanoutTransformationWddm2_6(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT Subresource,
   D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId, UINT PlaneIdx,
   __in_opt D3D10_DDI_RECT *pSubRect)
{
   LOG_ENTRYPOINT();

   static unsigned counts[d3d10umd_scanout_caps::REASON_COUNT];

   Device *device = CastDevice(hDevice);
   const d3d10umd_scanout_caps::Input in =
      ScanoutCapsInputFor(device, hResource, Subresource, VidPnSourceId, PlaneIdx);
   d3d10umd_scanout_caps::Answer answer = {};
   /* 只取这份资源的分类；两个入口对同一份资源给出同一个分类 */
   const d3d10umd_scanout_caps::Answer logged =
      d3d10umd_scanout_caps::ScanoutCapsFor(in, &answer);
   const char *reason = d3d10umd_scanout_caps::ReasonName(logged.reason);
   const unsigned n = ++counts[logged.reason];
   char sub_rect[48];

   if (pSubRect)
      snprintf(sub_rect, sizeof sub_rect, "%d,%d,%d,%d", (int)pSubRect->left,
               (int)pSubRect->top, (int)pSubRect->right, (int)pSubRect->bottom);
   else
      snprintf(sub_rect, sizeof sub_rect, "whole");

   /* 提交未提交的渲染，不等 GPU；设备已判丢失时不再提交（同 _ResolveSharedResource） */
   if (device && !device->DeviceLost)
      device->pipe->flush(device->pipe, NULL, 0);

   if (n == 1) {
      DebugPrintf("PrepareScanoutTransformation: no transformation is reported for "
                  "this resource; submitted pending rendering only (device=%p "
                  "resource=%p subresource=%u VidPnSourceId=%d plane=%u "
                  "subRect=%s classification=\"%s\")\n",
                  hDevice.pDrvPrivate, hResource.pDrvPrivate, in.subresource,
                  (int)in.vidpn_source, in.plane, sub_rect, reason);
   } else if ((n & 1023u) == 0u) {
      DebugPrintf("PrepareScanoutTransformation #%u: same classification as the "
                  "first line \"%s\": device=%p resource=%p subresource=%u "
                  "VidPnSourceId=%d plane=%u\n",
                  n, reason, hDevice.pDrvPrivate, hResource.pDrvPrivate,
                  in.subresource, (int)in.vidpn_source, in.plane);
   }
}

/* 1.3 表的填表入口（Device.cpp 的 CreateDevice 在接口为 1.3 时调）。
 * 整张表先清零：FillDeviceFuncs11_1 按 11.0 / 11.1 表的大小清，盖不到
 * 1.3 表尾部的 9 个指针（x64 72 字节，x86 36 字节）。 */
void
FillDeviceFuncsWddm1_3(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   D3DWDDM1_3DDI_DEVICEFUNCS *funcs = pCreateData->pWDDM1_3DeviceFuncs;

   memset(funcs, 0, sizeof *funcs);
   FillDeviceFuncs11_1(pCreateData);

   /* 两个换签名的槽 */
   funcs->pfnRelocateDeviceFuncs = RelocateDeviceFuncsWddm1_3;
   funcs->pfnCheckMultisampleQualityLevels = CheckMultisampleQualityLevelsWddm1_3;

   /* WDDM 1.3 新增的 9 项（平铺资源 7 项已接上，两个标记入口不做事） */
   funcs->pfnUpdateTileMappings = UpdateTileMappingsWddm1_3;
   funcs->pfnCopyTileMappings = CopyTileMappingsWddm1_3;
   funcs->pfnCopyTiles = CopyTilesWddm1_3;
   funcs->pfnUpdateTiles = UpdateTilesWddm1_3;
   funcs->pfnTiledResourceBarrier = TiledResourceBarrierWddm1_3;
   funcs->pfnGetMipPacking = GetMipPackingWddm1_3;
   funcs->pfnResizeTilePool = ResizeTilePoolWddm1_3;
   funcs->pfnSetMarker = SetMarkerWddm1_3;
   funcs->pfnSetMarkerMode = SetMarkerModeWddm1_3;
}


/* 2.0 表沿用 1.3 的前缀；本阶段替换五组带平面或额外状态字段的签名，补
 * pfnFlush 与 4 个新槽，并把 DXGI 1.4 / 1.5 表的新项填上。 */
void
FillDeviceFuncsWddm2_0(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   D3DWDDM2_0DDI_DEVICEFUNCS *funcs = pCreateData->pWDDM2_0DeviceFuncs;

   memset(funcs, 0, sizeof *funcs);
   FillDeviceFuncsWddm1_3(pCreateData);

   /* 2.0 起的结构多 TextureLayout 字段 [SDK:
    * um/d3d10umddi.h 的 D3D11DDIARG_CREATERESOURCE 的 TextureLayout]，建资源
    * 换成本文件的入口读它。1.3 与 11.x 的表仍用
    * CreateResource11，不读这个字段。 */
   funcs->pfnCreateResource = CreateResource11Wddm2_0;

   funcs->pfnCalcPrivateShaderResourceViewSize =
      CalcPrivateShaderResourceViewSizeWddm2_0;
   funcs->pfnCreateShaderResourceView = CreateShaderResourceViewWddm2_0;
   funcs->pfnCalcPrivateRenderTargetViewSize =
      CalcPrivateRenderTargetViewSizeWddm2_0;
   funcs->pfnCreateRenderTargetView = CreateRenderTargetViewWddm2_0;
   funcs->pfnCalcPrivateUnorderedAccessViewSize =
      CalcPrivateUnorderedAccessViewSizeWddm2_0;
   funcs->pfnCreateUnorderedAccessView = CreateUnorderedAccessViewWddm2_0;
   funcs->pfnCalcPrivateRasterizerStateSize =
      CalcPrivateRasterizerStateSizeWddm2_0;
   funcs->pfnCreateRasterizerState = CreateRasterizerStateWddm2_0;
   funcs->pfnCalcPrivateQuerySize = CalcPrivateQuerySizeWddm2_0;
   funcs->pfnCreateQuery = CreateQueryWddm2_0;

   /* 不把旧签名留在 2.0 槽位；驱动不保存函数表地址。 */
   funcs->pfnFlush = FlushWddm2_0;
   funcs->pfnRelocateDeviceFuncs = RelocateDeviceFuncsWddm2_0;
   funcs->pfnSetHardwareProtection = SetHardwareProtectionWddm2_0;
   funcs->pfnGetResourceLayout = GetResourceLayoutWddm2_0;
   funcs->pfnRetrieveShaderComment = RetrieveShaderCommentWddm2_0;
   funcs->pfnSetHardwareProtectionState = SetHardwareProtectionStateWddm2_0;
}


/* 2.1 表沿用 2.0 的前缀；两个新槽是呈现批处理的同步令牌入口，重定位入口换
 * 成 2.1 表的指针。整张表先清零，再调 2.0 的填表入口（它按 2.0 表的大小清，
 * 盖不到 2.1 表尾部的 2 个指针）。 */
void
FillDeviceFuncsWddm2_1(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   D3DWDDM2_1DDI_DEVICEFUNCS *funcs = pCreateData->pWDDM2_1DeviceFuncs;

   memset(funcs, 0, sizeof *funcs);
   FillDeviceFuncsWddm2_0(pCreateData);

   funcs->pfnRelocateDeviceFuncs = RelocateDeviceFuncsWddm2_1;

   funcs->pfnAcquireResource = AcquireResourceWddm2_1;
   funcs->pfnReleaseResource = ReleaseResourceWddm2_1;
}


/* 2.2 表沿用 2.1 的前缀；4 个着色器缓存会话入口在 ShaderCache.cpp，重定位
 * 入口换成 2.2 表的指针。 */
void
FillDeviceFuncsWddm2_2(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   D3DWDDM2_2DDI_DEVICEFUNCS *funcs = pCreateData->pWDDM2_2DeviceFuncs;

   memset(funcs, 0, sizeof *funcs);
   FillDeviceFuncsWddm2_1(pCreateData);

   funcs->pfnRelocateDeviceFuncs = RelocateDeviceFuncsWddm2_2;

   funcs->pfnCalcPrivateShaderCacheSessionSize =
      CalcPrivateShaderCacheSessionSizeWddm2_2;
   funcs->pfnCreateShaderCacheSession = CreateShaderCacheSessionWddm2_2;
   funcs->pfnDestroyShaderCacheSession = DestroyShaderCacheSessionWddm2_2;
   funcs->pfnSetShaderCacheSession = SetShaderCacheSessionWddm2_2;
}


/* 2.6 表沿用 2.2 的前缀；两个扫描输出入口按资源分类回答（查询报可行标志、
 * 变换只提交未提交的渲染），重定位入口换成 2.6 表的指针。 */
void
FillDeviceFuncsWddm2_6(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   D3DWDDM2_6DDI_DEVICEFUNCS *funcs = pCreateData->pWDDM2_6DeviceFuncs;

   memset(funcs, 0, sizeof *funcs);
   FillDeviceFuncsWddm2_2(pCreateData);

   funcs->pfnRelocateDeviceFuncs = RelocateDeviceFuncsWddm2_6;

   funcs->pfnQueryScanoutCaps = QueryScanoutCapsWddm2_6;
   funcs->pfnPrepareScanoutTransformation = PrepareScanoutTransformationWddm2_6;
}
