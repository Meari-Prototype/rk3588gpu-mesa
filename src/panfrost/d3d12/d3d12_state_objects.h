/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 三种状态对象（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/state-objects/）。
 *
 * 混合、深度模板、光栅化三组各有三个设备核心表项：
 *   pfnCalcPrivateBlendStateSize、pfnCreateBlendState、pfnDestroyBlendState；
 *   pfnCalcPrivateDepthStencilStateSize、pfnCreateDepthStencilState、
 *   pfnDestroyDepthStencilState；
 *   pfnCalcPrivateRasterizerStateSize、pfnCreateRasterizerState、
 *   pfnDestroyRasterizerState。
 * 参数结构的版本取自 DDI 的设备核心表 0109：混合是 D3D12DDI_BLEND_DESC_0010，
 * 深度模板是 D3D12DDI_DEPTH_STENCIL_DESC_0095，光栅化是
 * D3D12DDI_RASTERIZER_DESC_0102。光栅化描述用 LineRasterizationMode，没有
 * D3D12DDI_RASTERIZER_DESC 里旧的 MultisampleEnable 与 AntialiasedLineEnable
 * 两位。
 *
 * 三种对象的做法相同：各自把整份描述复制进运行时给的私有内存，对象头存一份
 * 描述副本与建成标记，不翻译、不校验、不建后端对象。私有内存的字节数只取决于
 * 对象类型，pfnCalcPrivate*Size 与创建入口用同一个取值。创建入口只在私有内存或
 * 描述为空时经 pfnSetErrorCb 报告 E_INVALIDARG。字段的取值规则在三个翻译模块
 * 里，描述里的 LibraryReference.hLibrary 由图形管线状态按库条目处理：非空时不
 * 拒绝，取不到或键不同时写原因后照普通建管线编译（开发板实测运行时对建状态对象
 * 时报告的错误移除设备）。
 *
 * 对象不引用运行时的描述缓冲：描述副本在对象里，创建返回之后运行时可以改写
 * 或释放原缓冲。翻译成 Vulkan 状态的模块（混合、深度模板、光栅化各一对源
 * 文件）与图形管线状态按下面的查询函数取描述副本，不读运行时缓冲。
 *
 * 文档：D12-PSO-STOBJ
 */

#ifndef D3D12_STATE_OBJECTS_H
#define D3D12_STATE_OBJECTS_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 设备对象指针只记不读取，本头不引 d3d12_device.h。 */
struct d3d12_device;

/* 把建对象的错误交给运行时：经设备的 pfnSetErrorCb 报告 hr。核心层回调不在时
 * 只写一行（member、设备与错误码）：建对象的入口没有返回值，日志是唯一的记录。
 * 三种状态对象与输入布局（d3d12_element_layout.c）共用。dev 不得为空。 */
void
d3d12_state_object_report_error(struct d3d12_device *dev, const char *member,
                                HRESULT hr);

/* 三种对象都不透明：前端只持有私有内存里的指针，字段经查询函数取用。字段的
 * 次序都一样：建成标记与设备对象指针之后紧跟整份描述副本。 */
struct d3d12_blend_state;
struct d3d12_depth_stencil_state;
struct d3d12_rasterizer_state;

/* 混合状态对象的私有内存字节数：对象头（建成标记、设备指针）加整份
 * D3D12DDI_BLEND_DESC_0010，与描述的内容无关。 */
SIZE_T
d3d12_blend_state_private_size(const D3D12DDI_BLEND_DESC_0010 *pDesc);

/* pfnCalcPrivateBlendStateSize 的实现：返回对象的字节数，不看描述的内容。 */
SIZE_T APIENTRY
d3d12_blend_state_calc_private_size(D3D12DDI_HDEVICE hDevice,
                                    const D3D12DDI_BLEND_DESC_0010 *pDesc);

/* pfnCreateBlendState 的实现。复制整份描述、写建成行、把设备的存活混合状态
 * 数加一。私有内存或描述为空时先写一行原因，再报告 E_INVALIDARG。 */
VOID APIENTRY
d3d12_blend_state_create(D3D12DDI_HDEVICE hDevice,
                         const D3D12DDI_BLEND_DESC_0010 *pDesc,
                         D3D12DDI_HBLENDSTATE hState);

/* pfnDestroyBlendState 的实现。对象头里有建成标记时把计数减一；没有标记时只
 * 写一行原因，不改计数。 */
VOID APIENTRY
d3d12_blend_state_destroy(D3D12DDI_HDEVICE hDevice,
                          D3D12DDI_HBLENDSTATE hState);

/* 取混合状态的描述副本。对象为空或没有建成标记时返回假，out 不动。 */
bool
d3d12_blend_state_get_desc(const struct d3d12_blend_state *state,
                           D3D12DDI_BLEND_DESC_0010 *out);

/* 深度模板状态对象：私有大小、建立、销毁与描述查询，口径同混合状态。参数结构
 * 是 D3D12DDI_DEPTH_STENCIL_DESC_0095。设备记存活深度模板状态数。 */
SIZE_T
d3d12_depth_stencil_state_private_size(
   const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pDesc);

SIZE_T APIENTRY
d3d12_depth_stencil_state_calc_private_size(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pDesc);

VOID APIENTRY
d3d12_depth_stencil_state_create(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_DEPTH_STENCIL_DESC_0095 *pDesc,
   D3D12DDI_HDEPTHSTENCILSTATE hState);

VOID APIENTRY
d3d12_depth_stencil_state_destroy(D3D12DDI_HDEVICE hDevice,
                                  D3D12DDI_HDEPTHSTENCILSTATE hState);

bool
d3d12_depth_stencil_state_get_desc(const struct d3d12_depth_stencil_state *state,
                                   D3D12DDI_DEPTH_STENCIL_DESC_0095 *out);

/* 光栅化状态对象：私有大小、建立、销毁与描述查询，口径同混合状态。参数结构
 * 是 D3D12DDI_RASTERIZER_DESC_0102。设备记存活光栅化状态数。 */
SIZE_T
d3d12_rasterizer_state_private_size(
   const D3D12DDI_RASTERIZER_DESC_0102 *pDesc);

SIZE_T APIENTRY
d3d12_rasterizer_state_calc_private_size(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_RASTERIZER_DESC_0102 *pDesc);

VOID APIENTRY
d3d12_rasterizer_state_create(D3D12DDI_HDEVICE hDevice,
                              const D3D12DDI_RASTERIZER_DESC_0102 *pDesc,
                              D3D12DDI_HRASTERIZERSTATE hState);

VOID APIENTRY
d3d12_rasterizer_state_destroy(D3D12DDI_HDEVICE hDevice,
                               D3D12DDI_HRASTERIZERSTATE hState);

bool
d3d12_rasterizer_state_get_desc(const struct d3d12_rasterizer_state *state,
                                D3D12DDI_RASTERIZER_DESC_0102 *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_STATE_OBJECTS_H */
