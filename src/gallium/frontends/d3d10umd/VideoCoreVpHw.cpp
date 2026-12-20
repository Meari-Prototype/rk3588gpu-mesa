/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreVpHw.cpp --
 *    视频处理的执行层：由绘制描述填分流判定的中立描述，按判定结果写表与提交。
 *
 *    分工：
 *      · VideoCoreVpHwRouteOf 是纯逻辑（VideoProcessorState.h 的颜色空间换算与
 *        VideoRga3Route.h 的四项换算），单测与三个入口共用；入口在逐层准备与
 *        alpha 填充之后总是调一次本层，判定第 1 步在开关关上或没有节点时各写一行
 *        原因（switch、no-node）；
 *      · VideoCoreVpHwBlt 做次序与提交：3D → RGA3 的等待（VideoCoreSyncBeforeDecode
 *        的同一做法）、其它视频上下文 → RGA3 的等待（输入层由 IEP2 等另一个视频单元
 *        写过时，HwWaitOtherVideoCtx）、提交、RGA3 → 3D 的等待（VideoCoreSyncAfterSubmit
 *        的同一做法；排不上时 CPU 等）。
 *
 *    提交走 kmod 的单步入口 pan_wddm_kmod_video_submit，由本层给栅栏的基值：本层
 *    要按提交返回的 NT 码区分设备丢失与其余失败，并写自己的失败行（对象是
 *    RGA3 上下文，不是解码器）。写表由本地核对过（rga3_build），提交入口再按
 *    RKG_VID_SUB_PRIV 的头核一次单元与表长。
 *
 *    设备丢失经 VideoCoreLostSink 上报（与解码同一份），本层只返回 LOST；其余提交
 *    失败把设备的停用标志置位，此后判定在第一步返回 disabled，这次交 GPU。
 *
 *    代码按 D3D 无关写：入口只把设备、pipe、单元 7 的上下文、开关读数与计数放进
 *    VideoCoreVpHwBind。
 * 文档：VID-D11V-RGA
 */

#include "Debug.h"

#include "VideoCore.h"      /* VideoNodeCtx、两向等待、CPU 等、kmod 入口的镜像 */
#include "VideoCoreVp.h"
#include "VideoCoreVpHw.h"
#include "VideoRga3Route.h"

#include "pipe/p_context.h"
#include "pipe/p_state.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidvp;

/* ---- 日志用的短词 ---- */

/* 本文件整份只在有视频编解码的档里编：分流判定（vcore_rga3_route.c）与写表库
 * （rga3_*.c）随 rkvcore/rkrga3 编入，kmod 的视频一层与栅栏原语随 panfrost 编入，
 * 软件档一个都没有。那一档由文件末尾的 #else 一支给出两个入口：中立描述填不出来
 * （入口按"交 GPU"处理），一次提交也交 GPU。 */
#ifdef D3D10UMD_HAVE_VCODEC

/* 库的色彩空间的短词，与 rk3588gpu-win/docs/video/d3d11-video/rga-iep/reference.md 的名称一致。 */
static const char *
Rga3CsText(uint32_t cs)
{
   switch (cs) {
   case RGA3_CS_RGB_FULL:      return "rgb-full";
   case RGA3_CS_RGB_LIMITED:   return "rgb-limited";
   case RGA3_CS_601_LIMITED:   return "601-limited";
   case RGA3_CS_601_FULL:      return "601-full";
   case RGA3_CS_709_LIMITED:   return "709-limited";
   case RGA3_CS_709_FULL:      return "709-full";
   case RGA3_CS_2020_LIMITED:  return "2020-limited";
   case RGA3_CS_2020_FULL:     return "2020-full";
   default:                    return "none";
   }
}

/* 设备丢失的上报（与解码的提交路径同一只回调；lost 为空或没有回调时什么都不做）。 */
static void
HwLostReport(const struct VideoCoreLostSink *lost, uint64_t fence_value,
             uint32_t nt, const char *reason)
{
   if (lost != NULL && lost->report != NULL)
      lost->report(lost->ctx, fence_value, nt, reason);
}

/* 视频上下文之间的次序：一层输入上一次由另一个视频上下文的作业写过（IEP2 去隔行
 * 的两帧输出），本作业读它之前先等那个作业。各视频单元各占一个节点，节点之间不按
 * 提交次序执行：IEP2 作业还在等分页时，后提交的 RGA3 作业可能先运行完，读到上一帧
 * 留在输出里的内容。先在本上下文上 GPU 等对方的栅栏到那一点；两者不在同一 kmod 设备上或
 * GPU 等待排不上时 CPU 等。同一上下文的作业按提交次序执行，不用等。
 * 返回 0（已到点或等待已排上）、-ENODEV（设备丢失，已上报）或其它负值（两种等待都
 * 没有成立）。 */
static int
HwWaitOtherVideoCtx(struct VideoNodeCtx *ctx, const struct VideoVpHwUse *use,
                    const struct VideoCoreLostSink *lost)
{
   if (!VideoVpHwWaitNeeded(use) || use->ctx == ctx)
      return 0;

   struct VideoNodeCtx *other = use->ctx;
   if (other->dev == NULL || other->fence.handle == 0)
      return 0;

   const uint64_t point = use->fence;
   const uint64_t current = pan_wddm_fence_read(&other->fence);
   if (current == UINT64_MAX) {
      HwLostReport(lost, current, 0u, "video->rga3");
      return -ENODEV;
   }
   if (current >= point)
      return 0;

   if (other->dev == ctx->dev) {
      const int wr = pan_wddm_fence_wait_from_gpu(ctx->dev, ctx->hcontext, 1,
                                                  &other->fence, &point);
      if (wr == 0)
         return 0;
      if (wr == -ENODEV) {
         HwLostReport(lost, point, 0u, "video->rga3");
         return -ENODEV;
      }
   }
   return VideoCoreCpuWait(other->dev, &other->fence, point, lost,
                           "video->rga3");
}

/* 一条表面的中立描述。色度地址只对两平面的格式写（单平面格式写 0，库不核它）。 */
static void
RouteSurfOf(const struct VideoCoreVpHwSurface *hw, uint32_t format,
            uint32_t width, uint32_t height, struct vcore_rga3_surf *out)
{
   memset(out, 0, sizeof *out);
   out->valid = hw->valid ? 1u : 0u;
   out->linear = hw->linear ? 1u : 0u;
   out->y_addr = hw->va_y;
   out->c_addr = rga3_format_from_dxgi(format) == RGA3_FMT_NV12 ? hw->va_c : 0u;
   out->pitch = hw->stride;
   out->width = width;
   out->height = height;
}

/* 层几何换成中立描述的四项：src 是旋转之前的源矩形（绘制层为了镜像已经对调过
 * 它的两端，这里按同一组换轴规则还原），dst 是旋转之后的输出坐标，朝向两个翻转
 * 位按输出方向给出。 */
static void
RouteGeomOf(const LayerPlan &geom, struct vcore_rga3_route_layer *out)
{
   int32_t src[4] = { geom.src.left, geom.src.top, geom.src.right,
                      geom.src.bottom };
   const bool swap_u = geom.swap_axes ? geom.flip_vertical : geom.flip_horizontal;
   const bool swap_v = geom.swap_axes ? geom.flip_horizontal : geom.flip_vertical;

   if (swap_u) {
      const int32_t t = src[0];
      src[0] = src[2];
      src[2] = t;
   }
   if (swap_v) {
      const int32_t t = src[1];
      src[1] = src[3];
      src[3] = t;
   }
   out->src[0] = src[0];
   out->src[1] = src[1];
   out->src[2] = src[2];
   out->src[3] = src[3];

   out->dst[0] = geom.dst.left;
   out->dst[1] = geom.dst.top;
   out->dst[2] = geom.dst.right;
   out->dst[3] = geom.dst.bottom;

   out->rotation = geom.rotation;
   out->hflip = geom.flip_horizontal ? 1u : 0u;
   out->vflip = geom.flip_vertical ? 1u : 0u;
}

bool
VideoCoreVpHwRouteOf(const struct VideoCoreVpHwBind *bind,
                     const struct VideoCoreVpBltDesc *desc,
                     struct vcore_rga3_route_in *out)
{
   if (bind == NULL || desc == NULL || out == NULL)
      return false;
   if (desc->layer_count > VCORE_RGA3_ROUTE_MAX_LAYERS)
      return false;

   memset(out, 0, sizeof *out);
   out->allowed = bind->allowed ? 1u : 0u;
   out->node = bind->node ? 1u : 0u;
   out->disabled = (bind->disabled != NULL && *bind->disabled) ? 1u : 0u;
   out->layer_count = desc->layer_count;

   out->out_dxgi_format = desc->out_format;
   out->out_has_alpha = FormatHasAlpha(desc->out_format) ? 1u : 0u;
   RouteSurfOf(&desc->out_hw, desc->out_format, desc->out_width,
               desc->out_height, &out->out_surf);
   out->target[0] = desc->target.left;
   out->target[1] = desc->target.top;
   out->target[2] = desc->target.right;
   out->target[3] = desc->target.bottom;

   if (desc->alpha_fill != NULL) {
      VcoreRga3AlphaOf(*desc->alpha_fill, &out->alpha_fill, &out->alpha_stream,
                       &out->background_alpha_one);
   } else {
      out->alpha_fill = VCORE_RGA3_ROUTE_ALPHA_OPAQUE;
      out->alpha_stream = 0u;
      out->background_alpha_one = 1u;
   }

   /* 输出一侧的颜色空间与一路输入同法换算：两侧都取最后设置的版本（与逐层
    * 准备同一口径）。NV12 输出的中间表面与输出同原色、同传输特性，传输特性与
    * 原色两项按输出表面的色彩空间比较即可。 */
   VlColorSpace out_cs;
   memset(&out_cs, 0, sizeof out_cs);
   if (desc->output != NULL)
      out_cs = ResolveColorSpace(desc->output->color_space,
                                 desc->output->color_space1,
                                 desc->output->color_space_version,
                                 desc->out_format);
   out->out_cs = VcoreRga3CsOf(out_cs);

   for (uint32_t i = 0; i < desc->layer_count; i++) {
      const VideoCoreVpLayer &l = desc->layers[i];
      struct vcore_rga3_route_layer *rl = &out->layer[i];

      if (l.in == NULL || l.ss == NULL)
         return false;

      rl->index = l.index;
      rl->dxgi_format = l.in->format;
      rl->has_alpha = FormatHasAlpha(l.in->format) ? 1u : 0u;
      RouteSurfOf(&l.in->hw, l.in->format, l.in->width, l.in->height,
                  &rl->surf);
      RouteGeomOf(l.geom, rl);

      rl->progressive = l.deint.interlaced ? 0u : 1u;
      rl->filters = VcoreRga3FilterFlags(*l.ss);

      const VlColorSpace in_cs =
         ResolveColorSpace(l.ss->color_space, l.ss->color_space1,
                           l.ss->color_space_version, l.in->format);
      rl->transfer = VcoreRga3TransferDiffers(in_cs, out_cs);
      rl->primaries_differ = VcoreRga3PrimariesDiffer(in_cs, out_cs);
      rl->cs = VcoreRga3CsOf(in_cs);

      rl->plane_alpha = l.alpha;
      rl->pixel_alpha = l.pixel_alpha ? 1u : 0u;
   }

   return true;
}

/* 交 GPU 的一行：每个原因第一次写（计数在同一份 counters 的对应项里）。库的
 * 拒绝把原因写成 lib-<库短词>，字段与取值取库的出参。 */
static void
HwLogRoute(struct VideoCoreVpCounters *c, uint32_t why,
           const struct vcore_rga3_route_out *route)
{
   char word[32];

   if (c == NULL || route == NULL)
      return;
   if (why == VCORE_RGA3_ROUTE_LIB) {
      snprintf(word, sizeof word, "lib-%s", rga3_reason_text(route->lib_reason));
   } else {
      snprintf(word, sizeof word, "%s", vcore_rga3_route_text(why));
   }

   if (d3d10umd_log_slot(&c->rga3_route[why])) {
      DebugPrintf("video: rga3 route stream=%u reason=%s field=%s value=%u\n",
                  (unsigned)route->stream, word,
                  route->field != NULL ? route->field : "(none)",
                  (unsigned)route->value);
   }
}

/* 第一次交 RGA3 的一行：层数、第 0 层的输入与输出格式与尺寸、输出目标矩形、
 * 朝向、两侧的色彩空间与输出 alpha 的取法，末尾是本作业的栅栏值。 */
static void
HwLogJob(const struct VideoCoreVpBltDesc *desc,
         const struct vcore_rga3_route_in *in, const struct rga3_job *job,
         uint64_t fence)
{
   const VideoCoreVpLayer &l0 = desc->layers[0];

   DebugPrintf("video: rga3 job layers=%u in=%u %ux%u out=%u %ux%u "
               "rect=%d,%d,%d,%d rot=%u flip=%d,%d cs=%s->%s alpha=%s "
               "fence=%llu\n",
               (unsigned)job->layer_count, (unsigned)in->layer[0].dxgi_format,
               (unsigned)l0.in->width, (unsigned)l0.in->height,
               (unsigned)desc->out_format, (unsigned)desc->out_width,
               (unsigned)desc->out_height, (int)desc->target.left,
               (int)desc->target.top,
               (int)(desc->target.right - desc->target.left),
               (int)(desc->target.bottom - desc->target.top),
               (unsigned)job->layer[0].rotation, (int)job->layer[0].hflip,
               (int)job->layer[0].vflip, Rga3CsText(job->layer[0].cs),
               Rga3CsText(job->out_cs),
               job->out_alpha == RGA3_ALPHA_SOURCE ? "source" : "opaque",
               (unsigned long long)fence);
}

/* 输出表面按"被外部写过"处理：置这一级的有效位、清校验和有效位，此后 3D 采样与
 * 渲染会取回它。NV12 输出两个平面的渲染目标面可能是两张基别名，两张都置。 */
static void
HwMarkWritten(const struct VideoCoreVpBltDesc *desc)
{
   if (desc->out_surfaces == NULL)
      return;

   for (uint32_t i = 0; i < OutputPlaneCount(desc->out_format); i++) {
      struct pipe_surface *s = &desc->out_surfaces[i];
      if (s->texture == NULL)
         continue;
      if (i == 1 && s->texture == desc->out_surfaces[0].texture &&
          s->level == desc->out_surfaces[0].level)
         continue;
      panfrost_wddm_video_resource_written(s->texture, s->level);
   }
}

enum VideoCoreVpHwResult
VideoCoreVpHwBlt(const struct VideoCoreVpHwBind *bind,
                 const struct VideoCoreVpBltDesc *desc)
{
   if (bind == NULL || desc == NULL || bind->counters == NULL)
      return VIDEO_VP_HW_USE_GPU;

   struct VideoCoreVpCounters *c = bind->counters;
   struct vcore_rga3_route_in in;

   if (!VideoCoreVpHwRouteOf(bind, desc, &in)) {
      /* 中立描述表达不了的层（层数超出上限）：按"层数"计数并写一行。 */
      if (d3d10umd_log_slot(&c->rga3_route[VCORE_RGA3_ROUTE_LAYERS])) {
         DebugPrintf("video: rga3 route stream=%u reason=layers "
                     "field=layer_count value=%u\n",
                     (unsigned)VCORE_RGA3_ROUTE_STREAM_OUTPUT,
                     (unsigned)desc->layer_count);
      }
      return VIDEO_VP_HW_USE_GPU;
   }

   struct vcore_rga3_route_out route;
   const uint32_t why = vcore_rga3_route(&in, &route);
   if (why != VCORE_RGA3_ROUTE_OK) {
      HwLogRoute(c, why, &route);
      return VIDEO_VP_HW_USE_GPU;
   }

   struct VideoNodeCtx *ctx = bind->ctx;
   if (ctx == NULL || ctx->hcontext == 0 || ctx->cmdbuf.gpu_va == 0) {
      /* 判定通过而上下文没建起来（建上下文时已写过原因）：这一次交 GPU。 */
      static unsigned noctx_log = 0;
      if (d3d10umd_log_slot(&noctx_log)) {
         DebugPrintf("video: rga3 job not submitted (object=rga3 context "
                     "field=context value=%p hcontext=0x%llX)\n", (void *)ctx,
                     ctx != NULL ? (unsigned long long)ctx->hcontext : 0ull);
      }
      return VIDEO_VP_HW_USE_GPU;
   }

   /* 写表：库按同一组硬件约束再核一次，本地核对不通过就不提交。 */
   RKG_VID_SUB_PRIV table;
   struct rga3_reject rj;
   memset(&table, 0, sizeof table);
   memset(&rj, 0, sizeof rj);
   const uint32_t build = rga3_build(&route.job, &table, &rj);
   if (build != RGA3_OK) {
      if (d3d10umd_log_slot(&c->rga3_route[VCORE_RGA3_ROUTE_LIB])) {
         DebugPrintf("video: rga3 build refused (object=rga3 job "
                     "reason=lib-%s field=%s value=%u)\n",
                     rga3_reason_text(build),
                     rj.field != NULL ? rj.field : "(none)", (unsigned)rj.value);
      }
      return VIDEO_VP_HW_USE_GPU;
   }

   /* 3D → RGA3：把设备的 pipe 上下文 flush，在单元 7 的上下文上 GPU 等 3D 的 VM
    * 栅栏到它最后一次提交点；排不上时 CPU 等。等不到时这一次不提交。 */
   d3d10umd_viddec::SubmitBindings b;
   memset(&b, 0, sizeof b);
   b.kmod_dev = ctx->dev;
   b.hcontext = ctx->hcontext;
   b.cmd_buf_va = ctx->cmdbuf.gpu_va;
   b.cmd_buf_bytes = ctx->cmdbuf.size;
   b.video_fence = &ctx->fence;
   b.last_submitted = &ctx->fence_value;

   const VideoSubmitOutcome before =
      VideoCoreSyncBeforeDecode(bind->pipe, &b, bind->lost);
   if (before == VIDEO_SUBMIT_DEVICE_LOST)
      return VIDEO_VP_HW_LOST;
   if (before != VIDEO_SUBMIT_OK) {
      static unsigned before_log = 0;
      if (d3d10umd_log_slot(&before_log)) {
         DebugPrintf("video: rga3 job not submitted (object=rga3 job "
                     "field=3D->video value=failed; the 3D submissions are not "
                     "known done)\n");
      }
      return VIDEO_VP_HW_USE_GPU;
   }

   /* 视频 → RGA3：输入层上另一个视频上下文还没完成的作业（IEP2 去隔行的输出）。
    * 等不到时这一次交 GPU：IEP2 的执行层已让 3D 上下文等过它的作业。 */
   for (uint32_t i = 0; i < desc->layer_count; i++) {
      const struct VideoVpHwUse *use =
         desc->layers[i].in != NULL ? desc->layers[i].in->hw.use : NULL;
      const int wr = HwWaitOtherVideoCtx(ctx, use, bind->lost);
      if (wr == -ENODEV)
         return VIDEO_VP_HW_LOST;
      if (wr != 0) {
         static unsigned other_log = 0;
         if (d3d10umd_log_slot(&other_log)) {
            DebugPrintf("video: rga3 job not submitted (object=rga3 job "
                        "field=video->rga3 layer=%u value=%llu ret=%d; the "
                        "input's job on another video context is not known "
                        "done)\n", (unsigned)i,
                        (unsigned long long)use->fence, wr);
         }
         return VIDEO_VP_HW_USE_GPU;
      }
   }

   /* 本作业的栅栏值接在"已完成值与已提交最高值中较大的一个"之后；读到饱和值即
    * 设备在上一个作业里丢失，不再提交。 */
   const uint64_t completed = pan_wddm_fence_read(&ctx->fence);
   if (completed == UINT64_MAX) {
      HwLostReport(bind->lost, completed, 0u, "video-fence");
      return VIDEO_VP_HW_LOST;
   }
   const uint64_t base =
      d3d10umd_viddec::VideoSubmitFenceBase(completed, ctx->fence_value);
   if (base == UINT64_MAX) {
      HwLostReport(bind->lost, completed, 0u, "video-fence");
      return VIDEO_VP_HW_LOST;
   }

   int32_t nt = 0;
   uint64_t next = 0u;
   const int ret = pan_wddm_kmod_video_submit(
      ctx->dev, ctx->hcontext, ctx->cmdbuf.gpu_va, ctx->cmdbuf.size, &table,
      (uint32_t)sizeof table, &ctx->fence, base, &next, &nt);
   if (ret != 0) {
      const uint64_t after = pan_wddm_fence_read(&ctx->fence);
      const bool lost = ret == -ENODEV || nt == (int32_t)0xC01E0200l ||
                        nt == (int32_t)0xC00002B6l || after == UINT64_MAX;
      if (lost) {
         HwLostReport(bind->lost, after, (uint32_t)nt, "submit");
         return VIDEO_VP_HW_LOST;
      }
      if (d3d10umd_log_slot(&c->rga3_submit_failed)) {
         /* nt 为 0 时 SubmitCommand 没有调（提交之前的检查或分页同步拒绝），
          * 只写返回值，不写 NTSTATUS。 */
         if (nt != 0)
            DebugPrintf("video: rga3 submit failed (object=rga3 context "
                        "hcontext=0x%llX field=ret value=%d NTSTATUS=0x%08lX); "
                        "this device draws video processing on the GPU from "
                        "now on\n",
                        (unsigned long long)ctx->hcontext, ret,
                        (unsigned long)(uint32_t)nt);
         else
            DebugPrintf("video: rga3 submit failed before SubmitCommand "
                        "(object=rga3 context hcontext=0x%llX field=ret "
                        "value=%d); this device draws video processing on the "
                        "GPU from now on\n",
                        (unsigned long long)ctx->hcontext, ret);
      }
      if (bind->disabled != NULL)
         *bind->disabled = true;
      return VIDEO_VP_HW_USE_GPU;
   }
   ctx->fence_value = next;

   /* RGA3 → 3D：在 3D 上下文上 GPU 等本作业的栅栏值；排不上时 CPU 等。 */
   if (bind->pipe == NULL ||
       !VideoCoreSyncAfterSubmit(bind->pipe, &b, next, bind->lost)) {
      const int cr = VideoCoreCpuWait(ctx->dev, &ctx->fence, next, bind->lost,
                                      "video->3D");
      if (cr == -ENODEV)
         return VIDEO_VP_HW_LOST;
      if (cr != 0) {
         static unsigned after_log = 0;
         if (d3d10umd_log_slot(&after_log)) {
            DebugPrintf("video: rga3 FAIL object=rga3 job field=video->3D "
                        "value=%llu ret=%d (neither the 3D context wait nor a "
                        "CPU wait succeeded; 3D may read before this job is "
                        "done)\n", (unsigned long long)next, cr);
         }
      }
   }

   HwMarkWritten(desc);

   /* 作业用到的每块表面记一次跟踪：资源销毁与 CPU 访问之前等它。 */
   for (uint32_t i = 0; i < desc->layer_count; i++) {
      if (desc->layers[i].in != NULL)
         VideoVpHwTrackUse(desc->layers[i].in->hw.use, ctx, next);
   }
   VideoVpHwTrackUse(desc->out_hw.use, ctx, next);

   c->rga3_jobs++;
   if (c->rga3_jobs == 1)
      HwLogJob(desc, &in, &route.job, next);
   return VIDEO_VP_HW_HANDLED;
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 纯软件档：判定库、写表库与 kmod 的提交入口都不编入，本层没有表可写、没有入口可
 * 交。两个入口给出与有硬件档同一口径的返回：中立描述填不出来（入口按"交 GPU"），
 * 一次提交也交 GPU，输出照旧由 GPU 画。 */
bool
VideoCoreVpHwRouteOf(const struct VideoCoreVpHwBind *bind,
                     const struct VideoCoreVpBltDesc *desc,
                     struct vcore_rga3_route_in *out)
{
   (void)bind;
   (void)desc;
   (void)out;
   return false;
}

enum VideoCoreVpHwResult
VideoCoreVpHwBlt(const struct VideoCoreVpHwBind *bind,
                 const struct VideoCoreVpBltDesc *desc)
{
   (void)bind;
   (void)desc;
   return VIDEO_VP_HW_USE_GPU;
}

#endif /* D3D10UMD_HAVE_VCODEC */
