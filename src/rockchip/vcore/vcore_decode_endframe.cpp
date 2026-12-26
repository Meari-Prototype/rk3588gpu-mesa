/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_decode_endframe.cpp --
 *    解码器公共层的结束帧入口 VideoCoreDecEndFrame（vcore_decode.h）：核对绑定与
 *    格式状态，再按格式分派到 vcore_decode_{h264,hevc,vp9,av1,legacy,jpeg}.cpp 的
 *    core_end_frame_<格式>。从 vcore_decode.cpp 的尾段原样搬来；单独成文件是为了不
 *    让 vcore_decode.cpp 与六个格式文件互调成环（vcore_decode_priv.h 的说明）。
 */
// 文档：VID-D11V-CORE

#include "vcore_decode_priv.h"

VideoCoreDecOutcome
VideoCoreDecEndFrame(VideoCoreDecoder *core, const VideoCoreFrameIn *in,
                     const VideoCoreFrameSink *sink)
{
   SubmitBindings b;
   if (!core || !in || !sink || !sink->target || !VideoCoreDecBindings(core, &b)) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s REJECT object=%s field=decoder value=%p "
                     "(decoder blocks not built)\n", names_of(core).end,
                     names_of(core).object, (void *)core);
      }
      return outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   }
   if (!core->fmt && (codec_is_vp9(core->codec) || codec_is_hevc(core->codec) ||
                      codec_is_av1(core->codec) || codec_is_legacy(core->codec))) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s REJECT object=%s field=format state value=NULL "
                     "codec=%u frame=%u\n", names_of(core).end,
                     names_of(core).object, core->codec, in->frame);
      }
      return outcome(VIDEO_DEC_REJECTED, "EndFrame", 0u);
   }

   if (codec_is_vp9(core->codec))
      return core_end_frame_vp9(core, b, in, sink);
   if (codec_is_hevc(core->codec))
      return core_end_frame_hevc(core, b, in, sink);
   if (codec_is_av1(core->codec))
      return core_end_frame_av1(core, b, in, sink);
   if (codec_is_legacy(core->codec))
      return core_end_frame_legacy(core, b, in, sink);
   if (codec_is_jpeg(core->codec))
      return core_end_frame_jpeg(core, b, in, sink);
   return core_end_frame_h264(core, b, in, sink);
}
