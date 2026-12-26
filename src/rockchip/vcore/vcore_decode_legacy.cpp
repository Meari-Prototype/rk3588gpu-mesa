/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_legacy.cpp --
 *    解码器公共层旧格式（VDPU121 的 MPEG-1/2、MPEG-4 Part 2 与 VP8）的结束帧
 *    （vcore_decode_endframe.cpp 的 VideoCoreDecEndFrame 按格式分派到
 *    core_end_frame_legacy）。从 vcore_decode.cpp 的"旧格式"一节原样搬来；
 *    用到的公共工具、跨帧状态与限频位见 vcore_decode_priv.h。
 */
// 文档：VID-D11V-LEGCY

#include "vcore_decode_priv.h"

namespace rkvcore_dec {

/* ---- 旧格式（VDPU121 的 MPEG-1/2、MPEG-4 Part 2 与 VP8） ---- */

/* 提交失败、拒绝或设备丢失之后置"等关键帧"，一行原因（每解码器只写第一次）。
 * 旧格式恢复不做"重写缺省表、清跨帧状态"两个动作：MPEG-1/2 的量化表状态由库
 * 只在成功时更新，VP8 的分段图由库在关键帧整块清 0，MPEG-4 没有跨帧状态。 */
static void
legacy_mark_failed(VideoCoreDecoder *core, const char *reason)
{
   d3d10umd_viddec::RecoveryWaitMarkFailed(core->fmt->legacy.wait);
   if (VideoLogOnce(&core->logged, LEGACY_LOG_WAIT_MARKED)) {
      DebugPrintf("video: %s legacy waits for a keyframe (object=%s "
                  "field=recovery value=wait reason=%s)\n", names_of(core).end,
                  names_of(core).object, reason);
   }
}

/* 写表里某个偏移的值；表里没有这一条时回 0（库每帧发完整的一份，未用到的寄存器
 * 写 0）。只给日志用。 */
static uint32_t
legacy_write_value(const RKG_VID_SUB_PRIV &table, uint32_t reg)
{
   for (uint32_t i = 0; i < table.Count; i++) {
      if (table.Entry[i].Reg == reg)
         return table.Entry[i].Value;
   }
   return 0;
}

/* 一帧的库输入组装、调用与收尾：缓冲集合 → 等关键帧 → 当前号有效 → 本帧不大于
 * 解码器 → N-VOP（不调库，3D 上把前向参考的原生块拷到当前号）→ 当前号的原生块 →
 * VP8 关键帧 CPU 等上一个作业（库在 CPU 上清分段图）→ 32 位地址 → 映射 →
 * 组库输入（VideoLegacyState.h 的 Prepare*Build）→ vcodec_mpeg2/mpeg4/vp8_build →
 * 收尾（sync_before → submit → CPU 等本帧栅栏（bindings_wait）→ native_copy →
 * record）→ 表面表写回（MPEG-4 记 VopType）、记最近一次提交的栅栏值。旧格式的
 * 拷贝不走 sync_after 的 GPU 等待：CPU 等栅栏到点之后再排拷贝（core_after_decode
 * 有一段说明）；非旧格式路径仍是 3D 上的 GPU 等待（sync_after）。
 *
 * 按旧格式的阶段拆成四个静态辅助：legacy_frame_admit（参数与缓冲校验、图像参数、
 * 当前号与尺寸）、legacy_frame_nvop（N-VOP 拷贝）、legacy_frame_build（寄存器填充：
 * 映射、调库、写表与日志）、legacy_frame_submit（提交与后处理）。 */

/* 旧格式一帧的校验与解析结果，后三个阶段共用。 */
struct LegacyFrameState
{
   d3d10umd_vidlegacy::LegacyPicInfo pic;
   const DXVA_PictureParameters *pp_mpeg;
   const DXVA_PicParams_MPEG4_PART2 *pp_mpeg4;
   const DXVA_PicParams_VP8 *pp_vp8;
   d3d10umd_viddec::FrameBufferCheck fset;
   uint32_t cur;
   uint32_t frameW;
   uint32_t frameH;
};

/* 第一阶段：参数与缓冲校验、图像参数归一、等关键帧、当前号与尺寸。通过回真；
 * 拒绝或失败时写 out 并按原口径改 *mark，回假。 */
static bool
legacy_frame_admit(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                   LegacyFrameState &st, const char **mark,
                   VideoCoreDecOutcome &out)
{
   using d3d10umd_viddec::BufferSetFieldText;
   using d3d10umd_viddec::BUFFERSET_OK;
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreLegacy &l = core->fmt->legacy;
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const bool is_vp8 = codec == d3d10umd_vidcaps::CODEC_VP8;
   const bool is_mpeg4 = codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                         codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP;
   const char *tag = legacy_end_tag(core->codec);

   /* 旧格式的两个回调两侧都必须填：拷贝的路径都在调用方一侧，缺了任何一项旧
    * 格式没有可走的路。这不是帧内容问题，不置等待。 */
   if (!sink->native_copy || !sink->block_copy) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SINK)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=NULL frame=%u "
                     "slot=%u (legacy formats need the native_copy and block_copy "
                     "callbacks)%s\n", n.end, n.object,
                     sink->native_copy ? "block_copy" : "native_copy", frame, slot,
                     tag);
      }
      out = rejected;
      return false;
   }

   if (!in->pic || !in->slices || slot >= b.slot_count ||
       !b.slot[slot].bitstream_res || !b.slot[slot].priv_res) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SLOT)) {
         DebugPrintf("video: %s REJECT object=%s field=jobSlot value=%u "
                     "slotCount=%u bitstream=%p priv=%p frame=%u%s\n", n.end,
                     n.object, slot, (unsigned)b.slot_count,
                     slot < b.slot_count ? (void *)b.slot[slot].bitstream_res : NULL,
                     slot < b.slot_count ? (void *)b.slot[slot].priv_res : NULL,
                     frame, tag);
      }
      out = rejected;
      return false;
   }
   /* 作业槽之后的任何失败都让这一帧既不提交也不写回表面表，后续帧会引用没有
    * 解出的表面：置"等关键帧"（缓冲集合不成立、回调缺失与已在等待中的除外）。 */
   *mark = "rejected";

   st.fset = d3d10umd_viddec::CheckFrameBuffersFor(
      in->buffers, d3d10umd_vidlegacy::LegacyBufferSetRule(codec));
   const d3d10umd_viddec::FrameBufferCheck &fset = st.fset;
   if (fset.check.status != BUFFERSET_OK) {
      if (VideoLogOnce(log, LEGACY_LOG_END_BUFFERS)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u "
                     "counts=%u/%u/%u/%u frame=%u slot=%u (one bitstream, one "
                     "picture parameters and one slice control per frame; the "
                     "quant matrix is optional for MPEG and absent for VP8)%s\n",
                     n.end, n.object, BufferSetFieldText(fset.check.status),
                     fset.value, in->buffers.count[0], in->buffers.count[1],
                     in->buffers.count[2], in->buffers.count[3], frame, slot, tag);
      }
      *mark = NULL;
      out = rejected;
      return false;
   }

   /* 图像参数按格式读成一份归一的 LegacyPicInfo。 */
   d3d10umd_vidlegacy::LegacyPicInfo pic;
   const DXVA_PictureParameters *pp_mpeg = NULL;
   const DXVA_PicParams_MPEG4_PART2 *pp_mpeg4 = NULL;
   const DXVA_PicParams_VP8 *pp_vp8 = NULL;
   if (is_vp8) {
      pp_vp8 = (const DXVA_PicParams_VP8 *)in->pic;
      pic = d3d10umd_vidlegacy::Vp8PicInfo(*pp_vp8);
   } else if (is_mpeg4) {
      pp_mpeg4 = (const DXVA_PicParams_MPEG4_PART2 *)in->pic;
      pic = d3d10umd_vidlegacy::Mpeg4PicInfo(*pp_mpeg4);
   } else {
      pp_mpeg = (const DXVA_PictureParameters *)in->pic;
      pic = d3d10umd_vidlegacy::MpegPicInfo(*pp_mpeg);
   }
   st.pic = pic;
   st.pp_mpeg = pp_mpeg;
   st.pp_mpeg4 = pp_mpeg4;
   st.pp_vp8 = pp_vp8;

   /* 等关键帧：等待中只收关键帧（MPEG 系 bPicIntra、MPEG-4 vop_coding_type、
    * VP8 frame_type），收到时状态机清除等待。 */
   const d3d10umd_vidlegacy::LegacyFrameAdmit admit =
      d3d10umd_vidlegacy::LegacyAdmit(l.wait, pic);
   if (admit.status == d3d10umd_vidlegacy::LEGACY_ADMIT_NOT_KEYFRAME) {
      if (VideoLogOnce(log, LEGACY_LOG_END_KEYFRAME)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u (waiting for a "
                     "keyframe after a failed submit; keyframe or reset the "
                     "decoder) frame=%u slot=%u%s\n", n.end, n.object,
                     d3d10umd_vidlegacy::LegacyAdmitFieldText(), admit.value, frame,
                     slot, tag);
      }
      *mark = NULL;
      out = rejected;
      return false;
   }
   if (admit.status == d3d10umd_vidlegacy::LEGACY_ADMIT_KEYFRAME_RECOVER &&
       VideoLogOnce(log, LEGACY_LOG_END_RECOVER)) {
      DebugPrintf("video: %s legacy recovery (object=%s field=%s value=%u "
                  "frame=%u)\n", n.end, n.object,
                  d3d10umd_vidlegacy::LegacyKeyframeFieldText(codec), pic.keyValue,
                  frame);
   }

   /* 当前表面号：越界（MPEG 系 ≥ 128、VP8 的 0x7F）没有可解的目标。 */
   if (!pic.currValid) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SURFACE)) {
         DebugPrintf("video: %s REJECT object=%s field=%s value=%u (invalid "
                     "surface index) frame=%u slot=%u%s\n", n.end, n.object,
                     d3d10umd_vidlegacy::LegacyCurrFieldText(codec), pic.curr,
                     frame, slot, tag);
      }
      out = rejected;
      return false;
   }
   const uint32_t cur = pic.curr;
   st.cur = cur;

   /* 本帧的像素尺寸：MPEG 系的场图按整帧布局（库把场图高加倍，两场写同一个
    * 原生缓冲），本帧尺寸与拷贝的源宽高都按整帧算。 */
   uint32_t frameW = pic.width;
   uint32_t frameH = pic.height;
   if (pp_mpeg && pp_mpeg->bPicStructure != 3u)
      frameH *= 2u;
   st.frameW = frameW;
   st.frameH = frameH;

   /* 本帧不大于解码器：原生块按建解码器时的宽高建，硬件按本帧自己的布局写，
    * 大于解码器的帧会写出块外（四种已上板格式的 CheckCodedSize 同一目的）。 */
   VCODEC_VDPU121_LAYOUT frameLayout;
   memset(&frameLayout, 0, sizeof frameLayout);
   if (vcodec_vdpu121_layout(frameW, frameH, &frameLayout) == VCODEC_VDPU121_OK &&
       frameLayout.FrameSize > l.layout.FrameSize) {
      if (VideoLogOnce(log, LEGACY_LOG_END_SIZE)) {
         DebugPrintf("video: %s REJECT object=%s field=size value=%ux%u "
                     "decoder=%ux%u frame=%u slot=%u (the native buffer is sized "
                     "from the decoder description; create a larger decoder)%s\n",
                     n.end, n.object, frameW, frameH, core->width, core->height,
                     frame, slot, tag);
      }
      *mark = "size";
      out = rejected;
      return false;
   }
   return true;
}

/* 第二阶段：N-VOP（MPEG-4 的 vop_coded = 0）不调库、不提交。前向参考的原生块
 * 拷到当前号的原生块（3D 上下文的缓冲拷贝排在前一帧的视频 → 3D 等待之后），再
 * 拷进应用表面、记输出栅栏（0 = 已完成）。本帧是 N-VOP 时写 out 并回真，否则
 * 回假。 */
static bool
legacy_frame_nvop(VideoCoreDecoder *core, const VideoCoreFrameSink *sink,
                  LegacyFrameState &st, uint32_t slot, uint32_t frame,
                  const char *tag, const char **mark, VideoCoreDecOutcome &out)
{
   if (!st.pic.nvop)
      return false;

   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   CoreLegacy &l = core->fmt->legacy;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   const d3d10umd_vidlegacy::LegacyPicInfo &pic = st.pic;
   const uint32_t cur = st.cur;
   const uint32_t frameW = st.frameW;
   const uint32_t frameH = st.frameH;

   const uint32_t fwd = pic.refs[0];
   if (!pic.refValid[0] || l.surfaces[fwd].Luma == 0u) {
      if (VideoLogOnce(log, LEGACY_LOG_END_REF)) {
         DebugPrintf("video: %s REJECT object=%s field=wForwardRefPictureIndex "
                     "value=%u frame=%u slot=%u (the N-VOP copies the forward "
                     "reference's native buffer, which this surface has not)%s\n",
                     n.end, n.object, fwd, frame, slot, tag);
      }
      *mark = "forward-ref";
      out = rejected;
      return true;
   }
   if (VideoCoreDecLegacyNativeFor(core, cur) != 0) {
      if (VideoLogOnce(log, LEGACY_LOG_END_NATIVE)) {
         DebugPrintf("video: %s FAIL object=%s field=surfaceIndex value=%u "
                     "bytes=%u frame=%u slot=%u (the current surface's native "
                     "buffer cannot be built)%s\n", n.end, n.object, cur,
                     l.layout.FrameSize, frame, slot, tag);
      }
      *mark = "native-buffer";
      out = outcome(VIDEO_DEC_OUT_OF_MEMORY, "EndFrame", 0u);
      return true;
   }
   if (sink->block_copy(sink->ctx, &l.native[cur], &l.native[fwd],
                        l.layout.FrameSize) != 0) {
      if (VideoLogOnce(log, LEGACY_LOG_END_BLOCKCPY)) {
         DebugPrintf("video: %s FAIL object=%s field=block copy value=failed "
                     "forward=%u surface=%u bytes=%u frame=%u slot=%u (the "
                     "N-VOP copy failed; the current surface is not "
                     "decoded)%s\n", n.end, n.object, fwd, cur,
                     l.layout.FrameSize, frame, slot, tag);
      }
      *mark = "block-copy";
      out = outcome(VIDEO_DEC_FAILED, "block-copy", 0u);
      return true;
   }
   VideoCoreNativeSrc nsrc;
   memset(&nsrc, 0, sizeof nsrc);
   nsrc.res = l.native[cur].res;
   nsrc.size = l.layout.FrameSize;
   nsrc.pitch = l.layout.Pitch;
   nsrc.chromaOffset = l.layout.ChromaOffset;
   nsrc.width = frameW;
   nsrc.height = frameH;
   const int cr = sink->native_copy(sink->ctx, &nsrc);
   if (cr != 0) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s FAIL object=%s field=native copy value=failed "
                     "frame=%u slot=%u (the app surface keeps its previous "
                     "content; the native buffer and references stay valid)%s\n",
                     n.end, n.object, frame, slot, tag);
      }
   }
   if (sink->record)
      sink->record(sink->ctx, 0u);
   /* 当前号的 VopType 记前向参考的值（内容即前向参考的内容）。 */
   (void)d3d10umd_vidlegacy::LegacySurfaceRecordVopType(
      l.surfaces, cur, l.surfaces[fwd].VopType);
   if (VideoLogOnce(log, LEGACY_LOG_END_NVOP)) {
      DebugPrintf("video: %s %s nvop slot=%u frame=%u forward=%u surface=%u "
                  "vop=%u bytes=%u\n", n.end, tag + 2, frame, fwd, cur,
                  l.surfaces[fwd].VopType, l.layout.FrameSize);
   }
   /* 拷贝失败时应用表面保持旧内容，原生块与表面表是对的：不置等待（作业槽
    * 之后置的 mark 在这里清掉，照 P010 转换失败的口径）。 */
   *mark = NULL;
   out = cr != 0 ? outcome(VIDEO_DEC_FAILED, "native-copy", 0u)
                 : outcome(VIDEO_DEC_OK, "EndFrame", 0u);
   return true;
}

/* 第三阶段：寄存器填充。当前号的原生块、VP8 关键帧等待、32 位地址与码流容量
 * 校验、CPU 映射、调库填 write_table、unmap、build 失败与 VP8 帧头差异日志、
 * MPEG 场寄存器日志。通过回真；拒绝或失败时写 out 并改 *mark，回假。 */
static bool
legacy_frame_build(VideoCoreDecoder *core, SubmitBindings &b,
                   const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                   const LegacyFrameState &st, uint32_t slot, uint32_t frame,
                   const char *tag, const char **mark,
                   RKG_VID_SUB_PRIV &write_table,
                   uint32_t &vop_out, uint32_t &slice_count,
                   VideoCoreDecOutcome &out)
{
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   const VideoCoreDecOutcome rejected = outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   CoreLegacy &l = core->fmt->legacy;
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const bool is_vp8 = codec == d3d10umd_vidcaps::CODEC_VP8;
   const bool is_mpeg4 = codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                         codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP;
   const d3d10umd_vidlegacy::LegacyPicInfo &pic = st.pic;
   const DXVA_PictureParameters *pp_mpeg = st.pp_mpeg;
   const DXVA_PicParams_MPEG4_PART2 *pp_mpeg4 = st.pp_mpeg4;
   const DXVA_PicParams_VP8 *pp_vp8 = st.pp_vp8;
   const d3d10umd_viddec::FrameBufferCheck &fset = st.fset;
   const uint32_t cur = st.cur;

   /* 当前号的原生块：首次作当前帧时建，块的地址同时记进表面表（库按表项核对
    * 当前帧与参考的原生缓冲）。 */
   if (VideoCoreDecLegacyNativeFor(core, cur) != 0) {
      if (VideoLogOnce(log, LEGACY_LOG_END_NATIVE)) {
         DebugPrintf("video: %s FAIL object=%s field=surfaceIndex value=%u "
                     "bytes=%u frame=%u slot=%u (the current surface's native "
                     "buffer cannot be built)%s\n", n.end, n.object, cur,
                     l.layout.FrameSize, frame, slot, tag);
      }
      *mark = "native-buffer";
      out = outcome(VIDEO_DEC_OUT_OF_MEMORY, "EndFrame", 0u);
      return false;
   }

   /* VP8 的关键帧：库在 CPU 上整块清 0 分段图，上一个作业可能还在读它，调库
    * 之前 CPU 等本解码器最近一次提交完成。 */
   if (is_vp8 && pic.keyframe && l.last_fence != 0u &&
       l.last_fence != (uint64_t)UINT64_MAX) {
      const int wr = core_cpu_wait(core, core->node_home, l.last_fence,
                                   &sink->lost, "vp8-key-wait");
      if (wr != 0) {
         if (VideoLogOnce(log, LEGACY_LOG_END_KEYWAIT)) {
            DebugPrintf("video: %s FAIL object=%s field=keyframe.waitFence "
                        "value=%llu ret=%d frame=%u slot=%u (vp8: the segment map "
                        "is cleared on the CPU before a keyframe, so the previous "
                        "job must be done first)%s\n", n.end, n.object,
                        (unsigned long long)l.last_fence, wr, frame, slot, tag);
         }
         *mark = wr == -ENODEV ? "device-lost" : "vp8-key-wait";
         if (wr == -ENODEV)
            out = outcome(VIDEO_DEC_DEVICE_LOST, "vp8-key-wait", l.last_fence);
         else
            out = outcome(VIDEO_DEC_FAILED, "vp8-key-wait", l.last_fence);
         return false;
      }
   }

   /* 视频单元只取 32 位地址：码流块与辅助块的地址超过 4 GiB 时不能静默截断
    * （分段图与直接模式缓冲在建块时已核过）。 */
   const uint64_t stream_va = b.slot[slot].bitstream_va;
   const uint64_t aux_va = b.slot[slot].priv_va;
   if (stream_va > 0xFFFFFFFFull || aux_va > 0xFFFFFFFFull ||
       (is_vp8 && l.segmap.va > 0xFFFFFFFFull) ||
       (is_mpeg4 && l.directmv.va > 0xFFFFFFFFull)) {
      if (VideoLogOnce(log, LEGACY_LOG_END_ADDR)) {
         DebugPrintf("video: %s FAIL object=%s field=address value=above 4 GiB "
                     "stream=0x%llX aux=0x%llX frame=%u slot=%u (the video unit "
                     "takes 32-bit addresses)%s\n", n.end, n.object,
                     (unsigned long long)stream_va, (unsigned long long)aux_va,
                     frame, slot, tag);
      }
      out = rejected;
      return false;
   }

   /* 本帧比作业槽的码流块大：库按 StreamLength 读码流，超出的部分不在块里。 */
   const uint32_t stream_cap = cap32(b.slot[slot].bitstream_size);
   if (in->stream_bytes == 0u || in->stream_bytes > stream_cap) {
      if (VideoLogOnce(log, LEGACY_LOG_END_STREAM)) {
         DebugPrintf("video: %s REJECT object=%s field=stream value=%u "
                     "capacity=%u frame=%u slot=%u (the frame is larger than the "
                     "job slot bitstream block)%s\n", n.end, n.object,
                     in->stream_bytes, stream_cap, frame, slot, tag);
      }
      out = rejected;
      return false;
   }

   /* CPU 映射：辅助块每帧整段重写（量化表或概率表，库写）；VP8 另映射码流块
    * （库在 CPU 上解帧头，只读）与分段图（关键帧时库整块清 0）。 */
   const uint32_t aux_cap = cap32(b.slot[slot].priv_size);
   void *aux_transfer = NULL;
   void *stream_transfer = NULL;
   void *segmap_transfer = NULL;
   uint8_t *aux = (uint8_t *)core_map(core, b.slot[slot].priv_res,
                                      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                      aux_cap, &aux_transfer);
   uint8_t *stream = NULL;
   uint8_t *segmap = NULL;
   if (is_vp8) {
      stream = (uint8_t *)core_map(core, b.slot[slot].bitstream_res,
                                   VCORE_MAP_READ | VCORE_MAP_UNSYNCHRONIZED,
                                   stream_cap, &stream_transfer);
      if (l.segmap.res)
         segmap = (uint8_t *)core_map(core, l.segmap.res,
                                      VCORE_MAP_WRITE | VCORE_MAP_UNSYNCHRONIZED,
                                      cap32(l.segmap.size), &segmap_transfer);
   }
   if (!aux || (is_vp8 && (!stream || !segmap))) {
      if (aux)
         core_unmap_buffer(core, aux_transfer);
      if (stream)
         core_unmap_buffer(core, stream_transfer);
      if (segmap)
         core_unmap_buffer(core, segmap_transfer);
      if (VideoLogOnce(log, LEGACY_LOG_END_MAP)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=NULL frame=%u "
                     "slot=%u%s\n", n.end, n.object,
                     !aux ? "aux.cpu" : !stream ? "bitstream.cpu" : "segmap.cpu",
                     frame, slot, tag);
      }
      out = rejected;
      return false;
   }

   /* 组库输入与调库：三个入口的拒绝码、字段与取值写一行（写表核对层拒绝时另
    * 出错条目的寄存器偏移与子码）。 */
   memset(&write_table, 0, sizeof write_table);
   uint32_t build_ret = 0;
   const char *build_field = NULL;
   uint32_t build_value = 0, build_reg = 0, build_sub = 0;
   vop_out = 0;
   const char *mismatch = NULL;
   uint32_t mismatch_hdr = 0, mismatch_dxva = 0;
   slice_count = fset.check.sliceCount;
   if (is_vp8) {
      const VCODEC_VP8_BUILD_IN bin = d3d10umd_vidlegacy::PrepareVp8Build(
         *pp_vp8, *(const DXVA_Slice_VPx_Short *)in->slices, (uint32_t)stream_va,
         stream, in->stream_bytes, l.surfaces, (uint32_t)aux_va, aux,
         (uint32_t)l.segmap.va, segmap, l.layout.SegmapSize);
      VCODEC_VP8_BUILD_OUT build_out;
      VCODEC_VP8_ERROR err;
      memset(&build_out, 0, sizeof build_out);
      memset(&err, 0, sizeof err);
      build_ret = vcodec_vp8_build(&bin, &write_table, &build_out, &err);
      build_field = err.Field;
      build_value = err.Value;
      build_reg = err.Reg;
      build_sub = err.SubCode;
      mismatch = build_out.Mismatch;
      mismatch_hdr = build_out.MismatchHdr;
      mismatch_dxva = build_out.MismatchDxva;
   } else if (is_mpeg4) {
      const VCODEC_MPEG4_BUILD_IN bin = d3d10umd_vidlegacy::PrepareMpeg4Build(
         *pp_mpeg4, (const DXVA_QmatrixData *)in->qm,
         (const DXVA_SliceInfo *)in->slices, slice_count, (uint32_t)stream_va,
         in->stream_bytes, l.surfaces, (uint32_t)aux_va, aux,
         (uint32_t)l.directmv.va);
      VCODEC_MPEG4_BUILD_OUT build_out;
      VCODEC_MPEG4_ERROR err;
      memset(&build_out, 0, sizeof build_out);
      memset(&err, 0, sizeof err);
      build_ret = vcodec_mpeg4_build(&bin, &write_table, &build_out, &err);
      build_field = err.Field;
      build_value = err.Value;
      build_reg = err.Reg;
      build_sub = err.SubCode;
      vop_out = build_out.VopType;
   } else {
      const VCODEC_MPEG2_BUILD_IN bin = d3d10umd_vidlegacy::PrepareMpeg2Build(
         codec, *pp_mpeg, (const DXVA_QmatrixData *)in->qm,
         (const DXVA_SliceInfo *)in->slices, slice_count, (uint32_t)stream_va,
         in->stream_bytes, l.surfaces, (uint32_t)aux_va, aux);
      VCODEC_MPEG2_ERROR err;
      memset(&err, 0, sizeof err);
      build_ret = vcodec_mpeg2_build(&bin, &l.mpeg2, &write_table, &err);
      build_field = err.Field;
      build_value = err.Value;
      build_reg = err.Reg;
      build_sub = err.SubCode;
   }
   core_unmap_buffer(core, aux_transfer);
   if (stream)
      core_unmap_buffer(core, stream_transfer);
   if (segmap)
      core_unmap_buffer(core, segmap_transfer);

   if (build_ret != 0u) {
      if (VideoLogOnce(log, LEGACY_LOG_END_BUILD)) {
         DebugPrintf("video: %s FAIL object=%s field=%s value=%u code=%u (%s) "
                     "reg=0x%03X subcode=%u frame=%u slot=%u entries=%u "
                     "slices=%u stream=%u%s\n", n.end, n.object,
                     build_field ? build_field
                                 : legacy_reason_name(core->codec, build_ret),
                     build_value, build_ret,
                     legacy_reason_name(core->codec, build_ret), build_reg,
                     build_sub, frame, slot, (unsigned)write_table.Count,
                     slice_count, in->stream_bytes, tag);
      }
      *mark = "build";
      out = rejected;
      return false;
   }
   if (mismatch && VideoLogOnce(log, LEGACY_LOG_END_MISMATCH)) {
      /* VP8 的帧头与 DXVA 不符只报告不拒绝（寄存器一律取 DXVA 的值）。 */
      DebugPrintf("video: %s vp8 header differs from DXVA, reported only "
                  "(object=%s field=%s streamValue=%u dxvaValue=%u frame=%u)%s\n",
                  n.end, n.object, mismatch, mismatch_hdr, mismatch_dxva, frame,
                  tag);
   }

   /* MPEG-1/2 的场寄存器随帧抽样写一行：与 vdecprobe 每幅图像的 "submitted" 行
    * 同一组值（写表里交给内核的那几条），两条路读到的硬件应当逐位相同。寄存器
    * 57 的隔行、场结构、顶场、B、inter 五位决定这一帧写到哪些行，63 是输出亮度
    * 地址（底场加一行），120 是宏块数与场图的场序位（bit5）、交替扫描（bit6），
    * 131、148 是前向的两个参考、134、135 是后向的两个参考——场序与参考场选择写
    * 错时的判读全在这一行。 */
   if (pp_mpeg != NULL) {
      static unsigned field_cnt = 0;
      if (d3d10umd_log_slot(&field_cnt)) {
         const uint32_t r57 = legacy_write_value(write_table, 57u * 4u);
         const uint32_t r63 = legacy_write_value(write_table, 63u * 4u);
         const uint32_t r120 = legacy_write_value(write_table, 120u * 4u);

         DebugPrintf("video: %s legacy mpeg field regs r57=0x%08X (interlace %u fieldmode "
                     "%u topfield %u b %u inter %u) r63=0x%08X r120=0x%08X "
                     "(topfieldfirst %u alt_scan %u mb %ux%u) r131=0x%08X r148=0x%08X "
                     "r134=0x%08X r135=0x%08X frame=%u surface=%u%s\n",
                     n.end, (unsigned)r57, (unsigned)((r57 >> 17) & 1u),
                     (unsigned)((r57 >> 16) & 1u), (unsigned)((r57 >> 13) & 1u),
                     (unsigned)((r57 >> 15) & 1u), (unsigned)((r57 >> 14) & 1u),
                     (unsigned)r63, (unsigned)r120, (unsigned)((r120 >> 5) & 1u),
                     (unsigned)((r120 >> 6) & 1u), (unsigned)((r120 >> 23) & 0x1FFu),
                     (unsigned)((r120 >> 11) & 0xFFu),
                     (unsigned)legacy_write_value(write_table, 131u * 4u),
                     (unsigned)legacy_write_value(write_table, 148u * 4u),
                     (unsigned)legacy_write_value(write_table, 134u * 4u),
                     (unsigned)legacy_write_value(write_table, 135u * 4u), frame, cur,
                     tag);
      }
   }
   return true;
}

/* 第四阶段：提交与后处理。sync_before → submit → CPU 等本帧栅栏（bindings_wait，
 * 旧格式不走 sync_after 的 GPU 等待）→ 等到之后再排 native_copy（源是当前号的
 * 原生块与解码器布局）→ record → 表面表写回（MPEG-4 记 VopType）→ 记最近一次
 * 提交的栅栏值。 */
static VideoCoreDecOutcome
legacy_frame_submit(VideoCoreDecoder *core, SubmitBindings &b,
                    const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                    const LegacyFrameState &st, uint32_t slot, uint32_t frame,
                    const char *tag, const RKG_VID_SUB_PRIV &write_table,
                    uint32_t vop_out, uint32_t slice_count, const char **mark)
{
   const VideoCoreDecNames &n = names_of(core);
   uint32_t *log = &core->logged;
   CoreLegacy &l = core->fmt->legacy;
   const d3d10umd_vidcaps::Codec codec = (d3d10umd_vidcaps::Codec)core->codec;
   const bool is_mpeg4 = codec == d3d10umd_vidcaps::CODEC_MPEG4_SP ||
                         codec == d3d10umd_vidcaps::CODEC_MPEG4_ASP;
   const uint32_t cur = st.cur;
   const uint32_t frameW = st.frameW;
   const uint32_t frameH = st.frameH;

   VideoCoreNativeSrc nsrc;
   memset(&nsrc, 0, sizeof nsrc);
   nsrc.res = l.native[cur].res;
   nsrc.size = l.layout.FrameSize;
   nsrc.pitch = l.layout.Pitch;
   nsrc.chromaOffset = l.layout.ChromaOffset;
   nsrc.width = frameW;
   nsrc.height = frameH;

   VideoCoreTarget target;
   memset(&target, 0, sizeof target);
   uint64_t next_fence = 0u;
   CorePost post = CORE_POST_OK;
   const VideoSubmitOutcome so = core_finish(
      core, &b, in, sink, &write_table, log, LEGACY_LOG_END_SUBMIT, tag, &target,
      8u, &next_fence, &nsrc, &post);
   if (so != VIDEO_SUBMIT_OK) {
      *mark = so == VIDEO_SUBMIT_DEVICE_LOST ? "device-lost" : "submit";
      return outcome_of_submit(so, next_fence);
   }

   /* 提交成功：表面表写当前号的 Luma（原生块的地址；NativeFor 已记过，这里把
    * "成功才写回"写显），MPEG-4 记本帧的 VopType；记最近一次提交的栅栏值。提交
    * 之后的收尾失败（含 native_copy）不影响参考，不置等待。 */
   *mark = NULL;
   (void)d3d10umd_vidlegacy::LegacySurfaceRecord(
      l.surfaces, cur, (uint32_t)l.native[cur].va);
   if (is_mpeg4)
      (void)d3d10umd_vidlegacy::LegacySurfaceRecordVopType(l.surfaces, cur,
                                                           (uint8_t)vop_out);
   l.last_fence = next_fence;

   if (VideoLogOnce(log, LEGACY_LOG_END_DONE)) {
      DebugPrintf("video: %s %s decoder slot=%u frame=%u fence=%llu entries=%u "
                  "slices=%u stream=%u surface=%u vop=%u\n", n.end, tag + 2,
                  slot, frame, (unsigned long long)next_fence,
                  (unsigned)write_table.Count, slice_count, in->stream_bytes, cur,
                  vop_out);
   }
   return outcome_of_post(post, next_fence);
}

static VideoCoreDecOutcome
core_end_frame_legacy_body(VideoCoreDecoder *core, SubmitBindings &b,
                           const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink,
                           const char **mark)
{
   LegacyFrameState st;
   VideoCoreDecOutcome out = outcome(VIDEO_DEC_OK, "EndFrame", 0u);
   if (!legacy_frame_admit(core, b, in, sink, st, mark, out))
      return out;

   const uint32_t slot = in->slot;
   const uint32_t frame = in->frame;
   const char *tag = legacy_end_tag(core->codec);

   if (legacy_frame_nvop(core, sink, st, slot, frame, tag, mark, out))
      return out;

   RKG_VID_SUB_PRIV write_table;
   uint32_t vop_out = 0u;
   uint32_t slice_count = 0u;
   if (!legacy_frame_build(core, b, in, sink, st, slot, frame, tag, mark,
                           write_table, vop_out, slice_count, out))
      return out;

   return legacy_frame_submit(core, b, in, sink, st, slot, frame, tag,
                              write_table, vop_out, slice_count, mark);
}

/* 结束帧的旧格式路径：主体失败时按它给的原因置"等关键帧"。 */
VideoCoreDecOutcome
core_end_frame_legacy(VideoCoreDecoder *core, SubmitBindings &b,
                      const VideoCoreFrameIn *in, const VideoCoreFrameSink *sink)
{
   const char *mark = NULL;
   const VideoCoreDecOutcome o = core_end_frame_legacy_body(core, b, in, sink, &mark);
   if (o.result != VIDEO_DEC_OK && mark)
      legacy_mark_failed(core, mark);
   return o;
}

}  /* namespace rkvcore_dec */
