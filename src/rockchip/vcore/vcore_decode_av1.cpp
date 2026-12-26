/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_av1.cpp --
 *    解码器公共层 AV1 的结束帧（vcore_decode_endframe.cpp 的
 *    VideoCoreDecEndFrame 按格式分派到 core_end_frame_av1）。从 vcore_decode.cpp 的
 *    "AV1"一节原样搬来；
 *    用到的公共工具、跨帧状态与限频位见 vcore_decode_priv.h。
 */
// 文档：VID-D11V-DEC

#include "vcore_decode_priv.h"

namespace rkvcore_dec {

/* ---- AV1 ---- */

/* 一帧失败之后置"等关键帧"：失败的帧既不提交也不写回表面表，跨帧的参考与 CDF
 * 副本不可信，后续帧要等到下一个关键帧。 */
static void
av1_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_vidav1::RecoveryWaitMarkFailed(core->fmt->av1.wait);
   if (VideoLogOnce(&core->logged, AV1_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s av1 waits for a keyframe (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 取回在途作业的 CDF：作业没完成时 CPU 等作业上下文的栅栏，再把 CDF 输出表经
 * vcodec_av1_cdf_finish 写进它那一纹理号的副本。回 0 = 取回或没有在途作业；
 * -ENODEV = 设备丢失（已经 lost 上报）；其它 = 失败（原因已写）。失败时在途作业
 * 作废，副本没有取回。 */
static int
av1_drain(VideoCoreDecoder *core, uint32_t frame, const VideoCoreLostSink *lost)
{
   const VideoCoreDecNames &n = names_of(core);
   CoreAv1 &a = core->fmt->av1;
   const uint64_t now = core_fence_read(core, core->node_job);
   const d3d10umd_vidav1::PendingStep step = d3d10umd_vidav1::PendingNext(a.pending, now);
   if (step == d3d10umd_vidav1::PENDING_NONE)
      return 0;
   if (step == d3d10umd_vidav1::PENDING_DEVICE_LOST) {
      if (lost && lost->report)
         lost->report(lost->ctx, now, 0u, "av1-pending");
      d3d10umd_vidav1::PendingInit(a.pending);
      return -ENODEV;
   }
   if (step == d3d10umd_vidav1::PENDING_WAIT) {
      const int wr = core_cpu_wait(core, core->node_job, a.pending.fence, lost,
                                   "av1-pending");
      if (wr != 0) {
         if (VideoLogOnce(&core->logged, AV1_LOG_END_PENDING)) {
            DebugPrintf("video: %s FAIL object=%s field=pending.wait "
                        "value=%llu ret=%d texture=%u frame=%u (av1: the previous "
                        "job's CDF cannot be read back)\n", n.end, n.object,
                        (unsigned long long)a.pending.fence, wr,
                        a.pending.texture, frame);
         }
         d3d10umd_vidav1::PendingInit(a.pending);
         return wr == -ENODEV ? -ENODEV : -EIO;
      }
   }

   const uint32_t tex = a.pending.texture;
   void *transfer = NULL;
   const uint8_t *job = (const uint8_t *)core_map(
      core, a.job.res, VCORE_MAP_READ | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)a.layout.Job.Size, &transfer);
   if (!job || tex >= (uint32_t)d3d10umd_vidav1::SURFACE_COUNT ||
       !a.surfaces[tex].Cdf) {
      if (job)
         core_unmap_buffer(core, transfer);
      if (VideoLogOnce(&core->logged, AV1_LOG_END_PENDING)) {
         DebugPrintf("video: %s FAIL object=%s field=pending.cdf "
                     "value=%s texture=%u frame=%u (av1)\n", n.end, n.object,
                     job ? "no-copy" : "map-failed", tex, frame);
      }
      d3d10umd_vidav1::PendingInit(a.pending);
      return -EIO;
   }
   vcodec_av1_cdf_finish(&a.pending_pic, a.pending_src_default ? NULL : a.pending_src,
                         job + a.layout.Job.CdfOut.Offset, a.surfaces[tex].Cdf);
   core_unmap_buffer(core, transfer);
   d3d10umd_vidav1::PendingInit(a.pending);
   return 0;
}

/* 当前纹理号的内部参考面与 CDF 副本：首次用作当前帧时建（按解码器的布局），之后
 * 一直用这一块。三个地址写进表面表的这一项（库要求提交前写好当前帧的三个地址）。
 * 回 0 成功。 */
static int
av1_surface_for(VideoCoreDecoder *core, uint32_t tex, uint32_t frame)
{
   const VideoCoreDecNames &n = names_of(core);
   CoreAv1 &a = core->fmt->av1;
   if (!a.ref[tex].res) {
      if (core_alloc_block(core, a.layout.Ref.Size, &a.ref[tex],
                           "av1 reference surface") != 0) {
         if (VideoLogOnce(&core->logged, AV1_LOG_END_REF)) {
            DebugPrintf("video: %s FAIL object=%s "
                        "field=referenceSurface value=%u bytes=%llu frame=%u "
                        "(av1)\n", n.end, n.object, tex,
                        (unsigned long long)a.layout.Ref.Size, frame);
         }
         return -1;
      }
   }
   if (!a.cdf_base[tex]) {
      a.cdf_base[tex] = malloc((size_t)VCODEC_AV1_CDF_COPY_SIZE + 63u);
      if (!a.cdf_base[tex]) {
         if (VideoLogOnce(&core->logged, AV1_LOG_END_REF)) {
            DebugPrintf("video: %s FAIL object=%s field=cdfCopy "
                        "value=%u bytes=%u frame=%u (av1: out of memory)\n", n.end,
                        n.object, tex, (unsigned)VCODEC_AV1_CDF_COPY_SIZE, frame);
         }
         return -1;
      }
      uint8_t *cdf =
         (uint8_t *)(((uintptr_t)a.cdf_base[tex] + 63u) & ~(uintptr_t)63u);
      memset(cdf, 0, VCODEC_AV1_CDF_COPY_SIZE);
      a.surfaces[tex].Cdf = cdf;
   }
   VCODEC_AV1_SURFACE &s = a.surfaces[tex];
   s.LumaAddr = a.ref[tex].va;
   s.ChromaAddr = a.ref[tex].va + a.layout.Ref.ChromaOffset;
   s.MvAddr = a.ref[tex].va + a.layout.Ref.MvOffset;
   return 0;
}

/* 作业槽 → 输出目标（后处理器直接写纹理自己的两个平面，没有紧凑区与转换）→
 * 缓冲集合 → 每帧的取舍（位深与输出格式、纹理号）→ 取回上一帧的 CDF → 等关键帧
 * → 输出布局 → 内部参考面与 CDF 副本 → 32 位地址 → CDF 的源 → 映射 → 组库输入
 * （PrepareAv1Build）→ vcodec_av1_build_ex 与跨帧推导 → 提交到作业上下文 → 表面表
 * 写回、记在途作业 → 作业上下文 → 主上下文的栅栏接力 → 视频 → 3D 的等待、记栅栏值。
 * 接力失败时 CPU 等作业上下文上的这一帧，输出资源记 0（已经完成）。 */
static VideoCoreDecOutcome
core_end_frame_av1_body(VideoCoreDecoder *core, SubmitBindings &b,
                        const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                        const char **mark)
{
   using namespace d3d10umd_vidav1;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreAv1 &a = core->fmt->av1;

   if (!core->node_job || !in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res || !b.ring) {
      if (VideoLogOnce(log, AV1_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot "
                     "value=%u slotCount=%u av1Context=%p frame=%u (av1)\n", n.end,
                     n.object, slot, (unsigned)b.slot_count,
                     core->node_job, frame);
      }
      return rejected;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面表，跨帧的参考与 CDF
    * 副本不可信：置"等关键帧"（缓冲集合不成立与已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 1, log, AV1_LOG_END_OUT, " (av1)", &target) != 0)
      return rejected;

   const d3d10umd_viddec::FrameBufferCheck set = CheckAv1FrameBuffers(in->buffers);
   if (set.check.status != d3d10umd_viddec::BUFFERSET_OK) {
      if (VideoLogOnce(log, AV1_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "counts=%u/%u/%u/%u frame=%u slot=%u (av1: one picture "
                     "parameters, one tile control of 1..128 DXVA_Tile_AV1 and one "
                     "bitstream per frame; no quant matrix)\n", n.end, n.object,
                     d3d10umd_viddec::BufferSetFieldText(set.check.status),
                     set.value, in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], frame, slot);
      }
      *mark = NULL;
      return rejected;
   }
   const uint32_t tile_count = set.check.sliceCount;
   DXVA_PicParams_AV1 pic;
   DXVA_Tile_AV1 tiles[TILE_MAX];
   memcpy(&pic, in->pic, sizeof pic);
   memcpy(tiles, in->slices, sizeof(DXVA_Tile_AV1) * tile_count);

   const FrameCheck fc = CheckFrame(pic, target.dxgi);
   if (fc.status != FRAME_OK) {
      if (VideoLogOnce(log, fc.status == FRAME_BIT_DEPTH ? AV1_LOG_END_FRAME
                                                         : AV1_LOG_END_CUR_PIC)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "outputFormat=%u frame=%u slot=%u (av1: %s)\n", n.end,
                     n.object, fc.field, fc.value, target.dxgi, frame, slot,
                     fc.status == FRAME_BIT_DEPTH
                        ? "8-bit streams go to NV12 and 10-bit streams to P010"
                        : "texture index outside 0..127");
      }
      return rejected;
   }
   const uint32_t cur = pic.CurrPicTextureIndex;

   /* 本帧的尺寸不超过建解码器时的布局（解码器级块、每作业块与内部参考面都按它
    * 建）：放大后的宽与高（库按同一界再核一次）。 */
   const d3d10umd_viddec::CodedSizeCheck cs =
      CheckCodedSize(pic, a.layout.Width, a.layout.Height);
   if (!cs.ok) {
      if (VideoLogOnce(log, AV1_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u limit=%u "
                     "decoder=%ux%u frame=%u slot=%u (av1: the decoder blocks and "
                     "reference surfaces are sized from the decoder description; "
                     "create a larger decoder)\n", n.end, n.object, cs.field,
                     cs.value, cs.limit, b.width, b.height, frame, slot);
      }
      return rejected;
   }

   /* 上一个作业的 CDF 取回（本解码器同一时刻只有一个在途作业）。 */
   const int dr = av1_drain(core, frame, &sink->lost);
   if (dr != 0) {
      *mark = dr == -ENODEV ? "device-lost" : "cdf-readback";
      if (dr == -ENODEV)
         return outcome(VIDEO_DEC_DEVICE_LOST, "CDF", 0u);
      return outcome(VIDEO_DEC_FAILED, "CDF", 0u);
   }

   const FrameAdmitStatus admit = AdmitFrame(a.wait, pic);
   if (admit == ADMIT_NOT_KEYFRAME) {
      if (VideoLogOnce(log, AV1_LOG_END_KEYFRAME)) {
         DebugPrintf("video: %s REJECT object=%s field=frame_type "
                     "value=%u frame=%u slot=%u (av1: waiting for a keyframe after a "
                     "failed submit)\n", n.end, n.object,
                     (unsigned)pic.format.frame_type, frame, slot);
      }
      *mark = NULL;
      return rejected;
   }
   if (admit == ADMIT_KEYFRAME_RECOVER) {
      InvalidateSurfaces(a.surfaces);
      if (VideoLogOnce(log, AV1_LOG_END_RECOVER)) {
         DebugPrintf("video: %s av1 recovery (object=%s "
                     "field=keyframe value=%u frame=%u; every texture index's "
                     "reference and CDF copy is invalidated)\n", n.end, n.object,
                     cur, frame);
      }
   }

   const OutputLayout ol = OutputLayoutFor(target.dxgi, target.stride,
                                           target.alignedHeight, pic.width,
                                           pic.height);
   if (ol.status != OUTPUT_OK) {
      if (VideoLogOnce(log, AV1_LOG_END_LAYOUT)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%llu "
                     "outputFormat=%u frame=%u %ux%u (av1)\n", n.end, n.object,
                     ol.field, (unsigned long long)ol.value, target.dxgi, frame,
                     (unsigned)pic.width, (unsigned)pic.height);
      }
      *mark = "layout";
      return rejected;
   }

   if (av1_surface_for(core, cur, frame) != 0) {
      *mark = "reference-surface";
      return rejected;
   }

   const uint64_t stream_va = b.slot[slot].bitstream_va;
   if (stream_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, AV1_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX frame=%u slot=%u (av1: the "
                     "video unit takes 32-bit addresses)\n", n.end, n.object,
                     (unsigned long long)stream_va, frame, slot);
      }
      return rejected;
   }

   /* CDF 的源：primary ref 那一帧的副本，或默认表。源的内容先存一份快照，作业
    * 完成后 finish 用同一份（期间源纹理号可能被后面的帧改写）。 */
   const uint32_t src_tex = vcodec_av1_primary_ref_texture(&pic, a.surfaces);
   const uint8_t *src = src_tex != (uint32_t)INVALID_TEXTURE ? a.surfaces[src_tex].Cdf
                                                             : NULL;
   if (src)
      memcpy(a.pending_src, src, VCODEC_AV1_CDF_COPY_SIZE);

   const uint32_t stream_cap = cap32(b.slot[slot].bitstream_size);
   void *stream_transfer = NULL;
   void *dec_transfer = NULL;
   void *job_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, stream_cap,
      &stream_transfer);
   uint8_t *dec_cpu = (uint8_t *)core_map(
      core, a.dec.res, VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)a.layout.Dec.Size, &dec_transfer);
   uint8_t *job_cpu = (uint8_t *)core_map(
      core, a.job.res, VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)a.layout.Job.Size, &job_transfer);
   if (!stream || !dec_cpu || !job_cpu) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (dec_cpu)
         core_unmap_buffer(core, dec_transfer);
      if (job_cpu)
         core_unmap_buffer(core, job_transfer);
      if (VideoLogOnce(log, AV1_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=NULL "
                     "frame=%u slot=%u (av1)\n", n.end, n.object,
                     !stream ? "bitstream.cpu" : !dec_cpu ? "decoderBlock.cpu"
                                                          : "jobBlock.cpu",
                     frame, slot);
      }
      *mark = "map";
      return rejected;
   }

   vcodec_av1_cdf_prepare(&pic, src ? a.pending_src : NULL,
                          job_cpu + a.layout.Job.CdfIn.Offset);

   /* 组库输入（PrepareAv1Build）：图像参数、tile 表、表面表与输出目标由本层的
    * 地址填进去，写表清零后随它交出。 */
   BuildResources res;
   memset(&res, 0, sizeof res);
   res.streamGpu = (uint32_t)stream_va;
   res.streamCpu = stream;
   res.streamLength = in->stream_bytes;
   res.streamCapacity = stream_cap;
   res.av1_tile_size_bytes = in->tileSizeBytes;
   res.decGpu = a.dec.va;
   res.decCpu = dec_cpu;
   res.cdfInGpu = a.job.va + a.layout.Job.CdfIn.Offset;
   res.cdfOutGpu = a.job.va + a.layout.Job.CdfOut.Offset;
   res.outputAddr = target.luma;
   res.outputStride = ol.stride;
   res.outputHeightAligned = ol.heightAligned;
   res.outputFormat = ol.ppFormat;
   res.decoderLayout = &a.layout;
   FrameBuild build;
   PrepareAv1Build(pic, tiles, tile_count, a.surfaces, res, &build);

   VCODEC_AV1_BUILD_OUT bo;
   VCODEC_AV1_ERROR err;
   memset(&bo, 0, sizeof bo);
   memset(&err, 0, sizeof err);
   const uint32_t build_ret = vcodec_av1_build_ex(&build.bin, &bo, &err);
   VCODEC_AV1_FRAME derived;
   memset(&derived, 0, sizeof derived);
   VCODEC_LAYOUT_ERROR derr;
   memset(&derr, 0, sizeof derr);
   const uint32_t state_ret = build_ret == VCODEC_AV1_BUILD_OK
      ? vcodec_av1_state_derive(&pic, a.surfaces, &derived, &derr)
      : VCODEC_AV1_STATE_OK;
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, dec_transfer);
   core_unmap_buffer(core, job_transfer);

   if (build_ret != VCODEC_AV1_BUILD_OK || state_ret != VCODEC_AV1_STATE_OK) {
      const bool build_bad = build_ret != VCODEC_AV1_BUILD_OK;
      /* 写表核对层拒绝时（WTAB）另写出错条目的寄存器偏移与核对层的原因码，其它
       * 原因码这两项是 0。 */
      if (VideoLogOnce(log, build_bad ? AV1_LOG_END_BUILD : AV1_LOG_END_STATE)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=%u "
                     "code=%s reg=0x%03X subcode=%u frame=%u slot=%u entries=%u "
                     "tiles=%u stream=%u decoder=%ux%u bitDepth=%u tileCols=%u "
                     "(av1)\n",
                     n.end, n.object,
                     build_bad ? (err.Field ? err.Field : "build")
                               : (derr.Field ? derr.Field : "state"),
                     build_bad ? err.Value : derr.Value,
                     build_bad ? vcodec_av1_build_reason_name(build_ret)
                               : vcodec_av1_state_reason_name(state_ret),
                     build_bad ? err.Reg : 0u, build_bad ? err.SubCode : 0u,
                     frame, slot, (unsigned)build.table.Count, tile_count,
                     in->stream_bytes, a.layout.Width, a.layout.Height,
                     a.layout.BitDepth, a.layout.TileCols);
      }
      *mark = "build";
      return rejected;
   }
   if (bo.MissingRefs != 0u && VideoLogOnce(log, AV1_LOG_END_MISSING)) {
      DebugPrintf("video: %s av1 missing references treated as the current "
                  "frame (object=%s field=frame_refs mask=0x%X frame=%u)\n", n.end,
                  n.object, bo.MissingRefs, frame);
   }

   /* 3D → 作业上下文：提交解码之前 flush 3D 上下文的批次，并在作业上下文上 GPU 等
    * VM 栅栏到它的提交点（上下文换成作业上下文）。作业槽记账交给一份只在这里用的
    * 环，主上下文的环下面记接力值。 */
   SubmitBindings b2 = b;
   JobSlotRing job_ring;
   d3d10umd_viddec::JobSlotRingInit(job_ring);
   core_node_bindings(core, core->node_job, &b2);
   b2.ring = &job_ring;
   const VideoSubmitOutcome sync = (VideoSubmitOutcome)core->ops.sync_before(
      core->ops.ctx, &b2, &sink->lost);
   if (sync != VIDEO_SUBMIT_OK) {
      *mark = "3D->video";
      return outcome(sync == VIDEO_SUBMIT_DEVICE_LOST ? VIDEO_DEC_DEVICE_LOST
                                                      : VIDEO_DEC_FAILED,
                     "3D->video", 0u);
   }

   uint64_t av1_fence = 0u;
   const VideoSubmitOutcome so = (VideoSubmitOutcome)core->ops.submit(
      core->ops.ctx, &b2, &build.table, log, AV1_LOG_END_SUBMIT, frame, 0u, " (av1)",
      &av1_fence, &sink->lost);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, av1_fence);
   }

   /* 本帧的元数据写进表面表（宽高、order hint、OrderHints[8] 等由下一帧的跨帧推导
    * 读，不依赖作业的结果）；CDF 在作业完成后由下一次结束帧取回。 */
   vcodec_av1_surface_commit(&pic, a.surfaces, &derived, a.surfaces[cur].LumaAddr,
                             a.surfaces[cur].ChromaAddr, a.surfaces[cur].MvAddr,
                             a.surfaces[cur].Cdf);
   a.pending.active = true;
   a.pending.fence = av1_fence;
   a.pending.texture = cur;
   a.pending_pic = pic;
   a.pending_src_default = (src == NULL);

   /* 作业上下文 → 主上下文的接力：在作业上下文的栅栏上等本帧提交（av1_fence），
    * 在主上下文的栅栏上信号；作业槽与输出资源记主上下文的值，再走各格式共用的收尾
    * （视频 → 3D 的等待、记栅栏值）。两份上下文都交给回调。 */
   int chain_lost = 0;
   const uint64_t node1_fence = core->ops.chain_fence(
      core->ops.ctx, core->node_home, core->node_job, av1_fence, b.last_submitted,
      log, AV1_LOG_END_CHAIN, frame, "av1", &chain_lost);
   uint64_t out_fence = node1_fence;
   CorePost post = CORE_POST_OK;
   if (node1_fence != 0u) {
      (void)d3d10umd_viddec::JobSlotCommit(*b.ring, slot, node1_fence);
      post = core_after_decode(core, &b, in, sink, &target, pic.bitdepth,
                               node1_fence, NULL, " (av1)");
   } else if (chain_lost) {
      core_lost(sink, av1_fence, 0u, "av1-chain");
      *mark = "device-lost";
      return outcome(VIDEO_DEC_DEVICE_LOST, "Chain", av1_fence);
   } else {
      const int wr = core_cpu_wait(core, core->node_job, av1_fence, &sink->lost,
                                   "av1-wait");
      if (wr != 0) {
         *mark = wr == -ENODEV ? "device-lost" : "wait-fence";
         if (wr == -ENODEV)
            return outcome(VIDEO_DEC_DEVICE_LOST, "Wait", av1_fence);
         return outcome(VIDEO_DEC_FAILED, "Wait", av1_fence);
      }
      if (sink->record)
         sink->record(sink->ctx, 0u);
      out_fence = 0u;
   }
   /* 提交成功：表面表已写回；提交之后的收尾失败不影响参考，不置等待。 */
   *mark = NULL;
   a.frames++;

   if (VideoLogOnce(log, AV1_LOG_END_DONE)) {
      DebugPrintf("video: %s av1 decoder slot=%u frame=%u fence=%llu node1=%llu "
                  "entries=%u tiles=%u stream=%u texture=%u primaryRef=%u "
                  "defaultCdf=%u grain=%u bitDepth=%u outputFormat=%u out=0x%X "
                  "stride=%u aligned=%u\n", n.end, slot, frame,
                  (unsigned long long)av1_fence, (unsigned long long)node1_fence,
                  (unsigned)build.table.Count, bo.TileCount, in->stream_bytes, cur,
                  bo.PrimaryRefTexture, bo.DefaultCdf, bo.ApplyGrain,
                  (unsigned)pic.bitdepth, target.dxgi, target.luma, ol.stride,
                  ol.heightAligned);
   }
   return outcome_of_post(post, out_fence);
}

/* 结束帧的 AV1 路径：主体失败时按它给的原因置"等关键帧"。 */
VideoCoreDecOutcome
core_end_frame_av1(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_av1_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      av1_mark_failed(core, mark);
   return o;
}

}  /* namespace rkvcore_dec */
