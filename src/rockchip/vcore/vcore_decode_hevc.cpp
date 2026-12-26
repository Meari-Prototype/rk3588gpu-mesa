/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_hevc.cpp --
 *    解码器公共层 HEVC 的结束帧（vcore_decode_endframe.cpp 的
 *    VideoCoreDecEndFrame 按格式分派到 core_end_frame_hevc）。从 vcore_decode.cpp 的
 *    "HEVC"一节原样搬来；
 *    用到的公共工具、跨帧状态与限频位见 vcore_decode_priv.h。
 */
// 文档：VID-D11V-DEC

#include "vcore_decode_priv.h"

namespace rkvcore_dec {

/* ---- HEVC ---- */

/* 提交失败或设备丢失之后置"等 IRAP 帧"，一行原因（每解码器只写第一次）。 */
static void
hevc_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_vidhevc::RecoveryWaitMarkFailed(core->fmt->hevc.wait);
   if (VideoLogOnce(&core->logged, HEVC_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s hevc waits for an IRAP frame (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 作业槽 → 输出目标（P010 是紧凑区）→ 当前帧有效 → 编码尺寸 → colmv → 32 位
 * 地址 → 映射 → 组库输入（PrepareHevcFrame：缓冲集合、等 IRAP 帧、片的复制计划、
 * 表面号表）→ vcodec_hevc_build → 收尾。提交失败或设备丢失后等 IRAP 帧。 */
static VideoCoreDecOutcome
core_end_frame_hevc_body(VideoCoreDecoder *core, SubmitBindings &b,
                         const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                         const char **mark)
{
   using namespace d3d10umd_vidhevc;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreHevc &h = core->fmt->hevc;

   if (!in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res || !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, HEVC_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=jobSlot value=%u slotCount=%u frame=%u (hevc)\n",
                     n.end, n.object, slot, (unsigned)b.slot_count, frame);
      }
      return rejected;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面号表，后续帧会引用没有
    * 解出的表面：置"等 IRAP 帧"（缓冲集合不成立与已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 0, log, HEVC_LOG_END_OUT, " (hevc)", &target) != 0)
      return rejected;

   DXVA_PicParams_HEVC pic;
   memcpy(&pic, in->pic, sizeof(pic));
   if (PicEntryInvalid(pic.CurrPic)) {
      if (VideoLogOnce(log, HEVC_LOG_END_SURFACE)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (invalid) frame=%u "
                     "slot=%u (hevc)\n", n.end, n.object,
                     (unsigned)pic.CurrPic.bPicEntry, frame, slot);
      }
      return rejected;
   }
   /* 编码尺寸不超过解码器级块的界（行缓冲与 colmv 按建解码器时的宽高建）。 */
   const d3d10umd_viddec::CodedSizeCheck cs = CheckCodedSize(pic, b.width, b.height);
   if (!cs.ok) {
      if (VideoLogOnce(log, HEVC_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u limit=%u decoder=%ux%u frame=%u slot=%u (hevc: the "
                     "row buffer and colmv blocks are sized from the decoder "
                     "description; create a larger decoder)\n", n.end, n.object,
                     cs.field, cs.value, cs.limit, b.width, b.height, frame, slot);
      }
      return rejected;
   }

   const uint32_t cur = PicEntryIndex(pic.CurrPic);
   /* 本帧实际编码尺寸的 colmv 字节数（与建解码器时同一份 ComputeBlockSizes），
    * 不再按 maxCodedExtent 的上界一次分配。 */
   const d3d10umd_vidhevc::CodedSize fsz =
      d3d10umd_vidhevc::PictureCodedSize(pic);
   const d3d10umd_vidhevc::BlockSizesResult fbs =
      d3d10umd_vidhevc::ComputeBlockSizes(
         fsz.width, fsz.height, d3d10umd_vidhevc::PictureBitDepth(pic),
         d3d10umd_vidcaps::BitstreamBufferSize(fsz.width, fsz.height));
   const uint64_t colmv_need =
      fbs.status == d3d10umd_vidhevc::BLOCKS_OK ? fbs.sizes.colmvSize
                                                : b.colmv_size;
   const uint32_t colmv = core_colmv_gpu(core, cur, colmv_need);
   if (colmv == 0u) {
      if (VideoLogOnce(log, HEVC_LOG_END_COLMV)) {
         DebugPrintf("video: %s FAIL object=%s "
                     "field=surfaceIndex value=%u colmv=0 frame=%u slot=%u "
                     "(hevc)\n", n.end, n.object, cur, frame, slot);
      }
      return rejected;
   }

   /* 视频单元只取 32 位地址：码流块、私有表与行缓冲的地址超过 4 GiB 时写原因
    * 拒绝，不截断。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t priv_va = b.slot[slot].priv_va;
   const uint64_t rcb_va = b.rowbuf_va;
   if (stream_va > 0xFFFFFFFFull || priv_va > 0xFFFFFFFFull ||
       rcb_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, HEVC_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX priv=0x%llX rcb=0x%llX "
                     "frame=%u slot=%u (hevc: the video unit takes 32-bit "
                     "addresses)\n", n.end, n.object, (unsigned long long)stream_va,
                     (unsigned long long)priv_va, (unsigned long long)rcb_va,
                     frame, slot);
      }
      return rejected;
   }

   /* 码流块（可读写：片段在这里前移，库把补齐处清零）与私有表（库写 SPS/PPS、
    * 参考集与缩放三段）的 CPU 指针。 */
   const uint32_t streamCap = cap32(b.slot[slot].bitstream_size);
   const uint32_t privCap = cap32(b.slot[slot].priv_size);
   void *stream_transfer = NULL;
   void *priv_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED, streamCap,
      &stream_transfer);
   uint8_t *priv = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                       VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                       privCap, &priv_transfer);
   if (!stream || !priv) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (priv)
         core_unmap_buffer(core, priv_transfer);
      if (VideoLogOnce(log, HEVC_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u frame=%u slot=%u (hevc)\n", n.end, n.object,
                     stream ? "priv.cpu" : "bitstream.cpu",
                     stream ? privCap : streamCap, frame, slot);
      }
      return rejected;
   }

   BuildResources res;
   memset(&res, 0, sizeof res);
   res.streamCpu = stream;
   res.streamGpu = (uint32_t)stream_va;
   res.streamCapacity = streamCap;
   res.privCpu = priv;
   res.privGpu = (uint32_t)priv_va;
   res.rcbGpu = (uint32_t)rcb_va;
   OutputTarget t;
   t.lumaGpu = target.luma;
   t.colmvGpu = colmv;
   t.stride = target.stride;
   t.heightAligned = target.alignedHeight;
   t.bitDepth = 0u;

   const DXVA_Qmatrix_HEVC *qm = (const DXVA_Qmatrix_HEVC *)in->qm;
   FramePrepare *prep = (FramePrepare *)malloc(sizeof(FramePrepare));
   if (!prep) {
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      DebugPrintf("video: %s FAIL object=%s field=prepare "
                  "value=%u B (out of memory) frame=%u (hevc)\n", n.end, n.object,
                  (unsigned)sizeof(FramePrepare), frame);
      return outcome(VIDEO_DEC_OUT_OF_MEMORY, "EndFrame", 0u);
   }
   const FramePrepareStatus ps = PrepareHevcFrame(
      h.wait, h.table, pic, qm, (const DXVA_Slice_HEVC_Short *)in->slices,
      in->buffers, in->slice_cap, in->stream_bytes, res, t, target.compact != 0,
      prep);
   if (ps != FRAME_PREPARE_OK) {
      *mark = (ps == FRAME_PREPARE_BUFFERS || ps == FRAME_PREPARE_NOT_IRAP)
                 ? NULL : "prepare";
      uint32_t bit = HEVC_LOG_END_BUFFERS;
      const char *why = "";
      switch (ps) {
      case FRAME_PREPARE_BUFFERS:
         why = prep->rangeExt ? "range extension is not supported"
                              : "one picture parameters, one bitstream and "
                                "1..N slice controls per frame; quant matrix "
                                "optional";
         break;
      case FRAME_PREPARE_STREAM:
         bit = HEVC_LOG_END_STREAM;
         why = "frame larger than the job slot bitstream block";
         break;
      case FRAME_PREPARE_NOT_IRAP:
         bit = HEVC_LOG_END_IRAP;
         why = "waiting for an IRAP frame after a failed submit";
         break;
      case FRAME_PREPARE_BIT_DEPTH:
         bit = HEVC_LOG_END_DEPTH;
         why = "10-bit stream needs a P010 output";
         break;
      case FRAME_PREPARE_SLICES:
         bit = HEVC_LOG_END_SLICES;
         why = "slice segments must be complete, in order and not overlap";
         break;
      case FRAME_PREPARE_SURFACE:
         bit = HEVC_LOG_END_SURFACE;
         why = "current surface not in the surface table";
         break;
      default:
         bit = HEVC_LOG_END_PREPARE;
         why = "caller error";
         break;
      }
      if (VideoLogOnce(log, bit)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u counts=%u/%u/%u/%u stream=%u frame=%u slot=%u "
                     "(hevc: %s)\n", n.end, n.object,
                     prep->field ? prep->field : "?", prep->value,
                     in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], in->stream_bytes,
                     frame, slot, why);
      }
      free(prep);
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }
   if (prep->recovered && VideoLogOnce(log, HEVC_LOG_END_RECOVER)) {
      DebugPrintf("video: %s hevc recovery (object=%s "
                  "field=IrapPicFlag value=1 IdrPicFlag=%u poc=%d surface=%u "
                  "frame=%u)\n", n.end, n.object, (unsigned)pic.IdrPicFlag,
                  (int)pic.CurrPicOrderCntVal, prep->surfaceIndex, frame);
   }
   /* 恢复帧是 CRA/BLA 时跳过它的前导图像（POC 小于恢复帧的非 IRAP 图像引用恢复点
    * 之前没有解出的图像）。跳过是恢复的一部分，不再置等待。 */
   if (LeadingSkipAdmit(h.leading, pic, prep->recovered) == LEADING_SKIP) {
      if (VideoLogOnce(log, HEVC_LOG_END_LEADING)) {
         DebugPrintf("video: %s REJECT object=%s field=CurrPicOrderCntVal "
                     "value=%d recoveryPoc=%d skipped=%u frame=%u slot=%u (hevc: "
                     "leading picture of the CRA/BLA recovery frame)\n", n.end,
                     n.object, (int)pic.CurrPicOrderCntVal, (int)h.leading.poc,
                     h.leading.skipped, frame, slot);
      }
      *mark = NULL;
      free(prep);
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }
   if (prep->moved && VideoLogOnce(log, HEVC_LOG_END_MOVED)) {
      DebugPrintf("video: %s hevc slice segments moved together "
                  "(object=%s field=BSNALunitDataLocation "
                  "value=%u slices=%u stream=%u packed=%u frame=%u)\n", n.end,
                  n.object,
                  ((const DXVA_Slice_HEVC_Short *)in->slices)[0].BSNALunitDataLocation,
                  prep->sliceCount, in->stream_bytes, prep->streamBytes, frame);
   }
   if (prep->lib.missingCount != 0u && VideoLogOnce(log, HEVC_LOG_END_MISSING)) {
      DebugPrintf("video: %s hevc references not in the surface table "
                  "(object=%s field=RefPicList count=%u first=%u "
                  "frame=%u; the library uses the error reference)\n", n.end,
                  n.object, prep->lib.missingCount, prep->lib.missing[0], frame);
   }

   /* 没有可用参考时的错误参考：解码器自有的灰色表面。位深与本帧不符时
    * （Main10 收 8 位码流）按本帧的位深重建一次；建失败或没建成时为空，
    * 库退回"错误参考是当前帧"。 */
   VCODEC_HEVC_SURFACE gray_in;
   memset(&gray_in, 0, sizeof gray_in);
   if (core->gray_bit_depth != 0u) {
      if (core->gray_bit_depth != prep->bitDepth)
         (void)core_gray_build(core, prep->bitDepth);
      if (core->gray_bit_depth != 0u) {
         gray_in.LumaGpu = (uint32_t)core->gray_luma.va;
         gray_in.ColmvGpu = (uint32_t)core->gray_colmv.va;
         gray_in.Stride = core->gray_stride;
         gray_in.HeightAligned = core->gray_height;
         gray_in.BitDepth = core->gray_bit_depth;
         gray_in.ColmvValid = 1u;
         prep->in.GrayErrorSurface = &gray_in;
      }
   }

   RKG_VID_SUB_PRIV write_table;
   VCODEC_HEVC_BUILD_OUT out;
   VCODEC_HEVC_ERROR err;
   memset(&write_table, 0, sizeof(write_table));
   memset(&out, 0, sizeof(out));
   memset(&err, 0, sizeof(err));
   const uint32_t build_ret = vcodec_hevc_build(&prep->in, &write_table, &out, &err);
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, priv_transfer);
   if (build_ret != VCODEC_HEVC_OK) {
      if (VideoLogOnce(log, HEVC_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u code=%u (%s) reg=0x%03X subcode=%u frame=%u slot=%u "
                     "slices=%u stream=%u (hevc)\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_hevc_reason_name(build_ret),
                     err.Value, build_ret, vcodec_hevc_reason_name(build_ret),
                     err.Reg, err.SubCode, frame, slot, prep->sliceCount,
                     prep->streamBytes);
      }
      *mark = "build";
      free(prep);
      return rejected;
   }
   if (out.MissingRefs != 0u && VideoLogOnce(log, HEVC_LOG_END_REFS)) {
      const char *kind = out.ErrorGray ? "gray"
                        : (out.ErrorIsCurrent ? "current" : "nearest");
      DebugPrintf("video: %s hevc missing references replaced by the "
                  "error reference (object=%s field=MissingRefs "
                  "value=0x%X frame=%u; error_ref=%s)\n", n.end, n.object,
                  out.MissingRefs, frame, kind);
   }

   /* 收尾：3D → 视频的等待、提交、视频 → 3D 的等待、P010 转换（位深与交给库的
    * 相同）、记栅栏值。提交失败或设备丢失后等 IRAP 帧。 */
   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, HEVC_LOG_END_SUBMIT, " (hevc)",
      &target, prep->bitDepth, &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      free(prep);
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面号表写回，当前号记已提交。提交之后的收尾失败不影响参考，
    * 不置等待。 */
   *mark = NULL;
   h.table = prep->tableAfter;
   (void)SurfaceMarkCommitted(h.table, prep->surfaceIndex);

   if (VideoLogOnce(log, HEVC_LOG_END_DONE)) {
      DebugPrintf("video: %s hevc decoder slot=%u frame=%u fence=%llu "
                  "entries=%u slices=%u stream=%u packed=%u pps=%u st=0x%X "
                  "lt=%u missing=0x%X surface=%u bits=%u compact=%d\n", n.end, slot,
                  frame, (unsigned long long)next_fence,
                  (unsigned)write_table.Count, prep->sliceCount, in->stream_bytes,
                  prep->streamBytes, out.PpsId, out.StWritten, out.LtWritten,
                  out.MissingRefs, prep->surfaceIndex, prep->bitDepth,
                  target.compact);
   }
   free(prep);
   return outcome_of_post(post, next_fence);
}

/* 结束帧的 HEVC 路径：主体失败时按它给的原因置"等 IRAP 帧"。 */
VideoCoreDecOutcome
core_end_frame_hevc(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_hevc_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      hevc_mark_failed(core, mark);
   return o;
}

}  /* namespace rkvcore_dec */
