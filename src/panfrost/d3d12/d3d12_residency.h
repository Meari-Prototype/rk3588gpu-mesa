/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 应用级驻留、逐出、让出与收回的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/memory/residency/ 与 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/）。
 *
 * 本文件声明 pfnMakeResident、pfnEvict、pfnOfferResources 与 pfnReclaimResources
 * 四个设备核心表项。四个入口按同一个次序做：核对参数 → 按对象类型表把运行时给的
 * 对象句柄一遍换算成核心层分配句柄并去重 → 换算出的分配数为 0 时按"没有对象"
 * 返回（不调回调，不依赖回调与后端是否存在）→ 直调运行时的核心层回调：驻留走
 * pfnMakeResidentCb，逐出走 pfnEvictCb，让出走 pfnOfferAllocationsCb，收回走
 * pfnReclaimAllocations2Cb（DXGI 表的同步收回走内核回调表的
 * pfnReclaimAllocationsCb，见 d3d12_residency_reclaim_sync）。分页队列用运行时给的第一项 pRTPagingQueue[0]；
 * D3DDDI_MAKERESIDENT.hPagingQueue 填 0，分页栅栏值按 WaitMask 交还运行时，驱动
 * 不另等。
 *
 * 设备核心表没有驻留优先级项（0109 版 D3D12DDI_DEVICE_FUNCS_CORE_0109 没有
 * pfnSetResidencyPriority），因此驻留回调不带优先级列表，PriorityList 填 NULL。
 *
 * 只收 NumAdapters 为 1：本驱动只有一个节点，多适配器的请求没有意义。对象类型：
 * 堆（D3D12DDI_HT_HEAP）取自身的分配；缓冲与纹理资源（D3D12DDI_HT_0012_RESOURCE）
 * 取所在堆的分配；描述符堆（D3D12DDI_HT_DESCRIPTOR_HEAP）在驻留与逐出时取内嵌堆
 * 的分配、没有内嵌堆时跳过，在让出与收回时一律不交出；栅栏、查询堆、命令分配器
 * （含 0040 版起的命令池）、管线状态与命令签名背后没有可交给核心层的分配，四个
 * 入口都跳过。收回时跳过的对象丢弃结果写 FALSE。命令队列、命令列表与其余类型、
 * 空句柄、没建出的对象写原因并返回 E_INVALIDARG。
 *
 * 文档：D12-MEM-RES、D12-MEM-OFFER
 */

#ifndef D3D12_RESIDENCY_H
#define D3D12_RESIDENCY_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnMakeResident。返回运行时的回调返回值：S_OK 时 *pPagingFenceValue 是分页
 * 栅栏值、WaitMask 为 0；E_PENDING 时两者照收、WaitMask 为 1；其余失败不改这两个
 * 输出。换算出的分配数为 0（NumObjects 为 0，或全是跳过的对象）时不调回调，
 * *pPagingFenceValue 写成 0、WaitMask 写成 0。
 *
 * 参数不合格时写原因并返回 E_INVALIDARG：hDevice 为空、pDesc 为空、NumAdapters
 * 不是 1、pRTPagingQueue 为空、pPagingFenceValue 为空、NumObjects 非 0 而
 * pObjects 为空、对象句柄为空、对象类型在表外、对象没有建出。分配数非 0 而核心层
 * 回调表没有 pfnMakeResidentCb 时返回 E_FAIL；换算用的数组分配失败时回
 * E_OUTOFMEMORY。 */
HRESULT APIENTRY
d3d12_residency_make_resident(D3D12DDI_HDEVICE hDevice,
                              D3D12DDIARG_MAKERESIDENT_0001 *pDesc);

/* pfnEvict。逐出的对象换算与去重同 pfnMakeResident，Flags 原样交给
 * D3DDDICB_EVICT；没有分页队列，收回的栅栏值不属于本入口。返回运行时的回调
 * 返回值。换算出的分配数为 0 时不调回调、返回 S_OK。
 *
 * 参数不合格时的拒绝与返回 E_INVALIDARG 的条件同 pfnMakeResident（不查分页队列与
 * 分页栅栏值）；分配数非 0 而 pfnEvictCb 为空时返回 E_FAIL。 */
HRESULT APIENTRY
d3d12_residency_evict(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_EVICT *pDesc);

/* pfnOfferResources。让出只收 Priority 1～4（`D3DDDI_OFFER_PRIORITY_LOW` 到
 * `_AUTO`）：`NONE`（0）表示不让出，与越界值一样写原因并返回 E_INVALIDARG。对象换算
 * 与去重同 pfnMakeResident，但描述符堆一律不交出：着色器可见堆一直映射着，按有
 * 映射的堆拒绝会让整批失败，而不让出是合法结果。每台设备第一次跳过写一行
 * "descriptor heap <地址> is not offered (it stays mapped for descriptor writes)"，
 * 其后只计数。其余对象背后的堆的映射计数不为 0 时拒绝（kmod 让出时丢掉整块 BO
 * 的 CPU 映射，应用手里的指针会失效）。
 *
 * 通过之后先把 BO 记为已让出，再直调核心层 `pfnOfferAllocationsCb`
 * （`D3D12DDICB_OFFERALLOCATIONS` 的分配数组与 Priority）。核心层回调失败时把这次
 * 刚让出的 BO 恢复为未让出，返返回它的 HRESULT。换算出的分配数为 0 时不调回调、回
 * S_OK。分配数非 0 而核心层回调表没有 pfnOfferAllocationsCb 或后端没有让出入口时
 * 返回 E_FAIL。 */
HRESULT APIENTRY
d3d12_residency_offer(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_OFFERRESOURCES *pDesc);

/* 同 pfnOfferResources，原因行署名 entry（DXGI 表的让出入口经这里转交，日志写
 * 它自己的入口名）。entry 只用于日志与"同一原因只写第一次"的分组。 */
HRESULT
d3d12_residency_offer_as(const char *entry, D3D12DDI_HDEVICE hDevice,
                         const D3D12DDIARG_OFFERRESOURCES *pDesc);

/* pfnReclaimResources。NumAdapters 只收 1，pRTPagingQueue 与 pPagingFenceValue
 * 非空，NumObjects 非 0 时 pDiscarded 非空。收回的对象换算与去重同
 * pfnOfferResources，描述符堆同样不交出。记下每个对象落在去重后的第几项，回调
 * 结果逐对象回填到 pDiscarded；跳过的对象写 FALSE。直调核心层
 * `pfnReclaimAllocations2Cb`（第二参 pRTPagingQueue[0]）：
 * S_OK 时 *pPagingFenceValue 是回调写出的值、WaitMask 为 0；E_PENDING 时两者照收、
 * WaitMask 为 1；两者都逐个清堆的已让出位，某个堆清不掉时其余的仍然清，最后回
 * E_FAIL 并写出失败的个数与第一个失败的堆（输出已经写出）。其余失败不改输出、
 * 不清已让出位，返回回调的 HRESULT。换算出的分配数为 0 时不调回调，
 * *pPagingFenceValue 写 0、WaitMask 写 0、丢弃结果都写 FALSE。分配数非 0 而核心层
 * 回调表没有 pfnReclaimAllocations2Cb 或后端没有收回入口时返回 E_FAIL。 */
HRESULT APIENTRY
d3d12_residency_reclaim(D3D12DDI_HDEVICE hDevice,
                        D3D12DDIARG_RECLAIMRESOURCES_0001 *pDesc);

/* 没有分页队列的同步收回，供 DXGI 表的两个收回入口：DXGI 的收回参数里没有分页
 * 队列与分页栅栏值，调用方拿不到栅栏值也就无从等待，因此经内核回调表的
 * pfnReclaimAllocationsCb（D3DDDICB_RECLAIMALLOCATIONS，同步返回）收回。对象
 * 换算、去重、拒绝、BO 与堆的已让出位与 pfnReclaimResources 同一份实现；原因行
 * 署名 entry。discarded 在 num_objects 非 0 时非空，逐对象写丢弃结果。回调回
 * 成功码时清已让出位并写结果；E_PENDING 与其余失败码一样不改输出、不清已让出
 * 位，原样返回。回调为空时返回 E_FAIL。 */
HRESULT
d3d12_residency_reclaim_sync(const char *entry, D3D12DDI_HDEVICE hDevice,
                             UINT num_objects,
                             const D3D12DDI_HANDLE_AND_TYPE *objects,
                             BOOL *discarded);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RESIDENCY_H */
