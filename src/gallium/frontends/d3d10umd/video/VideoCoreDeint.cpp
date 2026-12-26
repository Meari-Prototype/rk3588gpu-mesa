/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreDeint.cpp --
 *     IEP2 去隔行执行层的实现（接口与入参口径见 VideoCoreDeint.h）。
 *
 *    一次运行分十一步（头注列了次序）：上下文与输入核对、会话的建与换、复用判定、
 *    反馈取数、写表、3D → IEP2 的等待、提交、三帧输入的跟踪、IEP2 → 3D 的等待、
 *    换成输出帧。任何一步失败都退返回 bob 并写一行原因，只有跨上下文等待与提交的
 *    设备丢失照起点上报。复用判定、反馈、备作业与写表、用户序号、提交后的记账与
 *    失败作废是 vcore 的 vcore_iep2_runner（与 D3D12 共用），本文件做它的四个回调
 *    （输出地址、结果读回、用户序号、等待与提交）与前后两段。
 *
 *    缓冲的寿命：会话的四块分配在建会话时映射、在会话销毁（尺寸变化、处理器与设备
 *    拆除）时先 CPU 等该会话最后一个作业与最后一个读输出的作业，再解映射与释放。
 *    理由是视频单元只认 32 位地址、提交没有分配列表，系统不知道作业还在访问哪块
 *    分配：早解映射会造成视频 IOMMU 页错误，早释放会让硬件写进已归还的内存。
 *
 *    平台调用经一张表（VideoCoreDeintOps）进来：内置的一份就是同名的公共入口，单测
 *    换一张记账的表，不需要硬件。表里的结果读回口（Escape 0xE0C）没有内置实现——
 *    那个 Escape 走运行时的设备回调，句柄在 D3D 入口一侧。
 * 文档：VID-D11V-VP
 */

#include "Debug.h"

#include "VideoCoreDeint.h"
#include "VideoCore.h"
#include "VideoCoreVp.h"
#include "VideoFormatLayout.h"
#include "VideoKmod.h"

#include "frontend/winsys_handle.h"
#include "drm-uapi/drm_fourcc.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/u_inlines.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_vidvp;

#ifdef D3D10UMD_HAVE_VCODEC

/* ---- 平台调用：内置的一份 ---- */

/* 除结果读回口外都直接指向同名公共入口（VideoCore.h、VideoKmod.h、
 * gallium/drivers/panfrost/pan_wddm_video.h）。结果读回口为空：0xE0C 的入口在
 * D3D 一侧的运行时通道上，由入口按自己的设备填（D3D11 的 pfnEscapeCb、D3D9 的
 * D3DKMTEscape）。 */
static const struct VideoCoreDeintOps deint_builtin_ops = {
   VideoCoreAllocAndMap,
   VideoCoreReleaseBuffer,
   panfrost_wddm_video_resource_written,
   VideoCoreSyncBeforeDecode,
   pan_wddm_fence_read,
   pan_wddm_kmod_video_submit,
   VideoCoreSyncAfterSubmit,
   VideoCoreCpuWait,
   NULL,
   NULL,
};

static const struct VideoCoreDeintOps *
DeintOpsOf(const struct VideoCoreDeintOps *ops)
{
   return ops != NULL ? ops : &deint_builtin_ops;
}

/* ---- 日志 ---- */

/* 一次退返回 bob：本设备的退回计数与该原因的次数各加一，原因第一次出现时写一行。
 * tail 写出对象、字段与取值（各调用点自己拼）。 */
static void
DeintFallback(struct VideoCoreDeintDev *d, uint32_t stream, uint32_t kind,
              const char *tail)
{
   if (d == NULL)
      return;

   d->bob++;
   d->reason[kind].n++;
   if (d->reason[kind].logged)
      return;
   d->reason[kind].logged = true;
   DebugPrintf("video: deint fallback stream=%u reason=%s %s\n", (unsigned)stream,
               VideoCoreDeintReasonText(kind), tail);
}

/* 设备丢失：经入口给的上报口报一次（没有上报口时只计数），不写这个弹出路径的
 * 原因行——丢失的原因由上报口与解码/视频处理的上层日志写出。 */
static void
DeintLost(struct VideoCoreDeintDev *d, const VideoCoreLostSink *lost,
          uint64_t fence_value, uint32_t nt, const char *why)
{
   if (d != NULL)
      d->lost++;
   if (lost != NULL && lost->report != NULL)
      lost->report(lost->ctx, fence_value, nt, why);
}

/* ---- 会话的缓冲 ---- */

/* 一个平面在分配里的别名：按平面偏移、行距与层距填 winsys_handle，经
 * resource_from_handle 的显式层距路线导入（与 VideoResource.cpp 的
 * video_import_alias 同一做法、同一组字段）。alloc_size 传布局的总大小：分配至少
 * 有这么大，导入侧的"平面不越出分配"核对因此成立。owned 传 0：这块分配归本会话
 * 自持的那份资源，别名的最后一次释放只关引用。 */
static struct pipe_resource *
DeintImportAlias(struct pipe_screen *screen, enum pipe_format format,
                 uint32_t width, uint32_t height, uint64_t offset,
                 uint64_t stride, const struct VfmtLayout *layout,
                 uint64_t alloc_size, uint32_t alloc)
{
   struct winsys_handle wh;
   struct pipe_resource tmpl;

   if (screen == NULL || screen->resource_from_handle == NULL)
      return NULL;

   memset(&tmpl, 0, sizeof tmpl);
   tmpl.target = PIPE_TEXTURE_2D;
   tmpl.format = format;
   tmpl.width0 = width;
   tmpl.height0 = height;
   tmpl.depth0 = 1;
   tmpl.array_size = 1;
   tmpl.last_level = 0;
   tmpl.nr_samples = 1;
   tmpl.nr_storage_samples = 1;
   tmpl.bind = PIPE_BIND_SAMPLER_VIEW;
   tmpl.usage = PIPE_USAGE_DEFAULT;

   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)alloc;
   wh.stride = (unsigned)stride;
   wh.offset = (unsigned)offset;
   wh.array_stride = (unsigned)layout->array_stride;
   wh.size = alloc_size;
   wh.modifier = DRM_FORMAT_MOD_LINEAR;
   wh.wddm_owned = 0u;

   return screen->resource_from_handle(screen, &tmpl, &wh, PIPE_USAGE_DEFAULT);
}

/* 放会话来建起来的一切（等候之后调，或建会话失败时调）：分量视图、两帧的四个
 * 别名，再按分配解映射与放四块 BO。分配没有建起来的那几项为空，跳过。 */
static void
DeintSessionFreeBuffers(struct pipe_context *pipe,
                        const struct VideoCoreDeintOps *ops,
                        struct VideoCoreDeintSession *s)
{
   const struct pan_wddm_kmod_video_cmdbuf *cb = s->ctx != NULL ? &s->ctx->cmdbuf : NULL;

   for (uint32_t f = 0; f < 2u; f++)
      VideoCoreVpChannelsRelease(pipe, &s->out_channels[f]);
   for (uint32_t f = 0; f < 2u; f++) {
      for (uint32_t p = 0; p < 2u; p++)
         pipe_resource_reference(&s->out_alias[f][p], NULL);
   }

   if (s->ctx == NULL)
      return;
   if (s->out_res != NULL)
      ops->release(s->ctx->dev, cb, 0, &s->out_res, &s->out_va, s->out_size);
   if (s->roi_res != NULL)
      ops->release(s->ctx->dev, cb, 0, &s->roi_res, &s->roi_va, s->roi_bytes);
   if (s->mv_res != NULL)
      ops->release(s->ctx->dev, cb, 0, &s->mv_res, &s->mv_va, s->mv_bytes);
   if (s->md_res != NULL)
      ops->release(s->ctx->dev, cb, 0, &s->md_res, &s->md_va, s->md_bytes);
}

/* 运动检测（MD）、运动矢量（MV）与 ROI 三块缓冲建后各清零一次。三块都既是 IEP2
 * 的源也是目标：MD 与 MV 跨帧保留，每个作业读上一作业写下的值；ROI 按 120 × 272
 * 的块读写。第一次作业读到的必须是 0，不能是上一次分配留下的内容。厂商 MPP 分配
 * 这两块之后不清零 [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2.c:189-208]，靠的是
 * Linux 新分配的 dma-buf 页已经清零 [推断]；本驱动的视频缓冲分配不保证清零。
 * 经 3D 上下文的一次 CPU 映射写；写在上传路径上，提交之前的 3D → IEP2 等待会等它
 * 落进分配。
 * 映射框必须给出：gallium 的 buffer_map 不接受空框（panfrost 的 panfrost_ptr_map
 * 直接读 box->x 与 box->width），框为 [0, bytes) 一行一层。 */
static bool
DeintZeroBuffer(struct pipe_context *pipe, struct pipe_resource *res,
                uint64_t bytes)
{
   struct pipe_transfer *t = NULL;
   struct pipe_box box;
   void *p;

   if (pipe == NULL || pipe->buffer_map == NULL || res == NULL)
      return false;
   memset(&box, 0, sizeof box);
   box.width = (int)bytes;
   box.height = 1;
   box.depth = 1;
   p = pipe->buffer_map(pipe, res, 0, PIPE_MAP_WRITE, &box, &t);
   if (p == NULL)
      return false;
   memset(p, 0, (size_t)bytes);
   pipe->buffer_unmap(pipe, t);
   return true;
}

/* 建一路会话：NV12 的两帧输出（一块分配、层距取布局）、两帧的四个平面别名与两组
 * 分量视图、三块自管缓冲与它们的清零、会话初始化。失败时已建的部分全部放掉、写一行
 * 原因并返回 NULL，调用方按 bob 画。 */
static struct VideoCoreDeintSession *
DeintSessionCreate(const struct VideoCoreDeintArgs *a,
                   const struct VideoCoreDeintOps *ops, uint32_t width,
                   uint32_t height, uint32_t src_stride)
{
   struct VideoCoreDeintDev *d = a->d;
   struct VideoCoreDeintSession *s;
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   char tail[160];

   if (info == NULL || a->pipe == NULL || a->pipe->screen == NULL)
      return NULL;

   s = (struct VideoCoreDeintSession *)calloc(1, sizeof *s);
   if (s == NULL)
      return NULL;
   s->ctx = a->ctx;
   s->width = width;
   s->height = height;
   s->md_bytes = IEP2_MD_BYTES;
   s->mv_bytes = IEP2_MV_BYTES;
   s->roi_bytes = IEP2_ROI_BYTES;

   /* 两帧输出的布局：按 NV12 的公式（行距按 256 取整、色度偏移按对齐高度），层数
    * 2 使层距等于一帧的层大小。本驱动自己的输出缓冲没有解码用途，对齐高度先取
    * 公式给的 Height；IEP2 按 16×4 的块读写，对齐高度不足 4 行对齐时按 4 行重排一次
    * （公式仍只有 vfmtFillLayout 一处）。 */
   vfmtComputeLayout(info, width, height, 2u, 0, &s->out_layout);
   const uint32_t need_height = (height + 3u) & ~3u;
   if (s->out_layout.aligned_height < need_height)
      vfmtFillLayout(info, s->out_layout.row_pitch, need_height, 0, 2u,
                     &s->out_layout);

   const struct pan_wddm_kmod_video_cmdbuf *cb = &a->ctx->cmdbuf;
   const uint64_t dst_stride = s->out_layout.row_pitch;

   /* 三块自管缓冲。 */
{
   struct pipe_resource **res[3] = { &s->md_res, &s->mv_res, &s->roi_res };
   uint32_t *alloc[3] = { &s->md_alloc, &s->mv_alloc, &s->roi_alloc };
   uint64_t *va[3] = { &s->md_va, &s->mv_va, &s->roi_va };
   uint64_t bytes[3] = { s->md_bytes, s->mv_bytes, s->roi_bytes };
   static const char *const name[3] = { "md", "mv", "roi" };

   for (uint32_t i = 0; i < 3u; i++) {
      const int ret = ops->alloc_map(a->pipe->screen, a->ctx->dev, cb, bytes[i],
                                     res[i], alloc[i], NULL, va[i]);
      if (ret != 0) {
         snprintf(tail, sizeof tail,
                  "field=alloc block=%s value=%d bytes=%llu", name[i], ret,
                  (unsigned long long)bytes[i]);
         DeintFallback(d, a->stream, VIDEO_DEINT_ALLOC, tail);
         DeintSessionFreeBuffers(a->pipe, ops, s);
         free(s);
         return NULL;
      }
   }

   for (uint32_t i = 0; i < 3u; i++) {
      if (!DeintZeroBuffer(a->pipe, *res[i], bytes[i])) {
         snprintf(tail, sizeof tail,
                  "field=alloc block=%s value=map-failed bytes=%llu", name[i],
                  (unsigned long long)bytes[i]);
         DeintFallback(d, a->stream, VIDEO_DEINT_ALLOC, tail);
         DeintSessionFreeBuffers(a->pipe, ops, s);
         free(s);
         return NULL;
      }
   }
}

   /* 两帧输出：一块分配装两帧。 */
   s->out_size = s->out_layout.total_size;
   const int out_ret = ops->alloc_map(a->pipe->screen, a->ctx->dev, cb,
                                      s->out_size, &s->out_res, &s->out_alloc,
                                      NULL, &s->out_va);
   if (out_ret != 0) {
      snprintf(tail, sizeof tail,
               "field=alloc frame=output value=%d bytes=%llu", out_ret,
               (unsigned long long)s->out_size);
      DeintFallback(d, a->stream, VIDEO_DEINT_ALLOC, tail);
      DeintSessionFreeBuffers(a->pipe, ops, s);
      free(s);
      return NULL;
   }

   /* 两帧的亮度、色度四个别名：偏移 = 平面偏移 + 帧号 × 层距。 */
   for (uint32_t f = 0; f < 2u; f++) {
      for (uint32_t p = 0; p < 2u; p++) {
         uint32_t pw = 0, ph = 0;
         const uint64_t offset = s->out_layout.plane_offset[p] +
                                 (uint64_t)f * s->out_layout.array_stride;

         if (!vfmtPlaneExtent(info, width, height, p, &pw, &ph))
            pw = ph = 0;
         s->out_alias[f][p] =
            DeintImportAlias(a->pipe->screen,
                             p == 0u ? PIPE_FORMAT_R8_UNORM
                                     : PIPE_FORMAT_R8G8_UNORM,
                             pw, ph, offset, s->out_layout.row_pitch,
                             &s->out_layout, s->out_layout.total_size,
                             s->out_alloc);
         if (s->out_alias[f][p] == NULL) {
            snprintf(tail, sizeof tail,
                     "field=import frame=%u plane=%u value=NULL w=%u h=%u "
                     "offset=%llu stride=%llu alloc=0x%x",
                     (unsigned)f, (unsigned)p, (unsigned)pw, (unsigned)ph,
                     (unsigned long long)offset,
                     (unsigned long long)s->out_layout.row_pitch,
                     (unsigned)s->out_alloc);
            DeintFallback(d, a->stream, VIDEO_DEINT_IMPORT, tail);
            DeintSessionFreeBuffers(a->pipe, ops, s);
            free(s);
            return NULL;
         }
      }
   }

   /* 每帧的三张分量视图：给 3D 的合成器按 NV12 取样。 */
   for (uint32_t f = 0; f < 2u; f++) {
      struct pipe_resource *const planes[2] = { s->out_alias[f][0],
                                                s->out_alias[f][1] };
      uint32_t failed = 0;
      if (VideoCoreVpChannelsCreate(a->pipe, (uint32_t)DxgiNv12, planes, 0, 0,
                                    &s->out_channels[f], &failed) !=
          VIDEO_VP_CHANNELS_OK) {
         snprintf(tail, sizeof tail, "field=channels frame=%u value=%u",
                  (unsigned)f, (unsigned)failed);
         DeintFallback(d, a->stream, VIDEO_DEINT_CHANNELS, tail);
         DeintSessionFreeBuffers(a->pipe, ops, s);
         free(s);
         return NULL;
      }
   }

   /* 两帧在 IEP2 与 RGA3 两侧的读数：32 位地址取布局的平面偏移与层距，res 为空
    * （这两帧不是 D3D 资源）、跟踪槽是会话自有的那份。 */
   for (uint32_t f = 0; f < 2u; f++) {
      if (!VideoVpHwSurfaceFromLayout(&s->out_layout, s->out_va, f,
                                      &s->out_hw[f])) {
         snprintf(tail, sizeof tail, "field=import frame=%u value=0x%llX",
                  (unsigned)f, (unsigned long long)s->out_va);
         DeintFallback(d, a->stream, VIDEO_DEINT_IMPORT, tail);
         DeintSessionFreeBuffers(a->pipe, ops, s);
         free(s);
         return NULL;
      }
      s->out_hw[f].res = NULL;
      s->out_hw[f].use = &s->use;
      s->out_hw[f].why = VIDEO_VP_HW_SURF_OK;
   }

   vcore_iep2_runner_init(&s->runner, width, height, src_stride,
                          (uint32_t)dst_stride);
   return s;
}

/* ---- 三帧输入的核对 ---- */

/* 一帧输入的核对。返回 0 通过；回非 0 时 *kind 与 tail 写出原因。三项约束分开写：
 *   · 地址：入口按 R5 映射，取不到地址或不是线性时这一帧交不了 IEP2；
 *   · 尺寸与行距：I5O2 的五场按同一尺寸、同一行距读，三帧不一致时写表里的一个字
 *     描述不了，硬跑会读错行；
 *   · 对齐高度：硬件按 16×4 的块读写，对齐高度不足 4 行对齐时最后一块会跨进色度
 *     平面的起点。 */
static int
DeintCheckInput(const struct VideoCoreVpInput *in, const char *role,
                const struct VideoCoreVpInput *cur, uint32_t *kind, char *tail,
                size_t tail_size)
{
   const uint32_t need_height = (in->height + 3u) & ~3u;

   if (!in->hw.valid || !in->hw.linear || in->hw.va_y == 0) {
      *kind = VIDEO_DEINT_INPUT_VA;
      snprintf(tail, tail_size,
               "field=input-va frame=%s value=%u linear=%d va=0x%x", role,
               (unsigned)in->hw.valid, (int)in->hw.linear,
               (unsigned)in->hw.va_y);
      return -1;
   }
   if (in->width != cur->width || in->height != cur->height ||
       in->hw.stride != cur->hw.stride) {
      *kind = VIDEO_DEINT_INPUT_SIZE;
      snprintf(tail, tail_size,
               "field=input-size frame=%s value=%ux%u stride=%u cur=%ux%u "
               "stride=%u", role, (unsigned)in->width, (unsigned)in->height,
               (unsigned)in->hw.stride, (unsigned)cur->width,
               (unsigned)cur->height, (unsigned)cur->hw.stride);
      return -1;
   }
   if (in->hw.aligned_height < need_height) {
      *kind = VIDEO_DEINT_INPUT_ALIGN;
      snprintf(tail, tail_size,
               "field=input-align frame=%s value=%u need=%u height=%u", role,
               (unsigned)in->hw.aligned_height, (unsigned)need_height,
               (unsigned)in->height);
      return -1;
   }
   return 0;
}

/* ---- 输出帧 ---- */

/* 把 *io_in 换成会话的第 use_dst 帧输出：NV12、宽高同输入、分量视图与表面读数取
 * 该帧，hw 的 use 指向会话的跟踪槽（RGA3 读它时按它记作业，会话销毁时也按它等）。 */
static void
DeintOutput(struct VideoCoreDeintSession *s, uint32_t use_dst,
            struct VideoCoreVpInput *io_in)
{
   io_in->format = (uint32_t)DxgiNv12;
   io_in->width = s->width;
   io_in->height = s->height;
   io_in->channels = &s->out_channels[use_dst];
   io_in->hw = s->out_hw[use_dst];
   io_in->hw.res = NULL;
   io_in->hw.use = &s->use;
}

/* ---- 编排的四个回调 ---- */

/* 一次运行交给 vcore 编排的上下文：入参、平台表、设备状态、单元 8 的上下文、会话
 * 与提交回调写原因行用的尾巴缓冲。 */
struct DeintRunCtx
{
   const struct VideoCoreDeintArgs *a;
   const struct VideoCoreDeintOps *ops;
   struct VideoCoreDeintDev *d;
   struct VideoNodeCtx *ctx;
   struct VideoCoreDeintSession *s;
   char tail[192];
};

/* 会话自有的两帧输出与三块缓冲：32 位地址取建会话时映射好的那份。输出行距沿用
 * 会话初始化时的布局行距（填 0）。 */
static bool
DeintRunOutputs(void *opaque, struct vcore_iep2_outputs *out)
{
   const struct DeintRunCtx *rc = (const struct DeintRunCtx *)opaque;
   const struct VideoCoreDeintSession *s = rc->s;

   out->top_y = s->out_hw[0].va_y;
   out->top_c = s->out_hw[0].va_c;
   out->bot_y = s->out_hw[1].va_y;
   out->bot_c = s->out_hw[1].va_c;
   out->md = (uint32_t)s->md_va;
   out->mv = (uint32_t)s->mv_va;
   out->roi = (uint32_t)s->roi_va;
   out->dst_stride = 0u;
   return true;
}

/* 按用户序号非阻塞地取一项结果：平台表的结果读回口（Escape 0xE0C，由入口填）；
 * 没有读回口时按取不到。 */
static bool
DeintRunResultRead(void *opaque, uint64_t user_seq, struct iep2_result *out)
{
   const struct DeintRunCtx *rc = (const struct DeintRunCtx *)opaque;
   const struct VideoCoreDeintOps *ops = rc->ops;

   return ops->result_read != NULL
             ? ops->result_read(ops->result_ctx, user_seq, out)
             : false;
}

/* 用户序号每设备连续分配：0xE0C 按（上下文，序号）取结果，两路输入共用一个
 * 上下文时不能重号。 */
static uint64_t
DeintRunNextUserSeq(void *opaque)
{
   struct DeintRunCtx *rc = (struct DeintRunCtx *)opaque;
   struct VideoCoreDeintDev *d = rc->d;

   const uint64_t user_seq = d->next_user_seq != 0 ? d->next_user_seq : 1u;
   d->next_user_seq = user_seq + 1u;
   return user_seq;
}

/* 提交回调（第 7～10 步）：3D → IEP2 与其它视频上下文 → IEP2 的等待、提交、三帧
 * 与输出的跟踪、IEP2 → 3D 的等待。退回 bob 的原因行与设备丢失的上报在这里写；
 * 作业交给内核之后置 *out_submitted，编排据此记下它的两个序号。 */
static enum vcore_iep2_result
DeintRunSubmit(void *opaque, const RKG_VID_SUB_ENC_PRIV *priv,
               uint64_t user_seq, bool *out_submitted)
{
   struct DeintRunCtx *rc = (struct DeintRunCtx *)opaque;
   const struct VideoCoreDeintArgs *a = rc->a;
   const struct VideoCoreDeintOps *ops = rc->ops;
   struct VideoCoreDeintDev *d = rc->d;
   struct VideoNodeCtx *ctx = rc->ctx;
   struct VideoCoreDeintSession *s = rc->s;
   char *tail = rc->tail;

   /* 7. 3D → IEP2：只填提交绑定里与等待有关的两组字段（与 RGA3 执行层同一写法）。 */
   d3d10umd_viddec::SubmitBindings b;
   memset(&b, 0, sizeof b);
   b.kmod_dev = ctx->dev;
   b.hcontext = ctx->hcontext;
   b.cmd_buf_va = ctx->cmdbuf.gpu_va;
   b.cmd_buf_bytes = ctx->cmdbuf.size;
   b.video_fence = &ctx->fence;
   b.last_submitted = &ctx->fence_value;

   const VideoSubmitOutcome before = ops->sync_before(a->pipe, &b, a->lost);
   if (before == VIDEO_SUBMIT_DEVICE_LOST) {
      DeintLost(d, a->lost, ops->fence_read(&ctx->fence), 0u, "iep2-3D->iep2");
      return VCORE_IEP2_LOST;
   }
   if (before != VIDEO_SUBMIT_OK) {
      snprintf(tail, sizeof rc->tail, "field=3D->iep2 value=%s",
               "the 3D submissions are not known done");
      DeintFallback(d, a->stream, VIDEO_DEINT_SYNC_BEFORE, tail);
      return VCORE_IEP2_BOB;
   }

   /* 7b. 其它视频上下文 → IEP2：两帧输出上一次由另一个视频上下文的作业读过（RGA3
    * 把它拷进输出视图），本作业要改写它们，先 CPU 等那个作业。各视频单元各占一个
    * 节点，节点之间不按提交次序执行；3D 的读者已由上一步的等待覆盖。 */
   if (VideoVpHwWaitNeeded(&s->use) && s->use.ctx != ctx &&
       ops->fence_read(&s->use.ctx->fence) < s->use.fence) {
      const int wr = ops->cpu_wait(s->use.ctx->dev, &s->use.ctx->fence,
                                   s->use.fence, a->lost, "video->iep2");
      if (wr == -ENODEV) {
         DeintLost(d, a->lost, s->use.fence, 0u, "iep2-video->iep2");
         return VCORE_IEP2_LOST;
      }
      if (wr != 0) {
         snprintf(tail, sizeof rc->tail, "field=video->iep2 value=%llu ret=%d",
                  (unsigned long long)s->use.fence, wr);
         DeintFallback(d, a->stream, VIDEO_DEINT_SYNC_BEFORE, tail);
         return VCORE_IEP2_BOB;
      }
   }

   /* 8. 提交：栅栏基值接在"已完成值"与"已提交最高值"中较大的一个之后；读到饱和值
    * 即上一个作业里设备已丢失，不再提交。失败的分类同 RGA3 的四个条件。 */
   const uint64_t completed = ops->fence_read(&ctx->fence);
   if (completed == UINT64_MAX) {
      DeintLost(d, a->lost, completed, 0u, "iep2-video-fence");
      return VCORE_IEP2_LOST;
   }
   const uint64_t base = d3d10umd_viddec::VideoSubmitFenceBase(
      completed, ctx->fence_value);
   if (base == UINT64_MAX) {
      DeintLost(d, a->lost, completed, 0u, "iep2-video-fence");
      return VCORE_IEP2_LOST;
   }

   int32_t nt = 0;
   uint64_t next = 0u;
   const int ret = ops->submit(ctx->dev, ctx->hcontext, ctx->cmdbuf.gpu_va,
                               ctx->cmdbuf.size, priv, (uint32_t)sizeof *priv,
                               &ctx->fence, base, &next, &nt);
   if (ret != 0) {
      const uint64_t after = ops->fence_read(&ctx->fence);
      const bool lost = ret == -ENODEV || nt == (int32_t)0xC01E0200u ||
                        nt == (int32_t)0xC00002B6u || after == UINT64_MAX;

      if (lost) {
         DeintLost(d, a->lost, after, (uint32_t)nt, "iep2-submit");
         return VCORE_IEP2_LOST;
      }
      if (nt != 0)
         snprintf(tail, sizeof rc->tail,
                  "field=submit value=%d NTSTATUS=0x%08lX user-seq=%llu",
                  ret, (unsigned long)(uint32_t)nt,
                  (unsigned long long)user_seq);
      else
         snprintf(tail, sizeof rc->tail,
                  "field=submit value=%d user-seq=%llu (the submit entry refused "
                  "before SubmitCommand)", ret, (unsigned long long)user_seq);
      DeintFallback(d, a->stream, VIDEO_DEINT_SUBMIT, tail);
      return VCORE_IEP2_BOB;
   }
   /* 作业已经交给内核：编排记下它的会话序号与用户序号（下一个作业按它取结果）。 */
   *out_submitted = true;
   ctx->fence_value = next;
   s->last_fence = next;
   d->runs++;

   /* 9. 三帧输入各记一次跟踪：资源销毁与 CPU 取数之前按它等这次作业。 */
   VideoVpHwTrackUse(a->cur->hw.use, ctx, next);
   VideoVpHwTrackUse(a->past->hw.use, ctx, next);
   VideoVpHwTrackUse(a->future->hw.use, ctx, next);
   /* 两帧输出记本作业：交给 RGA3 拷出时，RGA3 的执行层按它在 RGA3 上下文上先等
    * 这次作业（节点之间不按提交次序执行）。 */
   VideoVpHwTrackUse(&s->use, ctx, next);

   /* 10. IEP2 → 3D：在 3D 上下文上 GPU 等本作业的栅栏值；排不上时 CPU 等。两者都
    * 不成立时这一次退返回 bob——输出不能交给 3D 读。 */
   if (a->pipe == NULL || !ops->sync_after(a->pipe, &b, next, a->lost)) {
      const int cr = ops->cpu_wait(ctx->dev, &ctx->fence, next, a->lost,
                                   "iep2->3D");
      if (cr == -ENODEV) {
         DeintLost(d, a->lost, next, 0u, "iep2-video->3D");
         return VCORE_IEP2_LOST;
      }
      if (cr != 0) {
         snprintf(tail, sizeof rc->tail,
                  "field=iep2->3D value=%llu ret=%d fence=0x%llX",
                  (unsigned long long)next, cr,
                  (unsigned long long)next);
         DeintFallback(d, a->stream, VIDEO_DEINT_SYNC_AFTER, tail);
         return VCORE_IEP2_BOB;
      }
   }
   return VCORE_IEP2_DONE;
}

static const struct vcore_iep2_runner_ops deint_runner_ops = {
   DeintRunOutputs,
   DeintRunResultRead,
   DeintRunNextUserSeq,
   DeintRunSubmit,
};

/* ---- 一次运行 ---- */

enum VideoCoreDeintResult
VideoCoreDeintRun(const struct VideoCoreDeintArgs *a,
                  struct VideoCoreVpInput *io_in)
{
   char tail[192];

   if (a == NULL || a->d == NULL || a->slot == NULL || a->plan == NULL ||
       a->cur == NULL || a->past == NULL || a->future == NULL || io_in == NULL)
      return VIDEO_DEINT_BOB;

   const struct VideoCoreDeintOps *ops = DeintOpsOf(a->ops);
   struct VideoCoreDeintDev *d = a->d;
   struct VideoNodeCtx *ctx = a->ctx;
   struct VideoCoreDeintSession *s = *a->slot;
   const uint32_t width = a->cur->width;
   const uint32_t height = a->cur->height;
   const uint32_t src_stride = a->cur->hw.stride;

   /* 1. 单元 8 的上下文：没有上下文就没有可提交的节点，也没有可映射的分页队列。 */
   if (ctx == NULL || ctx->hcontext == 0 || ctx->cmdbuf.gpu_va == 0) {
      snprintf(tail, sizeof tail,
               "field=iep2-context value=0 ctx=%p hcontext=0x%llX cmd=0x%llX",
               (void *)ctx, ctx != NULL ? (unsigned long long)ctx->hcontext : 0ull,
               ctx != NULL ? (unsigned long long)ctx->cmdbuf.gpu_va : 0ull);
      DeintFallback(d, a->stream, VIDEO_DEINT_NO_CONTEXT, tail);
      return VIDEO_DEINT_BOB;
   }

   /* 2. 会话：尺寸与源行距变了时先拆旧的（拆之前 CPU 等它最后一个作业），再建。 */
   if (s != NULL && !vcore_iep2_runner_matches(&s->runner, width, height, src_stride)) {
      VideoCoreDeintSessionDestroy(a->pipe, a->lost, ops, a->slot);
      s = NULL;
   }
   if (s == NULL) {
      s = DeintSessionCreate(a, ops, width, height, src_stride);
      if (s == NULL)
         return VIDEO_DEINT_BOB;
      *a->slot = s;
   }

   /* 4. 三帧输入的核对：结论交给编排。编排先做复用判定（复用不读输入），只有不复用
    * 时才采纳这个结论；原因行等编排停在核对这一步时再写。 */
   uint32_t kind = 0u;
   const bool inputs_ok =
      DeintCheckInput(a->cur, "cur", a->cur, &kind, tail, sizeof tail) == 0 &&
      DeintCheckInput(a->past, "past", a->cur, &kind, tail, sizeof tail) == 0 &&
      DeintCheckInput(a->future, "future", a->cur, &kind, tail, sizeof tail) == 0;

   /* 3、5、6 与第 8 步之后的记账：vcore 的编排。第 7～10 步是它的提交回调。 */
   struct vcore_iep2_frames frames;
   memset(&frames, 0, sizeof frames);
   frames.cur_y = a->cur->hw.va_y;
   frames.cur_uv = a->cur->hw.va_c;
   frames.nxt_y = a->future->hw.va_y;
   frames.nxt_uv = a->future->hw.va_c;
   frames.pre_y = a->past->hw.va_y;
   frames.pre_uv = a->past->hw.va_c;
   frames.field_order = a->plan->field_order;
   frames.output_index = a->output_index;
   frames.inputs_ok = inputs_ok;

   struct DeintRunCtx rc;
   rc.a = a;
   rc.ops = ops;
   rc.d = d;
   rc.ctx = ctx;
   rc.s = s;
   rc.tail[0] = '\0';

   struct vcore_iep2_run_info info;
   const enum vcore_iep2_result res =
      vcore_iep2_runner_run(&s->runner, &frames, &deint_runner_ops, &rc, &info);

   if (res == VCORE_IEP2_REUSE) {
      /* 第二场读上一次作业已经写出的另一帧，不再提交、不再等待。 */
      d->reuse++;
      DeintOutput(s, info.use_dst, io_in);
      return VIDEO_DEINT_DONE;
   }
   if (res == VCORE_IEP2_LOST)
      return VIDEO_DEINT_LOST;
   if (res != VCORE_IEP2_DONE) {
      /* 退回 bob：复用状态已由编排作废。核对与写表两步的原因在这里写，输出与提交
       * 两步的原因已在回调里写过。 */
      if (info.stage == VCORE_IEP2_STAGE_INPUT) {
         DeintFallback(d, a->stream, kind, tail);
      } else if (info.stage == VCORE_IEP2_STAGE_BUILD) {
         snprintf(tail, sizeof tail,
                  "field=build value=%s %u w=%u h=%u src-stride=%u dst-stride=%u",
                  iep2_build_status_text(info.build), (unsigned)info.build, (unsigned)width,
                  (unsigned)height, (unsigned)src_stride,
                  (unsigned)s->runner.iep2.dst_stride);
         DeintFallback(d, a->stream, VIDEO_DEINT_BUILD, tail);
      }
      return VIDEO_DEINT_BOB;
   }

   /* 两帧输出都按"被外部写过"处理：置有效位、清校验和，此后 3D 取样取回新内容。 */
   for (uint32_t f = 0; f < 2u; f++) {
      for (uint32_t p = 0; p < 2u; p++) {
         if (s->out_alias[f][p] != NULL)
            ops->written(s->out_alias[f][p], 0u);
      }
   }

   /* 11. 换成输出帧。 */
   DeintOutput(s, info.use_dst, io_in);
   return VIDEO_DEINT_DONE;
}

/* ---- 拆会话 ---- */

void
VideoCoreDeintSessionDestroy(struct pipe_context *pipe,
                             const VideoCoreLostSink *lost,
                             const struct VideoCoreDeintOps *ops,
                             struct VideoCoreDeintSession **io)
{
   struct VideoCoreDeintSession *s;
   const struct VideoCoreDeintOps *o = DeintOpsOf(ops);

   if (io == NULL || *io == NULL)
      return;
   s = *io;
   *io = NULL;

   /* 视频单元不再访问这块地址之前不解映射：先等本会话最后一个 IEP2 作业，再等最后
    * 一个读两帧输出的作业（RGA3 按跟踪槽记的）。 */
   if (s->ctx != NULL) {
      if (s->last_fence != 0)
         o->cpu_wait(s->ctx->dev, &s->ctx->fence, s->last_fence, lost,
                     "iep2-session");
      if (VideoVpHwWaitNeeded(&s->use))
         o->cpu_wait(s->use.ctx->dev, &s->use.ctx->fence, s->use.fence, lost,
                     "iep2-output");
   }

   DeintSessionFreeBuffers(pipe, o, s);
   free(s);
}

/* ---- 合计行 ---- */

void
VideoCoreDeintLogTotals(const struct VideoCoreDeintDev *d)
{
   /* 开头先置空串：一个原因都没有（runs=0，例如只建了设备就销毁）时下面
    * 的循环一次不走，合计行的 %s 会把未初始化的栈内容写进日志。 */
   char reasons[256] = "";
   size_t used = 0;

   if (d == NULL)
      return;

   for (uint32_t k = 0; k < (uint32_t)VIDEO_DEINT_REASON_COUNT && used < sizeof reasons;
        k++) {
      if (d->reason[k].n == 0u)
         continue;
      used += (size_t)snprintf(reasons + used, sizeof reasons - used, " %s=%u",
                               VideoCoreDeintReasonText(k), d->reason[k].n);
   }

   DebugPrintf("video: deint totals runs=%u reuse=%u bob=%u lost=%u "
               "user-seq=%llu%s\n", d->runs, d->reuse, d->bob, d->lost,
               (unsigned long long)d->next_user_seq, reasons);
}

#else /* D3D10UMD_HAVE_VCODEC */

/* 纯软件档没有 kmod 的视频入口与视频节点：不建上下文、不交作业。入口在能力判定
 * 里已经看不到 IEP2 单元，走不到这里；两个入口仍给出与有硬件档同一口径的返回。 */
enum VideoCoreDeintResult
VideoCoreDeintRun(const struct VideoCoreDeintArgs *a,
                  struct VideoCoreVpInput *io_in)
{
   (void)a;
   (void)io_in;
   return VIDEO_DEINT_BOB;
}

void
VideoCoreDeintSessionDestroy(struct pipe_context *pipe,
                             const VideoCoreLostSink *lost,
                             const struct VideoCoreDeintOps *ops,
                             struct VideoCoreDeintSession **io)
{
   (void)pipe;
   (void)lost;
   (void)ops;
   if (io != NULL)
      *io = NULL;
}

void
VideoCoreDeintLogTotals(const struct VideoCoreDeintDev *d)
{
   (void)d;
}

#endif /* D3D10UMD_HAVE_VCODEC */
