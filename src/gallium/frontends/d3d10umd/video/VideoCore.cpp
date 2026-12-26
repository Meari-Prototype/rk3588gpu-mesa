/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCore.cpp --
 *    D3D11 与 D3D9 共用的视频公共层的实现：与 D3D 无关的解码、提交与视频处理绘制
 *    三侧。接口与入参的口径见 VideoCore.h。
 *
 *    内容是六块：
 *      · 视频节点上下文、分配与 32 位映射、写表提交、两个视频节点之间的接力与 CPU
 *        等栅栏：实现在 kmod 的 C 层（src/panfrost/lib/kmod/pan_wddm_kmod_video_core.c），
 *        本文件的同名函数只把写一行、限频与设备丢失接成回调（见下面的
 *        video_core_log）；作业槽的记账留在本文件的 VideoCoreSubmitFrameTable；
 *      · 分配与放：建 panfrost BO、取 KMT 分配句柄、解映射再放 BO；
 *      · 两向等待：3D → 视频与视频 → 3D 的栅栏等待；
 *      · 视频状态的解析：一次 VIDEO_STATE 出参换成 VideoCaps.h 门槛判定要的读数；
 *      · 视频处理与 10 位转换绘制前后的 pipe 状态保存与还原（视频处理的绘制层
 *        在 VideoCoreVp.cpp）；
 *      · 10 位输出的转换：片元着色器、两次绘制（亮度、色度）与状态对象的建与拆。
 *        旧格式（VDPU121）原生布局的拷贝同构一份（texel buffer 视图、R8 与 R8G8
 *        目标、自己的状态对象与计数）。
 *
 *    设备丢失不在公共层上报：它不认 D3D 设备，发现时经 VideoCoreLostSink 回调，
 *    由调用方置粘滞位并经自己的通道（D3D11 是 pfnSetErrorCb）上报。日志行与抽出
 *    之前逐字相同。
 * 文档：VID-D11V-CORE
 */

/* 顺序照 VideoSubmit.cpp：先有 <windows.h>（dxva.h 的基本类型）与日志，再是
 * VideoCore.h（经 VideoCaps.h 用到 dxva.h）与提交绑定的纯逻辑。 */
#include "Debug.h"

#include "VideoCore.h"
#include "VideoDecoderState.h"
#include "VideoB10State.h"
#include "VideoNativeState.h"

#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
#include "util/u_draw.h"
#include "util/u_inlines.h"
#include "util/u_sampler.h"
#include "util/u_simple_shaders.h"
#include "util/u_upload_mgr.h"

#include "gallium/drivers/panfrost/pan_wddm_sync.h"

/* 10 位转换的片元着色器按 C 写（单测按 C 编），NIR 的构造函数在 VideoB10Nir.h。
 * 这两个头按 C 写，在 clang-cl 下各有一条既有诊断（C99 的字段指派、指派次序与
 * nir_builder.h 的缩进），只屏蔽本次包含。 */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-designator"
#pragma clang diagnostic ignored "-Wreorder-init-list"
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#endif
#include "nir/pipe_nir.h"
#include "VideoB10Nir.h"
#include "VideoNativeNir.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

/* kmod 与 panfrost 视频入口的原型在 VideoKmod.h（经 VideoCore.h 取到）。 */

/* ---- kmod 一层：日志与设备丢失的回调 ----
 * 建拆节点上下文、32 位映射、节点间的接力、写表提交与 CPU 等栅栏实现在 kmod 的
 * C 层（pan_wddm_kmod_video_core.c），它不认 D3D 的日志模块与 D3D 设备：写一行接
 * DebugPrintf，详细行接 DebugPrintfV，限频接 d3d10umd_log_slot，设备丢失接
 * VideoCoreLostSink。格式串在 C
 * 层按抽出的原样给出，这里原样写出去。
 *
 * 整块随 D3D10UMD_HAVE_VCODEC，CPU 等栅栏（VideoCoreCpuWait）也在其中：kmod 的
 * 这两份源文件（pan_wddm_kmod_video_core.c、pan_wddm_fence.c）只随 panfrost 档
 * 编入，软件档里连这张回调表都是死数据。那一档的 CPU 等栅栏由本文件末尾的 #else
 * 一支给出（没有视频单元，没有要等的作业）。 */

#ifdef D3D10UMD_HAVE_VCODEC

static void
VideoCoreLogLine(void *ctx, const char *text)
{
   (void)ctx;
   DebugPrintf("%s", text);
}

static int
VideoCoreLogSlot(void *ctx, unsigned *counter)
{
   (void)ctx;
   return d3d10umd_log_slot(counter);
}

/* 设备丢失：lost_ctx 是调用方给的上报口（可为 NULL，此时 C 层不会调到本函数）。 */
static void
VideoCoreLogLost(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   const VideoCoreLostSink *lost = (const VideoCoreLostSink *)ctx;

   if (lost && lost->report)
      lost->report(lost->ctx, fence_value, nt, reason);
}

/* 详细行：只在详细开关打开时写（DebugPrintfV 自己判）。C 层在 CPU 等栅栏进入阻塞
 * 之前写一行，进程停在等待里时日志末尾就是停住的等待点。 */
static void
VideoCoreLogVerbose(void *ctx, const char *text)
{
   (void)ctx;
   DebugPrintfV("%s", text);
}

static const struct pan_wddm_kmod_video_core_log video_core_log = {
   VideoCoreLogLine, VideoCoreLogSlot, VideoCoreLogLost, NULL, NULL,
   VideoCoreLogVerbose,
};

/* 带本次调用的设备丢失上报口的一份：lost 为 NULL 或没有回调时清掉 lost（C 层按
 * "没有上报口"处理，与 lost_report 同一口径）。 */
static struct pan_wddm_kmod_video_core_log
VideoCoreLogFor(const VideoCoreLostSink *lost)
{
   struct pan_wddm_kmod_video_core_log log = video_core_log;

   log.lost_ctx = (void *)lost;
   if (!lost || !lost->report)
      log.lost = NULL;
   return log;
}

#include "util/u_inlines.h"
#include "gallium/drivers/panfrost/pan_wddm_sync.h"

using namespace d3d10umd_viddec;

/* ---- 视频节点的上下文 ---- */

int
VideoNodeCtxCreate(struct pan_kmod_dev *dev, uint32_t node_ordinal, uint32_t unit,
                   struct VideoNodeCtx *ctx)
{
   return pan_wddm_kmod_video_core_ctx_create(dev, node_ordinal, unit,
                                              (struct pan_wddm_kmod_video_core_ctx *)ctx,
                                              &video_core_log);
}

void
VideoNodeCtxDestroy(struct VideoNodeCtx *ctx)
{
   pan_wddm_kmod_video_core_ctx_destroy((struct pan_wddm_kmod_video_core_ctx *)ctx);
}

/* ---- 分配与 32 位映射 ---- */

/* 建一份 panfrost BO（PIPE_BUFFER），经 panfrost_wddm_video_resource_alloc 取 KMT
 * 分配句柄与分配大小。成功返回 0 并填 res/alloc/size（size 可为 NULL）；任一失败回
 * 非 0 且把 *out_res 置空。只给本文件的 VideoCoreAllocAndMap 用。 */
static int
VideoCoreAllocBuffer(struct pipe_screen *screen, uint64_t bytes,
                     struct pipe_resource **out_res,
                     uint32_t *out_alloc, uint64_t *out_size)
{
   struct pipe_resource templat;
   memset(&templat, 0, sizeof templat);
   templat.target = PIPE_BUFFER;
   templat.format = PIPE_FORMAT_R8_UINT;
   templat.width0 = (unsigned)bytes;
   templat.height0 = 1;
   templat.depth0 = 1;
   templat.array_size = 1;
   templat.last_level = 0;
   templat.nr_samples = 1;
   templat.bind = PIPE_BIND_SAMPLER_VIEW;
   templat.usage = PIPE_USAGE_DEFAULT;

   struct pipe_resource *res = screen->resource_create(screen, &templat);
   if (!res)
      return -1;

   uint32_t alloc = 0;
   uint64_t size = 0, off = 0;
   if (panfrost_wddm_video_resource_alloc(res, &alloc, &size, &off) != 0 ||
       alloc == 0) {
      pipe_resource_reference(&res, NULL);
      return -1;
   }

   *out_res = res;
   *out_alloc = alloc;
   if (out_size)
      *out_size = size;
   return 0;
}

int
VideoCoreMap32(struct pan_kmod_dev *dev, const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
               uint32_t alloc, uint64_t bytes, uint64_t *out_va)
{
   return pan_wddm_kmod_video_core_map32(dev, cmdbuf, alloc, bytes, out_va);
}

int
VideoCoreAllocAndMap(struct pipe_screen *screen, struct pan_kmod_dev *dev,
                     const struct pan_wddm_kmod_video_cmdbuf *cmdbuf, uint64_t bytes,
                     struct pipe_resource **io_res, uint32_t *io_alloc,
                     uint64_t *io_size, uint64_t *io_va)
{
   struct pipe_resource *res = NULL;
   uint32_t alloc = 0;
   uint64_t size = 0;

   if (VideoCoreAllocBuffer(screen, bytes, &res, &alloc, &size) != 0)
      return -1;

   uint64_t va = 0;
   if (VideoCoreMap32(dev, cmdbuf, alloc, bytes, &va) != 0) {
      pipe_resource_reference(&res, NULL);
      return -1;
   }

   *io_res = res;
   *io_alloc = alloc;
   if (io_size)
      *io_size = bytes;
   *io_va = va;
   return 0;
}

void
VideoCoreReleaseBuffer(struct pan_kmod_dev *dev, const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                       int keep_va, struct pipe_resource **io_res,
                       uint64_t *io_va, uint64_t io_size)
{
   if (io_va && *io_va != 0 && dev && cmdbuf) {
      if (!keep_va)
         pan_wddm_kmod_video_unmap(dev, *io_va, io_size, cmdbuf->paging_queue);
      *io_va = 0;
   }
   if (io_res)
      pipe_resource_reference(io_res, NULL);
}

/* ---- 写表提交与两向等待 ---- */


/* 上报一次设备丢失；调用方没有给上报口时什么都不做（与回调内判"已上报"同一
 * 口径）。 */
static void
lost_report(const VideoCoreLostSink *lost, uint64_t fence_value, uint32_t nt,
            const char *reason)
{
   if (lost && lost->report)
      lost->report(lost->ctx, fence_value, nt, reason);
}

VideoSubmitOutcome
VideoCoreSyncBeforeDecode(struct pipe_context *pipe,
                          d3d10umd_viddec::SubmitBindings *b,
                          const VideoCoreLostSink *lost)
{
   if (!pipe)
      return VIDEO_SUBMIT_OK;

   pipe->flush(pipe, NULL, 0);

   /* 先取 3D 上下文的组句柄与 VM 栅栏。同一调用把进程 VM 尚未完成的分页点交给
    * kmod 视频层，由视频提交入口在视频上下文上等（分页 → 视频）；所以每一帧都调，
    * 不只在下面查到 3D 有未完成的点时才调：开播时 3D 上下文可能空闲，解码表面的
    * 驻留却还排在分页队列里。 */
   struct pan_wddm_fence *vm_fence = NULL;
   uint32_t group = 0;
   const int sync_ret = panfrost_wddm_video_context_sync(pipe, &group, &vm_fence);

   struct panfrost_wddm_sync_info info;
   memset(&info, 0, sizeof info);
   const int qr = panfrost_wddm_context_sync(pipe, PANFROST_WDDM_SYNC_QUERY, 0,
                                             &info);
   if (qr != 0)
      return VIDEO_SUBMIT_OK;   /* 纯软件档 / 组未建：没有 3D 时间线可等 */

   const VideoSyncStep step =
      VideoSyncBeforeDecode(info.submit_point, info.completed);
   if (step.deviceLost) {
      lost_report(lost, info.completed, 0u, "vm-fence");
      return VIDEO_SUBMIT_DEVICE_LOST;
   }
   if (!step.wait)
      return VIDEO_SUBMIT_OK;

   /* 3D 上下文回答了查询、还有未完成的点，却取不到它的 VM 栅栏：既排不上 GPU
    * 等待，也没有对象可让 CPU 等，这一帧不能提交。 */
   if (sync_ret != 0 || !vm_fence) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: EndFrame FAIL object=video decoder field=3D->video "
                     "value=%llu completed=%llu group=%u fence=%p (no 3D VM fence "
                     "to wait on; frame not submitted)\n",
                     (unsigned long long)info.submit_point,
                     (unsigned long long)info.completed, group, (void *)vm_fence);
      }
      return VIDEO_SUBMIT_FAILED;
   }

   const int wr = pan_wddm_fence_wait_from_gpu(
      b->kmod_dev, b->hcontext, 1, vm_fence,
      &info.submit_point);
   if (wr == 0)
      return VIDEO_SUBMIT_OK;
   if (wr == -ENODEV) {
      lost_report(lost, info.completed, 0u, "vm-fence-wait");
      return VIDEO_SUBMIT_DEVICE_LOST;
   }

   /* GPU 等待没排上：退返回 CPU 等 VM 栅栏到同一提交点，等到之后 3D 一侧已经写完。 */
   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: EndFrame 3D->video GPU wait failed (object=video decoder "
                  "field=3D->video value=%llu completed=%llu ret=%d; falls back to "
                  "a CPU wait)\n", (unsigned long long)info.submit_point,
                  (unsigned long long)info.completed, wr);
   }
   const int cr = VideoCoreCpuWait(b->kmod_dev, vm_fence, info.submit_point, lost,
                                   "3D->video");
   if (cr == 0)
      return VIDEO_SUBMIT_OK;
   return cr == -ENODEV ? VIDEO_SUBMIT_DEVICE_LOST : VIDEO_SUBMIT_FAILED;
}

bool
VideoCoreSyncAfterSubmit(struct pipe_context *pipe,
                         d3d10umd_viddec::SubmitBindings *b,
                         uint64_t fence_value, const VideoCoreLostSink *lost)
{
   const VideoSyncStep step = VideoSyncAfterSubmit(fence_value);
   if (step.deviceLost) {
      lost_report(lost, fence_value, 0u, "video-fence");
      return false;
   }
   if (!step.wait)
      return true;

   struct pan_wddm_fence *vm_fence = NULL;
   uint32_t group = 0;
   if (panfrost_wddm_video_context_sync(pipe, &group, &vm_fence) != 0 ||
       group == 0 || !b->video_fence) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: EndFrame FAIL object=video decoder field=video->3D "
                     "value=%llu group=%u fence=%p (no 3D context to wait on)\n",
                     (unsigned long long)fence_value, group,
                     (void *)b->video_fence);
      }
      return false;
   }

   const int wr = pan_wddm_fence_wait_from_gpu(
      b->kmod_dev, (uint64_t)group, 1, b->video_fence,
      &fence_value);
   if (wr != 0) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: EndFrame FAIL object=video decoder field=video->3D "
                     "value=%llu group=%u ret=%d\n",
                     (unsigned long long)fence_value, group, wr);
      }
      if (wr == -ENODEV)
         lost_report(lost, fence_value, 0u, "video-fence-wait");
      return false;
   }
   return true;
}

/* 结束帧交回的错误：一帧解不了时只跳过这一帧。依据见 VideoCore.h 的同一函数。 */
uint32_t
VideoCoreEndFrameError(enum VideoCoreDecResult result)
{
   switch (result) {
   case VIDEO_DEC_OK:
   case VIDEO_DEC_REJECTED:
   case VIDEO_DEC_FAILED:
   case VIDEO_DEC_OUT_OF_MEMORY:
   case VIDEO_DEC_DEVICE_LOST:
      /* 一个也不交：结束帧入口没有可交回的错误。设备丢失已在发现的那一步经上报口
       * 交过 D3DDDIERR_DEVICEREMOVED。 */
      return 0;
   }

   /* 未知结果按同一口径处理：不交回错误。 */
   return 0;
}

uint64_t
VideoCoreChainFence(struct pan_kmod_dev *dev, uint64_t hcontext,
                    const struct pan_wddm_fence *wait_fence, uint64_t wait_value,
                    const struct pan_wddm_fence *signal_fence,
                    uint64_t *last_submitted, uint32_t *log_mask, uint32_t log_bit,
                    uint32_t frame, const char *tag, int *out_lost)
{
   return pan_wddm_kmod_video_core_chain_fence(dev, hcontext, wait_fence,
                                               wait_value, signal_fence,
                                               last_submitted, log_mask, log_bit,
                                               frame, tag, out_lost,
                                               &video_core_log);
}

VideoSubmitOutcome
VideoCoreSubmitFrameTable(d3d10umd_viddec::SubmitBindings *b,
                          const RKG_VID_SUB_PRIV *table, uint32_t *log_mask,
                          uint32_t log_bit, uint32_t frame, uint32_t slot,
                          const char *tag, uint64_t *out_fence,
                          const VideoCoreLostSink *lost)
{
   const struct pan_wddm_kmod_video_core_log log = VideoCoreLogFor(lost);
   uint64_t next_fence = 0u;

   /* 写表的字节数按参数类型取 sizeof（本层各格式的表都是 RKG_VID_SUB_PRIV，3088；
    * kmod 按表头的单元号核对这一值，不符时拒绝提交）。这一参经 VideoKmod.h 的
    * 镜像进 kmod 的 C 定义，C 链接没有参数类型核对，镜像错一参时这里就把别的
    * 指针当长度传过去——一致性由 pan_wddm_kmod_video_core_mirror_test 锁住。 */
   switch (pan_wddm_kmod_video_core_submit(
              b->kmod_dev, b->hcontext, b->cmd_buf_va, b->cmd_buf_bytes, table,
              (uint32_t)sizeof(*table), b->video_fence, b->last_submitted,
              log_mask, log_bit, frame, slot, tag, &next_fence, &log)) {
   case PAN_WDDM_VIDEO_CORE_OK:
      break;
   case PAN_WDDM_VIDEO_CORE_DEVICE_LOST:
      return VIDEO_SUBMIT_DEVICE_LOST;
   case PAN_WDDM_VIDEO_CORE_FAILED:
   default:
      return VIDEO_SUBMIT_FAILED;
   }

   /* 作业栅栏无效与提交失败是两个原因，各自限频：调用方的限频位只给提交失败用，
    * 共用时先出现的一个会把另一个的第一行吞掉。栅栏无效只在 kmod 回的值违反
    * 约定时出现，与解码器对象无关，按本调用点的计数限频，行里写出累计次数。 */
   if (!JobSlotCommit(*b->ring, slot, next_fence)) {
      static unsigned fence_invalid_n = 0;
      if (d3d10umd_log_slot(&fence_invalid_n)) {
         DebugPrintf("video: EndFrame FAIL object=video decoder field=fence "
                     "value=%llu (not a valid job fence) frame=%u slot=%u%s "
                     "| n=%u\n", (unsigned long long)next_fence, frame, slot,
                     tag, fence_invalid_n);
      }
      return VIDEO_SUBMIT_FAILED;
   }

   *out_fence = next_fence;
   return VIDEO_SUBMIT_OK;
}

/* CPU 等栅栏：走 kmod 的回调表。按调用点限频的两类行（拒绝与等待失败）在 kmod
 * 的 C 层，那里按 where 的指针分格。 */
int
VideoCoreCpuWait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                 uint64_t point, const VideoCoreLostSink *lost, const char *where)
{
   const struct pan_wddm_kmod_video_core_log log = VideoCoreLogFor(lost);

   return pan_wddm_kmod_video_core_cpu_wait(dev, fence, point, &log, where);
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 纯软件档：kmod 的视频一层与栅栏原语都不编入（VideoKmod.h 只留原型），没有栅栏
 * 可读、没有作业可等。这一档不建视频设备，10 位转换与资源的 CPU 访问走不到这里；
 * 返回 0（已到点）与有硬件档"已经等到"同一口径。 */
int
VideoCoreCpuWait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                 uint64_t point, const VideoCoreLostSink *lost, const char *where)
{
   (void)dev;
   (void)fence;
   (void)point;
   (void)lost;
   (void)where;
   return 0;
}

#endif /* D3D10UMD_HAVE_VCODEC */

/* ---- 视频处理与 10 位转换的 pipe 状态保存与还原 ----
 * 视频处理的绘制层在 VideoCoreVp.cpp。 */

using namespace d3d10umd_vidvp;


/* 保存应用的绑定，并把会干扰本模块绘制的几项换成要的值。返回 false 表示保存
 * 不了，调用方不绘制。
 *
 * panfrost 的保存入口记下顶点、外壳、域、几何四个着色器阶段、流输出目标与
 * 采样掩码，还原入口逐项写回；但本模块的绘制只绑自己的顶点与片元着色器，其余
 * 几项留着应用的值就会作用在绘制上：
 *   - 几何、外壳、域着色器：矩形会经过应用的着色器，画不出预期的图层。解绑。
 *   - 流输出目标：顶点会被记进应用的流输出缓冲。解绑；还原时按"接着写"的偏移
 *     绑回，应用已写入的数据不动。
 *   - 采样掩码与最小采样数：应用的掩码为 0 时片段全部被丢掉。设成全部采样、
 *     每像素一次着色。
 * 做法与 u_blitter 自己绘制矩形之前的处理相同。屏不支持某个阶段时 pipe 没有
 * 对应的入口，此时应用也绑不了它，跳过。 */
bool
VideoPipeStateSave(struct pipe_context *pipe)
{
   if (panfrost_wddm_video_state_save(pipe) != 0)
      return false;

   if (pipe->bind_gs_state != NULL)
      pipe->bind_gs_state(pipe, NULL);
   if (pipe->bind_tcs_state != NULL)
      pipe->bind_tcs_state(pipe, NULL);
   if (pipe->bind_tes_state != NULL)
      pipe->bind_tes_state(pipe, NULL);
   if (pipe->set_stream_output_targets != NULL)
      pipe->set_stream_output_targets(pipe, 0, NULL, NULL, MESA_PRIM_UNKNOWN);
   if (pipe->set_sample_mask != NULL)
      pipe->set_sample_mask(pipe, ~0u);
   if (pipe->set_min_samples != NULL)
      pipe->set_min_samples(pipe, 1);
   return true;
}

/* 与 VideoPipeStateSave 成对：写回保存时的全部绑定。 */
void
VideoPipeStateRestore(struct pipe_context *pipe)
{
   panfrost_wddm_video_state_restore(pipe);
}

/* ---- 10 位输出的转换 ---- */

/* 本设备的转换计数：每条拒绝原因一项（同一原因只写第一行）与成功次数。 */
struct B10Counters
{
   struct VideoCoreB10Reason plan;
   struct VideoCoreB10Reason alias;
   struct VideoCoreB10Reason build;
   struct VideoCoreB10Reason view;
   struct VideoCoreB10Reason save;
   struct VideoCoreB10Reason upload;
   struct VideoCoreB10Reason ok;
   unsigned                  converted;
};

/* 本设备的转换对象：顶点着色器、片元着色器（[平面][8 位或 10 位][是否数组]）与
 * 混合、深度模板、光栅化、顶点元素、采样器五个状态对象，以及本设备的计数。对象
 * 在第一次转换时建；着色器与状态对象在第一次要画时一次建齐（建对象不改绑定，放在
 * 保存之前，built 置 1），建不齐时记 failed，之后的转换按同一原因拒绝，不再重试。 */
struct VideoCoreB10
{
   int   built;
   int   failed;
   struct B10Counters counters;
   void *vs;
   void *fs[2][2][2];
   void *blend;
   void *dsa;
   void *rast;
   void *velems;
   void *sampler;
};

static void
B10Release(struct pipe_context *pipe, struct VideoCoreB10 *d)
{
   for (unsigned p = 0; p < 2; p++)
      for (unsigned b = 0; b < 2; b++)
         for (unsigned a = 0; a < 2; a++)
            if (d->fs[p][b][a])
               pipe->delete_fs_state(pipe, d->fs[p][b][a]);
   if (d->vs)
      pipe->delete_vs_state(pipe, d->vs);
   if (d->blend)
      pipe->delete_blend_state(pipe, d->blend);
   if (d->dsa)
      pipe->delete_depth_stencil_alpha_state(pipe, d->dsa);
   if (d->rast)
      pipe->delete_rasterizer_state(pipe, d->rast);
   if (d->velems)
      pipe->delete_vertex_elements_state(pipe, d->velems);
   if (d->sampler)
      pipe->delete_sampler_state(pipe, d->sampler);
   memset(d->fs, 0, sizeof d->fs);
   d->vs = NULL;
   d->blend = NULL;
   d->dsa = NULL;
   d->rast = NULL;
   d->velems = NULL;
   d->sampler = NULL;
   d->built = 0;
}

/* 片元着色器：目标一个像素取 samples_per_pixel 个样本（亮度 1、色度 2），
 * src_bits 为 8 或 10，is_array 表示源别名是二维数组。输出是无符号整数，目标按
 * R16_UINT / R16G16_UINT 写。NIR 由 VideoB10Nir.h 建，交 create_fs_state（panfrost
 * 收 NIR，拿走 NIR 的所有权）。 */
static void *
B10CreateFs(struct pipe_context *pipe, unsigned samples_per_pixel,
            unsigned src_bits, int is_array)
{
   if (!pipe || !pipe->screen ||
       (samples_per_pixel != 1 && samples_per_pixel != 2) ||
       (src_bits != 8 && src_bits != 10))
      return NULL;

   nir_shader *nir =
      b10_nir_build_fs(pipe->screen->nir_options[MESA_SHADER_FRAGMENT],
                       samples_per_pixel, src_bits, is_array != 0);
   return pipe_shader_from_nir(pipe, nir);
}

/* 建齐全部对象。顶点着色器是只传位置的直通程序（u_blitter 画矩形用的同一种），
 * 顶点格式与 u_blitter 相同（每顶点 4 个 float）。状态对象：不混合、写全部分量；
 * 深度模板全关；光栅化不剔除、不裁剪、像素中心在半格（与 u_blitter 相同）；
 * 一个最近点、钳边的采样器（txf 不用它，描述符表要有一项）。 */
static int
B10Build(struct pipe_context *pipe, struct VideoCoreB10 *d)
{
   static const enum tgsi_semantic names[] = { TGSI_SEMANTIC_POSITION };
   static const unsigned indices[] = { 0 };
   d->vs = util_make_vertex_passthrough_shader(pipe, 1, names, indices, false);

   for (unsigned p = 0; p < 2; p++)
      for (unsigned b = 0; b < 2; b++)
         for (unsigned a = 0; a < 2; a++)
            d->fs[p][b][a] = B10CreateFs(pipe, p + 1u, b ? 10u : 8u, (int)a);

   struct pipe_blend_state blend;
   memset(&blend, 0, sizeof blend);
   blend.rt[0].colormask = PIPE_MASK_RGBA;
   d->blend = pipe->create_blend_state(pipe, &blend);

   struct pipe_depth_stencil_alpha_state dsa;
   memset(&dsa, 0, sizeof dsa);
   d->dsa = pipe->create_depth_stencil_alpha_state(pipe, &dsa);

   struct pipe_rasterizer_state rs;
   memset(&rs, 0, sizeof rs);
   rs.cull_face = PIPE_FACE_NONE;
   rs.half_pixel_center = 1;
   rs.bottom_edge_rule = 1;
   rs.flatshade = 1;
   rs.depth_clip_near = 1;
   rs.depth_clip_far = 1;
   d->rast = pipe->create_rasterizer_state(pipe, &rs);

   struct pipe_vertex_element ve;
   memset(&ve, 0, sizeof ve);
   ve.src_offset = 0;
   ve.src_stride = 4 * sizeof(float);
   ve.src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
   ve.vertex_buffer_index = 0;
   d->velems = pipe->create_vertex_elements_state(pipe, 1, &ve);

   struct pipe_sampler_state ss;
   memset(&ss, 0, sizeof ss);
   ss.wrap_s = ss.wrap_t = ss.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   ss.min_img_filter = ss.mag_img_filter = PIPE_TEX_FILTER_NEAREST;
   ss.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
   d->sampler = pipe->create_sampler_state(pipe, &ss);

   const char *missing = !d->vs ? "vs" : !d->blend ? "blend" : !d->dsa ? "dsa"
                       : !d->rast ? "rasterizer" : !d->velems ? "velems"
                       : !d->sampler ? "sampler" : NULL;
   for (unsigned p = 0; p < 2 && !missing; p++)
      for (unsigned b = 0; b < 2 && !missing; b++)
         for (unsigned a = 0; a < 2 && !missing; a++)
            if (!d->fs[p][b][a])
               missing = "fs";
   if (missing) {
      if (VideoCoreB10LogFirst(&d->counters.build)) {
         DebugPrintf("video: P010 convert REJECT object=video device "
                     "field=%s value=NULL (a conversion shader or state object "
                     "could not be created; P010 output stays unconverted)\n",
                     missing);
      }
      B10Release(pipe, d);
      d->failed = 1;
      return -1;
   }
   d->built = 1;
   return 0;
}

/* 着色器与状态对象：第一次要画时建齐。建不齐时回非 0（原因已写出），此后不再
 * 重试。 */
static int
B10Ready(struct pipe_context *pipe, struct VideoCoreB10 *d)
{
   if (!d->built && !d->failed)
      (void)B10Build(pipe, d);
   return d->failed ? -1 : 0;
}

/* 一次绘制：两个三角形铺满目标平面，顶点经上传器交给 0 号顶点缓冲（写法照
 * u_blitter 的 blitter_draw）。 */
static int
B10DrawPlane(struct pipe_context *pipe, void *fs, struct pipe_resource *dst,
             enum pipe_format dst_format, uint32_t layer, uint32_t width,
             uint32_t height, struct pipe_sampler_view *src_view)
{
   static const float verts[6][4] = {
      { -1.0f, -1.0f, 0.0f, 1.0f }, { 1.0f, -1.0f, 0.0f, 1.0f },
      {  1.0f,  1.0f, 0.0f, 1.0f }, { -1.0f, -1.0f, 0.0f, 1.0f },
      {  1.0f,  1.0f, 0.0f, 1.0f }, { -1.0f,  1.0f, 0.0f, 1.0f },
   };

   struct pipe_framebuffer_state fb;
   memset(&fb, 0, sizeof fb);
   fb.width = width;
   fb.height = height;
   fb.nr_cbufs = 1;
   fb.cbufs[0].format = dst_format;
   fb.cbufs[0].texture = dst;
   fb.cbufs[0].level = 0;
   fb.cbufs[0].first_layer = layer;
   fb.cbufs[0].last_layer = layer;
   pipe->set_framebuffer_state(pipe, &fb);

   struct pipe_viewport_state vp;
   vp.scale[0] = 0.5f * (float)width;
   vp.scale[1] = 0.5f * (float)height;
   vp.scale[2] = 1.0f;
   vp.translate[0] = 0.5f * (float)width;
   vp.translate[1] = 0.5f * (float)height;
   vp.translate[2] = 0.0f;
   vp.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
   vp.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
   vp.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
   vp.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
   pipe->set_viewport_states(pipe, 0, 1, &vp);

   pipe->bind_fs_state(pipe, fs);
   struct pipe_sampler_view *views[1] = { src_view };
   pipe->set_sampler_views(pipe, MESA_SHADER_FRAGMENT, 0, 1, 0, views);

   struct pipe_vertex_buffer vb;
   struct pipe_resource *releasebuf = NULL;
   memset(&vb, 0, sizeof vb);
   u_upload_data(pipe->stream_uploader, 0, sizeof verts, 4, verts,
                 &vb.buffer_offset, &vb.buffer.resource, &releasebuf);
   if (!vb.buffer.resource)
      return -1;
   u_upload_unmap(pipe->stream_uploader);
   pipe->set_vertex_buffers(pipe, 1, &vb);
   util_draw_arrays(pipe, MESA_PRIM_TRIANGLES, 0, 6);
   pipe_resource_release(pipe, releasebuf);
   return 0;
}

/* 紧凑区一个平面这一层的 R8_UINT 采样视图：只含这一层，着色器的层坐标 0 就是它。 */
static struct pipe_sampler_view *
B10SourceView(struct pipe_context *pipe, struct pipe_resource *tex,
              uint32_t layer)
{
   struct pipe_sampler_view templ;
   u_sampler_view_default_template(&templ, tex, tex->format);
   templ.u.tex.first_level = 0;
   templ.u.tex.last_level = 0;
   templ.u.tex.first_layer = layer;
   templ.u.tex.last_layer = layer;
   return pipe->create_sampler_view(pipe, tex, &templ);
}

int
VideoCoreB10Convert(struct pipe_context *pipe, struct VideoCoreB10 **io,
                    const struct VideoCoreB10Desc *desc,
                    uint64_t *out_submit_point)
{
   const uint32_t layer = desc->layer;
   const uint32_t src_bits = desc->src_bits;

   if (!*io) {
      *io = (struct VideoCoreB10 *)calloc(1, sizeof **io);
      if (!*io)
         return -1;
   }
   struct VideoCoreB10 *d = *io;
   struct B10Counters *c = &d->counters;

   struct B10LayerPlan plan;
   const enum B10PlanStatus ps = b10PlanLayer(desc->layout, desc->width,
                                              desc->height, desc->array_size,
                                              layer, src_bits, &plan);
   if (ps != B10_PLAN_OK) {
      if (VideoCoreB10LogFirst(&c->plan)) {
         DebugPrintf("video: P010 convert REJECT object=video resource "
                     "field=%s fmt=%u %ux%u array=%u layer=%u srcBits=%u "
                     "compactPitch=%llu hAllocation=0x%x\n",
                     b10PlanFieldText(ps), desc->dxgi_format, desc->width,
                     desc->height, desc->array_size, layer, src_bits,
                     (unsigned long long)desc->layout->compact_pitch,
                     desc->hAllocation);
      }
      return -1;
   }
   if (!desc->compact[0] || !desc->compact[1] || !desc->dst[0] || !desc->dst[1]) {
      if (VideoCoreB10LogFirst(&c->alias)) {
         DebugPrintf("video: P010 convert REJECT object=video resource "
                     "field=alias value=%p,%p,%p,%p hAllocation=0x%x (compact "
                     "and P010 plane aliases are all required)\n",
                     (void *)desc->compact[0], (void *)desc->compact[1],
                     (void *)desc->dst[0], (void *)desc->dst[1],
                     desc->hAllocation);
      }
      return -1;
   }

   if (B10Ready(pipe, d) != 0)
      return -1;   /* 原因已在建对象时写出 */

   struct pipe_sampler_view *src[2] = {
      B10SourceView(pipe, desc->compact[0], layer),
      B10SourceView(pipe, desc->compact[1], layer),
   };
   if (!src[0] || !src[1]) {
      if (VideoCoreB10LogFirst(&c->view)) {
         DebugPrintf("video: P010 convert REJECT object=video resource "
                     "field=sampler view value=%p,%p layer=%u hAllocation=0x%x\n",
                     (void *)src[0], (void *)src[1], layer, desc->hAllocation);
      }
      for (unsigned p = 0; p < 2; p++)
         if (src[p])
            pipe->sampler_view_release(pipe, src[p]);
      return -1;
   }

   if (!VideoPipeStateSave(pipe)) {
      if (VideoCoreB10LogFirst(&c->save)) {
         DebugPrintf("video: P010 convert REJECT object=video device "
                     "field=VideoPipeStateSave value=failed (pipe state save is "
                     "not available)\n");
      }
      for (unsigned p = 0; p < 2; p++)
         pipe->sampler_view_release(pipe, src[p]);
      return -1;
   }

   pipe->bind_blend_state(pipe, d->blend);
   pipe->bind_depth_stencil_alpha_state(pipe, d->dsa);
   pipe->bind_rasterizer_state(pipe, d->rast);
   pipe->bind_vertex_elements_state(pipe, d->velems);
   pipe->bind_vs_state(pipe, d->vs);
   void *samplers[1] = { d->sampler };
   pipe->bind_sampler_states(pipe, MESA_SHADER_FRAGMENT, 0, 1, samplers);

   const unsigned bits_idx = src_bits == B10_SRC_BITS_10 ? 1u : 0u;
   const unsigned array_idx = desc->array_size > 1 ? 1u : 0u;
   int ret = 0;
   for (unsigned p = 0; p < 2 && ret == 0; p++) {
      const struct B10PlaneDraw *dr = &plan.draw[p];
      ret = B10DrawPlane(pipe, d->fs[p][bits_idx][array_idx], desc->dst[p],
                         p == 0 ? PIPE_FORMAT_R16_UINT : PIPE_FORMAT_R16G16_UINT,
                         layer, dr->dst_width, dr->dst_height, src[p]);
   }

   /* 先解绑本层的顶点缓冲再还原：还原入口只在应用绑着顶点缓冲（或 u_blitter
    * 自己画过）时才重设顶点缓冲，应用一个都没绑时上传的那块会留在 0 号槽，应用
    * 下一次绘制（前端只在顶点缓冲变了时才重设）读到的就是它而不是空槽。 */
   pipe->set_vertex_buffers(pipe, 0, NULL);
   VideoPipeStateRestore(pipe);
   for (unsigned p = 0; p < 2; p++)
      pipe->sampler_view_release(pipe, src[p]);

   if (ret != 0) {
      if (VideoCoreB10LogFirst(&c->upload)) {
         DebugPrintf("video: P010 convert FAIL object=video resource "
                     "field=vertex upload value=NULL layer=%u hAllocation=0x%x\n",
                     layer, desc->hAllocation);
      }
      return -1;
   }

   /* 两次绘制在两个批次里（帧缓冲不同），立即 flush 交给 3D 上下文：它们排在
    * 提交路径已排好的"等本帧视频栅栏"之后，CPU 访问前等的提交点也由此确定。 */
   pipe->flush(pipe, NULL, 0);
   struct panfrost_wddm_sync_info info;
   memset(&info, 0, sizeof info);
   if (panfrost_wddm_context_sync(pipe, PANFROST_WDDM_SYNC_QUERY, 0, &info) == 0)
      *out_submit_point = info.submit_point;

   c->converted++;
   if (VideoCoreB10LogFirst(&c->ok)) {
      DebugPrintf("video: P010 convert layer=%u srcBits=%u %ux%u compactPitch=%llu "
                  "hAllocation=0x%x point=%llu\n", layer, src_bits, desc->width,
                  desc->height, (unsigned long long)desc->layout->compact_pitch,
                  desc->hAllocation, (unsigned long long)*out_submit_point);
   }
   return 0;
}

void
VideoCoreB10Destroy(struct pipe_context *pipe, struct VideoCoreB10 **io)
{
   if (io == NULL || *io == NULL)
      return;

   const struct B10Counters &c = (*io)->counters;
   const bool any = c.plan.n != 0 || c.alias.n != 0 || c.build.n != 0 ||
                    c.view.n != 0 || c.save.n != 0 || c.upload.n != 0 ||
                    c.ok.n != 0;
   if (any) {
      DebugPrintf("video: P010 convert totals converted=%u plan=%u alias=%u "
                  "build=%u view=%u save=%u upload=%u\n", c.converted,
                  c.plan.n, c.alias.n, c.build.n, c.view.n, c.save.n,
                  c.upload.n);
   }

   if (pipe != NULL)
      B10Release(pipe, *io);
   free(*io);
   *io = NULL;
}

/* ---- 旧格式（VDPU121）原生布局的拷贝 ----
 * 写法与 10 位输出的转换同构：规划（vcore 纯逻辑头的 nativePlanLayer）→ 源的
 * texel buffer 视图 → 着色器与固定状态（第一次要画时建齐）→ 保存应用的 pipe
 * 状态 → 两次绘制（亮度 R8、色度 R8G8）→ 还原 → flush → 取 3D 上下文的提交点。
 * 状态对象与计数单独一份（VideoCoreNative），不复用 VideoCoreB10。 */

/* 本设备的拷贝计数：每条拒绝原因一项（同一原因只写第一行）与成功次数。原因五
 * 类：规划（nativePlanLayer 拒）、视图（源块与两个目标平面缺项，或源块的 texel
 * buffer 视图无法创建）、建立（着色器或状态对象建不齐）、保存（VideoPipeStateSave
 * 不可用）与绘制（顶点缓冲或常量缓冲上传失败）。 */
struct NativeCounters
{
   struct VideoCoreB10Reason plan;
   struct VideoCoreB10Reason view;
   struct VideoCoreB10Reason build;
   struct VideoCoreB10Reason save;
   struct VideoCoreB10Reason draw;
   struct VideoCoreB10Reason ok;
   unsigned                  copied;
};

/* 本设备的拷贝对象：顶点着色器、两个片元着色器（亮度、色度）与混合、深度模板、
 * 光栅化、顶点元素、采样器五个状态对象，以及本设备的计数。对象在第一次拷贝时
 * 建（calloc）；着色器与状态对象在第一次要画时一次建齐（建对象不改绑定，放在
 * 保存之前，built 置 1），建不齐时记 failed，之后的拷贝按同一原因拒绝，不再
 * 重试。 */
struct VideoCoreNative
{
   int   built;
   int   failed;
   struct NativeCounters counters;
   void *vs;
   void *fs[2];
   void *blend;
   void *dsa;
   void *rast;
   void *velems;
   void *sampler;
};

static void
NativeRelease(struct pipe_context *pipe, struct VideoCoreNative *d)
{
   for (unsigned p = 0; p < 2; p++)
      if (d->fs[p])
         pipe->delete_fs_state(pipe, d->fs[p]);
   if (d->vs)
      pipe->delete_vs_state(pipe, d->vs);
   if (d->blend)
      pipe->delete_blend_state(pipe, d->blend);
   if (d->dsa)
      pipe->delete_depth_stencil_alpha_state(pipe, d->dsa);
   if (d->rast)
      pipe->delete_rasterizer_state(pipe, d->rast);
   if (d->velems)
      pipe->delete_vertex_elements_state(pipe, d->velems);
   if (d->sampler)
      pipe->delete_sampler_state(pipe, d->sampler);
   memset(d->fs, 0, sizeof d->fs);
   d->vs = NULL;
   d->blend = NULL;
   d->dsa = NULL;
   d->rast = NULL;
   d->velems = NULL;
   d->sampler = NULL;
   d->built = 0;
}

/* 片元着色器：plane 0 亮度（R8 目标，每像素 1 字节）、plane 1 色度（R8G8 目标，
 * Cb、Cr 相邻两字节）。NIR 由 VideoNativeNir.h 建，交 create_fs_state（panfrost
 * 收 NIR，拿走 NIR 的所有权）。 */
static void *
NativeCreateFs(struct pipe_context *pipe, unsigned plane)
{
   if (!pipe || !pipe->screen || plane > 1)
      return NULL;

   nir_shader *nir =
      native_nir_build_fs(pipe->screen->nir_options[MESA_SHADER_FRAGMENT],
                          plane);
   return pipe_shader_from_nir(pipe, nir);
}

/* 建齐全部对象。顶点着色器是只传位置的直通程序（u_blitter 画矩形用的同一种），
 * 顶点格式与 u_blitter 相同（每顶点 4 个 float）。状态对象与 10 位转换同一份
 * 参数：不混合、写全部分量；深度模板全关；光栅化不剔除、不裁剪、像素中心在
 * 半格；一个最近点、钳边的采样器（txf 不用它，描述符表要有一项）。 */
static int
NativeBuild(struct pipe_context *pipe, struct VideoCoreNative *d)
{
   static const enum tgsi_semantic names[] = { TGSI_SEMANTIC_POSITION };
   static const unsigned indices[] = { 0 };
   d->vs = util_make_vertex_passthrough_shader(pipe, 1, names, indices, false);

   for (unsigned p = 0; p < 2; p++)
      d->fs[p] = NativeCreateFs(pipe, p);

   struct pipe_blend_state blend;
   memset(&blend, 0, sizeof blend);
   blend.rt[0].colormask = PIPE_MASK_RGBA;
   d->blend = pipe->create_blend_state(pipe, &blend);

   struct pipe_depth_stencil_alpha_state dsa;
   memset(&dsa, 0, sizeof dsa);
   d->dsa = pipe->create_depth_stencil_alpha_state(pipe, &dsa);

   struct pipe_rasterizer_state rs;
   memset(&rs, 0, sizeof rs);
   rs.cull_face = PIPE_FACE_NONE;
   rs.half_pixel_center = 1;
   rs.bottom_edge_rule = 1;
   rs.flatshade = 1;
   rs.depth_clip_near = 1;
   rs.depth_clip_far = 1;
   d->rast = pipe->create_rasterizer_state(pipe, &rs);

   struct pipe_vertex_element ve;
   memset(&ve, 0, sizeof ve);
   ve.src_offset = 0;
   ve.src_stride = 4 * sizeof(float);
   ve.src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
   ve.vertex_buffer_index = 0;
   d->velems = pipe->create_vertex_elements_state(pipe, 1, &ve);

   struct pipe_sampler_state ss;
   memset(&ss, 0, sizeof ss);
   ss.wrap_s = ss.wrap_t = ss.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   ss.min_img_filter = ss.mag_img_filter = PIPE_TEX_FILTER_NEAREST;
   ss.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
   d->sampler = pipe->create_sampler_state(pipe, &ss);

   const char *missing = !d->vs ? "vs" : !d->blend ? "blend" : !d->dsa ? "dsa"
                       : !d->rast ? "rasterizer" : !d->velems ? "velems"
                       : !d->sampler ? "sampler" : NULL;
   for (unsigned p = 0; p < 2 && !missing; p++)
      if (!d->fs[p])
         missing = "fs";
   if (missing) {
      if (VideoCoreB10LogFirst(&d->counters.build)) {
         DebugPrintf("video: native copy REJECT object=video device "
                     "field=%s value=NULL (a copy shader or state object "
                     "could not be created; the native layout stays "
                     "uncopied)\n", missing);
      }
      NativeRelease(pipe, d);
      d->failed = 1;
      return -1;
   }
   d->built = 1;
   return 0;
}

/* 着色器与状态对象：第一次要画时建齐。建不齐时回非 0（原因已写出），此后不再
 * 重试。 */
static int
NativeReady(struct pipe_context *pipe, struct VideoCoreNative *d)
{
   if (!d->built && !d->failed)
      (void)NativeBuild(pipe, d);
   return d->failed ? -1 : 0;
}

/* 一次绘制：两个三角形铺满目标平面，顶点经上传器交给 0 号顶点缓冲（写法照
 * u_blitter 的 blitter_draw；与 B10DrawPlane 同构，目标平面由调用方给，本层
 * 按第 0 层画满整个别名）。 */
static int
NativeDrawPlane(struct pipe_context *pipe, void *fs, struct pipe_resource *dst,
                enum pipe_format dst_format, uint32_t width, uint32_t height,
                struct pipe_sampler_view *src_view)
{
   static const float verts[6][4] = {
      { -1.0f, -1.0f, 0.0f, 1.0f }, { 1.0f, -1.0f, 0.0f, 1.0f },
      {  1.0f,  1.0f, 0.0f, 1.0f }, { -1.0f, -1.0f, 0.0f, 1.0f },
      {  1.0f,  1.0f, 0.0f, 1.0f }, { -1.0f,  1.0f, 0.0f, 1.0f },
   };

   struct pipe_framebuffer_state fb;
   memset(&fb, 0, sizeof fb);
   fb.width = width;
   fb.height = height;
   fb.nr_cbufs = 1;
   fb.cbufs[0].format = dst_format;
   fb.cbufs[0].texture = dst;
   fb.cbufs[0].level = 0;
   pipe->set_framebuffer_state(pipe, &fb);

   struct pipe_viewport_state vp;
   vp.scale[0] = 0.5f * (float)width;
   vp.scale[1] = 0.5f * (float)height;
   vp.scale[2] = 1.0f;
   vp.translate[0] = 0.5f * (float)width;
   vp.translate[1] = 0.5f * (float)height;
   vp.translate[2] = 0.0f;
   vp.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
   vp.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
   vp.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
   vp.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
   pipe->set_viewport_states(pipe, 0, 1, &vp);

   pipe->bind_fs_state(pipe, fs);
   struct pipe_sampler_view *views[1] = { src_view };
   pipe->set_sampler_views(pipe, MESA_SHADER_FRAGMENT, 0, 1, 0, views);

   struct pipe_vertex_buffer vb;
   struct pipe_resource *releasebuf = NULL;
   memset(&vb, 0, sizeof vb);
   u_upload_data(pipe->stream_uploader, 0, sizeof verts, 4, verts,
                 &vb.buffer_offset, &vb.buffer.resource, &releasebuf);
   if (!vb.buffer.resource)
      return -1;
   u_upload_unmap(pipe->stream_uploader);
   pipe->set_vertex_buffers(pipe, 1, &vb);
   util_draw_arrays(pipe, MESA_PRIM_TRIANGLES, 0, 6);
   pipe_resource_release(pipe, releasebuf);
   return 0;
}

/* 源原生块的 texel buffer 采样视图：target = PIPE_BUFFER、format = R8_UINT、
 * u.buf.offset 0、u.buf.size = FrameSize（一个纹素一个字节，着色器的 txf 按
 * 线性字节下标取）。 */
static struct pipe_sampler_view *
NativeSourceView(struct pipe_context *pipe, struct pipe_resource *block,
                 uint32_t frame_size)
{
   struct pipe_sampler_view templ;
   u_sampler_view_default_template(&templ, block, block->format);
   templ.u.buf.offset = 0;
   templ.u.buf.size = frame_size;
   return pipe->create_sampler_view(pipe, block, &templ);
}

int
VideoCoreNativeCopy(struct pipe_context *pipe, struct VideoCoreNative **io,
                    const struct VideoCoreNativeDesc *desc,
                    uint64_t *out_submit_point)
{
   if (!*io) {
      *io = (struct VideoCoreNative *)calloc(1, sizeof **io);
      if (!*io)
         return -1;
   }
   struct VideoCoreNative *d = *io;
   struct NativeCounters *c = &d->counters;

   struct NativeSourceLayout src;
   src.pitch = desc->pitch;
   src.chroma_offset = desc->chroma_offset;
   src.frame_size = desc->frame_size;
   struct NativeLayerPlan plan;
   memset(&plan, 0, sizeof plan);
   const enum NativePlanStatus ps =
      nativePlanLayer(desc->width, desc->height, &src, &plan);
   if (ps != NATIVE_PLAN_OK) {
      /* 需要的大小按着色器会读到的最大下标 + 1 算（规划的核对项）；宽高为 0 的
       * 拒绝在规划算出它之前返回，写 0。 */
      const unsigned long long needed =
         ps == NATIVE_PLAN_SIZE ? 0ull : (unsigned long long)plan.max_byte_index + 1ull;
      if (VideoCoreB10LogFirst(&c->plan)) {
         DebugPrintf("video: native copy REJECT object=video decoder "
                     "field=%s block=%p %ux%u pitch=%u chromaOffset=%u "
                     "frameSize=%u needed=%llu\n", nativePlanFieldText(ps),
                     (void *)desc->src, desc->width, desc->height,
                     desc->pitch, desc->chroma_offset, desc->frame_size,
                     needed);
      }
      return -1;
   }
   if (!desc->src || !desc->dst[0] || !desc->dst[1]) {
      if (VideoCoreB10LogFirst(&c->view)) {
         DebugPrintf("video: native copy REJECT object=video decoder "
                     "field=resource block=%p dst=%p,%p (the source block and "
                     "the R8 and R8G8 target plane aliases are all "
                     "required)\n", (void *)desc->src, (void *)desc->dst[0],
                     (void *)desc->dst[1]);
      }
      return -1;
   }

   if (NativeReady(pipe, d) != 0)
      return -1;   /* 原因已在建对象时写出 */

   struct pipe_sampler_view *view =
      NativeSourceView(pipe, desc->src, desc->frame_size);
   if (!view) {
      if (VideoCoreB10LogFirst(&c->view)) {
         DebugPrintf("video: native copy REJECT object=video decoder "
                     "field=sampler view block=%p value=NULL frameSize=%u\n",
                     (void *)desc->src, desc->frame_size);
      }
      return -1;
   }

   if (!VideoPipeStateSave(pipe)) {
      if (VideoCoreB10LogFirst(&c->save)) {
         DebugPrintf("video: native copy REJECT object=video device "
                     "field=VideoPipeStateSave value=failed (pipe state save "
                     "is not available)\n");
      }
      pipe->sampler_view_release(pipe, view);
      return -1;
   }

   pipe->bind_blend_state(pipe, d->blend);
   pipe->bind_depth_stencil_alpha_state(pipe, d->dsa);
   pipe->bind_rasterizer_state(pipe, d->rast);
   pipe->bind_vertex_elements_state(pipe, d->velems);
   pipe->bind_vs_state(pipe, d->vs);
   void *samplers[1] = { d->sampler };
   pipe->bind_sampler_states(pipe, MESA_SHADER_FRAGMENT, 0, 1, samplers);

   /* 两个常量 {Pitch, ChromaOffset}：着色器从 0 号常量缓冲的字节偏移 0 与 4 读
    * （VideoNativeNir.h 的 native_nir_const_ubo），panfrost 在编译期把这两项推
    * 入 FAU，绘制时从绑定的常量缓冲取数。经上传器给一份 8 字节缓冲；绑定落在
    * 保存与还原之间（panfrost_wddm_video_state_save 存
    * PAN_SAVE_FRAGMENT_CONSTANT），还原时写回应用的绑定。 */
   const uint32_t consts[2] = { desc->pitch, desc->chroma_offset };
   struct pipe_constant_buffer cb;
   memset(&cb, 0, sizeof cb);
   struct pipe_resource *releasebuf = NULL;
   u_upload_data(pipe->stream_uploader, 0, sizeof consts, 4, consts,
                 &cb.buffer_offset, &cb.buffer, &releasebuf);
   u_upload_unmap(pipe->stream_uploader);
   cb.buffer_size = sizeof consts;

   int ret = 0;
   if (cb.buffer) {
      pipe->set_constant_buffer(pipe, MESA_SHADER_FRAGMENT, 0, &cb);
      for (unsigned p = 0; p < 2 && ret == 0; p++) {
         ret = NativeDrawPlane(pipe, d->fs[p], desc->dst[p],
                               p == 0 ? PIPE_FORMAT_R8_UINT
                                      : PIPE_FORMAT_R8G8_UINT,
                               plan.draw[p].dst_width, plan.draw[p].dst_height,
                               view);
      }
   } else {
      ret = -1;
   }

   /* 先解绑本层的顶点缓冲再还原：还原入口只在应用绑着顶点缓冲（或 u_blitter
    * 自己画过）时才重设顶点缓冲，应用一个都没绑时上传的那块会留在 0 号槽（与
    * VideoCoreB10Convert 同一口径）。常量缓冲的绑定由还原写回保存段的值，不用
    * 解绑。 */
   pipe->set_vertex_buffers(pipe, 0, NULL);
   VideoPipeStateRestore(pipe);
   pipe->sampler_view_release(pipe, view);
   pipe_resource_release(pipe, releasebuf);

   if (ret != 0) {
      if (VideoCoreB10LogFirst(&c->draw)) {
         DebugPrintf("video: native copy FAIL object=video decoder "
                     "field=vertex upload value=NULL %ux%u frameSize=%u\n",
                     desc->width, desc->height, desc->frame_size);
      }
      return -1;
   }

   /* 两次绘制在两个批次里（帧缓冲不同），立即 flush 交给 3D 上下文：它们排在
    * 提交路径已排好的"等本帧视频栅栏"之后（vcore_decode.cpp 的
    * core_after_decode），CPU 访问前等的提交点也由此确定。 */
   pipe->flush(pipe, NULL, 0);
   struct panfrost_wddm_sync_info info;
   memset(&info, 0, sizeof info);
   if (panfrost_wddm_context_sync(pipe, PANFROST_WDDM_SYNC_QUERY, 0, &info) == 0)
      *out_submit_point = info.submit_point;

   c->copied++;
   if (VideoCoreB10LogFirst(&c->ok)) {
      DebugPrintf("video: native copy %ux%u pitch=%u chromaOffset=%u "
                  "frameSize=%u point=%llu\n", desc->width, desc->height,
                  desc->pitch, desc->chroma_offset, desc->frame_size,
                  (unsigned long long)*out_submit_point);
   }
   return 0;
}

void
VideoCoreNativeDestroy(struct pipe_context *pipe, struct VideoCoreNative **io)
{
   if (io == NULL || *io == NULL)
      return;

   const struct NativeCounters &c = (*io)->counters;
   const bool any = c.plan.n != 0 || c.view.n != 0 || c.build.n != 0 ||
                    c.save.n != 0 || c.draw.n != 0 || c.ok.n != 0;
   if (any) {
      DebugPrintf("video: native copy totals copied=%u plan=%u view=%u "
                  "build=%u save=%u draw=%u\n", c.copied, c.plan.n, c.view.n,
                  c.build.n, c.save.n, c.draw.n);
   }

   if (pipe != NULL)
      NativeRelease(pipe, *io);
   free(*io);
   *io = NULL;
}
