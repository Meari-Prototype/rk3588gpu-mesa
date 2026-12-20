/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Video.h --
 *    D3D9 视频模块的对象与入口声明。D3D9 的视频路径（DXVA2 解码、DXVA2 视频
 *    处理与 DXVA-HD）都从本头取声明，实现在 D3D9VideoCaps.cpp（适配器层的
 *    读数）、D3D9Adapter.cpp（视频类能力的回答）、D3D9VideoResource.cpp（视频格式
 *    表面与压缩缓冲）、D3D9VideoDecode.cpp（解码设备与帧）与 D3D9VideoProcess.cpp
 *    （视频处理设备、DXVA-HD 处理器与绘制）；模块文档见 rk3588gpu-win/docs/video/dxva2/。
 *
 *    现在有三部分：适配器层的视频读数与它的两个入口；DXVA2 解码的 7 个设备函数
 *    表成员（实现在 D3D9VideoDecode.cpp）；DXVA2 视频处理的 6 个与 DXVA-HD 的
 *    7 个设备函数表成员（实现在 D3D9VideoProcess.cpp）。视频类能力查询发生在建
 *    设备之前、入参不带设备，读数按适配器记一份（D3D9VideoCaps.cpp 的
 *    D3D9VideoCapsAcquire），第一次查询解码组（或 DXVA-HD 组）的视频类型时读
 *    一次。
 *
 *    读数分两部分：
 *      · 两个专利开关：VideoDecodeH264 与 VideoDecodeHevc，适配器键的 REG_DWORD，
 *        与 D3D11 一侧同一个键、同一个值名、同一个解析（UmdPolicy.h 的
 *        ParseAdapterRegistrySwitch）。kind 是公共层 VideoCaps.h 的 SwitchKind。
 *      · 0xE08 VIDEO_STATE：公开级、只读的转义，出参版本 1 为 64 字节、版本 2
 *        为 104 字节，本头只取两项共有的前五项（大小、版本、节点数、开关生效值、
 *        是否在运行）。
 *      · 节点映射：在同一台适配器上按节点元数据的名字记下各视频单元的节点序。
 *
 *    门槛不在这里：报不报某个解码 profile 由公共层 VideoCaps.h 的
 *    VideoStateFromE08 与 CodecNodeAvailable 判；视频类能力按 D3D9VideoCaps.h
 *    的 VIDEO_TYPES 分组，各组的答案表在同一头里。
 * 文档：VID-D9V-DEC
 */
#pragma once

#include "D3D9Private.h"

/* 视频模块的"同一原因只写第一次"：每个文件（或一组入口）一个原因枚举，配一份
 * 按原因编号的位图（每 32 个原因一个 LONG，D3D9_VIDEO_LOG_WORDS 给长度）。
 * reason 第一次出现时写一行，之后不写；位按原子或置，多线程下也只写一行。
 * warn 为真时按拒绝与失败写（带 WARNING 前缀，同 D3D9WarnOncef），为假时按
 * 回答写（不带前缀）。原因各占一位，不同原因不会互相吞掉第一行。实现在
 * D3D9VideoResource.cpp。 */
#define D3D9_VIDEO_LOG_WORDS(count) (((unsigned)(count) + 31u) / 32u)

void D3D9VideoLogOncef(volatile LONG *logged, unsigned reason, bool warn,
                       const char *format, ...);

/* 每进程最多记住几台适配器的读数。D3D9 程序通常只开一台；多显卡的进程也只
 * 会打开本驱动的适配器，四个槽位足够，满了按没读到处理并写原因。 */
enum { D3D9_VIDEO_CAPS_SLOTS = 4 };

/* 一台适配器的视频读数。owner 是运行时的适配器句柄（槽位空时为空），read 为 0
 * 时其余字段无意义。 */
struct D3D9VideoCaps
{
   HANDLE   owner;
   bool     read;
   /* 0xE08 的读数：ok 表示通道与信封都成功、回填不少于版本 1 的出参长度；
    * 不 ok 时后五项为 0，nt 与 status 是读回时的原值。 */
   bool     e08_ok;
   uint32_t e08_nt;
   uint32_t e08_status;
   uint32_t e08_backfill;
   uint32_t e08_size;
   uint32_t e08_version;
   uint32_t e08_nodes;
   uint32_t e08_video_enable;
   uint32_t e08_running;
   /* 两个专利开关：kind 见 VideoCaps.h 的 SwitchKind，value 是读到的 DWORD。 */
   unsigned sw_h264_kind;
   uint32_t sw_h264_value;
   unsigned sw_hevc_kind;
   uint32_t sw_hevc_value;
   /* 视频处理开关 VideoVpHw 的读数（与上面两个同一次读）：kind 取 VideoCaps.h 的
    * SWITCH_KIND_*，value 是读到的 DWORD；是否允许交给 RGA3 只看 VpHwAllowed。 */
   unsigned vp_hw_kind;
   uint32_t vp_hw_value;
   /* 视频节点映射：在认出的本 GPU 适配器上、关它的句柄之前查节点元数据得到
    * （AdapterPvQuery.h 的 AdapterPvQueryNodes），判定与拼法在 VideoCaps.h（本头
    * 不包含它，按原值存）。nodes_read 为假时没有发查询，原因在 nodes_why；
    * node_ordinal 的下标 = 单元号 - 1，0 = 没有该单元的节点；nodes_queried 是答复
    * 了的视频节点个数；nodes_stop_nt 是停下的那一次查询的返回值。 */
   bool     nodes_read;
   uint32_t node_ordinal[8];
   uint32_t nodes_queried;
   uint32_t nodes_stop_nt;
   char     nodes_why[128];
};

/* 取得本适配器的读数，必要时第一次读：按 QKGR 枚举出本 GPU 的 D3DKMT 适配器
 * 句柄，在它上面查节点映射、读三个开关（VideoDecodeH264、VideoDecodeHevc 与视频处理
 * 的 VideoVpHw）与 0xE08，按公共层的门槛算各行报不报，
 * 并写一行 "video: caps summary"（行形与 D3D11 一侧相同，前缀 d3d9ddi:）。
 * 同一台适配器只读一次、只写一次这行。返回 0 表示读不到或没有空槽位，原因已写。
 * hRTAdapter 只用作槽位的键（运行时的适配器句柄，打开适配器时给出）。
 * luid_valid、luid_high、luid_low 是打开适配器时读到的这台适配器的 LUID
 * （D3D9Adapter 的同名字段）：读到时只取 LUID 相同的那一台 D3DKMT 适配器。 */
const D3D9VideoCaps *D3D9VideoCapsAcquire(HANDLE hRTAdapter, bool luid_valid,
                                          unsigned luid_high, unsigned luid_low);

/* 设备一侧（解码设备、视频处理设备与 DXVA-HD 处理器）取读数的唯一入口：按建本
 * 设备的那台适配器的句柄与 LUID 取（D3D9Device 的同名字段，建设备时从适配器拷入），
 * 与适配器一侧查视频类能力时同一组键。程序没先查过视频类能力、读数在这里第一次
 * 读时，同样只取 LUID 相同的那一台 D3DKMT 适配器。device 为空时返回 0。 */
static inline const D3D9VideoCaps *
D3D9VideoCapsOfDevice(const D3D9Device *device)
{
   if (!device)
      return 0;
   return D3D9VideoCapsAcquire(device->hRTAdapter, device->luid_valid,
                               device->luid_high, device->luid_low);
}

/* 适配器关闭时释放它的槽位；没有槽位时什么都不做。 */
void D3D9VideoCapsRelease(HANDLE hRTAdapter);

/* 这台适配器的解码 profile 计划：0xE08 的读数、两个专利开关与节点映射经公共层
 * VideoCaps.h 的 VideoStateFromE08 与 BuildProfilePlan 算出。汇总行、解码组的
 * 回答（D3D9Adapter.cpp 的 D3D9VideoDecodeCapsQuery）与建解码设备
 * （D3D9VideoDecode.cpp 的 D3D9CreateDecodeDevice）都取这一份，三处的判定因此
 * 相同。caps 为空（读不到）时两个开关按关、读数与节点映射全 0，计划为空。
 * 返回类型在 VideoCaps.h（本头不包含它，调用方包含），这里只作前置声明。 */
namespace d3d10umd_vidcaps { struct ProfilePlan; }
d3d10umd_vidcaps::ProfilePlan D3D9VideoProfilePlanOf(const D3D9VideoCaps *caps);

/* 视频格式资源（NV12、P010、YUY2、AYUV）：建、开、放。实现在
 * D3D9VideoResource.cpp，D3D9Resource.cpp 的建资源、打开与 D3D9FreeResource
 * 三处分流调用。布局与用途判定在 D3D9VideoState.h。
 *
 * 建方一次 pfnAllocateCb 建整份分配、按平面导入别名，资源级私有数据
 * RKG_SURF_PRIV 写宽、Height、行距、层数与绑定；user_memory 为真的
 * CreateResource2 按原因拒绝（程序的内存与"一份分配、平面别名"不能混）。
 * 不受理的组合返回 E_INVALIDARG，无法创建返回 E_OUTOFMEMORY，两者都写原因。 */
HRESULT D3D9VideoResourceCreate(D3D9Device *device,
                                D3DDDIARG_CREATERESOURCE *data,
                                D3D9Resource *resource, bool user_memory);

/* 打开方的分流判据：私有数据里的 DXGI 格式是四种视频格式之一时为真（视频格式
 * 的共享表面按 RKG_SURF_PRIV 重算布局，走 D3D9VideoResourceOpen，不走呈现用
 * 表面的打开路径）。 */
bool D3D9VideoSharedDxgiFormat(uint32_t dxgi_format);

/* 打开共享的视频格式表面：按私有数据重算布局、按创建方的行距排平面，布局的
 * 总大小不超过打开的分配大小；成功时出参是新建的资源，调用方负责写
 * data->hResource 与 CPU 映射的判定。 */
HRESULT D3D9VideoResourceOpen(D3D9Device *device,
                              D3DDDIARG_OPENRESOURCE *data,
                              D3D9Resource **out_resource);

/* 放掉视频格式资源的平面别名、紧凑区与视频字段。第 0 个平面别名的引用归
 * D3D9Resource::pipe_resource，由 D3D9FreeResource 放。 */
void D3D9VideoResourceRelease(D3D9Resource *resource);

/* 解码目标的判据与层数：资源是视频格式资源、用途为解码目标（设有
 * DecodeRenderTarget 位的 NV12 或 P010）时为真，*out_layers 写层数（子资源号即层
 * 号，它的上界）。不是时为假、*out_layers 写 0。SetDecodeRenderTarget 的核对用它，
 * 不把 D3D9VideoSurface 的结构露到别的文件。 */
bool D3D9VideoResourceIsDecodeTarget(const D3D9Resource *resource,
                                     uint32_t *out_layers);

/* 视频格式表面的平面读数（D3D9VideoProcess.cpp 建采样视图与渲染目标面时用）：
 * 逻辑尺寸、层数、用途与每个平面的 pipe 资源。平面 0 与 D3D9Resource 的
 * pipe_resource 是同一份（NV12、P010 的色度平面是平面 1）。资源不是视频格式
 * 表面时返回 false、出参全 0。 */
struct D3D9VideoPlanes
{
   uint32_t format;        /* D3DDDIFORMAT 原值 */
   uint32_t width;         /* 逻辑宽 */
   uint32_t height;        /* 逻辑高（不含解码目标的对齐高度） */
   uint32_t layers;        /* 层数，子资源号的上界 */
   unsigned purpose;       /* d3d10umd_d9vstate::VideoPurpose */
   unsigned plane_count;   /* 1 或 2 */
   struct pipe_resource *plane[2];
};

bool D3D9VideoResourcePlanes(const D3D9Resource *resource,
                             D3D9VideoPlanes *out);

/* 视频格式表面一层当视频处理输入时的三张分量视图（公共层 VideoCoreVp.h 的
 * VideoCoreVpChannels）：第一次用到这一层时建，存在资源上，资源释放时放。
 * vp_format 是绘制层的格式值（VideoProcessorState.h 的 DxgiFormat）。无法创建
 * 时写原因返回 NULL，*out_result 写公共层的 VideoCoreVpChannelsResult。 */
struct VideoCoreVpChannels;
enum VideoCoreVpChannelsResult : int;
const struct VideoCoreVpChannels *
D3D9VideoResourceChannels(D3D9Device *device, D3D9Resource *resource,
                          uint32_t layer, uint32_t vp_format,
                          enum VideoCoreVpChannelsResult *out_result);

/* 放掉视频格式以外的表面当视频处理输入时存下的分量视图
 * （D3D9Resource::vp_rgb_channels，实现在 D3D9VideoProcess.cpp）。D3D9Resource.cpp
 * 释放资源时调；没有存过时什么都不做。 */
void D3D9VideoRgbChannelsRelease(D3D9Resource *resource);

/* 压缩缓冲：九种格式（D3DDDIFMT_PICTUREPARAMSDATA 150 ～ D3DDDIFMT_FILMGRAINBUFFER
 * 158）之一且设有 DecodeCompressedBuffer 位的资源，任何 Pool 都只建 CPU 后备
 * 存储，宽度即字节数。建在 D3D9VideoResource.cpp，D3D9Resource.cpp 的建资源入口
 * 分流调用；形态带了 mip、多重采样或图形用途位、或带 Flags2.UserMemory 时写原因
 * 返回 E_INVALIDARG。 */
HRESULT D3D9VideoCompressedBufferCreate(D3D9Device *device,
                                        D3DDDIARG_CREATERESOURCE *data,
                                        D3D9Resource *resource,
                                        bool user_memory);

/* 压缩缓冲的 CPU 后备存储与长度：解码一侧（DecodeExecute）按缓冲描述的偏移与
 * 长度在这里取指针。不是压缩缓冲时返回 NULL，*out_size 写 0。 */
const void *D3D9VideoCompressedBufferData(const D3D9Resource *resource,
                                          UINT subresource_index,
                                          size_t *out_size);

struct VideoNodeCtx;

/* 解码目标一层的取址材料：这一层的亮度平面在视频单元一侧的 32 位地址、行距与
 * 对齐高度。整份分配第一次被解码时在 node 号节点（节点表下标）的上下文上映射
 * 一次（之后各层按层距折算），资源销毁时解映射（D3D9VideoResourceDestroy）。
 * direct 为假时 P010 解码目标指紧凑区（解码单元写紧凑区，解完要转换）；为真时
 * 指 P010 自己的两个平面（AV1 的后处理器直接写）。资源不是解码目标、子资源号
 * 越过层数或映射失败时回非 0 并写原因。 */
struct D3D9DecodeTargetAddress
{
   uint64_t va;              /* 这一层的亮度起点 */
   uint64_t row_pitch;
   uint32_t aligned_height;
   bool     compact;         /* 亮度起点指紧凑区（P010 目标且 direct 为假） */
};

int D3D9VideoResourceDecodeTargetAddress(D3D9Resource *resource,
                                         uint32_t subresource_index,
                                         struct VideoNodeCtx *ctx, unsigned node,
                                         int direct,
                                         D3D9DecodeTargetAddress *out);

/* 视频格式资源销毁之前（D3D9Resource.cpp 的 D3D9DestroyResource 在交还分配之前
 * 调）：解码目标先清掉本设备各解码设备里指向它的引用，再等视频单元用完它、解
 * 32 位映射（D3D9VideoDecodeSurfaceDestroy）。之后 D3D9FreeResource 放别名。 */
void D3D9VideoResourceDestroy(D3D9Device *device, D3D9Resource *resource);

/* 解码目标销毁的解码一侧（实现在 D3D9VideoDecode.cpp，与 D3D11 一侧
 * VideoSubmitSurfaceClear 加 VideoDecoderSurfaceUnmap 同一口径）：
 *   1. 本设备各解码设备里 SetDecodeRenderTarget 记着的 resource 清掉；映射过时，
 *      H.264、HEVC、VP9 的表面号表里亮度地址等于某层某种亮度起点的项清掉（地址
 *      按 D3D9VideoState.h 的 DecodeSurfaceLumaAt 算，与结束帧取地址同一函数），
 *      否则后续帧会把已释放的地址当参考。
 *   2. 映射过时在 CPU 上等各节点已提交的最后一个作业，再在 node 号节点上解映射。
 *      上下文已拆时不解映射（地址随分配销毁由系统收回），写一行原因。 */
struct VfmtLayout;

struct D3D9DecodeSurfaceMap
{
   uint64_t va;              /* 整份分配的 32 位映射（0 = 没映射过） */
   uint64_t size;
   unsigned node;            /* 映射所在的节点（节点表下标） */
   uint32_t layers;
   const struct VfmtLayout *layout;  /* 资源的布局（层距与层内亮度起点） */
};

void D3D9VideoDecodeSurfaceDestroy(D3D9Device *device, HANDLE resource,
                                   const D3D9DecodeSurfaceMap *map);

/* 10 位输出：把这一层的紧凑区转成 P010 的两个平面。入口把资源的布局与四个平面
 * 别名换成公共层的转换读数（VideoCore.h 的 VideoCoreB10Desc），在设备的 3D 上下文
 * 上调用公共层的 VideoCoreB10Convert；32 位映射与驻留由本函数的前提保证（资源已
 * 驻留、紧凑区的视频单元地址已映射）。调用方在解码提交之后、3D 上下文已排好对
 * 本帧视频栅栏的等待时调。不是带紧凑区的 P010 解码目标、层号越界或转换失败时回
 * 非 0 并写原因（同一原因只写第一次）。 */
int D3D9VideoResourceB10Convert(D3D9Device *device, D3D9Resource *resource,
                                uint32_t layer, uint32_t src_bits);

/* 解码目标最后一次解码写它的视频栅栏值（结束帧提交成功时写；Lock 之前 CPU 等
 * 的就是它）。资源不是视频格式表面时什么都不做。 */
void D3D9VideoResourceRecordFence(const D3D9Resource *resource,
                                  uint64_t fence_value);

/* 这块表面记的视频栅栏值（0 = 没有解码写过它）。D3D9VideoDecode.cpp 的两处等待
 * 按它判要不要等。资源为空或不是视频格式表面时返回 0。 */
uint64_t D3D9VideoResourceFenceValue(const D3D9Resource *resource);

/* 记下这块表面最近一次已经在 3D 上下文上排过等待的值。同一个值再来时返回 false
 * （不必再排一次：之后排进 3D 上下文的工作都在那次等待之后）；值变了或第一次
 * 返回 true 并记下。资源为空或不是视频格式表面时返回 false。 */
bool D3D9VideoResourceNoteReadWait(D3D9Resource *resource, uint64_t fence_value);

/* 上一次已经在 3D 上下文上排过等待的值（0 = 没排过，等待的判定按它短路）。 */
uint64_t D3D9VideoResourceReadWaitValue(const D3D9Resource *resource);

/* 同步的两处接入点（实现在 D3D9VideoDecode.cpp，判定在 D3D9VideoState.h 的
 * VideoSyncBefore3DRead 与 VideoSyncBeforeCpuLock）：
 *   · D3D9VideoWaitBefore3DRead：解码表面被 3D 读取之前（Blt 与拷贝的提交、
 *     Present，以及视频处理），在 3D 上下文上 GPU 等这块表面的视频栅栏。
 *     entry 是日志里的接入点名字。失败只写原因，不影响调用方。
 *   · D3D9VideoWaitBeforeLock：Lock 之前 CPU 等同一个值，等到完成或设备丢失
 *     （公共层 VideoCoreCpuWait，不设上限；设备丢失经视频的设备丢失上报推进
 *     设备状态）。do_not_wait 为真（DoNotWait 的锁）时遇到未满足的点返回 false，
 *     由调用方返回 D3DDDIERR_WASSTILLDRAWING；其余情形一律返回 true。 */
void D3D9VideoWaitBefore3DRead(D3D9Device *device, D3D9Resource *resource,
                               const char *entry);
bool D3D9VideoWaitBeforeLock(D3D9Device *device, D3D9Resource *resource,
                             bool do_not_wait, const char *entry);

/* ---- 视频处理硬件（RGA3）：上下文、表面与作业跟踪 ---- */

struct VideoCoreVpHwSurface;  /* 公共层的表面描述（VideoCoreVp.h），这里不拉它 */
struct VideoVpHwUse;          /* 公共层的作业跟踪槽（VideoCoreVp.h） */

/* 视频处理的上下文（单元 7）：放在本设备的按单元节点表里（D3D9_DECODE_NODES
 * 那一组，D3D9VideoDecode.cpp），第一次用到时按节点映射的节点序建；拆设备时先
 * CPU 等它已提交的最后一个作业，再随节点表拆（D3D9VideoDecodeDestroyDevice）。
 * 节点映射没有该单元的节点、kmod 设备取不到或建上下文失败时返回 NULL，原因各写
 * 一行。 */
struct VideoNodeCtx *
D3D9VideoVpHwCtx(D3D9Device *device, uint32_t unit);

/* 这台适配器上 IEP2 能不能用于自适应去隔行（公共层 VideoCaps.h 的 Iep2Available：
 * 0xE08 读数被认、节点映射里单元 8 有节点序、VideoVpHw 开关允许）。caps 为 NULL
 * （没有读数）时回假。实现在 D3D9VideoProcess.cpp；视频处理的设备 GUID 列表、
 * 两份能力答复与 DXVA-HD 的处理器计数、绘制入口的去隔行判定都取这一处。 */
bool D3D9VideoIep2Available(const D3D9VideoCaps *caps);

/* 每台 D3D9 设备的 IEP2 去隔行执行状态（VideoCoreDeint.h 的 VideoCoreDeintDev：
 * 用户序号与计数）。设备结构在 D3D9Private.h 里，本模块不为它加字段，状态按设备
 * 指针登记在进程级的一张链表里（登记与实现在 D3D9VideoProcess.cpp）：
 *   · 建 D3D9 设备时调 D3D9VideoDeintDeviceCreate：登记一份并清零，用户序号从 1
 *     起。同一台设备再次建（指针相同）时先把上一份的合计写出来，再清零。
 *   · 绘制入口按设备指针取（D3D9VideoDeintState）：调用方持本设备的 pipe 锁，
 *     销毁也取同一把锁，槽在一次绘制期间有效。取不到（分配失败或设备没登记）时
 *     这一次按 bob 画并写一行原因，不让绘制回错。
 *   · 拆设备时调 D3D9VideoDeintDeviceDestroy：写这台设备的合计
 *     （VideoCoreDeintLogTotals）并释放它的条目。D3D9State.cpp 的 D3D9DestroyDevice
 *     在拆 pipe 与视频节点上下文之前调；建设备的四条失败路径也调。
 *   · 关适配器时调 D3D9VideoDeintDeviceRelease：作为最后的处理释放本适配器还留着的条目
 *     （设备没有走 DestroyDevice 的情形）。
 * 同一个单元 8 上下文上的多路输入共用这一份的用户序号，0xE0C 按（上下文，用户
 * 序号）取结果，因此不能每处理器一份。 */
struct VideoCoreDeintDev;
void D3D9VideoDeintDeviceCreate(D3D9Device *device);
void D3D9VideoDeintDeviceDestroy(D3D9Device *device);
void D3D9VideoDeintDeviceRelease(HANDLE hRTAdapter);
struct VideoCoreDeintDev *D3D9VideoDeintState(const D3D9Device *device);

/* 32 位映射用的上下文（选分页队列）：有解码主上下文（VDPU381）时用它（与解码
 * 同一做法：映射在它的分页队列上建），否则用 RGA3 自己的；两者都没有时返回 NULL。
 * *out_node 是选中的节点在节点表的下标（资源销毁时按同一节点解映射）。 */
struct VideoNodeCtx *
D3D9VideoVpHwMapCtx(D3D9Device *device, unsigned *out_node);

/* CPU 等一块表面记下的视频处理作业：到点、没有记过或设备已丢失时不阻塞。
 * do_not_wait 为真且还没到点时返回 false，调用方回"还在画"。device 为空时不
 * 上报设备丢失（资源释放的收尾路径没有设备）。 */
bool
D3D9VpHwWaitUse(D3D9Device *device, const struct VideoVpHwUse *use,
                bool do_not_wait, const char *where);

/* Lock 之前等视频处理硬件的作业（实现在 D3D9VideoProcess.cpp）：视频格式表面用
 * 资源上的跟踪槽，普通纹理用那里按资源记的一张表。entry 是调用入口的短词（锁
 * 入口为 rga3-lock），写进等待失败日志的 where=。 */
bool
D3D9VideoWaitBeforeLockVpHw(D3D9Device *device, D3D9Resource *resource,
                            bool do_not_wait, const char *entry);

/* 视频处理硬件发现设备丢失时的上报口：与解码的同一路（推进设备状态、写一行
 * 原因），对象写 RGA3 的上下文。 */
void
D3D9VpHwLostReport(void *ctx, uint64_t fence_value, uint32_t nt,
                   const char *reason);

/* 视频格式表面在视频处理硬件上的一块表面：整份分配在视频单元一侧的 32 位映射
 * （已有解码目标的映射时沿用同一份）与这一层的两个地址。资源不是视频格式表面时
 * 回非 0（由 D3D9VideoProcess.cpp 按 panfrost 的布局取 RGB 表面）。 */
int
D3D9VideoResourceVpHwSurface(D3D9Resource *resource, uint32_t layer,
                             unsigned map_node, struct VideoNodeCtx *map_ctx,
                             struct VideoCoreVpHwSurface *out);

/* 视频格式表面的作业跟踪槽；不是视频格式表面时返回 NULL（普通纹理记在
 * D3D9VideoProcess.cpp 的表里）。 */
struct VideoVpHwUse *
D3D9VideoResourceVpHwUse(D3D9Resource *resource);

/* 在 node 号节点上解一块视频表面在视频处理硬件上的 32 位映射（资源销毁时用）：
 * 节点上下文已拆时不解映射、写一行原因并回非 0（地址随分配销毁由系统收回）。 */
int
D3D9VideoResourceVpHwUnmap(D3D9Device *device, unsigned node, uint64_t va,
                           uint64_t size, D3D9Resource *resource);

/* Lock/Unlock 的分流判据：视频格式表面（resource->video 非空）与压缩缓冲。
 * 两者都由 D3D9Resource.cpp 的 D3D9Lock/D3D9Unlock 成块转给本文件：视频格式表
 * 面按用途直接映射或经暂存复制（解码目标的色度平面在对齐高度处，程序按
 * 行距 × Height 找它），压缩缓冲的锁只返回 CPU 后备存储里的指针。 */
bool D3D9VideoResourceHandlesLock(const D3D9Resource *resource);

HRESULT D3D9VideoResourceLock(D3D9Device *device, D3D9Resource *resource,
                              D3DDDIARG_LOCK *data, UINT subresource_index);

HRESULT D3D9VideoResourceUnlock(D3D9Device *device, D3D9Resource *resource,
                                const D3DDDIARG_UNLOCK *data,
                                UINT subresource_index);

/* DXVA2 解码的 7 个设备函数表成员（pfnCreateDecodeDevice 起），实现在
 * D3D9VideoDecode.cpp。入口都持 D3D9PipeLockGuard；拒绝与不支持写对象、字段与
 * 取值，同一原因只写第一次。 */
HRESULT APIENTRY D3D9CreateDecodeDevice(HANDLE hDevice,
                                        D3DDDIARG_CREATEDECODEDEVICE *data);
HRESULT APIENTRY D3D9DestroyDecodeDevice(HANDLE hDevice, HANDLE hDecode);
HRESULT APIENTRY D3D9SetDecodeRenderTarget(
   HANDLE hDevice, const D3DDDIARG_SETDECODERENDERTARGET *data);
HRESULT APIENTRY D3D9DecodeBeginFrame(HANDLE hDevice,
                                      D3DDDIARG_DECODEBEGINFRAME *data);
HRESULT APIENTRY D3D9DecodeEndFrame(HANDLE hDevice,
                                    D3DDDIARG_DECODEENDFRAME *data);
HRESULT APIENTRY D3D9DecodeExecute(HANDLE hDevice,
                                   const D3DDDIARG_DECODEEXECUTE *data);
HRESULT APIENTRY D3D9DecodeExtensionExecute(
   HANDLE hDevice, const D3DDDIARG_DECODEEXTENSIONEXECUTE *data);

/* DestroyDevice 的作为最后的处理：拆掉还留着的视频节点上下文（D3D9State.cpp 的
 * D3D9DestroyDevice 在拆 pipe 之前调）。运行时保证每个解码设备先于设备销毁。 */
void D3D9VideoDecodeDestroyDevice(D3D9Device *device);

/* DXVA2 视频处理的 6 个设备函数表成员（pfnCreateVideoProcessDevice 起），实现在
 * D3D9VideoProcess.cpp。入口都持 D3D9PipeLockGuard；拒绝与不支持写对象、字段与
 * 取值，同一原因只写第一次。
 *
 * 建（CreateVideoProcessDevice）核对设备 GUID、视频描述与目标格式，判定在
 * D3D9VideoState.h 的 VpDeviceVerdictOf；绘制最多 8 路（主流加 7 个子流），
 * 逐行设备拒绝隔行样本、bob 设备按场取行、自适应设备把三帧交 IEP2（参考帧不够
 * 或参数不合时退返回 bob）。绘制在设备的 pipe 上，合成器在第一次交 GPU 画时建、
 * 随本对象拆，绘制前后保存与还原 pipe 状态（公共层 VideoCore.h 的 VideoCoreVpBlt）。 */
HRESULT APIENTRY D3D9CreateVideoProcessDevice(
   HANDLE hDevice, D3DDDIARG_CREATEVIDEOPROCESSDEVICE *data);
HRESULT APIENTRY D3D9DestroyVideoProcessDevice(HANDLE hDevice,
                                               HANDLE hVideoProcess);
HRESULT APIENTRY D3D9VideoProcessBeginFrame(HANDLE hDevice,
                                            HANDLE hVideoProcess);
HRESULT APIENTRY D3D9VideoProcessEndFrame(
   HANDLE hDevice, D3DDDIARG_VIDEOPROCESSENDFRAME *data);
HRESULT APIENTRY D3D9SetVideoProcessRenderTarget(
   HANDLE hDevice, const D3DDDIARG_SETVIDEOPROCESSRENDERTARGET *data);
HRESULT APIENTRY D3D9VideoProcessBlt(
   HANDLE hDevice, const D3DDDIARG_VIDEOPROCESSBLT *data);

/* DXVA-HD 的七个设备函数表成员（pfnCreateVideoProcessor 起），实现在
 * D3D9VideoProcess.cpp：建拆处理器、两个设状态、两个取私有状态与一次绘制
 * （VideoProcessBltHD）。入口都持 D3D9PipeLockGuard，只返回 S_OK、E_INVALIDARG
 * 与 E_OUTOFMEMORY（DXVA-HD 的 DDI 规则，不按设备状态门回设备丢失码）；拒绝与
 * 不支持写对象、字段与取值，同一原因只写第一次。
 *
 * 处理器 GUID 取视频处理设备的三个 GUID（D3D9VideoCaps.h 的 VpGuidIndex：逐行、
 * bob 与 IEP2 可用时的自适应去隔行）；
 * blt 状态七类与流状态十九类的归类与字段核对在 D3D9VideoState.h 的
 * HdBltStateClassOf、HdStreamStateClassOf 与 Hd*VerdictOf，绘制时的换算在同头的
 * HdOutputStateOf、HdStreamStateOf。两个 Private 入口一律返回 E_INVALIDARG 并写
 * GUID：驱动没有自定的私有状态。 */
HRESULT APIENTRY D3D9CreateVideoProcessor(
   HANDLE hDevice, D3DDDIARG_DXVAHD_CREATEVIDEOPROCESSOR *data);
HRESULT APIENTRY D3D9DestroyVideoProcessor(HANDLE hDevice,
                                           HANDLE hVideoProcessor);
HRESULT APIENTRY D3D9SetVideoProcessBltState(
   HANDLE hDevice, const D3DDDIARG_DXVAHD_SETVIDEOPROCESSBLTSTATE *data);
HRESULT APIENTRY D3D9GetVideoProcessBltStatePrivate(
   HANDLE hDevice, D3DDDIARG_DXVAHD_GETVIDEOPROCESSBLTSTATEPRIVATE *data);
HRESULT APIENTRY D3D9SetVideoProcessStreamState(
   HANDLE hDevice, const D3DDDIARG_DXVAHD_SETVIDEOPROCESSSTREAMSTATE *data);
HRESULT APIENTRY D3D9GetVideoProcessStreamStatePrivate(
   HANDLE hDevice, D3DDDIARG_DXVAHD_GETVIDEOPROCESSSTREAMSTATEPRIVATE *data);
HRESULT APIENTRY D3D9VideoProcessBltHD(
   HANDLE hDevice, const D3DDDIARG_DXVAHD_VIDEOPROCESSBLTHD *data);
