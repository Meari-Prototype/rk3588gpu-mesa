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
 * DxgiFns.h --
 *    DXGI related functions
 */

#ifndef WRAP_DXGI_H
#define WRAP_DXGI_H

#include "DriverIncludes.h"
#include "UmdPolicy.h"

HRESULT APIENTRY _Present( DXGI_DDI_ARG_PRESENT * );
HRESULT APIENTRY _GetGammaCaps( DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS * );
HRESULT APIENTRY _SetDisplayMode( DXGI_DDI_ARG_SETDISPLAYMODE * );
HRESULT APIENTRY _SetResourcePriority( DXGI_DDI_ARG_SETRESOURCEPRIORITY * );
HRESULT APIENTRY _QueryResourceResidency( DXGI_DDI_ARG_QUERYRESOURCERESIDENCY * );
HRESULT APIENTRY _RotateResourceIdentities( DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES * );
HRESULT APIENTRY _Blt( DXGI_DDI_ARG_BLT * );
HRESULT APIENTRY _ResolveSharedResource( DXGI_DDI_ARG_RESOLVESHAREDRESOURCE * );

/* DXGI 1.2 / 1.3 表新增的入口（按 IS_DXGI1_2/1_3_BASE_FUNCTIONS
 * 填，Device.cpp）。BLT1 起的类型在 dxgiddi.h 里由 WIN8 守卫包裹——11.1 设备表
 * 也在同一守卫下，本前端编 11.1 表即有这些类型。
 * _OfferResources / _ReclaimResources 调 panfrost 的资源级入口，
 * 公共逻辑在 DxgiOffer.h。1.5 表的 pfnOfferResources1 / pfnReclaimResources1
 * 在 DxgiFns.cpp 里接到同一套资源级入口（让出槽在 2.x 上由 1.2 的同名入口承担：
 * 两个参数结构的公共前缀相同，见 DxgiFns.cpp 的填表注释）。 */
HRESULT APIENTRY _Blt1( DXGI_DDI_ARG_BLT1 * );
HRESULT APIENTRY _OfferResources( DXGI_DDI_ARG_OFFERRESOURCES * );
HRESULT APIENTRY _ReclaimResources( DXGI_DDI_ARG_RECLAIMRESOURCES * );
HRESULT APIENTRY _GetMultiplaneOverlayCaps( DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS * );
HRESULT APIENTRY _GetMultiplaneOverlayGroupCaps( DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS * );
HRESULT APIENTRY _CheckMultiplaneOverlaySupport( DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT * );
HRESULT APIENTRY _PresentMultiplaneOverlay( DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY * );
HRESULT APIENTRY _Present1( DXGI_DDI_ARG_PRESENT1 * );
HRESULT APIENTRY _CheckPresentDurationSupport( DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT * );
/* 1.2 的 pfnGetMultiplaneOverlayFilterRange 与 1.3 的 pfnReserved1/2 是 void*
 * 占位槽，没有文档（virtio-win-mesa 同样返回 E_NOTIMPL） */
HRESULT APIENTRY _DxgiReserved( void * );

/* DXGI 1.4 / 1.5 表新增的入口（1.4 起于 WDDM 2.0 接口，1.5 起于 2.1）。 */
HRESULT APIENTRY _TrimResidencySet( DXGI_DDI_ARG_TRIMRESIDENCYSET * );
HRESULT APIENTRY _CheckMultiplaneOverlayColorSpaceSupport(
   DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT * );
HRESULT APIENTRY _PresentMultiplaneOverlay1( DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 * );
HRESULT APIENTRY _ReclaimResources1( DXGI_DDI_ARG_RECLAIMRESOURCES1 * );
HRESULT APIENTRY _OfferResources1( DXGI_DDI_ARG_OFFERRESOURCES1 * );

/* 按运行时给的表版本整张填 DXGI 基础函数表（1.0～1.6.1），CreateDevice 在设备表
 * 之后调一次；返回判出的表版本（UmdPolicy.h 的 DxgiTableFor）。 */
d3d10umd_policy::DxgiTableVersion FillDxgiBaseFunctions( D3D10DDIARG_CREATEDEVICE * );

#endif
