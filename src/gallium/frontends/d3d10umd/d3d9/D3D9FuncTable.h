/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9FuncTable.h --
 *    D3D9 建设备的纯判定（D3D9Private.h、D3D9Adapter.cpp、
 *    D3D9State.cpp 调用，单测 D3D9FuncTable_test.cpp）。四块内容：
 *      1. D3D9 的编译档（D3D9_UMD_COMPILED_VERSION）与 D3DDDI_DEVICEFUNCS 的
 *         处置表：按 WDDM1_3 档可见的 140 个成员，每个记
 *         REAL（有实现）、NOTIMPL（未实现：记一次函数名后只计数，回
 *         E_NOTIMPL）或 RESERVED（运行时保留槽，不是函数，恒 NULL）。
 *         D3D9State.cpp 用同一张表生成桩并填表：表里没有的成员留空
 *         （static_assert 的成员数对不齐），表里的成员按处置填——两道关
 *         一起保证函数表没有空函数项。
 *      2. 未实现入口的"记一次后计数"判定
 *         写第一次，之后只计数）。
 *      3. 建屏幕的运行时回调门槛：回调传输 pan_wddm_xport_d3dddi.c 按前缀读
 *         运行时的 D3DDDI_DEVICECALLBACKS，到 WDDM2_1_2 块的
 *         pfnReclaimAllocations3Cb 为止共 53 项（成员表见它的文件头注）；运行
 *         时报的接口版本低于 WDDM2_1_2 时表里没有这些槽位，建设备要拒绝。
 *      4. 新档（WIN8 与 WDDM1_3 块）新成员的入参枚举与位值：开发板没实收过
 *         （接口档升级后运行时才送），按 SDK 头逐值写死并注明出处，单测
 *         逐值输入（D3D9FuncTable_test.cpp），让出、收回与
 *         CreateResource2 的语义见这张矩阵（D3D9Offer.h 的 Offer 部分），
 *         Present1 与 Flush1 的逐值判定在 D3D9Present.h。
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定与表；系统侧（日志、
 *    建屏调用、函数表填写）在 D3D9Adapter.cpp / D3D9State.cpp。
 * 文档：D9-DEV-CREAT
 */

#ifndef D3D10UMD_D3D9_FUNC_TABLE_H
#define D3D10UMD_D3D9_FUNC_TABLE_H

namespace d3d10umd_d9funcs {

/* ------------------------------------------------------------------ */
/* D3D9 的编译档。                                                      */
/*                                                                    */
/* 编译档为 WDDM1_3：0x4002 = D3D_UMD_INTERFACE_VERSION_WDDM1_3          */
/* [SDK: shared/d3dukmdt.h]。这是 D3D9 DDI 最后一次带新呈现与资源入口     */
/* 的档（WIN8 块加让出 / 收回 / CreateResource2，WDDM1_3 块加 Present1 / */
/* Flush1）；之后的档只加驻留与跨进程同步入口（WDDM2_0 的 TrimResidency、*/
/* WDDM2_1_2 的 AcquireResource / ReleaseResource），本前端用不到。       */
/* D3D9Private.h 的 D3D_UMD_INTERFACE_VERSION 与它缺省对齐               */
/* （D3D9Adapter.cpp 用 static_assert 核对）。                           */
/* 结构布局按编译档编：d3dumddi.h 里 WIN7 之上的块按本宏展开，运行时对    */
/* 后续 DDI 按 DriverVersion 出参（D3D9Adapter.cpp 的 D3D9DriverVersion）*/
/* 采用对应档的布局，两边一致。                                          */
/* 旧档验证在本宏定义前外部覆盖：                                        */
/* 外部给 -DD3D9_UMD_COMPILED_VERSION=0x2003 加 D3D9Private.h 退回       */
/* WIN7 档，处置表自动缩返回 121 项。                                      */
#ifndef D3D9_UMD_COMPILED_VERSION
#define D3D9_UMD_COMPILED_VERSION 0x4002
#endif

/* ------------------------------------------------------------------ */
/* D3DDDI_DEVICEFUNCS 的处置表。                                        */
/*                                                                    */
/* 成员名单与顺序取自 SDK 头 [SDK: um/d3dumddi.h]。缺省编译档          */
/* （WDDM1_3）可见 140 项 = 基础段 99 + WIN7 块 22 + WIN8 块 10 +        */
/* WDDM1_3 块 7（含 pfnReserved1 保留槽）+ WDDM1_3 MP 块 2；WDDM2_0 及   */
/* 以后的块不编进本档。旧档（0x2003）编译时只有前 121 项。               */
/*                                                                    */
/* F(成员名, 处置, 第三列)：                                           */
/*   REAL    第三列 = D3D9State.cpp / D3D9Resource.cpp 里的实现函数名； */
/*   NOTIMPL 第三列 = 该成员在 SDK 头里的参数类型（桩的第二个形参，     */
/*                   D3D9State.cpp 按它生成桩，编译器按成员类型逐项核）。*/
/*   RESERVED 第三列不用（pfnReserved1 是运行时的 void* 保留槽，不是函数，*/
/*                   恒 NULL，运行时不调它）。                          */
/*                                                                    */
/* 第三列只在 D3D9State.cpp 展开；单测只取成员名与处置，类型名不被编译。*/
/* 表里不放注释（宏定义里的中文注释在 MSVC 传统预处理器按 GBK 读时会吃  */
/* 掉续行反斜杠），条目级的说明列在这里：                               */
/*   DrawRectPatch / DrawTriPatch：参考实现的入口，恒返回 E_NOTIMPL，记一  */
/*     次名字后计数（四参入口，桩宏只支持两参，计数在 D3D9State.cpp 内联 */
/*     收；运行时只在程序用补多边形时调到）。                              */
/*   LockAsync / UnlockAsync / GetPitch：实现已在 D3D9Resource.cpp（转调 */
/*     Lock/Unlock、读行距），已接进表。                               */
/*   CreateDecodeDevice 到 DecodeExtensionExecute：DXVA2 解码的 7 项，接真
 *     实现（D3D9VideoDecode.cpp），记 REAL。Rename 不是视频入口：它是
 *     LockAsync 带 Discard 之后运行时通知驱动改用改名分配的回调，已是真
 *     实现（空操作，见 D3D9Lock.h 的 PlanRename 与
 *     rk3588gpu-win/docs/d3d9/device/README.md 的"Rename"一节）。 */
/*   CreateVideoProcessDevice 到 VideoProcessBlt：DXVA2 视频处理的 6 项，接真
 *     实现（D3D9VideoProcess.cpp），记 REAL。CreateExtensionDevice 到
 *     ExtensionExecute：扩展设备 3 项；CreateOverlay 到 DestroyOverlay：叠加
 *     6 项。都还是桩（返回 E_NOTIMPL 并记一次名字）。 */
/*   CreateVideoProcessor 到 DestroyVideoProcessor：DXVA-HD 的 7 项，都接真实现
 *     （D3D9VideoProcess.cpp），记 REAL。 */
/*   CreateAuthenticatedChannel 到 DecryptionBlt：认证通道与加解密       */
/*     （内容保护一类）都接真实现，记 REAL，实现在 D3D9Crypto.cpp，判定  */
/*     与原因串在 D3D9Crypto.h。两个建对象的入口清空出参句柄后拒绝，其余  */
/*     十一项拒绝"没有会话或通道"；本驱动没有硬件内容保护。              */
/*   CheckCounterInfo / CheckCounter / SetMarker / SetMarkerMode         */
/*     （WDDM1_3 块）：签名盖不进两参桩宏（VOID 返回、10 参、单参、三参），
 *     按 DrawRectPatch 先例记 REAL、在 D3D9State.cpp 手写桩——第一次记
 *     名字后只计数，返回 E_NOTIMPL（CheckCounterInfo 是 VOID 出参，清零
 *     应答"没有设备相关计数器"后记原因）。
 *   让出（OfferResources）、收回（ReclaimResources）与 CreateResource2
 *     （WIN8 块）：真实现，记 REAL，实现在 D3D9Resource.cpp，判定
 *     在 D3D9Offer.h。Present1 与 Flush1（WDDM1_3 块）：真实现，记
 *     REAL，实现在 D3D9Resource.cpp，判定在 D3D9Present.h。
 *   CheckDirectFlipSupport、CheckMultiPlaneOverlaySupport、
 *     PresentMultiPlaneOverlay 与 CheckPresentDurationSupport：真实现，记
 *     REAL，实现在 D3D9Mpo.cpp，判定在 D3D9Mpo.h。
 *   SetConvolutionKernelMono、ComposeRects（基础段）、Discard（WIN8 块）与
 *     UpdateSubresourceUP（WDDM1_3 块）：真实现，记 REAL，实现在
 *     D3D9Resource.cpp，判定在 D3D9ResOpt.h。卷积核收下记录返回 S_OK；按位合成
 *     核对参数后写原因返回 E_NOTIMPL（本驱动不报 D3DFMT_A1）；丢弃是提示、收下
 *     不做返回 S_OK。其余 WIN8 / WDDM1_3 块新成员：两参桩宏生成桩，第一次被调
 *     记成员名。 */
#define D3D9_DEVICE_FUNCS_BASE(F) \
   F(SetRenderState, REAL, D3D9SetRenderState) \
   F(UpdateWInfo, REAL, D3D9UpdateWInfo) \
   F(ValidateDevice, REAL, D3D9ValidateDevice) \
   F(SetTextureStageState, REAL, D3D9SetTextureStageState) \
   F(SetTexture, REAL, D3D9SetTexture) \
   F(SetPixelShader, REAL, D3D9SetPixelShader) \
   F(SetPixelShaderConst, REAL, D3D9SetPixelShaderConst) \
   F(SetStreamSourceUm, REAL, D3D9SetStreamSourceUm) \
   F(SetIndices, REAL, D3D9SetIndices) \
   F(SetIndicesUm, REAL, D3D9SetIndicesUm) \
   F(DrawPrimitive, REAL, D3D9DrawPrimitive) \
   F(DrawIndexedPrimitive, REAL, D3D9DrawIndexedPrimitive) \
   F(DrawRectPatch, REAL, D3D9DrawRectPatch) \
   F(DrawTriPatch, REAL, D3D9DrawTriPatch) \
   F(DrawPrimitive2, REAL, D3D9DrawPrimitive2) \
   F(DrawIndexedPrimitive2, REAL, D3D9DrawIndexedPrimitive2) \
   F(VolBlt, REAL, D3D9VolBlt) \
   F(BufBlt, REAL, D3D9BufBlt) \
   F(TexBlt, REAL, D3D9TexBlt) \
   F(StateSet, NOTIMPL, D3DDDIARG_STATESET *) \
   F(SetPriority, REAL, D3D9SetPriority) \
   F(Clear, REAL, D3D9Clear) \
   F(UpdatePalette, REAL, D3D9UpdatePalette) \
   F(SetPalette, REAL, D3D9SetPalette) \
   F(SetVertexShaderConst, REAL, D3D9SetVertexShaderConst) \
   F(MultiplyTransform, REAL, D3D9MultiplyTransform) \
   F(SetTransform, REAL, D3D9SetTransform) \
   F(SetViewport, REAL, D3D9SetViewport) \
   F(SetZRange, REAL, D3D9SetZRange) \
   F(SetMaterial, REAL, D3D9SetMaterial) \
   F(SetLight, REAL, D3D9SetLight) \
   F(CreateLight, REAL, D3D9CreateLight) \
   F(DestroyLight, REAL, D3D9DestroyLight) \
   F(SetClipPlane, REAL, D3D9SetClipPlane) \
   F(GetInfo, REAL, D3D9GetInfo) \
   F(Lock, REAL, D3D9Lock) \
   F(Unlock, REAL, D3D9Unlock) \
   F(CreateResource, REAL, D3D9CreateResource) \
   F(DestroyResource, REAL, D3D9DestroyResource) \
   F(SetDisplayMode, REAL, D3D9SetDisplayMode) \
   F(Present, REAL, D3D9Present) \
   F(Flush, REAL, D3D9Flush) \
   F(CreateVertexShaderFunc, REAL, D3D9CreateVertexShaderFunc) \
   F(DeleteVertexShaderFunc, REAL, D3D9DeleteShader) \
   F(SetVertexShaderFunc, REAL, D3D9SetVertexShaderFunc) \
   F(CreateVertexShaderDecl, REAL, D3D9CreateVertexShaderDecl) \
   F(DeleteVertexShaderDecl, REAL, D3D9DeleteShader) \
   F(SetVertexShaderDecl, REAL, D3D9SetVertexShaderDecl) \
   F(SetVertexShaderConstI, REAL, D3D9SetVertexShaderConstI) \
   F(SetVertexShaderConstB, REAL, D3D9SetVertexShaderConstB) \
   F(SetScissorRect, REAL, D3D9SetScissorRect) \
   F(SetStreamSource, REAL, D3D9SetStreamSource) \
   F(SetStreamSourceFreq, REAL, D3D9SetStreamSourceFreq) \
   F(SetConvolutionKernelMono, REAL, D3D9SetConvolutionKernelMono) \
   F(ComposeRects, REAL, D3D9ComposeRects) \
   F(Blt, REAL, D3D9Blt) \
   F(ColorFill, REAL, D3D9ColorFill) \
   F(DepthFill, REAL, D3D9DepthFill) \
   F(CreateQuery, REAL, D3D9CreateQuery) \
   F(DestroyQuery, REAL, D3D9DestroyQuery) \
   F(IssueQuery, REAL, D3D9IssueQuery) \
   F(GetQueryData, REAL, D3D9GetQueryData) \
   F(SetRenderTarget, REAL, D3D9SetRenderTarget) \
   F(SetDepthStencil, REAL, D3D9SetDepthStencil) \
   F(GenerateMipSubLevels, REAL, D3D9GenerateMipSubLevels) \
   F(SetPixelShaderConstI, REAL, D3D9SetPixelShaderConstI) \
   F(SetPixelShaderConstB, REAL, D3D9SetPixelShaderConstB) \
   F(CreatePixelShader, REAL, D3D9CreatePixelShader) \
   F(DeletePixelShader, REAL, D3D9DeleteShader) \
   F(CreateDecodeDevice, REAL, D3D9CreateDecodeDevice) \
   F(DestroyDecodeDevice, REAL, D3D9DestroyDecodeDevice) \
   F(SetDecodeRenderTarget, REAL, D3D9SetDecodeRenderTarget) \
   F(DecodeBeginFrame, REAL, D3D9DecodeBeginFrame) \
   F(DecodeEndFrame, REAL, D3D9DecodeEndFrame) \
   F(DecodeExecute, REAL, D3D9DecodeExecute) \
   F(DecodeExtensionExecute, REAL, D3D9DecodeExtensionExecute) \
   F(CreateVideoProcessDevice, REAL, D3D9CreateVideoProcessDevice) \
   F(DestroyVideoProcessDevice, REAL, D3D9DestroyVideoProcessDevice) \
   F(VideoProcessBeginFrame, REAL, D3D9VideoProcessBeginFrame) \
   F(VideoProcessEndFrame, REAL, D3D9VideoProcessEndFrame) \
   F(SetVideoProcessRenderTarget, REAL, D3D9SetVideoProcessRenderTarget) \
   F(VideoProcessBlt, REAL, D3D9VideoProcessBlt) \
   F(CreateExtensionDevice, NOTIMPL, D3DDDIARG_CREATEEXTENSIONDEVICE *) \
   F(DestroyExtensionDevice, NOTIMPL, HANDLE) \
   F(ExtensionExecute, NOTIMPL, const D3DDDIARG_EXTENSIONEXECUTE *) \
   F(CreateOverlay, NOTIMPL, D3DDDIARG_CREATEOVERLAY *) \
   F(UpdateOverlay, NOTIMPL, const D3DDDIARG_UPDATEOVERLAY *) \
   F(FlipOverlay, NOTIMPL, const D3DDDIARG_FLIPOVERLAY *) \
   F(GetOverlayColorControls, NOTIMPL, D3DDDIARG_GETOVERLAYCOLORCONTROLS *) \
   F(SetOverlayColorControls, NOTIMPL, const D3DDDIARG_SETOVERLAYCOLORCONTROLS *) \
   F(DestroyOverlay, NOTIMPL, const D3DDDIARG_DESTROYOVERLAY *) \
   F(DestroyDevice, REAL, D3D9DestroyDevice) \
   F(QueryResourceResidency, REAL, D3D9QueryResourceResidency) \
   F(OpenResource, REAL, D3D9OpenResource) \
   F(GetCaptureAllocationHandle, REAL, D3D9GetCaptureAllocationHandle) \
   F(CaptureToSysMem, REAL, D3D9CaptureToSysMem) \
   F(LockAsync, REAL, D3D9LockAsync) \
   F(UnlockAsync, REAL, D3D9UnlockAsync) \
   F(Rename, REAL, D3D9Rename) \
   F(CreateVideoProcessor, REAL, D3D9CreateVideoProcessor) \
   F(SetVideoProcessBltState, REAL, D3D9SetVideoProcessBltState) \
   F(GetVideoProcessBltStatePrivate, REAL, D3D9GetVideoProcessBltStatePrivate) \
   F(SetVideoProcessStreamState, REAL, D3D9SetVideoProcessStreamState) \
   F(GetVideoProcessStreamStatePrivate, REAL, D3D9GetVideoProcessStreamStatePrivate) \
   F(VideoProcessBltHD, REAL, D3D9VideoProcessBltHD) \
   F(DestroyVideoProcessor, REAL, D3D9DestroyVideoProcessor) \
   F(CreateAuthenticatedChannel, REAL, D3D9CreateAuthenticatedChannel) \
   F(AuthenticatedChannelKeyExchange, REAL, D3D9AuthenticatedChannelKeyExchange) \
   F(QueryAuthenticatedChannel, REAL, D3D9QueryAuthenticatedChannel) \
   F(ConfigureAuthenticatedChannel, REAL, D3D9ConfigureAuthenticatedChannel) \
   F(DestroyAuthenticatedChannel, REAL, D3D9DestroyAuthenticatedChannel) \
   F(CreateCryptoSession, REAL, D3D9CreateCryptoSession) \
   F(CryptoSessionKeyExchange, REAL, D3D9CryptoSessionKeyExchange) \
   F(DestroyCryptoSession, REAL, D3D9DestroyCryptoSession) \
   F(EncryptionBlt, REAL, D3D9EncryptionBlt) \
   F(GetPitch, REAL, D3D9GetPitch) \
   F(StartSessionKeyRefresh, REAL, D3D9StartSessionKeyRefresh) \
   F(FinishSessionKeyRefresh, REAL, D3D9FinishSessionKeyRefresh) \
   F(GetEncryptionBltKey, REAL, D3D9GetEncryptionBltKey) \
   F(DecryptionBlt, REAL, D3D9DecryptionBlt) \
   F(ResolveSharedResource, REAL, D3D9ResolveSharedResource)
/* WIN8 块（D3D_UMD_INTERFACE_VERSION >= 0x3004
 * [SDK: shared/d3dukmdt.h]）加的 10 项 [SDK: um/d3dumddi.h]。让出
 * （OfferResources）、收回（ReclaimResources）、CreateResource2 与直接翻转、
 * 叠加的三个入口是 REAL；VolBlt1、BufBlt1、TexBlt1 是 REAL（转调旧拷贝入口，
 * 见下面"运行时对函数表的整表校验"：报 WDDM1_3 档时旧入口必须为空，新入口必须
 * 有）；其余是桩。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
#define D3D9_DEVICE_FUNCS_WIN8(F) \
   F(VolBlt1, REAL, D3D9VolBlt1) \
   F(BufBlt1, REAL, D3D9BufBlt1) \
   F(TexBlt1, REAL, D3D9TexBlt1) \
   F(Discard, REAL, D3D9Discard) \
   F(OfferResources, REAL, D3D9OfferResources) \
   F(ReclaimResources, REAL, D3D9ReclaimResources) \
   F(CheckDirectFlipSupport, REAL, D3D9CheckDirectFlipSupport) \
   F(CreateResource2, REAL, D3D9CreateResource2) \
   F(CheckMultiPlaneOverlaySupport, REAL, D3D9CheckMultiPlaneOverlaySupport) \
   F(PresentMultiPlaneOverlay, REAL, D3D9PresentMultiPlaneOverlay)
#else
#define D3D9_DEVICE_FUNCS_WIN8(F)
#endif
/* WDDM1_3 块（D3D_UMD_INTERFACE_VERSION >= 0x4002
 * [SDK: shared/d3dukmdt.h]）加的 9 项 [SDK: um/d3dumddi.h]：M1 段 7 项
 * （pfnReserved1 是运行时保留槽，不是函数）+ MP 段 2 项。Present1 与
 * Flush1 在这里，已是真实现；Present1 的参数类型是 WDDM2_1_4 之前的
 * CONST 版 [SDK: um/d3dumddi.h]。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
#define D3D9_DEVICE_FUNCS_WDDM1_3(F) \
   F(Reserved1, RESERVED, void *) \
   F(Flush1, REAL, D3D9Flush1) \
   F(CheckCounterInfo, REAL, D3D9CheckCounterInfo) \
   F(CheckCounter, REAL, D3D9CheckCounter) \
   F(UpdateSubresourceUP, REAL, D3D9UpdateSubresourceUP) \
   F(Present1, REAL, D3D9Present1) \
   F(CheckPresentDurationSupport, REAL, D3D9CheckPresentDurationSupport) \
   F(SetMarker, REAL, D3D9SetMarker) \
   F(SetMarkerMode, REAL, D3D9SetMarkerMode)
#else
#define D3D9_DEVICE_FUNCS_WDDM1_3(F)
#endif
#define D3D9_DEVICE_FUNCS(F) \
   D3D9_DEVICE_FUNCS_BASE(F) \
   D3D9_DEVICE_FUNCS_WIN8(F) \
   D3D9_DEVICE_FUNCS_WDDM1_3(F)

enum FuncKind {
   FUNC_REAL = 0,    /* 有实现 */
   FUNC_NOTIMPL,     /* 未实现：记一次函数名后只计数，返回 E_NOTIMPL */
   FUNC_RESERVED,    /* 运行时保留槽（pfnReserved1），不是函数，恒 NULL */
};

/* 成员总数：0 + 1 + 1 + …（表里每项 +1）。 */
#define D3D9_FUNC_COUNT_ITEM(name, kind, third) +1
static const unsigned FUNC_COUNT =
   0 D3D9_DEVICE_FUNCS(D3D9_FUNC_COUNT_ITEM);

/* NOTIMPL 项数：REAL 记 0、NOTIMPL 记 +1、RESERVED 记 0。 */
#define D3D9_FUNC_KIND_ITEM_REAL(name, third) +0
#define D3D9_FUNC_KIND_ITEM_NOTIMPL(name, third) +1
#define D3D9_FUNC_KIND_ITEM_RESERVED(name, third) +0
#define D3D9_FUNC_KIND_ITEM(name, kind, third) D3D9_FUNC_KIND_ITEM_##kind(name, third)
static const unsigned FUNC_NOTIMPL_COUNT =
   0 D3D9_DEVICE_FUNCS(D3D9_FUNC_KIND_ITEM);

/* ------------------------------------------------------------------ */
/* 运行时对函数表的整表校验。                                           */
/*                                                                    */
/* d3d9.dll 在驱动的 pfnCreateDevice 返回 S_OK 之后按 DriverVersion 查函数 */
/* 表，不合规就当驱动建设备失败：销毁设备（调 pfnDestroyDevice），      */
/* CreateDevice/CreateDeviceEx 返回 D3DERR_NOTAVAILABLE（0x8876086a），中间 */
/* 不再调任何设备入口。规则取自电脑上 x64 d3d9.dll 10.0.26100.9549 的     */
/* 反汇编（建设备函数在 0x18006d71c 起判"WDDM1_3 表"，0x18006e4e0 的函数 */
/* 逐条查，每条违规对应一个调试串"UMD did not provide non-null pfnX1, and */
/* null pfnX."）（开发板的 ARM64X 版同一版本号，没有逐条核对）[推断]：    */
/*   1. "WDDM1_3 表"：DriverVersion >= 0x4001，且 Flush1、CheckCounterInfo、*/
/*      CheckCounter、UpdateSubresourceUP、Present1 都非空（DriverVersion   */
/*      大于 0x4001 时还要 SetMarker、SetMarkerMode 非空）。               */
/*   2. DriverVersion >= 0x4002（WDDM1_3）时：BufBlt、TexBlt、VolBlt、     */
/*      CreateResource 必须为空，对应的 BufBlt1、TexBlt1、VolBlt1、        */
/*      CreateResource2 必须非空；是"WDDM1_3 表"时 Flush、Present 也必须为 */
/*      空，Flush1、Present1 必须非空。                                    */
/*   3. DriverVersion >= 0x6001（WDDM2_1_2）时 AcquireResource、           */
/*      ReleaseResource 必须非空（本前端报不到这一档）。                    */
/* 电脑上实测：NVIDIA 驱动的函数表本来合规，只让 pfnBufBlt 非空，      */
/* CreateDeviceEx 就返回 0x8876086a；开发板本驱动报 0x4002、旧入口都非空， */
/* 建设备是同一个返回码，日志里驱动的 CreateDevice 之后没有任何入口调用。 */

/* 函数表里与校验有关的成员非空与否。 */
struct FuncsShape {
   bool vol_blt, buf_blt, tex_blt, create_resource, flush, present;
   bool vol_blt1, buf_blt1, tex_blt1, create_resource2;
   bool flush1, check_counter_info, check_counter, update_subresource_up, present1;
   bool set_marker, set_marker_mode;
   bool acquire_resource, release_resource;
};

/* 违规位，按运行时检查的次序。 */
static const unsigned FUNCS_RULE_BUFBLT = 0x01u;
static const unsigned FUNCS_RULE_TEXBLT = 0x02u;
static const unsigned FUNCS_RULE_VOLBLT = 0x04u;
static const unsigned FUNCS_RULE_CREATERESOURCE = 0x08u;
static const unsigned FUNCS_RULE_FLUSH = 0x10u;
static const unsigned FUNCS_RULE_PRESENT = 0x20u;
static const unsigned FUNCS_RULE_SYNC = 0x40u;

static const unsigned FUNCS_VERSION_WDDM13_TABLE = 0x4001u;
static const unsigned FUNCS_VERSION_WDDM1_3 = 0x4002u;
static const unsigned FUNCS_VERSION_WDDM2_1_2 = 0x6001u;

inline bool
RuntimeWddm13Table(unsigned driver_version, const FuncsShape &s)
{
   if (driver_version < FUNCS_VERSION_WDDM13_TABLE)
      return false;
   if (!s.flush1 || !s.check_counter_info || !s.check_counter ||
       !s.update_subresource_up || !s.present1)
      return false;
   if (driver_version > FUNCS_VERSION_WDDM13_TABLE &&
       (!s.set_marker || !s.set_marker_mode))
      return false;
   return true;
}

/* 回违规位的并集（0 = 运行时接受）。 */
inline unsigned
RuntimeFuncsViolations(unsigned driver_version, const FuncsShape &s)
{
   unsigned bad = 0;
   if (driver_version >= FUNCS_VERSION_WDDM1_3) {
      if (s.buf_blt || !s.buf_blt1)
         bad |= FUNCS_RULE_BUFBLT;
      if (s.tex_blt || !s.tex_blt1)
         bad |= FUNCS_RULE_TEXBLT;
      if (s.vol_blt || !s.vol_blt1)
         bad |= FUNCS_RULE_VOLBLT;
      if (s.create_resource || !s.create_resource2)
         bad |= FUNCS_RULE_CREATERESOURCE;
      if (RuntimeWddm13Table(driver_version, s)) {
         if (s.flush || !s.flush1)
            bad |= FUNCS_RULE_FLUSH;
         if (s.present || !s.present1)
            bad |= FUNCS_RULE_PRESENT;
      }
   }
   if (driver_version >= FUNCS_VERSION_WDDM2_1_2 &&
       (!s.acquire_resource || !s.release_resource))
      bad |= FUNCS_RULE_SYNC;
   return bad;
}

/* 违规位的名字（日志用，取最低一位）。 */
inline const char *
FuncsRuleName(unsigned bad)
{
   if (bad & FUNCS_RULE_BUFBLT)
      return "BufBlt-must-be-null-BufBlt1-set";
   if (bad & FUNCS_RULE_TEXBLT)
      return "TexBlt-must-be-null-TexBlt1-set";
   if (bad & FUNCS_RULE_VOLBLT)
      return "VolBlt-must-be-null-VolBlt1-set";
   if (bad & FUNCS_RULE_CREATERESOURCE)
      return "CreateResource-must-be-null-CreateResource2-set";
   if (bad & FUNCS_RULE_FLUSH)
      return "Flush-must-be-null-Flush1-set";
   if (bad & FUNCS_RULE_PRESENT)
      return "Present-must-be-null-Present1-set";
   if (bad & FUNCS_RULE_SYNC)
      return "AcquireResource-ReleaseResource-must-be-set";
   return "ok";
}

/* 按报给运行时的 DriverVersion 定函数表的形状：WDDM1_3 档起旧的拷贝、建资源、
 * Flush、Present 入口留空，运行时改调 1/2 号入口（本前端的 1/2 号入口都有
 * 实现，Flush1、Present1 见 D3D9Present.h）；退返回 Win7 档时运行时只认前
 * 121 项，用旧入口。 */
inline bool
LegacyEntriesNullFor(unsigned driver_version)
{
   return driver_version >= FUNCS_VERSION_WDDM1_3;
}

/* ------------------------------------------------------------------ */
/* 新档新成员的入参枚举与位值。                                          */
/*                                                                    */
/* 开发板没实收过（接口档升级后运行时才送这些入口），按 SDK 头逐值写死并   */
/* 注明出处；单测逐值输入（D3D9FuncTable_test.cpp 第 4 组），让出、收回、 */
/* CreateResource2、Present1 与 Flush1 的语义按这张矩阵。                */
/*                                                                    */

/* D3DDDI_FLUSH_FLAGS：Flush1 的入参。SDK 只定义 TRIM_MEMORY 一个值，   */
/* 0 是普通 flush（运行时送 0 表示"只冲批不裁内存"），1 / 3 未定义       */
/* [SDK: um/d3dumddi.h]。Flush1 的实现按这张表冲批：TRIM 与             */
/* 未定义位都照冲并记一次（判定在 D3D9Present.h 的 Flush1TrimRequested /  */
/* Flush1UnknownBits）。 */
static const unsigned FLUSH_FLAG_NONE = 0x0u;
static const unsigned FLUSH_FLAG_TRIM_MEMORY = 0x2u;

/* D3DDDI_COPY_FLAGS：WIN8 块新拷贝入口（VolBlt1 一族）与 Discard 的     */
/* CopyFlags [SDK: um/d3dumddi.h]。 */
static const unsigned COPY_FLAG_NO_OVERWRITE = 0x1u;
static const unsigned COPY_FLAG_DISCARD = 0x2u;

/* D3DDDI_OFFER_PRIORITY：OfferResources 的入参 [SDK: shared/d3dukmdt.h
 * :493-500]。枚举外（5 起、全 1）按拒绝记原因处理。 */
static const unsigned OFFER_PRIORITY_NONE = 0u;    /* 不让出 */
static const unsigned OFFER_PRIORITY_LOW = 1u;     /* 内容没用处 */
static const unsigned OFFER_PRIORITY_NORMAL = 2u;  /* 有用、易重生成 */
static const unsigned OFFER_PRIORITY_HIGH = 3u;    /* 有用、难重生成 */
static const unsigned OFFER_PRIORITY_AUTO = 4u;    /* VidMm 按逐出优先级定 */

/* D3DDDI_RESOURCEFLAGS2 的位值（CreateResource2 的 Flags2，本档位段到   */
/* IsDisplayable 为止 [SDK: shared/d3dukmdt.h]）。 */
static const unsigned RESFLAGS2_VIDEO_ENCODER = 0x1u;
static const unsigned RESFLAGS2_USER_MEMORY = 0x2u;
static const unsigned RESFLAGS2_CROSS_ADAPTER = 0x4u;
static const unsigned RESFLAGS2_IS_DISPLAYABLE = 0x8u;

/* D3DDDIARG_PRESEN 的形态（本档 = WDDM2_1_4 之前的 CONST 入参版，     */
/* WDDM2_1_2 之前的成员数：源数组 + 目的 + 标志 + 脏矩形，没有            */
/* BackBufferMultiplicity [SDK: um/d3dumddi.h]）。源数组一     */
/* 项是 D3DDDIARG_PRESENTSURFACE（资源句柄 + 子资源号）。多源呈现：一次  */
/* 交帧回调只带一个 hSrcAllocation，只交第 0 个源，第 1 个源起只记日志  */
/* （UmdPolicy.h 的 SubmitPresent1Surfaces；入参核对在同一文件的        */
/* CheckPresent1Args）。                                                 */
static const unsigned PRESENT1_SRC_SINGLE = 1u;

/* ------------------------------------------------------------------ */
/* 未实现入口的"记一次后计数"。                                         */
/* ------------------------------------------------------------------ */

struct NotImplSlot {
   unsigned logged;   /* 0 = 还没写过名字 */
   unsigned count;    /* 命中次数，含第一次 */
};

/* 未实现的入口命中一次：第一次（返回 true）由调用方写一行带函数名的日志，
 * 之后只计数不写。D3D9 的 DDI 在运行时的应用线程上进
 * 来，计数的竞争最多丢计数，与 Debug.h 限频口的口径相同。 */
inline bool
NotImplHit(NotImplSlot *slot)
{
   slot->count++;
   if (slot->logged)
      return false;
   slot->logged = 1;
   return true;
}

/* ------------------------------------------------------------------ */
/* 建屏幕的运行时回调门槛。                                             */
/* ------------------------------------------------------------------ */

/* 回调传输按前缀读运行时设备回调表，到 WDDM2_1_2 块的
 * pfnReclaimAllocations3Cb 为止（53 项，成员表见 pan_wddm_xport_d3dddi.c 的
 * 文件头注与誊写表）。运行时报的接口版本低于 WDDM2_1_2 时它的表里没有这些
 * 槽位，建设备要拒绝——写清对象与取值（D3D9Adapter.cpp）。
 * [SDK: shared/d3dukmdt.h；pan_wddm_xport_d3dddi.c 文件头注第 1 条] */
static const unsigned SCREEN_VERSION_MIN = 0x6001u;
static const unsigned RT_CALLBACK_COUNT = 53u;

inline bool
ScreenCallbacksAccepted(unsigned version)
{
   return version >= SCREEN_VERSION_MIN;
}

/* 回调副本的容量与按接口版本拷的项数。副本按回调传输誊写的整张前缀开
 * （RT_CALLBACK_CAP 项，到 WDDM2_5_2 块的 pfnSubmitPresentToHwQueueCb），先清零
 * 再拷。运行时报的接口版本不低于 WDDM2_2_1 时拷到硬件队列五项为止
 * （RT_CALLBACK_HWQ_COUNT 项）：传输据此在系统打开硬件调度时建硬件队列；
 * 拷少了它只见到空指针，按"回调缺项、未打开"建不带 HwQueueSupported 的上下文，
 * 硬件调度打开时这样的上下文建不成（开发板实测建上下文回调回 E_FAIL）。版本低于
 * WDDM2_2_1 时只拷 RT_CALLBACK_COUNT 项，其后保持 0：运行时的表里没有那些槽位，
 * 传输读到的是 0 而不是副本以外的内存。
 * [SDK: um/d3dumddi.h 的 D3DDDI_DEVICECALLBACKS，shared/d3dukmdt.h；
 *  pan_wddm_xport_d3dddi.c 的誊写表与成员序号断言] */
static const unsigned RT_CALLBACK_HWQ_VERSION_MIN = 0x7000u;
static const unsigned RT_CALLBACK_HWQ_COUNT = 62u;
static const unsigned RT_CALLBACK_CAP = 64u;

inline unsigned
RtCallbackCopyCount(unsigned version)
{
   return version >= RT_CALLBACK_HWQ_VERSION_MIN ? RT_CALLBACK_HWQ_COUNT
                                                 : RT_CALLBACK_COUNT;
}

/* ------------------------------------------------------------------ */
/* 运行时回调的诊断包装：槽号与参数结构的镜像。                          */
/* ------------------------------------------------------------------ */

/* 回调传输提交、等 GPU 时走的几个运行时回调在 D3DDDI_DEVICECALLBACKS 里的
 * 槽号（0 起）[SDK: um/d3dumddi.h]：基础段 22 项
 * （0～21）、WIN8 块 6 项（22～27）、WDDM1_3 块 1 项（28，pfnLogUMDMarkerCb），
 * WDDM2_0 块从 29 起。本前端按 WDDM1_3 档编译，WDDM2_0 块的成员在声明里看
 * 不到，只能按槽号取；D3D9Adapter.cpp 用 offsetof(pfnLogUMDMarkerCb) 对锚点。 */
static const unsigned RT_CB_LOG_UMD_MARKER = 28u;      /* WDDM1_3 块（锚点） */
static const unsigned RT_CB_WAIT_FROM_GPU = 33u;       /* pfnWaitForSynchronizationObjectFromGpuCb */
static const unsigned RT_CB_SIGNAL_FROM_GPU = 34u;     /* pfnSignalSynchronizationObjectFromGpuCb */
static const unsigned RT_CB_CREATE_PAGING_QUEUE = 35u; /* pfnCreatePagingQueueCb */
static const unsigned RT_CB_SUBMIT_COMMAND = 45u;      /* pfnSubmitCommandCb */

/* D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU 与 ...SIGNAL...FROMGPU 的镜像
 * [SDK: um/d3dumddi.h]：两者前四个成员相同，尾部是 64 字节的联合。
 * 联合里有 UINT64 成员，按 8 字节对齐：64 位档值数组指针在偏移 24、总长 88；
 * 32 位档（x86）在偏移 16、总长 80。 */
struct RtCbFenceFromGpu
{
   void *hContext;
   unsigned ObjectCount;
   const unsigned *ObjectHandleArray;
   union {
      const unsigned long long *MonitoredFenceValueArray;
      unsigned long long Reserved[8];
   };
};

/* D3DDDICB_CREATEPAGINGQUEUE 的镜像 [SDK: um/d3dumddi.h]：
 * 64 位档总长 32（指针在偏移 16），32 位档总长 20（指针在偏移 12）。 */
struct RtCbCreatePagingQueue
{
   unsigned Priority;
   unsigned hPagingQueue;
   unsigned hSyncObject;
   void *FenceValueCPUVirtualAddress;
   unsigned PhysicalAdapterIndex;
};

/* 两个镜像在指针宽 ptr_bytes 下按 SDK 布局应有的总长，D3D9Adapter.cpp 按当前
 * 档 static_assert，失败行里也打出来（32 位与 64 位进程对照看）。 */
constexpr unsigned
RtCbFenceFromGpuSize(unsigned ptr_bytes)
{
   return ptr_bytes == 8u ? 88u : 80u;
}

constexpr unsigned
RtCbCreatePagingQueueSize(unsigned ptr_bytes)
{
   return ptr_bytes == 8u ? 32u : 20u;
}

/* 收回回调（pfnReclaimAllocations2Cb / 3Cb）不包。32 位 d3d9.dll 在收回返回
 * S_OK 时交回未初始化的 PagingFenceValue，这个值由 kmod 的
 * pan_wddm_kmod_bo_reclaim 按返回码舍弃，对每一个运行时都生效。诊断包装做不到
 * 这一点：它按进程只记第一份运行时的原函数，进程里先建过 DirectDraw
 * （OpenAdapter 的 Interface 为 7）的设备时，之后 D3D9 设备的槽位一律不包。 */

} /* namespace d3d10umd_d9funcs */

#endif /* D3D10UMD_D3D9_FUNC_TABLE_H */
