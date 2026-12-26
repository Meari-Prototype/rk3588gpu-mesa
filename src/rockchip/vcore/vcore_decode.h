/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode.h --
 *    D3D11 视频解码（VideoDecoder.cpp、VideoSubmit.cpp）与 D3D9 的 DXVA2 解码
 *    （D3D9VideoDecode.cpp）共用的解码器公共层：一个解码器的解码器级缓冲、作业槽、
 *    表面号表与各格式的跨帧状态，以及一帧的结束帧（各格式的组库输入、写表、
 *    提交与收尾）。两侧只把各自 DDI 的入参换成本层的输入，判定、建块、组库输入、
 *    提交与日志行只有这一份。
 *
 *    本层给出：
 *      · 接点表 VideoCoreOps：本层要用的 gallium 与 kmod 各入口（建块与 32 位映射、
 *        放块、CPU 映射与解映射、读栅栏、CPU 等栅栏、两向等待、写表提交、两个节点
 *        之间的接力、写一行与限频）。本层不直接调它们，也不认 D3D 与 gallium 的
 *        类型：表里只有函数指针、void * 与 stdint 的类型，D3D12 的 C 前端原样转进来；
 *      · 解码器对象 VideoCoreDecoder：调用方填接点表、两个视频节点的句柄、编码格式、
 *        样本宽高、输出格式与日志用的入口名，之后由本层建块与持有状态；
 *      · 建与拆（VideoCoreDecBuild、VideoCoreDecDestroy）：按格式建行缓冲、四个
 *        作业槽（码流块与私有表）、每个表面号一块 colmv（首次用作当前帧时建）、
 *        VP9 的上下文块、段图块与每帧块、AV1 的解码器级块、每作业块、每个纹理号
 *        一块内部参考面与 CDF 副本；拆之前 CPU 等本解码器的最后一个作业；
 *      · 提交绑定（VideoCoreDecBindings）：给写表提交与两向等待用的取数结构；
 *      · 开始帧选作业槽（VideoCoreDecPickSlot）；
 *      · 表面号表按亮度地址清项（VideoCoreDecSurfaceClearLuma）：输出视图或解码
 *        目标销毁时调；旧格式另有两个专用入口：按 DXVA 表面号的原生缓冲
 *        （VideoCoreDecLegacyNativeFor）与按号清项（VideoCoreDecLegacyForget）；
 *      · 跨堆参考（VideoCoreDecVp9Query、VideoCoreDecVp9Import）：VP9 在非关键帧
 *        上改分辨率时参考帧带着另一个解码器堆，调用方从那个堆的 VP9 表取那一号的
 *        地址、宽高、行距、对齐高度与位深，记进本堆的表；
 *      · 结束帧（VideoCoreDecEndFrame）：H.264、HEVC、VP9 与 AV1 四种已上板格式的骨架
 *        （作业槽 → 缓冲集合 → 输出目标 → 编码尺寸 → colmv → 表面号表 → 32 位
 *        地址 → 码流与私有表的映射 → 组库输入 → 调库 → 3D → 视频的等待 → 提交 →
 *        视频 → 3D 的等待 → P010 转换 → 记栅栏值），以及 VDPU121 的六种旧格式与
 *        rkjpegd 的六个 JPEG 类格式各自的骨架（旧格式多一次原生布局的拷贝，JPEG
 *        直接写应用的输出表面、4:0:0 图在提交之前填色度）。
 *
 *    两个视频节点（主上下文按格式取）：一个解码器用两份上下文。主上下文
 *    （node_home）是本格式主单元的上下文（VideoCaps.h 的 CodecHomeUnit）：H.264、
 *    HEVC 与 VP9 在 VDPU381 上，VDPU121 的六种旧格式在 VDPU121 上；32 位映射、
 *    作业槽环、提交绑定与输出资源的栅栏值一律按它做（一台设备一份 GPU 地址空间，
 *    各视频单元的影子页表都从它的分页队列同步）。作业上下文（node_job）是该格式
 *    作业所在单元的上下文，作业提交在它上面：H.264、HEVC、VP9 与六种旧格式的作业
 *    就落在主单元上，作业上下文就是主上下文（旧格式的建立要求两者是同一份，AV1
 *    相反）；AV1 在 VDPU981 上，作业经 VideoCoreOps::chain_fence 接到主上下文的
 *    栅栏上。两份上下文的节点序由调用方按节点映射取（节点序随内核开关变化，单元号
 *    不变）。本层只传句柄，不解释它（D3D11 与 D3D9 一侧是 VideoNodeCtx）。
 *
 *    与 D3D 有关的三件事经 VideoCoreFrameSink 的回调交还调用方：取输出目标（D3D11
 *    取解码器输出视图的资源与层，D3D9 取 SetDecodeRenderTarget 设的资源与子资源
 *    号）、P010 的紧凑区转换与输出资源记栅栏值；设备丢失经 VideoCoreLostSink 上报。
 *
 *    并发：同一个解码器对象的调用由调用方串行（D3D11 运行时按设备串行，D3D9 在设备
 *    的 pipe 锁内）。
 *
 *    依赖：标准头、VideoDecoderState.h（表面号表、作业槽环、缓冲集合与提交绑定）
 *    与主仓库契约头 rk3588gpu_wddm.h（写表的字节）。本头只给 C++ 文件包含，放在
 *    <windows.h> 之后（VideoDecoderState.h 的 dxva.h 要它）。
 */
// 文档：VID-D11V-CORE
#pragma once

#include <stdint.h>
#include <stddef.h>

#include "VideoDecoderState.h"
#include "rk3588gpu_wddm.h"

/* ---- 设备丢失的上报口 ----
 * 本层没有 D3D 设备，发现设备丢失（视频栅栏读到饱和值、提交返回设备已移除的
 * NT 码、等待回 -ENODEV）时回调一次。reason 写是哪一路发现的（"vm-fence" /
 * "video-fence" / "submit" 等），nt 是提交返回的 NT 码（不是从提交返回里发现时为
 * 0）。同一路原因是否已经上报过由回调自己判。 */
struct VideoCoreLostSink
{
   void (*report)(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason);
   void *ctx;
};

/* 一帧收尾的结果：OK 已提交；FAILED 提交失败（原因已写，调用方上报错误）；
 * DEVICE_LOST 设备丢失（已回调上报，调用方不再上报）。 */
enum VideoSubmitOutcome {
   VIDEO_SUBMIT_OK,
   VIDEO_SUBMIT_FAILED,
   VIDEO_SUBMIT_DEVICE_LOST,
};

/* 同一原因每个对象只写第一次：mask 是该对象的限频位，bit 是原因的一位。 */
inline bool
VideoLogOnce(uint32_t *mask, uint32_t bit)
{
   if (*mask & bit)
      return false;
   *mask |= bit;
   return true;
}

/* ---- 接点表 ----
 *
 * 本层要用的 gallium 与 kmod 入口全在这张表里：块（分配与 32 位映射、放）、CPU 映射
 * 与解映射、读某个节点上下文的视频栅栏、CPU 等栅栏、3D → 视频与视频 → 3D 两向等待、
 * 写表提交、两个视频节点之间的接力、写一行日志与限频。表只有函数指针、void * 与
 * stdint 的类型：本层不认 gallium 的 pipe、kmod 与 D3D 设备，D3D12 的 C 前端可以
 * 原样填一张表传进来。
 *
 * ctx 是调用方自己的上下文，本层原样回传。D3D11 与 D3D9 放本设备的 3D 上下文
 * （pipe_context）：屏从它的 screen 取。表按解码器存（VideoCoreDecoder::ops 是一份
 * 值），调用方建解码器时从 VideoCoreDecodeOps() 取一份模板再把 ctx 填上。
 *
 * 句柄：node 是视频节点上下文的句柄，res 是分配对象的句柄，transfer 是 CPU 映射的
 * 句柄；本层都不解释。没建成的块 res 为空。 */
/* VDPU121 单元在 0xE08 VIDEO_STATE 里的七项作业计数快照（字段序与 kmod 的
 * pan_wddm_kmod_video_v121_counts 相同）。旧格式结束帧在同步等完栅栏后比对提交前后
 * 的快照，识别"落在前序失败作业触发的单元复位窗口内、被内核登记为不执行延迟完成"的
 * 提交并在复位完成后补提。 */
struct VideoCoreV121Counts
{
   uint32_t ok;
   uint32_t start;
   uint32_t fail;
   uint32_t timeout;
   uint32_t fault;
   uint32_t reject;
   uint32_t last;
};

struct VideoCoreOps
{
   void *ctx;

   /* 建一块 bytes 字节的分配并在 node 上映射 32 位地址。成功回 0，*out_res、
    * *out_alloc、*out_size、*out_va 都填好；失败回非 0，不留下分配（起点上是
    * VideoCoreAllocAndMap）。 */
   int (*block_alloc)(void *ctx, void *node, uint64_t bytes, void **out_res,
                      uint32_t *out_alloc, uint64_t *out_size, uint64_t *out_va);

   /* 放一块：先解映射再放分配，keep_va 为 1 时不释放 32 位地址（只清本层的记录）。
    * res 为空时什么都不做（起点上是 VideoCoreReleaseBuffer）。 */
   void (*block_release)(void *ctx, void *node, int keep_va, void **io_res,
                         uint64_t *io_va, uint64_t io_size);

   /* 把一块的 [0, bytes) 映射给 CPU。kind 取 VCORE_MAP_BUFFER 或 VCORE_MAP_TEXTURE
    * （起点上分别是 pipe 的 buffer_map 与 texture_map），usage 是 VCORE_MAP_* 的按位
    * 或，取值即位序与 gallium 的 PIPE_MAP_* 相同（见下），实现原样交给 pipe。
    * 成功回 CPU 指针并把映射句柄写 *out_transfer；失败回 NULL。 */
   void *(*map)(void *ctx, void *res, uint32_t kind, uint32_t usage, uint64_t bytes,
                void **out_transfer);

   /* 解一次 CPU 映射（kind 与映射时相同，起点上分别是 pipe_buffer_unmap 与
    * pipe_texture_unmap）。 */
   void (*unmap)(void *ctx, void *transfer, uint32_t kind);

   /* node 上视频栅栏的当前值（起点上是 pan_wddm_fence_read），饱和值表示设备丢失。 */
   uint64_t (*fence_read)(void *ctx, void *node);

   /* node 的提交绑定里与 kmod 有关的那几项填进 out：kmod_dev、hcontext、cmd_buf_va、
    * cmd_buf_bytes、video_fence、last_submitted。其余字段由本层填。out 与下面三项的
    * 绑定指针在本层是 d3d10umd_viddec::SubmitBindings（VideoDecoderState.h），表里一
    * 律按 void * 传：本层的指针类型不进接点表，D3D12 的 C 前端不必认识它。 */
   void (*node_bindings)(void *ctx, void *node, void *out);

   /* CPU 等 node 的栅栏到 point，不设上限（起点上是 VideoCoreCpuWait）。回 0 已到
    * 点，回 -ENODEV 设备丢失（已上报），其它非 0 失败（原因已写）。 */
   int (*cpu_wait)(void *ctx, void *node, uint64_t point,
                   const VideoCoreLostSink *lost, const char *where);

   /* 同上，等的是提交绑定里那份栅栏（起点上是 VideoCoreCpuWait(b->kmod_dev,
    * b->video_fence, …)）：提交之后的收尾与 VP9 的恢复用。 */
   int (*bindings_wait)(void *ctx, const void *b, uint64_t point,
                        const VideoCoreLostSink *lost, const char *where);

   /* 3D → 视频的等待（起点上是 VideoCoreSyncBeforeDecode），回 VideoSubmitOutcome
    * 的值。 */
   int (*sync_before)(void *ctx, void *b, const VideoCoreLostSink *lost);

   /* 视频 → 3D 的等待（起点上是 VideoCoreSyncAfterSubmit），回非 0 表示已排上等待。 */
   int (*sync_after)(void *ctx, void *b, uint64_t fence,
                     const VideoCoreLostSink *lost);

   /* 写表提交（起点上是 VideoCoreSubmitFrameTable），回 VideoSubmitOutcome 的值。 */
   int (*submit)(void *ctx, void *b, const RKG_VID_SUB_PRIV *table, uint32_t *log_mask,
                 uint32_t log_bit, uint32_t frame, uint32_t slot, const char *tag,
                 uint64_t *out_fence, const VideoCoreLostSink *lost);

   /* 两个视频节点之间的栅栏接力（起点上是 VideoCoreChainFence）：作业提交在
    * node_job 上，等它的栅栏到 wait_value，再在主上下文 node_home 的栅栏上信号到接
    * 在已提交最高值之后的值。两份上下文都要给：节点上下文的句柄、栅栏与已提交最高值
    * 都在各自那份里，拿错一份就是"在主上下文上等、又在主上下文上信号"。成功回接力的
    * 值，失败回 0 并把 *out_lost 置 1 表示设备丢失。 */
   uint64_t (*chain_fence)(void *ctx, void *node_home, void *node_job,
                           uint64_t wait_value, uint64_t *last_submitted,
                           uint32_t *log_mask, uint32_t log_bit, uint32_t frame,
                           const char *tag, int *out_lost);

   /* 写一行日志：line 是已格式化的文字（带结尾换行），格式串由本层按调用点给出。 */
   void (*log)(void *ctx, const char *line);

   /* 限频：counter 是调用点的计数器，回非 0 表示这一次写（起点上是
    * d3d10umd_log_slot）。 */
   int (*log_slot)(void *ctx, unsigned *counter);

   /* 可选（为空表示当前前端或测试不采样 VDPU121 计数）：读 b 所在设备的 0xE08
    * VDPU121 作业计数快照。成功回 0 并填 *out，不可用回非 0。 */
   int (*v121_counts)(void *ctx, const void *b, struct VideoCoreV121Counts *out);
};

/* CPU 映射的种类：起点上码流块与各格式块走缓冲映射，私有表与 VP9 的上下文块走纹理
 * 映射（两块在 gallium 里是两类对象，断言不同），差别照原样留给调用方。 */
enum {
   VCORE_MAP_BUFFER = 0,
   VCORE_MAP_TEXTURE = 1,
};

/* CPU 映射的用法：可读、可写、不等待也不换 BO（换了 BO，建块时登记的 32 位地址就
 * 失效）。位序与 gallium 的 PIPE_MAP_READ、PIPE_MAP_WRITE、PIPE_MAP_UNSYNCHRONIZED
 * 按下标相同（本层不包含 gallium 的头），实现把值原样交给 pipe 的
 * buffer_map/texture_map；位序一错，丢的就是 UNSYNCHRONIZED，而 1u<<2 在 gallium 里
 * 是 PIPE_MAP_DIRECTLY。 */
enum {
   VCORE_MAP_READ = 1u << 0,
   VCORE_MAP_WRITE = 1u << 1,
   VCORE_MAP_UNSYNCHRONIZED = 1u << 5,  /* 1u<<2 是 gallium 的 PIPE_MAP_DIRECTLY */
};

/* 解码器级的一块缓冲：分配对象的句柄、分配句柄、视频单元一侧的 32 位地址与映射时给
 * 的字节数（解映射用同一值）。res 为空表示这块没建。 */
struct VideoCoreBlock
{
   void     *res;
   uint32_t  alloc;
   uint64_t  va;
   uint64_t  size;
};

/* 日志行里的入口名与对象名。D3D11 一侧给 "CreateVideoDecoder"、
 * "DestroyVideoDecoder"、"EndFrame" 与 "video decoder"，D3D9 一侧给
 * "CreateDecodeDevice"、"DestroyDecodeDevice"、"DecodeEndFrame" 与
 * "decode device"：同一行两侧只差这两个名字。 */
struct VideoCoreDecNames
{
   const char *create;
   const char *destroy;
   const char *end;
   const char *object;
};

/* 各格式的块与跨帧状态（HEVC 的等 IRAP 帧，VP9 的三块、库状态与等关键帧，AV1 的
 * 布局、块、表面表、CDF 副本、等关键帧与在途作业）。结构在 vcore_decode_priv.h。 */
struct VideoCoreDecFormat;

/* 一个解码器。调用方清零后填"调用方填"的各项再调 VideoCoreDecBuild；其余各项由
 * 本层写。对象由调用方分配（D3D11 在解码器私有区里，D3D9 在解码设备对象里），
 * 本层只持有它指向的块与 fmt。 */
struct VideoCoreDecoder
{
   /* ---- 调用方填 ---- */
   struct VideoCoreOps        ops;       /* 接点表（见上），不可为空；ctx 填本设备的 3D 上下文 */
   void                      *node_home; /* 主上下文（按格式取单元，见 CodecHomeUnit）：
                                          * 映射、作业槽与输出栅栏 */
   void                      *node_job;  /* 作业上下文（格式所在单元）；H.264、HEVC、VP9
                                          * 与六种旧格式、六个 JPEG 类格式与 node_home
                                          * 相同（后两者的建立核对两者是同一份），AV1 是
                                          * VDPU981 的上下文 */
   uint32_t                   codec;     /* VideoCaps.h 的 Codec 值 */
   uint32_t                   width;     /* 建解码器时的样本宽高（块按它建） */
   uint32_t                   height;
   uint32_t                   output_dxgi; /* 建解码器时的输出格式（DXGI 值，AV1 定位深） */
   const struct VideoCoreDecNames *names;
   /* 设备丢失的上报口：开始帧选槽与拆解码器时的 CPU 等待发现设备丢失时经它报一次
    * （结束帧用 VideoCoreFrameSink 带的那一份，两者指同一台设备）。可以为空。 */
   VideoCoreLostSink          lost;

   /* ---- 本层写 ---- */
   int                        built;    /* 块已建成 */
   int                        keep_va;  /* 拆时没等到最后一个作业：放块时不释放地址 */
   struct VideoCoreBlock      rowbuf;
   struct {
      struct VideoCoreBlock   bitstream;
      struct VideoCoreBlock   priv;     /* VP9 与 AV1 没有私有表 */
   } slot[d3d10umd_viddec::JOB_SLOT_COUNT];
   uint64_t                   colmv_size; /* 每号 colmv 块的字节数（AV1 为 0） */
   struct VideoCoreBlock      colmv[d3d10umd_viddec::SURFACE_COUNT];
   /* 灰色错误参考面：H.264 与 HEVC 没有可用参考时的错误参考。亮度与色度在一块
    * 里，随解码器建、随解码器拆；位深与帧的位深不符时按帧的位深重建一次。建失败
    * 或没建成（luma 的 res 为空）时解码仍然进行，错误参考退回当前帧。gray_colmv 是它
    * 自己的 colmv 块（HEVC 的参考槽地址段要写错误参考的 colmv 地址）。 */
   struct VideoCoreBlock      gray_luma;
   struct VideoCoreBlock      gray_colmv;
   uint32_t                   gray_bit_depth; /* 灰面按它建：8 或 10；0 = 没建成 */
   uint32_t                   gray_stride;    /* 灰面两平面共用的行距（字节） */
   uint32_t                   gray_height;    /* 灰面的对齐高度（亮度行数） */
   d3d10umd_viddec::JobSlotRing  ring;
   d3d10umd_viddec::SurfaceTable h264_table; /* H.264 的表面号表（提交成功才写回） */
   /* H.264 的"等 IDR 帧"：作业槽与缓冲集合核对之后的任何失败置位，此后只收 IDR；
    * h264_rejected 是等待中拒掉的帧数（拒绝行写出）。 */
   d3d10umd_viddec::RecoveryWait h264_wait;
   uint32_t                   h264_rejected;
   struct VideoCoreDecFormat *fmt;
   uint32_t                   logged;   /* 结束帧各原因的限频位（每原因一位） */

   /* 调用方的登记链（D3D11 挂在 VideoDevice，D3D9 挂在节点）：输出视图或解码目标
    * 销毁时沿它清各解码器的表面号表。本层不读写。 */
   struct VideoCoreDecoder   *next;
};

/* 按 codec 建块与跨帧状态。成功回 0、built 置 1；失败写原因（入口名取
 * names->create）、逆序放掉已建的部分并回非 0。前提：ops 与 node_home 已填；AV1 另
 * 要 node_job 是与 node_home 不同的一份（VDPU981 的上下文），六种旧格式与六个
 * JPEG 类格式相反，另要 node_job 与 node_home 是同一份（作业就落在主上下文上）。 */
int
VideoCoreDecBuild(struct VideoCoreDecoder *core);

/* 解码器堆的块大小之和：D3D12 一侧的 DECODER_HEAP_SIZE 能力回答与建解码器堆用
 * （D3D11、D3D9 不调它，它们由 VideoCoreDecBuild 直接建块）。纯函数：不分配、不写
 * 日志、不碰接点表，各块的字节数取 VideoCoreDecBuild 用的同一组库函数，两处的块
 * 清单一致：
 *   - 行缓冲（H.264、HEVC、VP9）；
 *   - 四个作业槽的码流块，H.264 与 HEVC 另各一份私有表；
 *   - 每个表面号的 colmv 块（H.264、HEVC、VP9，每块按 4096 对齐，与帧期间按
 *     表面号建的 colmv 块同一粒度）；
 *   - VP9 的上下文块、段图块与每作业槽一块的每帧块；
 *   - HEVC Main10 与 VP9 Profile 2（输出是 P010 的两行）每个表面号一块紧凑参考面
 *     （D3D12 的 P010 纹理没有解码专用绑定标志，紧凑区不放纹理里）；
 *   - AV1 的解码器级块与每作业块，每个纹理号的内部参考面与一份 CDF 副本；
 *   - 旧格式（VDPU121 六行）：四个作业槽的码流块与 4,096 字节辅助块，VP8 的分段图
 *     与 MPEG-4 的直接模式缓冲解码器级各一块，按 DXVA 表面号的原生缓冲（不按
 *     max_dpb，按 128 个号取上界：参考由 DXVA 表面号表达，块随用到的号懒建，首次
 *     作当前帧时建）。
 * 每表面号（AV1 为每纹理号）的块数取 max_dpb（堆描述的
 * MaxDecodePictureBufferCount；Tier 1 参考在纹理数组里，表面号直接是数组层号，
 * 层数不超过这个值），并按 DXVA 表面号的空间（7 位，SURFACE_COUNT）取上限。
 * codec、宽高、output_dxgi 与 VideoCoreDecoder 的同名入参同一口径；尺寸或格式
 * 被库的布局函数拒绝时回非 0（不写 *out_bytes），output_dxgi 不是 AV1 收的两种
 * 格式时同样拒绝。成功回 0 并写 *out_bytes。 */
int
VideoCoreDecHeapBytes(uint32_t codec, uint32_t width, uint32_t height,
                      uint32_t output_dxgi, uint32_t max_dpb, uint64_t *out_bytes);

/* 拆：CPU 等本解码器作业槽环里最后一个作业（AV1 另等作业上下文上的在途作业），等待
 * 失败且不是设备丢失时不释放块的 32 位地址；再放掉全部块、CDF 副本与 fmt。没建
 * 成（built 为 0）时只放已建的部分。 */
void
VideoCoreDecDestroy(struct VideoCoreDecoder *core);

/* 提交绑定：主上下文的句柄、命令缓冲、栅栏与本解码器的块、作业槽环。没建成时
 * 回 false、*out 清零。out->state 留空，由调用方填。 */
bool
VideoCoreDecBindings(struct VideoCoreDecoder *core,
                     d3d10umd_viddec::SubmitBindings *out);

/* 开始帧选作业槽：先按主上下文栅栏的当前值回收已完成的槽；四槽都忙时 CPU 等最早
 * 完成的那一槽（写码流之前必须保证那一槽的上一帧已经读完，VideoCoreOps::cpu_wait）。
 * 成功回 0、*out_slot 是本帧的槽。栅栏读到饱和值或等待回 -ENODEV 时回 -ENODEV：
 * 设备丢失已经 core->lost 上报，调用方按设备已移除返回；其它失败回等待的返回值，
 * *out_wait_fence 是等的值，调用方写原因。 */
int
VideoCoreDecPickSlot(struct VideoCoreDecoder *core, uint32_t *out_slot,
                     uint64_t *out_wait_fence);

/* 本解码器的三张表面号表（H.264、HEVC、VP9）里亮度地址等于 luma 的项清掉，每清
 * 一项写一行（全进程限频），where 写清项的原因。输出视图或解码目标销毁之后这一号
 * 可能被复用成别的资源，留着已解映射的地址会让后续帧拿它当参考。表只在同一调用
 * 线程的帧入口里更新，在途作业已在 CPU 侧组好写表，这里没有并发写入。
 * 旧格式的表面号表存的是按表面号的原生块地址，不是应用表面的亮度地址，按 luma
 * 清不到对应的项：本入口对旧格式解码器不改表，销毁输出视图或解码目标时改调
 * VideoCoreDecLegacyForget 按号清。 */
void
VideoCoreDecSurfaceClearLuma(struct VideoCoreDecoder *core, uint64_t luma,
                             const char *where);

/* 旧格式（VDPU121 六行）专用的两个入口；其它格式调用是空操作或拒绝。 */

/* 按 DXVA 表面号的原生缓冲：第一次作当前帧时建（结束帧调），大小取建解码器时的
 * 布局（FrameSize），随解码器释放。块的 32 位地址同时记进表面号表的这一项：库
 * 按表项的 Luma 核对当前帧与参考的原生缓冲，提交之前就要写好（照 AV1 的
 * av1_surface_for 写三个地址）；表项被 VideoCoreDecLegacyForget 清过时重记。首次
 * 写表项把 MPEG-4 的 VopType 一并清 0，本帧成功之后由结束帧再记。回 0 成功；解码
 * 器没建成、不是旧格式、号越界或建块失败回非 0（原因已写）。 */
int
VideoCoreDecLegacyNativeFor(struct VideoCoreDecoder *core, uint32_t index);

/* 旧格式的表面号表按号清项：应用销毁这一号的输出视图（D3D11）或解码目标（D3D9）
 * 时调（接线在两侧的销毁处）。表项整项清 0（Luma 与 MPEG-4 的 VopType），原生块
 * 保留：它的内容只被本解码器的表面表引用，同一号复用作当前帧时整块重写。回 1 表
 * 示清掉了一项，0 表示没有要清的（不是旧格式解码器、号越界或这一号本来没有表项）。 */
int
VideoCoreDecLegacyForget(struct VideoCoreDecoder *core, uint32_t index);

/* 解码单元在输出层的目标：亮度与色度的 32 位地址、行距、对齐高度。compact 为 1
 * 表示目标是 P010 解码纹理的紧凑区，提交之后要转换。当前帧与参考帧的地址、行距与
 * 对齐高度都按它取。dxgi 是输出资源的格式（AV1 的位深核对与后处理器布局用）。 */
struct VideoCoreTarget
{
   uint32_t luma;
   uint32_t chroma;
   uint32_t stride;
   uint32_t alignedHeight;
   int      compact;
   uint32_t dxgi;
};

/* 旧格式的拷贝源：按 DXVA 表面号的原生块与它的隐含布局（行距 = 宏块宽 × 16、
 * 色度紧接亮度，vcodec_vdpu121.h 的 VCODEC_VDPU121_LAYOUT）。res 是源块的资源
 * （PIPE_BUFFER、R8_UINT；调用方在 3D 上下文按 [0, size) 建 texel buffer 视图），
 * width 与 height 是本帧的像素宽高；布局的 Pitch、ChromaOffset 可能比像素宽高取
 * 整后更大，宏块取整多出的部分不拷。拷贝的目标（本帧的输出表面）由实现自己取。 */
struct VideoCoreNativeSrc
{
   void     *res;          /* 源原生块的资源 */
   uint32_t  size;         /* 布局的 FrameSize（源块的字节数） */
   uint32_t  pitch;        /* 布局的 Pitch（亮度一行的字节数） */
   uint32_t  chromaOffset; /* 色度平面在块里的字节偏移（布局的 ChromaOffset） */
   uint32_t  width;        /* 本帧的像素宽 */
   uint32_t  height;       /* 本帧的像素高 */
};

/* 结束帧交还调用方的三件事与设备丢失的上报口。 */
struct VideoCoreFrameSink
{
   void *ctx;
   /* 取本帧的输出目标。direct 为 1 时取纹理自己的两个平面（AV1 的后处理器直接写
    * NV12 或 P010），为 0 时 P010 解码纹理取紧凑区。回 0 成功；非 0 时调用方已写
    * 原因（log_mask/log_bit 限频，tag 是日志末尾的格式标记，H.264 为空串）。 */
   int  (*target)(void *ctx, int direct, uint32_t *log_mask, uint32_t log_bit,
                  const char *tag, struct VideoCoreTarget *out);
   /* 视频 → 3D 的等待已排上（或 CPU 已等到本帧完成）之后，把这一层的紧凑区转成
    * P010（src_bits 是交给库的位深）。回 0 成功；非 0 已写原因，本层把这一帧报
    * 失败（应用表面保持旧内容），但紧凑区（参考读它）是对的，表面号表仍然写回。 */
   int  (*convert)(void *ctx, uint32_t src_bits);
   /* 4:0:0 的图（rkjpegd 的灰度图与 H.264 的单色码流）：在 3D 上下文把本帧输出的
    * NV12 色度平面填成 (0x80, 0x80)（硬件只写亮度）。本层在 3D → 视频的等待之前
    * 调用它，填充因而排在视频作业之前；回 0 成功，非 0 已写原因，本层把这一帧报失败
    * （stage "chroma-fill"）且不提交。JPEG 类格式的每一帧都要这一项（是不是灰度图要
    * 调库之后才知道），H.264 只在单色帧上要（4:2:0 的帧不调用），其余格式不调用。
    * 缺这一项时该帧拒绝并写原因，不置等恢复点。 */
   int  (*chroma_fill)(void *ctx);
   /* 输出资源记本帧的视频栅栏值（0 = 已经完成，不用等）。 */
   void (*record)(void *ctx, uint64_t fence);
   /* 旧格式的两个回调（其余格式不调用，可以不填；为空时旧格式的帧拒绝，
    * 原因已写）。native_copy 在 3D 上下文把源原生块的布局拷进本帧的输出表面
    * （亮度 R8 与色度 R8G8 两次绘制，src 是源块与布局）：回 0 成功；非 0 已写原因，
    * 本层把这一帧报失败，但原生块是对的，表面号表仍然写回。block_copy 在 3D 上下
    * 文把源块的前 bytes 字节拷到目标块（MPEG-4 的 N-VOP：前向参考的原生块拷到当前
    * 号的原生块，缓冲到缓冲的 resource_copy_region）：回 0 成功，非 0 已写原因。
    * 两次拷贝都排在 3D 上下文上，执行次序与调用次序相同。 */
   int  (*native_copy)(void *ctx, const struct VideoCoreNativeSrc *src);
   int  (*block_copy)(void *ctx, const struct VideoCoreBlock *dst,
                      const struct VideoCoreBlock *src, uint64_t bytes);
   VideoCoreLostSink lost;
};

/* 一帧结束帧的输入。pic、qm、huff 与 slices 指调用方本帧收下的副本，按解码器的
 * 格式解释（qm 在本帧没交量化矩阵时为空；huff 在本帧没交霍夫曼表时为空，只有
 * JPEG 类格式有它）；H.264 的片表就地改排，所以 slices 可写。buffers 是本帧各类
 * 缓冲的份数与最近一次的大小，stream_bytes 是搬进本帧作业槽码流块的字节数，
 * slice_cap 是本帧片数上限（JPEG 类格式没有片控制，取 0）。结束帧各原因的限频位
 * 记在解码器对象的 logged 里（每原因一位）。 */
struct VideoCoreFrameIn
{
   uint32_t                      slot;
   uint32_t                      frame;
   uint32_t                      stream_bytes;
   uint32_t                      slice_cap;
   uint32_t                      tileSizeBytes;
   const void                   *pic;
   const void                   *qm;
   const void                   *huff;
   void                         *slices;
   d3d10umd_viddec::FrameBuffers buffers;
};

/* 一帧的结果。REJECTED：入参或本帧内容不收（原因已写；D3D11 的结束帧入口没有可
 * 交回运行时的错误，跳过这一帧，D3D9 回 E_FAIL）；FAILED：等待、提交、取回或
 * 提交之后的收尾失败（原因已写，stage 是哪一步；"P010" 与 "video->3D" 两步时这一
 * 帧已经提交、参考有效）；OUT_OF_MEMORY；DEVICE_LOST：设备丢失（已经 lost 回调
 * 上报）。fence 是相关的栅栏值（写日志用）。 */
enum VideoCoreDecResult {
   VIDEO_DEC_OK,
   VIDEO_DEC_REJECTED,
   VIDEO_DEC_FAILED,
   VIDEO_DEC_OUT_OF_MEMORY,
   VIDEO_DEC_DEVICE_LOST,
};

struct VideoCoreDecOutcome
{
   enum VideoCoreDecResult result;
   const char             *stage;
   uint64_t                fence;
   /* 以下三项只有 H.264 的帧填，其余格式为 0；带错的帧仍然提交，这几项只供调用方
    * 回答这一帧的解码状态。
    * slice_errors：提交前片头核对查出的错误（VCODEC_H264_SLICE_ERR_* 的组合）；
    * slice_severe：其中有较重的一类（不全在 VCODEC_H264_SLICE_ERR_MINOR 之内）；
    * missing_mbs：已知没有片数据的宏块数。 */
   uint32_t                slice_errors;
   uint32_t                slice_severe;
   uint32_t                missing_mbs;
};

/* 一帧的结束帧：按 codec 分到各格式。失败时表面号表保持提交前的样子（失败帧
 * 不被后续帧当参考）；HEVC、VP9 与 AV1 的失败按各自的恢复规则置"等 IRAP 帧" /
 * "等关键帧"，旧格式置"等关键帧"，H.264 置"等 IDR 帧"；JPEG 类格式没有跨帧状态，
 * 失败不置等待。前提：built 为 1，in->slot 是开始帧选的槽。 */
struct VideoCoreDecOutcome
VideoCoreDecEndFrame(struct VideoCoreDecoder *core, const struct VideoCoreFrameIn *in,
                     const struct VideoCoreFrameSink *sink);

/* 换本解码器绑定的两份上下文句柄（同一条设备上另一条视频队列的单元 1 与单元 2 的
 * 上下文），或解绑（home 与 job 都为空）。块与 32 位地址不动：一台设备一份 GPU
 * 地址空间，各视频单元的影子页表都从主上下文的分页队列同步，换队列不影响已登记的
 * 地址。
 *
 * 换句柄之前按 VideoCoreDecDestroy 的同一口径 CPU 等旧上下文上的最后一个作业：
 * 作业槽环里忙槽的最大栅栏值（0 与饱和值不等），AV1 另等作业上下文上在途作业的
 * 栅栏（接力失败的帧只记在那里）。等待失败且不是设备丢失时回它的返回值、两个句柄
 * 都不换，调用方把这一帧或这次解绑报失败并写原因，地址不释放。设备丢失（-ENODEV，
 * 已经 lost 上报）时照旧换句柄并清环：视频单元不再运行，没有在途作业会访问这些
 * 块。
 *
 * 成功时清作业槽环（四槽置空闲）与 AV1 的在途记录（CDF 已随等待取回），再把
 * node_home 与 node_job 换成新的两份。没建成（built 为 0）时只换句柄并清环：
 * 没有块，也就没有在途作业。
 *
 * 回 0 成功；-ENODEV 设备丢失（已上报，句柄已换）；-EINVAL core 为空；其它非 0 是
 * 等待的返回值（句柄未换）。D3D11、D3D9 不调用本函数。 */
int
VideoCoreDecRebind(struct VideoCoreDecoder *core, void *home, void *job);

/* 把表面号 index 在表面号表里的亮度地址改成 luma。参考帧可以是应用另给的一张纹理
 * （同一号的资源、层与解码时不同），调用方在每帧执行之前按本帧的参考数组改记，
 * 库组表时按表里的地址取参考。只改 H.264、HEVC Main 与 VP9 Profile 0 这三种 8 位
 * 格式的表；该号没有记入（used 为假）或号越界时回 -EINVAL、表不变，不造项：结束帧
 * 照原规则把这一号当作没有参考。AV1 与 HEVC Main10、VP9 Profile 2 的参考读解码器
 * 堆里的内部面与紧凑面，旧格式的表项是原生块地址，这三种表里那一项不改，回 0。
 * core 为空、没建成、luma 为 0 或超过 32 位时回 -EINVAL。D3D11、D3D9 一侧不调用
 * 本函数，它们的表面号表在开始帧按输出视图记入。 */
int
VideoCoreDecSurfaceSetLuma(struct VideoCoreDecoder *core, uint32_t index,
                           uint64_t luma);

/* 另一个解码器堆里表面号 index 的参考（VP9 在非关键帧上改分辨率时的用法）：从那个
 * 堆的 VP9 表里取亮度地址、记入时的图像宽高、行距、对齐高度与位深。库按这些值算
 * 参考的地址、行距与参考缩放（参考宽高不同的帧不用上一帧的运动矢量，因此不带
 * colmv）。不是 VP9 的解码器、没建成、号越界或这一号没有记入时回 -EINVAL，出参不
 * 写。core 是参考帧所在的堆的解码器对象，由它的工作线程在持它的锁时调。 */
int
VideoCoreDecVp9Query(struct VideoCoreDecoder *core, uint32_t index,
                     uint64_t *out_luma, uint32_t *out_width,
                     uint32_t *out_height, uint32_t *out_stride,
                     uint32_t *out_height_aligned, uint32_t *out_bit_depth);

/* 把另一个堆里表面号 index 的参考记进本堆的 VP9 表（与 RecordCurrentSurface 记的
 * 同一组字段：亮度地址、宽高、行距、对齐高度与位深；colmv 为 0，项置"已记入"）。
 * 之后本帧的结束帧组库表时按这一项取参考的地址与缩放。不是 VP9 的解码器、没建成、
 * 号越界、luma 为 0 或超过 32 位、宽高或行距为 0、位深不是 8 或 10 时返回 -EINVAL，
 * 表不变。 */
int
VideoCoreDecVp9Import(struct VideoCoreDecoder *core, uint32_t index,
                      uint64_t luma, uint32_t width, uint32_t height,
                      uint32_t stride, uint32_t height_aligned,
                      uint32_t bit_depth);
