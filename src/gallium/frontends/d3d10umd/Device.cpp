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
 * Device.cpp --
 *    Functions that provide the 3D device functionality.
 */


#include "Draw.h"
#include "CommandList.h"
#include "Device.h"
#include "DxgiFns.h"
#include "InputAssembly.h"
#include "OutputMerger.h"
#include "Query.h"
#include "Rasterizer.h"
#include "Resource.h"
#include "Shader.h"
#include "State.h"
#include "Format.h"
#include "FormatCaps.h"
#include "TileLayout.h"
#include "UavFormatCaps.h"

#include "Debug.h"

#include <stdarg.h>
#include "MpoPresent.h"
#include "UmdPolicy.h"
#include "Video.h"
#include "X3Smoke.h"
#include "FlLimitCheck.h"

#if defined(D3D10UMD_HAVE_PRESENT_KIT)
#include "PresentKit.h"
#include "PresentKitScreen.h"
#endif

#include "util/u_sampler.h"
#include "util/u_framebuffer.h"


/* 本 DLL 自己的 HMODULE：线程开关的 DLL 同目录关闭文件按它取路径（DxgiFns.cpp
 * 的多平面叠加开关同用法）。 */
extern "C" IMAGE_DOS_HEADER __ImageBase;

/* target 层按设备建屏与拆屏：C 接口，由 d3d10_gdi.c 分派；cookie 非空表示
 * panfrost 屏。open_disk_cache 见 d3d10_gdi.c，D3D10/11 传 false。 */
EXTERN_C struct pipe_screen *
d3d10_create_device_screen(void *h_rt_adapter, const void *p_adapter_callbacks,
                           void *h_rt_device, const void *p_kt_callbacks,
                           bool open_disk_cache, void **cookie);
EXTERN_C void
d3d10_destroy_device_screen(struct pipe_screen *screen, void *cookie);

/* 各开关的读取、预核与整套核对的进程缓存的声明在 X3Smoke.h。 */
void FillDeviceFuncsWddm2_0(D3D10DDIARG_CREATEDEVICE *pCreateData);
void FillDeviceFuncsWddm2_1(D3D10DDIARG_CREATEDEVICE *pCreateData);
void FillDeviceFuncsWddm2_2(D3D10DDIARG_CREATEDEVICE *pCreateData);
void FillDeviceFuncsWddm2_6(D3D10DDIARG_CREATEDEVICE *pCreateData);

/* D11-OPT：表分派用的接口值写死在
 * UmdPolicy.h，这里用真实 WDK 宏核对。1.3 一档的值是 0x000b0010；下一档
 * （2.0 起）是 0x000b0020（最终宏的值，构建号 9 由支持的版本表那一项给）。 */
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM1_3 ==
              D3DWDDM1_3_DDI_INTERFACE_VERSION,
              "WDDM 1.3 interface version drift");
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_0 ==
              D3DWDDM2_0_DDI_INTERFACE_VERSION,
              "WDDM 2.0 interface version drift");
static_assert(offsetof(D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS,
                       pfnCreateContextCb) ==
              sizeof(D3D11DDI_CORELAYER_DEVICECALLBACKS),
              "WDDM 2.0 core-layer callbacks extend the D3D11 prefix");
static_assert(offsetof(D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS,
                       pfnCreateContextVirtualCb) ==
              offsetof(D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS,
                       pfnCreateContextCb) +
                 sizeof(((D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS *)0)->pfnCreateContextCb),
              "WDDM 2.0 core-layer context callbacks are appended in order");

/* D11-OPT：2.2 / 2.6 的核心层回调结构在
 * 2.0 的前部之后追加着色器缓存与扫描输出查询的回调。本驱动用到偏移 0 的
 * pfnSetErrorCb，以及着色器缓存的取值、存值、AddRef、Release 四个回调（2.2 与
 * 2.6 的结构里同偏移同名），所以前缀同序可以逐字段引用。 */
static_assert(offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS, pfnSetErrorCb) == 0,
              "WDDM 2.2 core-layer callbacks start with the error callback");
#if D3D11DDI_MINOR_HEADER_VERSION >= 11
static_assert(offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheGetValueCb) ==
              sizeof(D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS),
              "WDDM 2.2 core-layer callbacks extend the 2.0 prefix");
static_assert(offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheStoreValueCb) ==
              offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheGetValueCb) +
                 sizeof(((D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS *)0)->pfnShaderCacheGetValueCb),
              "WDDM 2.2 shader cache callbacks are appended in order");
/* D11-OPT-CACHE：AddRef / Release 紧接 StoreValue（[SDK: um/d3d10umddi.h]），
 * 会话入口按这两个偏移取回调。 */
static_assert(offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheAddRefCb) ==
              offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheStoreValueCb) +
                 sizeof(((D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS *)0)->pfnShaderCacheStoreValueCb),
              "WDDM 2.2 shader cache AddRef callback follows StoreValue");
static_assert(offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheReleaseCb) ==
              offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS,
                       pfnShaderCacheAddRefCb) +
                 sizeof(((D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS *)0)->pfnShaderCacheAddRefCb),
              "WDDM 2.2 shader cache Release callback follows AddRef");
static_assert(sizeof(D3DWDDM2_2DDI_SHADERCACHE_HASH) == 16,
              "WDDM 2.2 shader cache hash is 16 bytes");
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 15
static_assert(offsetof(D3DWDDM2_6DDI_CORELAYER_DEVICECALLBACKS, pfnSetErrorCb) == 0,
              "WDDM 2.6 core-layer callbacks start with the error callback");
static_assert(offsetof(D3DWDDM2_6DDI_CORELAYER_DEVICECALLBACKS,
                       pfnQueryScanoutCapsCb) ==
              sizeof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS),
              "WDDM 2.6 core-layer callbacks extend the 2.2 prefix");
#endif

/* D11：UmdPolicy.h 的 Extract3DPipelineLevel 对齐 WDK 的
 * D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS（取等级的唯一入口是纯函数，
 * 单测第 29 节逐档核过；这里拿真实宏在代表性 Flags 上同判——判错 = 存进
 * 设备的等级与运行时选的不同，其余按等级分档的能力表跟着错）。
 * [SDK: um/d3d10umddi.h 的 D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS]
 * 0x1A = SINGLE_THREADED 一类无关位在场时
 * 照样取出 9_2，0x50 = 12_1 位 + 无关位。 */
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x00u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x00u),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x02u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x02u),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x04u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x04u),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x06u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x06u),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x08u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x08u),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x0Au) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x0Au),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x0Cu) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x0Cu),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x0Eu) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x0Eu),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x40u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x40u),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x1Au) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x1Au),
              "3D pipeline level drift");
static_assert(d3d10umd_policy::Extract3DPipelineLevel(0x50u) ==
              (unsigned)D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(0x50u),
              "3D pipeline level drift");

/* 11.0 签名变化的 7 个入口接进 FillDeviceFuncs11_1，实现在 Resource.cpp、
 * Shader.cpp 与 OutputMerger.cpp。声明放本文件，不改动 Resource.h / Shader.h /
 * OutputMerger.h（同 d3d10umd_d3d11_enabled 的做法）。签名逐项对照
 * d3d10umddi.h 的 PFND3D11DDI_*（SetRenderTargets、CalcPrivateResourceSize、
 * CreateResource、SRV 两项、DSV 两项）；11.1 表同槽同类型，编译器按成员类型
 * 逐项核对。 */
SIZE_T APIENTRY CalcPrivateResourceSize11(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATERESOURCE *pCreateResource);
void APIENTRY CreateResource11(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,
   D3D10DDI_HRESOURCE hResource,
   D3D10DDI_HRTRESOURCE hRTResource);
SIZE_T APIENTRY CalcPrivateShaderResourceViewSize11(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView);
void APIENTRY CreateShaderResourceView11(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATESHADERRESOURCEVIEW *pCreateSRView,
   D3D10DDI_HSHADERRESOURCEVIEW hShaderResourceView,
   D3D10DDI_HRTSHADERRESOURCEVIEW hRTShaderResourceView);
SIZE_T APIENTRY CalcPrivateDepthStencilViewSize11(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *pCreateDepthStencilView);
void APIENTRY CreateDepthStencilView11(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *pCreateDepthStencilView,
   D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView,
   D3D10DDI_HRTDEPTHSTENCILVIEW hRTDepthStencilView);
void APIENTRY SetRenderTargets11(
   D3D10DDI_HDEVICE hDevice,
   __in_ecount(NumRTVs)
      const D3D10DDI_HRENDERTARGETVIEW *phRenderTargetView,
   UINT NumRTVs,
   UINT ClearSlots,
   D3D10DDI_HDEPTHSTENCILVIEW hDepthStencilView,
   __in_ecount(NumUAVs)
      const D3D11DDI_HUNORDEREDACCESSVIEW *phUnorderedAccessView,
   __in_ecount(NumUAVs) const UINT *pUAVInitialCounts,
   UINT UAVStartSlot,
   UINT NumUAVs,
   UINT UAVRangeStart,
   UINT UAVRangeSize);

/* 11.1 变签名的 5 个入口（实现在 Shader.cpp、Resource.cpp）接进
 * FillDeviceFuncs11_1，声明放本文件（同上面 11.0 入口的做法）。签名逐项对照
 * d3d10umddi.h 的 PFND3D11_1DDI_*（SETCONSTANTBUFFERS、RESOURCECOPYREGION、
 * RESOURCEUPDATESUBRESOURCEUP），编译器按 11.1 表的成员类型逐项核。VS/PS/GS
 * 三个槽 [SDK: um/d3d10umddi.h]；拷贝入口转掉 CopyFlags，兼填
 * pfnResourceCopyRegion 与 pfnResourceConvertRegion（10.1 表的 Convert 槽填
 * ResourceCopyRegion）；上传入口转掉标志，兼填 pfnResourceUpdateSubresourceUP
 * 与 pfnDefaultConstantBufferUpdateSubresourceUP。HS/DS/CS 的三个常量缓冲槽是
 * 11.0 新增阶段，不在这一段。 */
void APIENTRY VsSetConstantBuffers11_1(
   D3D10DDI_HDEVICE hDevice,
   UINT StartSlot,
   UINT NumBuffers,
   __in_ecount(NumBuffers) const D3D10DDI_HRESOURCE *phBuffers,
   __in_opt const UINT *pFirstConstant,
   __in_opt const UINT *pNumConstants);
void APIENTRY PsSetConstantBuffers11_1(
   D3D10DDI_HDEVICE hDevice,
   UINT StartSlot,
   UINT NumBuffers,
   __in_ecount(NumBuffers) const D3D10DDI_HRESOURCE *phBuffers,
   __in_opt const UINT *pFirstConstant,
   __in_opt const UINT *pNumConstants);
void APIENTRY GsSetConstantBuffers11_1(
   D3D10DDI_HDEVICE hDevice,
   UINT StartSlot,
   UINT NumBuffers,
   __in_ecount(NumBuffers) const D3D10DDI_HRESOURCE *phBuffers,
   __in_opt const UINT *pFirstConstant,
   __in_opt const UINT *pNumConstants);
void APIENTRY ResourceCopyRegion11_1(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hDstResource,
   UINT DstSubResource,
   UINT DstX,
   UINT DstY,
   UINT DstZ,
   D3D10DDI_HRESOURCE hSrcResource,
   UINT SrcSubResource,
   __in_opt const D3D10_DDI_BOX *pSrcBox,
   UINT CopyFlags);
void APIENTRY ResourceUpdateSubResourceUP11_1(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hDstResource,
   UINT DstSubResource,
   __in_opt const D3D10_DDI_BOX *pDstBox,
   __in const void *pSysMemUP,
   UINT RowPitch,
   UINT DepthPitch,
   UINT CopyFlags);

/* 11.1 变签名的状态与着色器创建 10 个入口（实现在 OutputMerger.cpp /
 * Rasterizer.cpp / Shader.cpp）接进 FillDeviceFuncs11_1，声明放本文件（同上面
 * 11.0 与 11.1 两组入口的做法）。签名逐项对照 d3d10umddi.h 的 PFND3D11_1DDI_*
 *（混合状态两项、光栅状态两项、CalcPrivateShaderSize、建 VS/GS/PS、GS 带流
 * 输出两项——注意 CALCPRIVATEGEOMETRYSHADERWITHSTREAMOUTPUT 类型名没有 SIZE
 * 后缀），编译器按 11.1 表的成员类型逐项核。 */
SIZE_T APIENTRY CalcPrivateBlendStateSize11_1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11_1_DDI_BLEND_DESC *pBlendDesc);
void APIENTRY CreateBlendState11_1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11_1_DDI_BLEND_DESC *pBlendDesc,
   D3D10DDI_HBLENDSTATE hBlendState,
   D3D10DDI_HRTBLENDSTATE hRTBlendState);
SIZE_T APIENTRY CalcPrivateRasterizerStateSize11_1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11_1_DDI_RASTERIZER_DESC *pRasterizerDesc);
void APIENTRY CreateRasterizerState11_1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11_1_DDI_RASTERIZER_DESC *pRasterizerDesc,
   D3D10DDI_HRASTERIZERSTATE hRasterizerState,
   D3D10DDI_HRTRASTERIZERSTATE hRTRasterizerState);
SIZE_T APIENTRY CalcPrivateShaderSize11_1(
   D3D10DDI_HDEVICE hDevice,
   __in_ecount(pShaderCode[1]) const UINT *pShaderCode,
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures);
void APIENTRY CreateVertexShader11_1(
   D3D10DDI_HDEVICE hDevice,
   __in_ecount(pShaderCode[1]) const UINT *pShaderCode,
   D3D10DDI_HSHADER hShader,
   D3D10DDI_HRTSHADER hRTShader,
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures);
void APIENTRY CreateGeometryShader11_1(
   D3D10DDI_HDEVICE hDevice,
   __in_ecount(pShaderCode[1]) const UINT *pShaderCode,
   D3D10DDI_HSHADER hShader,
   D3D10DDI_HRTSHADER hRTShader,
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures);
void APIENTRY CreatePixelShader11_1(
   D3D10DDI_HDEVICE hDevice,
   __in_ecount(pShaderCode[1]) const UINT *pShaderCode,
   D3D10DDI_HSHADER hShader,
   D3D10DDI_HRTSHADER hRTShader,
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures);
SIZE_T APIENTRY CalcPrivateGeometryShaderWithStreamOutput11_1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT
      *pCreateGeometryShaderWithStreamOutput,
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures);
void APIENTRY CreateGeometryShaderWithStreamOutput11_1(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *pData,
   D3D10DDI_HSHADER hShader,
   D3D10DDI_HRTSHADER hRTShader,
   __in const D3D11_1DDIARG_STAGE_IO_SIGNATURES *pSignatures);

/* 11.1 表末尾新增的 5 项里的两项（Resource.cpp 的 CheckDirectFlipSupport11_1
 * 与 OutputMerger.cpp 的 ClearView11_1）接进 FillDeviceFuncs11_1，声明放本
 * 文件（同上面几组 11.1 入口的做法，不改动 Resource.h / OutputMerger.h）。
 * 签名逐项对照 d3d10umddi.h 的 PFND3D11_1DDI_*（CHECKDIRECTFLIPSUPPORT、
 * CLEARVIEW），表槽在 11.1 表的对应成员，编译器按成员类型逐项核。其余三项
 *（Discard、AssignDebugBinary 写在本文件，DynamicConstantBufferMapNoOverwrite
 * 直填 10.x 的 ResourceMap——那个槽的类型就是 PFND3D10DDI_RESOURCEMAP，与
 * pfnDynamicIABufferMapNoOverwrite 同一填法）。 */
void APIENTRY CheckDirectFlipSupport11_1(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hResource1,
   D3D10DDI_HRESOURCE hResource2,
   UINT CheckDirectFlipFlags,
   __out BOOL *pSupported);
void APIENTRY ClearView11_1(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HANDLETYPE viewType,
   void *hView,
   __in const FLOAT Color[4],
   __in_opt const D3D10_DDI_RECT *pRects,
   UINT NumRects);

/* 11.0 新增段里延迟上下文与命令列表一组的拒绝桩（13 个槽、12 个函数，
 * DestroyCommandList 兼填 RecycleDestroyCommandList）。开关关时由
 * FillDeviceFuncs11_1 填进 11.1 表与 2.x 表（这些表的前部与 11.1 同序）。能力应答
 * D3D11DDICAPS_THREADING 返回 0，运行时不建延迟上下文、由它自己模拟；桩的作用是
 * 保险：哪一项被调到都不崩溃、按 DDI 约定回错、日志写明是哪个入口与收到什么。
 * 开关开时这一组改填实现（见本文件 FillDeviceFuncs11_1 的填表处）。三档处理：
 *   - Calc 私有区大小：按约定不能失败，返回 sizeof(void*)——创建一律在对应的
 *     Create 里拒绝，运行时不会真用这块私有区；
 *   - Create 类：经 pfnSetErrorCb 返回 E_OUTOFMEMORY（运行时只把这个码当资源不足，
 *     别的码当致命错误丢设备）；两个 RecycleCreate 直接返回 E_OUTOFMEMORY；
 *   - 其余 void 入口：回不了错，记日志后不做事。
 * 签名逐项对照 d3d10umddi.h 的 11.1 表成员类型，不把别的函数强转进这些槽。 */

/* 拒绝桩的限频关键行：counter 是各入口自己的 static 计数器（前 3 次全打，
 * 之后每 1024 次一行，d3d10umd_log_slot；计数器竞争无害）。fmt 收该入口
 * 的关键参数（句柄、槽号、个数、取值），行首是入口名——撞到一个没接的
 * 入口时，日志能直接看出是哪一项、收到了什么。 */
static void
StubLog(unsigned *counter, const char *entry, const char *fmt, ...)
{
   if (!d3d10umd_log_slot(counter)) {
      return;
   }
   char args[192];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(args, sizeof args, fmt, ap);
   va_end(ap);
   DebugPrintf("%s #%u: %s\n", entry, *counter, args);
}

/* CalcPrivate*Size 一类：回一个合法的小尺寸。创建在 Create 里拒绝
 * （E_OUTOFMEMORY），运行时不会往这块私有区写东西；非 0 即合法。 */
static SIZE_T
StubPrivateSize(unsigned *counter, const char *entry, const char *fmt, ...)
{
   if (d3d10umd_log_slot(counter)) {
      char args[192];
      va_list ap;
      va_start(ap, fmt);
      vsnprintf(args, sizeof args, fmt, ap);
      va_end(ap);
      DebugPrintf("%s #%u: stub size %u B, creation will be rejected (%s)\n",
                  entry, *counter, (unsigned)sizeof(void *), args);
   }
   return sizeof(void *);
}


/* ---- 类型 128 的线程开关 --------------------------------------------------- */

/* D3D11DDICAPS_THREADING 的能力字在取能力时计算，那时还没有设备（GetCaps 先于
 * CreateDevice），开关只能在这里读。取值与建设备时装不装加锁转发所用的
 * d3d10umd_lock::ThreadingEnabled（DeviceLock.cpp）来自同一份 ThreadingSwitchSpec
 * 与同一组纯函数（EvaluateThreadingSwitch / ThreadingSwitchIsOn），两处一致。
 * 第一次读到结果时写一行，写明能力字与开关的命中处（环境变量、哪个文件，或三处
 * 都没设）；此后不再重复。开关三处任一命中即关，缺省开。
 *
 * 不缓存取值：与 DeviceLock.cpp 的读取同口径，每次询问重新判定，只把日志限一次。
 * 取能力与建设备各调一次本函数，两次都按同样的三处来源判定，来源不变时取值一致。 */
bool
d3d10umd_threading_enabled(const char *where)
{
   const d3d10umd_thread::ThreadingSwitchSpec &spec = d3d10umd_thread::THREADING_SWITCH;
   char env_read_value[8];
   char path[MAX_PATH + 32];
   char why[256];
   DWORD len = GetEnvironmentVariableA(spec.env, env_read_value, sizeof env_read_value);
   const char *env_read = (len > 0 && len < sizeof env_read_value) ? env_read_value : NULL;
   const bool fixed_exists = d3d10umd_policy::SwitchAttrsEnabled(
      GetFileAttributesA(spec.fixed_path));
   bool dll_exists = false;
   bool dll_path_ok = false;

   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH)) {
      char *slash = strrchr(path, '\\');
      if (slash != NULL &&
          strlen(spec.dll_name) < sizeof path - (size_t)(slash + 1 - path)) {
         memcpy(slash + 1, spec.dll_name, strlen(spec.dll_name) + 1);
         dll_path_ok = true;
         dll_exists = d3d10umd_policy::SwitchAttrsEnabled(GetFileAttributesA(path));
      }
   }

   const d3d10umd_thread::ThreadingSwitchSource source =
      d3d10umd_thread::EvaluateThreadingSwitch(spec, env_read, fixed_exists, dll_exists);
   switch (source) {
   case d3d10umd_thread::THREADING_SWITCH_ENV:
      snprintf(why, sizeof why, "env %s=%c", spec.env, spec.env_value);
      break;
   case d3d10umd_thread::THREADING_SWITCH_FIXED_FILE:
      snprintf(why, sizeof why, "file %s", spec.fixed_path);
      break;
   case d3d10umd_thread::THREADING_SWITCH_DLL_FILE:
      snprintf(why, sizeof why, "file %s", dll_path_ok ? path : spec.dll_name);
      break;
   default:
      snprintf(why, sizeof why, "default (no %s=%c, %s or %s next to the dll)",
               spec.env, spec.env_value, spec.fixed_path, spec.dll_name);
      break;
   }

   const bool on = d3d10umd_thread::ThreadingSwitchIsOn(spec, source);
   static volatile LONG logged;
   if (InterlockedExchange(&logged, 1) == 0) {
      DebugPrintf("D3D11DDICAPS_THREADING: 0x%x (switch %s, source %s, read at %s): "
                  "%s\n", d3d10umd_thread::ThreadingCaps(on, false), on ? "ON" : "off",
                  why, where ? where : "?",
                  on ? "the immediate context table carries the deferred-context "
                       "and command list implementations"
                     : "the slots keep the rejection stubs and the runtime "
                       "serializes calls and emulates command lists itself");
   }
   return on;
}


/* ---- 延迟上下文与命令列表（13 个槽、12 个函数——DestroyCommandList
 * 兼填 RecycleDestroyCommandList）。下面这一组是开关关时的拒绝桩：能力应答
 * D3D11DDICAPS_THREADING 返回 0，运行时不建延迟上下文、由它自己模拟，桩的作用是
 * 保险。开关开时 FillDeviceFuncs11_1 把这 13 个槽改填实现（延迟上下文的五个入口
 * 在 DeferredContext.cpp，命令列表的六个在 CommandList.cpp，执行入口在本文件）。 */

/* 开关关时的执行入口：能力为 0 时运行时不建命令列表，桩按原样记一行、不做事。 */
static void APIENTRY
CommandListExecute(D3D10DDI_HDEVICE hDevice,              // IN
                   D3D11DDI_HCOMMANDLIST hCommandList)   // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "CommandListExecute",
           "no-op hCommandList=%p (command lists not reported, "
           "D3D11DDICAPS_THREADING=0)",
           hCommandList.pDrvPrivate);
}

/* 开关开时的执行入口：命令列表模块做清空状态、重放、清空状态三步。执行入口在
 * 运行时表里是加锁的转发，进到这里时设备锁已经取好（见 CommandList.cpp 的文件头）。 */
static void APIENTRY
CommandListExecuteImplementation(D3D10DDI_HDEVICE hDevice,              // IN
                                 D3D11DDI_HCOMMANDLIST hCommandList)   // IN
{
   LOG_ENTRYPOINT();

   d3d10umd_cl::ImmediateCommandListExecute(hDevice, hCommandList);
}

static void APIENTRY
CheckDeferredContextHandleSizes(D3D10DDI_HDEVICE hDevice,          // IN
                                __inout UINT *pHSizes,             // IN/OUT
                                __out_ecount_opt(*pHSizes)
                                   D3D11DDI_HANDLESIZE *pHandleSizes) // OUT (optional)
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "CheckDeferredContextHandleSizes",
           "no-op *pHSizes=%u (deferred contexts not reported, "
           "D3D11DDICAPS_THREADING=0)", pHSizes ? *pHSizes : 0u);
}

static SIZE_T APIENTRY
CalcDeferredContextHandleSize(D3D10DDI_HDEVICE hDevice,        // IN
                              D3D11DDI_HANDLETYPE HandleType,  // IN
                              __in void *pHandle)              // IN
{
   LOG_ENTRYPOINT_RATELIMITED();

   static unsigned log_cnt = 0;
   return StubPrivateSize(&log_cnt, "CalcDeferredContextHandleSize",
                          "deferred contexts not reported, type=%u "
                          "handle=%p", (unsigned)HandleType, pHandle);
}

static SIZE_T APIENTRY
CalcPrivateDeferredContextSize(
   D3D10DDI_HDEVICE hDevice,                                       // IN
   __in const D3D11DDIARG_CALCPRIVATEDEFERREDCONTEXTSIZE
      *pCalcDeferredContextSize)                                   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();

   static unsigned log_cnt = 0;
   return StubPrivateSize(&log_cnt, "CalcPrivateDeferredContextSize",
                          "deferred contexts not reported, "
                          "D3D11DDICAPS_THREADING=0");
}

static void APIENTRY
CreateDeferredContext(
   D3D10DDI_HDEVICE hDevice,                                       // IN
   __in const D3D11DDIARG_CREATEDEFERREDCONTEXT *pCreateDeferredContext) // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "CreateDeferredContext",
           "REJECT (deferred contexts not reported, D3D11DDICAPS_THREADING=0, "
           "runtime emulates them)");
   SetError(hDevice, E_OUTOFMEMORY);
}

static void APIENTRY
AbandonCommandList(D3D10DDI_HDEVICE hDevice)   // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "AbandonCommandList",
           "no-op (command lists not reported, D3D11DDICAPS_THREADING=0)");
}

static SIZE_T APIENTRY
CalcPrivateCommandListSize(
   D3D10DDI_HDEVICE hDevice,                                // IN
   __in const D3D11DDIARG_CREATECOMMANDLIST *pCreateCommandList) // IN
{
   LOG_ENTRYPOINT_RATELIMITED();

   static unsigned log_cnt = 0;
   return StubPrivateSize(&log_cnt, "CalcPrivateCommandListSize",
                          "command lists not reported, "
                          "D3D11DDICAPS_THREADING=0");
}

static void APIENTRY
CreateCommandList(D3D10DDI_HDEVICE hDevice,                         // IN
                  __in const D3D11DDIARG_CREATECOMMANDLIST
                     *pCreateCommandList,                           // IN
                  D3D11DDI_HCOMMANDLIST hCommandList,               // IN
                  D3D11DDI_HRTCOMMANDLIST hRTCommandList)           // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "CreateCommandList",
           "REJECT (command lists not reported, D3D11DDICAPS_THREADING=0, "
           "runtime emulates them)");
   SetError(hDevice, E_OUTOFMEMORY);
}

static void APIENTRY
DestroyCommandList(D3D10DDI_HDEVICE hDevice,             // IN
                   D3D11DDI_HCOMMANDLIST hCommandList)   // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "DestroyCommandList",
           "no-op hCommandList=%p (command lists not reported)",
           hCommandList.pDrvPrivate);
}

static void APIENTRY
RecycleCommandList(D3D10DDI_HDEVICE hDevice,             // IN
                   D3D11DDI_HCOMMANDLIST hCommandList)   // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "RecycleCommandList",
           "no-op hCommandList=%p (command lists not reported)",
           hCommandList.pDrvPrivate);
}

/* RecycleCreate* 直接返回 HRESULT（不走 pfnSetErrorCb），E_OUTOFMEMORY 同
 * 口径。pfnRecycleDestroyCommandList 的槽类型与 pfnDestroyCommandList 相同
 * （PFND3D11DDI_DESTROYCOMMANDLIST），填表处复用 DestroyCommandList。 */
static HRESULT APIENTRY
RecycleCreateCommandList(D3D10DDI_HDEVICE hDevice,                  // IN
                         __in const D3D11DDIARG_CREATECOMMANDLIST
                            *pCreateCommandList,                    // IN
                         D3D11DDI_HCOMMANDLIST hCommandList,        // IN
                         D3D11DDI_HRTCOMMANDLIST hRTCommandList)    // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "RecycleCreateCommandList",
           "REJECT (command lists not reported, D3D11DDICAPS_THREADING=0)");
   return E_OUTOFMEMORY;
}

static HRESULT APIENTRY
RecycleCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice,                                          // IN
   __in const D3D11DDIARG_CREATEDEFERREDCONTEXT *pCreateDeferredContext) // IN
{
   LOG_ENTRYPOINT();

   static unsigned log_cnt = 0;
   StubLog(&log_cnt, "RecycleCreateDeferredContext",
           "REJECT (deferred contexts not reported, D3D11DDICAPS_THREADING=0)");
   return E_OUTOFMEMORY;
}



/* 建计算着色器（11.0 新增的入口，定义在 Compute.cpp）。DDI 没有单独的
 * 计算着色器私有区入口：运行时对 cs_5_0 也调 pfnCalcPrivateShaderSize
 * [SDK: um/d3d10umddi.h 的 PFND3D10DDI_CALCPRIVATESHADERSIZE 与
 * PFND3D11_1DDI_CALCPRIVATESHADERSIZE]；销毁走 pfnDestroyShader。声明放本文件，
 * 不改动 Shader.h。 */
void APIENTRY CreateComputeShader(D3D10DDI_HDEVICE hDevice,
                       __in_ecount (pShaderCode[1]) const UINT *pShaderCode,
                       D3D10DDI_HSHADER hShader, D3D10DDI_HRTSHADER hRTShader);

/* 计算阶段的四个绑定入口（CsSetShader 在 Compute.cpp，其余三个在 Shader.cpp
 * 的 CS 段）。CsSetConstantBuffers 在 11.1 表里是
 * PFND3D11_1DDI_SETCONSTANTBUFFERS（多 pFirstConstant / pNumConstants）
 * [SDK: um/d3d10umddi.h]，与 VS / PS / GS 同走 CbWindowFor 的窗口规则。
 * 声明放本文件，不改动 Shader.h（同上）。 */
void APIENTRY CsSetShader(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader);
void APIENTRY CsSetShaderResources(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                       UINT NumViews,
                       __in_ecount (NumViews)
                          const D3D10DDI_HSHADERRESOURCEVIEW *phShaderResourceViews);
void APIENTRY CsSetSamplers(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                       UINT NumSamplers,
                       __in_ecount (NumSamplers)
                          const D3D10DDI_HSAMPLER *phSamplers);
void APIENTRY CsSetConstantBuffers(D3D10DDI_HDEVICE hDevice, UINT StartSlot,
                       UINT NumBuffers,
                       __in_ecount (NumBuffers)
                          const D3D10DDI_HRESOURCE *phBuffers,
                       __in_opt const UINT *pFirstConstant,
                       __in_opt const UINT *pNumConstants);

/* 带类接口的着色器绑定六个入口（11.0 新增段，定义在 Shader.cpp 的
 * SetShaderWithIfaces 一组）。六个槽的类型都是 PFND3D11DDI_SETSHADER_WITH_IFACES
 * [SDK: um/d3d10umddi.h]，签名逐项对照 WDK 头；填表时赋给 11.1 表的成员类型，
 * 编译器逐项核。声明放本文件，不改动 Shader.h（同上）。 */
void APIENTRY PsSetShaderWithIfaces(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   UINT NumClassInstances,
   __in_ecount(NumClassInstances) const UINT *pIfaces,
   __in_ecount(NumClassInstances) const D3D11DDIARG_POINTERDATA *pPointerData);
void APIENTRY VsSetShaderWithIfaces(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   UINT NumClassInstances,
   __in_ecount(NumClassInstances) const UINT *pIfaces,
   __in_ecount(NumClassInstances) const D3D11DDIARG_POINTERDATA *pPointerData);
void APIENTRY GsSetShaderWithIfaces(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   UINT NumClassInstances,
   __in_ecount(NumClassInstances) const UINT *pIfaces,
   __in_ecount(NumClassInstances) const D3D11DDIARG_POINTERDATA *pPointerData);
void APIENTRY HsSetShaderWithIfaces(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   UINT NumClassInstances,
   __in_ecount(NumClassInstances) const UINT *pIfaces,
   __in_ecount(NumClassInstances) const D3D11DDIARG_POINTERDATA *pPointerData);
void APIENTRY DsSetShaderWithIfaces(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   UINT NumClassInstances,
   __in_ecount(NumClassInstances) const UINT *pIfaces,
   __in_ecount(NumClassInstances) const D3D11DDIARG_POINTERDATA *pPointerData);
void APIENTRY CsSetShaderWithIfaces(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER hShader,
   UINT NumClassInstances,
   __in_ecount(NumClassInstances) const UINT *pIfaces,
   __in_ecount(NumClassInstances) const D3D11DDIARG_POINTERDATA *pPointerData);

/* 派发与间接派发（11.0 新增段，定义在 Compute.cpp）。pfnDispatch 收三个
 * 线程组数，pfnDispatchIndirect 收参数缓冲与偏移
 * [SDK: um/d3d10umddi.h 的 PFND3D11DDI_DISPATCH 与
 * PFND3D11DDI_DISPATCHINDIRECT]。声明放本文件，同上。 */
void APIENTRY Dispatch(D3D10DDI_HDEVICE hDevice, UINT ThreadGroupCountX,
                       UINT ThreadGroupCountY, UINT ThreadGroupCountZ);
void APIENTRY DispatchIndirect(D3D10DDI_HDEVICE hDevice,
                       D3D10DDI_HRESOURCE hResource,
                       UINT AlignedByteOffsetForArgs);

/* 可读写资源视图的私有区大小、建、删（11.0 新增段，定义在 Uav.cpp）
 * [SDK: um/d3d10umddi.h 的 CalcPrivateUnorderedAccessViewSize、
 * CreateUnorderedAccessView、DestroyUnorderedAccessView]。签名按 WDK 的
 * typedef 原样写，填表时赋给 11.1 表的成员类型（编译器逐项核）。声明放本
 * 文件，同上。 */
SIZE_T APIENTRY CalcPrivateUnorderedAccessViewSize(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW
      *pCreateUnorderedAccessView);
void APIENTRY CreateUnorderedAccessView(
   D3D10DDI_HDEVICE hDevice,
   __in const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW
      *pCreateUnorderedAccessView,
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,
   D3D11DDI_HRTUNORDEREDACCESSVIEW hRTUnorderedAccessView);
void APIENTRY DestroyUnorderedAccessView(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView);

/* 计算侧的可读写资源绑定（11.0 新增段，定义在 Uav.cpp）。签名按 WDK 的
 * PFND3D11DDI_SETUNORDEREDACCESSVIEWS 原样写 [SDK: um/d3d10umddi.h]，填表时
 * 赋给 11.1 表的成员类型。声明放本文件，同上。 */
void APIENTRY CsSetUnorderedAccessViews(
   D3D10DDI_HDEVICE hDevice,
   UINT StartSlot,
   UINT NumViews,
   __in_ecount (NumViews)
      const D3D11DDI_HUNORDEREDACCESSVIEW *phUnorderedAccessViews,
   __in_ecount (NumViews) const UINT *pUAVInitialCounts);

/* 可读写资源的两个清除入口（11.0 新增段，定义在 Uav.cpp）。签名按 WDK 的
 * PFND3D11DDI_CLEARUNORDEREDACCESSVIEWUINT / _FLOAT 原样写
 * [SDK: um/d3d10umddi.h]，填表时赋给 11.1 表的成员类型。声明放本文件，同上。 */
void APIENTRY ClearUnorderedAccessViewUint(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,
   __in const UINT pValues[4]);
void APIENTRY ClearUnorderedAccessViewFloat(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HUNORDEREDACCESSVIEW hUnorderedAccessView,
   __in const FLOAT pValues[4]);

/* 计数拷贝（11.0 新增段，定义在 Uav.cpp）。签名按 WDK 的
 * PFND3D11DDI_COPYSTRUCTURECOUNT 原样写 [SDK: um/d3d10umddi.h]，填表时赋给
 * 11.1 表的成员类型。声明放本文件，同上。 */
void APIENTRY CopyStructureCount(
   D3D10DDI_HDEVICE hDevice,
   D3D10DDI_HRESOURCE hDstResource,
   UINT DstAlignedByteOffset,
   D3D11DDI_HUNORDEREDACCESSVIEW hSrcUnorderedAccessView);


static void APIENTRY DestroyDevice(D3D10DDI_HDEVICE hDevice);
static void APIENTRY RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice,
                                __in struct D3D10DDI_DEVICEFUNCS *pDeviceFunctions);
static void APIENTRY RelocateDeviceFuncs1(D3D10DDI_HDEVICE hDevice,
                                __in struct D3D10_1DDI_DEVICEFUNCS *pDeviceFunctions);
/* 11.1 表的入口（PFND3D11_1DDI_RELOCATEDEVICEFUNCS，参数类型与上面两个不同）。
 * 单独的空函数，不把旧函数强转过去。 */
static void APIENTRY RelocateDeviceFuncs11_1(D3D10DDI_HDEVICE hDevice,
                                __in struct D3D11_1DDI_DEVICEFUNCS *pDeviceFunctions);
static void APIENTRY Flush(D3D10DDI_HDEVICE hDevice);
/* 11.1 表的 Flush（PFND3D11_1DDI_FLUSH：多一个 FlushFlags、返回 BOOL；
 * 定义在 Flush 旁边）。 */
static BOOL APIENTRY Flush11_1(D3D10DDI_HDEVICE hDevice, UINT FlushFlags);
/* 11.1 表尾新增的两项（PFND3D11_1DDI_DISCARD / PFND3D11_1DDI_ASSIGNDEBUGBINARY；
 * 定义也在 Flush 旁边，先声明供 FillDeviceFuncs11_1 用）。 */
static void APIENTRY Discard11_1(D3D10DDI_HDEVICE hDevice,
                                 D3D11DDI_HANDLETYPE HandleType,
                                 void *hResourceOrView,
                                 __in_opt const D3D10_DDI_RECT *pRects,
                                 UINT NumRects);
static void APIENTRY AssignDebugBinary11_1(D3D10DDI_HDEVICE hDevice,
                                           D3D10DDI_HSHADER hShader,
                                           UINT uBinarySize,
                                           __in_bcount(uBinarySize)
                                              const void *pBinary);
static void APIENTRY CheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                               __out UINT *pFormatCaps);
/* D11-OPT：声明同时放在 Device.h（1.3 表的适配函数在 DeviceFuncsWddm.cpp
 * 里转给它，不把旧签名强转进新槽），这里只保留一处。 */
void APIENTRY CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,
                                            DXGI_FORMAT Format,
                                            UINT SampleCount,
                                            __out UINT *pNumQualityLevels);
static void APIENTRY SetTextFilterSize(D3D10DDI_HDEVICE hDevice, UINT Width, UINT Height);


#if defined(D3D10UMD_HAVE_PRESENT_KIT)
/* 呈现拷贝程序（PresentKit.cpp）的每设备一条记录。一张小表按 Device* 查，个数上限
 * 8（一个进程通常只有一台设备，d3d11probe / dwm 都是如此）；表满时记一行并当作
 * "没有拷贝程序"，交帧走 GDI 读回。表的读写与拷贝程序的建、登记都在
 * s_present_kit_lock 下进行：两台设备可能在两个线程上同时交第一帧。
 *
 * 状态：0 = 还没建；1 = 已建并登记，context 是登记时的运行时上下文；2 = 建或登记
 * 失败（不再重试）。失败还会置 s_present_kit_off，之后同进程建的设备一律不建
 * （登记失败整进程退返回 GDI 读回，不反复重试）。panfrost 的组重建之后渲染上下文
 * 换了，旧上下文连同它的登记一起没了：交帧前比对登记时与当前的上下文，换了就在
 * 新上下文上再登记一次。建、用与再登记的判定是两个前端共用的
 * PresentKitScreen.h 的 PresentKitStepFor。 */
struct PresentKitSlot
{
   Device *dev;
   HANDLE h_adapter;              /* pfnEscapeCb 的首参（OPENADAPTER 的 hRTAdapter） */
   struct PresentKit *kit;
   void *context;                 /* 登记时的运行时上下文 HANDLE */
   unsigned state;
   unsigned reregisters;          /* 换上下文后再登记的次数，只进日志 */
};

#define PRESENT_KIT_SLOTS 8
static PresentKitSlot s_present_kits[PRESENT_KIT_SLOTS];
static volatile LONG s_present_kit_off;
static SRWLOCK s_present_kit_lock = SRWLOCK_INIT;

/* 渲染所用的运行时上下文（pan_context.c；纯软件构建由 DxgiFns.cpp 的
 * /alternatename 落到空实现）。 */
extern "C" void *panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

/* panfrost 阻塞读映射分段等待行的去处（pan_resource.c）：
 * panfrost 档给真实现，纯软件构建落到空实现（软件档没有这种等待）。行不含换行，
 * 这里按关键行写进进程日志：只在等满 2、4、8… s 与之后到点时各一行，不限频。 */
extern "C" void panfrost_set_map_wait_sink(void (*sink)(const char *line));
extern "C" void
d3d10umd_no_set_map_wait_sink(void (*sink)(const char *line))
{
   (void)sink;
}
#pragma comment(linker, "/alternatename:panfrost_set_map_wait_sink=d3d10umd_no_set_map_wait_sink")

static void
DeviceMapWaitSink(const char *line)
{
   DebugPrintf("%s\n", line);
}

/* 调用方持有 s_present_kit_lock */
static PresentKitSlot *
PresentKitSlotFind(Device *pDevice, bool create)
{
   unsigned free_slot = PRESENT_KIT_SLOTS;
   static unsigned full_log = 0;

   for (unsigned i = 0; i < PRESENT_KIT_SLOTS; i++) {
      if (s_present_kits[i].dev == pDevice)
         return &s_present_kits[i];
      if (s_present_kits[i].dev == NULL && free_slot == PRESENT_KIT_SLOTS)
         free_slot = i;
   }
   if (!create)
      return NULL;
   if (free_slot == PRESENT_KIT_SLOTS) {
      if (d3d10umd_log_slot(&full_log)) {
         DebugPrintf("present kit: %u devices already tracked, device=%p cannot be "
                     "tracked: no copy program, presents keep gdi_readback\n",
                     PRESENT_KIT_SLOTS, (void *)pDevice);
      }
      return NULL;
   }
   s_present_kits[free_slot].dev = pDevice;
   return &s_present_kits[free_slot];
}

/* CreateDevice 调：把本设备记进表并留下登记要用的适配器句柄。不建拷贝程序——
 * 那是第一次要用的时候（d3d10umd_present_kit）。 */
void
d3d10umd_present_kit_note_device(Device *pDevice, void *hAdapter)
{
   AcquireSRWLockExclusive(&s_present_kit_lock);
   PresentKitSlot *slot = PresentKitSlotFind(pDevice, true);
   if (slot)
      slot->h_adapter = (HANDLE)hAdapter;
   ReleaseSRWLockExclusive(&s_present_kit_lock);
}

/* 调用方持有 s_present_kit_lock。建或登记失败时拆掉拷贝程序、置失败状态与整进程
 * 标记。 */
static void
PresentKitFail(PresentKitSlot *slot, Device *pDevice, const char *what)
{
   if (slot->kit) {
      PresentKit_Destroy(slot->kit);
      slot->kit = NULL;
   }
   slot->context = NULL;
   slot->state = 2;
   InterlockedExchange(&s_present_kit_off, 1);
   DebugPrintf("present kit: owner=d3d10 device=%p %s (reason above); every present of "
               "this process keeps gdi_readback\n", (void *)pDevice, what);
}

/* 本设备的拷贝程序（懒建 + 登记）。返回 NULL = 这台设备不交 GPU 拷贝，调用方走 GDI
 * 读回；回非 NULL = 已经建好并登记给当前交帧用的上下文。失败一次之后整个进程不再试。 */
struct PresentKit *
d3d10umd_present_kit(Device *pDevice)
{
   struct PresentKit *kit = NULL;

   AcquireSRWLockExclusive(&s_present_kit_lock);
   PresentKitSlot *slot = PresentKitSlotFind(pDevice, false);
   void *hctx = panfrost_wddm_context_runtime_hcontext(pDevice->pipe);
   const PresentKitStep step =
      slot ? PresentKitStepFor(slot->state,
                               InterlockedCompareExchange(&s_present_kit_off, 0, 0) != 0,
                               slot->context, hctx)
           : PRESENT_KIT_STEP_NONE;
   if (step == PRESENT_KIT_STEP_NONE || step == PRESENT_KIT_STEP_USE) {
      kit = step == PRESENT_KIT_STEP_USE ? slot->kit : NULL;
      ReleaseSRWLockExclusive(&s_present_kit_lock);
      return kit;
   }

   const bool rebuild = step == PRESENT_KIT_STEP_BUILD;
   if (rebuild) {
      slot->kit = PresentKit_Create(pDevice->screen, &pDevice->KTCallbacks,
                                    pDevice->hDevice);
      if (!slot->kit) {
         /* 原因由 PresentKit_Create 写（屏不是 panfrost、架构不是 v10、编译失败…） */
         PresentKitFail(slot, pDevice, "has no copy program");
         ReleaseSRWLockExclusive(&s_present_kit_lock);
         return NULL;
      }
   } else {
      slot->reregisters++;
      DebugPrintf("present kit: owner=d3d10 device=%p context changed %p -> %p (panfrost "
                  "group rebuilt; the old context and its registration are gone); "
                  "registering the copy program again (#%u)\n", (void *)pDevice,
                  slot->context, hctx, slot->reregisters);
   }

   void *reg_context = NULL;
   if (!PresentKit_RegisterOwner(slot->kit, slot->h_adapter, pDevice->pipe, "d3d10",
                                 &reg_context)) {
      /* 原因由 PresentKit_RegisterOwner 写（没有 Escape 回调、取不到交帧的上下文、内核拒） */
      PresentKitFail(slot, pDevice, "could not register the copy program");
      ReleaseSRWLockExclusive(&s_present_kit_lock);
      return NULL;
   }

   slot->state = 1;
   slot->context = reg_context;
   kit = slot->kit;
   DebugPrintf("present kit: owner=d3d10 device=%p ready and registered on context=%p "
               "(%s); the present path may use the GPU copy\n", (void *)pDevice,
               reg_context, rebuild ? "first use" : "after context change");
   ReleaseSRWLockExclusive(&s_present_kit_lock);
   return kit;
}

/* DestroyDevice 调：收回拷贝程序的分配（分配销毁时它的 GPU 地址随之释放），清掉
 * 本设备的记录。内核里的登记随上下文销毁释放（RKG_CONTEXT.PBltReg）。 */
void
d3d10umd_present_kit_destroy(Device *pDevice)
{
   AcquireSRWLockExclusive(&s_present_kit_lock);
   PresentKitSlot *slot = PresentKitSlotFind(pDevice, false);
   if (slot) {
      if (slot->kit)
         PresentKit_Destroy(slot->kit);
      DebugPrintf("present kit: device=%p dropped with the device (copy program %s, "
                  "re-registered %u times)\n", (void *)pDevice,
                  slot->kit ? "destroyed" : "never built", slot->reregisters);
      memset(slot, 0, sizeof *slot);
   }
   ReleaseSRWLockExclusive(&s_present_kit_lock);
}
#endif /* D3D10UMD_HAVE_PRESENT_KIT */


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateDeviceSize --
 *
 *    The CalcPrivateDeviceSize function determines the size of a memory
 *    region that the user-mode display driver requires from the Microsoft
 *    Direct3D runtime to store frequently-accessed data.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter,                          // IN
                      __in const D3D10DDIARG_CALCPRIVATEDEVICESIZE *pData) // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 入口日志按调用点限频，避免日志被占满 */
   return sizeof(Device);
}

/* D3D11.1 接口的设备函数表（CreateDevice 调；11.1 之前的 11.x 接口不收，见
 * UmdPolicy.h 的 DdiInterfaceIsPre11_1）。整表按 D3D11_1DDI_DEVICEFUNCS 的大小清零，
 * 再逐项填：函数指针类型与 10.x 表相同的项直接填 10.x 的实现；11.0 与 11.1 变了
 * 签名的项填 *11_1 一组（Shader.cpp、Resource.cpp、OutputMerger.cpp 与本文件）；
 * 11.0 新增的 47 项里外壳、域、计算、UAV、间接绘制、*SetShaderWithIfaces 与
 * SetResourceMinLOD 是真实现（Shader.cpp、Compute.cpp、Uav.cpp、Draw.cpp、
 * Resource.cpp），延迟上下文与命令列表一组是本文件的拒绝桩；11.1 表尾的 5 项
 * （Discard、AssignDebugBinary、DynamicConstantBufferMapNoOverwrite、
 * CheckDirectFlipSupport、ClearView）在本文件、Resource.cpp 与 OutputMerger.cpp。
 * 只有 pfnResetPrimitiveID、pfnSetVertexPipelineOutput 两项（10.1 表尾）留空：10.x
 * 路径同样不填、运行时不要求。编译器按 11.1 表的成员类型逐项核签名，不把别的函数
 * 强转进槽 [SDK: um/d3d10umddi.h 的 D3D11_1DDI_DEVICEFUNCS]。
 * 写法对照过 ref/virtio-win-mesa 的 FillDeviceFuncs11_1。 */
/* D11-OPT：本函数也被 DeviceFuncsWddm.cpp 的 1.3 填表先用（那里先调它
 * 填 155 项同序的前部，再覆盖两个换签名的槽并补 9 个新槽），声明在 Device.h。 */
void
FillDeviceFuncs11_1(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   D3D11_1DDI_DEVICEFUNCS *funcs = pCreateData->p11_1DeviceFuncs;

   memset(funcs, 0, sizeof *funcs);   /* 未填项 = NULL；只有 11.1 起的接口走到这里 */

   /* 高频段（VS / PS 常量缓冲带窗口（偏移与个数接到 pipe_constant_buffer）、
    * DefaultConstantBufferUpdateSubresourceUP 转掉标志走 10.x 的上传——都是
    * 11.1 变签名的项，声明见文件头 extern 块） */
   funcs->pfnDefaultConstantBufferUpdateSubresourceUP = ResourceUpdateSubResourceUP11_1;
   funcs->pfnVsSetConstantBuffers = VsSetConstantBuffers11_1;
   funcs->pfnPsSetShaderResources = PsSetShaderResources;
   funcs->pfnPsSetShader = PsSetShader;
   funcs->pfnPsSetSamplers = PsSetSamplers;
   funcs->pfnVsSetShader = VsSetShader;
   funcs->pfnDrawIndexed = DrawIndexed;
   funcs->pfnDraw = Draw;
   funcs->pfnDynamicIABufferMapNoOverwrite = ResourceMap;
   funcs->pfnDynamicIABufferUnmap = ResourceUnmap;
   funcs->pfnDynamicConstantBufferMapDiscard = ResourceMap;
   funcs->pfnDynamicIABufferMapDiscard = ResourceMap;
   funcs->pfnDynamicConstantBufferUnmap = ResourceUnmap;
   funcs->pfnPsSetConstantBuffers = PsSetConstantBuffers11_1;
   funcs->pfnIaSetInputLayout = IaSetInputLayout;
   funcs->pfnIaSetVertexBuffers = IaSetVertexBuffers;
   funcs->pfnIaSetIndexBuffer = IaSetIndexBuffer;
   /* 中频段（GS 常量缓冲、区域拷贝与上传（转掉 CopyFlags）、Flush（照冲回
    * TRUE）接 11.1 签名；SetRenderTargets 接 11.0 变签名的 SetRenderTargets11
    * ——11.0 加了 UAV 六参，UAV 的更新范围与绑定按等级绑到各阶段的图像槽与
    * 计数槽（OutputMerger.cpp / Uav.cpp）） */
   funcs->pfnDrawIndexedInstanced = DrawIndexedInstanced;
   funcs->pfnDrawInstanced = DrawInstanced;
   funcs->pfnDynamicResourceMapDiscard = ResourceMap;
   funcs->pfnDynamicResourceUnmap = ResourceUnmap;
   funcs->pfnGsSetConstantBuffers = GsSetConstantBuffers11_1;
   funcs->pfnGsSetShader = GsSetShader;
   funcs->pfnIaSetTopology = IaSetTopology;
   funcs->pfnStagingResourceMap = ResourceMap;
   funcs->pfnStagingResourceUnmap = ResourceUnmap;
   funcs->pfnVsSetShaderResources = VsSetShaderResources;
   funcs->pfnVsSetSamplers = VsSetSamplers;
   funcs->pfnGsSetShaderResources = GsSetShaderResources;
   funcs->pfnGsSetSamplers = GsSetSamplers;
   funcs->pfnSetRenderTargets = SetRenderTargets11;
   funcs->pfnShaderResourceViewReadAfterWriteHazard = ShaderResourceViewReadAfterWriteHazard;
   funcs->pfnResourceReadAfterWriteHazard = ResourceReadAfterWriteHazard;
   funcs->pfnSetBlendState = SetBlendState;
   funcs->pfnSetDepthStencilState = SetDepthStencilState;
   funcs->pfnSetRasterizerState = SetRasterizerState;
   funcs->pfnQueryEnd = QueryEnd;
   funcs->pfnQueryBegin = QueryBegin;
   funcs->pfnResourceCopyRegion = ResourceCopyRegion11_1;
   funcs->pfnResourceUpdateSubresourceUP = ResourceUpdateSubResourceUP11_1;
   funcs->pfnSoSetTargets = SoSetTargets;
   funcs->pfnDrawAuto = DrawAuto;
   funcs->pfnSetViewports = SetViewports;
   funcs->pfnSetScissorRects = SetScissorRects;
   funcs->pfnClearRenderTargetView = ClearRenderTargetView;
   funcs->pfnClearDepthStencilView = ClearDepthStencilView;
   funcs->pfnSetPredication = SetPredication;
   funcs->pfnQueryGetData = QueryGetData;
   funcs->pfnFlush = Flush11_1;
   funcs->pfnGenMips = GenMips;
   funcs->pfnResourceCopy = ResourceCopy;
   funcs->pfnResourceResolveSubresource = ResourceResolveSubResource;
   /* 低频段（Resource / SRV / DSV 的 CalcPrivate 与 Create 接 11.0 的 *11
    *（转结构走 10.x 路径，接不了的输入拒绝并记日志）；混合状态接 11.1 的
    * *11_1（11.1 每个多了逻辑运算两个字段：能力应答报了支持，映射进
    * pipe_blend_state 的 logicop）；光栅状态与各着色器创建（VS / GS / PS /
    * GS 带流输出）同接 11.1 的 *11_1——光栅的 ForcedSampleCount 收 0 与 1、
    * 大于 1 拒绝并记值，GS 带流输出的多流 / 非 0 光栅化流拒绝并记值） */
   funcs->pfnResourceMap = ResourceMap;
   funcs->pfnResourceUnmap = ResourceUnmap;
   funcs->pfnResourceIsStagingBusy = ResourceIsStagingBusy;
   funcs->pfnRelocateDeviceFuncs = RelocateDeviceFuncs11_1;
   funcs->pfnCalcPrivateResourceSize = CalcPrivateResourceSize11;
   funcs->pfnCalcPrivateOpenedResourceSize = CalcPrivateOpenedResourceSize;
   funcs->pfnCreateResource = CreateResource11;
   funcs->pfnOpenResource = OpenResource;
   funcs->pfnDestroyResource = DestroyResource;
   funcs->pfnCalcPrivateShaderResourceViewSize = CalcPrivateShaderResourceViewSize11;
   funcs->pfnCreateShaderResourceView = CreateShaderResourceView11;
   funcs->pfnDestroyShaderResourceView = DestroyShaderResourceView;
   funcs->pfnCalcPrivateRenderTargetViewSize = CalcPrivateRenderTargetViewSize;
   funcs->pfnCreateRenderTargetView = CreateRenderTargetView;
   funcs->pfnDestroyRenderTargetView = DestroyRenderTargetView;
   funcs->pfnCalcPrivateDepthStencilViewSize = CalcPrivateDepthStencilViewSize11;
   funcs->pfnCreateDepthStencilView = CreateDepthStencilView11;
   funcs->pfnDestroyDepthStencilView = DestroyDepthStencilView;
   funcs->pfnCalcPrivateElementLayoutSize = CalcPrivateElementLayoutSize;
   funcs->pfnCreateElementLayout = CreateElementLayout;
   funcs->pfnDestroyElementLayout = DestroyElementLayout;
   funcs->pfnCalcPrivateBlendStateSize = CalcPrivateBlendStateSize11_1;
   funcs->pfnCreateBlendState = CreateBlendState11_1;
   funcs->pfnDestroyBlendState = DestroyBlendState;
   funcs->pfnCalcPrivateDepthStencilStateSize = CalcPrivateDepthStencilStateSize;
   funcs->pfnCreateDepthStencilState = CreateDepthStencilState;
   funcs->pfnDestroyDepthStencilState = DestroyDepthStencilState;
   funcs->pfnCalcPrivateRasterizerStateSize = CalcPrivateRasterizerStateSize11_1;
   funcs->pfnCreateRasterizerState = CreateRasterizerState11_1;
   funcs->pfnDestroyRasterizerState = DestroyRasterizerState;
   funcs->pfnCalcPrivateShaderSize = CalcPrivateShaderSize11_1;
   funcs->pfnCreateVertexShader = CreateVertexShader11_1;
   funcs->pfnCreateGeometryShader = CreateGeometryShader11_1;
   funcs->pfnCreatePixelShader = CreatePixelShader11_1;
   funcs->pfnCalcPrivateGeometryShaderWithStreamOutput = CalcPrivateGeometryShaderWithStreamOutput11_1;
   funcs->pfnCreateGeometryShaderWithStreamOutput = CreateGeometryShaderWithStreamOutput11_1;
   funcs->pfnDestroyShader = DestroyShader;
   funcs->pfnCalcPrivateSamplerSize = CalcPrivateSamplerSize;
   funcs->pfnCreateSampler = CreateSampler;
   funcs->pfnDestroySampler = DestroySampler;
   funcs->pfnCalcPrivateQuerySize = CalcPrivateQuerySize;
   funcs->pfnCreateQuery = CreateQuery;
   funcs->pfnDestroyQuery = DestroyQuery;
   funcs->pfnCheckFormatSupport = CheckFormatSupport;
   funcs->pfnCheckMultisampleQualityLevels = CheckMultisampleQualityLevels;
   funcs->pfnCheckCounterInfo = CheckCounterInfo;
   funcs->pfnCheckCounter = CheckCounter;
   funcs->pfnDestroyDevice = DestroyDevice;
   funcs->pfnSetTextFilterSize = SetTextFilterSize;
   /* 10.1 追加段（ResourceConvertRegion 转 CopyFlags 走区域拷贝——同一个
    * ResourceCopyRegion11_1 兼填两个槽，10.1 表的 Convert 槽填的也是
    * ResourceCopyRegion） */
   funcs->pfnResourceConvert = ResourceCopy;
   funcs->pfnResourceConvertRegion = ResourceCopyRegion11_1;
   /* 11.1 表尾新增段（Discard / AssignDebugBinary 是收下不做的提示与登记
    *（本文件，日志写原因）；DynamicConstantBufferMapNoOverwrite 直填 10.x 的
    * ResourceMap——槽类型就是 PFND3D10DDI_RESOURCEMAP，运行时带
    * D3D10_DDI_MAP_WRITE_NOOVERWRITE 调进来，ResourceMap 的映射已认这个值；
    * CheckDirectFlipSupport 先返回 FALSE（Resource.cpp）；ClearView 只接 RTV
    *（OutputMerger.cpp，逐矩形走 clear_render_target）） */
   funcs->pfnDiscard = Discard11_1;
   funcs->pfnAssignDebugBinary = AssignDebugBinary11_1;
   funcs->pfnDynamicConstantBufferMapNoOverwrite = ResourceMap;
   funcs->pfnCheckDirectFlipSupport = CheckDirectFlipSupport11_1;
   funcs->pfnClearView = ClearView11_1;
   /* 11.0 新增段里延迟上下文与命令列表一组（13 个槽、12 个函数）。能力应答
    * D3D11DDICAPS_THREADING 的取值决定填哪一组：开关开时填实现（延迟上下文的
    * 五个入口在 DeferredContext.cpp，命令列表的六个在 CommandList.cpp，执行入口
    * 在本文件），关时保留拒绝桩——能力返回 0 时运行时不建延迟上下文、不建命令列表，
    * 由它自己串行化与模拟，桩只在被误调时记一行（见本文件 CommandListExecute
    * 一组的注释）。开关的取值与能力应答由同一个入口判定
    * （d3d10umd_threading_enabled），两处来源相同。 */
   {
      typedef d3d10umd_cl::CommandListEntries<d3d10umd_record::DriverAccess>
         ListEntries;
      const bool threading_on = d3d10umd_threading_enabled("FillDeviceFuncs11_1");

      if (threading_on) {
         funcs->pfnCommandListExecute = CommandListExecuteImplementation;
         funcs->pfnCheckDeferredContextHandleSizes =
            d3d10umd_dc::DcCheckDeferredContextHandleSizes;
         funcs->pfnCalcDeferredContextHandleSize =
            d3d10umd_dc::DcCalcDeferredContextHandleSize;
         funcs->pfnCalcPrivateDeferredContextSize =
            d3d10umd_dc::DcCalcPrivateDeferredContextSize;
         funcs->pfnCreateDeferredContext = d3d10umd_dc::DcCreateDeferredContext;
         funcs->pfnRecycleCreateDeferredContext =
            d3d10umd_dc::DcRecycleCreateDeferredContext;
         funcs->pfnCalcPrivateCommandListSize =
            d3d10umd_cl::CalcPrivateCommandListSize;
         funcs->pfnCreateCommandList = &ListEntries::Create;
         funcs->pfnRecycleCreateCommandList = &ListEntries::RecycleCreate;
         funcs->pfnDestroyCommandList = &ListEntries::Destroy;
         funcs->pfnRecycleDestroyCommandList = &ListEntries::RecycleDestroy;
         funcs->pfnRecycleCommandList = &ListEntries::Recycle;
         funcs->pfnAbandonCommandList = &ListEntries::Abandon;
      } else {
         funcs->pfnCommandListExecute = CommandListExecute;
         funcs->pfnCheckDeferredContextHandleSizes = CheckDeferredContextHandleSizes;
         funcs->pfnCalcDeferredContextHandleSize = CalcDeferredContextHandleSize;
         funcs->pfnCalcPrivateDeferredContextSize = CalcPrivateDeferredContextSize;
         funcs->pfnCreateDeferredContext = CreateDeferredContext;
         funcs->pfnAbandonCommandList = AbandonCommandList;
         funcs->pfnCalcPrivateCommandListSize = CalcPrivateCommandListSize;
         funcs->pfnCreateCommandList = CreateCommandList;
         funcs->pfnDestroyCommandList = DestroyCommandList;
         funcs->pfnRecycleCommandList = RecycleCommandList;
         funcs->pfnRecycleCreateCommandList = RecycleCreateCommandList;
         funcs->pfnRecycleCreateDeferredContext = RecycleCreateDeferredContext;
         funcs->pfnRecycleDestroyCommandList = DestroyCommandList;
      }
   }
   /* 外壳与域着色器的建与私有区大小三项在 Shader.cpp（三段签名拷进着色器对象，
    * 屏没有外壳或域阶段时创建在创建入口拒绝；销毁共用上方的 pfnDestroyShader）。
    * 外壳与域的八个绑定槽同样在 Shader.cpp（SetConstantBuffers 两槽是 11.1
    * 签名，走 CbWindowFor 的窗口）。 */
   funcs->pfnCalcPrivateTessellationShaderSize = CalcPrivateTessellationShaderSize;
   funcs->pfnCreateHullShader = CreateHullShader;
   funcs->pfnCreateDomainShader = CreateDomainShader;
   funcs->pfnHsSetShaderResources = HsSetShaderResources;
   funcs->pfnHsSetShader = HsSetShader;
   funcs->pfnHsSetSamplers = HsSetSamplers;
   funcs->pfnHsSetConstantBuffers = HsSetConstantBuffers;
   funcs->pfnDsSetShaderResources = DsSetShaderResources;
   funcs->pfnDsSetShader = DsSetShader;
   funcs->pfnDsSetSamplers = DsSetSamplers;
   funcs->pfnDsSetConstantBuffers = DsSetConstantBuffers;
   /* 计算着色器的建在 Compute.cpp（CalcPrivate 与销毁用上方的
    * pfnCalcPrivateShaderSize / pfnDestroyShader）；四个绑定槽里 CsSetShader 在
    * Compute.cpp，其余三个在 Shader.cpp。 */
   funcs->pfnCreateComputeShader = CreateComputeShader;
   funcs->pfnCsSetShader = CsSetShader;
   funcs->pfnCsSetShaderResources = CsSetShaderResources;
   funcs->pfnCsSetSamplers = CsSetSamplers;
   funcs->pfnCsSetConstantBuffers = CsSetConstantBuffers;
   /* 派发与间接派发在 Compute.cpp（接 pipe->launch_grid）。 */
   funcs->pfnDispatch = Dispatch;
   funcs->pfnDispatchIndirect = DispatchIndirect;
   /* UAV 视图的私有区大小、建、删、计算侧绑定、两个清除入口与计数拷贝在 Uav.cpp。 */
   funcs->pfnCalcPrivateUnorderedAccessViewSize =
      CalcPrivateUnorderedAccessViewSize;
   funcs->pfnCreateUnorderedAccessView = CreateUnorderedAccessView;
   funcs->pfnDestroyUnorderedAccessView = DestroyUnorderedAccessView;
   funcs->pfnCsSetUnorderedAccessViews = CsSetUnorderedAccessViews;
   funcs->pfnClearUnorderedAccessViewUint = ClearUnorderedAccessViewUint;
   funcs->pfnClearUnorderedAccessViewFloat = ClearUnorderedAccessViewFloat;
   funcs->pfnCopyStructureCount = CopyStructureCount;
   /* 带类接口的着色器绑定六个槽在 Shader.cpp（写隐藏常量缓冲槽 14 再按阶段绑
    * 着色器）。 */
   funcs->pfnPsSetShaderWithIfaces = PsSetShaderWithIfaces;
   funcs->pfnVsSetShaderWithIfaces = VsSetShaderWithIfaces;
   funcs->pfnGsSetShaderWithIfaces = GsSetShaderWithIfaces;
   funcs->pfnHsSetShaderWithIfaces = HsSetShaderWithIfaces;
   funcs->pfnDsSetShaderWithIfaces = DsSetShaderWithIfaces;
   funcs->pfnCsSetShaderWithIfaces = CsSetShaderWithIfaces;
   /* 两种间接绘制在 Draw.cpp（参数缓冲与偏移交给 gallium 的间接绘制）；
    * SetResourceMinLOD 在 Resource.cpp（值记在资源上，采样下限在纹理描述符的
    * Minimum LOD 里生效）。 */
   funcs->pfnDrawIndexedInstancedIndirect = DrawIndexedInstancedIndirect;
   funcs->pfnDrawInstancedIndirect = DrawInstancedIndirect;
   funcs->pfnSetResourceMinLOD = SetResourceMinLOD;
   /* 只剩 pfnResetPrimitiveID、pfnSetVertexPipelineOutput 保持清零：10.x
    * 路径同样不填，见函数头注释。 */
}


/* D11-FL-LIMIT：整套核对用的屏能力快照。字段名与 pipe_screen / pipe_caps
 * 相同，取值在屏建好之后读；格式问答直接问屏的 is_format_supported（与能力
 * 问答同一个入口），纯逻辑不包含 gallium 头。 */
static void
FillFlLimitSnapshot(struct pipe_screen *screen, bool force_samples_entry,
                    d3d10umd_flcheck::ScreenSnapshot *s)
{
   memset(s, 0, sizeof *s);

   s->max_texture_2d_size = screen->caps.max_texture_2d_size;
   s->max_texture_cube_levels = screen->caps.max_texture_cube_levels;
   s->max_texture_3d_levels = screen->caps.max_texture_3d_levels;
   s->max_texture_array_layers = screen->caps.max_texture_array_layers;
   s->max_render_targets = screen->caps.max_render_targets;
   s->max_viewports = screen->caps.max_viewports;
   /* pipe_caps 里是 float，检查用整数门槛 16，取整数部分。 */
   s->max_texture_anisotropy = (unsigned)screen->caps.max_texture_anisotropy;
   s->max_stream_output_buffers = screen->caps.max_stream_output_buffers;

   s->compute_max_threads_per_block =
      screen->compute_caps.max_threads_per_block;
   s->compute_max_local_size = screen->compute_caps.max_local_size;
   for (unsigned d = 0; d < 3; ++d)
      s->compute_max_grid_size[d] = screen->compute_caps.max_grid_size[d];

   for (unsigned st = 0; st < d3d10umd_flcheck::STAGE_COUNT; ++st) {
      s->stage[st].max_instructions = screen->shader_caps[st].max_instructions;
      s->stage[st].max_inputs = screen->shader_caps[st].max_inputs;
      s->stage[st].max_shader_images =
         screen->shader_caps[st].max_shader_images;
      s->stage[st].max_shader_buffers =
         screen->shader_caps[st].max_shader_buffers;
   }

   d3d10umd_flcheck::FormatChecks *f = &s->formats;
   f->bptc_bc6h_uf16_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_BPTC_RGB_UFLOAT, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);
   f->bptc_bc6h_sf16_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_BPTC_RGB_FLOAT, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);
   f->bptc_bc7_unorm_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_BPTC_RGBA_UNORM, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);
   f->bptc_bc7_unorm_srgb_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_BPTC_SRGBA, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);

   f->rgba8_unorm_4x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 4, 4,
      PIPE_BIND_RENDER_TARGET);
   f->rgba8_unorm_8x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 8, 8,
      PIPE_BIND_RENDER_TARGET);
   f->rgba16f_4x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_R16G16B16A16_FLOAT, PIPE_TEXTURE_2D, 4, 4,
      PIPE_BIND_RENDER_TARGET);
   f->rgba16f_8x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_R16G16B16A16_FLOAT, PIPE_TEXTURE_2D, 8, 8,
      PIPE_BIND_RENDER_TARGET);
   f->rgba32f_4x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_R32G32B32A32_FLOAT, PIPE_TEXTURE_2D, 4, 4,
      PIPE_BIND_RENDER_TARGET);

   f->b5g6r5_unorm_4x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_B5G6R5_UNORM, PIPE_TEXTURE_2D, 4, 4,
      PIPE_BIND_RENDER_TARGET);
   f->b5g6r5_unorm_8x_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_B5G6R5_UNORM, PIPE_TEXTURE_2D, 8, 8,
      PIPE_BIND_RENDER_TARGET);
   f->b5g6r5_unorm_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_B5G6R5_UNORM, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);
   f->b5g6r5_unorm_rt = screen->is_format_supported(
      screen, PIPE_FORMAT_B5G6R5_UNORM, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_RENDER_TARGET);
   f->b5g6r5_unorm_blend = screen->is_format_supported(
      screen, PIPE_FORMAT_B5G6R5_UNORM, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_BLENDABLE);
   f->b5g5r5a1_unorm_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_B5G5R5A1_UNORM, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);
   f->b4g4r4a4_unorm_sample = screen->is_format_supported(
      screen, PIPE_FORMAT_B4G4R4A4_UNORM, PIPE_TEXTURE_2D, 1, 1,
      PIPE_BIND_SAMPLER_VIEW);

   s->panfrost_force_samples = force_samples_entry;
}

/* 格式问答的 16 个布尔值折成一个位掩码写进快照行；位序与 reference.md 的
 * "快照行" 一节相同（FormatChecks 的声明次序，低位在前）。 */
static unsigned
FlLimitFormatMask(const d3d10umd_flcheck::FormatChecks &f)
{
   unsigned m = 0;

   m |= (f.bptc_bc6h_uf16_sample ? 1u << 0 : 0u);
   m |= (f.bptc_bc6h_sf16_sample ? 1u << 1 : 0u);
   m |= (f.bptc_bc7_unorm_sample ? 1u << 2 : 0u);
   m |= (f.bptc_bc7_unorm_srgb_sample ? 1u << 3 : 0u);
   m |= (f.rgba8_unorm_4x_rt ? 1u << 4 : 0u);
   m |= (f.rgba8_unorm_8x_rt ? 1u << 5 : 0u);
   m |= (f.rgba16f_4x_rt ? 1u << 6 : 0u);
   m |= (f.rgba16f_8x_rt ? 1u << 7 : 0u);
   m |= (f.rgba32f_4x_rt ? 1u << 8 : 0u);
   m |= (f.b5g6r5_unorm_4x_rt ? 1u << 9 : 0u);
   m |= (f.b5g6r5_unorm_8x_rt ? 1u << 10 : 0u);
   m |= (f.b5g6r5_unorm_sample ? 1u << 11 : 0u);
   m |= (f.b5g6r5_unorm_rt ? 1u << 12 : 0u);
   m |= (f.b5g6r5_unorm_blend ? 1u << 13 : 0u);
   m |= (f.b5g5r5a1_unorm_sample ? 1u << 14 : 0u);
   m |= (f.b4g4r4a4_unorm_sample ? 1u << 15 : 0u);
   return m;
}

/* 每进程第一次整套核对的快照行。字段次序与 reference.md 的 "快照行" 一节
 * 相同；六个阶段的次序是顶点、外壳、域、几何、像素、计算。 */
static void
LogFlLimitSnapshot(const d3d10umd_flcheck::ScreenSnapshot &s)
{
   DebugPrintf("flcheck: snapshot 2d=%u cube_levels=%u 3d_levels=%u "
               "layers=%u rt=%u vp=%u aniso=%u so=%u cs_threads=%u cs_local=%u "
               "cs_grid=%u/%u/%u input=%u "
               "stage_ins=%u/%u/%u/%u/%u/%u "
               "images=%u/%u/%u/%u/%u/%u "
               "buffers=%u/%u/%u/%u/%u/%u "
               "formats=0x%04x force_samples=%d\n",
               s.max_texture_2d_size, s.max_texture_cube_levels,
               s.max_texture_3d_levels, s.max_texture_array_layers,
               s.max_render_targets, s.max_viewports, s.max_texture_anisotropy,
               s.max_stream_output_buffers, s.compute_max_threads_per_block,
               s.compute_max_local_size, s.compute_max_grid_size[0],
               s.compute_max_grid_size[1], s.compute_max_grid_size[2],
               s.stage[d3d10umd_flcheck::STAGE_VERTEX].max_inputs,
               s.stage[0].max_instructions, s.stage[1].max_instructions,
               s.stage[2].max_instructions, s.stage[3].max_instructions,
               s.stage[4].max_instructions, s.stage[5].max_instructions,
               s.stage[0].max_shader_images, s.stage[1].max_shader_images,
               s.stage[2].max_shader_images, s.stage[3].max_shader_images,
               s.stage[4].max_shader_images, s.stage[5].max_shader_images,
               s.stage[0].max_shader_buffers, s.stage[1].max_shader_buffers,
               s.stage[2].max_shader_buffers, s.stage[3].max_shader_buffers,
               s.stage[4].max_shader_buffers, s.stage[5].max_shader_buffers,
               FlLimitFormatMask(s.formats), s.panfrost_force_samples ? 1 : 0);
}

/* 一档的结论行：通过只写档位；不通过写项名、字段或格式名、阶段、要求值与
 * 实际值。 */
static void
LogFlLimitLevel(const d3d10umd_flcheck::LevelCheck &c)
{
   if (c.pass) {
      DebugPrintf("flcheck: level %s pass\n",
                  d3d10umd_policy::Fl3DPipelineLevelName(c.level));
      return;
   }

   const char *stage = c.stage == d3d10umd_flcheck::STAGE_NONE
                          ? "-" : d3d10umd_flcheck::StageName(c.stage);

   DebugPrintf("flcheck: level %s fail item=%s subject=%s stage=%s "
               "required=%u actual=%u\n",
               d3d10umd_policy::Fl3DPipelineLevelName(c.level),
               d3d10umd_flcheck::ItemName((d3d10umd_flcheck::Item)c.item),
               c.subject ? c.subject : "-", stage, c.required, c.actual);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateDevice --
 *
 *    The CreateDevice function creates a graphics context that is
 *    referenced in subsequent calls.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
CreateDevice(D3D10DDI_HADAPTER hAdapter,                 // IN
             __in D3D10DDIARG_CREATEDEVICE *pCreateData) // IN
{
   LOG_ENTRYPOINT();

   /* 运行时在建设备时给出的接口、版本与标志。 */
   DebugPrintf("%s: Interface=0x%08x Version=0x%08x Flags=0x%08x\n",
               __func__, pCreateData->Interface, pCreateData->Version,
               pCreateData->Flags);
   {
      const D3DDDI_DEVICECALLBACKS *kt = pCreateData->pKTCallbacks;
      DebugPrintf("%s: pKTCallbacks=%p WDDM2 callbacks (1 = non-NULL): "
                  "Allocate=%u Render=%u SubmitCommand=%u MapGpuVA=%u "
                  "MakeResident=%u CreateContextVirtual=%u Escape=%u "
                  "CreatePagingQueue=%u FreeGpuVA=%u\n",
                  __func__, (const void *)kt,
                  kt->pfnAllocateCb ? 1u : 0u,
                  kt->pfnRenderCb ? 1u : 0u,
                  kt->pfnSubmitCommandCb ? 1u : 0u,
                  kt->pfnMapGpuVirtualAddressCb ? 1u : 0u,
                  kt->pfnMakeResidentCb ? 1u : 0u,
                  kt->pfnCreateContextVirtualCb ? 1u : 0u,
                  kt->pfnEscapeCb ? 1u : 0u,
                  kt->pfnCreatePagingQueueCb ? 1u : 0u,
                  kt->pfnFreeGpuVirtualAddressCb ? 1u : 0u);
      /* 让出与收回的回调。传输层优先用 WDDM2.1 的两个
       * （OfferAllocations2、ReclaimAllocations3），缺时退到旧回调；五个都
       * 为 NULL 时本驱动不能主动让出分配。 */
      DebugPrintf("%s: offer/reclaim callbacks (1 = non-NULL): "
                  "Offer=%u Offer2=%u Reclaim=%u Reclaim2=%u Reclaim3=%u\n",
                  __func__,
                  kt->pfnOfferAllocationsCb ? 1u : 0u,
                  kt->pfnOfferAllocations2Cb ? 1u : 0u,
                  kt->pfnReclaimAllocationsCb ? 1u : 0u,
                  kt->pfnReclaimAllocations2Cb ? 1u : 0u,
                  kt->pfnReclaimAllocations3Cb ? 1u : 0u);
   }

   if (0) {
      DebugPrintf("hAdapter = %p\n", hAdapter);
      DebugPrintf("pKTCallbacks = %p\n", pCreateData->pKTCallbacks);
      DebugPrintf("p10_1DeviceFuncs = %p\n", pCreateData->p10_1DeviceFuncs);
      DebugPrintf("hDrvDevice = %p\n", pCreateData->hDrvDevice);
      DebugPrintf("DXGIBaseDDI = %p\n", pCreateData->DXGIBaseDDI);
      DebugPrintf("hRTCoreLayer = %p\n", pCreateData->hRTCoreLayer);
      DebugPrintf("pUMCallbacks = %p\n", pCreateData->pUMCallbacks);
   }

   Adapter *pAdapter = CastAdapter(hAdapter);
   const D3DWDDM2_0DDI_CORELAYER_DEVICECALLBACKS *pWddm20UMCallbacks = NULL;
#if D3D11DDI_MINOR_HEADER_VERSION >= 11
   const D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS *pWddm22UMCallbacks = NULL;
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 15
   const D3DWDDM2_6DDI_CORELAYER_DEVICECALLBACKS *pWddm26UMCallbacks = NULL;
#endif

   /* D3D11.1 接口开关、接口档、功能等级与屏种类都取适配器的结论（Adapter.cpp 的
    * AdapterDecideLevels），与 GetSupportedVersions、GetCaps 同一份。 */
   const d3d10umd_policy::DdiLimit ddi_limit = (d3d10umd_policy::DdiLimit)pAdapter->ddi_limit;

   /* 10.1 接口只在本适配器报过 10.1 DDI 时收（回退开关关着，
    * Adapter::fl101）；收了就是 FL 10_1 设备（Device::fl101）。
    * 11.0 / 11.1 接口只在开关打开且没开回退开关时收——与
    * SupportedDDIVersions 的口径一致（回退开关开着时上报里没有 11.x 项，
    * 见 UmdPolicy.h 的 SupportedDDIVersions）。收了就填 11.1 函数表
    *（FillDeviceFuncs11_1）。 */
   bool is10_1 = false;
   bool is11_x = false;
   /* 1.3、2.0、2.1、2.2、2.6 表都沿用 11.1 表的公共前部，再由 DeviceFuncsWddm.cpp
    * 逐档适配差异。 */
   bool is13 = false;
   bool is20 = false;
   bool is21 = false;
   bool is22 = false;
   bool is26 = false;
   bool ok = false;
   switch (pCreateData->Interface) {
   case D3D10_0_DDI_INTERFACE_VERSION:
   case D3D10_0_x_DDI_INTERFACE_VERSION:
   case D3D10_0_7_DDI_INTERFACE_VERSION:
      ok = true;
      break;
#if SUPPORT_D3D10_1
   case D3D10_1_DDI_INTERFACE_VERSION:
   case D3D10_1_x_DDI_INTERFACE_VERSION:
   case D3D10_1_7_DDI_INTERFACE_VERSION:
      is10_1 = true;
      ok = pAdapter->fl101;
      break;
#endif
   case D3D11_1_DDI_INTERFACE_VERSION:
      is11_x = true;
      ok = pAdapter->fl101 && pAdapter->d3d11;
      break;
   case D3DWDDM1_3_DDI_INTERFACE_VERSION:
      /* 1.3 接口只在 RK_UMD_DDI 的上限不低于 13 时收：报告的版本表里有它
       * 才会走到这里（SupportedDDIVersions），这一条防的是上限没抬、
       * 建设备却拿到 1.3 的异常情形。 */
      is11_x = true;
      is13 = true;
      ok = pAdapter->fl101 && pAdapter->d3d11 &&
           ddi_limit >= d3d10umd_policy::DDI_LIMIT_13;
      break;
   case D3DWDDM2_0_DDI_INTERFACE_VERSION:
      is11_x = true;
      is20 = true;
      ok = pAdapter->fl101 && pAdapter->d3d11 &&
           ddi_limit >= d3d10umd_policy::DDI_LIMIT_20;
      break;
   case D3DWDDM2_1_DDI_INTERFACE_VERSION:
      is11_x = true;
      is21 = true;
      ok = pAdapter->fl101 && pAdapter->d3d11 &&
           ddi_limit >= d3d10umd_policy::DDI_LIMIT_21;
      break;
   case D3DWDDM2_2_DDI_INTERFACE_VERSION:
      is11_x = true;
      is22 = true;
      ok = pAdapter->fl101 && pAdapter->d3d11 &&
           ddi_limit >= d3d10umd_policy::DDI_LIMIT_22;
      break;
   case D3DWDDM2_6_DDI_INTERFACE_VERSION:
      is11_x = true;
      is26 = true;
      ok = pAdapter->fl101 && pAdapter->d3d11 &&
           ddi_limit >= d3d10umd_policy::DDI_LIMIT_26;
      break;
   default:
      break;
   }
   if (!ok && d3d10umd_policy::DdiInterfaceIsPre11_1(pCreateData->Interface)) {
      /* 11.1 之前的 11.x 接口不报（SupportedDDIVersions），运行时不该选它；选了也
       * 不收：只实现 11.1 的表，按它填 11.0 的表会越界写（UmdPolicy.h 的
       * DdiInterfaceIsPre11_1）。 */
      DebugPrintf("%s: REJECT device=%p Interface=0x%08x Version=0x%08x: only the 11.1 "
                  "table is implemented, an 11.x interface below 11.1 (0x000b000f) is not "
                  "reported and not accepted\n", __func__, (void *)pCreateData->hDrvDevice.pDrvPrivate,
                  pCreateData->Interface, pCreateData->Version);
      return E_FAIL;
   }
   if (!ok) {
      /* 2.x 接口的拒绝要分开说明：表还没接的更高接口、开关关着、上限不够。 */
      if (pCreateData->Interface >= d3d10umd_policy::DDI_INTERFACE_WDDM2_0) {
         const char *reason;
         if (pCreateData->Interface > d3d10umd_policy::DDI_INTERFACE_WDDM2_6) {
            reason = "the requested higher-version device funcs table is not implemented";
         } else if (!pAdapter->fl101) {
            reason = "a WDDM 2.x device requires fl101 to be enabled";
         } else if (!pAdapter->d3d11) {
            reason = "a WDDM 2.x device requires d3d11 to be enabled";
         } else {
            reason = "the WDDM 2.x interface exceeds the configured RK_UMD_DDI limit";
         }
         DebugPrintf("%s: REJECT Interface=0x%08x Version=0x%08x (%s; "
                     "fl101=%s, d3d11=%s, RK_UMD_DDI=%s)\n",
                     __func__, pCreateData->Interface, pCreateData->Version,
                     reason, pAdapter->fl101 ? "on" : "off",
                     pAdapter->d3d11 ? "on" : "off",
                     d3d10umd_policy::DdiLimitName(ddi_limit));
         return E_FAIL;
      }
      DebugPrintf("%s: REJECT Interface=0x%08x Version=0x%08x "
                  "(SUPPORTED: D3D10_0/x/7%s%s)\n",
                  __func__, pCreateData->Interface, pCreateData->Version,
                  pAdapter->fl101 ? " + D3D10_1/x/7" : " only, fl101 switch off",
                  pAdapter->fl101 && pAdapter->d3d11
                      ? " + D3D11_0/0_7/11_1" : "");
      return E_FAIL;
   }
   /* 2.0 起的接口各带一版核心层回调结构；这里的拒绝判据只看 pfnSetErrorCb（三个
    * 结构都把它放在偏移 0）。缺这个回调就拒绝：之后的 SetError 无处上报，运行时
    * 也不会建出可用的设备。 */
   if (is20 || is21 || is22 || is26) {
      const void *callbacks = NULL;
      const char *member = NULL;
      bool has_error_cb = false;

      if (is26) {
         member = "pWDDM2_6UMCallbacks";
         pWddm26UMCallbacks = pCreateData->pWDDM2_6UMCallbacks;
         callbacks = pWddm26UMCallbacks;
         has_error_cb = pWddm26UMCallbacks != NULL &&
                        pWddm26UMCallbacks->pfnSetErrorCb != NULL;
      } else if (is22) {
         member = "pWDDM2_2UMCallbacks";
         pWddm22UMCallbacks = pCreateData->pWDDM2_2UMCallbacks;
         callbacks = pWddm22UMCallbacks;
         has_error_cb = pWddm22UMCallbacks != NULL &&
                        pWddm22UMCallbacks->pfnSetErrorCb != NULL;
      } else {
         member = "pWDDM2_0UMCallbacks";
         pWddm20UMCallbacks = pCreateData->pWDDM2_0UMCallbacks;
         callbacks = pWddm20UMCallbacks;
         has_error_cb = pWddm20UMCallbacks != NULL &&
                        pWddm20UMCallbacks->pfnSetErrorCb != NULL;
      }
      if (!has_error_cb) {
         DebugPrintf("%s: REJECT object=%p field=%s value=%p pfnSetErrorCb=%u: "
                     "a WDDM 2.x device requires a core-layer error callback\n",
                     __func__, (const void *)pCreateData, member, callbacks,
                     has_error_cb ? 1u : 0u);
         return E_FAIL;
      }
   }
   /* D11：运行时把选中的 3D 管线
    * 等级摊在 Flags 的 0xCE 上，取出后用于接口行的 FL、等级行与
    * Device::pipeline_level。缺省改档后等级行每次 CreateDevice 都写（见下），
    * 档名与数值取自这里。 */
   const unsigned pipeline_level =
      d3d10umd_policy::Extract3DPipelineLevel(pCreateData->Flags);

   DebugPrintf("%s: %s DDI device (FL %s)\n", __func__,
               is26 ? "WDDM2.6"
                    : is22 ? "WDDM2.2"
                    : is21 ? "WDDM2.1"
                    : is20 ? "WDDM2.0"
                    : is13 ? "WDDM1.3"
                    : is11_x ? "D3D11.1"
                             : (is10_1 ? "D3D10.1" : "D3D10.0"),
               d3d10umd_policy::Fl3DPipelineLevelName(pipeline_level));
   if (is26) {
      DebugPrintf("%s: using the WDDM 2.6 DDI device funcs table (174 shared "
                  "entries + 2 scanout entries, which answer unsupported; "
                  "shader cache sessions are implemented)\n", __func__);
   } else if (is22) {
      DebugPrintf("%s: using the WDDM 2.2 DDI device funcs table (170 shared "
                  "entries + 4 shader cache session entries; type 155 requests "
                  "the runtime shader cache)\n", __func__);
   } else if (is21) {
      DebugPrintf("%s: using the WDDM 2.1 DDI device funcs table (168 shared "
                  "entries + 2 present batching sync token entries, which need "
                  "no driver action)\n", __func__);
   } else if (is20) {
      DebugPrintf("%s: using the WDDM 2.0 DDI device funcs table "
                  "(five signature groups use 2.0 adapters)\n", __func__);
   } else if (is13) {
      /* D11-OPT：1.3 表前部 155 项
       * 与 11.1 表同名同序（FillDeviceFuncs11_1 填），尾部 9 项里 7 个平铺
       * 入口已接上、两个标记入口不做事，两个槽换签名（DeviceFuncsWddm.cpp）。 */
      DebugPrintf("%s: using the WDDM 1.3 DDI device funcs table (155 shared "
                  "entries + 9 new slots: tiled entries implemented, markers "
                  "no-op; CheckMultisampleQualityLevels has the 1.3 signature)\n",
                  __func__);
   } else if (is11_x) {
      /* 155 项里只有 pfnResetPrimitiveID / pfnSetVertexPipelineOutput 两项留空，
       * 10.x 路径同样不填。 */
      DebugPrintf("%s: using the D3D11.1 DDI device funcs table (deferred context and "
                  "command list entries are reject stubs, 2 tail entries stay NULL as in "
                  "10.x)\n", __func__);
   }

   /* 等级行：等级名与数值都写，名字表没覆盖的取值不丢信息；11_1 也在表里
    *（3 → "11_1"）。第二段起每次 CreateDevice 都写，来源写两个关闭开关与测试
    * 开关的判定（default = 六处都没命中；测试开关开着且没有更低的关闭开关时写
    * 测试开关）。 */
   const bool fl11_on = pAdapter->fl11_test;
   const unsigned level_source = pAdapter->level_source;
   const d3d10umd_flcheck::Mode fl_mode = pAdapter->level.mode;
   DebugPrintf("%s: device pipeline level %s (%u, Flags=0x%08x, source %s)\n",
               __func__,
               d3d10umd_policy::Fl3DPipelineLevelName(pipeline_level),
               pipeline_level, pCreateData->Flags,
               d3d10umd_fllevel_source_name(level_source, fl11_on));
   /* 运行时选的 11_x 档高于 GetCaps 报过的档：报的能力不覆盖它，写原因拒绝。9_x 与
    * 12_x 的枚举值比 11_1 大，只比 11_0 与 11_1 两档（FlLimitCheck.h 的
    * NeedsFullCheck）。 */
   if (d3d10umd_flcheck::NeedsFullCheck(pipeline_level) &&
       pipeline_level > pAdapter->level.reported) {
      DebugPrintf("%s: REJECT device=%p pipeline level %s (%u, Flags=0x%08x) is above the "
                  "reported level %s (%u): GetCaps did not report it (precheck %s, source %s)\n",
                  __func__, (void *)pCreateData->hDrvDevice.pDrvPrivate,
                  d3d10umd_policy::Fl3DPipelineLevelName(pipeline_level), pipeline_level,
                  pCreateData->Flags,
                  d3d10umd_policy::Fl3DPipelineLevelName(pAdapter->level.reported),
                  pAdapter->level.reported,
                  d3d10umd_policy::Fl3DPipelineLevelName(pAdapter->level.precheck),
                  d3d10umd_fllevel_source_name(level_source, fl11_on));
      return E_FAIL;
   }

   Device *pDevice = CastDevice(pCreateData->hDrvDevice);
   memset(pDevice, 0, sizeof *pDevice);
   /* 设备锁先建。CreateDevice 回失败时设备没有建成，运行时不调 DestroyDevice，
    * 随后释放或复用 hDrvDevice 的内存；所以下面每个失败出口都要自己删除这把锁
    * （lock.Fini），不留下指向已释放内存的临界区。 */
   pDevice->lock.Init();
   /* 11.x 设备的 fl101 也置 TRUE（功能等级仍 10_1，格式问答与 MSAA 的口径同
    * 10.1 设备，State.h）；d3d11 记接口家族。 */
   pDevice->fl101 = is10_1 || is11_x;
   pDevice->d3d11 = is11_x;
   pDevice->pipeline_level = pipeline_level;   /* D11：Flags 里的档 */
   pDevice->screen_kind = pAdapter->screen_kind;
   pDevice->ddi_limit = (unsigned)ddi_limit;
   pDevice->raster_cb_data[0] = 1;   /* 还没绑渲染目标：按单采样 */

   /* 屏随设备建（OpenAdapter 不建屏）。运行时信息：hRTAdapter /
    * AdapterCallbacks 是 OpenAdapter 存下的，hRTDevice / pKTCallbacks 是本次
    * CreateDevice 给的；同进程多设备各建各的屏。xctx 只存回调表指针、设备
    * 存活期间一直用，而运行时的表活多久文档没写：先拷进 Device 再传副本。 */
   pDevice->KTCallbacks = *pCreateData->pKTCallbacks;
   void *screen_cookie = NULL;
   struct pipe_screen *screen = d3d10_create_device_screen(
         pAdapter->hRTAdapter, &pAdapter->AdapterCallbacks,
         (void *)pCreateData->hRTDevice.handle, &pDevice->KTCallbacks,
         false /* 用运行时的着色器缓存，不打开盘上缓存 */, &screen_cookie);
   if (!screen) {
      /* E_FAIL：无法创建屏 = 适配器 / KMD 级失败（回调缺、escape 拒、driconf
       * 或建屏败），照拒不可用适配器的既有口径，非内存不够 */
      DebugPrintf("%s: d3d10_create_device_screen failed\n", __func__);
      pDevice->lock.Fini();
      return E_FAIL;
   }
   pDevice->screen = screen;
   pDevice->screen_cookie = screen_cookie;

   /* panfrost 阻塞读映射的分段等待行（"read-back map CPU wait still pending /
    * reached"）写进本进程的用户态驱动日志（关键行）。进程级，每建一个硬件设备
    * 交一次同一个函数，没有副作用。声明与接收函数只在呈现套件档编入，软件档没有这种等待 */
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
   if (screen_cookie)
      panfrost_set_map_wait_sink(DeviceMapWaitSink);
#endif

   /* D11-FL-LIMIT：第二段起整套核对也覆盖缺省模式。条件不再是功能等级测试
    * 开关，而是自查模式不是 OFF（预核到 11_x：硬件屏、D3D11.1 接口开、几何
    * 着色器开、进程缓存没有降档），且运行时选中的等级是 11_0 或 11_1。
    * 测试模式（RK_UMD_FL11=1）照报照建：-cs、-uav、-pipe 在没有外壳与域阶段
    * 时也要 11_x 设备，核对结论只写日志与缓存。缺省模式下这一档的整套核对不
    * 过时 CreateDevice 返回 E_FAIL 并写原因（对象、项名、要求值、实际值）。
    * 每进程第一次核对写一行快照与每档一行结论；之后的设备只在最高通过档变化时
    * 写一行。缓存用原子量（d3d10umd_flcheck_*，X3Smoke.cpp）；先写缓存再判
    * 拒绝，同一进程随后再建时预核已降到通过的档。 */
   if (fl_mode != d3d10umd_flcheck::MODE_OFF &&
       d3d10umd_flcheck::NeedsFullCheck(pipeline_level)) {
      static volatile LONG flcheck_logged;
      d3d10umd_flcheck::ScreenSnapshot snapshot;
      d3d10umd_flcheck::LevelCheck checks[2];

      FillFlLimitSnapshot(screen, screen_cookie != NULL, &snapshot);
      d3d10umd_flcheck::CheckAllLevels(snapshot, checks);

      const unsigned highest = d3d10umd_flcheck::HighestPassed(checks);
      const unsigned cached = d3d10umd_flcheck_cached_passed();

      if (InterlockedExchange(&flcheck_logged, 1) == 0) {
         LogFlLimitSnapshot(snapshot);
         LogFlLimitLevel(checks[0]);
         LogFlLimitLevel(checks[1]);
      } else if (highest != cached) {
         DebugPrintf("%s: flcheck: highest passed level %s -> %s\n", __func__,
                     d3d10umd_policy::Fl3DPipelineLevelName(cached),
                     d3d10umd_policy::Fl3DPipelineLevelName(highest));
      }
      d3d10umd_flcheck_note_passed(highest);

      const d3d10umd_flcheck::LevelCheck &selected =
         pipeline_level == d3d10umd_flcheck::LEVEL_11_1 ? checks[1] : checks[0];

      if (d3d10umd_flcheck::BuildVerdictFor(fl_mode, selected) ==
          d3d10umd_flcheck::BUILD_REFUSED) {
         /* 拒绝要写原因：对象是设备与运行时选中的档，项名与字段取自整套核对
          * 的第一条不满足项，另写阶段、要求值与实际值。同一原因第一次写全，
          * 之后按采样口径带次数（d3d10umd_log_slot 的计数器）。 */
         static LONG last_key = -1;
         static unsigned repeat_cnt;
         const LONG key =
            (LONG)((pipeline_level << 16) | (unsigned)selected.item);
         const LONG prev = InterlockedExchange(&last_key, key);

         if (prev != key) {
            DebugPrintf("%s: REJECT device pipeline level %s (%u): item=%s "
                        "subject=%s stage=%s required=%u actual=%u (default "
                        "mode, the full check for this level failed; close "
                        "switches fall back to 10_1 or 11_0)\n", __func__,
                        d3d10umd_policy::Fl3DPipelineLevelName(pipeline_level),
                        pipeline_level,
                        d3d10umd_flcheck::ItemName(
                           (d3d10umd_flcheck::Item)selected.item),
                        selected.subject ? selected.subject : "-",
                        selected.stage == d3d10umd_flcheck::STAGE_NONE
                           ? "-"
                           : d3d10umd_flcheck::StageName(selected.stage),
                        selected.required, selected.actual);
         } else if (d3d10umd_log_slot(&repeat_cnt)) {
            DebugPrintf("%s: REJECT device pipeline level %s (%u) again for "
                        "the same reason (#%u)\n", __func__,
                        d3d10umd_policy::Fl3DPipelineLevelName(pipeline_level),
                        pipeline_level, repeat_cnt);
         }
         d3d10_destroy_device_screen(screen, screen_cookie);
         pDevice->lock.Fini();
         return E_FAIL;
      }
   }

   struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
   if (!pipe) {
      /* E_OUTOFMEMORY：context_create 只以 NULL 报失败（分组 / tiler heap /
       * 分配都折成 NULL），MSDN 列它为 CreateDevice 合法返回值 */
      DebugPrintf("%s: context_create failed\n", __func__);
      d3d10_destroy_device_screen(screen, screen_cookie);
      pDevice->lock.Fini();
      return E_OUTOFMEMORY;
   }
   pDevice->pipe = pipe;
   pDevice->cso = cso_create_context(pipe, CSO_NO_VBUF);
   if (!pDevice->cso) {
      /* E_OUTOFMEMORY：CSO 上下文只以 NULL 报分配失败，与 context_create 同一
       * 返回值（MSDN 列它为 CreateDevice 的合法返回值）。设备没有建成，运行时
       * 不调 DestroyDevice，所以按建的逆序拆到锁：pipe 之前没有别的对象。 */
      DebugPrintf("%s: cso_create_context failed (pipe=%p screen=%p pipe_kind=%s)\n",
                  __func__, (void *)pipe, (void *)screen,
                  screen_cookie != NULL ? "panfrost" : "software");
      pipe->destroy(pipe);
      d3d10_destroy_device_screen(screen, screen_cookie);
      pDevice->lock.Fini();
      return E_OUTOFMEMORY;
   }

   pDevice->empty_vs = CreateEmptyShader(pDevice, MESA_SHADER_VERTEX);
   pDevice->empty_fs = CreateEmptyShader(pDevice, MESA_SHADER_FRAGMENT);
   if (!pDevice->empty_vs || !pDevice->empty_fs) {
      /* 空着色器无法创建：绑上去之前就判，原因行写哪一个失败与两者的取值。按建的
       * 逆序拆：已建的空着色器 → CSO 上下文 → pipe → 屏 → 设备锁。 */
      DebugPrintf("%s: CreateEmptyShader failed (%s=%p %s=%p), nothing was bound\n",
                  __func__,
                  pDevice->empty_vs ? "vertex ok" : "vertex failed",
                  pDevice->empty_vs,
                  pDevice->empty_fs ? "fragment ok" : "fragment failed",
                  pDevice->empty_fs);
      if (pDevice->empty_vs)
         pipe->delete_vs_state(pipe, pDevice->empty_vs);
      if (pDevice->empty_fs)
         pipe->delete_fs_state(pipe, pDevice->empty_fs);
      cso_destroy_context(pDevice->cso);
      pipe->destroy(pipe);
      d3d10_destroy_device_screen(screen, screen_cookie);
      pDevice->lock.Fini();
      return E_OUTOFMEMORY;
   }

   pipe->bind_vs_state(pipe, pDevice->empty_vs);
   pipe->bind_fs_state(pipe, pDevice->empty_fs);

   /* IA 的初始状态要让驱动在第一次 Draw 前就拿到 vertex elements 与 vertex
    * buffers（st/mesa 也总会绑）：
    * - 没有 input layout 时 update_velems 绑 0 元素的 velems——panfrost 每次
    *   绘制都解引用 ctx->vertex（pan_cmdstream.c 的 panfrost_emit_vertex_data、
    *   pan_cmdstream.h 的 VS 资源表），只靠 SV_VertexID 的绘制不能留 NULL；
    * - 未绑的 VB 槽填全零 buffer（stride 0，读出来是 0），不填静态 user 指针：
    *   后者只在驱动报 caps.user_vertex_buffers 时合法（softpipe / llvmpipe 报，
    *   panfrost 不报，panfrost_emit_vertex_buffers 会把它当 resource 解引用）。
    *   4096 B 盖住 2047 的元素偏移上限 + 16 B。 */
   {
      static const uint8_t zeros[4096] = {0};
      pDevice->null_vb = pipe_buffer_create(screen, PIPE_BIND_VERTEX_BUFFER,
                                            PIPE_USAGE_IMMUTABLE, sizeof zeros);
      if (pDevice->null_vb) /* 无法创建就留空槽（resource NULL，驱动不当它绑定） */
         pipe_buffer_write_nooverlap(pipe, pDevice->null_vb, 0, sizeof zeros, zeros);
      for (unsigned i = 0; i < PIPE_MAX_ATTRIBS; ++i)
         pipe_resource_reference(&pDevice->vertex_buffers[i].buffer.resource,
                                 pDevice->null_vb);
      pDevice->velems_changed = TRUE;
      pDevice->vbuffers_changed = TRUE;
   }

   pDevice->max_dual_source_render_targets =
         screen->caps.max_dual_source_render_targets;

   pDevice->hRTCoreLayer = pCreateData->hRTCoreLayer;
   pDevice->hDevice = (HANDLE)pCreateData->hRTDevice.handle;
   pDevice->UMCallbacks = *pCreateData->pUMCallbacks;
   /* 2.x 设备的 SetError 来自各档的核心层回调；三个结构的前部同序，取同一个
    * 成员即可。 */
   if (pWddm20UMCallbacks)
      pDevice->UMCallbacks.pfnSetErrorCb = pWddm20UMCallbacks->pfnSetErrorCb;
#if D3D11DDI_MINOR_HEADER_VERSION >= 11
   if (pWddm22UMCallbacks) {
      pDevice->UMCallbacks.pfnSetErrorCb = pWddm22UMCallbacks->pfnSetErrorCb;
      /* D11-OPT-CACHE：会话入口用这两项延长 / 放开运行时缓存的寿命。2.2 的
       * 早期构建号可能给空，ShaderCache.cpp 按空处理。 */
      pDevice->pfnShaderCacheAddRefCb =
         pWddm22UMCallbacks->pfnShaderCacheAddRefCb;
      pDevice->pfnShaderCacheReleaseCb =
         pWddm22UMCallbacks->pfnShaderCacheReleaseCb;
      pDevice->pfnShaderCacheGetValueCb =
         pWddm22UMCallbacks->pfnShaderCacheGetValueCb;
      pDevice->pfnShaderCacheStoreValueCb =
         pWddm22UMCallbacks->pfnShaderCacheStoreValueCb;
   }
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 15
   if (pWddm26UMCallbacks) {
      pDevice->UMCallbacks.pfnSetErrorCb = pWddm26UMCallbacks->pfnSetErrorCb;
      /* 2.6 的核心层回调结构在 2.2 的前部之后追加扫描输出查询，着色器缓存的
       * 两项在同一偏移，照取。 */
      pDevice->pfnShaderCacheAddRefCb =
         pWddm26UMCallbacks->pfnShaderCacheAddRefCb;
      pDevice->pfnShaderCacheReleaseCb =
         pWddm26UMCallbacks->pfnShaderCacheReleaseCb;
      pDevice->pfnShaderCacheGetValueCb =
         pWddm26UMCallbacks->pfnShaderCacheGetValueCb;
      pDevice->pfnShaderCacheStoreValueCb =
         pWddm26UMCallbacks->pfnShaderCacheStoreValueCb;
   }
#endif
   pDevice->pDXGIBaseCallbacks = pCreateData->DXGIBaseDDI.pDXGIBaseCallbacks;

   pDevice->draw_so_target = NULL;

   if (0) {
      DebugPrintf("pDevice = %p\n", pDevice);
   }

   st_debug_parse();

   /*
    * Fill in the D3D10 DDI functions
    */
   if (is26) {
      FillDeviceFuncsWddm2_6(pCreateData);
   } else if (is22) {
      FillDeviceFuncsWddm2_2(pCreateData);
   } else if (is21) {
      FillDeviceFuncsWddm2_1(pCreateData);
   } else if (is20) {
      FillDeviceFuncsWddm2_0(pCreateData);
   } else if (is13) {
      /* D11-OPT：1.3 接口的表（前部调 FillDeviceFuncs11_1，尾部 9 项
       * 与两个换签名的槽由 DeviceFuncsWddm.cpp 补上）。 */
      FillDeviceFuncsWddm1_3(pCreateData);
   } else if (is11_x) {
      /* 11.0 / 11.1 接口不走下面的 10.0 填表——pDeviceFuncs 与
       * p11_1DeviceFuncs 是同一块内存（D3D10DDIARG_CREATEDEVICE 的 union），
       * 按 10.0 表填会把旧签名的函数写进 11.1 表里签名不同的槽。 */
      FillDeviceFuncs11_1(pCreateData);
   } else {
      D3D10DDI_DEVICEFUNCS *pDeviceFuncs = pCreateData->pDeviceFuncs;
      pDeviceFuncs->pfnDefaultConstantBufferUpdateSubresourceUP = ResourceUpdateSubResourceUP;
      pDeviceFuncs->pfnVsSetConstantBuffers = VsSetConstantBuffers;
      pDeviceFuncs->pfnPsSetShaderResources = PsSetShaderResources;
      pDeviceFuncs->pfnPsSetShader = PsSetShader;
      pDeviceFuncs->pfnPsSetSamplers = PsSetSamplers;
      pDeviceFuncs->pfnVsSetShader = VsSetShader;
      pDeviceFuncs->pfnDrawIndexed = DrawIndexed;
      pDeviceFuncs->pfnDraw = Draw;
      pDeviceFuncs->pfnDynamicIABufferMapNoOverwrite = ResourceMap;
      pDeviceFuncs->pfnDynamicIABufferUnmap = ResourceUnmap;
      pDeviceFuncs->pfnDynamicConstantBufferMapDiscard = ResourceMap;
      pDeviceFuncs->pfnDynamicIABufferMapDiscard = ResourceMap;
      pDeviceFuncs->pfnDynamicConstantBufferUnmap = ResourceUnmap;
      pDeviceFuncs->pfnPsSetConstantBuffers = PsSetConstantBuffers;
      pDeviceFuncs->pfnIaSetInputLayout = IaSetInputLayout;
      pDeviceFuncs->pfnIaSetVertexBuffers = IaSetVertexBuffers;
      pDeviceFuncs->pfnIaSetIndexBuffer = IaSetIndexBuffer;
      pDeviceFuncs->pfnDrawIndexedInstanced = DrawIndexedInstanced;
      pDeviceFuncs->pfnDrawInstanced = DrawInstanced;
      pDeviceFuncs->pfnDynamicResourceMapDiscard = ResourceMap;
      pDeviceFuncs->pfnDynamicResourceUnmap = ResourceUnmap;
      pDeviceFuncs->pfnGsSetConstantBuffers = GsSetConstantBuffers;
      pDeviceFuncs->pfnGsSetShader = GsSetShader;
      pDeviceFuncs->pfnIaSetTopology = IaSetTopology;
      pDeviceFuncs->pfnStagingResourceMap = ResourceMap;
      pDeviceFuncs->pfnStagingResourceUnmap = ResourceUnmap;
      pDeviceFuncs->pfnVsSetShaderResources = VsSetShaderResources;
      pDeviceFuncs->pfnVsSetSamplers = VsSetSamplers;
      pDeviceFuncs->pfnGsSetShaderResources = GsSetShaderResources;
      pDeviceFuncs->pfnGsSetSamplers = GsSetSamplers;
      pDeviceFuncs->pfnSetRenderTargets = SetRenderTargets;
      pDeviceFuncs->pfnShaderResourceViewReadAfterWriteHazard = ShaderResourceViewReadAfterWriteHazard;
      pDeviceFuncs->pfnResourceReadAfterWriteHazard = ResourceReadAfterWriteHazard;
      pDeviceFuncs->pfnSetBlendState = SetBlendState;
      pDeviceFuncs->pfnSetDepthStencilState = SetDepthStencilState;
      pDeviceFuncs->pfnSetRasterizerState = SetRasterizerState;
      pDeviceFuncs->pfnQueryEnd = QueryEnd;
      pDeviceFuncs->pfnQueryBegin = QueryBegin;
      pDeviceFuncs->pfnResourceCopyRegion = ResourceCopyRegion;
      pDeviceFuncs->pfnResourceUpdateSubresourceUP = ResourceUpdateSubResourceUP;
      pDeviceFuncs->pfnSoSetTargets = SoSetTargets;
      pDeviceFuncs->pfnDrawAuto = DrawAuto;
      pDeviceFuncs->pfnSetViewports = SetViewports;
      pDeviceFuncs->pfnSetScissorRects = SetScissorRects;
      pDeviceFuncs->pfnClearRenderTargetView = ClearRenderTargetView;
      pDeviceFuncs->pfnClearDepthStencilView = ClearDepthStencilView;
      pDeviceFuncs->pfnSetPredication = SetPredication;
      pDeviceFuncs->pfnQueryGetData = QueryGetData;
      pDeviceFuncs->pfnFlush = Flush;
      pDeviceFuncs->pfnGenMips = GenMips;
      pDeviceFuncs->pfnResourceCopy = ResourceCopy;
      pDeviceFuncs->pfnResourceResolveSubresource = ResourceResolveSubResource;
      pDeviceFuncs->pfnResourceMap = ResourceMap;
      pDeviceFuncs->pfnResourceUnmap = ResourceUnmap;
      pDeviceFuncs->pfnResourceIsStagingBusy = ResourceIsStagingBusy;
      pDeviceFuncs->pfnRelocateDeviceFuncs = RelocateDeviceFuncs;
      pDeviceFuncs->pfnCalcPrivateResourceSize = CalcPrivateResourceSize;
      pDeviceFuncs->pfnCalcPrivateOpenedResourceSize = CalcPrivateOpenedResourceSize;
      pDeviceFuncs->pfnCreateResource = CreateResource;
      pDeviceFuncs->pfnOpenResource = OpenResource;
      pDeviceFuncs->pfnDestroyResource = DestroyResource;
      pDeviceFuncs->pfnCalcPrivateShaderResourceViewSize = CalcPrivateShaderResourceViewSize;
      pDeviceFuncs->pfnCreateShaderResourceView = CreateShaderResourceView;
      pDeviceFuncs->pfnDestroyShaderResourceView = DestroyShaderResourceView;
      pDeviceFuncs->pfnCalcPrivateRenderTargetViewSize = CalcPrivateRenderTargetViewSize;
      pDeviceFuncs->pfnCreateRenderTargetView = CreateRenderTargetView;
      pDeviceFuncs->pfnDestroyRenderTargetView = DestroyRenderTargetView;
      pDeviceFuncs->pfnCalcPrivateDepthStencilViewSize = CalcPrivateDepthStencilViewSize;
      pDeviceFuncs->pfnCreateDepthStencilView = CreateDepthStencilView;
      pDeviceFuncs->pfnDestroyDepthStencilView = DestroyDepthStencilView;
      pDeviceFuncs->pfnCalcPrivateElementLayoutSize = CalcPrivateElementLayoutSize;
      pDeviceFuncs->pfnCreateElementLayout = CreateElementLayout;
      pDeviceFuncs->pfnDestroyElementLayout = DestroyElementLayout;
      pDeviceFuncs->pfnCalcPrivateBlendStateSize = CalcPrivateBlendStateSize;
      pDeviceFuncs->pfnCreateBlendState = CreateBlendState;
      pDeviceFuncs->pfnDestroyBlendState = DestroyBlendState;
      pDeviceFuncs->pfnCalcPrivateDepthStencilStateSize = CalcPrivateDepthStencilStateSize;
      pDeviceFuncs->pfnCreateDepthStencilState = CreateDepthStencilState;
      pDeviceFuncs->pfnDestroyDepthStencilState = DestroyDepthStencilState;
      pDeviceFuncs->pfnCalcPrivateRasterizerStateSize = CalcPrivateRasterizerStateSize;
      pDeviceFuncs->pfnCreateRasterizerState = CreateRasterizerState;
      pDeviceFuncs->pfnDestroyRasterizerState = DestroyRasterizerState;
      pDeviceFuncs->pfnCalcPrivateShaderSize = CalcPrivateShaderSize;
      pDeviceFuncs->pfnCreateVertexShader = CreateVertexShader;
      pDeviceFuncs->pfnCreateGeometryShader = CreateGeometryShader;
      pDeviceFuncs->pfnCreatePixelShader = CreatePixelShader;
      pDeviceFuncs->pfnCalcPrivateGeometryShaderWithStreamOutput = CalcPrivateGeometryShaderWithStreamOutput;
      pDeviceFuncs->pfnCreateGeometryShaderWithStreamOutput = CreateGeometryShaderWithStreamOutput;
      pDeviceFuncs->pfnDestroyShader = DestroyShader;
      pDeviceFuncs->pfnCalcPrivateSamplerSize = CalcPrivateSamplerSize;
      pDeviceFuncs->pfnCreateSampler = CreateSampler;
      pDeviceFuncs->pfnDestroySampler = DestroySampler;
      pDeviceFuncs->pfnCalcPrivateQuerySize = CalcPrivateQuerySize;
      pDeviceFuncs->pfnCreateQuery = CreateQuery;
      pDeviceFuncs->pfnDestroyQuery = DestroyQuery;
      pDeviceFuncs->pfnCheckFormatSupport = CheckFormatSupport;
      pDeviceFuncs->pfnCheckMultisampleQualityLevels = CheckMultisampleQualityLevels;
      pDeviceFuncs->pfnCheckCounterInfo = CheckCounterInfo;
      pDeviceFuncs->pfnCheckCounter = CheckCounter;
      pDeviceFuncs->pfnDestroyDevice = DestroyDevice;
      pDeviceFuncs->pfnSetTextFilterSize = SetTextFilterSize;
      /* 10.1 函数表与 10.0 逐项同序（d3d10umddi.h 的两张表只差四个入口
       * 的签名——SRV 描述带立方体数组、混合描述逐 RT——外加末尾的 ResourceConvert /
       * ResourceConvertRegion），上面按 10.0 填好的项照用，这里换掉不同的几项。 */
      if (is10_1) {
         D3D10_1DDI_DEVICEFUNCS *p10_1DeviceFuncs = pCreateData->p10_1DeviceFuncs;
         p10_1DeviceFuncs->pfnRelocateDeviceFuncs = RelocateDeviceFuncs1;
         p10_1DeviceFuncs->pfnCalcPrivateShaderResourceViewSize = CalcPrivateShaderResourceViewSize1;
         p10_1DeviceFuncs->pfnCreateShaderResourceView = CreateShaderResourceView1;
         p10_1DeviceFuncs->pfnCalcPrivateBlendStateSize = CalcPrivateBlendStateSize1;
         p10_1DeviceFuncs->pfnCreateBlendState = CreateBlendState1;
         p10_1DeviceFuncs->pfnResourceConvert = ResourceCopy;
         p10_1DeviceFuncs->pfnResourceConvertRegion = ResourceCopyRegion;
      }
   }

   /* 装加锁的转发（DeviceLock.h）：整表填完之后装一次。各档填表函数互相调用
    * （2.6 → 2.2 → 2.1 → 2.0 → 1.3 → 11.1），在填表函数内部装会把已经换上的
    * 转发再拷进原表副本，重放时自己调自己。开关关或带单线程标志时不装，
    * 表里直接是原实现，与没有这套能力时逐项相同。 */
   pDevice->locks_installed = d3d10umd_device_locks_install(pCreateData, pDevice);

   /* DXGI 基础函数表：按 WDK 的 IS_DXGI1_x_BASE_FUNCTIONS 判出的版本整张填一次
    * （DxgiFns.cpp 的 FillDxgiBaseFunctions）。呈现入口按表版本判 pDXGIContext 的
    * 形态，按接口值判 DXGI 回调表末尾的两项能不能读。 */
   pDevice->dxgi_table = FillDxgiBaseFunctions(pCreateData);
   pDevice->ddi_interface = pCreateData->Interface;

   /* panfrost 屏且接口 11.1 及以上才建 VideoDevice 并交出视频子对象入口——
    * 只记适配器与本次的屏 / pipe，不建视频上下文（第一次建解码器时才建）。
    * 软件屏（screen_cookie 为 NULL）与 10.x / 11.0 接口不写入口：
    * ppfnRetrieveSubObject 保持运行时自己放的 NULL，行为与没有视频接口相同。
    * 建不起 VideoDevice 同样不写入口，运行时退回没有视频接口（原因行由
    * CreateVideoDevice 写）。 */
   if (pDevice->screen_cookie != NULL &&
       pCreateData->Interface >= D3D11_1_DDI_INTERFACE_VERSION) {
      VideoDevice *vid = CreateVideoDevice(pDevice, pAdapter);
      if (vid != NULL) {
         pDevice->video = vid;
         if (pCreateData->ppfnRetrieveSubObject != NULL) {
            *pCreateData->ppfnRetrieveSubObject = VideoRetrieveSubObject;
         }
         DebugPrintf("%s: video sub-object entry handed out (Interface=0x%x, "
                     "sub-object ids 2/3/5/6/7)\n", __func__,
                     pCreateData->Interface);
      }
   }

   /* 把本设备记进呈现拷贝程序的表（懒建与登记在第一次要用时做）。
    * PC 上的测试路径：RK_D3D10_FAKE_SCREEN=pan10 时在这里主动走一次建与登记——
    * PC 的软屏无法创建拷贝程序，于是 PC 也能复现"整进程退返回 GDI 读回"这一支
    * （原因行由 PresentKit_Create 写）。开发板由交帧选路触发，不设这个变量。 */
   {
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
      d3d10umd_present_kit_note_device(pDevice, pAdapter->hRTAdapter);

      if (pDevice->screen_kind == d3d10umd_policy::SCREEN_KIND_PAN10_EMULATION) {
         (void)d3d10umd_present_kit(pDevice);
      }
#endif
   }

   /* 硬件档（panfrost 屏）返回 S_OK，让 DXGI 走共享资源呈现路径与 DWM 通信——
    * learn "Supporting the DXGI DDI"：只有"不支持与 Direct3D 9 DDI 共享硬件"
    * 的软件光栅驱动才必须返回 DXGI_STATUS_NO_REDIRECTION；本驱动是硬件驱动，
    * 共享资源、PresentCb、Rotate 真轮换、共享同步都已就位，dwm 收到 S_OK 不
    * 改变 PresentCb 的行为。
    * 软件档（RK_D3D10_SW=1 / PC 上无 panfrost）没有共享路径，维持 NO_REDIRECTION：
    * 它的 _Present 靠 flush_frontbuffer 的 GDI 显示目标出图，行为不变。 */
   if (pDevice->screen_cookie) {
      return S_OK;
   }
   // Tell DXGI to not use the shared resource presentation path when
   // communicating with DWM:
   // http://msdn.microsoft.com/en-us/library/windows/hardware/ff569887(v=vs.85).aspx
   return DXGI_STATUS_NO_REDIRECTION;
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyDevice --
 *
 *    The DestroyDevice function destroys a graphics context.
 *
 * ----------------------------------------------------------------------
 */

/* 最近一次格式问答（CheckFormatSupport / CheckMultisampleQualityLevels），
 * 10.1 设备被运行时判失败时写进退路那一行，关键行模式下也能看到它卡在哪个
 * 格式上。进程内共享，竞争无害（只是诊断）。 */
static volatile LONG last_fmt_query_kind;      /* 0 = 没有，1 = CheckFormatSupport，2 = CMSQL */
static volatile LONG last_fmt_query_format;
static volatile LONG last_fmt_query_samples;
static volatile LONG last_fmt_query_answer;

static void
NoteFormatQuery(LONG kind, DXGI_FORMAT Format, UINT samples, UINT answer)
{
   last_fmt_query_format = (LONG)Format;
   last_fmt_query_samples = (LONG)samples;
   last_fmt_query_answer = (LONG)answer;
   last_fmt_query_kind = kind;
}

/* 见 State.h。10.1 设备建第一个对象 = 运行时的格式核对过了、认下了这台
 * 设备；每进程打一次关键行，开发板用它判"10.1 真的成了"（CreateDevice 那行
 * 在被拒时也会打，不能当判据）。
 * 11.x 接口的设备同判（fl101 也为 TRUE），行首与设备名按接口家族写——
 * 开发板判据"运行时认下"看这一行。 */
void
DeviceNoteObjectCreated(Device *pDevice)
{
   static LONG accepted_logged;
   if (pDevice->created_objects++ == 0 && pDevice->fl101 &&
       InterlockedExchange(&accepted_logged, 1) == 0) {
      if (pDevice->d3d11) {
         DebugPrintf("d3d11: runtime accepted the D3D11.1 DDI device (FL %s) (first state "
                     "object / resource created after the format checks)\n",
                     d3d10umd_policy::Fl3DPipelineLevelName(pDevice->pipeline_level));
      } else {
         DebugPrintf("fl101: runtime accepted the FL 10_1 device (first state object / resource "
                     "created after the format checks)\n");
      }
      /* 运行时的格式问答到这里已经问完：这一段写的关键行最多（每个格式与采样档
       * 第一次的答复各一行），记下到此为止落盘的次数与用时，用来判建设备慢不慢在
       * 日志落盘上（Debug.cpp 文件头） */
      d3d10umd_log_flush_stats("after the runtime format checks");
   }
}

void APIENTRY
DestroyDevice(D3D10DDI_HDEVICE hDevice)   // IN
{
   unsigned i;

   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   /* D11-OPT-CACHE：放掉当前运行时着色器缓存会话的引用。运行时可能不单独调
    * SetShaderCacheSession(NULL)，收尾放在这里（ShaderCache.cpp）。 */
   ShaderCacheReleaseForDevice(pDevice);

   /* 视频子对象状态随设备拆（软件屏恒为 NULL，不做事）。
    * 放在 pipe 拆之前：视频上下文与解码器的收尾要在 pipe 还活着时先于 3D
    * 上下文释放。 */
   if (pDevice->video != NULL) {
      DestroyVideoDevice(pDevice->video);
      pDevice->video = NULL;
   }

   /* 退路：10.1 设备一个混合态 / 资源都没建就被销毁 = 运行时在建设备后的
    * 格式核对里判了驱动内部错误（0x887a0020）。本进程此后只报 10.0（下一次
    * OpenAdapter 起生效）：dwm 会关适配器重开，第二次就落到 FL 10_0，不再崩溃循环。
    * 11.x 设备同判（fl101 也为 TRUE）；退路一样经 fl101 生效——只报 10.0 时
    * 上报里也没有 11.x 项（SupportedDDIVersions），dwm 重开落到 10.0。 */
   if (pDevice->fl101 && pDevice->created_objects == 0) {
      char why[256];
      char dev[64];
      LONG kind = last_fmt_query_kind;
      DXGI_FORMAT fmt = (DXGI_FORMAT)last_fmt_query_format;
      if (pDevice->d3d11) {
         snprintf(dev, sizeof dev, "D3D11.1 DDI device (FL %s)",
                  d3d10umd_policy::Fl3DPipelineLevelName(pDevice->pipeline_level));
      } else {
         snprintf(dev, sizeof dev, "FL 10_1 device");
      }
      snprintf(why, sizeof why,
               "%s destroyed before any blend state or resource was created "
               "(runtime rejected it; last format query: %s fmt=%u %s samples=%u -> 0x%x)",
               dev,
               kind == 1 ? "CheckFormatSupport" : kind == 2 ? "CheckMultisampleQualityLevels" : "none",
               (unsigned)fmt, FormatToName(fmt), (unsigned)last_fmt_query_samples,
               (unsigned)last_fmt_query_answer);
      d3d10umd_fl101_note_rejected(why);
   }

   /* 本设备销毁时打一行 GPU 交帧各原因的总数（口径同上，进程级） */
   d3d10umd_present_gpu_report_totals(__func__);

   /* 丢失后不再提交；拆屏仍然——csf_cleanup_context 的 Windows 分支对
    * -ENODEV 已容忍，之后新建的设备走全新 from_rt 路径，不受影响。 */
   if (!pDevice->DeviceLost) {
      pipe->flush(pipe, NULL, 0);
   }

   /* 拷贝程序的分配与那一页 VA 在这里收回（这一帧的作业已经冲过，此后没人再
    * 引用它）；内核里的登记随上下文销毁释放。 */
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
   d3d10umd_present_kit_destroy(pDevice);
#endif

   /* 多采样呈现的中转分配（DxgiFns.cpp 的 PresentResolve）：放掉这份线性
    * 纹理就会按分配句柄销毁那段设备分配。放在拆 pipe 之前。 */
   if (pDevice->present_resolve) {
      pipe_resource_reference(&pDevice->present_resolve, NULL);
      pDevice->present_resolve_allocation = 0;
   }

   for (i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
      pipe_so_target_reference(&pDevice->so_targets[i], NULL);
   }
   if (pDevice->draw_so_target) {
      pipe_so_target_reference(&pDevice->draw_so_target, NULL);
   }

   pipe->bind_fs_state(pipe, NULL);
   pipe->bind_vs_state(pipe, NULL);
   cso_destroy_context(pDevice->cso);

   DeleteEmptyShader(pDevice, MESA_SHADER_FRAGMENT, pDevice->empty_fs);
   DeleteEmptyShader(pDevice, MESA_SHADER_VERTEX, pDevice->empty_vs);

   util_unreference_framebuffer_state(&pDevice->fb);

   for (i = 0; i < PIPE_MAX_ATTRIBS; ++i) {
      if (!pDevice->vertex_buffers[i].is_user_buffer) {
         pipe_resource_reference(&pDevice->vertex_buffers[i].buffer.resource, NULL);
      }
   }
   pipe_resource_reference(&pDevice->null_vb, NULL);

   pipe_resource_reference(&pDevice->index_buffer, NULL);

   /* cso_destroy_context（经 cso_unbind_context）已对屏报的每个阶段清掉采样器、
    * 采样视图、着色器缓冲、着色器图像与常量缓冲；屏不报的阶段它跳过
    *（cso_context.c 按 shader_caps[].max_instructions 判几何与外壳、域阶段）。
    * 本前端在屏不报这些阶段时仍把运行时给的采样视图与常量缓冲交给 pipe
    *（HsSetShaderResources、DsSetConstantBuffers 等），而 pipe->destroy 不放这些
    * 引用，所以这里按 cso 的同一条件补清这几个阶段。 */
   {
      static const mesa_shader_stage skipped_by_cso[] = {
         MESA_SHADER_GEOMETRY, MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
      };
      static struct pipe_sampler_view *no_views[PIPE_MAX_SHADER_SAMPLER_VIEWS];
      struct pipe_screen *screen = pipe->screen;

      for (i = 0; i < ARRAY_SIZE(skipped_by_cso); ++i) {
         const mesa_shader_stage sh = skipped_by_cso[i];
         /* 外壳与域两阶段同按 TESS_CTRL 判，与 cso 的 has_tessellation 相同 */
         const mesa_shader_stage cap_sh =
            sh == MESA_SHADER_TESS_EVAL ? MESA_SHADER_TESS_CTRL : sh;

         if (screen->shader_caps[cap_sh].max_instructions > 0)
            continue;
         pipe->set_sampler_views(pipe, sh, 0, 0, PIPE_MAX_SHADER_SAMPLER_VIEWS, no_views);
         for (unsigned cb = 0; cb < PIPE_MAX_CONSTANT_BUFFERS; ++cb)
            pipe->set_constant_buffer(pipe, sh, cb, NULL);
      }
   }

   pipe->destroy(pipe);

   /* 按建的反序拆干净——pipe（上面）→ screen → cookie；panfrost 版的 cookie
    * 收尾次序见 d3d10_panfrost_destroy_device_screen。 */
   d3d10_destroy_device_screen(pDevice->screen, pDevice->screen_cookie);

   /* 锁在拆除的最后删。DestroyDevice 本身不加锁（运行时保证此时没有别的调用），
    * 设备级的状态都已经放掉。 */
   pDevice->lock.Fini();
}


/*
 * ----------------------------------------------------------------------
 *
 * RelocateDeviceFuncs --
 *
 *    The RelocateDeviceFuncs function notifies the user-mode
 *    display driver about the new location of the driver function table.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
RelocateDeviceFuncs(D3D10DDI_HDEVICE hDevice,                           // IN
                    __in struct D3D10DDI_DEVICEFUNCS *pDeviceFunctions) // IN
{
   LOG_ENTRYPOINT();

   /* 装了加锁的转发时，新位置上按原实现与转发重填；
    * 没装时驱动不存表指针，无事可做。 */
   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}


/*
 * ----------------------------------------------------------------------
 *
 * RelocateDeviceFuncs1 --
 *
 *    The RelocateDeviceFuncs1 function notifies the user-mode
 *    display driver about the new location of the driver function table.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
RelocateDeviceFuncs1(D3D10DDI_HDEVICE hDevice,                           // IN
                    __in struct D3D10_1DDI_DEVICEFUNCS *pDeviceFunctions) // IN
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}


/* 11.1 表的重定位通知：与上面两个同写法，装了加锁的转发时重填。 */
void APIENTRY
RelocateDeviceFuncs11_1(D3D10DDI_HDEVICE hDevice,                            // IN
                    __in struct D3D11_1DDI_DEVICEFUNCS *pDeviceFunctions)  // IN
{
   LOG_ENTRYPOINT();

   d3d10umd_device_locks_relocate(CastDevice(hDevice), pDeviceFunctions);
}


/*
 * ----------------------------------------------------------------------
 *
 * Flush --
 *
 *    The Flush function submits outstanding hardware commands that
 *    are in the hardware command buffer to the display miniport driver.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
Flush(D3D10DDI_HDEVICE hDevice)  // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;

   /* 丢失后不再提交（提交也只会被 -ENODEV 拒）；flush 后是检查点——提交失败时
    * panfrost 会查组状态置 reset_status（pan_csf.c 的
    * csf_check_ctx_state_and_reinit）；再查一次最后提交点的 fence（State.h
    * CheckDeviceLost 的 poll），补上 bo_wait 吞掉的 -ENODEV。 */
   if (!pDevice->DeviceLost) {
      pipe->flush(pipe, NULL, 0);
   }
   CheckDeviceLost(pDevice, "Flush", true);
}


/* 11.x 接口的 Flush（PFND3D11_1DDI_FLUSH，[SDK: um/d3d10umddi.h]）。
 * FlushFlags 目前只有 D3D11_1DDI_FLUSH_UNLESS_NO_COMMANDS（没事可冲就免了）；
 * 头文件约定不认识新位的驱动保守地照冲——本驱动没有判"没有命令"的路子，
 * 标志一律不读、照冲并返回 TRUE（写法对照 ref/virtio-win-mesa 的 Flush11_1，
 * 它同样忽略标志）。 */
static BOOL APIENTRY
Flush11_1(D3D10DDI_HDEVICE hDevice,   // IN
          UINT FlushFlags)            // IN
{
   (void)FlushFlags;
   Flush(hDevice);
   return TRUE;
}

BOOL APIENTRY
FlushWddm2_0(D3D10DDI_HDEVICE hDevice, UINT ContextType, UINT FlushFlags)
{
   LOG_ENTRYPOINT();
   (void)FlushFlags;
   /* ALL、3D、COMPUTE、COPY 都落在本设备唯一的 3D 上下文上，见 UmdPolicy.h 的
    * Wddm20ContextTypeServed。 */
   if (!d3d10umd_policy::Wddm20ContextTypeServed(ContextType)) {
      static unsigned reject_count = 0;
      if (d3d10umd_log_slot(&reject_count)) {
         DebugPrintf("%s #%u: REJECT object=%p field=ContextType value=0x%x: %s\n",
                     __func__, reject_count, hDevice.pDrvPrivate, ContextType,
                     d3d10umd_policy::Wddm20ContextTypeRejectReason(ContextType));
      }
      return FALSE;
   }

   Flush(hDevice);
   return TRUE;
}


/* 11.1 新增的丢弃提示（PFND3D11_1DDI_DISCARD，[SDK: um/d3d10umddi.h]；
 * 11.1 表的对应槽）。运行时声明"这些矩形 / 整张的内容之后不再读"
 *（DiscardResource / DiscardView 折到这里，HandleType 区分资源与视图）。
 * 丢弃是提示：内容本来就读不得，留着不清也一样满足规格——所以收下不做
 *（写法对照 ref/virtio-win-mesa 的 Discard11_1，它是空函数；本驱动按
 * "不支持路径写原因"补一行日志，限频）。 */
static void APIENTRY
Discard11_1(D3D10DDI_HDEVICE hDevice,                     // IN
            D3D11DDI_HANDLETYPE HandleType,               // IN
            void *hResourceOrView,                        // IN
            __in_opt const D3D10_DDI_RECT *pRects,        // IN (optional)
            UINT NumRects)                                // IN
{
   LOG_ENTRYPOINT();

   static unsigned disc_log = 0;
   if (d3d10umd_log_slot(&disc_log)) {
      DebugPrintf("Discard11_1 #%u: no-op hint (contents kept, allowed by "
                  "DDI) HandleType=%u hResourceOrView=%p NumRects=%u\n",
                  disc_log, (unsigned)HandleType, hResourceOrView, NumRects);
   }
}


/* 11.1 新增的调试二进制登记（PFND3D11_1DDI_ASSIGNDEBUGBINARY，
 * [SDK: um/d3d10umddi.h]；11.1 表的对应槽）。能力应答报了
 * AssignDebugBinarySupport=TRUE（UmdPolicy.h 的能力应答），运行时在建着色器后
 * 把调试二进制递进来。二进制只服务着色器级调试（指令回映射到源），本驱动没有
 * 消费它的路径——收下丢弃（写法对照 ref/virtio-win-mesa 的
 * AssignDebugBinary11_1，它是空函数；本驱动补一行日志说明去向，限频）。 */
static void APIENTRY
AssignDebugBinary11_1(D3D10DDI_HDEVICE hDevice,   // IN
                      D3D10DDI_HSHADER hShader,   // IN
                      UINT uBinarySize,           // IN
                      __in_bcount(uBinarySize)
                         const void *pBinary)     // IN
{
   LOG_ENTRYPOINT();

   static unsigned adb_log = 0;
   if (d3d10umd_log_slot(&adb_log)) {
      DebugPrintf("AssignDebugBinary11_1 #%u: accepted size=%u "
                  "(shader debug not implemented, binary unused)\n",
                  adb_log, uBinarySize);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckFormatSupport --
 *
 *    The CheckFormatSupport function retrieves the capabilites that
 *    the device has with the specified format.
 *
 * ----------------------------------------------------------------------
 */

/* 格式能力问答日志。详细模式每次都打；关键行模式每个
 * （设备档 10.0/10.1、格式、采样档）只打第一次——一个进程最多几百行，一次性。
 * 位图按进程共享，竞争无害（最多多打一行）。 */
static volatile LONG format_log_bits[(2 * 256 * 8) / 32];

static bool
FormatLogFirst(BOOL fl101, DXGI_FORMAT Format, unsigned slot)
{
   if ((unsigned)Format >= 256 || slot >= 8) {
      return true;
   }
   unsigned index = ((fl101 ? 256u : 0u) + (unsigned)Format) * 8u + slot;
   LONG mask = (LONG)(1u << (index & 31u));
   return (InterlockedOr(&format_log_bits[index >> 5], mask) & mask) == 0;
}

/* CheckMultisampleQualityLevels 的采样数 → 日志档：1/2/4/8/16/32 → 0..5，其余 6 */
static unsigned
SampleLogSlot(UINT SampleCount)
{
   for (unsigned s = 0; s < 6; s++) {
      if (SampleCount == (1u << s)) {
         return s;
      }
   }
   return 6;
}

/*
 * PC 测试钩子 RK_D3D10_FAKE_SCREEN=pan10。
 * 10.1 设备在开发板无法创建（0x887a0020），PC 软件档却能——差别全在格式问答：softpipe 的
 * 格式支持面与 panfrost 不同（如 R32G32B32A32_UNORM softpipe 有、panfrost 没有），也没有
 * MSAA。设了这个变量，CheckFormatSupport / CheckMultisampleQualityLevels 就不问当前屏，
 * 改按 panfrost v10（Mali-G610，色 tile buffer 32 KiB）的 is_format_supported 规则回答：
 * 格式表就是 DLL 里链进来的 pan_pipe_format_v10 / pan_blendable_formats_v10，最大采样数
 * 同 pan_screen.c get_max_msaa，v10 不收 2x。压缩格式看纹理特性位：PC 上只认开发板
 * 确认过的 BC6H、BC7 三位（FormatCaps.h 的 Pan10KnownTexFeatMask），其余压缩格式的位
 * 与 GPU 选件有关，PC 上不知道，仍按不支持答。只给 PC 的 -swdll 复现与回归用，开发板
 * 没人设它；进程内读一次。
 * 判定本身在 FormatCaps.h 的 PanFormatRowSupported（纯逻辑，PC 单测用它传入 panfrost
 * 真表与两个特性位掩码，各问一遍格式位）。下面两个结构与 src/panfrost/lib/pan_format.h
 * 同布局（只读表，不改公共代码）。
 */
#if defined(HAVE_PANFROST)
struct sim_pan_format {
   uint32_t hw          : 21;
   uint32_t texfeat_bit : 5;
   uint32_t bind        : 6;
};
struct sim_pan_blendable_format {
   uint16_t internal;
   uint16_t writeback;
   uint32_t bifrost[2];
};
extern "C" const struct sim_pan_format pan_pipe_format_v10[PIPE_FORMAT_COUNT];
extern "C" const struct sim_pan_blendable_format pan_blendable_formats_v10[PIPE_FORMAT_COUNT];

static bool
SimPan10Supported(enum pipe_format format, unsigned samples, unsigned bind)
{
   /* pan_format.h 的 PAN_BIND_*：DS = 1、RT = 2、SV = 4、VB = 8 */
   unsigned want = 0;
   if (bind & PIPE_BIND_DEPTH_STENCIL) want |= d3d10umd_fmt::PAN_BIND_DEPTH_STENCIL;
   if (bind & PIPE_BIND_RENDER_TARGET) want |= d3d10umd_fmt::PAN_BIND_RENDER_TARGET;
   if (bind & PIPE_BIND_SAMPLER_VIEW) want |= d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW;
   if (bind & PIPE_BIND_VERTEX_BUFFER) want |= d3d10umd_fmt::PAN_BIND_VERTEX_BUFFER;

   unsigned tib;
   if (pan_blendable_formats_v10[format].internal && !util_format_is_float(format)) {
      tib = 4;
   } else {
      tib = util_next_power_of_two(util_format_get_blocksize(format));
   }

   d3d10umd_fmt::PanFormatRow row;
   row.hw = pan_pipe_format_v10[format].hw;
   row.texfeat_bit = pan_pipe_format_v10[format].texfeat_bit;
   row.bind = pan_pipe_format_v10[format].bind;

   /* D11-FL-FMT：压缩格式只看电脑上确认过的纹理特性位。BC6H、BC7 的三位为 1，
    * 其余压缩格式仍按不支持答（与改动前逐位相同）。 */
   return d3d10umd_fmt::PanFormatRowSupported(row, tib,
                                              util_format_is_compressed(format) != 0,
                                              d3d10umd_fmt::Pan10KnownTexFeatMask(),
                                              samples, want,
                                              format == PIPE_FORMAT_S8_UINT);
}
#endif

static bool
SimPan10Enabled(void)
{
#if defined(HAVE_PANFROST)
   /* 屏种类在进程内不变（两个环境变量），第一次问时取一次 */
   static LONG mode = -1;
   LONG m = mode;
   if (m < 0) {
      m = d3d10umd_screen_kind() == (unsigned)d3d10umd_policy::SCREEN_KIND_PAN10_EMULATION
             ? 1 : 0;
      mode = m;
      if (m) {
         DebugPrintf("CheckFormatSupport: RK_D3D10_SW=1 with RK_D3D10_FAKE_SCREEN=pan10 -> "
                     "answering format queries as panfrost v10 (PC test hook)\n");
      }
   }
   return m != 0;
#else
   return false;
#endif
}

/* 格式能力问答一律从这里问（samples 0 = 单采样）。
 * 11.1 的 VERTEX_BUFFER / BUFFER 两位问的是缓冲（PIPE_BUFFER），不是
 * 2D 纹理，target 由调用方给；panfrost 与 pan10 仿真屏都不看 target，softpipe
 * 对 PIPE_BUFFER 只是不做 3 分量格式的剔除，答法与 2D 一致。 */
static bool
CapsFormatSupported(struct pipe_screen *screen, enum pipe_texture_target target,
                    enum pipe_format format, unsigned samples, unsigned bind)
{
   if (format == PIPE_FORMAT_NONE) {
      return false;
   }
#if defined(HAVE_PANFROST)
   if (SimPan10Enabled()) {
      return SimPan10Supported(format, samples, bind);
   }
#endif
   return screen->is_format_supported(screen, format, target, samples, samples, bind);
}

/* D3D 里能绑成深度模板的格式（含 TYPELESS 母格式）。只能当 SRV 的
 * 深度视图格式（IsDepthViewOnly）不算：给它们报 MULTISAMPLE_RENDERTARGET，运行时在
 * CheckFormatSupport 之后当场判驱动内部错误（已在 PC 上复现）。 */
static bool
IsDepthStencilBindable(DXGI_FORMAT Format)
{
   switch (Format) {
   case DXGI_FORMAT_R32G8X24_TYPELESS:
   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
   case DXGI_FORMAT_R32_TYPELESS:
   case DXGI_FORMAT_D32_FLOAT:
   case DXGI_FORMAT_R24G8_TYPELESS:
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
   case DXGI_FORMAT_R16_TYPELESS:
   case DXGI_FORMAT_D16_UNORM:
      return true;
   default:
      return false;
   }
}

/* 只能当 SRV 的深度视图格式（深度 / 模板分量各开一个视图）。不能当
 * RT 也不能当 DS：不报 MULTISAMPLE_RENDERTARGET、CheckMultisampleQualityLevels 返回 0，运行时
 * 的同族比较也不算它们（已在 PC 上验证）。 */
static bool
IsDepthViewOnly(DXGI_FORMAT Format)
{
   switch (Format) {
   case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
   case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
   case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
   case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
      return true;
   default:
      return false;
   }
}

/* DXGI 的可互转格式族（TYPELESS 母格式在前 + 有类型成员），写进
 * members，回成员数；不在任何族里的返回 0。D3D11 运行时建 10.1 设备后就是按这些族逐个问
 * CheckFormatSupport 和 CheckMultisampleQualityLevels(2..31)（族外的格式这时不问），并要求
 * 族里能当 RT / DS 的成员每一档都与母格式相等，否则判驱动内部错误（开发板
 * 0x887a0020）。 */
static unsigned
FormatFamily(DXGI_FORMAT Format, DXGI_FORMAT members[8])
{
   static const struct { DXGI_FORMAT first, last; } families[] = {
      {DXGI_FORMAT_R32G32B32A32_TYPELESS, DXGI_FORMAT_R32G32B32A32_SINT},
      {DXGI_FORMAT_R32G32B32_TYPELESS, DXGI_FORMAT_R32G32B32_SINT},
      {DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_SINT},
      {DXGI_FORMAT_R32G32_TYPELESS, DXGI_FORMAT_R32G32_SINT},
      {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT},
      {DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UINT},
      {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_SINT},
      {DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_SINT},
      {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_SINT},
      {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT},
      {DXGI_FORMAT_R8G8_TYPELESS, DXGI_FORMAT_R8G8_SINT},
      {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_SINT},
      {DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8_SINT},
      {DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM_SRGB},
      {DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM_SRGB},
      {DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM_SRGB},
      {DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_BC4_SNORM},
      {DXGI_FORMAT_BC5_TYPELESS, DXGI_FORMAT_BC5_SNORM},
   };
   unsigned n = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(families); i++) {
      if (Format >= families[i].first && Format <= families[i].last) {
         for (unsigned f = families[i].first; f <= (unsigned)families[i].last && n < 8; f++) {
            members[n++] = (DXGI_FORMAT)f;
         }
         return n;
      }
   }
   switch (Format) {
   case DXGI_FORMAT_B8G8R8A8_TYPELESS:
   case DXGI_FORMAT_B8G8R8A8_UNORM:
   case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      members[n++] = DXGI_FORMAT_B8G8R8A8_TYPELESS;
      members[n++] = DXGI_FORMAT_B8G8R8A8_UNORM;
      members[n++] = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
      return n;
   case DXGI_FORMAT_B8G8R8X8_TYPELESS:
   case DXGI_FORMAT_B8G8R8X8_UNORM:
   case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      members[n++] = DXGI_FORMAT_B8G8R8X8_TYPELESS;
      members[n++] = DXGI_FORMAT_B8G8R8X8_UNORM;
      members[n++] = DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
      return n;
   default:
      return 0;
   }
}

/* NOT_SUPPORTED 位按 DDI 只对可数名单合法（learn
 * CheckFormatSupport Remarks：XR_BIAS 与视频格式；WDK 头更窄，只许 XR_BIAS），
 * 名单内的 CheckFormatSupport 只设这一位；名单外不认识的格式（NV12、YUV 一族等
 * FormatTranslate 未映射的）回全 0（无可选能力；建资源由 CreateResource 拒）。
 * BC6H、BC7 已映射，答法由屏能力定，不走这里。
 * XR_BIAS：后端没有 XR bias 的编码/显示路径（FormatTranslate 映到普通 RGB10A2
 * 只是让运行时能建出资源），按名单报不支持。
 * CheckMultisampleQualityLevels 对名单内格式也必须返回 0——XR_BIAS 报了
 * NOT_SUPPORTED 却因为映到 RGB10A2 返回 4x = 1，运行时当场判驱动内部错误（已在
 * PC 上复现）。 */
static bool
FormatReportedNotSupported(DXGI_FORMAT Format)
{
   static const DXGI_FORMAT not_supported_formats[] = {
      DXGI_FORMAT_A8P8,
      DXGI_FORMAT_AI44,
      DXGI_FORMAT_IA44,
      DXGI_FORMAT_NV11,
      DXGI_FORMAT_P016,
      DXGI_FORMAT_P8,
      DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,
      DXGI_FORMAT_Y210,
      DXGI_FORMAT_Y216,
      DXGI_FORMAT_Y410,
      DXGI_FORMAT_Y416,
   };
   for (unsigned i = 0; i < ARRAY_SIZE(not_supported_formats); i++) {
      if (Format == not_supported_formats[i]) {
         return true;
      }
   }
   return false;
}

static void CheckFormatSupportCaps(Device *pDevice, DXGI_FORMAT Format, UINT *pFormatCaps);
static void CheckMultisampleQualityLevelsAnswer(Device *pDevice, DXGI_FORMAT Format,
                                                UINT SampleCount, UINT *pNumQualityLevels);
static UINT MsaaLevelsRaw(Device *pDevice, DXGI_FORMAT Format, UINT SampleCount);

void APIENTRY
CheckFormatSupport(D3D10DDI_HDEVICE hDevice, // IN
                   DXGI_FORMAT Format,       // IN
                   __out UINT *pFormatCaps)  // OUT
{
   /* 入口日志按调用点限频：运行时枚举格式会连发几十上百次，无条件记录会把
    * dwm 的日志占满。 */
   LOG_ENTRYPOINT_RATELIMITED();

   Device *pDevice = CastDevice(hDevice);
   CheckFormatSupportCaps(pDevice, Format, pFormatCaps);
   NoteFormatQuery(1, Format, 0, *pFormatCaps);

   /* 开发板 10.1 设备在第 2 个格式上被运行时判失败，当时日志里看不到
    * 问了哪个格式、回了什么。关键行：每个（设备档、格式）第一次打一行 */
   if (d3d10umd_log_verbose()) {
      DebugPrintfV("CheckFormatSupport: fmt=%u %s fl101=%d -> caps=0x%x\n", (unsigned)Format,
                   FormatToName(Format), (int)pDevice->fl101, *pFormatCaps);
   } else if (FormatLogFirst(pDevice->fl101, Format, 7)) {
      DebugPrintf("CheckFormatSupport: fmt=%u %s fl101=%d -> caps=0x%x (first)\n", (unsigned)Format,
                  FormatToName(Format), (int)pDevice->fl101, *pFormatCaps);
   }
}


/* VideoCaps.cpp：本设备是否至少报一个解码 profile（DECODER_OUTPUT 位跟它走）。 */
bool VideoCapsDecodeProfileReported(Device *pDevice);
/* VideoCaps.cpp：本设备是否至少报一个收 YUY2 输出的解码 profile（JPEG 4:2:2 两行，
 * YUY2 的 DECODER_OUTPUT 位跟它走）。 */
bool VideoCapsYuy2ProfileReported(Device *pDevice);

/* 本设备对这个格式要不要报多平面叠加位 D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY
 *（0x00008000 "format supports multi plane overlay" [SDK: um/d3d10umddi.h]），
 * 运行时把它折成 API 的 D3D11_FORMAT_SUPPORT2_MULTIPLANE_OVERLAY。判定在
 * MpoPresent.h 的 OverlayFormatSupportBit，RGB 三族与视频格式 NV12、YUY2 共用。
 * 10.x 设备与叠加格式表外的格式不读叠加开关，开关行只在真要问时写。 */
static UINT
FormatOverlayBit(const Device *pDevice, DXGI_FORMAT Format)
{
   static_assert(d3d10umd_mpo::FORMAT_SUPPORT_MULTIPLANE_OVERLAY ==
                    (unsigned)D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY,
                 "MPO format support bit must match D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY");
   static_assert(d3d10umd_mpo::DXGI_FMT_R8G8B8A8_UNORM == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM &&
                    d3d10umd_mpo::DXGI_FMT_B8G8R8A8_UNORM == (unsigned)DXGI_FORMAT_B8G8R8A8_UNORM &&
                    d3d10umd_mpo::DXGI_FMT_B8G8R8X8_UNORM == (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM &&
                    d3d10umd_mpo::DXGI_FMT_NV12 == (unsigned)DXGI_FORMAT_NV12 &&
                    d3d10umd_mpo::DXGI_FMT_YUY2 == (unsigned)DXGI_FORMAT_YUY2,
                 "MPO format ids must match DXGI_FORMAT");

   if (!pDevice->d3d11 || !d3d10umd_mpo::OverlayFormat((unsigned)Format))
      return 0u;
   return d3d10umd_mpo::OverlayFormatSupportBit(true, d3d10umd_mpo_enabled("CheckFormatSupportCaps"),
                                                (unsigned)Format);
}

static void
CheckFormatSupportCaps(Device *pDevice,          // IN
                       DXGI_FORMAT Format,       // IN
                       UINT *pFormatCaps)        // OUT
{
   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_screen *screen = pipe->screen;

   *pFormatCaps = 0;

   if (FormatReportedNotSupported(Format)) {
      *pFormatCaps = D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
      return;
   }

   /* 四种视频格式（NV12、P010、YUY2、AYUV）的格式能力按
    * VideoFormat.h 回答（布局与判定仅从该处读取）。位含义：
    * DECODER_OUTPUT 包含 NV12、P010 与 YUY2（含 BIND_DECODER 的纹理接受这三种，
    * P010 由解码单元写紧凑区、3D 上下文转换，YUY2 用于 MJPEG/JPEG 4:2:2 解码输出）、
    * VIDEO_PROCESSOR_OUTPUT 包含 NV12 与 YUY2（与 YUV 合成交换链创建所需的格式能力
    * 同一口径）、VIDEO_PROCESSOR_INPUT 包含全部四种——即 info.format_support_bits：
    * NV12 = 0xE0、YUY2 = 0xE0（未报告接受 YUY2 的解码 profile 时为 0xC0）、
    * P010 = 0xA0（未报告解码 profile 时为 0x80）、AYUV = 0x80；11.x 设备在叠加开关
    * 开时对 NV12、YUY2 另或上多平面叠加位 0x8000（本分支末尾）。视频格式
    * 是平面或打包格式，不能作为普通 RGB 创建渲染目标或采样视图，在上方 NOT_SUPPORTED
    * 分支之后直接按 VideoFormat.h 的位返回，不进入下方的屏能力查询（否则会按亮度别名
    * 格式查出与视频语义不符的位）。AYUV、P010 不在 FormatReportedNotSupported 名单中，
    * 由本分支报告视频格式支持位。非视频格式保持原有路径不变。 */
   static_assert(VID_FMT_SUPPORT_DECODER_OUTPUT ==
                    (unsigned)D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT,
                 "video DECODER_OUTPUT bit must match d3d10umddi.h");
   static_assert(VID_FMT_SUPPORT_VP_OUTPUT ==
                    (unsigned)D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT,
                 "video VIDEO_PROCESSOR_OUTPUT bit must match d3d10umddi.h");
   static_assert(VID_FMT_SUPPORT_VP_INPUT ==
                    (unsigned)D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT,
                 "video VIDEO_PROCESSOR_INPUT bit must match d3d10umddi.h");
   if (vfmtGetInfo((unsigned)Format)) {
      /* DECODER_OUTPUT 位跟能力走：视频节点不可用（内核没开视频单元）时本设备
       * 不报任何解码 profile，这一位也不报；YUY2 的这一位另要求本设备报出收
       * YUY2 的解码 profile（JPEG 4:2:2 两行，vfmtCheckFormatSupportForDeviceWithYuy2），
       * JPEG 解码不可用（rkjpegd 节点不在）时同样不报（原因在 VideoCaps.cpp 的
       * 汇总行）。NV12 的这一位运行时按必需位直接置上、不看这里的回答，见
       * vfmtCheckFormatSupportForDevice 的注释；日志行对 NV12 另写这一点。 */
      const bool decodes = (vfmtCheckFormatSupport((unsigned)Format) &
                            VID_FMT_SUPPORT_DECODER_OUTPUT) != 0u;
      const bool reported = decodes && VideoCapsDecodeProfileReported(pDevice);
      const bool yuy2Reported = VideoCapsYuy2ProfileReported(pDevice);
      *pFormatCaps = vfmtCheckFormatSupportForDeviceWithYuy2((unsigned)Format, reported,
                                                             yuy2Reported);
      if (decodes && ((*pFormatCaps & VID_FMT_SUPPORT_DECODER_OUTPUT) == 0u)) {
         static unsigned dec_out_log = 0;
         if (d3d10umd_log_slot(&dec_out_log)) {
            DebugPrintf("CheckFormatSupport: fmt=%u DECODER_OUTPUT not reported "
                        "(object=device field=%s value=0 video=%p; "
                        "see the video: caps summary line)%s\n", (unsigned)Format,
                        (Format == DXGI_FORMAT_YUY2 && reported)
                           ? "decode profiles accepting YUY2"
                           : "decode profiles",
                        (void *)pDevice->video,
                        Format == DXGI_FORMAT_NV12
                           ? "; the D3D11 runtime still sets DECODER_OUTPUT for "
                             "NV12 at feature level 10_0 and above (required "
                             "bit, the driver's answer is not consulted)"
                           : "");
         }
      }
      /* 11.x 设备上 NV12、YUY2 另带多平面叠加位（P010、AYUV 不带），NV12 由 0xE0 成
       * 0x80E0。D3D11 运行时只在格式带这一位时把 BIND_DECODER 纹理建成共享的，DXGI
       * 的解码交换链才能把解码纹理交给 dwm；IDXGIOutput3::CheckOverlaySupport 也取
       * 这一位。本分支提前返回，所以在这里加，不经下方 11.1 一段。 */
      *pFormatCaps |= FormatOverlayBit(pDevice, Format);
      return;
   }



   /* 三种 16 位格式（B5G6R5、B5G5R5A1、B4G4R4A4）按功能等级去掉要求表里标 No 的
    * 位（FormatCaps.h 的 Bpp16ExcludedBits），其余位照屏的能力报；本函数末尾统一
    * 去掉。别的格式不受影响。 */
   static_assert(d3d10umd_fmt::DXGI_FMT_B5G6R5_UNORM == (unsigned)DXGI_FORMAT_B5G6R5_UNORM &&
                    d3d10umd_fmt::DXGI_FMT_B5G5R5A1_UNORM ==
                       (unsigned)DXGI_FORMAT_B5G5R5A1_UNORM,
                 "FormatCaps 16-bit format ids must match DXGI_FORMAT");
   static_assert(d3d10umd_fmt::DDI_FMT_MULTISAMPLE_RENDERTARGET ==
                    (unsigned)D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET &&
                    d3d10umd_fmt::DDI_FMT_MULTISAMPLE_LOAD ==
                       (unsigned)D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD &&
                    d3d10umd_fmt::DDI_FMT_VERTEX_BUFFER ==
                       (unsigned)D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER &&
                    d3d10umd_fmt::DDI_FMT_UAV_WRITES ==
                       (unsigned)D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES &&
                    d3d10umd_fmt::DDI_FMT_BUFFER == (unsigned)D3D11_1DDI_FORMAT_SUPPORT_BUFFER &&
                    d3d10umd_fmt::DDI_FMT_UAV_READS ==
                       (unsigned)D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS,
                 "FormatCaps DDI format support bits must match d3d10umddi.h");
   const unsigned bpp16_excluded =
      d3d10umd_fmt::Bpp16ExcludedBits((unsigned)Format, pDevice->pipeline_level);

   enum pipe_format format = FormatTranslate(Format, false);
   if (format == PIPE_FORMAT_NONE) {
      return; /* 0 = 不支持（NOT_SUPPORTED 位对名单外格式非法，不能拿来作为最后的处理） */
   }

   /* 报了的位必须真能用：全部从驱动（panfrost / softpipe）的 is_format_supported
    * 拿真实答案，软件档（RK_D3D10_SW=1）走同一份代码自然只报软屏能做到的。
    * 渲染目标、混合、过滤采样与 gather4 四位由 FormatCaps.h 的 RenderSampleBits 按
    * 两问的结果给：纯整数格式不报混合与过滤采样。非整数格式的混合在 panfrost 上
    * 走固定功能或 blend shader 回退（pan_context.c panfrost_get_blend），v10 都能做；
    * softpipe 在 CPU 上混合任意格式。 */
   static_assert(d3d10umd_fmt::DDI_FMT_SHADER_SAMPLE ==
                    (unsigned)D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE &&
                    d3d10umd_fmt::DDI_FMT_RENDERTARGET ==
                       (unsigned)D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET &&
                    d3d10umd_fmt::DDI_FMT_BLENDABLE ==
                       (unsigned)D3D10_DDI_FORMAT_SUPPORT_BLENDABLE &&
                    d3d10umd_fmt::DDI_FMT_SHADER_GATHER ==
                       (unsigned)D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER,
                 "FormatCaps DDI format support bits must match d3d10umddi.h");
   /* MSAA 两位只对 FL 10_1 设备（D3D10.1 接口）报，按 4 采样问
    *（FL 10_1 的必需档；别的采样数由 CheckMultisampleQualityLevels 逐个答）。
    * 10.0 设备不报（FL 10_0 的 MSAA 全是可选）。
    * 4 采样能不能做，直接用 CheckMultisampleQualityLevels 的答案（已含
    * "能绑成 RT / 深度模板"与"同族取交集"两条），两个入口口径一致——运行时只容忍
    * "少报"，CMSQL 有档而本位没报（或反过来）、族内不一致都判驱动内部错误。q4 = 1 时
    * 本格式 4x 必能当 RT 或 DS，所以下面两处至少一处会报 MULTISAMPLE_RENDERTARGET。 */
   UINT q4 = 0;
   if (pDevice->fl101) {
      CheckMultisampleQualityLevelsAnswer(pDevice, Format, 4, &q4);
   }

   const bool can_rt =
      CapsFormatSupported(screen, PIPE_TEXTURE_2D, format, 0, PIPE_BIND_RENDER_TARGET);
   const bool can_sample =
      CapsFormatSupported(screen, PIPE_TEXTURE_2D, format, 0, PIPE_BIND_SAMPLER_VIEW);

   *pFormatCaps |= d3d10umd_fmt::RenderSampleBits(can_rt, can_sample,
                                                  util_format_is_pure_integer(format),
                                                  pDevice->d3d11);
   if (can_rt && q4) {
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
   }
   /* ld2dms 的源：4 采样的纹理能建 SRV。ld2dms 不过滤，整数格式同样报。 */
   if (can_sample && q4 &&
       CapsFormatSupported(screen, PIPE_TEXTURE_2D, format, 4, PIPE_BIND_SAMPLER_VIEW)) {
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;
   }

   /* 深度格式（D32_FLOAT / D24S8 / D16 / 对应 TYPELESS）：4 采样能当深度模板目标。
    * 只认能绑成深度模板的格式，只能当 SRV 的深度视图格式不报（见 IsDepthStencilBindable） */
   if (q4 && IsDepthStencilBindable(Format)) {
      *pFormatCaps |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
   }

   /* 11.1 的格式能力位（D3D11_1DDI_FORMAT_SUPPORT_*，
    * d3d10umddi.h，运行时读同一位图的第 5 位以上）。只在 11.x 接口的
    * 设备上置位：10.x 设备的应答与没有这些位时逐位相同（功能等级仍是 10_1，
    * 运行时的 10.1 校验也不读这些位）。
    * 四位逐格式按屏的真实能力问——与建资源同一条 is_format_supported，报了的
    * 位要真能用；pan10 仿真屏走同一入口，开发板的格式能力与族内
    * 核对由此在 PC 复现。
    * UAV_WRITES 与 UAV_READS 两位不在这一段判：它们按 Mali 的图像格式规则逐格式
    * 另判，11_x 及以上报、10_x 与 9_x 不报，见本函数后面取这两位的那一段。
    * 四位的答法（WARP 参照 = PC 实测 FL 11_1 的 WARP 设备 CheckFormatSupport；
    * WARP 的 11.1 位族内本来就不同，如 LOGIC 只在
    * UINT 上有，运行时照样认设备——族内核对是 MSAA 档对 CMSQL 的）：
    *   VERTEX_BUFFER：顶点拾取逐格式（panfrost 格式表的 PAN_BIND_VB 位），按
    *     PIPE_BUFFER 问（顶点缓冲是缓冲，不是纹理）；
    *   BUFFER：有类型缓冲视图，同按 PIPE_BUFFER 问采样视图；
    *   SHADER_GATHER：上面 RenderSampleBits 已按"能建采样视图"给出（整数格式也
    *     报）——SM4.1 的 gather4 已在翻译链里（ShaderTGSI.c → TGSI_OPCODE_GATHER4 →
    *     tgsi_to_nir），panfrost 报 gather 上限 4 分量（pan_screen.c
    *     max_texture_gather_components）；
    *   OUTPUT_MERGER_LOGIC_OP：逻辑运算只能用在纯 UINT 的渲染目标上（D3D11.1
    *     的 API 规则；CreateBlendState11_1 按同一口子接进 panfrost 的 blend CSO），
    *     "能当渲染目标且是纯 UINT"才报。 */
   if (pDevice->d3d11) {
      if (CapsFormatSupported(screen, PIPE_BUFFER, format, 0, PIPE_BIND_VERTEX_BUFFER)) {
         *pFormatCaps |= D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
      }
      if (CapsFormatSupported(screen, PIPE_BUFFER, format, 0, PIPE_BIND_SAMPLER_VIEW)) {
         *pFormatCaps |= D3D11_1DDI_FORMAT_SUPPORT_BUFFER;
      }
      if ((*pFormatCaps & D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET) &&
          util_format_is_pure_uint(format)) {
         *pFormatCaps |= D3D11_1DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
      }

      /* 可读写资源的格式能力位。
       * 11_x 及以上的等级按 11_0 硬件格式表的有类型 UAV 写集合报位：40 个是
       * D3D 表的写集合，本驱动实际报 UAV_WRITES（0x200）与 UAV_READS（0x20000）
       * 的是 39 个（15 个成组格式与 24 个可选格式）。A8_UNORM 的 DDI 两位都不
       * 报：它不在成组格式里，Mali 规则也判它不能当存储图像。应用侧看到的
       * UAV_TYPED_STORE 是运行时按 11_0 表算的，不是 DDI 位。10_x 与 9_x 不报。
       * 等级门在纯函数里按枚举判：9_1～9_3 的枚举值比 11_0 大，不能按数值大小
       * 判。等级不到 11_0 时这里一位都不加。
       * 报了的位要真能用：屏要能给这个格式一个硬件格式号——问存储图像绑定，
       * panfrost 的 is_format_supported 只答这一半（pipe_to_pan_bind_flags 不
       * 映射 PIPE_BIND_SHADER_IMAGE）；另一半按 Mali 的图像格式规则在前端判
       * （UavFormatCaps.h 的 MaliImageFormatRule，不改 panfrost）。 */
      static_assert(d3d10umd_uavfmt::DDI_UAV_WRITES ==
                       (unsigned)D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES,
                    "UAV_WRITES must match d3d10umddi.h");
      static_assert(d3d10umd_uavfmt::DDI_UAV_READS ==
                       (unsigned)D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS,
                    "UAV_READS must match d3d10umddi.h");
      const bool mali_storage_image =
         d3d10umd_uavfmt::PipelineLevelHasUav(pDevice->pipeline_level) &&
         d3d10umd_uavfmt::MaliImageFormatRule(format) &&
         CapsFormatSupported(screen, PIPE_TEXTURE_2D, format, 0, PIPE_BIND_SHADER_IMAGE);
      *pFormatCaps |= d3d10umd_uavfmt::UavFormatSupportBits((unsigned)Format,
                                                            pDevice->pipeline_level,
                                                            mali_storage_image);

      /* 多平面叠加的格式位（MpoPresent.h 的叠加格式判定）。VOP2 的叠加
       * 窗口只收线性 RGB，所以非视频格式只给 B8G8R8A8、B8G8R8X8、R8G8B8A8 三族的
       * 全部成员报（视频格式 NV12、YUY2 在上方视频分支里报）；能不能真叠由
       * GetMultiplaneOverlayCaps 与核对按内核回答，这一位只说格式本身。开关关时
       * 不报，11.x 设备的应答与没有这一位时逐位相同。 */
      *pFormatCaps |= FormatOverlayBit(pDevice, Format);

      /* 平铺资源的格式位（D3DWDDM1_3DDI_FORMAT_SUPPORT_TILED，
       * 0x10000）。只在报 Tier 1 的设备上报：接口 1.3 起（RK_UMD_DDI 的上限
       * 不低于 13）、FL 11_0 及以上、不是软件屏。格式要有标准块形状、块的地址
       * 段是整 4 KiB 页（TileBlockFitsPoolBlock 已排除模板、96 位、视频、R1
       * 与表外格式），屏能建这个格式；Tier 1 的 1 与 4 个采样各问一次，任一
       * 可用就报。8 位格式的 4 个采样每段 2 KiB，不报；
       * 那个组合另由 CheckMultisampleQualityLevels 的 TILED 位回答。 */
      if (pDevice->screen_cookie != NULL &&
          d3d10umd_policy::TiledResourcePipelineSupported(
             pDevice->pipeline_level) &&
          pDevice->ddi_limit >= (unsigned)d3d10umd_policy::DDI_LIMIT_13) {
         const d3d10umd_tile::FormatDesc tiled_desc =
            d3d10umd_tile::TileFormatForDxgi((unsigned)Format);
         const bool tiled_one =
            d3d10umd_policy::TiledFormatSupportBit(
               tiled_desc, 1,
               CapsFormatSupported(screen, PIPE_TEXTURE_2D, format, 0,
                                   PIPE_BIND_SAMPLER_VIEW));
         const bool tiled_four =
            d3d10umd_policy::TiledFormatSupportBit(
               tiled_desc, 4,
               CapsFormatSupported(screen, PIPE_TEXTURE_2D, format, 4,
                                   PIPE_BIND_SAMPLER_VIEW));

         if (tiled_one || tiled_four)
            *pFormatCaps |= D3DWDDM1_3DDI_FORMAT_SUPPORT_TILED;
      }
   }

   /* 声明 DisplayableSupport 后：必须支持的可显示格式里本驱动
    * 能建的四种 RGB 在格式能力里报 DISPLAYABLE 位。运行库在带 MISC_SHARED_DISPLAYABLE
    * 的建资源上调本驱动之前按这一位判格式能不能建，不报的格式在校验层按
    * E_OUTOFMEMORY（0x8007000e）拒，分配到不了内核——开发板
    * R16G16B16A16_FLOAT 与 R10G10B10A2_UNORM 正是这样失败的；B8G8R8A8 是经典翻页格式，
    * 运行库对它不查这一位（开发板它一直能建）。与 11.1 位（上面的 d3d11 门）不同：
    * 这一位描述的是驱动本身的格式能力，功能等级无关，两种接口都报。判据与依据见
    * UmdPolicy.h 的 DisplayableFormatOk 与 DDI_FORMAT_SUPPORT_DISPLAYABLE。 */
   static_assert(d3d10umd_policy::DDI_FORMAT_SUPPORT_DISPLAYABLE ==
                    (unsigned)D3DWDDM3_0DDI_FORMAT_SUPPORT_DISPLAYABLE,
                 "DISPLAYABLE format support bit must match d3d10umddi.h");
   if (d3d10umd_policy::DisplayableFormatOk((unsigned)Format)) {
      *pFormatCaps |= d3d10umd_policy::DDI_FORMAT_SUPPORT_DISPLAYABLE;
   }

   *pFormatCaps &= ~bpp16_excluded;
}


/*
 * ----------------------------------------------------------------------
 *
 * CheckMultisampleQualityLevels --
 *
 *    The CheckMultisampleQualityLevels function retrieves the number
 *    of quality levels that the device supports for the specified
 *    number of samples.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,        // IN
                              DXGI_FORMAT Format,              // IN
                              UINT SampleCount,                // IN
                              __out UINT *pNumQualityLevels)   // OUT
{
   /* 入口日志按调用点限频，同 CheckFormatSupport。 */
   LOG_ENTRYPOINT_RATELIMITED();

   Device *pDevice = CastDevice(hDevice);
   CheckMultisampleQualityLevelsAnswer(pDevice, Format, SampleCount, pNumQualityLevels);
   NoteFormatQuery(2, Format, SampleCount, *pNumQualityLevels);

   /* 详细模式每次都打；关键行只打 10.1 设备上 2/4/8/16 四档（只有 2 的
    * 幂会问驱动）、每个（格式、档）第一次——运行时每格式问 2..31 共 30 档，10.0 设备每建
    * 一台问 2550 次（85 个格式），全打会撑爆 dwm 的日志上限。一个进程最多约 340 行。 */
   if (d3d10umd_log_verbose()) {
      DebugPrintfV("CheckMultisampleQualityLevels: fmt=%u %s samples=%u fl101=%d -> %u\n",
                   (unsigned)Format, FormatToName(Format), SampleCount, (int)pDevice->fl101,
                   *pNumQualityLevels);
   } else if (pDevice->fl101 && SampleCount >= 2 && SampleCount <= 16 &&
              (SampleCount & (SampleCount - 1)) == 0 &&
              FormatLogFirst(pDevice->fl101, Format, SampleLogSlot(SampleCount))) {
      DebugPrintf("CheckMultisampleQualityLevels: fmt=%u %s samples=%u fl101=%d -> %u (first)\n",
                  (unsigned)Format, FormatToName(Format), SampleCount, (int)pDevice->fl101,
                  *pNumQualityLevels);
   }
}


/* 单个格式在 SampleCount（2 的幂，≥ 2）下能不能当 RT 或 DS（深度模板
 * 那条只认能绑成深度模板的格式），返回 1 / 0。族的规则在 CheckMultisampleQualityLevelsAnswer。 */
static UINT
MsaaLevelsRaw(Device *pDevice, DXGI_FORMAT Format, UINT SampleCount)
{
   struct pipe_screen *screen = pDevice->screen;
   enum pipe_format color = FormatTranslate(Format, false);
   enum pipe_format zs = IsDepthStencilBindable(Format) ? FormatTranslate(Format, true)
                                                        : PIPE_FORMAT_NONE;
   UINT q = 0;
   if ((color != PIPE_FORMAT_NONE &&
        CapsFormatSupported(screen, PIPE_TEXTURE_2D, color, SampleCount, PIPE_BIND_RENDER_TARGET)) ||
       (zs != PIPE_FORMAT_NONE && util_format_is_depth_or_stencil(zs) &&
        CapsFormatSupported(screen, PIPE_TEXTURE_2D, zs, SampleCount, PIPE_BIND_DEPTH_STENCIL))) {
      q = 1;
   }
   return q;
}

static void
CheckMultisampleQualityLevelsAnswer(Device *pDevice,                // IN
                                    DXGI_FORMAT Format,             // IN
                                    UINT SampleCount,               // IN
                                    UINT *pNumQualityLevels)        // OUT
{
   /* DDI 契约（learn CheckMultisampleQualityLevels）：
    * SampleCount == 1 必须返回 1（1 采样恒有 1 个质量档，与 MSAA 支持无关）；
    * SampleCount == 0 或 > 32 必须返回 0；其余（本实现 2..32）返回 0 = 不支持这个采样数。
    * MSAA 保持关闭：FL 10_0 的 4x/8x MSAA 渲染目标每格式都是 Optional
    * （learn "Format support for Direct3D Feature Level 10.0 hardware" 的表），
    * 不是硬性要求；且前端没有接 MSAA 资源 / Resolve 路径，报了就是谎报。
    * 恒返回 0 违背 SampleCount=1 那一条；开发板没有暴露，推断是运行时对 1 采样不问驱动
    * （旁证：dwm 的 5.1 万次 Count=1/Quality=0 建资源都到了 D3D 用户态驱动）。
    *
    * FL 10_1 设备（D3D10.1 接口）开 MSAA：2 的幂、驱动对该格式该采样数
    * 能当渲染目标或深度模板目标就返回 1——只有 D3D 标准样式这一档（d3d10umddi.h 的
    * D3D10_1_DDIARG_STANDARD_MULTISAMPLE_PATTERN：返回 1 即同时放行 quality 0 与该
    * 标准样式）。Mali 的 2/4/8/16 采样样式就是 D3D 标准样式（pan_samples.c）；
    * panfrost 在 v10 上不收 2 采样（pan_screen.c，is_format_supported 返回 false →
    * 这里返回 0）。10.0 设备不开 MSAA。 */
   if (SampleCount == 1) {
      *pNumQualityLevels = 1;
      return;
   }
   *pNumQualityLevels = 0;
   if (!pDevice->fl101 || SampleCount < 2 || SampleCount > 32 ||
       (SampleCount & (SampleCount - 1)) != 0) {
      return;
   }

   /* 三种 16 位格式口径同 CheckFormatSupport：多重采样渲染目标那一位按功能等级
    * 不报时（9_x 的 B5G5R5A1 与 B4G4R4A4）返回 0 档。 */
   if (!d3d10umd_fmt::Bpp16MultisampleAnswered((unsigned)Format, pDevice->pipeline_level)) {
      return;
   }

   /* D3D11 运行时建 10.1 设备后逐族核这里的答案（在 PC 上按
    * panfrost v10 的格式表复现并逐条试过）：
    *   - 族里能当 RT / DS 的成员，每一档都必须与 TYPELESS 母格式相等——多一档、少一档都判
    *     驱动内部错误（开发板就是 R32G32B32A32_TYPELESS 映成 panfrost 没有的 *_UNORM 返回 0 档，
    *     R32G32B32A32_FLOAT 返回 4x，0x887a0020）；
    *   - NOT_SUPPORTED 的格式（XR_BIAS）和只能当 SRV 的深度视图必须返回 0，它们不参与比较。
    * 所以族里的格式一律回"全族能 RT / DS 的成员在这一档都行"：驱动对某个成员说不行，
    * 全族一起少报这一档（运行时容忍少报），不会出现族内不一致。不在族里的格式只看自己。 */
   if (FormatReportedNotSupported(Format) || IsDepthViewOnly(Format)) {
      return;
   }
   DXGI_FORMAT members[8];
   unsigned count = FormatFamily(Format, members);
   if (count == 0) {
      *pNumQualityLevels = MsaaLevelsRaw(pDevice, Format, SampleCount);
      return;
   }
   for (unsigned i = 0; i < count; i++) {
      if (FormatReportedNotSupported(members[i]) || IsDepthViewOnly(members[i])) {
         continue;
      }
      if (!MsaaLevelsRaw(pDevice, members[i], SampleCount)) {
         return;
      }
   }
   *pNumQualityLevels = 1;
}


/* D3D11.3 的平铺资源多重采样查询（CheckMultisampleQualityLevels1 的
 * TILED_RESOURCE 位，1.3 表的适配函数调这里）。Tier 1 只允许 1 与 4 个采样，
 * 128 位不支持 4 个采样、BC 没有多重采样版本、含模板与 96 位/视频/表外格式
 * 不能平铺 [规格 5.9.2.8.2、网页 tier-1]；块在 U 形布局里的地址段要是整
 * 4 KiB 页（8 位格式的 4 个采样每段 2 KiB，按不支持）。4 个采样还要
 * 与普通多重采样查询同口径：屏对该格式能当渲染目标或深度模板目标
 * （MsaaLevelsRaw → CapsFormatSupported → is_format_supported）。可用的组合
 * 返回 1 档（D3D 标准样式）；其余返回 0，并按原因各写一次格式、采样数与原因。 */
void
CheckTiledMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice,
                                   DXGI_FORMAT Format, UINT SampleCount,
                                   __out UINT *pNumQualityLevels)
{
   Device *pDevice = CastDevice(hDevice);

   *pNumQualityLevels = 0;

   if (!d3d10umd_policy::TiledResourcePipelineSupported(pDevice->pipeline_level)) {
      static unsigned pipeline_log = 0;
      if (d3d10umd_log_slot(&pipeline_log)) {
         DebugPrintf("CheckMultisampleQualityLevels #%u: TILED_RESOURCE fmt=%s "
                     "samples=%u -> 0 quality levels: tiled resources need a "
                     "feature level 11_0 or higher device, this device is level "
                     "%u\n", pipeline_log, FormatToName(Format), SampleCount,
                     pDevice->pipeline_level);
      }
      return;
   }

   const d3d10umd_tile::FormatDesc desc =
      d3d10umd_tile::TileFormatForDxgi((unsigned)Format);
   d3d10umd_tile::TileShape shape;
   const d3d10umd_tile::TileShapeVerdict shape_verdict =
      d3d10umd_tile::TileShapeFor(d3d10umd_tile::RESOURCE_TEXTURE_2D, desc,
                                  SampleCount, &shape);

   if (shape_verdict != d3d10umd_tile::TILE_SHAPE_OK) {
      char why[192];
      d3d10umd_tile::TileShapeVerdictText(why, sizeof why, shape_verdict);
      static unsigned shape_log[d3d10umd_tile::TILE_SHAPE_REJECT_BLOCK_BYTES + 1];
      if (d3d10umd_log_slot(&shape_log[shape_verdict])) {
         DebugPrintf("CheckMultisampleQualityLevels #%u: TILED_RESOURCE fmt=%s "
                     "samples=%u -> 0 quality levels: %s\n",
                     shape_log[shape_verdict], FormatToName(Format), SampleCount,
                     why);
      }
      return;
   }

   if (!d3d10umd_tile::TileBlockFitsPoolBlock(desc, SampleCount)) {
      static unsigned block_log = 0;
      if (d3d10umd_log_slot(&block_log)) {
         DebugPrintf("CheckMultisampleQualityLevels #%u: TILED_RESOURCE fmt=%s "
                     "samples=%u -> 0 quality levels: the tile address "
                     "segments are not whole 4 KiB pages\n",
                     block_log, FormatToName(Format), SampleCount);
      }
      return;
   }

   if (FormatTranslate(Format, false) == PIPE_FORMAT_NONE) {
      static unsigned format_log = 0;
      if (d3d10umd_log_slot(&format_log)) {
         DebugPrintf("CheckMultisampleQualityLevels #%u: TILED_RESOURCE fmt=%s "
                     "samples=%u -> 0 quality levels: the format has no pipe "
                     "format\n", format_log, FormatToName(Format), SampleCount);
      }
      return;
   }

   /* 4 个采样的设备支持与普通查询同口径。 */
   if (SampleCount == 4 && !MsaaLevelsRaw(pDevice, Format, SampleCount)) {
      static unsigned msaa_log = 0;
      if (d3d10umd_log_slot(&msaa_log)) {
         DebugPrintf("CheckMultisampleQualityLevels #%u: TILED_RESOURCE fmt=%s "
                     "samples=%u -> 0 quality levels: the screen does not "
                     "support this format as a multisampled render target or "
                     "depth/stencil target\n",
                     msaa_log, FormatToName(Format), SampleCount);
      }
      return;
   }

   *pNumQualityLevels = 1;

   if (d3d10umd_log_verbose()) {
      DebugPrintfV("CheckMultisampleQualityLevels: TILED_RESOURCE fmt=%s "
                   "samples=%u -> 1\n", FormatToName(Format), SampleCount);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * SetTextFilterSize --
 *
 *    The SetTextFilterSize function sets the width and height
 *    of the monochrome convolution filter.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
SetTextFilterSize(D3D10DDI_HDEVICE hDevice,  // IN
                  UINT Width,                // IN
                  UINT Height)               // IN
{
   LOG_ENTRYPOINT();

   LOG_UNSUPPORTED(Width != 1 || Height != 1);
}
