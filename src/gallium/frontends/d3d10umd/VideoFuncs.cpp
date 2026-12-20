/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoFuncs.cpp --
 *    D3D11 视频接口的函数表骨架与子对象入口（VID-D11V 工作流，本模块）。
 *
 *    内容：五版视频函数表的登记与填表函数、VideoRetrieveSubObject（运行时
 *    经建设备时交出的 pfnRetrieveSubObject 按子对象号取表）、VideoDevice 的
 *    建与拆。CreateDevice 侧的接线（panfrost 屏且接口 11.1 及以上才建
 *    VideoDevice 并写入口指针；软件屏一字不写、行为不变）在 Device.cpp。
 *
 *    表来源：WDK 头 d3d10umddi.h 的五张 VIDEODEVICEFUNCS 表与子对象号定义
 *    （d3d111video / wddm2.0 / wddm2.1 / wddm2.4rs4 / wddm2.4）：
 *      号 2 = 11.1 表 81 项；号 3 = 2.0 表 94 项；号 5 = 2.1 表 96 项；
 *      号 6 = 2.4 RS4_0 表 96 项；号 7 = 2.4 表 97 项。五版差异与依据见
 *      rk3588gpu-win/docs/video/d3d11-video/caps/design.md。
 *    运行时按子对象号整表重填，与 VIDEO_INPUT 里的 Relocate 无关（填表函数
 *    每次把整张表清零再逐项登记，指向本目录的各个实现）。
 *
 *    实现分布：五版表的每一项都指向实现，入口按功能分组在本目录的
 *    VideoCaps.cpp、VideoCrypto.cpp、VideoDecoder.cpp、VideoSubmit.cpp、
 *    VideoProcessor.cpp 与 VideoProcessorBlt.cpp；填表函数只登记入口名，
 *   表里没有占位函数。
 *
 *    加锁：装了设备锁的设备（自由线程开关开、建设备时没带单线程标志）整张表
 *    改成取同一把设备锁的转发，与立即上下文、DXGI 表同一把锁；开关关或带单
 *    线程标志时不装，表里直接是原实现。转发的原实现来自进程内每版一份的副本
 *    （运行时给的这块表内存可能每次取表都换位置）。
 * 文档：VID-D11V
 */

#include "State.h"
#include "Debug.h"
#include "Video.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>   /* /alternatename 空实现回 -ENOSYS */



/* ---- 表结构与 VIDEO_INPUT 的编译期核对（对照 WDK 头） ---- */

/* VIDEO_INPUT = Relocate（BOOL）+ 对应版本的表指针：RetrieveSubObject 的
 * ParamSize 核对以这些 sizeof 为准；x64 里 Relocate 后有 4 字节补齐，表指针
 * 落在指针宽度处，x86 里紧邻，两种架构上偏移一致。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_INPUT) == 2 * sizeof(void *),
              "11.1 video input: BOOL + table pointer");
static_assert(offsetof(D3D11_1DDI_VIDEO_INPUT, p11VideoDeviceFuncs) ==
              sizeof(void *), "11.1 video input: table pointer offset");
static_assert(sizeof(D3DWDDM2_0DDI_VIDEO_INPUT) == 2 * sizeof(void *),
              "2.0 video input: BOOL + table pointer");
static_assert(offsetof(D3DWDDM2_0DDI_VIDEO_INPUT, pWDDM2_0VideoDeviceFuncs) ==
              sizeof(void *), "2.0 video input: table pointer offset");
static_assert(sizeof(D3DWDDM2_1DDI_VIDEO_INPUT) == 2 * sizeof(void *),
              "2.1 video input: BOOL + table pointer");
static_assert(offsetof(D3DWDDM2_1DDI_VIDEO_INPUT, pWDDM2_1VideoDeviceFuncs) ==
              sizeof(void *), "2.1 video input: table pointer offset");
static_assert(sizeof(D3DWDDM2_4DDI_VIDEO_INPUT_RS4_0) == 2 * sizeof(void *),
              "2.4 RS4_0 video input: BOOL + table pointer");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEO_INPUT_RS4_0, pWDDM2_4VideoDeviceFuncs) ==
              sizeof(void *), "2.4 RS4_0 video input: table pointer offset");
static_assert(sizeof(D3DWDDM2_4DDI_VIDEO_INPUT) == 2 * sizeof(void *),
              "2.4 video input: BOOL + table pointer");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEO_INPUT, pWDDM2_4VideoDeviceFuncs) ==
              sizeof(void *), "2.4 video input: table pointer offset");

/* 五版表的项数 = 指针宽度的整数倍，且同名项跨版本同偏移（前部同名同序）：
 * 五版表用同一套实现逐项填满，项数与指针宽度靠这组断言作为最后的处理。 */
static_assert(sizeof(D3D11_1DDI_VIDEODEVICEFUNCS) == 81 * sizeof(void *),
              "11.1 video table: 81 entries");
static_assert(sizeof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS) == 94 * sizeof(void *),
              "2.0 video table: 94 entries");
static_assert(sizeof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS) == 96 * sizeof(void *),
              "2.1 video table: 96 entries");
static_assert(sizeof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0) == 96 * sizeof(void *),
              "2.4 RS4_0 video table: 96 entries");
static_assert(sizeof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS) == 97 * sizeof(void *),
              "2.4 video table: 97 entries");

/* 11.1 段（前 81 项）在五版表同名同序。 */
static_assert(offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle) ==
              offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle),
              "2.0 video table: 11.1 part is same-named and same-ordered");
static_assert(offsetof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle) ==
              offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle),
              "2.1 video table: 11.1 part is same-named and same-ordered");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0, pfnGetCaptureHandle) ==
              offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle),
              "2.4 RS4_0 video table: 11.1 part is same-named and same-ordered");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle) ==
              offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnGetCaptureHandle),
              "2.4 video table: 11.1 part is same-named and same-ordered");

/* 2.0 段（前 94 项）在 2.1 / RS4_0 / 2.4 表同名同序（2.4 RS4_0 的
 * SubmitBuffers2 顶掉 2.0 SubmitBuffers1 的槽位、2.4 的 Negotiate 换签名，
 * 槽位本身不动，见下面两组专项断言）。 */
static_assert(offsetof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS, pfnGetCryptoSessionPrivateDataSize) ==
              offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnGetCryptoSessionPrivateDataSize),
              "2.1 video table: 2.0 part is same-named and same-ordered");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0, pfnGetCryptoSessionPrivateDataSize) ==
              offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnGetCryptoSessionPrivateDataSize),
              "2.4 RS4_0 video table: 2.0 part is same-named and same-ordered");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnGetCryptoSessionPrivateDataSize) ==
              offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnGetCryptoSessionPrivateDataSize),
              "2.4 video table: 2.0 part is same-named and same-ordered");

/* RS4_0：开始帧换带直方图的签名（槽位不动），SubmitBuffers1 的槽换成
 * SubmitBuffers2（缓冲描述也换版）。 */
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0, pfnVideoDecoderBeginFrame) ==
              offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnVideoDecoderBeginFrame),
              "2.4 RS4_0 video table: BeginFrame slot keeps its position (signature changed)");
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0, pfnVideoDecoderSubmitBuffers2) ==
              offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnVideoDecoderSubmitBuffers1),
              "2.4 RS4_0 video table: SubmitBuffers2 takes the 2.0 SubmitBuffers1 slot");

/* 2.4：MT 项追加在 2.1 表之后（97 = 96 + 1）。 */
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnNegotiateCryptoSessionKeyExchangeMT) ==
               sizeof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS),
               "2.4 video table: MT entry appended after the 2.1 table");


/* ----  加密会话与认证通道入口的声明（实现在 VideoCrypto.cpp）----
 * 受保护内容属暂缓模块（做法第 12 条）：报无保护能力、建加密会话与认证通道回
 * E_NOTIMPL、CalcPrivate*Size 回最小大小。原型逐参数抄自 WDK 头 d3d10umddi.h
 * 的加密与认证通道 typedef；x86 的 __stdcall 由 APIENTRY 带上。
 * NegotiateCryptoSessionKeyExchange 在 2.4 表换了签名，MT 项与非 MT 项共用 2.4
 * 型签名但各用一份实现（日志能分开是哪个槽），故这里三型三份。 */

HRESULT APIENTRY VideoCryptoGetContentProtectionCaps(
   D3D10DDI_HDEVICE, CONST GUID *, CONST GUID *,
   D3D11_1DDI_VIDEO_CONTENT_PROTECTION_CAPS *);
HRESULT APIENTRY VideoCryptoGetCryptoKeyExchangeType(
   D3D10DDI_HDEVICE, CONST GUID *, CONST GUID *, UINT, GUID *);
SIZE_T APIENTRY VideoCryptoCalcPrivateCryptoSessionSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATECRYPTOSESSION *);
HRESULT APIENTRY VideoCryptoCreateCryptoSession(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATECRYPTOSESSION *,
   D3D11_1DDI_HCRYPTOSESSION, D3D11_1DDI_HRTCRYPTOSESSION);
VOID APIENTRY VideoCryptoDestroyCryptoSession(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION);
HRESULT APIENTRY VideoCryptoCryptoSessionGetHandle(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, HANDLE *);
VOID APIENTRY VideoCryptoGetCertificateSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDI_CERTIFICATE_INFO *, UINT *);
VOID APIENTRY VideoCryptoGetCertificate(
   D3D10DDI_HDEVICE, CONST D3D11_1DDI_CERTIFICATE_INFO *, UINT, BYTE *);
HRESULT APIENTRY VideoCryptoNegotiateCryptoSessionKeyExchange(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, UINT, BYTE *);
HRESULT APIENTRY VideoCryptoNegotiateCryptoSessionKeyExchange2_4(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION,
   D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAGS, UINT, BYTE *);
HRESULT APIENTRY VideoCryptoNegotiateCryptoSessionKeyExchangeMT(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION,
   D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAGS, UINT, BYTE *);
VOID APIENTRY VideoCryptoEncryptionBlt(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, D3D10DDI_HRESOURCE,
   D3D10DDI_HRESOURCE, UINT, CONST VOID *);
VOID APIENTRY VideoCryptoDecryptionBlt(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, D3D10DDI_HRESOURCE,
   D3D10DDI_HRESOURCE, CONST D3D11_1DDI_ENCRYPTED_BLOCK_INFO *, UINT,
   CONST VOID *, UINT, CONST VOID *);
VOID APIENTRY VideoCryptoStartSessionKeyRefresh(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, UINT, VOID *);
VOID APIENTRY VideoCryptoFinishSessionKeyRefresh(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION);
VOID APIENTRY VideoCryptoGetEncryptionBltKey(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, UINT, VOID *);
SIZE_T APIENTRY VideoCryptoCalcPrivateAuthenticatedChannelSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEAUTHENTICATEDCHANNEL *);
HRESULT APIENTRY VideoCryptoCreateAuthenticatedChannel(
   D3D10DDI_HDEVICE, D3D11_1DDIARG_CREATEAUTHENTICATEDCHANNEL *,
   D3D11_1DDI_HAUTHCHANNEL, D3D11_1DDI_HRTAUTHCHANNEL);
VOID APIENTRY VideoCryptoDestroyAuthenticatedChannel(
   D3D10DDI_HDEVICE, D3D11_1DDI_HAUTHCHANNEL);
HRESULT APIENTRY VideoCryptoNegotiateAuthenticatedChannelKeyExchange(
   D3D10DDI_HDEVICE, D3D11_1DDI_HAUTHCHANNEL, UINT, VOID *);
HRESULT APIENTRY VideoCryptoQueryAuthenticatedChannel(
   D3D10DDI_HDEVICE, D3D11_1DDI_HAUTHCHANNEL, UINT, CONST VOID *, UINT, VOID *);
HRESULT APIENTRY VideoCryptoConfigureAuthenticatedChannel(
   D3D10DDI_HDEVICE, D3D11_1DDI_HAUTHCHANNEL, UINT, CONST VOID *,
   D3D11_1DDI_AUTHENTICATED_CONFIGURE_OUTPUT *);
VOID APIENTRY VideoCryptoGetCaptureHandle(
   D3D10DDI_HDEVICE, D3D11_1DDI_GETCAPTUREHANDLEDATA *);
HRESULT APIENTRY VideoCryptoGetDataForNewHardwareKey(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION, UINT, const void *, UINT64 *);
VOID APIENTRY VideoCryptoCheckCryptoSessionStatus(
   D3D10DDI_HDEVICE, D3D11_1DDI_HCRYPTOSESSION,
   D3DWDDM2_0DDI_CRYPTO_SESSION_STATUS *);
VOID APIENTRY VideoCryptoGetCryptoSessionPrivateDataSize(
   D3D10DDI_HDEVICE, CONST GUID *, CONST GUID *, CONST GUID *, UINT *, UINT *);


/* 解码器建毁的五个入口与 2.0 的两个下采样入口（VideoDecoder.cpp 实现，本文件
 * 的五版表在这里挂名；Video.h 里没有这些声明，故就近声明，先例为本文件上方的
 * VideoCrypto* 声明段）。VideoDecoderDestroyDeviceContext 由 DestroyVideoDevice
 * 调，拆本设备的视频上下文。 */
SIZE_T  APIENTRY VideoDecCalcPrivateSize(D3D10DDI_HDEVICE,
                                         CONST D3D11_1DDIARG_CREATEVIDEODECODER *);
HRESULT APIENTRY VideoDecCreate(D3D10DDI_HDEVICE,
                                CONST D3D11_1DDIARG_CREATEVIDEODECODER *,
                                D3D11_1DDI_HDECODE, D3D11_1DDI_HRTDECODE);
VOID    APIENTRY VideoDecDestroy(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE);
HRESULT APIENTRY VideoDecExtension(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE,
                                   CONST D3D11_1DDIARG_VIDEODECODEREXTENSION *);
HRESULT APIENTRY VideoDecGetHandle(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, HANDLE *);
HRESULT APIENTRY VideoDecEnableDownsampling(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, D3DDDI_COLOR_SPACE_TYPE,
   CONST D3D11_1DDI_VIDEO_DECODER_DESC *, D3DDDI_COLOR_SPACE_TYPE, UINT);
HRESULT APIENTRY VideoDecUpdateDownsampling(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, CONST D3D11_1DDI_VIDEO_DECODER_DESC *,
   D3DDDI_COLOR_SPACE_TYPE);

void VideoDecoderDestroyDeviceContext(VideoDevice *vid);

/* 解码器输出视图的三个入口（VideoDecoder.cpp 实现，本文件的五版表在这里挂名；
 * Video.h 里没有这些声明，故就近声明，先例为上方的解码器声明段）。 */
SIZE_T  APIENTRY VideoDecOutputViewCalcSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *);
HRESULT APIENTRY VideoDecOutputViewCreate(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *,
   D3D11_1DDI_HVIDEODECODEROUTPUTVIEW, D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW);
VOID    APIENTRY VideoDecOutputViewDestroy(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW);

/* 开始帧的三个版本与提交缓冲的三个入口（VideoSubmit.cpp 实现，
 * 本文件的五版表在这里挂名；Video.h 不在本文件范围，故就近声明，先例上方 、
 *  的声明段）。三个提交入口的说明符与参数（含子样本映射与两个条带块计数）
 * 逐项对照 WDK 头的 typedef。 */
HRESULT APIENTRY VideoSubmitBeginFrame11_1(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE,
   CONST D3D11_1DDIARG_VIDEODECODERBEGINFRAME *);
HRESULT APIENTRY VideoSubmitBeginFrame2_4(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE,
   CONST D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME *);
HRESULT APIENTRY VideoSubmitBeginFrameRS4_0(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE,
   CONST D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME_RS4_0 *);
HRESULT APIENTRY VideoSubmitBuffers(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, UINT,
   CONST D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *);
HRESULT APIENTRY VideoSubmitBuffers1(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, UINT,
   CONST D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *);
HRESULT APIENTRY VideoSubmitBuffers2(
   D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, UINT,
   CONST D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC *);
VOID APIENTRY VideoSubmitEndFrame(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE);


/* 视频处理器的枚举器与能力十个入口（VideoProcessor.cpp 实现，本文件的五版表
 * 在这里挂名；Video.h 不在本文件范围，故就近声明，先例上方解码器、输出视图与
 * 提交的声明段）。原型逐参数抄自 WDK 头的视频处理器 typedef；2.0 的格式转换
 * 核对与行为提示只在 2.0 起的表里。枚举器与能力的取值都在 VideoProcessorState.h。 */
SIZE_T  APIENTRY VideoVpCalcEnumSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *);
HRESULT APIENTRY VideoVpCreateEnum(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *,
   D3D11_1DDI_HVIDEOPROCESSORENUM, D3D11_1DDI_HRTVIDEOPROCESSORENUM);
VOID    APIENTRY VideoVpDestroyEnum(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM);
VOID    APIENTRY VideoVpCheckFormat(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, DXGI_FORMAT, UINT *);
VOID    APIENTRY VideoVpGetCaps(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
   D3D11_1DDI_VIDEO_PROCESSOR_CAPS *);
VOID    APIENTRY VideoVpGetRateConversionCaps(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT,
   D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *);
VOID    APIENTRY VideoVpGetCustomRate(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT, UINT,
   D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE *);
VOID    APIENTRY VideoVpGetFilterRange(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
   D3D11_1DDI_VIDEO_PROCESSOR_FILTER, D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE *);
VOID    APIENTRY VideoVpCheckFormatConversion(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
   D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION *);
HRESULT APIENTRY VideoVpGetBehaviorHints(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, UINT, DXGI_FORMAT, UINT,
   CONST D3DWDDM2_0DDI_VIDEO_PROCESSOR_STREAM_BEHAVIOR_HINT *, UINT *);

/* 处理器对象与状态入口（VideoProcessor.cpp 实现，本文件的五版表在这里挂名）。
 * 原型逐参数抄自 WDK 头的视频处理器 typedef；2.0 的颜色空间 1、着色器用途与
 * 镜像只在 2.0 起的表里，2.1 的 HDR 元数据只在 2.1 起的表里。状态只记进
 * VideoProcessorState.h 的结构，绘制在 VideoProcessorBlt.cpp。 */
SIZE_T  APIENTRY VideoVpCalcProcessorSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOR *);
HRESULT APIENTRY VideoVpCreateProcessor(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOR *,
   D3D11_1DDI_HVIDEOPROCESSOR, D3D11_1DDI_HRTVIDEOPROCESSOR);
VOID    APIENTRY VideoVpDestroyProcessor(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR);
VOID    APIENTRY VideoVpSetOutputTargetRect(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL, CONST RECT *);
VOID    APIENTRY VideoVpSetOutputBackgroundColor(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL,
   CONST D3D11_1DDI_VIDEO_COLOR *);
VOID    APIENTRY VideoVpSetOutputColorSpace(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR,
   CONST D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *);
VOID    APIENTRY VideoVpSetOutputAlphaFillMode(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR,
   D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE, UINT);
VOID    APIENTRY VideoVpSetOutputConstriction(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL, SIZE);
VOID    APIENTRY VideoVpSetOutputStereoMode(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL);
HRESULT APIENTRY VideoVpSetOutputExtension(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, CONST GUID *, UINT, void *);
HRESULT APIENTRY VideoVpGetOutputExtension(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, CONST GUID *, UINT, void *);
VOID    APIENTRY VideoVpSetStreamFrameFormat(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
   D3D11_1DDI_VIDEO_FRAME_FORMAT);
VOID    APIENTRY VideoVpSetStreamColorSpace(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
   CONST D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *);
VOID    APIENTRY VideoVpSetStreamOutputRate(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
   D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE, BOOL, CONST DXGI_RATIONAL *);
VOID    APIENTRY VideoVpSetStreamSourceRect(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, CONST RECT *);
VOID    APIENTRY VideoVpSetStreamDestRect(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, CONST RECT *);
VOID    APIENTRY VideoVpSetStreamAlpha(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, FLOAT);
VOID    APIENTRY VideoVpSetStreamPalette(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, UINT, CONST UINT *);
VOID    APIENTRY VideoVpSetStreamPixelAspectRatio(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL,
   CONST DXGI_RATIONAL *, CONST DXGI_RATIONAL *);
VOID    APIENTRY VideoVpSetStreamLumaKey(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, FLOAT, FLOAT);
VOID    APIENTRY VideoVpSetStreamStereoFormat(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL,
   D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT, BOOL, BOOL,
   D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE, int);
VOID    APIENTRY VideoVpSetStreamAutoProcessingMode(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL);
VOID    APIENTRY VideoVpSetStreamFilter(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
   D3D11_1DDI_VIDEO_PROCESSOR_FILTER, BOOL, int);
HRESULT APIENTRY VideoVpSetStreamExtension(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, CONST GUID *, UINT,
   void *);
HRESULT APIENTRY VideoVpGetStreamExtension(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, CONST GUID *, UINT,
   void *);
VOID    APIENTRY VideoVpSetStreamRotation(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL,
   D3D11_1DDI_VIDEO_PROCESSOR_ROTATION);
VOID    APIENTRY VideoVpSetStreamMirror(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT, BOOL, BOOL, BOOL);
VOID    APIENTRY VideoVpSetStreamColorSpace1(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
   D3DDDI_COLOR_SPACE_TYPE);
VOID    APIENTRY VideoVpSetOutputColorSpace1(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, D3DDDI_COLOR_SPACE_TYPE);
VOID    APIENTRY VideoVpSetOutputShaderUsage(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, BOOL);
VOID    APIENTRY VideoVpSetOutputHdrMetadata(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, D3DDDI_HDR_METADATA_TYPE,
   UINT, CONST VOID *);
VOID    APIENTRY VideoVpSetStreamHdrMetadata(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR, UINT,
   D3DDDI_HDR_METADATA_TYPE, UINT, CONST VOID *);

/* 处理器输入输出视图六个入口与视图读写危险一个入口（VideoProcessor.cpp 实现，
 * 本文件的五版表在这里挂名）。原型逐参数抄自 WDK 头的 typedef：输入视图多一个
 * FourCC；拆视图与读写危险没有返回值的参数。 */
SIZE_T  APIENTRY VideoVpCalcInputViewSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *);
HRESULT APIENTRY VideoVpCreateInputView(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *,
   D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW, D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW);
VOID    APIENTRY VideoVpDestroyInputView(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW);
SIZE_T  APIENTRY VideoVpCalcOutputViewSize(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *);
HRESULT APIENTRY VideoVpCreateOutputView(
   D3D10DDI_HDEVICE, CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *,
   D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW, D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW);
VOID    APIENTRY VideoVpDestroyOutputView(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW);
VOID    APIENTRY VideoVpInputViewReadAfterWriteHazard(
   D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW, D3D10DDI_HRESOURCE);


/* ---- 五版填表函数 ---- */

/* 五版表的前 81 项（11.1 段）与 2.0 段在各版同名同序（上面的 static_assert），
 * 共同的项只在下面两个模板里登记一次；各版的填表函数只写自己不同的槽：开始帧
 * 的三种签名、2.4 换签名的 NegotiateCryptoSessionKeyExchange、2.0 段的
 * SubmitBuffers1 与 RS4_0 起的 SubmitBuffers2，以及各版追加的项。整表先清零再
 * 填，交回时每一项非空。 */
template <class T>
static void
FillCommon11_1(T *funcs)
{
   memset(funcs, 0, sizeof *funcs);
   funcs->pfnGetVideoDecoderProfileCount = VideoCapsGetProfileCount;
   funcs->pfnGetVideoDecoderProfile = VideoCapsGetProfile;
   funcs->pfnCheckVideoDecoderFormat = VideoCapsCheckDecoderFormat;
   funcs->pfnGetVideoDecoderConfigCount = VideoCapsConfigCount;
   funcs->pfnGetVideoDecoderConfig = VideoCapsGetConfig;
   funcs->pfnGetVideoDecoderBufferTypeCount = VideoCapsBufferTypeCount;
   funcs->pfnGetVideoDecoderBufferInfo = VideoCapsGetBufferInfo;
   funcs->pfnCalcPrivateVideoDecoderSize = VideoDecCalcPrivateSize;
   funcs->pfnCreateVideoDecoder = VideoDecCreate;
   funcs->pfnDestroyVideoDecoder = VideoDecDestroy;
   funcs->pfnVideoDecoderExtension = VideoDecExtension;
   funcs->pfnVideoDecoderEndFrame = VideoSubmitEndFrame;
   funcs->pfnVideoDecoderSubmitBuffers = VideoSubmitBuffers;
   funcs->pfnCalcPrivateVideoProcessorEnumSize = VideoVpCalcEnumSize;
   funcs->pfnCreateVideoProcessorEnum = VideoVpCreateEnum;
   funcs->pfnDestroyVideoProcessorEnum = VideoVpDestroyEnum;
   funcs->pfnCheckVideoProcessorFormat = VideoVpCheckFormat;
   funcs->pfnGetVideoProcessorCaps = VideoVpGetCaps;
   funcs->pfnGetVideoProcessorRateConversionCaps = VideoVpGetRateConversionCaps;
   funcs->pfnGetVideoProcessorCustomRate = VideoVpGetCustomRate;
   funcs->pfnGetVideoProcessorFilterRange = VideoVpGetFilterRange;
   funcs->pfnCalcPrivateVideoProcessorSize = VideoVpCalcProcessorSize;
   funcs->pfnCreateVideoProcessor = VideoVpCreateProcessor;
   funcs->pfnDestroyVideoProcessor = VideoVpDestroyProcessor;
   funcs->pfnVideoProcessorSetOutputTargetRect = VideoVpSetOutputTargetRect;
   funcs->pfnVideoProcessorSetOutputBackgroundColor =
      VideoVpSetOutputBackgroundColor;
   funcs->pfnVideoProcessorSetOutputColorSpace = VideoVpSetOutputColorSpace;
   funcs->pfnVideoProcessorSetOutputAlphaFillMode = VideoVpSetOutputAlphaFillMode;
   funcs->pfnVideoProcessorSetOutputConstriction = VideoVpSetOutputConstriction;
   funcs->pfnVideoProcessorSetOutputStereoMode = VideoVpSetOutputStereoMode;
   funcs->pfnVideoProcessorSetOutputExtension = VideoVpSetOutputExtension;
   funcs->pfnVideoProcessorGetOutputExtension = VideoVpGetOutputExtension;
   funcs->pfnVideoProcessorSetStreamFrameFormat = VideoVpSetStreamFrameFormat;
   funcs->pfnVideoProcessorSetStreamColorSpace = VideoVpSetStreamColorSpace;
   funcs->pfnVideoProcessorSetStreamOutputRate = VideoVpSetStreamOutputRate;
   funcs->pfnVideoProcessorSetStreamSourceRect = VideoVpSetStreamSourceRect;
   funcs->pfnVideoProcessorSetStreamDestRect = VideoVpSetStreamDestRect;
   funcs->pfnVideoProcessorSetStreamAlpha = VideoVpSetStreamAlpha;
   funcs->pfnVideoProcessorSetStreamPalette = VideoVpSetStreamPalette;
   funcs->pfnVideoProcessorSetStreamPixelAspectRatio =
      VideoVpSetStreamPixelAspectRatio;
   funcs->pfnVideoProcessorSetStreamLumaKey = VideoVpSetStreamLumaKey;
   funcs->pfnVideoProcessorSetStreamStereoFormat = VideoVpSetStreamStereoFormat;
   funcs->pfnVideoProcessorSetStreamAutoProcessingMode =
      VideoVpSetStreamAutoProcessingMode;
   funcs->pfnVideoProcessorSetStreamFilter = VideoVpSetStreamFilter;
   funcs->pfnVideoProcessorSetStreamExtension = VideoVpSetStreamExtension;
   funcs->pfnVideoProcessorGetStreamExtension = VideoVpGetStreamExtension;
   funcs->pfnVideoProcessorBlt = VideoVpBlt;
   funcs->pfnCalcPrivateVideoDecoderOutputViewSize = VideoDecOutputViewCalcSize;
   funcs->pfnCreateVideoDecoderOutputView = VideoDecOutputViewCreate;
   funcs->pfnDestroyVideoDecoderOutputView = VideoDecOutputViewDestroy;
   funcs->pfnCalcPrivateVideoProcessorInputViewSize = VideoVpCalcInputViewSize;
   funcs->pfnCreateVideoProcessorInputView = VideoVpCreateInputView;
   funcs->pfnDestroyVideoProcessorInputView = VideoVpDestroyInputView;
   funcs->pfnCalcPrivateVideoProcessorOutputViewSize = VideoVpCalcOutputViewSize;
   funcs->pfnCreateVideoProcessorOutputView = VideoVpCreateOutputView;
   funcs->pfnDestroyVideoProcessorOutputView = VideoVpDestroyOutputView;
   funcs->pfnVideoProcessorInputViewReadAfterWriteHazard =
      VideoVpInputViewReadAfterWriteHazard;
   funcs->pfnGetContentProtectionCaps = VideoCryptoGetContentProtectionCaps;
   funcs->pfnGetCryptoKeyExchangeType = VideoCryptoGetCryptoKeyExchangeType;
   funcs->pfnCalcPrivateCryptoSessionSize = VideoCryptoCalcPrivateCryptoSessionSize;
   funcs->pfnCreateCryptoSession = VideoCryptoCreateCryptoSession;
   funcs->pfnDestroyCryptoSession = VideoCryptoDestroyCryptoSession;
   funcs->pfnGetCertificateSize = VideoCryptoGetCertificateSize;
   funcs->pfnGetCertificate = VideoCryptoGetCertificate;
   funcs->pfnEncryptionBlt = VideoCryptoEncryptionBlt;
   funcs->pfnDecryptionBlt = VideoCryptoDecryptionBlt;
   funcs->pfnStartSessionKeyRefresh = VideoCryptoStartSessionKeyRefresh;
   funcs->pfnFinishSessionKeyRefresh = VideoCryptoFinishSessionKeyRefresh;
   funcs->pfnGetEncryptionBltKey = VideoCryptoGetEncryptionBltKey;
   funcs->pfnCalcPrivateAuthenticatedChannelSize =
      VideoCryptoCalcPrivateAuthenticatedChannelSize;
   funcs->pfnCreateAuthenticatedChannel = VideoCryptoCreateAuthenticatedChannel;
   funcs->pfnDestroyAuthenticatedChannel = VideoCryptoDestroyAuthenticatedChannel;
   funcs->pfnNegotiateAuthenticatedChannelKeyExchange =
      VideoCryptoNegotiateAuthenticatedChannelKeyExchange;
   funcs->pfnQueryAuthenticatedChannel = VideoCryptoQueryAuthenticatedChannel;
   funcs->pfnConfigureAuthenticatedChannel =
      VideoCryptoConfigureAuthenticatedChannel;
   funcs->pfnVideoDecoderGetHandle = VideoDecGetHandle;
   funcs->pfnCryptoSessionGetHandle = VideoCryptoCryptoSessionGetHandle;
   funcs->pfnVideoProcessorSetStreamRotation = VideoVpSetStreamRotation;
   funcs->pfnGetCaptureHandle = VideoCryptoGetCaptureHandle;
}

/* 2.0 段除 SubmitBuffers1/2 槽以外的 12 项（2.0、2.1、RS4_0、2.4 四版）。 */
template <class T>
static void
FillCommon2_0(T *funcs)
{
   funcs->pfnGetDataForNewHardwareKey = VideoCryptoGetDataForNewHardwareKey;
   funcs->pfnCheckCryptoSessionStatus = VideoCryptoCheckCryptoSessionStatus;
   funcs->pfnQueryVideoCapabilities = VideoCapsQueryVideoCapabilities;
   funcs->pfnCheckVideoProcessorFormatConversion = VideoVpCheckFormatConversion;
   funcs->pfnVideoDecoderEnableDownsampling = VideoDecEnableDownsampling;
   funcs->pfnVideoDecoderUpdateDownsampling = VideoDecUpdateDownsampling;
   funcs->pfnVideoProcessorSetStreamMirror = VideoVpSetStreamMirror;
   funcs->pfnVideoProcessorSetOutputColorSpace1 = VideoVpSetOutputColorSpace1;
   funcs->pfnVideoProcessorSetStreamColorSpace1 = VideoVpSetStreamColorSpace1;
   funcs->pfnVideoProcessorSetOutputShaderUsage = VideoVpSetOutputShaderUsage;
   funcs->pfnVideoProcessorGetBehaviorHints = VideoVpGetBehaviorHints;
   funcs->pfnGetCryptoSessionPrivateDataSize =
      VideoCryptoGetCryptoSessionPrivateDataSize;
}

/* 2.1 追加的两项 HDR 元数据（2.1、RS4_0、2.4 三版）。 */
template <class T>
static void
FillCommon2_1(T *funcs)
{
   funcs->pfnVideoProcessorSetOutputHDRMetaData = VideoVpSetOutputHdrMetadata;
   funcs->pfnVideoProcessorSetStreamHDRMetaData = VideoVpSetStreamHdrMetadata;
}

static void
FillVideoFuncs11_1(D3D11_1DDI_VIDEODEVICEFUNCS *funcs)
{
   FillCommon11_1(funcs);
   funcs->pfnVideoDecoderBeginFrame = VideoSubmitBeginFrame11_1;
   funcs->pfnNegotiateCryptoSessionKeyExchange =
      VideoCryptoNegotiateCryptoSessionKeyExchange;
}

static void
FillVideoFuncs2_0(D3DWDDM2_0DDI_VIDEODEVICEFUNCS *funcs)
{
   FillCommon11_1(funcs);
   funcs->pfnVideoDecoderBeginFrame = VideoSubmitBeginFrame11_1;
   funcs->pfnNegotiateCryptoSessionKeyExchange =
      VideoCryptoNegotiateCryptoSessionKeyExchange;
   FillCommon2_0(funcs);
   funcs->pfnVideoDecoderSubmitBuffers1 = VideoSubmitBuffers1;
}

static void
FillVideoFuncs2_1(D3DWDDM2_1DDI_VIDEODEVICEFUNCS *funcs)
{
   FillCommon11_1(funcs);
   funcs->pfnVideoDecoderBeginFrame = VideoSubmitBeginFrame11_1;
   funcs->pfnNegotiateCryptoSessionKeyExchange =
      VideoCryptoNegotiateCryptoSessionKeyExchange;
   FillCommon2_0(funcs);
   funcs->pfnVideoDecoderSubmitBuffers1 = VideoSubmitBuffers1;
   FillCommon2_1(funcs);
}

static void
FillVideoFuncs2_4_rs4_0(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0 *funcs)
{
   FillCommon11_1(funcs);
   funcs->pfnVideoDecoderBeginFrame = VideoSubmitBeginFrameRS4_0;
   funcs->pfnNegotiateCryptoSessionKeyExchange =
      VideoCryptoNegotiateCryptoSessionKeyExchange;
   FillCommon2_0(funcs);
   funcs->pfnVideoDecoderSubmitBuffers2 = VideoSubmitBuffers2;
   FillCommon2_1(funcs);
}

static void
FillVideoFuncs2_4(D3DWDDM2_4DDI_VIDEODEVICEFUNCS *funcs)
{
   FillCommon11_1(funcs);
   funcs->pfnVideoDecoderBeginFrame = VideoSubmitBeginFrame2_4;
   funcs->pfnNegotiateCryptoSessionKeyExchange =
      VideoCryptoNegotiateCryptoSessionKeyExchange2_4;
   FillCommon2_0(funcs);
   funcs->pfnVideoDecoderSubmitBuffers2 = VideoSubmitBuffers2;
   FillCommon2_1(funcs);
   funcs->pfnNegotiateCryptoSessionKeyExchangeMT =
      VideoCryptoNegotiateCryptoSessionKeyExchangeMT;
}


/* ---- 视频表的加锁转发 ------------------------------------------------ */

/* 视频函数表的成员清单：2.4 表（97 项）加上 2.0 表被 2.4 顶掉的
 * pfnVideoDecoderSubmitBuffers1。五版表都是这组名字的前缀（11.1 段、2.0 段、
 * 2.1 段同名同序；2.4 的 Negotiate 与 RS4_0 的 BeginFrame 换签名但槽位不动），
 * 按名字逐个判在不在。 */
#define D3D10UMD_VIDEO_TABLE(X)                                                \
   X(pfnGetVideoDecoderProfileCount)                                          \
   X(pfnGetVideoDecoderProfile)                                               \
   X(pfnCheckVideoDecoderFormat)                                              \
   X(pfnGetVideoDecoderConfigCount)                                           \
   X(pfnGetVideoDecoderConfig)                                                \
   X(pfnGetVideoDecoderBufferTypeCount)                                       \
   X(pfnGetVideoDecoderBufferInfo)                                            \
   X(pfnCalcPrivateVideoDecoderSize)                                          \
   X(pfnCreateVideoDecoder)                                                   \
   X(pfnDestroyVideoDecoder)                                                  \
   X(pfnVideoDecoderExtension)                                                \
   X(pfnVideoDecoderBeginFrame)                                               \
   X(pfnVideoDecoderEndFrame)                                                 \
   X(pfnVideoDecoderSubmitBuffers)                                            \
   X(pfnCalcPrivateVideoProcessorEnumSize)                                    \
   X(pfnCreateVideoProcessorEnum)                                             \
   X(pfnDestroyVideoProcessorEnum)                                            \
   X(pfnCheckVideoProcessorFormat)                                            \
   X(pfnGetVideoProcessorCaps)                                                \
   X(pfnGetVideoProcessorRateConversionCaps)                                  \
   X(pfnGetVideoProcessorCustomRate)                                          \
   X(pfnGetVideoProcessorFilterRange)                                         \
   X(pfnCalcPrivateVideoProcessorSize)                                        \
   X(pfnCreateVideoProcessor)                                                 \
   X(pfnDestroyVideoProcessor)                                                \
   X(pfnVideoProcessorSetOutputTargetRect)                                    \
   X(pfnVideoProcessorSetOutputBackgroundColor)                               \
   X(pfnVideoProcessorSetOutputColorSpace)                                    \
   X(pfnVideoProcessorSetOutputAlphaFillMode)                                 \
   X(pfnVideoProcessorSetOutputConstriction)                                  \
   X(pfnVideoProcessorSetOutputStereoMode)                                    \
   X(pfnVideoProcessorSetOutputExtension)                                     \
   X(pfnVideoProcessorGetOutputExtension)                                     \
   X(pfnVideoProcessorSetStreamFrameFormat)                                   \
   X(pfnVideoProcessorSetStreamColorSpace)                                    \
   X(pfnVideoProcessorSetStreamOutputRate)                                    \
   X(pfnVideoProcessorSetStreamSourceRect)                                    \
   X(pfnVideoProcessorSetStreamDestRect)                                      \
   X(pfnVideoProcessorSetStreamAlpha)                                         \
   X(pfnVideoProcessorSetStreamPalette)                                       \
   X(pfnVideoProcessorSetStreamPixelAspectRatio)                              \
   X(pfnVideoProcessorSetStreamLumaKey)                                       \
   X(pfnVideoProcessorSetStreamStereoFormat)                                  \
   X(pfnVideoProcessorSetStreamAutoProcessingMode)                            \
   X(pfnVideoProcessorSetStreamFilter)                                        \
   X(pfnVideoProcessorSetStreamExtension)                                     \
   X(pfnVideoProcessorGetStreamExtension)                                     \
   X(pfnVideoProcessorBlt)                                                    \
   X(pfnCalcPrivateVideoDecoderOutputViewSize)                                \
   X(pfnCreateVideoDecoderOutputView)                                         \
   X(pfnDestroyVideoDecoderOutputView)                                        \
   X(pfnCalcPrivateVideoProcessorInputViewSize)                               \
   X(pfnCreateVideoProcessorInputView)                                        \
   X(pfnDestroyVideoProcessorInputView)                                       \
   X(pfnCalcPrivateVideoProcessorOutputViewSize)                              \
   X(pfnCreateVideoProcessorOutputView)                                       \
   X(pfnDestroyVideoProcessorOutputView)                                      \
   X(pfnVideoProcessorInputViewReadAfterWriteHazard)                          \
   X(pfnGetContentProtectionCaps)                                             \
   X(pfnGetCryptoKeyExchangeType)                                             \
   X(pfnCalcPrivateCryptoSessionSize)                                          \
   X(pfnCreateCryptoSession)                                                  \
   X(pfnDestroyCryptoSession)                                                 \
   X(pfnGetCertificateSize)                                                   \
   X(pfnGetCertificate)                                                       \
   X(pfnNegotiateCryptoSessionKeyExchange)                                    \
   X(pfnEncryptionBlt)                                                        \
   X(pfnDecryptionBlt)                                                        \
   X(pfnStartSessionKeyRefresh)                                               \
   X(pfnFinishSessionKeyRefresh)                                              \
   X(pfnGetEncryptionBltKey)                                                  \
   X(pfnCalcPrivateAuthenticatedChannelSize)                                  \
   X(pfnCreateAuthenticatedChannel)                                           \
   X(pfnDestroyAuthenticatedChannel)                                          \
   X(pfnNegotiateAuthenticatedChannelKeyExchange)                             \
   X(pfnQueryAuthenticatedChannel)                                            \
   X(pfnConfigureAuthenticatedChannel)                                        \
   X(pfnVideoDecoderGetHandle)                                                \
   X(pfnCryptoSessionGetHandle)                                               \
   X(pfnVideoProcessorSetStreamRotation)                                      \
   X(pfnGetCaptureHandle)                                                     \
   X(pfnGetDataForNewHardwareKey)                                             \
   X(pfnCheckCryptoSessionStatus)                                             \
   X(pfnVideoDecoderSubmitBuffers2)                                           \
   X(pfnQueryVideoCapabilities)                                               \
   X(pfnCheckVideoProcessorFormatConversion)                                  \
   X(pfnVideoDecoderEnableDownsampling)                                       \
   X(pfnVideoDecoderUpdateDownsampling)                                       \
   X(pfnVideoProcessorSetStreamMirror)                                        \
   X(pfnVideoProcessorSetOutputColorSpace1)                                   \
   X(pfnVideoProcessorSetStreamColorSpace1)                                   \
   X(pfnVideoProcessorSetOutputShaderUsage)                                   \
   X(pfnVideoProcessorGetBehaviorHints)                                       \
   X(pfnGetCryptoSessionPrivateDataSize)                                      \
   X(pfnVideoProcessorSetOutputHDRMetaData)                                   \
   X(pfnVideoProcessorSetStreamHDRMetaData)                                   \
   X(pfnNegotiateCryptoSessionKeyExchangeMT)                                  \
   X(pfnVideoDecoderSubmitBuffers1)

namespace {

D3D10UMD_VIDEO_TABLE(D3D10UMD_LOCK_MEMBER_HAS)

/* 原实现副本：运行时每次取子对象给一块表内存（可能换位置），转发要调的原实现
 * 留一份进程内副本。实现与设备无关，每版表一份，多个设备共用。副本只在第一次
 * 取这版表时填（同一个 fill 写同样的指针），之后只读。 */
template <class Funcs>
Funcs *
VideoInnerTable()
{
   static Funcs table;
   return &table;
}

template <class Funcs>
bool &
VideoInnerFilled()
{
   static bool filled;
   return filled;
}

/* 设备一侧：视频表项的第一个参数是 D3D10DDI_HDEVICE。 */
struct VideoDeviceAccess
{
   typedef Device Dev;

   static Device *
   FromHandle(D3D10DDI_HDEVICE hDevice)
   {
      return CastDevice(hDevice);
   }

   static d3d10umd_lock::DeviceLock *
   LockOf(Device *pDevice)
   {
      return &pDevice->lock;
   }

   template <class Funcs>
   static Funcs *
   InnerOf(Device *)
   {
      return VideoInnerTable<Funcs>();
   }
};

/* 逐项装转发（CalcPrivate 一类按 LocksEntryByName 保持原实现）。 */
template <class Access, class Funcs>
void
WrapVideoTable(Funcs *table)
{
#define D3D10UMD_VIDEO_WRAP_MEMBER(Name) D3D10UMD_LOCK_WRAP_DEVICE_MEMBER(Name)
   D3D10UMD_VIDEO_TABLE(D3D10UMD_VIDEO_WRAP_MEMBER)
#undef D3D10UMD_VIDEO_WRAP_MEMBER
}

/* 填一版视频表并装转发：先填进程内的副本（只填一次），再整表拷到运行时给的表。
 * 装了设备锁的设备才装转发（开关关或带单线程标志时不装，表里直接是原实现）。
 * 填与装在同一把进程锁内，并发取表时不会看到填了一半的副本。 */
d3d10umd_lock::InitLock g_video_inner_lock;

template <class Funcs>
void
FillVideoTable(Funcs *table, void (*fill)(Funcs *), Device *pDevice)
{
   d3d10umd_lock::InitLockGuard guard(&g_video_inner_lock);
   Funcs *inner = VideoInnerTable<Funcs>();

   if (!VideoInnerFilled<Funcs>()) {
      memset(inner, 0, sizeof *inner);
      fill(inner);
      VideoInnerFilled<Funcs>() = true;
   }
   memcpy(table, inner, sizeof *table);
   if (pDevice != NULL && pDevice->locks_installed)
      WrapVideoTable<VideoDeviceAccess>(table);
}

} /* namespace */


/* ---- 子对象入口 ---- */

/* 每个子对象号第一次被要时写一行开发板判据行（号、表版本、项数），按这个号自己的
 * 位判（InterlockedOr 回的是整张位图的旧值）；
 * 号或 ParamSize、表指针不符时返回 E_INVALIDARG 并写一行（号、ParamSize、
 * 期望）。VIDEO_SUB_CASE 按版本展开一段检查与重填。 */
#define VIDEO_SUB_CASE(ID_MACRO, VER, ENTRY_COUNT, TDEF, PTR_MEMBER, FILL_FN) \
    case ID_MACRO: {                                                       \
        if (ParamSize != sizeof(TDEF)) {                                   \
            DebugPrintf("video: RetrieveSubObject REJECT id=%u ParamSize=%u " \
                        "expected=%u (table " VER ")\n",                   \
                        (unsigned) SubDeviceID, (unsigned) ParamSize,      \
                        (unsigned) sizeof(TDEF));                          \
            return E_INVALIDARG;                                           \
        }                                                                  \
        if (NULL == pParams) {                                             \
            DebugPrintf("video: RetrieveSubObject REJECT id=%u ParamSize=%u " \
                        "expected=pParams non-NULL (table " VER ")\n",     \
                        (unsigned) SubDeviceID, (unsigned) ParamSize);     \
            return E_INVALIDARG;                                           \
        }                                                                  \
        TDEF *input = (TDEF *) pParams;                                    \
        if (NULL == input->PTR_MEMBER) {                                   \
            DebugPrintf("video: RetrieveSubObject REJECT id=%u ParamSize=%u " \
                        "expected=%s non-NULL (table " VER ")\n",          \
                        (unsigned) SubDeviceID, (unsigned) ParamSize,      \
                        #PTR_MEMBER);                                      \
            return E_INVALIDARG;                                           \
        }                                                                  \
        if ((InterlockedOr(&retrieve_seen, 1L << SubDeviceID) &            \
             (1L << SubDeviceID)) == 0) {                                  \
            DebugPrintf("video: RetrieveSubObject id=%u table=" VER        \
                        " entries=%u\n",                                   \
                        (unsigned) SubDeviceID, (unsigned) ENTRY_COUNT);   \
        }                                                                  \
        FillVideoTable(input->PTR_MEMBER, FILL_FN, pDevice);               \
        return S_OK;                                                       \
    }

HRESULT APIENTRY
VideoRetrieveSubObject(D3D10DDI_HDEVICE hDevice, UINT32 SubDeviceID,
                       SIZE_T ParamSize, void *pParams,
                       SIZE_T OutputParamSize, void *pOutputParamsBuffer)
{
    /* 已要过的子对象号位图（按号置位；进程级，竞争无害）。 */
    static volatile LONG retrieve_seen;

    (void) OutputParamSize;
    (void) pOutputParamsBuffer;

    LOG_ENTRYPOINT();

    Device *pDevice = CastDevice(hDevice);
    if (NULL == pDevice || NULL == pDevice->video) {
        /* 入口指针随 VideoDevice 一起交出（panfrost 屏、接口 11.1 及以上），
         * 走到这里没有 VideoDevice 说明运行时把入口用在了预期外的设备上。 */
        static unsigned nodev_cnt = 0;
        if (d3d10umd_log_slot(&nodev_cnt)) {
            DebugPrintf("video: RetrieveSubObject REJECT id=%u: device has no "
                        "VideoDevice (entry handed out only for panfrost "
                        "D3D11.1+ devices)\n", (unsigned) SubDeviceID);
        }
        return E_INVALIDARG;
    }

    switch (SubDeviceID) {
    VIDEO_SUB_CASE(D3D11_1DDI_VIDEO_FUNCTIONS, "11.1", 81,
                   D3D11_1DDI_VIDEO_INPUT, p11VideoDeviceFuncs,
                   FillVideoFuncs11_1)
    VIDEO_SUB_CASE(D3DWDDM2_0DDI_VIDEO_FUNCTIONS, "2.0", 94,
                   D3DWDDM2_0DDI_VIDEO_INPUT, pWDDM2_0VideoDeviceFuncs,
                   FillVideoFuncs2_0)
    VIDEO_SUB_CASE(D3DWDDM2_1DDI_VIDEO_FUNCTIONS, "2.1", 96,
                   D3DWDDM2_1DDI_VIDEO_INPUT, pWDDM2_1VideoDeviceFuncs,
                   FillVideoFuncs2_1)
    VIDEO_SUB_CASE(D3DWDDM2_4DDI_VIDEO_FUNCTIONS_RS4_0, "2.4RS4_0", 96,
                   D3DWDDM2_4DDI_VIDEO_INPUT_RS4_0, pWDDM2_4VideoDeviceFuncs,
                   FillVideoFuncs2_4_rs4_0)
    VIDEO_SUB_CASE(D3DWDDM2_4DDI_VIDEO_FUNCTIONS, "2.4", 97,
                   D3DWDDM2_4DDI_VIDEO_INPUT, pWDDM2_4VideoDeviceFuncs,
                   FillVideoFuncs2_4)
    default: {
        static unsigned unk_cnt = 0;
        if (d3d10umd_log_slot(&unk_cnt)) {
            DebugPrintf("video: RetrieveSubObject REJECT id=%u ParamSize=%u: "
                        "expected id 2/3/5/6/7 (video function tables)\n",
                        (unsigned) SubDeviceID, (unsigned) ParamSize);
        }
        return E_INVALIDARG;
    }
    }
}


/* ---- VideoDevice 生命周期 ---- */

/* 建 VideoDevice：只记适配器、屏与本次建设备的 pipe 上下文，不建视频上下文
 * （第一次建解码器时才经 kmod 传输表建，见 ）；运行时回调经 adapter 与
 * device 现取。软件屏不调这里。 */
VideoDevice *
CreateVideoDevice(Device *pDevice, Adapter *pAdapter)
{
    VideoDevice *vid = (VideoDevice *) calloc(1, sizeof *vid);

    if (NULL == vid) {
        DebugPrintf("video: CreateVideoDevice out of memory (VideoDevice %u B; "
                    "sub-object entry stays unset, runtime sees no video)\n",
                    (unsigned) sizeof *vid);
        return NULL;
    }
    vid->device = pDevice;
    vid->adapter = pAdapter;
    vid->screen = pDevice->screen;
    vid->pipe = pDevice->pipe;
    /* IEP2 去隔行的每设备状态：清零并把用户序号置返回 1（0xE0C 按（上下文，用户
     * 序号）取结果，序号 0 表示不取）。 */
    VideoCoreDeintDevInit(&vid->deint);
    return vid;
}

void
DestroyVideoDevice(VideoDevice *vid)
{
    /* 本设备建过的视频对象在 pipe 销毁之前收尾：解码器建的视频上下文与缓冲，
     * 以及视频处理器的合成器。
     * 能力读数与每设备一次的开关 / 汇总标记都记在 VideoDevice 自己身上，
     * VideoCaps.cpp 不再按指针缓存计划，所以这里不需要驱逐外部状态：新设备
     * calloc 复用同一地址时 caps_init_done 与 caps_summary_flag 天然返回 0。 */
    /* IEP2 去隔行的合计行要在拆单元 8 的上下文之前写：那份上下文是本设备建拆
     * 视频上下文时拆掉的，拆完之后执行层的计数就没有可对照的对象了。 */
    VideoVpLogDeintTotals(vid);
    VideoDecoderDestroyDeviceContext(vid);
    /* 视频处理器的合成器在 pipe 还活着时放掉：状态包、着色器与状态对象都建在
     * 本设备的 pipe 上。 */
    VideoVpDestroyCompositor(vid);
    /* 10 位输出转换的着色器与状态对象同样建在本设备的 pipe 上。 */
    VideoB10Destroy(vid);
    VideoCoreNativeDestroy(vid->pipe, &vid->native);
    /* 视频处理器的绘制拒绝计数按进程累计，拆本设备时写一行合计。 */
    VideoVpLogBltTotals();
    free(vid);
}

/* ---- panfrost 视频取数入口的 /alternatename 空实现 ----
 * panfrost 私有入口（drivers/panfrost/pan_wddm_video.h，声明在本头的 extern "C"
 * 段：取数三项与绘制前后的状态保存还原两项）只在 panfrost 构建里有实现。纯软件
 * 构建（panfrost 没编入、本前端静态库照样链
 * 进 DLL）靠下面的 /alternatename 落到这些空实现，写法照 SharedSync.cpp 的
 * d3d10umd_no_wddm_context_sync 与 DxgiFns.cpp 的 d3d10umd_no_runtime_hcontext。
 * 软件屏不建 VideoDevice、提交与同步走不到这里；作为最后的处理口径与真实入口失败时一致：
 * 指针返回 NULL、int 回 -ENOSYS，出参一律清零。 */
extern "C" struct pan_kmod_dev *
d3d10umd_no_video_kmod_dev(struct pipe_screen *screen)
{
    (void)screen;
    return NULL;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_video_kmod_dev=d3d10umd_no_video_kmod_dev")

extern "C" int
d3d10umd_no_video_resource_alloc(struct pipe_resource *pres,
                                 uint32_t *out_alloc_handle,
                                 uint64_t *out_alloc_size,
                                 uint64_t *out_plane_offset)
{
    (void)pres;
    if (out_alloc_handle)
        *out_alloc_handle = 0;
    if (out_alloc_size)
        *out_alloc_size = 0;
    if (out_plane_offset)
        *out_plane_offset = 0;
    return -ENOSYS;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_video_resource_alloc=d3d10umd_no_video_resource_alloc")

extern "C" int
d3d10umd_no_video_context_sync(struct pipe_context *pctx,
                               uint32_t *out_group_handle,
                               struct pan_wddm_fence **out_vm_fence)
{
    (void)pctx;
    if (out_group_handle)
        *out_group_handle = 0;
    if (out_vm_fence)
        *out_vm_fence = NULL;
    return -ENOSYS;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_video_context_sync=d3d10umd_no_video_context_sync")

/* 绘制前后的 pipe 状态保存与还原：纯软件构建落到回 -ENOSYS 的空实现。软件屏不建
 * VideoDevice、绘制走不到这里；panfrost 构建里保存失败时绘制入口按原因拒绝。 */
extern "C" int
d3d10umd_no_video_state_save(struct pipe_context *pctx)
{
    (void)pctx;
    return -ENOSYS;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_video_state_save=d3d10umd_no_video_state_save")

extern "C" int
d3d10umd_no_video_state_restore(struct pipe_context *pctx)
{
    (void)pctx;
    return -ENOSYS;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_video_state_restore=d3d10umd_no_video_state_restore")
