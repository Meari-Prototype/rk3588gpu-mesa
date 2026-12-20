/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备核心表按构建号换版的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/loading/versions/）。
 *
 * 填表入口先在局部变量上按基表（0109 版）填桩、调用十一个区，再按建设备时记下
 * 的档写进运行时给的表。0110 档的新版表就是基表，整表复制；0111 及以后各档的
 * 表结构不同，由本模块把基表写成新的结构：同型项逐项赋值、换型项装本档的入口、
 * 新增项装新函数。加档时在这里加一个函数声明与一个实现。
 *
 * 本驱动对每个换型项只做参数换算：新版参数结构到旧版最后一个字段为止是前
 * 缀（编译期用 offsetof 逐字段核对），复制进旧版结构后转调基表同一槽位的现有
 * 函数。新版多出的字段不交给现有函数，取值不是"未指定"时按原因拒绝。
 *
 * 文档：D12-LOAD-VER
 */

#ifndef D3D12_DDI_CORE_VER_H
#define D3D12_DDI_CORE_VER_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 0111 档：把按基表填好的核心表写成运行时给的 0111 版表。
 *
 * base 是本次按基表（D3D12DDI_DEVICE_FUNCS_CORE_0109）填好桩与十一个区的局部
 * 表；target 是运行时给的表，调用方已按表大小清零（本函数只写项，不再清零）。
 *
 * 0111 版相对基表有三项换型与一项新增：第 59 项 pfnCalcPrivateHeapAndResourceSizes、
 * 第 60 项 pfnCreateHeapAndResource 与第 75 项 pfnCheckResourceAllocationInfo 收
 * D3D12DDIARG_CREATERESOURCE_0111，第 124 项是新增的 pfnGetTextureLayouts。三类
 * 名单由 gen_ddi_members.py 生成（d3d12_ddi_members.h 的
 * D3D12_DDI_DEVICE_CORE_0111_SAME、_CHANGED、_NEW），名单里有而入口没写时编译
 * 失败。
 *
 * 三个换型入口在调用时要用基表同一槽位的函数指针。区函数装的那两个建资源入口
 * 在 d3d12_memory_area.c 里是 static，按名调用不到，因此本函数每次调用都把基表
 * 的三个槽位记进本模块的文件内静态变量（每次写同一组值）；运行时拿到表之前不会
 * 调用这些入口。指针为空（未填表就被调用）时，入口按现有入口对空描述的口径拒绝
 * 并写一行原因。
 */
void
d3d12_ddi_core_ver_fill_0111(D3D12DDI_DEVICE_FUNCS_CORE_0111 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base);

/* 0111 档的四个表项。换型入口在调基表同一槽位的函数之前先查指针是否已由
 * d3d12_ddi_core_ver_fill_0111 写入；未写入时按现有入口对空描述的口径拒绝并写
 * 一行原因。单测直接调用这四个入口（声明在这里是为了让用例拿到函数地址）。 */
D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY
d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession);
HRESULT APIENTRY
d3d12_ddi_0111_pfnCreateHeapAndResource(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   D3D12DDI_HHEAP hHeap,
   D3D12DDI_HRTRESOURCE hRTHeap,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   const D3D12DDI_CLEAR_VALUES *pClearValues,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession,
   D3D12DDI_HRESOURCE hResource);

VOID APIENTRY
d3d12_ddi_0111_pfnCheckResourceAllocationInfo(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags,
   UINT32 alignmentRestriction,
   UINT visibleNodeMask,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

VOID APIENTRY
d3d12_ddi_0111_pfnGetTextureLayouts(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   D3D12DDI_BARRIER_ACCESS allowedAccess,
   D3D12DDI_BARRIER_ACCESS optimizedAccess,
   UINT *pNumGuids,
   GUID *pGuids);

/* 0112 档：把按基表填好的核心表写成运行时给的 0112 版表。
 *
 * 0112 版相对基表有五项换型与一项新增：第 39 项 pfnCalcPrivateFenceSize 与第 40
 * 项 pfnCreateFence 收 D3D12DDIARG_CREATE_FENCE_0112；第 59、60、75 项的三个建
 * 资源入口与第 124 项 pfnGetTextureLayouts 的原型与 0111 版相同，装 0111 档写的
 * 入口。三类名单由 gen_ddi_members.py 生成（D3D12_DDI_DEVICE_CORE_0112_SAME、
 * _CHANGED、_NEW），名单的项数必须覆盖整张表。
 *
 * 两个栅栏入口只收监视栅栏：FenceType 为 D3D12DDI_FENCE_TYPE_MONITORED 时把
 * 联合体里的 D3D12DDI_FENCE 交给现有的建栅栏与私有大小函数；NATIVE、
 * OPENED_NATIVE 与表外取值按取值各写一行原因，建立返回 E_INVALIDARG、私有大小回
 * 监视栅栏的大小。
 */
void
d3d12_ddi_core_ver_fill_0112(D3D12DDI_DEVICE_FUNCS_CORE_0112 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base);

/* 0112 档的两个栅栏表项。0116 版的同型入口一并给出，0116、0117 与 0118 三档
 * 的装表都调 d3d12_ddi_core_ver_fill_0116。单测直接调用这四个入口（声明在这里
 * 是为了让用例拿到函数地址）。 */
SIZE_T APIENTRY
d3d12_ddi_0112_pfnCalcPrivateFenceSize(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_FENCE_0112 *pArgs);

HRESULT APIENTRY
d3d12_ddi_0112_pfnCreateFence(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HFENCE hFence,
                              D3D12DDI_HRTFENCE hRTFence,
                              const D3D12DDIARG_CREATE_FENCE_0112 *pArgs);

SIZE_T APIENTRY
d3d12_ddi_0116_pfnCalcPrivateFenceSize(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_FENCE_0116 *pArgs);

HRESULT APIENTRY
d3d12_ddi_0116_pfnCreateFence(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HFENCE hFence,
                              D3D12DDI_HRTFENCE hRTFence,
                              const D3D12DDIARG_CREATE_FENCE_0116 *pArgs);

/* 0113 档：把按基表填好的核心表写成运行时给的 0113 版表。
 *
 * 0113 版相对基表有五项换型与四项新增：第 39、40 项的两个建栅栏入口与 0112 版
 * 同型（收 D3D12DDIARG_CREATE_FENCE_0112），第 59、60、75 项与第 124 项的原型与
 * 0111 版相同；第 125～127 项是新增的应用特定驱动状态三项。三类名单由
 * gen_ddi_members.py 生成（D3D12_DDI_DEVICE_CORE_0113_SAME、_CHANGED、_NEW），
 * 名单的项数必须覆盖整张表。
 *
 * 能力 1094 报 Supported=TRUE；取大小返回 D3D12_APP_STATE_BLOB_SIZE（48 字节），
 * 取状态把 d3d12_app_state.h 的固定数据块写入并返回 S_OK，查状态返回建设备时定下的 app_state_status。
 */
void
d3d12_ddi_core_ver_fill_0113(D3D12DDI_DEVICE_FUNCS_CORE_0113 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base);

/* 0113 档的三个表项。单测直接调用它们（声明在这里是为了让用例拿到函数地址）。 */
UINT APIENTRY
d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize(
   D3D12DDI_HDEVICE hDevice);

HRESULT APIENTRY
d3d12_ddi_0113_pfnGetApplicationSpecificDriverState(
   D3D12DDI_HDEVICE hDevice,
   void *pApplicationSpecificDriverBlob,
   UINT ApplicationSpecificDriverBlobSizeInBytes);

D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS APIENTRY
d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus(
   D3D12DDI_HDEVICE hDevice);

/* 0116 档：把按基表填好的核心表写成运行时给的 0116 版表。
 *
 * 0116 版与 0113 版同大小（128 项）而第 39、40 项的原型不同：两个建栅栏入口收
 * D3D12DDIARG_CREATE_FENCE_0116，装 0116 档写好的入口；第 59、60、75 项与第
 * 124～127 项的原型与 0113 版相同，装前面各档写好的入口。三类名单由
 * gen_ddi_members.py 生成（D3D12_DDI_DEVICE_CORE_0116_SAME、_CHANGED、_NEW），
 * 名单的项数必须覆盖整张表。0117 与 0118 档的核心表与 0116 档相同，装表也用它。
 */
void
d3d12_ddi_core_ver_fill_0116(D3D12DDI_DEVICE_FUNCS_CORE_0116 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DDI_CORE_VER_H */
