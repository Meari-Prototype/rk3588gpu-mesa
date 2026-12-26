/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoInternal.h --
 *    D3D11 视频前端在各 .cpp 之间互调的入口：定义方（VideoResource.cpp、
 *    VideoDecoder.cpp、VideoSubmit.cpp、VideoProcessor.cpp）与使用方
 *    （Resource.cpp、OutputMerger.cpp、Shader.cpp、Uav.cpp、DcRecord.cpp、
 *    DeviceFuncsWddm.cpp、VideoProcessorBlt.cpp 等）都是 C++，都包含本头。
 *
 *    这里按 C++ 链接声明，不加 extern "C"：名字带参数类型修饰，定义与声明的
 *    签名不一致时编译（-Wmissing-prototypes / 重载）或链接（未解析符号）直接
 *    失败。以前各使用方就地写 extern "C" 声明，C 链接不带类型，签名改了链接器
 *    也照样接上。没有 C 文件调这些入口；要给 C 调的入口不要放进本头。
 * 文档：VID-D11V-CORE
 */
#pragma once

#ifndef __cplusplus
#error "VideoInternal.h 只给 C++ 包含：这些入口按 C++ 链接"
#endif

#include <stdint.h>

#include "DriverIncludes.h"   /* DDI 句柄与结构（d3d10umddi.h） */

struct Device;
struct Resource;
struct pipe_resource;
struct pipe_surface;
struct pan_kmod_dev;
struct pan_wddm_fence;
struct VideoDevice;
struct VideoCoreVpChannels;   /* 一路输入的三张分量视图（公共层 VideoCoreVp.h） */
struct VideoCoreDeintSession; /* IEP2 去隔行会话（公共层 VideoCoreDeint.h） */

/* ---- VideoResource.cpp：视频格式资源 ---- */

/* 是否视频格式资源（非解码缓冲）：WDDM 2.0 的建视图入口（DeviceFuncsWddm.cpp）
 * 据此决定要不要绕过"PlaneSlice 非 0 一律拒绝"。是返回 1，否则 0。 */
int
VideoResourceIsVideo(D3D10DDI_HRESOURCE hDrvResource);

/* 平面视图分流（SRV：Shader.cpp；RTV：OutputMerger.cpp；UAV：Uav.cpp）。
 * view_kind：0=SRV、1=RTV、2=UAV。返回 0 非视频资源（通用路径不动）；1 视频
 * 视图成立，*out_alias 给出目标平面别名；2 视频视图拒绝（内部按 "video:" 前缀
 * 已写一行原因），调用点按现有口径回错。 */
int
VideoViewResolve(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDrvResource,
                 unsigned view_dxgi_format, unsigned resource_dimension,
                 int view_kind, struct pipe_resource **out_alias);

/* 三种视频视图（视频处理器输入视图、输出视图、解码器输出视图）的逐平面清
 * （OutputMerger.cpp 的 ClearView11_1）：按逻辑尺寸清，颜色分量按视频格式映射到
 * 各平面（D3D11.3 §5.2.3.3）。 */
void
VideoViewClearViewRects(D3D10DDI_HDEVICE hDevice, unsigned view_type,
                        void *hView, const FLOAT Color[4],
                        const D3D10_DDI_RECT *pRects, UINT NumRects);

/* CPU 访问前等最后一次写它的视频作业、10 位输出转换与视频处理硬件的作业
 * （Resource.cpp 的映射、拷贝与上传入口）。返回 false 只在 nowait 时遇到未满足的
 * 点，调用方按"还在画"处理。 */
bool
VideoSyncBeforeCpuAccess(Device *pDevice, const Resource *pRes,
                         const char *where, bool nowait = false);

/* 视频格式资源的映射口径与拷贝 / 上传（Resource.cpp 的 ResourceMap、
 * ResourceCopy、ResourceCopyRegion、ResourceUpdateSubResourceUP 分流进来；
 * 分流只认 Resource::video 非空且非解码缓冲）。 */
void
VideoResourceMapFillRowDepth(const Resource *pResource, UINT SubResource,
                             D3D10DDI_MAPPED_SUBRESOURCE *pMapped);
void
VideoResourceCopy(D3D10DDI_HDEVICE hDevice,
                  D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc);
void
VideoResourceCopyRegion(D3D10DDI_HDEVICE hDevice,
                        D3D10DDI_HRESOURCE hDst, UINT DstSubResource,
                        UINT DstX, UINT DstY, UINT DstZ,
                        D3D10DDI_HRESOURCE hSrc, UINT SrcSubResource,
                        const D3D10_DDI_BOX *pSrcBox);
void
VideoResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,
                                 D3D10DDI_HRESOURCE hDst, UINT DstSubResource,
                                 const D3D10_DDI_BOX *pDstBox,
                                 const void *pSysMemUP, UINT RowPitch,
                                 UINT DepthPitch);

/* ---- VideoDecoder.cpp ---- */

/* 视频 → CPU 的等待要用的 kmod 设备与视频栅栏（VideoResource.cpp 调）。unit 取写
 * 这份表面的那个视频单元（资源的 fence_unit）。没有视频上下文或栅栏没建出来
 * 返回 0；成功返回 1。 */
int
VideoDecoderContextFence(struct VideoDevice *vid, uint32_t unit,
                         struct pan_kmod_dev **out_dev,
                         struct pan_wddm_fence **out_fence);

/* ---- VideoSubmit.cpp ---- */

/* 输出视图与资源销毁时清表面号表（VideoDecoder.cpp、VideoResource.cpp 调）。 */
void
VideoSubmitSurfaceClear(struct VideoDevice *vid, const Resource *pRes,
                        uint32_t first_layer, uint32_t layer_count,
                        const char *where);

/* 销毁解码器时释放提交状态（VideoDecoder.cpp 调）。 */
void
VideoSubmitStateFree(void *state);

/* ---- VideoProcessor.cpp：绘制侧（VideoProcessorBlt.cpp）与 ClearView 取对象内部值 ---- */

/* 取视频处理器视图的资源与层范围（DcRecord.cpp、VideoResource.cpp 调）。返回 0
 * 成功，视图没建好回 -1。 */
int
VideoProcessorViewSurface(void *pDrvPrivate, Resource **out_res,
                          uint32_t *out_first_layer, uint32_t *out_layer_count);

/* 结构定义在 VideoProcessor.cpp，状态按 VideoProcessorState.h 的类型解释。处理器
 * 私有区为空时返回 NULL；视图没建好时回非 0。输入视图交出建视图时建好的分量视图
 * （out_channels），输出视图交出每个平面的渲染目标面（out_surface）；两者都交出
 * 视图所属的资源槽与视图取的级（out_res、out_mip_slice），供视频处理硬件填表面
 * 描述（资源先于视图销毁是运行时的约定，取到的指针只在本次调用内用）。 */
const void *
VideoProcessorBltState(void *pProcessor);

int
VideoProcessorViewInfo(void *pView, uint32_t *out_format,
                       uint32_t *out_width, uint32_t *out_height,
                       uint32_t *out_first_layer, uint32_t *out_array_size,
                       uint32_t *out_plane_count,
                       const struct VideoCoreVpChannels **out_channels,
                       struct pipe_surface *out_surface,
                       Resource **out_res, uint32_t *out_mip_slice);

/* 建处理器时用的速率转换项（VideoProcessorState.h 的 RateConversionKind，取
 * VideoProcessor.cpp 的 VideoProcessor::rate_kind）。处理器对象为空时回 -1，*out
 * 不改；否则返回 0 并写 *out。VideoProcessorBlt 按它填 DeinterlaceHwRequest.kind。 */
int
VideoProcessorRateKind(const void *pProcessor, uint32_t *out);

/* 第 stream 路的 IEP2 会话槽：交出私有区里那个指针的地址（执行层建会话时把新会话
 * 写在这里，拆处理器时由 VideoProcessor.cpp 逐个销毁）。stream 不小于
 * VideoProcessorState.h 的 kMaxStreams 或处理器对象为空时返回 NULL。
 * 必须是私有区里的地址而不是副本：会话在第一次使用时才建，只改副本会让执行层
 * 新建的会话丢掉。 */
struct VideoCoreDeintSession **
VideoProcessorDeintSlot(void *pProcessor, uint32_t stream);

/* 查一次处理器对象上的"同一原因只写第一次"槽（VideoProcessorDeintLogSlot）：第一次
 * 返回 1 并置位，之后返回 0。处理器对象为空或槽号越界时返回 0。 */
int
VideoProcessorLogDeintOnce(void *pProcessor, uint32_t slot);
