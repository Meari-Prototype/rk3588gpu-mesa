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
 * Shader.h --
 *    Functions that manipulate shader resources.
 */

#ifndef SHADER_H
#define SHADER_H

#include "DriverIncludes.h"

struct Device;
struct Shader;
struct Shader_tgsi_info;

/* 着色器对象的建入口共用的三步（实现与说明在 Shader.cpp）：
 *   - ShaderObjectInit：每个建入口在任何拒绝出口之前第一个调用，对象清成
 *     空着色器，输出映射表与计数器映射表填"未用"；
 *   - ShaderStoreTranslationInfo：翻译元数据（计数器映射表、rasterizer 采样
 *     数、输入控制点数、寄存器镜像）记到对象上；
 *   - ShaderCreateFailed：建失败的统一出口，日志写对象句柄、阶段、字节码
 *     哈希与原因，经 pfnSetErrorCb 返回 E_OUTOFMEMORY。reason 为 NULL 时按
 *     失败位置取翻译层或 tgsi_to_nir 记下的原因。
 * 计算着色器（Compute.cpp）与图形阶段共用这三步。 */
void
ShaderObjectInit(Shader *pShader, mesa_shader_stage stage);

void
ShaderStoreTranslationInfo(Shader *pShader, const struct Shader_tgsi_info *info);

void
ShaderCreateFailed(D3D10DDI_HDEVICE hDevice, Shader *pShader,
                   const char *stage, const UINT *pCode, const char *reason);

void *
CreateEmptyShader(Device *pDevice,
                  mesa_shader_stage processor);

void
DeleteEmptyShader(Device *pDevice,
                  mesa_shader_stage processor, void *handle);

/* 绘制前调（Draw.cpp ResolveState）。绑着 so_only GS 时按作为来源的那一级绑上"VS + 流输出"
 *（顶点槽）或"域 + 流输出"（几何槽，绑着域着色器时），解绑后换回普通 VS、几何槽留空；
 * 都没有时什么都不做。 */
void
ShaderResolveStreamOutVs(Device *pDevice);

/* 渲染目标采样数变了（SetRenderTargets）时更新 "rasterizer" 采样数
 * 常量缓冲，已接上的阶段重绑 */
void
RasterCbUpdate(Device *pDevice, unsigned samples);

SIZE_T APIENTRY
CalcPrivateShaderSize(D3D10DDI_HDEVICE hDevice,
                      __in_ecount (pShaderCode[1]) const UINT *pShaderCode,
                      __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);

void APIENTRY
DestroyShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);

/* 外壳与域着色器的建与私有区大小（11.0 新增段的三项，
 * 11.1 表里签名又变，按 11.1 槽的类型写，同一份实现服务 11.0 与 11.1 两个
 * 接口版本）。销毁不分阶段：运行时对两种着色器都调 DestroyShader。 */
SIZE_T APIENTRY
CalcPrivateTessellationShaderSize(
   D3D10DDI_HDEVICE hDevice,
   __in_ecount (pShaderCode[1]) const UINT *pShaderCode,
   __in const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *pSignatures);

void APIENTRY CreateHullShader(D3D10DDI_HDEVICE hDevice,
                     __in_ecount (pShaderCode[1]) const UINT *pShaderCode,
                     D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                     __in const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *pSignatures);

void APIENTRY CreateDomainShader(D3D10DDI_HDEVICE hDevice,
                       __in_ecount (pShaderCode[1]) const UINT *pShaderCode,
                       D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                       __in const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *pSignatures);

/* 外壳与域的绑定（11.0 新增段的八个槽；带类接口的两个
 * 入口声明在 Device.cpp）。SetConstantBuffers 两槽在 11.1 表
 * 里是 PFND3D11_1DDI_SETCONSTANTBUFFERS（多 pFirstConstant / pNumConstants），
 * 与 VS / PS / GS 的 *11_1 同一窗口规则；其余六槽的类型与 10.x 相同。11.1 起各档
 * 函数表都由 Device.cpp 的 FillDeviceFuncs11_1 填这几项。 */
void APIENTRY HsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);

void APIENTRY HsSetShaderResources(
   D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumViews,
   __in_ecount (NumViews) const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews);

void APIENTRY HsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                   UINT NumSamplers,
                   __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers);

void APIENTRY HsSetConstantBuffers(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                          UINT NumBuffers,
                          __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers,
                          __in_opt const UINT *pFirstConstant,
                          __in_opt const UINT *pNumConstants);

void APIENTRY DsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);

void APIENTRY DsSetShaderResources(
   D3D10DDI_HDEVICE hDevice, UINT StartSlot, UINT NumViews,
   __in_ecount (NumViews) const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews);

void APIENTRY DsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                   UINT NumSamplers,
                   __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers);

void APIENTRY DsSetConstantBuffers(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                          UINT NumBuffers,
                          __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers,
                          __in_opt const UINT *pFirstConstant,
                          __in_opt const UINT *pNumConstants);

SIZE_T APIENTRY
CalcPrivateSamplerSize(D3D10DDI_HDEVICE hDevice,
                       __in const D3D10_DDI_SAMPLER_DESC *pSamplerDesc);

void APIENTRY CreateSampler(D3D10DDI_HDEVICE hDevice,
                   __in const D3D10_DDI_SAMPLER_DESC *pSamplerDesc,
                   D3D10DDI_HSAMPLER hSampler, D3D10DDI_HRTSAMPLER hRTSampler);

void APIENTRY DestroySampler(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSAMPLER hSampler);

void APIENTRY CreateVertexShader(D3D10DDI_HDEVICE hDevice,
                        __in_ecount (pShaderCode[1]) const UINT *pCode,
                        D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                        __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);

void APIENTRY VsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);

void APIENTRY VsSetShaderResources(
   D3D10DDI_HDEVICE hDevice, UINT Offset, UINT NumViews,
   __in_ecount (NumViews) const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews);
void APIENTRY VsSetConstantBuffers(D3D10DDI_HDEVICE hDevice, UINT StartBuffer, UINT NumBuffers,
                          __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers);

void APIENTRY VsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT Offset, UINT NumSamplers,
                   __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers);

void APIENTRY CreateGeometryShader(D3D10DDI_HDEVICE hDevice,
                          __in_ecount (pShaderCode[1]) const UINT *pCode,
                          D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                          __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);

void APIENTRY GsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);

void APIENTRY GsSetShaderResources(
   D3D10DDI_HDEVICE hDevice, UINT Offset, UINT NumViews,
   __in_ecount (NumViews) const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews);

void APIENTRY GsSetConstantBuffers(D3D10DDI_HDEVICE hDevice, UINT StartBuffer, UINT NumBuffers,
                          __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers);

void APIENTRY GsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT Offset, UINT NumSamplers,
                   __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers);

SIZE_T APIENTRY CalcPrivateGeometryShaderWithStreamOutput(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreateGeometryShaderWithStreamOutput,
   __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);

void APIENTRY CreateGeometryShaderWithStreamOutput(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pCreateGeometryShaderWithStreamOutput,
   D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
   __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);

void APIENTRY SoSetTargets(D3D10DDI_HDEVICE hDevice, UINT SOTargets, UINT ClearTargets,
                  __in_ecount (SOTargets) const D3D10DDI_HRESOURCE *phResource,
                  __in_ecount (SOTargets) const UINT *pOffsets);

void APIENTRY CreatePixelShader(D3D10DDI_HDEVICE hDevice,
                       __in_ecount (pShaderCode[1]) const UINT *pCode,
                       D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader,
                       __in const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures);
void APIENTRY PsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);

void APIENTRY PsSetShaderResources(
   D3D10DDI_HDEVICE hDevice, UINT Offset, UINT NumViews,
   __in_ecount (NumViews) const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews);

void APIENTRY PsSetConstantBuffers(D3D10DDI_HDEVICE hDevice, UINT StartBuffer, UINT NumBuffers,
                          __in_ecount (NumBuffers) const D3D10DDI_HRESOURCE *phBuffers);

void APIENTRY PsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT Offset, UINT NumSamplers,
                   __in_ecount (NumSamplers) const D3D10DDI_HSAMPLER *phSamplers);

void APIENTRY ShaderResourceViewReadAfterWriteHazard(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,
   D3D10DDI_HRESOURCE hResource);

SIZE_T APIENTRY CalcPrivateShaderResourceViewSize(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreateShaderResourceView);

void APIENTRY CreateShaderResourceView(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10DDIARG_CREATESHADERRESOURCEVIEW *pCreateShaderResourceView,
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView);

SIZE_T APIENTRY CalcPrivateShaderResourceViewSize1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreateShaderResourceView);

void APIENTRY CreateShaderResourceView1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *pCreateShaderResourceView,
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView);

void APIENTRY DestroyShaderResourceView(D3D10DDI_HDEVICE hDevice,
                               D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView);

void APIENTRY GenMips(D3D10DDI_HDEVICE hDevice,
             D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView);

#endif   /* SHADER_H */
