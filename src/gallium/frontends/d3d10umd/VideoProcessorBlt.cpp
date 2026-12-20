/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoProcessorBlt.cpp --
 *    视频处理器的绘制入口（VideoProcessorBlt）。
 *
 *    一路到八路输入按流号叠层画到输出表面。入口把 DDI 的输出视图、输入视图与
 *    流结构换成与 D3D 无关的读数（输出状态、每路输入的处理器状态、输入视图建好
 *    的分量视图与尺寸、场序），逐层准备、合成器、颜色管线、背景、平面 alpha、
 *    NV12 输出的两趟与绘制前后的 pipe 状态保存与还原都在公共层（VideoCoreVp.h）。
 *    D3D9 的 DXVA2 视频处理与 DXVA-HD 入口把 DXVA2 的状态换成同一组读数，三处共用
 *    同一份逐层准备与绘制。
 *
 *    本文件只剩 D3D11 一侧的核对：屏的能力、处理器对象与输出视图、流数、输入视图
 *    的格式与层范围，以及把公共层的逐层判定写成 D3D11 的拒绝行。每一类拒绝写一行
 *    原因，同一原因只写第一次。参数不成立返回 E_INVALIDARG；屏的能力、合成器与绘制
 *    失败这类不是参数的原因返回 E_FAIL。绘制次序与还原清单见
 *    rk3588gpu-win/docs/video/d3d11-video/video-processor/design.md。
 * 文档：VID-D11V-VP
 */

#include "State.h"
#include "Video.h"
#include "VideoCore.h"
#include "VideoCoreDeint.h"
#include "VideoCoreVp.h"
#include "VideoCoreVpHw.h"
#include "Debug.h"

#include "VideoProcessorState.h"

#include "pipe/p_context.h"
#include "pipe/p_state.h"

#include <string.h>

/* 视频设备丢失的上报口（VideoSubmit.cpp 的 submit_lost_report；解码、资源一侧与
 * 本入口共用同一份：置粘滞位并经 pfnSetErrorCb 交运行时）。 */
VideoCoreLostSink VideoSubmitLostSink(Device *pDevice);

/* 0xE0C 的入口（pan_wddm_kmod_video.h 的 pan_wddm_kmod_video_iep_result）：本前端
 * 不定义 PAN_WDDM（VideoKmod.h 只镜像本层用到的那几项），故在此按原样声明。 */
extern "C" int
pan_wddm_kmod_video_iep_result(struct pan_kmod_dev *dev, uint64_t hcontext,
                               uint64_t seq, rkgpu_video_iep_result *out,
                               int32_t *out_nt);

using namespace d3d10umd_vidvp;

/* D3D11 一侧视频处理的拒绝与绘制计数：本进程各设备共用一份（合计行按进程写），
 * 入口的核对与公共层的绘制都记在这里；合成器建时把它交给公共层。 */
struct VideoCoreVpCounters VideoCoreVpCounter;

/* ---- 格式 ---- */

/* 能画的输入格式：四种 YUV 与五种 RGB。不在表里的格式在建视图时就被拒了，
 * 这里只判绘制层认不认。 */
static bool
BltInputOk(uint32_t dxgi)
{
   return InputLayoutOf(dxgi) != kBltInputNone;
}

/* 能画的输出格式：三种 8 位 RGB、R10G10B10A2、FP16 与 NV12。 */
static bool
BltOutputOk(uint32_t dxgi)
{
   return (FormatSupportBits(dxgi) & kFormatOutput) != 0;
}

/* 一路输入在公共层的逐层判定写成 D3D11 的拒绝行。颜色空间的拒绝公共层已写。 */
static void
BltLogLayerReject(enum VideoCoreVpLayerVerdict verdict, uint32_t status, UINT i,
                  const StreamState &ss, const VideoCoreVpInput &vin,
                  uint32_t out_width, uint32_t out_height,
                  const D3D11_1DDI_VIDEO_PROCESSOR_STREAM &stream)
{
   switch (verdict) {
   case VIDEO_VP_LAYER_NO_SIZE:
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_input)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=input view "
                     "stream=%u field=texture-size value=%ux%u view=%ux%u "
                     "format=%u (the sampled texture has no size)\n", (unsigned)i,
                     vin.channels ? (unsigned)vin.channels->tex_width : 0u,
                     vin.channels ? (unsigned)vin.channels->tex_height : 0u,
                     (unsigned)vin.width, (unsigned)vin.height,
                     (unsigned)vin.format);
      }
      break;
   case VIDEO_VP_LAYER_GEOMETRY:
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_input)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=input stream=%u "
                     "field=SourceRect/DestRect/Rotation value=%d,%d,%d,%d / "
                     "%d,%d,%d,%d / %u surface=%ux%u output=%ux%u status=%u\n",
                     (unsigned)i, (int)ss.source_rect.left, (int)ss.source_rect.top,
                     (int)ss.source_rect.right, (int)ss.source_rect.bottom,
                     (int)ss.dest_rect.left, (int)ss.dest_rect.top,
                     (int)ss.dest_rect.right, (int)ss.dest_rect.bottom,
                     (unsigned)ss.rotation, (unsigned)vin.width,
                     (unsigned)vin.height, (unsigned)out_width,
                     (unsigned)out_height, (unsigned)status);
      }
      break;
   case VIDEO_VP_LAYER_DEINTERLACE:
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_deinterlace)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=input stream=%u "
                     "field=FrameFormat/OutputIndex/PastFrames/FutureFrames "
                     "value=%u/%u/%u/%u status=%u reason=%s (%s)\n",
                     (unsigned)i, (unsigned)ss.frame_format,
                     (unsigned)stream.OutputIndex,
                     (unsigned)stream.PastFrames, (unsigned)stream.FutureFrames,
                     (unsigned)status,
                     d3d10umd_vidvp::DeinterlaceStatusName(status),
                     d3d10umd_vidvp::DeinterlaceStatusText(status));
      }
      break;
   default:
      break;
   }
}

/* ---- IEP2 去隔行（VideoCoreDeint.h 的执行层）的入口一侧 ---- */

/* 结果读回闭包：0xE0C 按（IEP2 上下文，用户序号）取一项结果，所以闭包带单元 8 的
 * 上下文（含 hcontext）与它的 kmod 设备；VideoDevice 只用来写日志时的对象。 */
struct DeintResultClosure
{
   VideoDevice           *vid;
   struct VideoNodeCtx   *ctx;
   struct pan_kmod_dev   *dev;
};

/* 结果读回口与调用表只在有视频编解码的档里编：表里逐项引用视频核心、kmod 的视频
 * 一层与栅栏原语，结果读回口还引用 0xE0C 的入口，软件档一个都没有。静态表即使不被
 * 调用也会被链接器看到，所以整张表进宏，那一档由末尾给一张空表。 */
#ifdef D3D10UMD_HAVE_VCODEC

/* 执行层的结果读回口（K5，Escape 0xE0C）：读到且 ReadOk 非 0 时把 Status 与两个
 * 数组按同序交给执行层并返回 true；ReadOk 为 0（作业没执行）或 Escape 失败时回
 * false，执行层按"取不到"计 feedback_late、不等待，会话沿用上一份运动矢量表。
 * 结果好坏的判定（bit0 完成、bit4 总线错、bit5 超时）由 iep2_result_ok 做，
 * 这里只搬值：坏结果照样交出，执行层计 feedback_bad。 */
static bool
DeintResultRead(void *closure, uint64_t user_seq, struct iep2_result *out)
{
   struct DeintResultClosure *c = (struct DeintResultClosure *)closure;
   rkgpu_video_iep_result res;
   int32_t nt = 0;

   if (c == NULL || c->ctx == NULL || c->dev == NULL || out == NULL ||
       user_seq == 0)
      return false;
   memset(&res, 0, sizeof res);
   if (pan_wddm_kmod_video_iep_result(c->dev, c->ctx->hcontext, user_seq, &res,
                                      &nt) != 0)
      return false;
   if (res.ReadOk == 0)
      return false;
   out->int_sts = res.Status;
   for (uint32_t k = 0; k < IEP2_DECT_WORDS; k++)
      out->dect[k] = res.Dect[k];
   for (uint32_t k = 0; k < IEP2_HIST_WORDS; k++)
      out->mv_hist[k] = res.MvHist[k];
   return true;
}

/* 执行层用到的平台调用表：除结果读回口外与执行层内置的一份相同
 * （VideoCoreDeint.cpp 的 deint_builtin_ops）。内置的一份是那个文件的私有数据，
 * 入口只能自己再填一份同值的表；result_ctx 按流填闭包，所以每次运行拷一份再改
 * 那两项。 */
static const struct VideoCoreDeintOps *
DeintOps(void)
{
   static const struct VideoCoreDeintOps ops = {
      VideoCoreAllocAndMap,
      VideoCoreReleaseBuffer,
      panfrost_wddm_video_resource_written,
      VideoCoreSyncBeforeDecode,
      pan_wddm_fence_read,
      pan_wddm_kmod_video_submit,
      VideoCoreSyncAfterSubmit,
      VideoCoreCpuWait,
      DeintResultRead,
      NULL,
   };
   return &ops;
}

#else /* !D3D10UMD_HAVE_VCODEC */

/* 纯软件档没有视频单元、0xE0C 的结果读回口与执行层的实体（VideoCoreDeint.cpp 在
 * 那一档退返回 bob）：调用方照旧拷一份表，表是空的，一项都调不到。 */
static const struct VideoCoreDeintOps *
DeintOps(void)
{
   static const struct VideoCoreDeintOps ops = { NULL };
   return &ops;
}

#endif /* D3D10UMD_HAVE_VCODEC */

/* 一个参考帧的输入视图换成公共层的输入读数：格式、尺寸、分量视图，加上视频处理
 * 硬件的表面（32 位地址、行距、对齐高度，与起点的输入视图同一做法）。视图为空、
 * 不是单层或没有分量视图时返回 false（*out 清零），调用方按"参考帧取不到"退返回 bob。 */
static bool
DeintReadRefView(VideoDevice *vid,
                 const D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW *hView,
                 bool want_hw, VideoCoreVpInput *out)
{
   uint32_t first = 0, layers = 0, planes = 0, mip = 0;
   Resource *res = NULL;

   memset(out, 0, sizeof *out);
   if (hView == NULL || hView->pDrvPrivate == NULL)
      return false;
   if (VideoProcessorViewInfo(hView->pDrvPrivate, &out->format, &out->width,
                              &out->height, &first, &layers, &planes,
                              &out->channels, NULL, &res, &mip) != 0 ||
       out->channels == NULL || layers != 1)
      return false;
   if (want_hw && res != NULL)
      VideoVpHwSurfaceOfResource(vid, res, first, mip, false, &out->hw);
   return true;
}

/* 判定层退返回 bob 的原因对应的日志槽（Video.h 的 VideoProcessorDeintLogSlot）。 */
static uint32_t
DeintFallbackSlot(uint32_t fallback)
{
   switch (fallback) {
   case kFallbackRefsMissing:   return kVideoProcessorDeintLogRefsMissing;
   case kFallbackHwUnavailable: return kVideoProcessorDeintLogHwUnavailable;
   case kFallbackFormat:        return kVideoProcessorDeintLogFormat;
   case kFallbackSize:          return kVideoProcessorDeintLogSize;
   default:                     return kVideoProcessorDeintLogSlotCount;
   }
}

/* 判定层退返回 bob 的一行：每个处理器每个原因只写第一次。写对象（输入流）、原因
 * 短词与判定用到的全部取值，读一行就知道为什么这一帧在 GPU 上按 bob 画。 */
static void
BltLogDeintFallback(void *pProcessor, UINT stream, uint32_t fallback,
                    const DeinterlaceHwRequest &req)
{
   const uint32_t slot = DeintFallbackSlot(fallback);
   if (slot >= (uint32_t)kVideoProcessorDeintLogSlotCount ||
       !VideoProcessorLogDeintOnce(pProcessor, slot))
      return;
   const char *why =
      fallback == kFallbackRefsMissing ?
         "adaptive deinterlacing needs one previous and one future frame" :
      fallback == kFallbackHwUnavailable ?
         "no IEP2 node, or the VideoVpHw switch is off" :
      fallback == kFallbackFormat ? "only NV12 input goes through IEP2" :
         "outside the IEP2 size limits (width 1..1920, height 1..1088)";
   DebugPrintf("video: deint fallback stream=%u reason=%s frame-format=%u "
               "output-index=%u past=%u future=%u format=%u size=%ux%u hw=%d "
               "(%s)\n", (unsigned)stream,
               DeinterlaceFallbackText((DeinterlaceFallback)fallback),
               (unsigned)req.frame_format, (unsigned)req.output_index,
               (unsigned)req.past_frames, (unsigned)req.future_frames,
               (unsigned)req.input_format, (unsigned)req.width,
               (unsigned)req.height, req.hw_available ? 1 : 0, why);
}

/* 本设备的 IEP2 去隔行合计（DestroyVideoDevice 在拆视频上下文之前调）。 */
void
VideoVpLogDeintTotals(VideoDevice *vid)
{
   if (vid == NULL)
      return;
   VideoCoreDeintLogTotals(&vid->deint);
}

HRESULT APIENTRY
VideoVpBlt(D3D10DDI_HDEVICE hDevice,
           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
           D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOutputView,
           UINT OutputFrame, UINT StreamCount,
           CONST D3D11_1DDI_VIDEO_PROCESSOR_STREAM *pStreams)
{
   (void)OutputFrame;
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (pDevice == NULL || pDevice->video == NULL || pDevice->pipe == NULL) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=device "
                     "field=VideoDevice value=none (entry only for a panfrost "
                     "D3D11.1+ device)\n");
      }
      return E_INVALIDARG;
   }
   /* 设备已上报丢失之后本入口不再画：交 DXGI_ERROR_DEVICE_REMOVED（与三个开始帧、
    * 三个交缓冲同一口径，Video.h 的 VideoFailureResult），不再走上层的核对与提交。 */
   if (pDevice->DeviceLost) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: VideoProcessorBlt returns device removed "
                     "(object=video processor field=device value=removed)\n");
      }
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   struct pipe_context *pipe = pDevice->pipe;
   VideoDevice *vid = pDevice->video;

   if (!VideoCoreVpScreenOk(pDevice->screen, &VideoCoreVpCounter))
      return E_FAIL;

   const State *st =
      (const State *)VideoProcessorBltState(hProcessor.pDrvPrivate);
   if (st == NULL) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=video processor "
                     "field=hVideoProcessor.pDrvPrivate value=NULL\n");
      }
      return E_INVALIDARG;
   }

   if (StreamCount > (UINT)kMaxStreams || (StreamCount != 0 && pStreams == NULL)) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=video processor "
                     "field=NumStreams value=%u streams=%p limit=%u\n",
                     (unsigned)StreamCount, (const void *)pStreams,
                     (unsigned)kMaxStreams);
      }
      return E_INVALIDARG;
   }

   /* 输出视图：RGB 输出一个平面，NV12 输出两个。 */
   uint32_t out_format = 0, out_width = 0, out_height = 0;
   uint32_t out_first = 0, out_layers = 0, out_planes = 0, out_mip = 0;
   struct pipe_surface out_surfaces[2];
   Resource *out_res = NULL;
   if (VideoProcessorViewInfo(hOutputView.pDrvPrivate, &out_format, &out_width,
                              &out_height, &out_first, &out_layers,
                              &out_planes, NULL, out_surfaces, &out_res,
                              &out_mip) != 0 ||
       out_surfaces[0].texture == NULL) {
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_output)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=output view "
                     "hView=%p planes=%u format=%u (a renderable output view is "
                     "required)\n", hOutputView.pDrvPrivate,
                     (unsigned)out_planes, (unsigned)out_format);
      }
      return E_INVALIDARG;
   }
   if (!BltOutputOk(out_format) || out_planes != OutputPlaneCount(out_format)) {
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_output_format)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=output view "
                     "field=format value=%u planes=%u (B8G8R8A8, B8G8R8X8, "
                     "R8G8B8A8, R10G10B10A2, R16G16B16A16_FLOAT and NV12 are "
                     "drawn)\n", (unsigned)out_format, (unsigned)out_planes);
      }
      return E_INVALIDARG;
   }
   /* 输出视图只有一层（建视图时已核），渲染目标面带着它的层号与级号；NV12 输出
    * 两个平面都要有渲染目标面。 */
   const bool out_yuv = FormatIsYuv(out_format);
   if (out_yuv && out_surfaces[1].texture == NULL) {
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_output)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=output view "
                     "hView=%p field=chroma-plane value=NULL layer=%u/%u (an "
                     "NV12 output needs a renderable chroma plane)\n",
                     hOutputView.pDrvPrivate, (unsigned)out_first,
                     (unsigned)out_layers);
      }
      return E_INVALIDARG;
   }

   /* 输出目标矩形：未启用时写整幅输出，启用时裁到表面内；空或整块在外时不写。 */
   const RectResult target =
      TargetRect(st->output.target_rect_enable, st->output.target_rect,
                 out_width, out_height);
   if (!target.draw || RectEmpty(target.rect))
      return S_OK;

   /* 收集启用的流：视图、格式与层范围在这里核，几何、去隔行、颜色管线与色度
    * 取样交公共层的逐层准备。视频处理硬件可能用到时才取表面（开关允许、节点
    * 映射有 RGA3、本设备没有停用）：视频格式资源映射整份分配，RGB 纹理按
    * panfrost 的布局（输入不转线性，输出按需转）。映射失败或不是线性时
    * hw.valid 为假，判定层交 GPU。
    * IEP2 的输入也用同一份 32 位映射（R5），所以 IEP2 可用时输入表面照样要取。 */
   const bool hw_ready = VideoCoreVpHwReady(vid);
   const bool iep2_hw = VideoProcessorIep2Available(vid);
   const bool want_hw = hw_ready || iep2_hw;
   VideoCoreVpHwSurface out_hw;
   memset(&out_hw, 0, sizeof out_hw);
   if (hw_ready && out_res != NULL)
      VideoVpHwSurfaceOfResource(vid, out_res, out_first, out_mip, true,
                                 &out_hw);

   /* 建处理器时用的速率转换项（第 0 项自适应还是 bob）：去隔行判定按它填请求。
    * 取不到时按 bob（与起点相同）。 */
   uint32_t rate_kind = (uint32_t)kRateKindBob;
   (void)VideoProcessorRateKind(hProcessor.pDrvPrivate, &rate_kind);

   /* 单元 8 的上下文在第一次有流要用 IEP2 时取（R3），本次调用内复用。 */
   struct VideoNodeCtx *iep2_ctx = NULL;

   VideoCoreVpInput inputs[kMaxStreams];
   VideoCoreVpLayer layers[kMaxStreams];
   /* 交 IEP2 的流按逐行交给逐层准备用的状态拷贝，按流号一项（见循环里的说明）。 */
   StreamState prog_ss[kMaxStreams];
   uint32_t enabled = 0;
   for (UINT i = 0; i < StreamCount; i++) {
      if (!pStreams[i].Enable)
         continue;
      VideoCoreVpInput &vin = inputs[enabled];
      memset(&vin, 0, sizeof vin);

      uint32_t in_first = 0, in_layers = 0, in_planes = 0, in_mip = 0;
      Resource *in_res = NULL;
      if (pStreams[i].hInputSurface.pDrvPrivate == NULL ||
          VideoProcessorViewInfo(pStreams[i].hInputSurface.pDrvPrivate,
                                 &vin.format, &vin.width, &vin.height,
                                 &in_first, &in_layers, &in_planes,
                                 &vin.channels, NULL, &in_res,
                                 &in_mip) != 0 ||
          vin.channels == NULL) {
         if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_input)) {
            DebugPrintf("video: VideoProcessorBlt REJECT object=input view "
                        "stream=%u hView=%p planes=%u format=%u (an input view "
                        "with sampler views is required)\n", (unsigned)i,
                        pStreams[i].hInputSurface.pDrvPrivate,
                        (unsigned)in_planes, (unsigned)vin.format);
         }
         return E_INVALIDARG;
      }
      if (!BltInputOk(vin.format)) {
         if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_input_format)) {
            DebugPrintf("video: VideoProcessorBlt REJECT object=input view "
                        "stream=%u field=format value=%u (NV12, P010, YUY2, "
                        "AYUV, B8G8R8A8, B8G8R8X8, R8G8B8A8, R10G10B10A2 and "
                        "R16G16B16A16_FLOAT inputs are drawn)\n",
                        (unsigned)i, (unsigned)vin.format);
         }
         return E_INVALIDARG;
      }
      /* 层范围：一路输入取样一层（分量视图建在视图的第一层上）。解码输出常是
       * 一张纹理数组，每帧一层，视图指到其中一层。 */
      if (in_layers != 1) {
         if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_input_layers)) {
            DebugPrintf("video: VideoProcessorBlt REJECT object=input view "
                        "stream=%u field=FirstArraySlice/ArraySize value=%u/%u "
                        "(a single-layer view is drawn)\n",
                        (unsigned)i, (unsigned)in_first, (unsigned)in_layers);
         }
         return E_INVALIDARG;
      }

      /* 视频处理硬件的输入表面：只在硬件可能用到时取（RGA3 或 IEP2）；失败时
       * valid 为假（原因已写一行），判定层按 in-surface 交 GPU。 */
      if (want_hw && in_res != NULL)
         VideoVpHwSurfaceOfResource(vid, in_res, in_first, in_mip, false,
                                    &vin.hw);

      /* 去隔行判定：速率转换项、帧格式、输出帧号、
       * 这一路的参考帧数与格式、尺寸、IEP2 的可用性。不用 IEP2 的流（bob 项、
       * 逐行、参考帧不够或参数不合）与起点逐笔相同；退返回 bob 时 extra_frames
       * 传 0，帧格式与输出帧号不变（bob 的场选择与参考帧数无关）。 */
      DeinterlaceHwRequest dreq;
      memset(&dreq, 0, sizeof dreq);
      dreq.kind = rate_kind;
      dreq.frame_format = st->streams[i].frame_format;
      dreq.output_index = pStreams[i].OutputIndex;
      dreq.past_frames = (uint32_t)pStreams[i].PastFrames;
      dreq.future_frames = (uint32_t)pStreams[i].FutureFrames;
      dreq.input_format = vin.format;
      dreq.width = vin.width;
      dreq.height = vin.height;
      dreq.hw_available = iep2_hw;
      const DeinterlaceHwPlan dplan = ResolveDeinterlaceHw(dreq);

      uint32_t layer_index = pStreams[i].OutputIndex;
      /* 逐层准备按 StreamState 的 frame_format 调 ResolveDeinterlace
       * （VideoCoreVp.cpp 的 VideoCoreVpPrepareLayer），再按结果的 interlaced 选
       * bob 着色器。IEP2 的输出已经是逐行帧，交给它时这一路的状态要改成逐行：
       * 否则它会把隔行帧再按场取一遍（BobTop/BobBottom）。拷贝一份改这一项，应用
       * 状态与其余字段（矩形、alpha、颜色空间、滤镜）都不动；退返回 bob 时仍用原
       * 状态，场序与输出帧号取判定结果。
       * 拷贝必须与 inputs[]、layers[] 一样声明在循环外：准备出来的层存的是状态指针
       * （VideoCoreVp.cpp 的 out->ss = a->ss），层活到本次绘制结束，RGA3 的判定还要
       * 读它（VideoCoreVpHw.cpp 的 VideoCoreVpHwRouteOf 读 l.ss）；循环体内的局部
       * 拷贝在循环结束后就悬垂了。按流号各占一项，两路以上各自独立。 */
      const StreamState *layer_ss = &st->streams[i];
      /* 按自适应项建的处理器在判定层一律按 0 参考帧算 bob 的场选择（逐行也不因
       * 给了参考帧而拒绝），逐层准备的 extra_frames 传 0 才与判定一致；按 bob 项
       * 建的处理器与起点相同，参考帧数照原样传（给了就拒绝）。 */
      uint32_t layer_extra =
         rate_kind == (uint32_t)kRateKindAdaptive ?
            0u : d3d10umd_vidvp::DeinterlaceRefFrames(dreq.past_frames,
                                                       dreq.future_frames);

      if (dplan.base.valid && dplan.use_iep2) {
         /* 过去帧取数组最后一项、将来帧取第一项：两个视图按起点读
          * 输入视图的同一做法读成公共层的输入读数。 */
         VideoCoreVpInput pin, fin, iep2_in;
         const D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW *h_past =
            (dreq.past_frames > dplan.past_index) ?
               &pStreams[i].pPastSurfaces[dplan.past_index] : NULL;
         const D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW *h_future =
            (dreq.future_frames > dplan.future_index) ?
               &pStreams[i].pFutureSurfaces[dplan.future_index] : NULL;
         if (!DeintReadRefView(vid, h_past, want_hw, &pin) ||
             !DeintReadRefView(vid, h_future, want_hw, &fin)) {
            /* 参考帧视图读不出来（调用方给的数组与计数对不上）：按取不到参考帧
             * 退返回 bob，跳过 IEP2 作业。 */
            if (VideoProcessorLogDeintOnce(hProcessor.pDrvPrivate,
                                           kVideoProcessorDeintLogRefsMissing)) {
               DebugPrintf("video: deint fallback stream=%u reason=refs-missing "
                           "field=pPastSurfaces/pFutureSurfaces past=%u future=%u "
                           "past-index=%u future-index=%u (a reference view could "
                           "not be read as an input)\n", (unsigned)i,
                           (unsigned)dreq.past_frames,
                           (unsigned)dreq.future_frames,
                           (unsigned)dplan.past_index,
                           (unsigned)dplan.future_index);
            }
            layer_extra = 0u;
         } else {
            struct VideoCoreDeintSession **slot =
               VideoProcessorDeintSlot(hProcessor.pDrvPrivate, i);
            if (iep2_ctx == NULL)
               iep2_ctx =
                  VideoVpHwCtx(vid, d3d10umd_vidcaps::VIDEO_UNIT_IEP2);
            VideoCoreDeintOps ops = *DeintOps();
            DeintResultClosure closure = { vid, iep2_ctx,
                                           iep2_ctx != NULL ? iep2_ctx->dev : NULL };
            ops.result_ctx = &closure;
            const VideoCoreLostSink lost_sink = VideoSubmitLostSink(pDevice);
            iep2_in = vin;
            VideoCoreDeintArgs da;
            memset(&da, 0, sizeof da);
            da.pipe = pipe;
            da.dev = iep2_ctx != NULL ? iep2_ctx->dev : NULL;
            da.ctx = iep2_ctx;
            da.d = &vid->deint;
            da.slot = slot;
            da.plan = &dplan;
            da.cur = &vin;
            da.past = &pin;
            da.future = &fin;
            da.output_index = pStreams[i].OutputIndex;
            da.stream = i;
            da.lost = &lost_sink;
            da.ops = &ops;
            switch (VideoCoreDeintRun(&da, &iep2_in)) {
            case VIDEO_DEINT_DONE:
               /* 这一路的输入换成 IEP2 输出的那一帧：逐行、输出帧号 0、参考帧 0。
                * 状态也按逐行交给逐层准备（见上面 prog_ss 的说明），否则它会把
                * 已经逐行的输出再按场取一遍。 */
               vin = iep2_in;
               prog_ss[i] = st->streams[i];
               prog_ss[i].frame_format = (uint32_t)kFrameFormatProgressive;
               layer_ss = &prog_ss[i];
               layer_index = 0u;
               layer_extra = 0u;
               break;
            case VIDEO_DEINT_BOB:
               /* 作业没成：执行层已写原因并计退回，这一帧按 bob 画。 */
               layer_extra = 0u;
               break;
            case VIDEO_DEINT_LOST:
            default:
               /* 设备丢失已由上报口报过：交 DXGI_ERROR_DEVICE_REMOVED（E_FAIL 在
                * 运行时看来只是这一次入口失败，见 Video.h 的 VideoFailureResult）。 */
               return VideoFailureResult(pDevice->DeviceLost, E_FAIL);
            }
         }
      } else if (dplan.base.valid && dplan.fallback != kFallbackNone) {
         BltLogDeintFallback(hProcessor.pDrvPrivate, i, dplan.fallback, dreq);
         layer_extra = 0u;
      }

      VideoCoreVpLayerArgs args;
      args.in = &vin;
      args.ss = layer_ss;
      args.index = i;
      args.output = &st->output;
      args.out_format = out_format;
      args.out_width = out_width;
      args.out_height = out_height;
      args.output_index = layer_index;
      args.extra_frames = layer_extra;
      args.opaque = false;
      uint32_t status = 0;
      const enum VideoCoreVpLayerVerdict verdict =
         VideoCoreVpPrepareLayer(&args, &layers[enabled], &status,
                                 &VideoCoreVpCounter);
      if (verdict == VIDEO_VP_LAYER_SKIP)
         continue;
      if (verdict != VIDEO_VP_LAYER_DRAW) {
         BltLogLayerReject(verdict, status, i, st->streams[i], vin, out_width,
                           out_height, pStreams[i]);
         return E_INVALIDARG;
      }
      enabled++;
   }

   /* alpha 填充与指定流：SOURCE_STREAM 的流号按状态数组的 8 项取，不是
    * 本次调用的流数，也不是启用流的序号。 */
   const AlphaPlan alpha_plan = ResolveAlphaFill(st->output, st->streams);
   if (!alpha_plan.valid) {
      if (d3d10umd_log_slot(&VideoCoreVpCounter.reject_alpha_fill)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=output "
                     "field=AlphaFillMode/AlphaFillStream value=%u/%u streams=%u "
                     "status=%u\n", (unsigned)st->output.alpha_fill_mode,
                     (unsigned)st->output.alpha_fill_stream, (unsigned)enabled,
                     (unsigned)alpha_plan.status);
      }
      return E_INVALIDARG;
   }

   /* NV12 输出没有 alpha 通道。要写的 alpha 小于 1.0 时这一项没有生效，写
    * 一次模式与取值；要写 1.0（缺省的 OPAQUE 即是）时结果与要求相同，不计。 */
   if (AlphaFillNotApplied(alpha_plan, !out_yuv) &&
       d3d10umd_log_slot(&VideoCoreVpCounter.not_applied_alpha_fill)) {
      DebugPrintf("video: VideoProcessorBlt NOT-APPLIED object=output "
                  "field=AlphaFillMode value=%u stream=%u alpha=%f (an NV12 "
                  "output has no alpha channel)\n", (unsigned)alpha_plan.mode,
                  (unsigned)alpha_plan.stream_index, (double)alpha_plan.alpha);
   }

   VideoCoreVpBltDesc desc;
   memset(&desc, 0, sizeof desc);
   desc.output = &st->output;
   desc.alpha_fill = &alpha_plan;
   desc.background = ResolveBackgroundColor(st->output);
   desc.out_format = out_format;
   desc.out_width = out_width;
   desc.out_height = out_height;
   desc.out_surfaces = out_surfaces;
   desc.target = target.rect;
   desc.layers = layers;
   desc.layer_count = enabled;
   desc.out_hw = out_hw;

   /* 视频处理硬件：判定通过时交 RGA3，这一次不再建合成器、不在 GPU 上画。绑定里
    * 的三项读数分开给：开关与节点是判定第 1 步的日志要的（不通过时原因 switch 或
    * no-node），上下文只在路径可能交硬件时取。设备丢失已按解码的规则上报，本入口
    * 按 Video.h 的 VideoFailureResult 交 DXGI_ERROR_DEVICE_REMOVED。 */
   const VideoCoreLostSink lost_sink = VideoSubmitLostSink(pDevice);
   VideoCoreVpHwBind hw_bind;
   hw_bind.pipe = pipe;
   hw_bind.ctx = hw_ready ? VideoVpHwCtx(vid, d3d10umd_vidcaps::VIDEO_UNIT_RGA3)
                          : NULL;
   hw_bind.dev = hw_bind.ctx != NULL ? hw_bind.ctx->dev : NULL;
   hw_bind.disabled = &vid->vp_hw_disabled;
   hw_bind.allowed =
      d3d10umd_vidcaps::VpHwAllowed(vid->vp_hw_kind, vid->vp_hw_value);
   hw_bind.node =
      vid->adapter != NULL && vid->adapter->video_nodes_read &&
      vid->adapter->video_node_ordinal[d3d10umd_vidcaps::VIDEO_UNIT_RGA3 - 1] != 0;
   hw_bind.counters = &VideoCoreVpCounter;
   hw_bind.lost = &lost_sink;

   switch (VideoCoreVpHwBlt(&hw_bind, &desc)) {
   case VIDEO_VP_HW_HANDLED:
      return S_OK;
   case VIDEO_VP_HW_LOST:
      /* 设备丢失已由上报口报过：按 Video.h 的 VideoFailureResult 交设备移除码。 */
      return VideoFailureResult(pDevice->DeviceLost, E_FAIL);
   default:
      break;
   }

   if (!VideoCoreVpEnsureCompositor(pipe, &VideoCoreVpCounter, &vid->vp_compositor))
      return E_FAIL;

   switch (VideoCoreVpBlt(pipe, vid->vp_compositor, &desc)) {
   case VIDEO_VP_BLT_OK:
      return S_OK;
   case VIDEO_VP_BLT_INVALID:
      return E_INVALIDARG;
   default:
      return E_FAIL;
   }
}

/* 拆合成器：DestroyVideoDevice 在拆视频上下文之后、释放 VideoDevice 之前调。
 * 合成器的对象都在设备的 pipe 上建，拆的动作在公共层。 */
void
VideoVpDestroyCompositor(VideoDevice *vid)
{
   if (vid == NULL || vid->vp_compositor == NULL)
      return;

   VideoCoreVpDestroyCompositor(vid->pipe, &vid->vp_compositor);
}

void
VideoVpLogBltTotals(void)
{
   VideoCoreVpLogTotals(&VideoCoreVpCounter);
}
