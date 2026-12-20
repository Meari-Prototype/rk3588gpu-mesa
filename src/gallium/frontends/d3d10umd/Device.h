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
 * Device.h --
 *    Functions that provide the 3D device functionality.
 */

#ifndef DEVICE_H
#define DEVICE_H

#include "DriverIncludes.h"

SIZE_T APIENTRY CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter,
                             __in const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pData);

HRESULT APIENTRY CreateDevice(D3D10DDI_HADAPTER hAdapter,
                     __in D3D10DDIARG_CREATEDEVICE *pCreateData);

/* D11-OPT：设备函数表的填表入口。
 * FillDeviceFuncs11_1 填 11.1 表的 155 项；FillDeviceFuncsWddm1_3 先调它填前部
 * 同名同序的 155 项，再换两个换签名的槽、补 9 个新槽（DeviceFuncsWddm.cpp）。
 * 两张表在 D3D10DDIARG_CREATEDEVICE 的同一个 union 里，调用方按
 * pCreateData->Interface 选一个。 */
void FillDeviceFuncs11_1(D3D10DDIARG_CREATEDEVICE *pCreateData);
void FillDeviceFuncsWddm1_3(D3D10DDIARG_CREATEDEVICE *pCreateData);

/* CheckMultisampleQualityLevels 的 10.x / 11.x 实现（Device.cpp）。1.3 表的新
 * 签名（多一个 Flags）由 DeviceFuncsWddm.cpp 的适配函数在 Flags 为 0 时转给
 * 它，不把旧签名强转进新槽。 */
void APIENTRY CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,
                                            DXGI_FORMAT Format,
                                            UINT SampleCount,
                                            __out UINT *pNumQualityLevels);

/* D3D11.3 的 CheckMultisampleQualityLevels1（1.3 表的新签名）带
 * TILED_RESOURCE 位时走这里：1 与 4 个采样下，能做平铺资源的格式返回 1 档
 * （标准样式），其余返回 0 并写原因。接口见规格 5.9.3.2 的
 * D3D11_CHECK_MULTISAMPLE_QUALITY_LEVELS_FLAGS。 */
void CheckTiledMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,
                                        DXGI_FORMAT Format, UINT SampleCount,
                                        __out UINT *pNumQualityLevels);

#endif   /* DEVICE_H */
