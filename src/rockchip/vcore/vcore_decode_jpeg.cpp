/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_jpeg.cpp --
 *    解码器公共层 JPEG 类格式（rkjpegd）的结束帧（vcore_decode_endframe.cpp 的
 *    VideoCoreDecEndFrame 按格式分派到 core_end_frame_jpeg）。从 vcore_decode.cpp 的
 *    JPEG 一段（从"结束帧的 JPEG 路径"的说明注释起）原样搬来；
 *    用到的公共工具、跨帧状态与限频位见 vcore_decode_priv.h。
 */
// 文档：VID-D11V-JPEG

#include "vcore_decode_priv.h"

namespace rkvcore_dec {

/* 结束帧的 JPEG 路径：回调表与作业槽 → 缓冲集合（VideoJpegState.h 的
 * JpegBufferSetRule）→ 输出目标（直接写应用表面）→ 输出描述（JpegOutputDesc）→
 * 码流块与辅助块的 CPU 映射 → 组库输入（PrepareJpegBuild）→ vcodec_jpeg_build →
 * 4:0:0 图经 sink->chroma_fill 填色度 → 收尾（sync_before → submit → sync_after →
 * record）。
 *
 * 色度填充必须在 sync_before 之前：填充在 3D 上下文上提交，sync_before 让视频作业
 * 等 3D 已提交的工作，次序因此是"先填色度、再跑视频作业"。填充失败时不提交（应用
 * 表面保持旧内容），本层报 FAILED、stage "chroma-fill"。库没有跨帧状态：失败不置
 * 等待，也没有表面号表要写回。 */
static VideoCoreDecOutcome
core_end_frame_jpeg_body(VideoCoreDecoder *core, SubmitBindings &b,
                         const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   using d3d10umd_viddec::BufferSetFieldText;
   using d3d10umd_viddec::BUFFERSET_OK;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   const char *tag = " (jpeg)";

   /* 4:0:0 图的色度要经调用方的 3D 上下文填成 0x80，而本帧是不是灰度图要在调库
    * 之后才知道：每一帧都要求这项回调。这不是帧内容问题，不置等待。 */
   if (!sink->chroma_fill) {
      if (VideoLogOnce(log, JPEG_LOG_END_SINK)) {
         DebugPrintf("video: %s REJECT object=%s field=chroma_fill value=NULL "
                     "frame=%u slot=%u (a 4:0:0 image's chroma plane is filled "
                     "through the 3D context)%s\n", n.end, n.object, frame, slot,
                     tag);
      }
      return rejected;
   }

   if (!in->pic || slot >= b.slot_count || !b.slot[slot].bitstream_res ||
       !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, JPEG_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot value=%u "
                     "slotCount=%u bitstream=%p aux=%p frame=%u%s\n", n.end,
                     n.object, slot, (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res : NULL,
                     slot < b.slot_count ? (void *)b.slot[slot].priv_res : NULL,
                     frame, tag);
      }
      return rejected;
   }

   const d3d10umd_viddec::FrameBufferCheck fset =
      d3d10umd_viddec::CheckFrameBuffersFor(
         in->buffers, d3d10umd_vidjpeg::JpegBufferSetRule());
   if (fset.check.status != BUFFERSET_OK) {
      if (VideoLogOnce(log, JPEG_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "counts=%u/%u/%u/%u/%u frame=%u slot=%u (one picture "
                     "parameters and one bitstream per frame; the quant matrix and "
                     "the huffman table are optional and there is no slice "
                     "control)%s\n", n.end, n.object,
                     BufferSetFieldText(fset.check.status), fset.value,
                     in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3],
                     in->buffers.count[4], frame, slot, tag);
      }
      return rejected;
   }

   /* 输出目标：direct = 1，取输出视图那一层的资源与层（解码直接写应用表面）。 */
   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 1, log, JPEG_LOG_END_TARGET, tag, &target) != 0)
      return rejected;

   d3d10umd_vidjpeg::JpegTarget jt;
   jt.luma = target.luma;
   jt.chroma = target.chroma;
   jt.pitch = target.stride;
   jt.alignedHeight = target.alignedHeight;
   d3d10umd_vidjpeg::JpegOutput output;
   const d3d10umd_vidjpeg::JpegOutputStatus ost =
      d3d10umd_vidjpeg::JpegOutputDesc(jt, target.dxgi, output);
   if (ost != d3d10umd_vidjpeg::JPEG_OUTPUT_OK) {
      if (VideoLogOnce(log, JPEG_LOG_END_OUTPUT)) {
         const uint32_t value =
            ost == d3d10umd_vidjpeg::JPEG_OUTPUT_LUMA ? target.luma
            : ost == d3d10umd_vidjpeg::JPEG_OUTPUT_PITCH ? target.stride
            : ost == d3d10umd_vidjpeg::JPEG_OUTPUT_CHROMA ? target.chroma
            : target.dxgi;
         DebugPrintf("video: %s REJECT object=%s field=%s value=0x%X "
                     "outputFormat=%u outputGpu=0x%X outputChroma=0x%X "
                     "outputPitch=%u alignedHeight=%u frame=%u slot=%u (the app "
                     "output surface does not meet the layout the jpeg decoder "
                     "writes)%s\n", n.end, n.object,
                     d3d10umd_vidjpeg::JpegOutputFieldText(ost), value, target.dxgi,
                     target.luma, target.chroma, target.stride,
                     target.alignedHeight, frame, slot, tag);
      }
      return rejected;
   }

   const uint32_t stream_cap = cap32(b.slot[slot].bitstream_size);
   const uint32_t aux_cap = cap32(b.slot[slot].priv_size);
   if (in->stream_bytes == 0u || in->stream_bytes > stream_cap) {
      if (VideoLogOnce(log, JPEG_LOG_END_STREAM)) {
         DebugPrintf("video: %s REJECT object=%s field=stream value=%u "
                     "capacity=%u frame=%u slot=%u (the frame is larger than the "
                     "job slot bitstream block)%s\n", n.end, n.object,
                     in->stream_bytes, stream_cap, frame, slot, tag);
      }
      return rejected;
   }
   if (aux_cap < VCODEC_JPEG_TABLE_SIZE) {
      if (VideoLogOnce(log, JPEG_LOG_END_TABLE)) {
         DebugPrintf("video: %s REJECT object=%s field=table capacity=%u "
                     "required=%u frame=%u slot=%u (the aux block holds the 1,280 "
                     "byte table buffer at offset 0)%s\n", n.end, n.object, aux_cap,
                     VCODEC_JPEG_TABLE_SIZE, frame, slot, tag);
      }
      return rejected;
   }

   /* CPU 映射：码流块可读可写（库在余量里补 EOI、清 0 到 16 字节对齐），辅助块
    * 写成表缓冲（库每帧写满前 1,280 字节）。 */
   void *stream_transfer = NULL;
   void *aux_transfer = NULL;
   uint8_t *stream = (uint8_t *)core_map(core, b.slot[slot].bitstream_res,
                                         VCORE_MAP_READ | VCORE_MAP_WRITE |
                                            VCORE_MAP_UNSYNCHRONIZED,
                                         stream_cap, &stream_transfer);
   uint8_t *aux = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                      aux_cap, &aux_transfer);
   if (!stream || !aux) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (aux)
         core_unmap_buffer(core, aux_transfer);
      if (VideoLogOnce(log, JPEG_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=NULL frame=%u "
                     "slot=%u%s\n", n.end, n.object, !stream ? "stream.cpu" :
                     "table.cpu", frame, slot, tag);
      }
      return rejected;
   }

   /* 组库输入与调库：库的拒绝写原因短名、字段与取值；写表本地核对拒绝时另写
    * 出错条目的寄存器偏移与子码。 */
   const VCODEC_JPEG_BUILD_IN bin = d3d10umd_vidjpeg::PrepareJpegBuild(
      *(const DXVA_PicParams_MJPEG *)in->pic, (const DXVA_QMatrix_MJPEG *)in->qm,
      (const DXVA_HuffmanTable_MJPEG *)in->huff,
      d3d10umd_vidjpeg::JpegSampling((d3d10umd_vidcaps::Codec)core->codec),
      (uint32_t)b.slot[slot].bitstream_va, stream, in->stream_bytes, stream_cap,
      (uint32_t)b.slot[slot].priv_va, aux, output);
   RKG_VID_SUB_PRIV write_table;
   VCODEC_JPEG_BUILD_OUT out;
   VCODEC_JPEG_ERROR err;
   memset(&write_table, 0, sizeof write_table);
   memset(&out, 0, sizeof out);
   memset(&err, 0, sizeof err);
   const uint32_t build_ret = vcodec_jpeg_build(&bin, &write_table, &out, &err);
   core_unmap_buffer(core, aux_transfer);
   core_unmap_buffer(core, stream_transfer);

   if (build_ret != VCODEC_JPEG_OK) {
      if (VideoLogOnce(log, JPEG_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=%u code=%u (%s) "
                     "reg=0x%03X subcode=%u frame=%u slot=%u entries=%u stream=%u "
                     "%s\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_jpeg_reason_name(build_ret),
                     err.Value, build_ret, vcodec_jpeg_reason_name(build_ret),
                     err.Reg, err.SubCode, frame, slot, (unsigned)write_table.Count,
                     in->stream_bytes, tag);
      }
      return rejected;
   }

   /* 码流缺 EOI：库已在余量里补了 FF D9（每解码器只写第一次）。 */
   if (out.EoiAppended != 0u && VideoLogOnce(log, JPEG_LOG_END_EOI)) {
      DebugPrintf("video: %s jpeg appends the end-of-image marker (object=%s "
                  "field=stream.eoi value=1 frame=%u slot=%u length=%u)%s\n",
                  n.end, n.object, frame, slot, in->stream_bytes, tag);
   }

   /* 4:0:0 图：硬件只写亮度，色度平面在这里填成 0x80。填充排在 sync_before
    * 之前（见本节开头的次序说明）；失败时不提交。 */
   if (out.Gray != 0u && sink->chroma_fill(sink->ctx) != 0) {
      if (VideoLogOnce(log, JPEG_LOG_END_CHROMA)) {
         DebugPrintf("video: %s FAIL object=%s field=chromaFill value=failed "
                     "frame=%u slot=%u (the 4:0:0 image's chroma plane is not "
                     "filled; the frame is not submitted)%s\n", n.end, n.object,
                     frame, slot, tag);
      }
      return outcome(VIDEO_DEC_FAILED, "chroma-fill", 0u);
   }

   /* 提交与收尾：sync_before → submit → sync_after → record。没有 P010 转换，也
    * 没有原生布局的拷贝。 */
   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, JPEG_LOG_END_SUBMIT, tag, &target, 8u,
      &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK)
      return outcome_of_submit(so, next_fence);

   if (VideoLogOnce(log, JPEG_LOG_END_DONE)) {
      DebugPrintf("video: %s jpeg decoder slot=%u frame=%u fence=%llu entries=%u "
                  "stream=%u outputFormat=%u gray=%u\n", n.end, slot, frame,
                  (unsigned long long)next_fence, (unsigned)write_table.Count,
                  in->stream_bytes, target.dxgi, out.Gray);
   }
   return outcome_of_post(post, next_fence);
}

/* 结束帧的 JPEG 外壳：库没有跨帧状态，失败不置等待，外壳只把主体的结果交回。 */
VideoCoreDecOutcome
core_end_frame_jpeg(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   return core_end_frame_jpeg_body(core, b, in, sink);
}

}  /* namespace rkvcore_dec */
