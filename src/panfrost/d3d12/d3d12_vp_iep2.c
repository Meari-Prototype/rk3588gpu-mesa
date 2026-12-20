/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * IEP2 视频处理器每流会话对象（d3d12_vp_iep2.c）。
 *
 * 每个需要 IEP2 硬件去隔行的输入流在首次用到时按源图宽高建一套会话：嵌入公用层的
 * struct iep2_session 状态机，并附带 5 个内部视频资源——2 张与源图同规格的 NV12
 * 内部输出纹理（双缓冲供单帧复用与前后帧交织使用）与 MD、MV、ROI 三块经映射清零的
 * 内部状态缓冲。尺寸变更时先同步销毁旧会话再重建；处理器销毁时对仍有在途作业的
 * 会话先等 HW_IEP2 作业围栏完成，再销毁全部内部资源。
 *
 * 本文件编进 libd3d12_panvk_dev，以便后续执行路径直接访问 dev->kmod_device /
 * dev->physical_device->kmod.dev 调 K5 与 K6；同时通过队列先拆通知回调防止会话持有的
 * queue->video_group 成为悬空指针。
 *
 * 文档：VID-D12V
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_removed_rules.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_res.h"
#include "d3d12_video_vp.h"
#include "d3d12_vp_hw.h"

#include "lib/kmod/pan_wddm_kmod_video.h"

#include "rockchip/iep2/iep2_regs.h"
#include "rockchip/iep2/iep2_session.h"
#include "rockchip/iep2/iep2_wtab.h"
#include "util/u_atomic.h"

/* 读物理设备的 kmod 一项（struct panvk_physical_device 的 kmod.dev）：
 * panvk_physical_device.h 不定义 PAN_ARCH 就报错。这里取 10，理由与
 * d3d12_video_enc_exec.c 相同：要读的字段在 v10、v12、v13 上相同。 */
#ifndef PAN_ARCH
#define PAN_ARCH 10
#endif

#include "panvk_physical_device.h"

struct d3d12_vp_iep2_session {
   struct iep2_session iep2;
   struct d3d12_device *dev;
   struct d3d12_resource *dst[2];
   struct d3d12_resource *md;
   struct d3d12_resource *mv;
   struct d3d12_resource *roi;
   uint32_t stream;
   SRWLOCK lock;
   SRWLOCK run_lock;
   void *last_group;
   uint64_t last_fence;
   bool queue_gone_registered;
};

/* 视频队列先于处理器销毁时在回调钩子锁下通知全部会话：若正匹配该队列的视频组，
 * 立即置空 last_group 与 last_fence（队列销毁前已经排空并放掉内核组），防止之后
 * 拆会话或拆处理器再去等待悬空的 group 指针。 */
static void
vp_iep2_queue_gone(void *group, void *user)
{
   struct d3d12_vp_iep2_session *session = (struct d3d12_vp_iep2_session *)user;

   if (session == NULL || group == NULL)
      return;

   AcquireSRWLockExclusive(&session->lock);
   if (session->last_group == group) {
      session->last_group = NULL;
      session->last_fence = 0u;
   }
   ReleaseSRWLockExclusive(&session->lock);
}

static void
vp_iep2_session_destroy_resources(struct d3d12_vp_iep2_session *session)
{
   struct d3d12_device *dev = session->dev;
   unsigned i;

   if (dev == NULL)
      return;

   for (i = 0u; i < 2u; i++) {
      d3d12_video_res_destroy_internal(dev, session->dst[i]);
      session->dst[i] = NULL;
   }
   d3d12_video_res_destroy_internal(dev, session->md);
   session->md = NULL;
   d3d12_video_res_destroy_internal(dev, session->mv);
   session->mv = NULL;
   d3d12_video_res_destroy_internal(dev, session->roi);
   session->roi = NULL;
}

static void
vp_iep2_session_wait_inflight(struct d3d12_vp_iep2_session *session)
{
   void *group;
   uint64_t fence;
   HRESULT hr;

   AcquireSRWLockExclusive(&session->lock);
   group = session->last_group;
   fence = session->last_fence;
   session->last_group = NULL;
   session->last_fence = 0u;
   ReleaseSRWLockExclusive(&session->lock);

   if (group == NULL || fence == 0u)
      return;

   if (session->dev == NULL || session->dev->backend == NULL ||
       session->dev->backend->video == NULL ||
       session->dev->backend->video->group_cpu_wait == NULL) {
      d3d12_log_once("d3d12_vp_iep2_session_destroy", "no wait backend",
                     "d3d12: video-hw iep2 session %p stream %u cannot wait "
                     "group=%p HW_IEP2 fence=%llu (missing video wait backend), "
                     "releasing internal resources anyway",
                     (void *)session, (unsigned)session->stream, group,
                     (unsigned long long)fence);
      return;
   }

   hr = session->dev->backend->video->group_cpu_wait(
      group, D3D12_VIDEO_FENCE_JOB_HW_IEP2, fence,
      D3D12_VIDEO_CPU_WAIT_INFINITE);
   if (FAILED(hr)) {
      d3d12_log_once("d3d12_vp_iep2_session_destroy", "wait failed",
                     "d3d12: video-hw iep2 session %p stream %u wait group=%p "
                     "HW_IEP2 fence=%llu failed (HRESULT 0x%08x), releasing "
                     "internal resources anyway",
                     (void *)session, (unsigned)session->stream, group,
                     (unsigned long long)fence, (unsigned)hr);
   }
}

void
d3d12_vp_iep2_session_destroy(struct d3d12_vp_iep2_session *session)
{
   if (session == NULL)
      return;

   /* 先从队列先拆全局链摘除（不持有 session->lock 以避免与回调中的锁序反转）：
    * 注销返回后，绝不会再有或正运行指向该 session 的队列先拆回调。 */
   if (session->queue_gone_registered) {
      d3d12_vp_hw_queue_gone_unregister(vp_iep2_queue_gone, session);
      session->queue_gone_registered = false;
   }

   vp_iep2_session_wait_inflight(session);
   vp_iep2_session_destroy_resources(session);
   free(session);
}

void
d3d12_vp_iep2_proc_destroy(struct d3d12_video_processor *proc)
{
   uint32_t i;

   if (proc == NULL)
      return;

   for (i = 0u; i < D3D12_VIDEO_VP_MAX_STREAMS; i++) {
      if (proc->iep2_sessions[i] != NULL) {
         struct d3d12_vp_iep2_session *session = proc->iep2_sessions[i];

         proc->iep2_sessions[i] = NULL;
         d3d12_vp_iep2_session_destroy(session);
      }
   }
}

struct d3d12_vp_iep2_session *
d3d12_vp_iep2_session_get(struct d3d12_device *dev,
                          struct d3d12_video_processor *proc,
                          uint32_t stream, uint32_t width, uint32_t height)
{
   struct d3d12_vp_iep2_session *cur;
   struct d3d12_vp_iep2_session *session = NULL;
   struct d3d12_video_res_layout layout;
   const char *stage = "args";
   HRESULT hr = E_INVALIDARG;
   unsigned i;

   if (dev == NULL || proc == NULL || stream >= D3D12_VIDEO_VP_MAX_STREAMS ||
       width == 0u || height == 0u || width > IEP2_MAX_WIDTH ||
       height > IEP2_MAX_HEIGHT || (width & 1u) != 0u || (height & 1u) != 0u) {
      d3d12_log_once("d3d12_vp_iep2_session_get", "invalid args",
                     "d3d12: video-hw iep2 session get rejected: proc=%p "
                     "dev=%p stream=%u size=%ux%u, return NULL (HRESULT 0x%08x)",
                     (void *)proc, (void *)dev, (unsigned)stream,
                     (unsigned)width, (unsigned)height, (unsigned)hr);
      return NULL;
   }

   cur = proc->iep2_sessions[stream];
   if (cur != NULL) {
      if (cur->dev == dev && cur->iep2.width == width &&
          cur->iep2.height == height)
         return cur;

      /* 尺寸与已有会话不同时先同步拆掉旧会话再新建，释放原有内部资源占用的显存。 */
      proc->iep2_sessions[stream] = NULL;
      d3d12_vp_iep2_session_destroy(cur);
   }

   session = calloc(1, sizeof(*session));
   if (session == NULL) {
      hr = E_OUTOFMEMORY;
      stage = "alloc session";
      goto fail;
   }

   InitializeSRWLock(&session->lock);
   InitializeSRWLock(&session->run_lock);
   session->dev = dev;
   session->stream = stream;

   if (!d3d12_vp_hw_queue_gone_register(vp_iep2_queue_gone, session)) {
      hr = E_FAIL;
      stage = "queue_gone_register";
      goto fail;
   }
   session->queue_gone_registered = true;

   for (i = 0u; i < 2u; i++) {
      stage = i == 0u ? "dst[0]" : "dst[1]";
      hr = d3d12_video_res_create_internal(dev, DXGI_FORMAT_NV12, width,
                                           height, &session->dst[i]);
      if (FAILED(hr))
         goto fail;
   }

   stage = "md";
   hr = d3d12_video_res_create_internal_buffer(dev, (UINT64)IEP2_MD_BYTES,
                                               &session->md);
   if (FAILED(hr))
      goto fail;

   stage = "mv";
   hr = d3d12_video_res_create_internal_buffer(dev, (UINT64)IEP2_MV_BYTES,
                                               &session->mv);
   if (FAILED(hr))
      goto fail;

   stage = "roi";
   hr = d3d12_video_res_create_internal_buffer(dev, (UINT64)IEP2_ROI_BYTES,
                                               &session->roi);
   if (FAILED(hr))
      goto fail;

   if (!d3d12_video_res_layout_get(session->dst[0], &layout) ||
       layout.row_pitch == 0u) {
      stage = "layout";
      hr = E_FAIL;
      goto fail;
   }

   iep2_session_init(&session->iep2, width, height, layout.row_pitch,
                     layout.row_pitch);
   proc->iep2_sessions[stream] = session;
   return session;

fail:
   d3d12_log_once("d3d12_vp_iep2_session_get", stage,
                  "d3d12: video-hw iep2 session get failed: proc=%p "
                  "stream=%u size=%ux%u step=%s (HRESULT 0x%08x)",
                  (void *)proc, (unsigned)stream, (unsigned)width,
                  (unsigned)height, stage, (unsigned)hr);
   d3d12_vp_iep2_session_destroy(session);
   return NULL;
}

void
d3d12_vp_iep2_session_set_fence(struct d3d12_vp_iep2_session *session,
                                void *group, uint64_t fence)
{
   if (session == NULL)
      return;

   AcquireSRWLockExclusive(&session->lock);
   session->last_group = group;
   session->last_fence = group != NULL ? fence : 0u;
   ReleaseSRWLockExclusive(&session->lock);
}

void
d3d12_vp_iep2_session_get_fence(struct d3d12_vp_iep2_session *session,
                                void **out_group, uint64_t *out_fence)
{
   void *group = NULL;
   uint64_t fence = 0u;

   if (session != NULL) {
      AcquireSRWLockExclusive(&session->lock);
      group = session->last_group;
      fence = session->last_fence;
      ReleaseSRWLockExclusive(&session->lock);
   }
   if (out_group != NULL)
      *out_group = group;
   if (out_fence != NULL)
      *out_fence = fence;
}

void
d3d12_vp_iep2_session_get_resources(
   const struct d3d12_vp_iep2_session *session,
   struct d3d12_resource **out_dst0, struct d3d12_resource **out_dst1,
   struct d3d12_resource **out_md, struct d3d12_resource **out_mv,
   struct d3d12_resource **out_roi)
{
   if (out_dst0 != NULL)
      *out_dst0 = session != NULL ? session->dst[0] : NULL;
   if (out_dst1 != NULL)
      *out_dst1 = session != NULL ? session->dst[1] : NULL;
   if (out_md != NULL)
      *out_md = session != NULL ? session->md : NULL;
   if (out_mv != NULL)
      *out_mv = session != NULL ? session->mv : NULL;
   if (out_roi != NULL)
      *out_roi = session != NULL ? session->roi : NULL;
}

const struct iep2_session *
d3d12_vp_iep2_session_iep2(const struct d3d12_vp_iep2_session *session)
{
   return session != NULL ? &session->iep2 : NULL;
}

enum vp_iep2_log_bit {
   VP_IEP2_LOG_BAD_REC = 0,
   VP_IEP2_LOG_NO_CONTEXT = 1,
   VP_IEP2_LOG_NO_SESSION = 2,
   VP_IEP2_LOG_INPUT_VA = 3,
   VP_IEP2_LOG_INTERNAL_VA = 4,
   VP_IEP2_LOG_BUILD_FAIL = 5,
   VP_IEP2_LOG_SUBMIT_FAIL = 6,
   VP_IEP2_LOG_JOIN_FAIL = 7,
};

static bool
vp_iep2_claim_log_bit(struct d3d12_video_processor *proc,
                      enum vp_iep2_log_bit bit)
{
   int32_t mask = (int32_t)(1u << (unsigned)bit);
   int32_t old;

   if (proc == NULL)
      return true;
   do {
      old = p_atomic_read(&proc->iep2_log_mask);
      if ((old & mask) != 0)
         return false;
   } while (p_atomic_cmpxchg(&proc->iep2_log_mask, old, old | mask) != old);
   return true;
}

static struct pan_kmod_dev *
vp_iep2_kmod_dev(struct d3d12_device *dev)
{
   if (dev == NULL)
      return NULL;
   if (dev->kmod_device != NULL)
      return dev->kmod_device;
   if (dev->physical_device == NULL)
      return NULL;
   return dev->physical_device->kmod.dev;
}

static void
vp_iep2_reset_session_unlocked(struct d3d12_vp_iep2_session *session)
{
   if (session == NULL)
      return;
   iep2_session_init(&session->iep2, session->iep2.width,
                     session->iep2.height, session->iep2.src_stride,
                     session->iep2.dst_stride);
}

/* 解析输入或内部输出 NV12 资源的 32 位首帧/子资源亮度与色度地址及行距；失败时
 * 把原因与 HRESULT / 值交给调用方。IEP2 按 16x4 块读取，对齐高度不足 4 行对齐
 * 时不安全，一并拒绝以便退回 bob。 */
static bool
vp_iep2_resolve_nv12(struct d3d12_device *dev, D3D12DDI_HRESOURCE hres,
                     uint32_t subresource, uint32_t width, uint32_t height,
                     uint32_t expected_stride, uint32_t *out_y,
                     uint32_t *out_uv, uint32_t *out_stride,
                     const char **out_field, uint64_t *out_val)
{
   const struct d3d12_resource *res =
      (const struct d3d12_resource *)hres.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = d3d12_resource_desc(res);
   struct d3d12_video_res_layout layout;
   uint32_t plane = 0u, mip = 0u, layer = 0u;
   uint32_t need_align_h = (height + 3u) & ~3u;
   uint64_t base_va = 0u;
   uint64_t y_va, uv_va;
   HRESULT hr;

   *out_y = 0u;
   *out_uv = 0u;
   if (out_stride != NULL)
      *out_stride = 0u;
   *out_field = "resource";
   *out_val = (uint64_t)(uintptr_t)res;

   if (res == NULL || desc == NULL || !d3d12_resource_is_created(res))
      return false;

   if (!d3d12_video_res_layout_get(res, &layout) ||
       layout.format != DXGI_FORMAT_NV12 || layout.width != width ||
       layout.height != height || layout.row_pitch == 0u ||
       layout.row_pitch > UINT32_MAX ||
       layout.aligned_height < need_align_h) {
      *out_field = "layout";
      *out_val = layout.aligned_height;
      return false;
   }
   if (expected_stride != 0u && layout.row_pitch != expected_stride) {
      *out_field = "stride";
      *out_val = layout.row_pitch;
      return false;
   }
   if (!d3d12_video_vp_subresource_split(
          subresource, d3d12_texture_rules_mip_levels(desc),
          d3d12_texture_rules_layer_count(desc), &plane, &mip, &layer) ||
       plane != 0u || mip != 0u) {
      *out_field = "subresource";
      *out_val = subresource;
      return false;
   }

   hr = d3d12_video_res_va32(dev, res, &base_va);
   if (FAILED(hr) || base_va == 0u) {
      *out_field = "va32";
      *out_val = FAILED(hr) ? (uint64_t)(uint32_t)hr : 0u;
      return false;
   }
   if (layout.array_stride != 0u)
      base_va += (uint64_t)layer * layout.array_stride;

   y_va = base_va + layout.plane_offset[0];
   uv_va = base_va + layout.plane_offset[1];
   if (y_va == 0u || uv_va == 0u || y_va > 0xFFFFFFFFull ||
       uv_va > 0xFFFFFFFFull) {
      *out_field = "addr32";
      *out_val = y_va > 0xFFFFFFFFull ? y_va : uv_va;
      return false;
   }

   *out_y = (uint32_t)y_va;
   *out_uv = (uint32_t)uv_va;
   if (out_stride != NULL)
      *out_stride = (uint32_t)layout.row_pitch;
   return true;
}

static bool
vp_iep2_resolve_buf_va32(struct d3d12_device *dev,
                         const struct d3d12_resource *res, uint32_t *out_va,
                         uint64_t *out_hr)
{
   uint64_t va = 0u;
   HRESULT hr;

   *out_va = 0u;
   hr = d3d12_video_res_va32(dev, res, &va);
   if (FAILED(hr) || va == 0u || va > 0xFFFFFFFFull) {
      *out_hr = FAILED(hr) ? (uint64_t)(uint32_t)hr : va;
      return false;
   }
   *out_va = (uint32_t)va;
   return true;
}

static uint64_t
vp_iep2_find_hcontext(struct d3d12_video_exec *ex)
{
   struct d3d12_video_group_info ginfo;
   uint32_t i;

   if (ex == NULL || ex->dev == NULL || ex->dev->backend == NULL ||
       ex->dev->backend->video == NULL ||
       ex->dev->backend->video->group_info == NULL || ex->group == NULL)
      return 0u;

   memset(&ginfo, 0, sizeof(ginfo));
   if (!ex->dev->backend->video->group_info(ex->group, &ginfo))
      return 0u;

   for (i = 0u; i < ginfo.role_count && i < D3D12_VIDEO_GROUP_MAX_ROLES; ++i) {
      if (ginfo.role[i].role == D3D12_VIDEO_ROLE_HW_IEP2)
         return (uint64_t)(uintptr_t)ginfo.role[i].context;
   }
   return 0u;
}

static void
vp_iep2_feed_prev_result(struct d3d12_video_exec *ex,
                         struct d3d12_vp_iep2_session *session,
                         uint64_t hcontext)
{
   struct pan_kmod_dev *kmod = vp_iep2_kmod_dev(ex->dev);
   rkgpu_video_iep_result kres;
   struct iep2_result res;
   int32_t nt = 0;
   int ret;

   _Static_assert(RKGPU_VIEP_DECT_COUNT == IEP2_DECT_WORDS,
                  "rkgpu_video_iep_result.Dect size must match iep2_result");
   _Static_assert(RKGPU_VIEP_MV_COUNT == IEP2_HIST_WORDS,
                  "rkgpu_video_iep_result.MvHist size must match iep2_result");

   if (session->iep2.last_seq == 0u)
      return;

   if (kmod == NULL || hcontext == 0u) {
      iep2_session_feedback(&session->iep2, session->iep2.last_seq, NULL);
      return;
   }

   memset(&kres, 0, sizeof(kres));
   ret = pan_wddm_kmod_video_iep_result(kmod, hcontext, session->iep2.last_seq,
                                        &kres, &nt);
   (void)nt;
   if (ret == 0 && kres.ReadOk != 0u) {
      res.int_sts = kres.Status;
      memcpy(res.dect, kres.Dect, sizeof(res.dect));
      memcpy(res.mv_hist, kres.MvHist, sizeof(res.mv_hist));
      iep2_session_feedback(&session->iep2, session->iep2.last_seq, &res);
   } else {
      iep2_session_feedback(&session->iep2, session->iep2.last_seq, NULL);
   }
}

HRESULT
d3d12_video_vp_iep2_seg_begin(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_video_processor *proc,
   uint32_t stream, uint32_t width, uint32_t height,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *arg,
   uint32_t field_order, uint32_t past_index, uint32_t future_index,
   void **out_cmdbuf)
{
   struct d3d12_vp_iep2_rec rec;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   if (proc == NULL || arg == NULL ||
       past_index >= arg->InputStream[0].ReferenceInfo.NumPastFrames ||
       future_index >= arg->InputStream[0].ReferenceInfo.NumFutureFrames ||
       arg->InputStream[0].ReferenceInfo.hDrvPastFrames == NULL ||
       arg->InputStream[0].ReferenceInfo.hDrvFutureFrames == NULL) {
      return E_INVALIDARG;
   }

   memset(&rec, 0, sizeof(rec));
   rec.stream = stream;
   rec.width = width;
   rec.height = height;
   rec.cur_res = arg->InputStream[0].hDrvInputTexture;
   rec.cur_subresource = arg->InputStream[0].Subresource;
   rec.past_res = arg->InputStream[0].ReferenceInfo.hDrvPastFrames[past_index];
   rec.past_subresource =
      arg->InputStream[0].ReferenceInfo.pPastSubresources != NULL
         ? arg->InputStream[0].ReferenceInfo.pPastSubresources[past_index]
         : 0u;
   rec.future_res =
      arg->InputStream[0].ReferenceInfo.hDrvFutureFrames[future_index];
   rec.future_subresource =
      arg->InputStream[0].ReferenceInfo.pFutureSubresources != NULL
         ? arg->InputStream[0].ReferenceInfo.pFutureSubresources[future_index]
         : 0u;
   rec.field_order = field_order;
   rec.output_index = arg->RateInfo.OutputIndex;
   rec.flags = (uint32_t)arg->Flags;

   return d3d12_vp_hw_seg_begin(hCommandList, D3D12_VP_HW_IEP2, proc, &rec,
                                sizeof(rec), out_cmdbuf);
}

HRESULT
d3d12_vp_iep2_run(struct d3d12_video_exec *ex, const struct d3d12_vp_hw_seg *s)
{
   const struct d3d12_vp_iep2_rec *rec;
   struct d3d12_video_processor *proc = NULL;
   struct d3d12_vp_iep2_session *session;
   uint64_t iep2_hcontext;
   uint32_t cur_y = 0u, cur_uv = 0u, cur_stride = 0u;
   uint32_t pre_y = 0u, pre_uv = 0u;
   uint32_t nxt_y = 0u, nxt_uv = 0u;
   uint32_t top_y = 0u, top_c = 0u, bot_y = 0u, bot_c = 0u;
   uint32_t md_va = 0u, mv_va = 0u, roi_va = 0u;
   uint32_t dst0_stride = 0u, dst1_stride = 0u;
   uint32_t use_dst = 0u;
   enum iep2_step step;
   struct iep2_job job;
   uint64_t seq;
   RKG_VID_REG_ENTRY entries[IEP2_WTAB_ENTRIES];
   uint32_t count = 0u;
   enum iep2_build_status bstat;
   RKG_VID_SUB_ENC_PRIV priv;
   D3D12DDI_HRESOURCE hdst0, hdst1;
   const char *bad_field = NULL;
   uint64_t bad_val = 0u;
   uint64_t fence = 0u;
   HRESULT hr;

   if (ex == NULL || ex->dev == NULL || s == NULL || s->rec == NULL ||
       s->rec_bytes != sizeof(*rec)) {
      D3D12_LOG_ONCE("vp hw iep2 bad seg",
                     "d3d12: video-hw iep2 run rejected: field=seg "
                     "value=%zu, fallback=bob",
                     s != NULL ? s->rec_bytes : 0u);
      return S_FALSE;
   }

   rec = (const struct d3d12_vp_iep2_rec *)s->rec;
   if (s->proc != NULL) {
      struct d3d12_video_processor *cand =
         (struct d3d12_video_processor *)(uintptr_t)s->proc;
      if (cand->magic == D3D12_VIDEO_PROCESSOR_MAGIC)
         proc = cand;
   }
   if (proc == NULL || rec->stream >= D3D12_VIDEO_VP_MAX_STREAMS) {
      D3D12_LOG_ONCE("vp hw iep2 bad proc",
                     "d3d12: video-hw iep2 run rejected: proc=%p stream=%u, "
                     "fallback=bob",
                     (const void *)proc, (unsigned)rec->stream);
      return S_FALSE;
   }

   /* 1. 队列必须有 HW_IEP2 上下文；否则本段退回 bob 后备，保持后续可重新判断。 */
   iep2_hcontext = vp_iep2_find_hcontext(ex);
   if (iep2_hcontext == 0u) {
      session = proc->iep2_sessions[rec->stream];
      if (session != NULL) {
         AcquireSRWLockExclusive(&session->run_lock);
         vp_iep2_reset_session_unlocked(session);
         ReleaseSRWLockExclusive(&session->run_lock);
      }
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_NO_CONTEXT)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u reason=no-context "
                   "field=role value=HW_IEP2, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream);
      }
      return S_FALSE;
   }

   session =
      d3d12_vp_iep2_session_get(ex->dev, proc, rec->stream, rec->width, rec->height);
   if (session == NULL) {
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_NO_SESSION)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u reason=no-session "
                   "field=size value=%ux%u, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream,
                   (unsigned)rec->width, (unsigned)rec->height);
      }
      return S_FALSE;
   }

   AcquireSRWLockExclusive(&session->run_lock);

   /* 2. 不连续标志复位会话（清真运动矢量表、序号与复用历史）。 */
   if ((rec->flags &
        D3D12DDI_VIDEO_PROCESS_INPUT_STREAM_FLAG_0020_FRAME_DISCONTINUITY) !=
       0u) {
      vp_iep2_reset_session_unlocked(session);
   }

   /* 3. 取当前、过去与将来三帧的 S1 32 位亮度地址，交会话判定提交或复用。 */
   if (!vp_iep2_resolve_nv12(ex->dev, rec->cur_res, rec->cur_subresource,
                             rec->width, rec->height, 0u, &cur_y, &cur_uv,
                             &cur_stride, &bad_field, &bad_val) ||
       !vp_iep2_resolve_nv12(ex->dev, rec->past_res, rec->past_subresource,
                             rec->width, rec->height, cur_stride, &pre_y,
                             &pre_uv, NULL, &bad_field, &bad_val) ||
       !vp_iep2_resolve_nv12(ex->dev, rec->future_res, rec->future_subresource,
                             rec->width, rec->height, cur_stride, &nxt_y,
                             &nxt_uv, NULL, &bad_field, &bad_val)) {
      vp_iep2_reset_session_unlocked(session);
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_INPUT_VA)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u reason=input-va "
                   "field=%s value=0x%llx, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream,
                   bad_field != NULL ? bad_field : "unknown",
                   (unsigned long long)bad_val);
      }
      ReleaseSRWLockExclusive(&session->run_lock);
      return S_FALSE;
   }

   if (session->iep2.src_stride != cur_stride) {
      iep2_session_init(&session->iep2, session->iep2.width,
                        session->iep2.height, cur_stride,
                        session->iep2.dst_stride);
   }

   step = iep2_session_step(&session->iep2, cur_y, nxt_y, pre_y,
                            rec->field_order, rec->output_index, &use_dst);
   if (step == IEP2_STEP_REUSE) {
      ReleaseSRWLockExclusive(&session->run_lock);
      d3d12_vp_hw_note_iep2_reuse(ex);
      return S_OK;
   }

   /* 4. RUN：先非阻塞读上一作业 K5 反馈，再经 S1 取内部资源地址并建表提交。 */
   vp_iep2_feed_prev_result(ex, session, iep2_hcontext);

   memset(&hdst0, 0, sizeof(hdst0));
   memset(&hdst1, 0, sizeof(hdst1));
   hdst0.pDrvPrivate = session->dst[0];
   hdst1.pDrvPrivate = session->dst[1];
   if (!vp_iep2_resolve_nv12(ex->dev, hdst0, 0u, rec->width, rec->height, 0u,
                             &top_y, &top_c, &dst0_stride, &bad_field,
                             &bad_val) ||
       !vp_iep2_resolve_nv12(ex->dev, hdst1, 0u, rec->width, rec->height,
                             dst0_stride, &bot_y, &bot_c, &dst1_stride,
                             &bad_field, &bad_val) ||
       !vp_iep2_resolve_buf_va32(ex->dev, session->md, &md_va, &bad_val) ||
       !vp_iep2_resolve_buf_va32(ex->dev, session->mv, &mv_va, &bad_val) ||
       !vp_iep2_resolve_buf_va32(ex->dev, session->roi, &roi_va, &bad_val)) {
      vp_iep2_reset_session_unlocked(session);
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_INTERNAL_VA)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u reason=s1-va32 "
                   "field=%s value=0x%llx, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream,
                   bad_field != NULL ? bad_field : "internal",
                   (unsigned long long)bad_val);
      }
      ReleaseSRWLockExclusive(&session->run_lock);
      return S_FALSE;
   }
   (void)dst1_stride;
   session->iep2.dst_stride = dst0_stride;

   memset(&job, 0, sizeof(job));
   job.field_order = rec->field_order;
   job.cur_y = cur_y;
   job.cur_uv = cur_uv;
   job.nxt_y = nxt_y;
   job.nxt_uv = nxt_uv;
   job.pre_y = pre_y;
   job.pre_uv = pre_uv;
   job.top_y = top_y;
   job.top_c = top_c;
   job.bot_y = bot_y;
   job.bot_c = bot_c;
   job.md = md_va;
   job.mv = mv_va;
   job.roi = roi_va;

   seq = iep2_session_prepare(&session->iep2, &job);
   bstat = iep2_build(&job, entries, IEP2_WTAB_ENTRIES, &count);
   if (bstat != IEP2_BUILD_OK || count != IEP2_WTAB_ENTRIES) {
      vp_iep2_reset_session_unlocked(session);
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_BUILD_FAIL)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u reason=build "
                   "field=%s value=%u, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream,
                   iep2_build_status_text(bstat), (unsigned)bstat);
      }
      ReleaseSRWLockExclusive(&session->run_lock);
      return S_FALSE;
   }

   iep2_fill_priv(&priv, count, seq);
   memcpy(priv.Table.Entry, entries, (size_t)count * sizeof(entries[0]));

   hr = d3d12_video_exec_submit(ex, D3D12_VIDEO_ROLE_HW_IEP2,
                                (const RKG_VID_SUB_PRIV *)&priv,
                                (uint32_t)sizeof(priv), ex->segment, "iep2",
                                &fence);
   if (FAILED(hr)) {
      if (d3d12_removed_hr_means_removed(hr)) {
         ReleaseSRWLockExclusive(&session->run_lock);
         return hr;
      }
      vp_iep2_reset_session_unlocked(session);
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_SUBMIT_FAIL)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u submit failed "
                   "field=hresult value=0x%08lx, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream,
                   (unsigned long)hr);
      }
      ReleaseSRWLockExclusive(&session->run_lock);
      return S_FALSE;
   }

   hr = d3d12_video_exec_join(ex, D3D12_VIDEO_ROLE_HW_IEP2, fence);
   if (FAILED(hr)) {
      if (d3d12_removed_hr_means_removed(hr)) {
         ReleaseSRWLockExclusive(&session->run_lock);
         return hr;
      }
      vp_iep2_reset_session_unlocked(session);
      if (vp_iep2_claim_log_bit(proc, VP_IEP2_LOG_JOIN_FAIL)) {
         d3d12_log("d3d12: video-hw iep2 proc=%p stream=%u join failed "
                   "field=hresult value=0x%08lx, fallback=bob",
                   (const void *)proc, (unsigned)rec->stream,
                   (unsigned long)hr);
      }
      ReleaseSRWLockExclusive(&session->run_lock);
      return S_FALSE;
   }

   d3d12_vp_iep2_session_set_fence(session, ex->group, fence);
   ReleaseSRWLockExclusive(&session->run_lock);
   d3d12_vp_hw_note_iep2_run(ex);
   return S_OK;
}
