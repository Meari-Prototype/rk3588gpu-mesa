/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Video.h --
 *    D3D11 视频接口的设备、资源与子对象声明（VideoFuncs.cpp 填表时用）。
 * 文档：VID-D11V-CORE
 */
#pragma once

#include <windows.h>
#include <d3d10umddi.h>

#include "VideoCoreVp.h"   /* 视频处理硬件的表面与跟踪槽（VideoVpHwUse 等） */
#include "VideoCoreDeint.h" /* 每设备一份的 IEP2 执行状态（VideoCoreDeintDev） */
#include "VideoFormat.h"

struct Device;
struct Adapter;
struct Resource;
struct pipe_screen;
struct pipe_context;
struct pipe_resource;
struct pipe_sampler_view;
struct pipe_surface;
struct VideoCoreCompositor; /* 视频处理的合成器（公共层 VideoCoreVp.cpp 定义，绘制入口间只传指针） */
struct VideoCoreVpChannels; /* 一路输入的三张分量视图（公共层 VideoCoreVp.h） */
struct pan_kmod_dev;    /* kmod 设备（只当不透明句柄传，pan_kmod.h 的定义不必拉进来） */
struct pan_wddm_fence;  /* 3D 上下文的 VM 栅栏（pan_wddm_fence.h） */
struct VideoDecoderCtx; /* 每设备一份的视频上下文（VideoDecoder.cpp 定义，这里只当不透明指针） */
struct VideoNodeCtx;    /* 一个视频节点的上下文（公共层 VideoCore.h） */
struct VideoCoreDecoder; /* 解码器公共层的解码器对象（src/rockchip/vcore/vcore_decode.h） */
struct VideoCoreB10;    /* 10 位输出转换的状态对象（公共层 VideoCore.cpp 定义，这里只当不透明指针） */
struct VideoCoreNative; /* 旧格式原生布局拷贝的状态对象（公共层 VideoCore.cpp 定义，这里只当不透明指针） */

struct VideoDevice
{
   Device *device;
   Adapter *adapter;
   struct pipe_screen *screen;
   struct pipe_context *pipe;

   /* 本设备按视频单元的上下文：下标 = 单元号 - 1（VideoCaps.h 的 VideoUnit，八个
    * 单元；单元 6 是编码单元、用户态不用，单元 7 是 RGA3、单元 8 是 IEP2，后两者都
    * 是视频处理用）。该单元上第一个 CreateVideoDecoder 按适配器的节点映射取节点序来
    * 建，DestroyVideoDevice 拆（VideoDecoder.cpp；VDPU381 的那一份最后拆）。VDPU381
    * 的那一份是每个解码器的主上下文，32 位映射与解码表面的等待都按它做。结构体在
    * VideoDecoder.cpp 里，类型在此不透明。 */
   struct VideoDecoderCtx *unit_ctx[8];

   /* 本设备的解码器（公共层的解码器对象，经 VideoCoreDecoder::next 链起）：建解码器
    * 时挂上、拆时摘下；输出视图或资源销毁时沿它清各解码器的表面号表
    * （VideoSubmit.cpp 的 VideoSubmitSurfaceClear）。运行时按设备串行调视频入口，
    * 链不另加锁。 */
   struct VideoCoreDecoder *decoders;

   /* 视频处理器绘制用的合成器：本设备第一次绘制时建，DestroyVideoDevice 前清理。
    * 结构在公共层（VideoCoreVp.cpp：着色器、状态对象与 NV12 输出的中间表面），
    * 这里只当不透明指针；软件屏不建 VideoDevice、绘制走不到这里。 */
   struct VideoCoreCompositor *vp_compositor;

   /* 10 位输出转换用的转换状态对象：本设备第一次转换时建，DestroyVideoDevice
    * 前清理。结构在公共层（VideoCore.cpp：片元着色器、状态对象与两次绘制），
    * 这里只当不透明指针。 */
   struct VideoCoreB10 *b10;

   /* 旧格式（VDPU121）原生布局拷贝用的状态对象：本设备第一次拷贝时建，
    * DestroyVideoDevice 前清理。结构在公共层（VideoCore.cpp：着色器、状态对象
    * 与两次绘制），这里只当不透明指针。 */
   struct VideoCoreNative *native;

   /* 能力读数（VideoCaps.cpp 的 InitPlan 在这个设备第一次查
    * profile 时填一次：专利开关经 pfnQueryAdapterInfoCb2 读适配器键、
    * 视频节点可用性经 pfnEscapeCb 读 0xE08，随后写一行 video: caps summary）。
    * 开关"类型不对 / 回调缺失 / 时机未到"都按关记（kind 取 VideoCaps.h 的
     * SWITCH_KIND_*，值只在读到 DWORD 时有意义）；0xE08 读失败记全 0
     * （e08_ok = false，汇总行写 read-failed）。能力计划不跨调用缓存：入口每次
     * 按这些读数在 VideoCaps.cpp 现算，这里只留纯读数。
     * 值类型用纯标量，本头不拉 VideoCaps.h（那会经 dxva.h 进整个前端）。 */
   bool caps_init_done;
   volatile LONG caps_summary_flag; /* 汇总行的一次性写权（InterlockedExchange） */
   int sw_h264_kind;
   int sw_hevc_kind;
   uint32_t sw_h264_value;
   uint32_t sw_hevc_value;
   /* 视频处理开关 VideoVpHw 的读数（与上面两个同一次读）：kind 取 VideoCaps.h 的
    * SWITCH_KIND_*，value 是读到的 DWORD。是否允许交给 RGA3 只看 VideoCaps.h 的
    * VpHwAllowed（只有读到 DWORD 且值为 0 时为假）。 */
   int vp_hw_kind;
   uint32_t vp_hw_value;
   /* 本设备的 RGA3 路径已停用：一次提交失败（不是设备丢失）之后由执行层置位，
    * 此后视频处理都在 GPU 上画（判定原因 disabled）。 */
   bool vp_hw_disabled;
   bool e08_ok;               /* 通道 + 信封 + 回填 >= 64 字节 */
   uint32_t e08_size;
   uint32_t e08_version;
   uint32_t e08_nodes;
   uint32_t e08_video_enable;
   uint32_t e08_running;
   uint32_t e08_backfill;     /* 内核回填的出参字节数 */
   uint32_t e08_nt;           /* 转义通道的 NT 码（失败行与汇总用） */
   uint32_t e08_status;       /* 信封 status（失败行与汇总用） */

   /* IEP2 去隔行（VideoCoreDeint.h）的每设备执行状态：下一个用户序号、作业数与
    * 各退回原因的计数。D3D11 的每个处理器对象各带 8 个会话指针（VideoProcessor.cpp
    * 的 VideoProcessor），会话的四块缓冲由执行层建与拆；多路输入共用一个单元 8 的
    * 上下文时用户序号从这里取，按（上下文，序号）取结果才不会取到另一路的。 */
   struct VideoCoreDeintDev deint;
};

/* 建 VideoDevice：只记适配器、屏与 pipe 上下文，不建视频上下文；
 * 调用方（CreateDevice）只在 panfrost 屏且接口 11.1 及以上时调它，
 * 建成后才写 *ppfnRetrieveSubObject；软件屏一字不写。 */
VideoDevice *CreateVideoDevice(Device *pDevice, Adapter *pAdapter);

void DestroyVideoDevice(VideoDevice *vid);

HRESULT APIENTRY
VideoRetrieveSubObject(
   D3D10DDI_HDEVICE hDevice,
   UINT32 SubDeviceID,
   SIZE_T ParamSize,
   void *pParams,
   SIZE_T OutputParamSize,
   void *pOutputParamsBuffer);

/* 能力与开关的九个入口（VideoCaps.cpp 实现，VideoFuncs.cpp 的
 * 五版表在这里挂名；判定都在 VideoCaps.h）。原型按 WDK 头 d3d10umddi.h 的
 * typedef 写，x86 的 __stdcall 由 APIENTRY 带上。 */
VOID APIENTRY VideoCapsGetProfileCount(D3D10DDI_HDEVICE, UINT *);
VOID APIENTRY VideoCapsGetProfile(D3D10DDI_HDEVICE, UINT, GUID *);
VOID APIENTRY VideoCapsCheckDecoderFormat(D3D10DDI_HDEVICE, CONST GUID *,
                                          DXGI_FORMAT, BOOL *);
VOID APIENTRY VideoCapsConfigCount(D3D10DDI_HDEVICE,
                                   CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT *);
VOID APIENTRY VideoCapsGetConfig(D3D10DDI_HDEVICE,
                                 CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT,
                                 D3D11_1DDI_VIDEO_DECODER_CONFIG *);
VOID APIENTRY VideoCapsBufferTypeCount(D3D10DDI_HDEVICE,
                                       CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT *);
VOID APIENTRY VideoCapsGetBufferInfo(D3D10DDI_HDEVICE,
                                     CONST D3D11_1DDI_VIDEO_DECODER_DESC *, UINT,
                                     D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *);
VOID APIENTRY VideoCapsQueryVideoCapabilities(D3D10DDI_HDEVICE,
                                              D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY,
                                              UINT, VOID *);

/* 视频格式资源。一份资源一份分配，层首尾相接；按布局把每个平面导入一个 pipe
 * 资源（别名），Resource::resource 指亮度别名，其余状态（布局、色度别名、分配
 * 句柄、解码缓冲类型）记在本结构里。布局取 VideoFormat.h 的公式，不在这里另算：
 * D3D9 一侧与共享表面的打开方按同一个公式还原布局。 */
struct VideoResource
{
   uint32_t        dxgi_format;    /* 四种视频格式之一（VfmtDxgi） */
   struct VfmtInfo info;           /* 平面构成（vfmtGetInfo 的副本） */
   struct VfmtLayout layout;       /* 行距、对齐高度、层大小、平面偏移、层距、总大小 */
   uint32_t        width;          /* 原始宽（不含对齐） */
   uint32_t        height;         /* 原始高（不含对齐） */
   uint32_t        array_size;     /* 层数 */
   int             is_decoder;     /* 按解码布局排（带 BIND_DECODER 且 CPU 映射不到，
                                    * 对齐高度取 align(h,64)；判定见 vfmtDecoderLayout） */
   UINT            hAllocation;    /* 一次 pfnAllocateCb 回的 KMT 分配句柄 */
   struct pipe_resource *alias[2]; /* 亮度 / 色度平面别名（打包格式只用 [0]） */
   int             is_buffer;      /* 解码缓冲（带 BIND_DECODER 的缓冲），普通 CPU 可读写 */
   UINT            decoder_buffer_type; /* 11.1 及以上接口的 DecoderBufferType */

   /* 表面的 32 位地址。整份分配在视频单元一侧
    * 映射一次，第一次用作解码输出或参考时建立（输出视图建立时视频上下文已建就
    * 地映射，否则延到首次提交），记在这里；资源销毁时先 CPU 等最后一次写它的
    * 视频作业（fence_value，由结束帧提交记），再解映射。map_va 为 0 表示未映射，
    * map_size 是映射时交给 kmod 的字节数（已按页对齐，解映射用同一值）。 */
   uint64_t        map_va;
   uint64_t        map_size;
   uint64_t        fence_value;
   /* fence_value 是哪个视频单元的栅栏（VideoCaps.h 的 VideoUnit）。每个视频节点
    * 的上下文各有一份监视栅栏，栅栏值只在它那一份上有意义：结束帧按本帧解码器的
    * CodecHomeUnit 记，CPU 访问与解映射的等待取同一份（VideoDecoder.cpp 的
    * VideoDecoderContextFence）。0 表示还没记过（结束帧写入时两项一起写），读取
    * 时按 VDPU381 取。 */
   uint32_t        fence_unit;

   /* 10 位输出：带 BIND_DECODER 的 P010 每层有紧凑区（layout.compact_*）。
    * compact[] 是紧凑亮度与紧凑色度的 R8_UINT 源别名（建资源与打开共享资源时
    * 导入，没有紧凑区时为空），3D 上下文转换时采样它们。b10_point 是最后一次
    * 由 3D 上下文写这份资源 flush 之后 VM 栅栏的提交点：P010 的两个平面由转换
    * 写，旧格式（VDPU121）的 NV12 两个平面由原生布局拷贝写，CPU 访问前要等到
    * 这个点；0 表示还没有 3D 上下文写过它。 */
   struct pipe_resource *compact[2];
   uint64_t        b10_point;

   /* YUY2 的全宽取样别名：PIPE_FORMAT_R8G8_R8B8_UNORM，宽为像素宽，与平面别名
    * 同一份分配、同一行距。纹理单元按 4:2:2 还原每个像素的 Y、U、V（x 取 Y，
    * y、z 取插值后的 U、V），视频处理器与 R8G8_B8G8_UNORM 视图都从它取样；
    * 平面别名（半宽的 R8G8B8A8）只给拷贝、上传、清除与 R8G8B8A8 视图用。其余
    * 格式为空；导入失败时也为空（建资源仍然成功，取样方按缺别名写原因拒绝）。 */
   struct pipe_resource *packed422;

   /* 视频处理硬件（RGA3）作业用过这份表面时记下的上下文与栅栏值。32 位映射
    * 仍是上面的 map_va（与解码同一份），这里只多记一次等待：资源销毁与 CPU
    * 访问之前先 CPU 等它，作业未完成时解映射会造成视频 IOMMU 页错误。 */
   struct VideoVpHwUse vp_hw;
};

/* 建资源分流（CreateResource11WithTextureLayout 遇四种视频格式或带 BIND_DECODER
 * 的缓冲调，在 11.x 结构上取 DecoderBufferType）：一次 pfnAllocateCb 建整份
 * 分配，按布局导入平面别名，初始数据按平面写入；失败时内部 SetError 并收尾已建
 * 的对象，返回后调用方直接返回。 */
void
VideoResourceCreate(D3D10DDI_HDEVICE hDevice,
                    const D3D11DDIARG_CREATERESOURCE *pCreateResource,
                    Resource *pResource,
                    D3D10DDI_HRTRESOURCE hRTResource);

/* 销毁收尾（DestroyResource 在 pResource->video 非空时调）：解引用平面别名、
 * 释放本结构并置空指针。分配随亮度别名（wddm_owned）的最后一次放掉销毁。 */
void
VideoResourceDestroy(Device *pDevice, struct pipe_context *pipe,
                     Resource *pResource);

/* 共享打开（OpenResource 在 RKG_SURF_PRIV 的格式是视频格式时调）：两侧按同一
 * 模板（格式、宽、高、层数、绑定）算同一布局，借来的分配（wddm_owned = 0）
 * 按布局导入平面别名，核布局总大小不超过分配大小。失败内部 SetError。 */
void
VideoResourceOpenShared(D3D10DDI_HDEVICE hDevice,
                        const D3D10DDIARG_OPENRESOURCE *pOpenResource,
                        Resource *pResource);

/* 按槽地址统一登记或清零视频格式资源各平面别名的分配日志属主；建资源、打开
 * 共享资源、身份轮换与销毁资源共用这一处实现，避免多处重复遍历内部别名。 */
void
VideoResourceSetOwner(Device *pDevice, const struct VideoResource *v,
                      uint64_t h_d3d);

/* 某一层的亮度与色度平面别名（单层、target = TEXTURE_2D）：旧格式（VDPU121）
 * 原生布局拷贝的目标平面（VideoCore.h 的 VideoCoreNativeDesc 按第 0 层画满整个
 * 别名，公共层不取层号）。多层数组的资源级别名画不到视图指定的层，按层的平面
 * 偏移（平面偏移 + 层距 × 层号）另导一份；同一分配按句柄去重为同一个 BO，重复
 * 导入不再走打开。单层资源（平面别名 target 是 TEXTURE_2D）的资源级别名就是
 * 这一层，调用方直接用 alias，不调本入口。返回 0 成功；导入失败放掉已导入的、
 * out 两项清空并回非 0。 */
int
VideoResourceLayerPlanes(struct pipe_screen *screen, struct VideoResource *v,
                         uint32_t layer, struct pipe_resource *out[2]);

/* ---- 视频处理硬件（RGA3）的上下文、映射与表面 ---- */

/* 本设备的 IEP2 能不能用于自适应去隔行：0xE08 读数被认、适配器上记着的节点映射
 * 里单元 8 有节点序、VideoVpHw 的开关读数允许（判定的唯一实现在 VideoCaps.h 的
 * Iep2Available，本入口只把读数搬过去）。能力答复、建处理器时用的速率转换项与
 * VideoProcessorBlt 的去隔行判定都读它（VideoProcessor.cpp 实现；读数取
 * VideoDevice 上记着的 0xE08 与适配器的节点映射）。读数还没读过时本入口先补一次
 * VideoCaps.cpp 的同一初始化：三项能力答复、建处理器与绘制因此用同一份读数与同一个
 * 速率转换计数。 */
bool
VideoProcessorIep2Available(struct VideoDevice *vid);

/* ---- 设备移除之后的返回码 ---- */

/* 视频入口的失败码：设备已上报移除之后，有返回值的入口交
 * DXGI_ERROR_DEVICE_REMOVED（D3D11 运行时按它认定设备丢失并把设备从应用手里摘掉），
 * 其余失败照原样交回原因码。DeviceLost 是本设备的粘滞位（State.h），由解码、
 * 资源与视频处理三处的设备丢失上报口置上（VideoSubmit.cpp 的 submit_lost_report）；
 * 置上之后提交类入口先看它，不再走提交。纯函数。
 *
 * 用的地方：VideoSubmit.cpp 的三个开始帧与三个交缓冲、VideoProcessorBlt.cpp 的
 * 视频处理绘制（入口的粘滞检查和执行途中的设备丢失）。E_FAIL 在运行时看来只是
 * 这一次入口失败，不会把设备判为移除，所以设备丢失这一路必须换码。 */
static inline HRESULT
VideoFailureResult(BOOL device_lost, HRESULT reason)
{
   return device_lost ? DXGI_ERROR_DEVICE_REMOVED : reason;
}

/* 本设备的路径能不能交 RGA3：开关允许（VideoCaps.h 的 VpHwAllowed）、适配器的
 * 节点映射里有 RGA3、本设备没有因提交失败停用，三项都满足时为真。入口只在它为
 * 真时取表面与映射（否则视频处理照起点在 GPU 上画）。定义为普通函数（* VideoResource.cpp）：读数的解释在 VideoCaps.h，本头不拉它。 */
bool
VideoCoreVpHwReady(const struct VideoDevice *vid);

/* unit 号单元的上下文：已有就回它；没有时按节点映射的节点序建（单元 7 的分流
 * 上下文）。节点映射没有该单元时返回 NULL 并写一行（对象、字段与取值照
 * CreateVideoDecoder 的拒绝行）。返回的是按单元的槽里的同一条记录，拆设备时由
 * VideoDecoderDestroyDeviceContext 拆。 */
struct VideoNodeCtx *
VideoVpHwCtx(struct VideoDevice *vid, uint32_t unit);

/* 32 位映射用的上下文（选分页队列）：有解码主上下文（VDPU381）时用它（与解码
 * 同一做法），否则用 RGA3 自己的。两者都没有时返回 NULL。 */
struct VideoNodeCtx *
VideoVpHwMapCtx(struct VideoDevice *vid);

/* 视频格式资源的整份分配在视频单元一侧的 32 位映射（R5）：已映射时直接返回 0；
 * 否则按"设计总述"第 5 条选分页队列、映射整份分配并记进 v->map_va 与 map_size
 * （与解码同一份，VideoDecoderSurfaceMap 之后看到已映射直接沿用）。没有分配、
 * 没有可用的上下文或映射失败时回非 0 并写一行。 */
int
VideoResourceEnsureVa(struct VideoDevice *vid, struct VideoResource *v);

/* 等一块表面记下的作业：ctx 为空、栅栏为 0 或栅栏已到点时不阻塞；nowait 为真
 * 且还没到点时返回 false（调用方按"还在画"报）。设备丢失同样返回 true（此后照旧
 * 访问）并上报一次。where 是调用点的字符串常量（日志与上报的原因）。 */
bool
VideoVpHwWaitUse(Device *pDevice, const struct VideoVpHwUse *use, bool nowait,
                 const char *where);

/* 准备一块表面（R4 的表面描述）：视频格式资源按布局与整份映射求两个 32 位地址，
 * 普通纹理用 panfrost 的帮助函数取分配并按 make_linear 转线性（分配换了时先等
 * 旧作业、解映射旧的，再映射与记下来）。失败时 out 的 valid 为 0、why 写原因并
 * 写一行（每种原因第一次）。入口只在视频处理硬件可能用到这块表面时调用（RGA3 就绪
 * 或 IEP2 可用；两路都用同一份 32 位映射）。 */
int
VideoVpHwSurfaceOfResource(struct VideoDevice *vid, Resource *pRes,
                           uint32_t layer, uint32_t level, bool make_linear,
                           struct VideoCoreVpHwSurface *out);

/* 普通纹理的跟踪槽收尾（DestroyResource 调）：先 CPU 等跟踪的作业，再解映射它
 * 建的 32 位地址，最后释放结构。没有跟踪槽时什么都不做。 */
void
VideoVpHwResourceDestroy(Device *pDevice, Resource *pRes);

/* 解码器（VideoDecoder.cpp）。各格式的块、跨帧状态与结束帧在解码器公共层
 * （src/rockchip/vcore/vcore_decode.h），本前端只把 DDI 的入参换成公共层的输入。 */
struct VideoDecoder;

/* 视频处理器与 10 位输出转换共用的 pipe 状态保存与还原（公共层 VideoCore.cpp，
 * 口径见 VideoCore.h 的同名声明）。保存返回 false 时这条路不可用，调用方不绘制。 */
bool
VideoPipeStateSave(struct pipe_context *pipe);

void
VideoPipeStateRestore(struct pipe_context *pipe);

/* 10 位输出（VideoB10.cpp）。解码单元写 P010 解码纹理的紧凑区，每帧解完由本
 * 设备的 3D 上下文转成 P010；转换本身在公共层（VideoCore.cpp 的
 * VideoCoreB10Convert），D3D9 的 DXVA2 解码同样调它。接口口径见
 * rk3588gpu-win/docs/video/d3d11-video/ten-bit/reference.md。 */

/* 解码单元在这一层的输出：亮度与色度的 32 位地址、行距与对齐高度。direct 为 0
 * 时 P010 解码纹理指紧凑区（out_compact = 1，解完要调 VideoB10ConvertAfterDecode），
 * NV12 指它自己的两个平面（out_compact = 0）；direct 为 1 时两种格式都指纹理自己
 * 的两个平面（解码单元直接写 P010，AV1 的后处理器）。表面未映射、层号越界或地址超过 32 位
 * 时返回非 0，出参清零。 */
int
VideoB10TargetPlanes(const struct VideoResource *v, uint32_t layer, int direct,
                     uint32_t *out_luma_gpu, uint32_t *out_chroma_gpu,
                     uint32_t *out_stride, uint32_t *out_aligned_height,
                     int *out_compact);

/* 把一层的紧凑区转成 P010 的两个平面：转调公共层的转换入口（画两次、画前画后
 * 保存与还原应用的 pipe 状态），画完记 3D 提交点（VideoResource::b10_point）。
 * src_bits 是解码单元写进紧凑区的位深：10 写紧凑 10 位，8 写 NV12。前提：本帧的
 * 解码已提交，且 VideoSubmitSyncAfterSubmit 已在 3D 上下文上排好对本帧视频栅栏的
 * 等待并返回 true。返回 0 成功；非 0 已写原因，P010 平面保持转换前的内容。 */
int
VideoB10ConvertAfterDecode(Device *pDevice, Resource *pRes, uint32_t layer,
                           uint32_t src_bits);

/* CPU 访问 P010 资源之前等 3D 上下文执行完最后一次转换（VideoSyncBeforeCpuAccess
 * 调）。nowait 时不阻塞，还没完成返回 false。 */
bool
VideoB10SyncBeforeCpu(Device *pDevice, const Resource *pRes, const char *where,
                      bool nowait);

/* 拆本设备的转换状态对象（DestroyVideoDevice 在 pipe 还活着时调）：转调公共层
 * 的拆入口，放掉转换的着色器与状态对象，并写一行计数合计。 */
void
VideoB10Destroy(VideoDevice *vid);

/* 旧格式（VDPU121）原生布局拷贝的状态对象拆入口（公共层 VideoCore.h 的
 * VideoCoreNativeDestroy 同名声明，VideoPipeStateSave 的声明方式）：DestroyVideoDevice
 * 在 pipe 还活着时直接调，放掉拷贝的着色器与状态对象，并写一行计数合计。 */
void
VideoCoreNativeDestroy(struct pipe_context *pipe, struct VideoCoreNative **io);

/* 视频处理器的绘制入口（VideoProcessorBlt.cpp）。入口把 DDI 的视图与流结构换成
 * 公共层的读数（输出状态、每路的处理器状态与输入视图的分量视图），逐层准备与
 * 绘制在公共层（VideoCoreVp.h）：一到八路输入按流号叠到 RGB 或 NV12 输出上，
 * 背景、平面 alpha、去隔行、颜色管线都在那里。绘制在设备自己的 pipe 上下文上
 * 进行，画前画后保存与还原 pipe 状态；屏没有图形能力时按原因拒绝。 */
HRESULT APIENTRY VideoVpBlt(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOutputView,
                            UINT OutputFrame, UINT StreamCount,
                            CONST D3D11_1DDI_VIDEO_PROCESSOR_STREAM *pStreams);

/* 拆合成器（DestroyVideoDevice 在拆视频上下文之后、释放 VideoDevice 之前调）：
 * 转调公共层的拆合成器，放掉着色器、状态对象与中间表面。 */
void
VideoVpDestroyCompositor(VideoDevice *vid);

/* D3D11 一侧视频处理的拒绝与绘制计数（VideoProcessorBlt.cpp 定义，本进程各设备
 * 共用一份）。 */
extern struct VideoCoreVpCounters VideoCoreVpCounter;

/* 写一行本进程 D3D11 视频处理的日志合计（VideoCoreVpCounter）。
 * DestroyVideoDevice 在拆 VideoDevice 之前调一次：各拒绝点只写第一行，
 * 合计给出每类原因的条数。 */
void
VideoVpLogBltTotals(void);

/* 写一行本设备的 IEP2 去隔行合计（VideoDevice::deint）：作业数、复用数、退返回 bob
 * 的次数、设备丢失的次数与每个非 0 原因的次数。DestroyVideoDevice 在拆视频上下文
 * （单元 8 的上下文也会随之拆掉）之前调一次；状态本身随 VideoDevice 释放。 */
void
VideoVpLogDeintTotals(VideoDevice *vid);

/* 处理器对象上"同一原因只写第一次"的槽：去隔行判定退返回 bob 的四个原因各占一个
 * （VideoProcessorState.h 的 DeinterlaceFallback 里能退回的那四个；kFallbackNone
 * 不写）。绘制侧按槽号查一次处理器对象，第一次回真。 */
enum VideoProcessorDeintLogSlot {
   kVideoProcessorDeintLogRefsMissing = 0,
   kVideoProcessorDeintLogHwUnavailable,
   kVideoProcessorDeintLogFormat,
   kVideoProcessorDeintLogSize,
   kVideoProcessorDeintLogSlotCount
};

/* 绘制侧从处理器对象取内部值。结构定义在 VideoProcessor.cpp，状态按
 * VideoProcessorState.h 的类型解释。处理器私有区为空时返回 NULL；视图没建好时回
 * 非 0。输入视图交出建视图时建好的分量视图（out_channels），输出视图交出每个平面
 * 的渲染目标面（out_surface）；两者都交出视图所属的资源槽与视图取的级
 * （out_res、out_mip_slice），供视频处理硬件填表面描述（资源先于视图销毁是
 * 运行时的约定，取到的指针只在本次调用内用）。 */
extern "C" {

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

}

/* panfrost 侧的视频取数口（panfrost_wddm_video_kmod_dev、
 * panfrost_wddm_video_resource_alloc、panfrost_wddm_video_context_sync 与 pipe 状态
 * 的保存与还原）与 kmod 视频入口的原型只在 VideoKmod.h 写一份（经 VideoCore.h
 * 取到）。 */
