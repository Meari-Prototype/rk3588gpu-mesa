/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_vp9.cpp --
 *    解码器公共层 VP9 的结束帧（vcore_decode_endframe.cpp 的
 *    VideoCoreDecEndFrame 按格式分派到 core_end_frame_vp9）。从 vcore_decode.cpp 的
 *    "VP9"一节原样搬来；
 *    用到的公共工具、跨帧状态与限频位见 vcore_decode_priv.h。
 */
// 文档：VID-D11V-DEC

#include "vcore_decode_priv.h"

namespace rkvcore_dec {

/* ---- VP9 ---- */

/* 提交失败或设备丢失之后置"等关键帧"，一行原因（每解码器只写第一次）。此后
 * 非关键帧拒绝，关键帧到来时重写缺省表、把跨帧状态清成初值。 */
static void
vp9_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_vidvp9::RecoveryWaitMarkFailed(core->fmt->vp9.wait);
   if (VideoLogOnce(&core->logged, VP9_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s vp9 waits for a keyframe (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 作业槽 → 输出目标 → 位深 → 当前帧有效 → 编码尺寸 → colmv → 32 位地址 → 映射 →
 * 组库输入（PrepareFrame：缓冲集合、等关键帧、取帧、表面表、缺项）→ 恢复动作
 * （重写上下文块缺省表、跨帧状态清初值）→ 这一帧搬到码流块起点 →
 * vcodec_vp9_build → 收尾。提交失败或设备丢失后等关键帧。 */
static VideoCoreDecOutcome
core_end_frame_vp9_body(VideoCoreDecoder *core, SubmitBindings &b,
                        const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                        const char **mark)
{
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const uint32_t streamBytes = in->stream_bytes;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreVp9 &v = core->fmt->vp9;

   if (!in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res) {
      if (VideoLogOnce(log, VP9_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=jobSlot value=%u slotCount=%u bitstream=%p "
                     "frame=%u (vp9)\n", n.end, n.object, slot,
                     (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res
                                         : NULL, frame);
      }
      return rejected;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面号表：置"等关键帧"
    * （缓冲集合不成立与已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 0, log, VP9_LOG_END_OUT, " (vp9)", &target) != 0)
      return rejected;

   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   memcpy(&pic, in->pic, sizeof(pic));
   memcpy(&slice, in->slices, sizeof(slice));

   /* 位深按码流取：profile 0 为 8，profile 2 为 10。10 位要 P010 解码纹理（解码
    * 单元写它的紧凑区，提交之后转成 P010）；NV12 输出放不下 10 位，写原因拒绝。 */
   const uint32_t bit_depth = d3d10umd_vidvp9::FrameBitDepth(pic);
   if (!d3d10umd_vidvp9::OutputTargetAcceptsDepth(bit_depth, target.compact != 0)) {
      if (VideoLogOnce(log, VP9_LOG_END_PROFILE)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=BitDepthMinus8Luma value=%u profile=%u frame=%u "
                     "slot=%u (vp9: a %u-bit stream needs a P010 output)\n",
                     n.end, n.object, (unsigned)pic.BitDepthMinus8Luma,
                     (unsigned)pic.profile, frame, slot, bit_depth);
      }
      return rejected;
   }

   const uint32_t cur = d3d10umd_vidvp9::PicEntryIndex(pic.CurrPic);
   if (d3d10umd_vidvp9::PicEntryInvalid(pic.CurrPic)) {
      if (VideoLogOnce(log, VP9_LOG_END_SURFACE)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (empty) frame=%u "
                     "slot=%u (vp9)\n", n.end, n.object,
                     (unsigned)pic.CurrPic.bPicEntry, frame, slot);
      }
      return rejected;
   }

   /* 编码尺寸不超过解码器级块的界（行缓冲、colmv 与段图按建解码器时的宽高建）。 */
   const d3d10umd_viddec::CodedSizeCheck cs =
      d3d10umd_vidvp9::CheckCodedSize(pic, b.width, b.height);
   if (!cs.ok) {
      if (VideoLogOnce(log, VP9_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u limit=%u decoder=%ux%u frame=%u slot=%u (vp9: the "
                     "row buffer, colmv and segment map blocks are sized from "
                     "the decoder description; create a larger decoder)\n",
                     n.end, n.object, cs.field, cs.value, cs.limit, b.width,
                     b.height, frame, slot);
      }
      return rejected;
   }

   const uint32_t colmv_need = (uint32_t)core_colmv_size(
      pic.width, pic.height, 64u, 1u);
   const uint32_t colmv = core_colmv_gpu(core, cur, colmv_need);
   if (colmv == 0u) {
      if (VideoLogOnce(log, VP9_LOG_END_COLMV)) {
         DebugPrintf("video: %s FAIL object=%s "
                     "field=surfaceIndex value=%u colmv=0 frame=%u slot=%u "
                     "(vp9)\n", n.end, n.object, cur, frame, slot);
      }
      return rejected;
   }

   /* 视频单元只取 32 位地址：码流块、每帧块、上下文块、段图块与行缓冲块的地址
    * 超过 4 GiB 时不能静默截断。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t per_frame_va = v.per_frame[slot].va;
   const uint64_t ctx_va = v.ctx.va;
   const uint64_t segmap_va = v.segmap.va;
   const uint64_t rcb_va = b.rowbuf_va;
   if (stream_va > 0xFFFFFFFFull || per_frame_va > 0xFFFFFFFFull ||
       ctx_va > 0xFFFFFFFFull || segmap_va > 0xFFFFFFFFull ||
       rcb_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, VP9_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX perFrame=0x%llX ctx=0x%llX "
                     "segmap=0x%llX rcb=0x%llX frame=%u slot=%u "
                     "(vp9: the video unit takes 32-bit addresses)\n", n.end,
                     n.object, (unsigned long long)stream_va,
                     (unsigned long long)per_frame_va,
                     (unsigned long long)ctx_va, (unsigned long long)segmap_va,
                     (unsigned long long)rcb_va, frame, slot);
      }
      return rejected;
   }

   /* 码流块与每帧块的 CPU 写入口。码流块 [0, streamBytes) 是提交缓冲阶段搬进
    * 来的这一帧；每帧块的差分表与计数区由库写。 */
   const uint32_t streamCap = cap32(b.slot[slot].bitstream_size);
   const uint32_t perFrameCap = cap32(v.per_frame[slot].size);
   void *stream_transfer = NULL;
   void *per_frame_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, streamCap,
      &stream_transfer);
   uint8_t *per_frame = (uint8_t *)core_map(
      core, v.per_frame[slot].res, VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      perFrameCap, &per_frame_transfer);
   if (!stream || !per_frame) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (per_frame)
         core_unmap_buffer(core, per_frame_transfer);
      if (VideoLogOnce(log, VP9_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u bitstreamBytes=%u perFrameBytes=%u frame=%u "
                     "slot=%u (vp9)\n", n.end, n.object,
                     stream ? "perFrame.cpu" : "bitstream.cpu",
                     stream ? perFrameCap : streamCap, streamBytes, perFrameCap,
                     frame, slot);
      }
      return rejected;
   }

   const d3d10umd_vidvp9::FrameBufferTotals &totals = in->buffers;

   d3d10umd_vidvp9::BuildResources res;
   memset(&res, 0, sizeof(res));
   res.streamCpu = stream;
   res.streamGpu = (uint32_t)stream_va;
   res.streamCapacity = streamCap;
   res.perFrameCpu = per_frame;
   res.perFrameGpu = (uint32_t)per_frame_va;
   res.ctxGpu = (uint32_t)ctx_va;
   res.segMapGpu = (uint32_t)segmap_va;
   res.rcbGpu = (uint32_t)rcb_va;
   res.outputStride = target.stride;
   res.outputHeight = target.alignedHeight;

   d3d10umd_vidvp9::FramePrepare prep;
   const d3d10umd_vidvp9::FramePrepareStatus ps = d3d10umd_vidvp9::PrepareFrame(
      v.wait, v.table, pic, slice, totals, streamBytes, res, target.luma, colmv,
      res.outputStride, res.outputHeight, bit_depth, &prep);
   if (ps != d3d10umd_vidvp9::FRAME_PREPARE_OK) {
      *mark = (ps == d3d10umd_vidvp9::FRAME_PREPARE_BUFFERS ||
               ps == d3d10umd_vidvp9::FRAME_PREPARE_NOT_KEYFRAME)
                 ? NULL : "prepare";
      switch (ps) {
      case d3d10umd_vidvp9::FRAME_PREPARE_BUFFERS:
         if (VideoLogOnce(log, VP9_LOG_END_BUFFERS)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u counts=%u/%u/%u/%u frame=%u "
                        "slot=%u (vp9: one picture parameters, one slice "
                        "control and one bitstream per frame; no quant "
                        "matrix)\n", n.end, n.object, prep.field, prep.value,
                        totals.count[0], totals.count[1], totals.count[2],
                        totals.count[3], frame, slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_NOT_KEYFRAME:
         if (VideoLogOnce(log, VP9_LOG_END_KEYFRAME)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u (waiting for a keyframe after an "
                        "failed submit; keyframe or reset the decoder) frame=%u "
                        "slot=%u (vp9)\n", n.end, n.object, prep.field, prep.value,
                        frame, slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_RANGE:
         if (VideoLogOnce(log, VP9_LOG_END_RANGE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u stream=%u frame=%u slot=%u (vp9)\n",
                        n.end, n.object, prep.field, prep.value, streamBytes, frame,
                        slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_STREAM:
         if (VideoLogOnce(log, VP9_LOG_END_STREAM)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u capacity=%u frame=%u slot=%u "
                        "(vp9)\n", n.end, n.object, prep.field, prep.value,
                        streamCap, frame, slot);
         }
         break;
      case d3d10umd_vidvp9::FRAME_PREPARE_SURFACE:
         if (VideoLogOnce(log, VP9_LOG_END_SURFACE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u frame=%u slot=%u (vp9)\n", n.end,
                        n.object, prep.field, prep.value, frame, slot);
         }
         break;
      default:
         if (VideoLogOnce(log, VP9_LOG_END_PREPARE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=%s value=%u frame=%u slot=%u (vp9 caller "
                        "error)\n", n.end, n.object,
                        d3d10umd_vidvp9::FramePrepareFieldText(ps), prep.value,
                        frame, slot);
         }
         break;
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, per_frame_transfer);
      return rejected;
   }

   /* 等关键帧恢复：关键帧到来时先重写上下文块的缺省表、把跨帧状态清成初值，
    * 再出这一帧的写表。上下文块是已提交的帧仍在读的缓冲，重写之前 CPU 先等本
    * 解码器作业槽环里最后提交的栅栏（与销毁路径同一口径）。 */
   if (prep.rewriteDefaults) {
      uint64_t last = 0u;
      for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
         if (b.ring->slot[i].busy && b.ring->slot[i].fence > last)
            last = b.ring->slot[i].fence;
      }
      if (last != 0u && last != (uint64_t)UINT64_MAX) {
         const int wr = core_bindings_wait(core, &b, last, &sink->lost,
                                           "vp9-recovery");
         if (wr != 0) {
            if (VideoLogOnce(log, VP9_LOG_END_WAIT_CPU)) {
               DebugPrintf("video: %s FAIL object=%s "
                           "field=recovery.waitFence value=%llu ret=%d "
                           "frame=%u slot=%u (vp9: a submitted frame may still "
                           "read the context block)\n", n.end, n.object,
                           (unsigned long long)last, wr, frame, slot);
            }
            vp9_mark_failed(core, wr == -ENODEV ? "device-lost" : "wait-fence");
            core_unmap_buffer(core, stream_transfer);
            core_unmap_buffer(core, per_frame_transfer);
            if (wr == -ENODEV)
               return outcome(VIDEO_DEC_DEVICE_LOST, "Recovery", last);
            return outcome(VIDEO_DEC_FAILED, "Recovery", last);
         }
      }
      if (core_vp9_ctx_init(core, n.end) != 0) {
         vp9_mark_failed(core, "ctx-init");
         core_unmap_buffer(core, stream_transfer);
         core_unmap_buffer(core, per_frame_transfer);
         return rejected;
      }
   }
   if (prep.resetState) {
      const uint32_t sr = vcodec_vp9_state_init(&v.state);
      if (sr != VCODEC_VP9_STATE_OK) {
         vp9_mark_failed(core, "state-init");
         core_unmap_buffer(core, stream_transfer);
         core_unmap_buffer(core, per_frame_transfer);
         return rejected;
      }
   }
   if (prep.recovered && VideoLogOnce(log, VP9_LOG_END_RECOVER)) {
      DebugPrintf("video: %s vp9 recovery (object=%s "
                  "field=keyframe value=%u rewriteDefaults=%d resetState=%d "
                  "frame=%u)\n", n.end, n.object, prep.surfaceIndex,
                  prep.rewriteDefaults ? 1 : 0, prep.resetState ? 1 : 0, frame);
   }

   /* 片的位置不是 0 时把这一帧搬到码流块起点：寄存器库只收位置为 0 的片。 */
   if (prep.frameOffset != 0u)
      memmove(stream, stream + prep.frameOffset, prep.frameBytes);

   /* 表里没有、但被本帧点名的号：无效参考按库的规则取当前帧的地址，不拒绝。帧内
    * 帧（关键帧与 intra_only）不读参考，库的缺失位图也是 0（完成行的 missing），
    * 这一行只写帧间帧。 */
   const bool vp9_intra = d3d10umd_vidvp9::FrameIsKeyframe(pic) || pic.intra_only;
   if (!vp9_intra &&
       (prep.lib.missingCount != 0u || prep.lib.missingRefCount != 0u) &&
       VideoLogOnce(log, VP9_LOG_END_MISSING)) {
      DebugPrintf("video: %s vp9 references not in the surface table "
                  "(object=%s field=surfaceTable count=%u refs=%u "
                  "first=%u frame=%u)\n", n.end, n.object, prep.lib.missingCount,
                  prep.lib.missingRefCount,
                  prep.lib.missingCount != 0u ? prep.lib.missing[0]
                                              : prep.lib.missingRef[0], frame);
   }

   RKG_VID_SUB_PRIV write_table;
   VCODEC_VP9_BUILD_OUT out;
   VCODEC_VP9_ERROR err;
   memset(&write_table, 0, sizeof(write_table));
   memset(&out, 0, sizeof(out));
   memset(&err, 0, sizeof(err));
   const uint32_t build_ret =
      vcodec_vp9_build(&prep.in, &v.state, &write_table, &out, &err);
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, per_frame_transfer);

   if (build_ret != VCODEC_VP9_OK) {
      if (VideoLogOnce(log, VP9_LOG_END_BUILD)) {
         /* expected 在码流与 DXVA 不一致的拒绝里是 DXVA 一侧的取值（value 是码流
          * 一侧的），其它原因码为 0；subcode 是透传层自己的原因码。 */
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u expected=%u code=%u (%s) reg=0x%03X subcode=%u "
                     "frame=%u slot=%u entries=%u (vp9)\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_vp9_reason_name(build_ret),
                     err.Value, err.Expected, build_ret,
                     vcodec_vp9_reason_name(build_ret), err.Reg, err.SubCode,
                     frame, slot, (unsigned)write_table.Count);
      }
      /* 这一帧没解出来：要求重新等关键帧，否则下一帧帧间帧会引用没有解出的
       * 表面（恢复帧时还会在初值状态下照收），输出错而不报。 */
      *mark = "build";
      return rejected;
   }

   /* 参考尺寸越界：库照收本帧，越界参考按缺失参考的规则取当前帧的地址，在
    * RefDimMask 里逐位报出（位 0～2 = LAST、GOLDEN、ALTREF）。完成行只写首帧，
    * 首帧是关键帧、掩码恒 0；掩码非 0 时另写一次这一行。 */
   if (out.RefDimMask != 0u && VideoLogOnce(log, VP9_LOG_END_REFDIM)) {
      DebugPrintf("video: %s vp9 references outside the scaling limits "
                  "(object=%s field=RefDimMask value=0x%X bits=LAST:0,GOLDEN:1,"
                  "ALTREF:2 fallback=missing-reference frame=%u)\n", n.end,
                  n.object, out.RefDimMask, frame);
   }

   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, VP9_LOG_END_SUBMIT, " (vp9)", &target,
      bit_depth, &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面号表写回。提交之后的收尾失败不影响参考，不置等待。 */
   *mark = NULL;
   v.table = prep.tableAfter;

   if (VideoLogOnce(log, VP9_LOG_END_DONE)) {
      DebugPrintf("video: %s vp9 decoder slot=%u frame=%u fence=%llu "
                  "entries=%u stream=%u bytes=%u ctx=%u valid=%u rotate=%u "
                  "missing=0x%X ref_dim_invalid=0x%X surface=%u bits=%u "
                  "compact=%d\n", n.end, slot,
                  frame, (unsigned long long)next_fence,
                  (unsigned)write_table.Count, streamBytes, prep.frameBytes,
                  out.Ctx, out.CtxValid, out.SegRotate, out.MissingMask,
                  out.RefDimMask, prep.surfaceIndex, bit_depth, target.compact);
   }
   return outcome_of_post(post, next_fence);
}

/* 结束帧的 VP9 路径：主体失败时按它给的原因置"等关键帧"。 */
VideoCoreDecOutcome
core_end_frame_vp9(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_vp9_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      vp9_mark_failed(core, mark);
   return o;
}

}  /* namespace rkvcore_dec */
