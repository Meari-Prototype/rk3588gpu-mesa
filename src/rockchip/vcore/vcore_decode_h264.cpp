/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_h264.cpp --
 *    解码器公共层 H.264 的结束帧（vcore_decode_endframe.cpp 的
 *    VideoCoreDecEndFrame 按格式分派到 core_end_frame_h264）。从 vcore_decode.cpp 的
 *    "H.264"一节原样搬来；
 *    用到的公共工具、跨帧状态与限频位见 vcore_decode_priv.h。
 */
// 文档：VID-D11V-DEC

#include "vcore_decode_priv.h"

namespace rkvcore_dec {

/* ---- H.264 ---- */

/* 失败之后置"等 IDR 帧"，一行原因（每解码器只写第一次）。 */
static void
h264_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_viddec::RecoveryWaitMarkFailed(core->h264_wait);
   if (VideoLogOnce(&core->logged, VIDEO_H264_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s h264 waits for an IDR frame (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 作业槽 → 缓冲集合 → 输出目标 → 当前帧非空 → 编码尺寸 → colmv → 码流块与私有表
 * 的映射 → 32 位地址 → 等 IDR 帧 → 组库输入（BuildH264FrameInput：表面号表、
 * 布局项与码流改排）→ vcodec_h264_build → 收尾 → 表面号表写回。失败时表面号表
 * 保持提交前的样子，并置"等 IDR 帧"（缓冲集合不成立与已在等待中的除外）。 */
static VideoCoreDecOutcome
core_end_frame_h264_body(VideoCoreDecoder *core, SubmitBindings &b,
                         const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                         const char **mark)
{
   using namespace d3d10umd_viddec;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);

   if (slot >= b.slot_count || !b.slot[slot].bitstream_res ||
       !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot "
                     "value=%u slotCount=%u bitstream=%p priv=%p frame=%u\n",
                     n.end, n.object, slot, (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res : NULL,
                     slot < b.slot_count ? (void *)b.slot[slot].priv_res : NULL,
                     frame);
      }
      return rejected;
   }

   const FrameBufferCheck fset =
      CheckFrameBuffersFor(in->buffers, H264BufferSetRule(in->slice_cap));
   const BufferSetCheck &set = fset.check;
   if (set.status != BUFFERSET_OK) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u counts=%u/%u/%u/%u frame=%u slot=%u (one bitstream, "
                     "one picture parameters and one slice control per frame; "
                     "quant matrix optional)\n", n.end, n.object,
                     BufferSetFieldText(set.status), fset.value,
                     in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], frame, slot);
      }
      return rejected;
   }
   /* 缓冲集合之后的任何失败都让这一帧既不提交也不写回表面号表，后续帧会引用
    * 没有解出的表面：置"等 IDR 帧"（已在等待中的除外）。 */
   *mark = "rejected";

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   if (sink->target(sink->ctx, 0, log, VIDEO_H264_LOG_END_TARGET, "", &target) != 0)
      return rejected;

   const DXVA_PicParams_H264 &pic = *(const DXVA_PicParams_H264 *)in->pic;
   DXVA_Slice_H264_Short *slices = (DXVA_Slice_H264_Short *)in->slices;

   if (PicEntryEmpty(pic.CurrPic.bPicEntry)) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_EMPTY)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (empty) frame=%u\n",
                     n.end, n.object, (unsigned)pic.CurrPic.bPicEntry, frame);
      }
      return rejected;
   }

   /*
    * 位深与输出纹理的格式必须相符：8 位码流的单元直接写应用的 NV12 表面，10 位码流写
    * P010 的紧凑区（结束帧之后由 3D 上下文转成 P010）。10 位码流配 NV12 时装不下一行
    * 紧凑 10 位，8 位码流配 P010 时单元按紧凑 10 位的行距写 8 位像素，两者都不提交。
    * 与 HEVC（VideoHevcState.h 的 FRAME_PREPARE_BIT_DEPTH）和 AV1（VideoAv1State.h 的
    * FRAME_BIT_DEPTH）同一口径：输出格式由应用按码流挑，挑错在结束帧报出来，不静默
    * 出坏画面。
    */
   const bool ten_bit = pic.bit_depth_luma_minus8 == 2u;
   if (ten_bit != (target.compact != 0)) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_DEPTH)) {
         DebugPrintf("video: %s REJECT object=%s field=bit_depth_luma_minus8 "
                     "value=%u outputFormat=%u compact=%d frame=%u slot=%u "
                     "(8-bit streams need an NV12 output, 10-bit streams need "
                     "P010)\n", n.end, n.object,
                     (unsigned)pic.bit_depth_luma_minus8, target.dxgi,
                     target.compact, frame, slot);
      }
      /* 输出格式与码流不符不是帧内容的问题：不置"等 IDR 帧"。 */
      *mark = NULL;
      return rejected;
   }

   /*
    * 单色（chroma_format_idc 为 0）：硬件只写亮度，输出 NV12 的色度平面由调用方在 3D
    * 上下文填成 (0x80, 0x80)（与 rkjpegd 的 4:0:0 图同一入口）。填充排在 3D → 视频的
    * 等待之前，因而先于本帧的解码作业执行；缺这项回调时这一帧不交，但不置等待。
    */
   const bool mono = pic.chroma_format_idc == 0u;
   if (mono && !sink->chroma_fill) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_CHROMA)) {
         DebugPrintf("video: %s REJECT object=%s field=chroma_fill value=NULL "
                     "frame=%u slot=%u (a 4:0:0 image's chroma plane is filled "
                     "through the 3D context)\n", n.end, n.object, frame, slot);
      }
      *mark = NULL;
      return rejected;
   }

   /* 编码尺寸不超过解码器级块的界（行缓冲与 colmv 按建解码器时的宽高建，colmv
    * 取帧编码与场编码两种布局中较大的一份）。场编码与 MBAFF 的 colmv 不压缩，
    * 另比字节数，作为最后的检查。 */
   const FrameSize mbs = PictureSizeInMbs(pic);
   const uint64_t field_colmv =
      core_colmv_size(mbs.widthMbs * 16u, mbs.heightMbs * 16u, 16u, 0u);
   const uint64_t frame_colmv =
      core_colmv_size(mbs.widthMbs * 16u, mbs.heightMbs * 16u, 16u, 1u);
   const CodedSizeCheck cs =
      CheckCodedSize(pic, b.width, b.height, field_colmv, b.colmv_size);
   if (!cs.ok) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s "
                     "value=%u limit=%u decoder=%ux%u frame_mbs_only_flag=%u "
                     "frame=%u slot=%u (the row buffer and colmv blocks are "
                     "sized from the decoder description; "
                     "create a larger decoder)\n", n.end, n.object, cs.field,
                     cs.value, cs.limit, b.width, b.height,
                     (unsigned)pic.frame_mbs_only_flag, frame, slot);
      }
      return rejected;
   }

   /* 当前表面号的 colmv 块：每号一块，首次用作当前帧时建。库把它的地址写进
    * 当前帧的 colmv 基址寄存器。 */
   const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
   /* 本帧实际编码尺寸对应的 colmv 字节数（帧/场编码取大），不再按
    * maxCodedExtent 的上界一次分配。 */
   const uint64_t colmv_need =
      d3d10umd_viddec::H264ColmvBlockBytes(frame_colmv, field_colmv);
   const uint32_t colmv_gpu = core_colmv_gpu(core, cur, colmv_need);
   if (colmv_gpu == 0u) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_COLMV)) {
         DebugPrintf("video: %s FAIL object=%s "
                     "field=surfaceIndex value=%u colmv=0 frame=%u slot=%u\n",
                     n.end, n.object, cur, frame, slot);
      }
      return rejected;
   }

   /* 码流块与私有表的 CPU 写入口：码流是提交缓冲阶段写好的，下面按片表就地
    * 改排，映射因此可读可写，范围取到 16 字节对齐处（库把码流长度向上对齐到
    * 16 交给单元，对齐出来的几个字节也要清零），不超过码流块。私有表的
    * SPS/PPS、RPS 与缩放表由库写。 */
   void *stream_transfer = NULL;
   void *priv_transfer = NULL;
   uint64_t stream_map_bytes = ((uint64_t)in->stream_bytes + 15u) & ~15ull;
   if (stream_map_bytes > b.slot[slot].bitstream_size)
      stream_map_bytes = b.slot[slot].bitstream_size;
   if (stream_map_bytes < in->stream_bytes)
      stream_map_bytes = in->stream_bytes;
   uint8_t *stream = (uint8_t *)core_map(
      core, b.slot[slot].bitstream_res,
      VCORE_MAP_READ | VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
      (uint32_t)stream_map_bytes, &stream_transfer);
   uint8_t *priv = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                       VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                       (uint32_t)b.slot[slot].priv_size,
                                       &priv_transfer);
   if (!stream || !priv) {
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (priv)
         core_unmap_buffer(core, priv_transfer);
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u bitstream=%u priv=%llu frame=%u slot=%u\n",
                     n.end, n.object, stream ? "priv.cpu" : "bitstream.cpu",
                     stream ? (unsigned)b.slot[slot].priv_size : in->stream_bytes,
                     in->stream_bytes, (unsigned long long)b.slot[slot].priv_size,
                     frame, slot);
      }
      return rejected;
   }

   /* 视频单元只取 32 位地址：码流块、私有表与行缓冲的地址超过 4 GiB 时不能
    * 静默截断（截断后的地址指向别的内存）。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t priv_va = b.slot[slot].priv_va;
   const uint64_t rcb_va = b.rowbuf_va;
   if (stream_va > 0xFFFFFFFFull || priv_va > 0xFFFFFFFFull ||
       rcb_va > 0xFFFFFFFFull) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address "
                     "value=above 4 GiB stream=0x%llX priv=0x%llX rcb=0x%llX "
                     "frame=%u slot=%u (the video unit takes 32-bit addresses)\n",
                     n.end, n.object, (unsigned long long)stream_va,
                     (unsigned long long)priv_va, (unsigned long long)rcb_va,
                     frame, slot);
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }

   /* 等 IDR 帧：失败之后只收 IDR（nal_unit_type 取第一片的 NAL 头，改排之前）。 */
   const uint32_t nal_type =
      H264FirstSliceNalType(stream, in->stream_bytes, slices[0]);
   const RecoveryAdmit admit =
      RecoveryWaitAdmit(core->h264_wait, nal_type == (uint32_t)H264_NAL_UNIT_IDR);
   if (admit == RECOVERY_ADMIT_REJECT) {
      core->h264_rejected++;
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_IDR)) {
         DebugPrintf("video: %s REJECT object=%s field=nal_unit_type value=%u "
                     "rejected=%u frame=%u slot=%u (h264: waiting for an IDR frame "
                     "after a failed frame)\n", n.end, n.object, nal_type,
                     core->h264_rejected, frame, slot);
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      *mark = NULL;
      return rejected;
   }
   if (admit == RECOVERY_ADMIT_RECOVER) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_RECOVER)) {
         DebugPrintf("video: %s h264 recovery (object=%s field=nal_unit_type "
                     "value=%u rejected=%u frame=%u)\n", n.end, n.object, nal_type,
                     core->h264_rejected, frame);
      }
      core->h264_rejected = 0u;
   }

   /* 前几片改排之前的位置与字节数，留给成功之后的片表行。 */
   enum { SLICE_LOG_MAX = 8 };
   uint32_t slice_log_loc[SLICE_LOG_MAX];
   uint32_t slice_log_bytes[SLICE_LOG_MAX];
   const uint32_t slice_log_count =
      set.sliceCount < (uint32_t)SLICE_LOG_MAX ? set.sliceCount
                                               : (uint32_t)SLICE_LOG_MAX;
   for (uint32_t i = 0; i < slice_log_count; ++i) {
      slice_log_loc[i] = slices[i].BSNALunitDataLocation;
      slice_log_bytes[i] = slices[i].SliceBytesInBuffer;
   }

   /* 片头核对用应用交来的片表，在改排之前做：改排把片的终点截到码流末尾，之后看不出
    * 片表多报的字节。查出的错误不拦提交（解码单元仍然隐藏），只写一行并随结果交回。 */
   VCODEC_H264_SLICE_CHECK sc;
   if (vcodec_h264_check_slices(&pic, slices, set.sliceCount, stream,
                                in->stream_bytes, &sc) != 0u &&
       VideoLogOnce(log, VIDEO_H264_LOG_END_SLICES)) {
      DebugPrintf("video: %s h264 slice header errors 0x%02x (object=%s field=%s "
                  "value=%u slice=%u of %u bad=%u missing-mbs=%u stream=%u "
                  "frame=%u slot=%u; the frame is submitted, its decode status "
                  "reports the errors)\n", n.end, sc.Errors, n.object, sc.Field,
                  sc.Value, sc.Index, set.sliceCount, sc.BadSlices, sc.MissingMbs,
                  in->stream_bytes, frame, slot);
   }

   /* 组库输入：表面号表（在副本上记入当前帧，提交成功才写回）、布局项（行距与
    * 对齐高度取输出目标，预留区两项为 0）与按片表改排的码流。 */
   const H264FrameBuild fb = BuildH264FrameInput(
      pic, slices, set.sliceCount, stream, in->stream_bytes, stream_map_bytes,
      target.luma, colmv_gpu, core->h264_table, target.stride,
      target.alignedHeight);
   if (fb.verdict != H264_BUILD_OK) {
      if (fb.verdict == H264_BUILD_SURFACE) {
         if (VideoLogOnce(log, VIDEO_H264_LOG_END_SURFACE)) {
            DebugPrintf("video: %s REJECT object=%s "
                        "field=CurrPic.Index7Bits value=%u (surface not in table; "
                        "begin frame did not record it or it was cleared) "
                        "frame=%u\n", n.end, n.object, fb.badIndex, frame);
         }
      } else if (fb.verdict == H264_BUILD_LAYOUT) {
         if (VideoLogOnce(log, VIDEO_H264_LOG_END_LAYOUT)) {
            DebugPrintf("video: %s REJECT object=%s field=%s "
                        "value=%u alignedHeight=%u frame=%u\n", n.end, n.object,
                        LibBuildLayoutFieldText(
                           (LibBuildLayoutStatus)fb.layoutField),
                        target.stride, target.alignedHeight, frame);
         }
      } else if (VideoLogOnce(log, VIDEO_H264_LOG_END_EMPTY)) {
         DebugPrintf("video: %s REJECT object=%s "
                     "field=CurrPic.bPicEntry value=0x%02X (empty) frame=%u\n",
                     n.end, n.object, (unsigned)pic.CurrPic.bPicEntry, frame);
      }
      core_unmap_buffer(core, stream_transfer);
      core_unmap_buffer(core, priv_transfer);
      return rejected;
   }
   if (fb.pack.status != SLICE_PACK_OK &&
       VideoLogOnce(log, VIDEO_H264_LOG_END_PACK)) {
      DebugPrintf("video: %s slice data left as submitted (object=%s "
                  "field=%s value=%u slice=%u of %u stream=%u frame=%u "
                  "slot=%u)\n", n.end, n.object, SlicePackFieldText(fb.pack.status),
                  fb.pack.value, fb.pack.index, set.sliceCount, in->stream_bytes,
                  frame, slot);
   }

   VCODEC_H264_BUILD_IN lin;
   memset(&lin, 0, sizeof lin);
   lin.Pic = &pic;
   lin.Qm = (const DXVA_Qmatrix_H264 *)in->qm;
   lin.Slices = slices;
   lin.SliceCount = set.sliceCount;
   lin.StreamGpu = (uint32_t)stream_va;
   lin.StreamCpu = (const uint8_t *)stream;
   lin.StreamLength = fb.pack.bytes;
   /* 码流的可读字节数取本帧映射的范围（不超过码流块）：库核对 16 字节对齐后的
    * 长度不超过它、填充段为 0（PackSliceData 已清），单元不会读出码流块。 */
   lin.StreamCapacity = (uint32_t)stream_map_bytes;
   lin.Surfaces = (const VCODEC_H264_SURFACE *)&fb.entries[0];
   lin.OutputStride = fb.layout.output_stride;
   lin.OutputHeight = fb.layout.output_height;
   lin.PrivGpu = (uint32_t)priv_va;
   lin.PrivCpu = priv;
   lin.RcbGpu = (uint32_t)rcb_va;
   lin.ResvStart = fb.layout.resv_start;
   lin.ResvSize = fb.layout.resv_size;
   lin.TimeoutThreshold = 0u;
   /* 没有可用参考时的错误参考：解码器自有的灰色表面（建失败时为空，库退回
    * 当前帧）。 */
   VCODEC_H264_SURFACE gray_in;
   memset(&gray_in, 0, sizeof gray_in);
   /* 灰面的位深随本帧（8 位与 10 位两种）：与 HEVC 一样按需重建，重建失败时这一帧
    * 不带灰面（错误参考退回当前帧）。 */
   const uint32_t frame_depth = 8u + (uint32_t)pic.bit_depth_luma_minus8;
   if (core->gray_bit_depth != 0u && core->gray_bit_depth != frame_depth)
      (void)core_gray_build(core, frame_depth);
   if (core->gray_bit_depth != 0u) {
      gray_in.LumaGpu = (uint32_t)core->gray_luma.va;
      gray_in.ColmvGpu = (uint32_t)core->gray_colmv.va;
      gray_in.ColmvValid = 1u;
      lin.GrayErrorSurface = &gray_in;
   }

   RKG_VID_SUB_PRIV write_table;
   VCODEC_H264_BUILD_OUT hout;
   VCODEC_H264_ERROR err;
   memset(&write_table, 0, sizeof write_table);
   memset(&hout, 0, sizeof hout);
   memset(&err, 0, sizeof err);
   const uint32_t build_ret = vcodec_h264_build(&lin, &write_table, &hout, &err);
   core_unmap_buffer(core, stream_transfer);
   core_unmap_buffer(core, priv_transfer);

   if (build_ret != VCODEC_H264_OK) {
      /* 拒绝写原因码的短名、字段与取值；写表核对层拒绝（WTAB）时另写出错条目的
       * 寄存器偏移与核对层的原因码（其它原因码这两项是 0）。 */
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s "
                     "value=%u code=%u (%s) reg=0x%03X subcode=%u frame=%u slot=%u "
                     "entries=%u stream=%u capacity=%u\n", n.end, n.object,
                     err.Field ? err.Field : vcodec_h264_reason_name(build_ret),
                     err.Value, build_ret, vcodec_h264_reason_name(build_ret),
                     err.Reg, err.SubCode, frame, slot,
                     (unsigned)write_table.Count, lin.StreamLength,
                     lin.StreamCapacity);
      }
      *mark = "build";
      return rejected;
   }

   /* 参考缺失（表面号不在表面号表里的参考）一行：错误参考选了哪一类由库出参报
    * 出——nearest 是最接近的可选参考，gray 是解码器自有的灰色表面，current 是
    * 当前帧（没有可选参考又没有灰色表面时）。库拒绝时不写这一行。 */
   if (fb.missingRefCount != 0u && VideoLogOnce(log, VIDEO_H264_LOG_END_MISSING)) {
      const char *kind = hout.ErrorGray ? "gray"
                        : (hout.ErrorIsCurrent ? "current" : "nearest");
      DebugPrintf("video: %s h264 missing references replaced by the error "
                  "reference (object=%s field=RefFrameList count=%u "
                  "first=%u frame=%u; error_ref=%s)\n", n.end, n.object,
                  fb.missingRefCount, fb.missingRef0, frame, kind);
   }

   /* 单色：色度平面填成 0x80，排在 3D → 视频的等待之前（填充在 3D 上下文上提交，
    * 等待让本帧的视频作业等它）；失败时不提交，应用表面保持旧内容。 */
   if (mono && sink->chroma_fill(sink->ctx) != 0) {
      if (VideoLogOnce(log, VIDEO_H264_LOG_END_CHROMA)) {
         DebugPrintf("video: %s FAIL object=%s field=chromaFill value=failed "
                     "frame=%u slot=%u (the 4:0:0 image's chroma plane is not "
                     "filled; the frame is not submitted)\n",
                     n.end, n.object, frame, slot);
      }
      return outcome(VIDEO_DEC_FAILED, "chroma-fill", 0u);
   }

   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, VIDEO_H264_LOG_END_SUBMIT, "", &target,
      (uint32_t)(8u + pic.bit_depth_luma_minus8), &next_fence, NULL, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面号表写回（当前帧记已提交）。提交之后的收尾失败不影响参考，
    * 不置等待。 */
   *mark = NULL;
   core->h264_table = fb.surfaces;
   SurfaceMarkCommitted(core->h264_table, cur);

   if (VideoLogOnce(log, VIDEO_H264_LOG_END_DONE)) {
      DebugPrintf("video: %s decoder slot=%u frame=%u fence=%llu "
                  "entries=%u slices=%u stream=%u packed=%u\n", n.end, slot, frame,
                  (unsigned long long)next_fence, (unsigned)write_table.Count,
                  lin.SliceCount, in->stream_bytes, fb.pack.bytes);
      /* 片表行：应用交来的位置与字节数，箭头后是改排之后的值。两条路交来的
       * 排法不同时从这一行看得出来。 */
      for (uint32_t i = 0; i < slice_log_count; ++i) {
         DebugPrintf("video: %s slice[%u] at %u+%u -> %u+%u "
                     "chopping=%u\n", n.end, i, slice_log_loc[i],
                     slice_log_bytes[i], slices[i].BSNALunitDataLocation,
                     slices[i].SliceBytesInBuffer,
                     (unsigned)slices[i].wBadSliceChopping);
      }
   }
   VideoCoreDecOutcome done = outcome_of_post(post, next_fence);
   done.slice_errors = sc.Errors;
   done.slice_severe =
      (sc.Errors & ~(uint32_t)VCODEC_H264_SLICE_ERR_MINOR) != 0u ? 1u : 0u;
   done.missing_mbs = sc.MissingMbs;
   return done;
}

/* 结束帧的 H.264 路径：主体失败时按它给的原因置"等 IDR 帧"。 */
VideoCoreDecOutcome
core_end_frame_h264(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_h264_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      h264_mark_failed(core, mark);
   return o;
}

}  /* namespace rkvcore_dec */
