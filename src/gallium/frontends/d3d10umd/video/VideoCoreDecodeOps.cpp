/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreDecodeOps.cpp --
 *    D3D11 与 D3D9 共用的解码器公共层接点表（vcore_decode.h 的 VideoCoreOps）：
 *    公共层要用的 gallium 与 kmod 入口各一份实现。每一项就是公共层抽出之前的那一处
 *    调用，参数原样传过去；两侧的差别只有传给回调的上下文（本设备的 3D 上下文），
 *    屏从它的 screen 取。
 *
 *    同一份实现两侧共用：D3D11 在 CreateVideoDecoder 时、D3D9 在建设备时把
 *    VideoCoreDecodeOps() 与设备自己的 3D 上下文填进 VideoCoreDecoder 的 ops 与
 *    ops->ctx。
 *
 *    软件档（没有寄存器库与视频设备）里公共层的实体不编进来：本文件的那一支给
 *    建块、拆、提交绑定、选槽、清表面号表与结束帧各留一个"不支持"的桩，让两侧的
 *    调用点在两档下都编得过、链接得上，行为与公共层抽出之前相同。
 * 文档：VID-D11V-CORE
 */
#include "Debug.h"

#include "VideoCore.h"

#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "util/u_inlines.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

using d3d10umd_viddec::SubmitBindings;

/* 映射用法的位序与 gallium 的 PIPE_MAP_* 相同：公共层不包含 gallium 的头，取值按位
 * 序对齐，下表三个值由 ops_map 原样交给 pipe。位序一变，传输给 gallium 的就是别的
 * 意思（1u<<2 是 DIRECTLY，UNSYNCHRONIZED 会丢），故在这里同时看得到两边的地方锁住。 */
static_assert((uint32_t)VCORE_MAP_READ == (uint32_t)PIPE_MAP_READ,
              "VCORE_MAP_READ is gallium's PIPE_MAP_READ bit");
static_assert((uint32_t)VCORE_MAP_WRITE == (uint32_t)PIPE_MAP_WRITE,
              "VCORE_MAP_WRITE is gallium's PIPE_MAP_WRITE bit");
static_assert((uint32_t)VCORE_MAP_UNSYNCHRONIZED == (uint32_t)PIPE_MAP_UNSYNCHRONIZED,
              "VCORE_MAP_UNSYNCHRONIZED is gallium's PIPE_MAP_UNSYNCHRONIZED bit");

/* 接点表与它的实现只在有视频编解码的档里编：表里逐项引用视频核心（VideoCore.cpp
 * 的映射、接力、等待与提交）、kmod 的视频一层与栅栏原语，软件档一个都没有。静态
 * 表即使不被调用也会被链接器看到，所以整张表进宏，那一档由本文件末尾给一张空
 * 表——建、拆与结束帧在同一支里已是"不支持"的桩，没有一项会被调到。 */
#ifdef D3D10UMD_HAVE_VCODEC

/* 回调的上下文是本设备的 3D 上下文；节点句柄是视频节点的上下文。 */
static struct pipe_context *
ops_pipe(void *ctx)
{
   return (struct pipe_context *)ctx;
}

static struct VideoNodeCtx *
ops_node(void *node)
{
   return (struct VideoNodeCtx *)node;
}

/* 建一块并在主上下文的分页队列上映射 32 位地址（VideoCoreAllocAndMap）。 */
static int
ops_block_alloc(void *ctx, void *node, uint64_t bytes, void **out_res,
                uint32_t *out_alloc, uint64_t *out_size, uint64_t *out_va)
{
   struct pipe_context *pipe = ops_pipe(ctx);
   struct VideoNodeCtx *n = ops_node(node);
   struct pipe_resource *res = NULL;

   const int r = VideoCoreAllocAndMap(pipe->screen, n->dev, &n->cmdbuf, bytes, &res,
                                      out_alloc, out_size, out_va);
   *out_res = res;
   return r;
}

/* 放一块：先解映射（keep_va 为 1 时不释放地址），再放分配（VideoCoreReleaseBuffer）。 */
static void
ops_block_release(void *ctx, void *node, int keep_va, void **io_res, uint64_t *io_va,
                  uint64_t io_size)
{
   (void)ctx;
   struct VideoNodeCtx *n = ops_node(node);
   struct pipe_resource *res = (struct pipe_resource *)*io_res;

   VideoCoreReleaseBuffer(n ? n->dev : NULL, n ? &n->cmdbuf : NULL, keep_va, &res,
                          io_va, io_size);
   *io_res = res;
}

/* CPU 映射一块的 [0, bytes)：缓冲走 buffer_map，纹理走 texture_map（两块在 gallium
 * 里是两类对象，解映射的入口也不同）。 */
static void *
ops_map(void *ctx, void *res, uint32_t kind, uint32_t usage, uint64_t bytes,
        void **out_transfer)
{
   struct pipe_context *pipe = ops_pipe(ctx);
   struct pipe_resource *r = (struct pipe_resource *)res;
   struct pipe_transfer *transfer = NULL;
   struct pipe_box box;
   void *map;

   box.x = 0;
   box.y = 0;
   box.z = 0;
   box.width = (int)bytes;
   box.height = 1;
   box.depth = 1;
   if (kind == VCORE_MAP_TEXTURE)
      map = pipe->texture_map(pipe, r, 0, usage, &box, &transfer);
   else
      map = pipe->buffer_map(pipe, r, 0, usage, &box, &transfer);
   *out_transfer = transfer;
   return map;
}

/* 解一次 CPU 映射（入口与映射时的那类对象对应）。 */
static void
ops_unmap(void *ctx, void *transfer, uint32_t kind)
{
   struct pipe_context *pipe = ops_pipe(ctx);
   struct pipe_transfer *t = (struct pipe_transfer *)transfer;

   if (kind == VCORE_MAP_TEXTURE)
      pipe_texture_unmap(pipe, t);
   else
      pipe_buffer_unmap(pipe, t);
}

/* 节点上下文上视频栅栏的当前值。 */
static uint64_t
ops_fence_read(void *ctx, void *node)
{
   (void)ctx;
   return pan_wddm_fence_read(&ops_node(node)->fence);
}

/* 节点上下文的提交绑定里与 kmod 有关的那几项（VideoCoreDecBindings 直接读
 * 的五个字段）。 */
static void
ops_node_bindings(void *ctx, void *node, void *out_ptr)
{
   (void)ctx;
   struct VideoNodeCtx *n = ops_node(node);
   SubmitBindings *out = (SubmitBindings *)out_ptr;

   out->kmod_dev = n->dev;
   out->hcontext = n->hcontext;
   out->cmd_buf_va = n->cmdbuf.gpu_va;
   out->cmd_buf_bytes = n->cmdbuf.size;
   out->video_fence = &n->fence;
   out->last_submitted = &n->fence_value;
}

/* CPU 等节点上下文上那份栅栏。 */
static int
ops_cpu_wait(void *ctx, void *node, uint64_t point, const VideoCoreLostSink *lost,
             const char *where)
{
   (void)ctx;
   struct VideoNodeCtx *n = ops_node(node);
   return VideoCoreCpuWait(n->dev, &n->fence, point, lost, where);
}

/* CPU 等提交绑定里那份栅栏。 */
static int
ops_bindings_wait(void *ctx, const void *b_ptr, uint64_t point,
                  const VideoCoreLostSink *lost, const char *where)
{
   (void)ctx;
   const SubmitBindings *b = (const SubmitBindings *)b_ptr;
   return VideoCoreCpuWait(b->kmod_dev, b->video_fence, point, lost, where);
}

/* 3D → 视频的等待。 */
static int
ops_sync_before(void *ctx, void *b_ptr, const VideoCoreLostSink *lost)
{
   SubmitBindings *b = (SubmitBindings *)b_ptr;
   return (int)VideoCoreSyncBeforeDecode(ops_pipe(ctx), b, lost);
}

/* 视频 → 3D 的等待。 */
static int
ops_sync_after(void *ctx, void *b_ptr, uint64_t fence, const VideoCoreLostSink *lost)
{
   SubmitBindings *b = (SubmitBindings *)b_ptr;
   return VideoCoreSyncAfterSubmit(ops_pipe(ctx), b, fence, lost) ? 1 : 0;
}

/* 写表提交。 */
static int
ops_submit(void *ctx, void *b_ptr, const RKG_VID_SUB_PRIV *table, uint32_t *log_mask,
           uint32_t log_bit, uint32_t frame, uint32_t slot, const char *tag,
           uint64_t *out_fence, const VideoCoreLostSink *lost)
{
   (void)ctx;
   SubmitBindings *b = (SubmitBindings *)b_ptr;
   return (int)VideoCoreSubmitFrameTable(b, table, log_mask, log_bit, frame, slot, tag,
                                        out_fence, lost);
}

/* 两个视频节点之间的栅栏接力：在作业上下文的栅栏上等 wait_value，在主上下文的栅栏
 * 上信号（起点上的 VideoCoreChainFence 参数就是主上下文的 hcontext、两节点的栅栏与
 * 主上下文已提交的最高值）。两个节点是同一台设备上的两份上下文，dev 相同。 */
static uint64_t
ops_chain_fence(void *ctx, void *node_home, void *node_job, uint64_t wait_value,
                uint64_t *last_submitted, uint32_t *log_mask, uint32_t log_bit,
                uint32_t frame, const char *tag, int *out_lost)
{
   (void)ctx;
   struct VideoNodeCtx *nj = ops_node(node_job);
   struct VideoNodeCtx *nh = ops_node(node_home);

   return VideoCoreChainFence(nj->dev, nh->hcontext, &nj->fence, wait_value, &nh->fence,
                              last_submitted, log_mask, log_bit, frame, tag, out_lost);
}

/* 写一行日志：公共层给的文字已格式化（带结尾换行），原样写出去。 */
static void
ops_log(void *ctx, const char *line)
{
   (void)ctx;
   DebugPrintf("%s", line);
}

/* 限频：公共层给调用点的计数器，接 d3d10umd_log_slot 的采样口径。 */
static int
ops_log_slot(void *ctx, unsigned *counter)
{
   (void)ctx;
   return d3d10umd_log_slot(counter);
}

static_assert(sizeof(struct VideoCoreV121Counts) == sizeof(struct pan_wddm_kmod_video_v121_counts) &&
                 offsetof(struct VideoCoreV121Counts, ok) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, ok) &&
                 offsetof(struct VideoCoreV121Counts, start) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, start) &&
                 offsetof(struct VideoCoreV121Counts, fail) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, fail) &&
                 offsetof(struct VideoCoreV121Counts, timeout) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, timeout) &&
                 offsetof(struct VideoCoreV121Counts, fault) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, fault) &&
                 offsetof(struct VideoCoreV121Counts, reject) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, reject) &&
                 offsetof(struct VideoCoreV121Counts, last) ==
                    offsetof(struct pan_wddm_kmod_video_v121_counts, last),
              "VideoCoreV121Counts mirrors pan_wddm_kmod_video_v121_counts");

/* 读一次本设备 0xE08 VIDEO_STATE 的 VDPU121 作业计数快照。 */
static int
ops_v121_counts(void *ctx, const void *b_ptr, struct VideoCoreV121Counts *out)
{
   (void)ctx;
   const SubmitBindings *b = (const SubmitBindings *)b_ptr;
   if (!b || !out)
      return -EINVAL;
   return pan_wddm_kmod_video_v121_counts_read(b->kmod_dev,
                                               (struct pan_wddm_kmod_video_v121_counts *)out);
}

/* 接点表。表与设备无关，一张常量表两侧共用；ctx 由调用方在每次填解码器时给。 */
static const struct VideoCoreOps k_decode_ops = {
   /* ctx */ NULL,
   /* block_alloc */ ops_block_alloc,
   /* block_release */ ops_block_release,
   /* map */ ops_map,
   /* unmap */ ops_unmap,
   /* fence_read */ ops_fence_read,
   /* node_bindings */ ops_node_bindings,
   /* cpu_wait */ ops_cpu_wait,
   /* bindings_wait */ ops_bindings_wait,
   /* sync_before */ ops_sync_before,
   /* sync_after */ ops_sync_after,
   /* submit */ ops_submit,
   /* chain_fence */ ops_chain_fence,
   /* log */ ops_log,
   /* log_slot */ ops_log_slot,
   /* v121_counts */ ops_v121_counts,
};

const struct VideoCoreOps *
VideoCoreDecodeOps(void)
{
   return &k_decode_ops;
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 软件档：没有寄存器库与视频设备，解码器的块建不起来。桩的日志行与公共层抽出之前
 * 相同，调用方照旧按失败返回。 */

int
VideoCoreDecBuild(struct VideoCoreDecoder *core)
{
   (void)core;
   DebugPrintf("video: decoder build refused (object=video decoder field=vcodec "
               "value=absent; built without register library)\n");
   return -1;
}

void
VideoCoreDecDestroy(struct VideoCoreDecoder *core)
{
   (void)core;
}

bool
VideoCoreDecBindings(struct VideoCoreDecoder *core,
                     d3d10umd_viddec::SubmitBindings *out)
{
   (void)core;
   if (out)
      memset(out, 0, sizeof *out);
   return false;
}

int
VideoCoreDecPickSlot(struct VideoCoreDecoder *core, uint32_t *out_slot,
                     uint64_t *out_wait_fence)
{
   (void)core;
   *out_slot = 0;
   *out_wait_fence = 0;
   return -ENOSYS;
}

void
VideoCoreDecSurfaceClearLuma(struct VideoCoreDecoder *core, uint64_t luma,
                             const char *where)
{
   (void)core;
   (void)luma;
   (void)where;
}

/* 旧格式的按号清项：软件档里解码器建不起来，不会有旧格式解码器登记，清项不发生。 */
int
VideoCoreDecLegacyForget(struct VideoCoreDecoder *core, uint32_t index)
{
   (void)core;
   (void)index;
   return 0;
}

VideoCoreDecOutcome
VideoCoreDecEndFrame(struct VideoCoreDecoder *core, const VideoCoreFrameIn *in,
                     const VideoCoreFrameSink *sink)
{
   (void)core;
   (void)in;
   (void)sink;
   VideoCoreDecOutcome o;
   o.result = VIDEO_DEC_REJECTED;
   o.stage = "EndFrame";
   o.fence = 0u;
   o.slice_errors = 0u;
   o.slice_severe = 0u;
   o.missing_mbs = 0u;
   return o;
}

/* 接点表在本档是空表：两侧照旧把它填进 VideoCoreDecoder::ops（D3D9 一侧的拆除
 * 路径无条件取表），而这一档的解码器建不起来（上面 VideoCoreDecBuild 回 -1），
 * 一项都调不到。 */
const struct VideoCoreOps *
VideoCoreDecodeOps(void)
{
   static const struct VideoCoreOps ops = { NULL };
   return &ops;
}

#endif /* D3D10UMD_HAVE_VCODEC */
