/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXGI 表项的对外接口（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/）。
 *
 * D3D12 的呈现与 Blt 经命令列表表的 pfnPresent 与 pfnBlt，DXGI 表只提供运行时
 * 在 D3D12 下还会问到的能力与资源管理项。本文件声明呈现区装上的十三项：伽马能力、
 * 自定义呈现时长的核对、驻留集修剪、显示模式、资源优先级、资源驻留、两个让出
 * 入口、两个收回入口与三个多平面叠加入口（能力查询、组能力、颜色空间核对）。前
 * 三项与颜色空间核对是纯回答，不改驱动状态；资源管理四项解引用设备对象：显示
 * 模式、优先级与驻留把资源所在的分配经内核回调表交给 dxgkrnl，让出与收回把资源
 * 数组换成各资源所在的堆后转交设备核心表的 pfnOfferResources 与
 * pfnReclaimResources。多平面叠加的能力查询按名字从 gdi32 取内核入口，把内核的
 * 平面数折成 DXGI 的答案。另有八个 D3D12 不经过的入口，写原因回"不支持"。
 *
 * 入口的入参是 DXGI 的句柄（DXGI_DDI_HDEVICE 与 DXGI_DDI_HRESOURCE），本驱动
 * 按 D3D12 设备与资源对象的指针解释（模块文档 design.md 的"句柄"）。纯回答的几项
 * 不解引用设备对象，只在关键行里写出句柄原值，上板按这些行核实运行时交来的句柄与
 * D3D12 的句柄相同；资源管理四项必须解引用，句柄为空时写原因返回 E_INVALIDARG。
 *
 * 取值与判定在纯函数头 d3d12_present_rules.h，本文件只做参数检查、调内核入口与
 * 日志。
 *
 * 文档：D12-PRES-DXGI
 */

#ifndef D3D12_DXGI_H
#define D3D12_DXGI_H

#include "d3d12_adapter.h"

/* 多平面能力的内核入口（D3DKMTGetMultiPlaneOverlayCaps 一族）与适配器的枚举。
 * 这几个类型由 d3dkmthk.h 给出，本头文件按名字取导出时只用到它们的原型。 */
#include <d3dkmthk.h>

#ifdef __cplusplus
extern "C" {
#endif

/* pfnGetGammaCaps：报 DXGI_1 斜坡的四个标量与 1025 个控制点位置。pArgs 或
 * pArgs->pGammaCapabilities 为空时写一行原因并返回 E_INVALIDARG，一项也不写。 */
HRESULT APIENTRY
d3d12_dxgi_get_gamma_caps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *pArgs);

/* pfnCheckPresentDurationSupport：自定义呈现时长的答案在 GPU 内核驱动，本驱动
 * 经 pan_wddm_present_duration_query 取回两个最接近的可达时长并转发；内核拿不到
 * 回答时两个时长写 0。pArgs 为空时写一行原因并返回 E_INVALIDARG。 */
HRESULT APIENTRY
d3d12_dxgi_check_present_duration_support(
   DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *pArgs);

/* pfnTrimResidencySet：收下并写一行取值。D3D12 的驻留由应用经 MakeResident 与
 * Evict 管理，驱动没有驻留集，因此不逐出任何分配。pArgs 为空时写一行原因并返回
 * E_INVALIDARG。 */
HRESULT APIENTRY
d3d12_dxgi_trim_residency_set(DXGI_DDI_ARG_TRIMRESIDENCYSET *pArgs);

/* pfnSetDisplayMode：把可显示资源的分配句柄填进 D3DDDICB_SETDISPLAYMODE，经
 * pfnSetDisplayModeCb 交给 dxgkrnl。资源须是可显示资源（交换链缓冲），子资源为
 * 0。资源为空或对象没有建出返回 E_INVALIDARG；不是可显示资源、所在堆没有分配句柄
 * 或子资源不为 0 返回 DXGI_DDI_ERR_UNSUPPORTED；运行时没有给回调时回
 * DXGI_DDI_ERR_UNSUPPORTED；回调失败时原样返返回它的 HRESULT。每一条拒绝写一行
 * 对象、字段与取值。 */
HRESULT APIENTRY
d3d12_dxgi_set_display_mode(DXGI_DDI_ARG_SETDISPLAYMODE *pArgs);

/* pfnSetResourcePriority：把资源所在堆的分配句柄与优先级填进
 * D3DDDICB_SETPRIORITY，经 pfnSetPriorityCb 交给 dxgkrnl。优先级原样交出、不改
 * 写。资源为空返回 E_INVALIDARG；所在堆没有分配句柄或运行时没有给回调时回
 * DXGI_DDI_ERR_UNSUPPORTED；回调失败时原样返返回它的 HRESULT。 */
HRESULT APIENTRY
d3d12_dxgi_set_resource_priority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *pArgs);

/* pfnQueryResourceResidency：逐个资源取其所在堆的分配句柄，经
 * pfnQueryResidencyCb 查询，把回答按 DXGI_DDI_RESIDENCY 写进 pStatus。出参每次
 * 先清零；Resources 为 0 时不调查询、返回 S_OK；pResources 或 pStatus 为空时回
 * E_INVALIDARG；没有分配的资源按"不在"回答并写一行原因；运行时没有给回调时回
 * DXGI_DDI_ERR_UNSUPPORTED；回调失败时原样返返回它的 HRESULT，其后的项保持 0。 */
HRESULT APIENTRY
d3d12_dxgi_query_resource_residency(
   DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *pArgs);

/* pfnOfferResources（1.4 表）与 pfnOfferResources1（1.6.1 表）：把资源数组照原样
 * 换成资源对象，转交设备核心表的让出实现（d3d12_residency_offer_as，原因行署名
 * DXGI 的入口名）。Priority 的范围、资源句柄为空、资源没有建出或没有分配由核心层
 * 的实现写原因返回 E_INVALIDARG；Resources 非 0 而 pResources 为空时在入口回
 * E_INVALIDARG；Resources 为 0 时不交核心层回调、返回 S_OK。pfnOfferResources1 另把
 * Flags 的 AllowDecommit 与保留位写进日志，flags 不改变做法。核心层与后端的失败码
 * 原样返回。 */
HRESULT APIENTRY
d3d12_dxgi_offer_resources(DXGI_DDI_ARG_OFFERRESOURCES *pArgs);

HRESULT APIENTRY
d3d12_dxgi_offer_resources1(DXGI_DDI_ARG_OFFERRESOURCES1 *pArgs);

/* pfnReclaimResources（两版表）与 pfnReclaimResources1（1.6.1 表）：同样把资源数组
 * 照原样换成资源对象，转交设备核心表一侧的同步收回（d3d12_residency_reclaim_sync，
 * 经内核回调表的 pfnReclaimAllocationsCb，没有分页队列与分页栅栏值）。结果数组按
 * 回调的回答逐对象写：1.4 表写 BOOL，1.6.1 表写 D3DDDI_RECLAIM_RESULT（OK 或
 * DISCARDED）。结果数组为空时照样收回、不写结果。拒绝与返回码同让出的两项。 */
HRESULT APIENTRY
d3d12_dxgi_reclaim_resources(DXGI_DDI_ARG_RECLAIMRESOURCES *pArgs);

HRESULT APIENTRY
d3d12_dxgi_reclaim_resources1(DXGI_DDI_ARG_RECLAIMRESOURCES1 *pArgs);

/* ---- 多平面能力 ---------------------------------------------------------- */

/* pfnGetMultiplaneOverlayCaps：在后端表 display_adapter 一项给出的显示适配器上
 * 问内核 D3DKMTGetMultiPlaneOverlayCaps，把 MaxPlanes 折成
 * min(MaxPlanes, MaxRGBPlanes)（上限 8），能力组报 1 组（pan_wddm_display.h 的
 * pan_wddm_mpo_caps_for）。pArgs 为空时写一行原因并返回 E_INVALIDARG。取不到内核
 * 回答的每一种情形（gdi32 缺导出、设备没有后端、找不到本驱动带显示源的适配器、
 * 源号越界、适配器打不开、内核查询失败）都报 0 个平面与 0 个能力组、返回 S_OK，
 * 并写一行原因、缺的导出名与 NTSTATUS。 */
HRESULT APIENTRY
d3d12_dxgi_get_multiplane_overlay_caps(
   DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *pArgs);

/* pfnGetMultiplaneOverlayGroupCaps：与能力查询同一次内核查询，组 0 是那一组 RGB
 * 平面：平面数与能力查询相同，两个倍率取内核原值，能力位按位换成
 * DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS 并加 RGB（pan_wddm_display.h 的
 * pan_wddm_mpo_group_caps_for），立体能力 0。组号不是 0、或能力查询会报 0 个能力
 * 组时五个出参写 0 并写一行原因。返回 S_OK；pArgs 为空时写一行原因并返回
 * E_INVALIDARG。 */
HRESULT APIENTRY
d3d12_dxgi_get_multiplane_overlay_group_caps(
   DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *pArgs);

/* pfnCheckMultiplaneOverlayColorSpaceSupport（1.4 表）：内核的叠加路径没有颜色
 * 空间查询，本驱动也没有颜色空间转换，Supported 恒写 FALSE 并写一行原因。
 * pArgs 为空时写一行原因并返回 E_INVALIDARG。 */
HRESULT APIENTRY
d3d12_dxgi_check_multiplane_overlay_color_space_support(
   DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT *pArgs);

/* 多平面能力查询用到的三个 gdi32 入口。驱动按名字取、不静态链接（模块文档
 * direct-flip/design.md 的"多平面能力"与"内核入口的取法"两节）：成员为空表示这台
 * 系统没有这个导出。要问的适配器不经这张表，由后端表的 display_adapter 一项给出。
 * 单测经下面的函数换成假实现，传 NULL 恢复按名字取；只在单测里调用。 */
struct d3d12_dxgi_mpo_kmt {
   PFND3DKMT_OPENADAPTERFROMLUID open_adapter;
   PFND3DKMT_CLOSEADAPTER close_adapter;
   PFND3DKMT_GETMULTIPLANEOVERLAYCAPS get_caps;
};

void
d3d12_dxgi_set_mpo_kmt_for_test(const struct d3d12_dxgi_mpo_kmt *kmt);

/* D3D12 不经过的八个入口：pfnPresent、pfnPresent1、pfnPresentMultiplaneOverlay、
 * pfnPresentMultiplaneOverlay1、pfnBlt、pfnBlt1、pfnResolveSharedResource 与
 * pfnRotateResourceIdentities。D3D12 的呈现与 Blt 经命令列表表的两项，DXGI 表的
 * 这些入口没有命令队列可以决定上下文；D3D12 的交换链只有翻页模型、按下标取缓冲，
 * 不轮换资源身份。每个入口写一次原因（入口名、hDevice 与去向）回
 * DXGI_DDI_ERR_UNSUPPORTED，上板以日志核实运行时不调用它们。
 *
 * pfnPresent1 与 pfnPresentMultiplaneOverlay1 在 1.6.1 表上收的结构带旋转提示
 * （槽 16、20），与 1.4 的不同，因此各写一个；槽 14 的 pfnPresentMultiplaneOverlay
 * 两版表收同一个结构，共用一个实现。 */
HRESULT APIENTRY
d3d12_dxgi_present(DXGI_DDI_ARG_PRESENT *pArgs);

HRESULT APIENTRY
d3d12_dxgi_present1(DXGI_DDI_ARG_PRESENT1 *pArgs);

HRESULT APIENTRY
d3d12_dxgi_present1_1_6_1(DXGI1_6_1_DDI_ARG_PRESENT *pArgs);

HRESULT APIENTRY
d3d12_dxgi_present_multiplane_overlay(
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *pArgs);

HRESULT APIENTRY
d3d12_dxgi_present_multiplane_overlay1(
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *pArgs);

HRESULT APIENTRY
d3d12_dxgi_present_multiplane_overlay1_1_6_1(
   DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY *pArgs);

HRESULT APIENTRY
d3d12_dxgi_blt(DXGI_DDI_ARG_BLT *pArgs);

HRESULT APIENTRY
d3d12_dxgi_blt1(DXGI_DDI_ARG_BLT1 *pArgs);

HRESULT APIENTRY
d3d12_dxgi_resolve_shared_resource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pArgs);

HRESULT APIENTRY
d3d12_dxgi_rotate_resource_identities(
   DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *pArgs);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DXGI_H */
