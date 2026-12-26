/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCore.h --
 *    D3D11 与 D3D9 共用的视频公共层的接口：与 D3D 无关的解码、提交与视频处理绘制
 *    三侧。一侧是 D3D11 的视频接口（VideoDecoder.cpp、VideoSubmit.cpp、
 *    VideoCaps.cpp、VideoProcessorBlt.cpp），另一侧是 D3D9 的 DXVA2 解码与视频处理
 *    （D3D9VideoDecode.cpp、D3D9VideoProcess.cpp）；两侧共用同一份实现，出错时只修
 *    一处。
 *
 *    本头给出：
 *      · 视频节点上下文的建与拆（VideoNodeCtxCreate、VideoNodeCtxDestroy）：在指定
 *        节点上建 kmod 上下文、命令缓冲与监视栅栏；
 *      · 分配与 32 位映射（VideoCoreMap32、VideoCoreAllocAndMap、
 *        VideoCoreReleaseBuffer）：建 panfrost BO、取 KMT 分配句柄、在视频单元一侧
 *        映射 32 位地址、解映射并放 BO；
 *      · 写表提交（VideoCoreSubmitFrameTable）：一帧写表交到视频上下文，栅栏值与
 *        作业槽的记账；
 *      · 两向栅栏等待（VideoCoreSyncBeforeDecode、VideoCoreSyncAfterSubmit）：
 *        3D → 视频与视频 → 3D；两个视频节点之间的栅栏接力
 *        （VideoCoreChainFence）；CPU 等栅栏的唯一入口（VideoCoreCpuWait：
 *        无限等待，设备丢失经上报口报一次）；
 *      · 视频状态的读取与能力查询的汇总行（VideoCoreVideoStateRequest、
 *        VideoCoreVideoStateReply、VideoCoreParseVideoState、VideoCoreCapsLists、
 *        VideoCoreCapsSummaryLine）：已移进 vcore_state.h 并在这里包含，三侧同一份
 *        信封、门槛与拼法；
 *      · 设备丢失的上报口（VideoCoreLostSink）：本层不认 D3D 设备，发现设备丢失时
 *        回调一次，由调用方置粘滞位并经自己的通道上报；
 *      · 视频处理与 10 位转换绘制前后的 pipe 状态保存与还原（VideoPipeStateSave、
 *        VideoPipeStateRestore）；视频处理的绘制层本身在 VideoCoreVp.h；
 *      · 10 位输出（P010）的转换（VideoCoreB10Convert、VideoCoreB10Destroy）：两次
 *        绘制、片元着色器与状态对象的建与拆都在本层；
 *      · 旧格式（VDPU121）原生布局的拷贝（VideoCoreNativeCopy、
 *        VideoCoreNativeDestroy）：与 P010 转换同一套写法（两次绘制、texel buffer
 *        视图、状态对象的建与拆），状态对象与计数单独一份。
 *
 *    入参只取 pipe_screen、pipe_context、pipe_resource、kmod 设备、视频节点上下文、
 *    kmod 栅栏、合成器、一份与 D3D 无关的处理状态（VideoProcessorState.h 的输出与
 *    每路输入状态）与一次转换的资源读数（VideoCoreB10Desc）。D3D11 的 Device*、
 *    Adapter*、D3D10DDI_HDEVICE、DDI 的视图与 D3D11_1DDI_VIDEO_PROCESSOR_STREAM
 *    留在调用方；日志行与算法与本层抽出之前逐字相同。
 *
 *    依赖：VideoKmod.h（kmod 入口的等大小镜像）、vcore_state.h（VIDEO_STATE 的信封
 *    与读数、能力查询的汇总行；它再包含 VideoCaps.h 与 rk3588gpu_wddm.h）、
 *    VideoProcessorState.h（处理状态与纯逻辑）与 rk3588gpu_wddm.h（rkgpu_video_state）；
 *    实现侧另用 VideoFormat.h（视频资源的布局）与 VideoB10State.h（10 位转换的规划）。
 *    VideoCaps.h 用 dxva.h，包含本头之前先有 <windows.h>（驱动侧经 State.h）。本头
 *    只给 C++ 文件包含。
 *
 *    视频节点上下文、32 位映射、节点间的接力、写表提交与 CPU 等栅栏的实现在 kmod
 *    的 C 层（src/panfrost/lib/kmod/pan_wddm_kmod_video_core.c/.h）：那一层只用 kmod
 *    的单步入口与契约头，D3D12 前端（C）要用同一份。本层的同名函数签名不变，只把
 *    写一行、限频与设备丢失接成回调。两向等待、分配与放、视频处理与 10 位转换仍
 *    在本文件与 VideoCoreVp.cpp。
 *
 *    解码器公共层（src/rockchip/vcore/vcore_decode.h）与 D3D 的接点在
 *    VideoCoreDecodeOps.cpp：本头给出取接点表入口的原型。设备丢失的上报口、一帧
 *    收尾的结果与"同一原因每个对象只写第一次"三项由那个头定义，本头包含它。
 * 文档：VID-D11V-CORE
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "VideoKmod.h"
#include "VideoCaps.h"
#include "VideoProcessorState.h"
#include "rk3588gpu_wddm.h"
/* 解码器公共层的接点表、设备丢失的上报口、一帧收尾的结果与 VideoLogOnce。 */
#include "vcore_decode.h"
#include "vcore_state.h"

struct VfmtLayout;

struct pipe_screen;
struct pipe_context;
struct pipe_resource;
struct pipe_sampler_view;
struct pipe_surface;

namespace d3d10umd_viddec { struct SubmitBindings; }

/* ---- 视频节点的上下文 ---- */

/* 一个视频节点在一台设备上的上下文。fence_value 是本上下文已提交作业的最高
 * 栅栏值（0 = 还没提交过），提交路径经 SubmitBindings 的 last_submitted 读写。
 *
 * 字段序与宽度同 kmod C 层的 pan_wddm_kmod_video_core_ctx（pan_wddm_kmod_video_core.h，
 * 经 VideoKmod.h 取到；字段类型就是那里的真类型，下面的 static_assert 逐字段锁住）：
 * 上下文、命令缓冲与栅栏的建与拆在 kmod 的 C 层，那里按同一块内存读写，本层按
 * pan_wddm_kmod_video_core_ctx 指针传过去。 */
struct VideoNodeCtx
{
   struct pan_kmod_dev              *dev;
   uint64_t                          hcontext;
   struct pan_wddm_kmod_video_cmdbuf cmdbuf;
   struct pan_wddm_fence             fence;
   uint64_t                          fence_value;
};

static_assert(sizeof(struct VideoNodeCtx) == sizeof(struct pan_wddm_kmod_video_core_ctx),
              "VideoNodeCtx is the same memory as kmod's pan_wddm_kmod_video_core_ctx");
static_assert(offsetof(struct VideoNodeCtx, hcontext) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, hcontext) &&
              offsetof(struct VideoNodeCtx, cmdbuf) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, cmdbuf) &&
              offsetof(struct VideoNodeCtx, fence) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, fence) &&
              offsetof(struct VideoNodeCtx, fence_value) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, fence_value),
              "VideoNodeCtx field offsets match kmod's pan_wddm_kmod_video_core_ctx");

/* 在 node_ordinal 号节点上建 unit 号单元（VideoCaps.h 的 VideoUnit）的视频上下文、
 * 命令缓冲与监视栅栏，填进 *ctx（ctx->dev 置为 dev）。节点序由调用方按节点映射
 * 给出；内核只受理单元号与该节点在节点表里的单元一致的上下文。成功返回 0；失败按
 * 已建的部分逆序回退、写原因（带节点序与单元号）并回非 0，*ctx 的句柄清零。
 * 实现在 kmod 的 C 层（pan_wddm_kmod_video_core.c），本层只把日志接成回调。 */
int
VideoNodeCtxCreate(struct pan_kmod_dev *dev, uint32_t node_ordinal, uint32_t unit,
                   struct VideoNodeCtx *ctx);

/* 拆一份上下文（栅栏 → 命令缓冲 → 上下文，best-effort，各步写日志在 kmod）。
 * 实现在 kmod 的 C 层。 */
void
VideoNodeCtxDestroy(struct VideoNodeCtx *ctx);

/* ---- 解码器公共层的接点表 ----
 * 解码器公共层（vcore_decode.h 的 VideoCoreOps）不直接调 gallium 与 kmod：建块
 * 与 32 位映射、放块、CPU 映射、栅栏、两向等待、提交、接力与日志都经那张表。
 * 实现只有一份（VideoCoreDecodeOps.cpp），D3D11 与 D3D9 共用：每一项就是公共层
 * 抽出之前那一处调用（本文件的同名函数）。 */
const struct VideoCoreOps *
VideoCoreDecodeOps(void);

/* ---- 分配与 32 位映射 ---- */

/* 给分配映射一个 32 位视频地址（复用命令缓冲的分页队列，调用方声明分配已由 3D
 * 一侧驻留）。成功返回 0 并把地址写 *out_va；失败回 -1。实现在 kmod 的 C 层。 */
int
VideoCoreMap32(struct pan_kmod_dev *dev, const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
               uint32_t alloc, uint64_t bytes, uint64_t *out_va);

/* 建好 BO 并映射：一步到位，失败时已放 BO。 */
int
VideoCoreAllocAndMap(struct pipe_screen *screen, struct pan_kmod_dev *dev,
                     const struct pan_wddm_kmod_video_cmdbuf *cmdbuf, uint64_t bytes,
                     struct pipe_resource **io_res, uint32_t *io_alloc,
                     uint64_t *io_size, uint64_t *io_va);

/* 放一块 BO：先解映射（若有地址），再放 BO。keep_va 为 1 时不释放地址，只清记录
 * （地址留到分配销毁时由系统收回）。调用前本对象的作业必须都已完成。 */
void
VideoCoreReleaseBuffer(struct pan_kmod_dev *dev, const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                       int keep_va, struct pipe_resource **io_res,
                       uint64_t *io_va, uint64_t io_size);

/* ---- 写表提交与两向栅栏等待 ----
 * 入参是提交绑定（kmod 设备、视频上下文、命令缓冲、栅栏与作业槽）、写表与设备
 * 丢失的上报口；不认 D3D 设备，也不上报错误到运行时。 */

/* 一帧写表的提交：栅栏读到饱和值时不再提交；本帧的栅栏值接在已提交作业的最高值
 * 之后（每个在途作业有自己的值）；提交失败按 NT 码判设备丢失两路；成功后记上下文
 * 的最高值并用 JobSlotCommit 记作业槽。log_mask 与 log_bit 是调用方给"提交失败"
 * 一行的限频位；作业栅栏无效一行由本层自己的计数限频；tag
 * 是日志行末尾的格式标记（H.264 传空串）。回视频提交的结果，设备丢失已回调上报。
 *
 * 提交本身（栅栏值、NT 码分类与失败行）在 kmod 的 C 层；作业槽的记账留在本层
 * 一侧（JobSlotRing 是 C++ 类型），次序是先提交、再记账、最后回本帧的栅栏值。 */
VideoSubmitOutcome
VideoCoreSubmitFrameTable(d3d10umd_viddec::SubmitBindings *b,
                          const RKG_VID_SUB_PRIV *table, uint32_t *log_mask,
                          uint32_t log_bit, uint32_t frame, uint32_t slot,
                          const char *tag, uint64_t *out_fence,
                          const VideoCoreLostSink *lost);

/* 3D → 视频：flush 设备的 pipe 上下文，在 b 的视频上下文上 GPU 等 VM 栅栏到 3D
 * 的提交点；GPU 等待排不上时退返回 CPU 等 VM 栅栏到同一点（VideoCoreCpuWait）。
 * 返回 VIDEO_SUBMIT_OK 表示可以提交（3D 一侧没有未完成的点，或等待已排上或已等到）；
 * VIDEO_SUBMIT_FAILED 表示两种等待都没有成立（原因已写），解码单元可能在 3D 还
 * 读写同一表面时写它，调用方不提交这一帧；VIDEO_SUBMIT_DEVICE_LOST 表示设备已
 * 丢失（已回调上报）。3D 上下文不回答查询（纯软件档、组未建）时没有 3D 时间线可
 * 等，返回 OK。 */
VideoSubmitOutcome
VideoCoreSyncBeforeDecode(struct pipe_context *pipe,
                          d3d10umd_viddec::SubmitBindings *b,
                          const VideoCoreLostSink *lost);

/* CPU 等 kmod 栅栏 fence 到 point，不设上限。视频与 3D 的
 * 栅栏都由内核推进：每个作业有超时，超时或整卡复位时被中止的作业也按失败报完成，
 * 栅栏总会到点或被置成饱和值，无限等待不会停住；设上限反而会把慢而正确的作业当成
 * 错误、到点后照旧访问未写完的数据。等待按 2 s 分段：进入阻塞前写一行详细行
 * （"CPU wait begin"），第 1、2、4、8… 段等满仍未到点各写一行"CPU wait still
 * pending"，之后到点再写一行"CPU wait reached"，段满不回超时（见 kmod 的
 * pan_wddm_kmod_video_core_cpu_wait）。
 * 返回 0：已到点（point 为 0 时不等）。回 -ENODEV：设备丢失（栅栏读到饱和值、point
 * 是饱和值或等待回 -ENODEV），已经 lost 上报（reason 取 where）。其它非 0：等待
 * 失败，写一行原因（对象、栅栏值、当前值与返回值；每个 where 各自计数，前 3 次
 * 写全、之后限频），调用方按失败处理。where 是调用点的字符串常量（日志与上报的
 * 原因），限频按它的指针区分调用点。实现在 kmod 的 C 层。 */
int
VideoCoreCpuWait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                 uint64_t point, const VideoCoreLostSink *lost, const char *where);

/* 视频 → 3D：提交之后在 3D 上下文的 kmod 句柄上 GPU 等视频栅栏到本帧的值。返回 true
 * 表示此后排进 3D 上下文的工作一定在本帧解码之后执行；返回 false 时 3D 上下文没有
 * 排上等待。 */
bool
VideoCoreSyncAfterSubmit(struct pipe_context *pipe,
                         d3d10umd_viddec::SubmitBindings *b,
                         uint64_t fence_value, const VideoCoreLostSink *lost);

/* 两个视频节点之间的栅栏接力：作业提交在 wait_fence 所属的上下文上，本函数在
 * hcontext 的上下文上先 GPU 等 wait_fence 到 wait_value，再把 signal_fence 信号到
 * 接在它已提交的最高值之后的那个值。AV1 在节点 2 上解码、输出与作业槽记在节点 1
 * 上，用它把节点 2 的作业接到节点 1 的栅栏上；节点 1 的上下文按序执行，接力的值
 * 到点时两个节点上这一帧与之前的作业都已完成。两份上下文都是本层的 VideoNodeCtx，
 * 两个栅栏都是 kmod 的视频栅栏。
 *
 * 成功回接力的值并把 *last_submitted 写回它；失败返回 0（原因写一行，限频位
 * log_mask/log_bit 由调用方给，tag 是日志行的格式标记），调用方退返回 CPU 等
 * wait_fence。*out_lost 置 1 表示设备丢失（栅栏读不到或信号回 -ENODEV）。失败行按
 * 两个视频节点的序写出（`node 2 -> node 1`），与 AV1 抽出之前逐字相同。实现
 * 在 kmod 的 C 层。 */
uint64_t
VideoCoreChainFence(struct pan_kmod_dev *dev, uint64_t hcontext,
                    const struct pan_wddm_fence *wait_fence, uint64_t wait_value,
                    const struct pan_wddm_fence *signal_fence,
                    uint64_t *last_submitted, uint32_t *log_mask, uint32_t log_bit,
                    uint32_t frame, const char *tag, int *out_lost);

/* ---- 视频处理与 10 位转换共用的 pipe 状态保存与还原 ----
 * 视频处理的绘制层在 VideoCoreVp.h。 */

/* 视频处理与 10 位输出转换共用的 pipe 状态保存与还原。保存：
 * panfrost_wddm_video_state_save（应用的绑定存进 panfrost 上下文里一份只给本模块
 * 用的快照、渲染条件关掉、内部绘制记账开始），再解绑几何、外壳、域着色器与流输出
 * 目标，采样掩码设成全部采样、每像素一次着色。还原：panfrost_wddm_video_state_restore，
 * 写回保存时的全部值（含保存时一个顶点缓冲都没绑的情形）。保存返回 false 时这条路
 * 不可用，调用方不绘制。快照与 pipe 的清除、blit 用的 blitter 快照互相独立，两项
 * 之间可以调用清除与 blit。 */
bool
VideoPipeStateSave(struct pipe_context *pipe);

void
VideoPipeStateRestore(struct pipe_context *pipe);

/* ---- 结束帧交回的错误 ---- */

/* 一帧结束时要经 pfnSetErrorCb 交回运行时的错误码；0 表示不交回。
 *
 * 视频解码的结束帧入口（PFND3D11_1DDI_VIDEODECODERENDFRAME）没有返回值，它的文档
 * 既不给返回码，也不列出可经 pfnSetErrorCb 交回的错误，因此属于
 * "Handling Errors" 一节里"不应出现任何错误"的一类 [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/handling-errors.md]。
 * 运行时不认的错误一律判为致命：先记 Dr. Watson，再主动移除设备（等同返回
 * D3DDDIERR_DEVICEREMOVED）。所以一帧解不了（库拒绝、收尾失败、内存不足）时只跳过
 * 这一帧，不交回错误：这一帧不提交作业，输出表面保持上一次的内容，运行时认为它
 * 成功。设备丢失不在这里交，由 VideoCoreLostSink 在发现的那一步上报。 */
uint32_t
VideoCoreEndFrameError(enum VideoCoreDecResult result);

/* ---- 10 位输出（P010）的转换 ----
 * 解码单元写不出 P010，只写 RK 紧凑 10 位（8 位码流写 NV12）。P010 资源每层在
 * 两个 P010 平面之后另有紧凑区（布局在 VideoFormat.h），解码单元的输出与参考都
 * 指紧凑区。每帧解完，本层在 3D 上下文上画两次（亮度、色度），把这一层的紧凑区
 * 转成 P010 的两个平面；拆包的算式与 CPU 参照在 VideoB10State.h，片元着色器的
 * NIR 在 VideoB10Nir.h，两者逐位相同。
 *
 * 入参只有 pipe、本层的转换状态对象与一次转换的资源读数（VideoCoreB10Desc）。
 * 32 位映射与驻留的判定留在调用方：四个别名必须已经可用（资源已驻留、视频单元
 * 一侧的 32 位地址已映射），本层不取 kmod 句柄与地址，也不认 D3D 设备。失败只回
 * 非 0 并写原因（对象、字段与取值）；设备是否丢失不在本层上报，由调用方按自己的
 * 通道判断与上报。 */

/* 转换的状态对象：一个顶点着色器、八个片元着色器（[平面][8 位或 10 位][是否
 * 数组]）与混合、深度模板、光栅化、顶点元素、采样器五个状态对象，以及本设备的
 * 转换计数。对象在第一次转换时建，着色器与状态对象在第一次要画时一次建齐，建不齐
 * 时记 failed，之后的转换按同一原因拒绝、不再重试。结构在 VideoCore.cpp，本头只
 * 给指针。 */
struct VideoCoreB10;

/* 一次转换的资源读数。layout 是资源的布局（VideoFormatLayout.h 的 vfmtComputeLayout
 * 结果，紧凑区行距为 0 表示资源没有紧凑区）；width、height 是逻辑尺寸（不含
 * 对齐），array_size 是层数，layer 是要转换的层号。dxgi_format 与 hAllocation
 * 只进日志。src_bits 是解码单元写进紧凑区的位深：10 写紧凑 10 位，8 写 NV12。
 * compact 是紧凑亮度与紧凑色度两个平面的源别名（R8_UINT），dst 是 P010 亮度与
 * 色度两个平面的目标别名（R16_UINT、R16G16_UINT）；四个别名都按资源的逻辑高度
 * 建，按同一份分配导入。 */
struct VideoCoreB10Desc
{
   const struct VfmtLayout *layout;
   uint32_t                 dxgi_format;
   uint32_t                 width;
   uint32_t                 height;
   uint32_t                 array_size;
   uint32_t                 layer;
   uint32_t                 src_bits;
   uint32_t                 hAllocation;
   struct pipe_resource    *compact[2];
   struct pipe_resource    *dst[2];
};

/* 把一层的紧凑区转成 P010 的两个平面：两次绘制（亮度、色度），画前画后保存与
 * 还原应用的 pipe 状态，画完 flush 并取 3D 上下文 VM 栅栏的提交点写
 * *out_submit_point（3D 上下文没有回答时不写，保持调用方给的值）。*io 是本设备的
 * 转换状态对象，为 NULL 时现建。返回 0 成功；非 0 已写原因，P010 平面保持转换前
 * 的内容。前提：pipe、io、desc 与 out_submit_point 非空，desc 的 layout 与四个
 * 别名非空；本帧的解码已提交，3D 上下文已排好对本帧视频栅栏的等待。 */
int
VideoCoreB10Convert(struct pipe_context *pipe, struct VideoCoreB10 **io,
                    const struct VideoCoreB10Desc *desc,
                    uint64_t *out_submit_point);

/* 拆转换状态对象：pipe 非空时放掉自建的着色器与状态对象，再释放对象本身并把
 * *io 置空。本对象的各项计数不全为 0 时先写一行合计。 */
void
VideoCoreB10Destroy(struct pipe_context *pipe, struct VideoCoreB10 **io);

/* 转换的一项计数：n 是次数，logged 表示第一行是否已经写过。同一原因只写第一行。
 * 本层的各项计数记在每台设备的转换状态对象里（与对象同寿命，在调用方的设备串行
 * 之内写），两种 API、两台设备互不影响；入口一侧在没有设备时的参数核对由调用方
 * 自己记。 */
struct VideoCoreB10Reason
{
   unsigned n;
   bool     logged;
};

/* 记一次原因：n 加一；第一次调用返回 true（调用方据此写日志），此后返回 false。 */
inline bool
VideoCoreB10LogFirst(struct VideoCoreB10Reason *r)
{
   r->n++;
   if (r->logged)
      return false;
   r->logged = true;
   return true;
}

/* ---- 旧格式（VDPU121）原生布局的拷贝 ----
 * VDPU121 把解码输出写进按 DXVA 表面号的私有原生缓冲（PIPE_BUFFER，字节布局与
 * 隐含布局逐字节一一对应，见 VideoNativeState.h）；结束帧提交之后由 3D 上下文把
 * 原生布局拷进应用的 NV12 表面。拷贝画两次：亮度画 R8 目标（宽 × 高）、色度画
 * R8G8 目标（宽 / 2 × 高 / 2），源是原生块的 texel buffer 视图（target =
 * PIPE_BUFFER，着色器按线性字节下标 txf，算式在 VideoNativeState.h，NIR 在
 * VideoNativeNir.h）。写法与 10 位输出的转换（VideoCoreB10Convert）同构，状态
 * 对象与计数单独一份：两者的源（紧凑区纹理与 texel buffer）、目标格式
 * （R16/R16G16 与 R8/R8G8）与着色器都不同，合一份要在每个分支判种类，计数也会
 * 混在一起。
 *
 * 入参只有 pipe、本层的拷贝状态对象与一次拷贝的资源读数（VideoCoreNativeDesc）。
 * 目标平面与 32 位映射、驻留的判定留在调用方：源块已由解码单元写过（本帧的视频
 * 栅栏已在 3D 上下文排上等待），两个目标平面别名必须已经可用；本层不取 kmod 句柄
 * 与地址，也不认 D3D 设备。失败只回非 0 并写原因（对象、字段与取值）；设备是否
 * 丢失不在本层上报，由调用方按自己的通道判断与上报。 */

/* 拷贝的状态对象：一个顶点着色器、两个片元着色器（亮度、色度）与混合、深度
 * 模板、光栅化、顶点元素、采样器五个状态对象，以及本设备的拷贝计数。对象在
 * 第一次拷贝时建，着色器与状态对象在第一次要画时一次建齐，建不齐时记 failed，
 * 之后的拷贝按同一原因拒绝、不再重试。结构在 VideoCore.cpp，本头只给指针。 */
struct VideoCoreNative;

/* 一次拷贝的资源读数。src 是源原生块的资源（PIPE_BUFFER、R8_UINT，
 * VideoCoreAllocBuffer 建的块），frame_size 是它的字节数（布局的 FrameSize），
 * pitch 与 chroma_offset 是布局的行距与色度起点，width 与 height 是本帧的像素
 * 宽高（宏块取整多出的部分不拷）。dst 是两个目标平面的别名资源（R8 亮度、
 * R8G8 色度），由调用方给：D3D11 取输出视图层的平面别名，D3D9 取解码目标的
 * 平面别名；本层按第 0 层画满整个别名。 */
struct VideoCoreNativeDesc
{
   struct pipe_resource *src;         /* 源原生块（PIPE_BUFFER、R8_UINT） */
   uint32_t              frame_size;  /* 布局的 FrameSize（源块字节数） */
   uint32_t              pitch;       /* 布局的 Pitch（亮度一行的字节数） */
   uint32_t              chroma_offset; /* 布局的 ChromaOffset（色度起点） */
   uint32_t              width;       /* 本帧的像素宽 */
   uint32_t              height;      /* 本帧的像素高 */
   struct pipe_resource *dst[2];      /* R8 亮度、R8G8 色度两个目标平面 */
};

/* 把一个原生块的布局拷进两个目标平面：两次绘制（亮度、色度），画前画后保存与
 * 还原应用的 pipe 状态，画完 flush 并取 3D 上下文 VM 栅栏的提交点写
 * *out_submit_point（3D 上下文没有回答时不写，保持调用方给的值）。*io 是本设备
 * 的拷贝状态对象，为 NULL 时现建。返回 0 成功；非 0 已写原因，目标平面保持拷贝
 * 前的内容。前提：pipe、io、desc 与 out_submit_point 非空，desc 的 src 与两个
 * dst 非空；本帧的解码已提交，3D 上下文已排好对本帧视频栅栏的等待。 */
int
VideoCoreNativeCopy(struct pipe_context *pipe, struct VideoCoreNative **io,
                    const struct VideoCoreNativeDesc *desc,
                    uint64_t *out_submit_point);

/* 拆拷贝状态对象：pipe 非空时放掉自建的着色器与状态对象，再释放对象本身并把
 * *io 置空。本对象的各项计数不全为 0 时先写一行合计（video: native copy
 * totals …）。 */
void
VideoCoreNativeDestroy(struct pipe_context *pipe, struct VideoCoreNative **io);
