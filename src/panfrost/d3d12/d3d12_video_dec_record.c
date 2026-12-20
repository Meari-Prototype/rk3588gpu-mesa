/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码列表的 pfnDecodeFrame：核对一帧的入参，把参数副本记进一条命令记录（模块
 * 文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 录制只核对与拷贝，不碰公共层、不碰解码器堆的块：执行一整帧在延后段的工作线程
 * 上（d3d12_video_dec_exec.c），那时才知道帧放在哪条队列的上下文里。唯一的例外
 * 是后处理（解码时转换、直方图）要用的内部计算着色器：它们在追加记录之后就在这里
 * 编好（d3d12_video_dec_post_prepare），工作线程持堆锁时只派发、不编译。核对次序与
 * 原因短词在 d3d12_video_dec_rules.h 的 d3d12_video_dec_check_args。
 *
 * 记录的载荷就是 d3d12_video_list_append 交回的指针（struct d3d12_video_dec_cmd），
 * 帧参数的四份副本（图像参数、量化矩阵、霍夫曼表、片控制）与参考数组经
 * d3d12_video_list_copy 另置，记录里存指针。转换参数与四个直方图分量的缓冲只记
 * 资源、子资源与偏移（CPU 按描述读的取值随本帧的 DDI 入参来，不另拷）。副本
 * 按先拷副本、最后追加记录的次序做：副本拷不出来时列表已经进入出错态，记录还没
 * 进列表，执行一侧不会读到半条记录。出错态的列表仍然执行已有的记录，因此不能
 * 先追加一条填一半的记录再拷。
 *
 * 执行函数不随记录挂：执行器（d3d12_video_exec.c）按记录种类查执行器表，视频区
 * 装解码列表表时把 DECODE_FRAME 那一行换成 d3d12_video_dec_exec_execute（在
 * d3d12_video_dec_exec.c）。录制只核对与拷贝，不碰解码器堆的块与公共层。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_dec.h"

#include "d3d12_log.h"
#include "d3d12_format.h"
#include "d3d12_resource.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_list.h"
#include "d3d12_video_vp.h"

#include "rockchip/vcore/vcore_c.h"

#include <stdio.h>
#include <string.h>

/* 帧参数的上限与编码格式号在 rules.h 里有一份同值的副本（那个头不包含 DDI 头与
 * vcore 的头），这里核对两处一致。 */
_Static_assert(D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX ==
                  D3D12DDI_VIDEO_DECODE_MAX_ARGUMENTS_0020,
               "the frame argument limit matches the DDI constant");
_Static_assert(D3D12_VIDEO_DEC_HIST_COMPONENTS ==
                  D3D12DDI_VIDEO_DECODE_MAX_HISTOGRAM_COMPONENTS,
               "the histogram component count matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_DEC_CODEC_H264 ==
                     (unsigned)VCORE_C_CODEC_H264 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_HEVC_MAIN ==
                     (unsigned)VCORE_C_CODEC_HEVC_MAIN &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10 ==
                     (unsigned)VCORE_C_CODEC_HEVC_MAIN10 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0 ==
                     (unsigned)VCORE_C_CODEC_VP9_PROFILE0 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2 ==
                     (unsigned)VCORE_C_CODEC_VP9_PROFILE2 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_AV1_MAIN ==
                     (unsigned)VCORE_C_CODEC_AV1_MAIN &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MPEG2 ==
                     (unsigned)VCORE_C_CODEC_MPEG2 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MPEG1 ==
                     (unsigned)VCORE_C_CODEC_MPEG1 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MPEG2_AND_1 ==
                     (unsigned)VCORE_C_CODEC_MPEG2AND1 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MPEG4_SIMPLE ==
                     (unsigned)VCORE_C_CODEC_MPEG4_SP &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MPEG4_ADVANCED_SIMPLE ==
                     (unsigned)VCORE_C_CODEC_MPEG4_ASP &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_VP8 ==
                     (unsigned)VCORE_C_CODEC_VP8 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MJPEG_420 ==
                     (unsigned)VCORE_C_CODEC_MJPEG_420 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MJPEG_422 ==
                     (unsigned)VCORE_C_CODEC_MJPEG_422 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_MJPEG_444 ==
                     (unsigned)VCORE_C_CODEC_MJPEG_444 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_JPEG_420 ==
                     (unsigned)VCORE_C_CODEC_JPEG_420 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_JPEG_422 ==
                     (unsigned)VCORE_C_CODEC_JPEG_422 &&
                  (unsigned)D3D12_VIDEO_DEC_CODEC_JPEG_444 ==
                     (unsigned)VCORE_C_CODEC_JPEG_444,
               "the codec numbers match VcoreCCodec");

/* 帧参数种类 3 是霍夫曼表：WDK 头 d3d12umddi.h 的
 * D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0097_HUFFMAN_TABLE 取 3，rules.h 的那份
 * 副本按它判定。 */
_Static_assert((unsigned)D3D12DDI_VIDEO_DECODE_PARAMETER_TYPE_0097_HUFFMAN_TABLE ==
                  3u,
               "the Huffman table argument type is 3");

/* 参考数组的临时副本：最多一帧的表面号那么多项，拷进分配器的内存之后即不再用。 */
struct video_dec_refs {
   struct d3d12_video_dec_ref ref[D3D12_VIDEO_DEC_SURFACE_COUNT];
};

/* 句柄指向的资源对象；句柄为空时返回 NULL。 */
static struct d3d12_resource *
video_dec_resource(D3D12DDI_HRESOURCE hResource)
{
   return (struct d3d12_resource *)hResource.pDrvPrivate;
}

/* 拒绝一帧：写一行原因（对象、字段、取值、编码格式与帧号）并把列表置入出错态，
 * 经 pfnSetCommandListErrorCb 报一次 E_INVALIDARG。同一句话只写第一次，由
 * d3d12_video_list_fail 按格式化后的整句做键；取值不同的两次拒绝各写一行，原因
 * 才查得清。detail 是尺寸一类的补充文字（两端的数写不进一个取值），其余原因传
 * NULL。 */
static void
video_dec_reject(struct d3d12_video_list *list, const char *why, uint64_t value,
                 const char *detail, const struct d3d12_video_decoder *decoder,
                 uint32_t frame)
{
   const char *codec =
      d3d12_video_dec_codec_name(decoder != NULL ? decoder->codec
                                                 : UINT32_MAX);

   d3d12_video_list_fail(list, E_INVALIDARG,
                         "pfnDecodeFrame: reject field=%s value=%llu%s codec=%s "
                         "frame=%u, the frame is not recorded",
                         why, (unsigned long long)value,
                         detail != NULL ? detail : "", codec, frame);
}

/* 拒绝行的补充文字：尺寸的核对有输出、参考与缓冲两端，单写一个取值看不出另一
 * 端。按原因短词写两端的数，其余原因为空串。 */
static void
video_dec_detail(const struct d3d12_video_dec_args *args, const char *why,
                 uint64_t value, char *text, size_t size)
{
   text[0] = '\0';
   if (strcmp(why, D3D12_VIDEO_DEC_WHY_HIST_SIZE) == 0) {
      unsigned i;

      /* value 是这一项的末尾字节（偏移加 1024），按它找回那一项。 */
      for (i = 0; i < D3D12_VIDEO_DEC_HIST_COMPONENTS; ++i) {
         const struct d3d12_video_dec_hist_arg *h = &args->hist[i];

         if (h->has_buffer &&
             h->offset + D3D12_VIDEO_DEC_HIST_BYTES == value) {
            snprintf(text, size, " component=%u buffer=%llu", i,
                     (unsigned long long)h->buffer_size);
            break;
         }
      }
   } else if (strcmp(why, D3D12_VIDEO_DEC_WHY_CONV_COLOR_SPACE) == 0) {
      snprintf(text, size, " decode-cs=%u out-cs=%u",
               args->conv_decode_color_space, args->conv_out_color_space);
   } else if (strcmp(why, D3D12_VIDEO_DEC_WHY_CONV_REFERENCE_SIZE) == 0) {
      snprintf(text, size, " ref=%ux%u decode=%ux%u", args->conv_ref_width,
               args->conv_ref_height, args->heap_width, args->heap_height);
   } else if (strcmp(why, D3D12_VIDEO_DEC_WHY_CONV_OUTPUT_SIZE) == 0) {
      snprintf(text, size, " out=%ux%u res=%ux%u", args->conv_out_width,
               args->conv_out_height, args->conv_out_res_width,
               args->conv_out_res_height);
   }
}

/* 录制成功之后一行详细日志：列表、两个对象、帧号、参数份数与副本的字节数。 */
static void
video_dec_recorded(struct d3d12_video_list *list,
                   const struct d3d12_video_dec_cmd *cmd, size_t ref_bytes)
{
   d3d12_log_verbose("pfnDecodeFrame: video command list %p: decoder %p heap %p "
                     "frame %u recorded: codec=%s bytes=%llu refs=%u "
                     "pic=%u qm=%u huff=%u slices=%u ref_bytes=%llu",
                     (void *)list, (void *)cmd->decoder, (void *)cmd->heap,
                     cmd->frame, d3d12_video_dec_codec_name(cmd->codec),
                     (unsigned long long)cmd->bitstream_size, cmd->ref_count,
                     cmd->pic_size, cmd->qm_size, cmd->huff_size,
                     cmd->slice_count * cmd->slice_size,
                     (unsigned long long)ref_bytes);
}

void APIENTRY
d3d12_video_dec_decode_frame(
   D3D12DDI_HCOMMANDLIST hDrvCommandList,
   D3D12DDI_HVIDEODECODER_0020 hDrvDecoder,
   const D3D12DDI_VIDEO_DECODE_OUTPUT_STREAM_ARGUMENTS_0041_1 *
      pOutputStreamParameters,
   const D3D12DDI_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS_0032 *
      pInputStreamParameters)
{
   struct d3d12_video_list *list;
   const D3D12DDI_VIDEO_DECODE_INPUT_STREAM_ARGUMENTS_0032 *in =
      pInputStreamParameters;
   const D3D12DDI_VIDEO_DECODE_OUTPUT_STREAM_ARGUMENTS_0041_1 *out =
      pOutputStreamParameters;
   struct d3d12_video_decoder *decoder;
   struct d3d12_video_decoder_heap *heap;
   struct d3d12_resource *output = NULL;
   struct d3d12_resource *reference = NULL;
   struct d3d12_resource *bitstream = NULL;
   const D3D12DDIARG_CREATERESOURCE_0109 *output_desc = NULL;
   const D3D12DDIARG_CREATERESOURCE_0109 *bitstream_desc = NULL;
   struct d3d12_video_dec_args args;
   struct video_dec_refs refs;
   const D3D12DDI_VIDEO_DECODE_FRAME_ARGUMENT_0020 *pic_arg = NULL;
   const D3D12DDI_VIDEO_DECODE_FRAME_ARGUMENT_0020 *qm_arg = NULL;
   const D3D12DDI_VIDEO_DECODE_FRAME_ARGUMENT_0020 *huff_arg = NULL;
   const D3D12DDI_VIDEO_DECODE_FRAME_ARGUMENT_0020 *slice_arg = NULL;
   struct d3d12_video_dec_cmd *cmd;
   const void *pic = NULL, *qm = NULL, *huff = NULL;
   void *slices = NULL, *refs_copy = NULL;
   uint32_t pic_size, qm_size, slice_size, huff_size;
   size_t ref_bytes = 0;
   char detail[64];
   const char *why = NULL;
   uint64_t value = 0;
   uint32_t frame, i;

   if (!d3d12_video_list_record(hDrvCommandList, "pfnDecodeFrame", &list))
      return;

   /* 两个参数块都由运行时给出；为空按调用错误拒绝。 */
   if (in == NULL || out == NULL) {
      video_dec_reject(list,
                       in == NULL ? D3D12_VIDEO_DEC_WHY_INPUT_ARGS
                                  : D3D12_VIDEO_DEC_WHY_OUTPUT_ARGS,
                       0, NULL, NULL, 0);
      return;
   }

   decoder = (struct d3d12_video_decoder *)hDrvDecoder.pDrvPrivate;
   if (decoder != NULL && decoder->magic != D3D12_VIDEO_DECODER_MAGIC)
      decoder = NULL;
   heap = (struct d3d12_video_decoder_heap *)
             in->hDrvVideoDecoderHeap.pDrvPrivate;
   if (heap != NULL && heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
      heap = NULL;
   frame = decoder != NULL ? decoder->frames + 1u : 0u;

   memset(&args, 0, sizeof args);
   args.codec = decoder != NULL ? decoder->codec : 0u;
   args.decoder_ok = decoder != NULL;
   args.heap_ok = heap != NULL;
   args.profile_match = decoder != NULL && heap != NULL &&
                        memcmp(decoder->profile, heap->profile, 16) == 0;
   args.heap_codec = heap != NULL ? heap->codec : 0u;

   /* 帧参数：个数超过上限时只填上限那么多项，核对按个数先拒绝。 */
   args.num_args = in->NumFrameArguments;
   for (i = 0; i < args.num_args && i < D3D12_VIDEO_DEC_FRAME_ARGUMENT_MAX;
        ++i) {
      args.args[i].type = (uint32_t)in->FrameArguments[i].Type;
      args.args[i].has_data = in->FrameArguments[i].pData != NULL;
      args.args[i].size = in->FrameArguments[i].Size;
   }

   bitstream = video_dec_resource(in->CompressedBitstream.hDrvBuffer);
   bitstream_desc = d3d12_resource_desc(bitstream);
   args.bitstream_is_buffer =
      bitstream_desc != NULL &&
      bitstream_desc->ResourceType == D3D12DDI_RT_BUFFER;
   args.bitstream_resource_type =
      bitstream_desc != NULL ? (uint32_t)bitstream_desc->ResourceType : 0u;
   args.bitstream_offset = in->CompressedBitstream.Offset;
   args.bitstream_size = in->CompressedBitstream.Size;
   args.bitstream_buffer_size = d3d12_resource_size(bitstream);

   output = video_dec_resource(out->hDrvOutputTexture2D);
   output_desc = d3d12_resource_desc(output);
   args.output_ok = output_desc != NULL;
   args.output_format =
      output_desc != NULL ? (uint32_t)output_desc->Format : 0u;
   args.heap_format = heap != NULL ? heap->format : 0u;
   args.heap_width = heap != NULL ? heap->width : 0u;
   args.heap_height = heap != NULL ? heap->height : 0u;
   args.output_subresource = out->OutputSubresource;
   args.output_mips = output_desc != NULL ? output_desc->MipLevels : 0u;
   args.output_layers =
      output_desc != NULL ? output_desc->DepthOrArraySize : 0u;
   /* 输出的平面数按格式取（NV12、P010 两平面，单平面打包的 YUY2 一个）：子资源
    * 拆分按它核平面号的上限。没有资源对象时为 0，子资源一项随之拒绝。 */
   args.output_planes =
      output_desc != NULL ? d3d12_format_plane_count(output_desc->Format) : 0u;

   args.ref_count = in->ReferenceFrames.NumTexture2Ds;
   args.heap_dpb = heap != NULL ? heap->dpb_count : 0u;
   args.ref_missing = -1;
   args.ref_heap_bad = -1;
   for (i = 0; i < args.ref_count; ++i) {
      struct d3d12_video_decoder_heap *ref_heap = NULL;

      if (in->ReferenceFrames.hDrvTexture2Ds == NULL ||
          in->ReferenceFrames.hDrvTexture2Ds[i].pDrvPrivate == NULL) {
         args.ref_missing = (int32_t)i;
         break;
      }
      if (in->ReferenceFrames.hDrvVideoDecoderHeaps != NULL) {
         ref_heap = (struct d3d12_video_decoder_heap *)
                       in->ReferenceFrames.hDrvVideoDecoderHeaps[i].pDrvPrivate;
         if (ref_heap != NULL &&
             ref_heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC) {
            args.ref_heap_bad = (int32_t)i;
            break;
         }
      }
   }

   args.conversion_enable = out->ConversionArguments.Enable != FALSE;
   if (args.conversion_enable) {
      const D3D12DDI_VIDEO_DECODE_CONVERSION_ARGUMENTS_0041 *conv =
         &out->ConversionArguments;
      const D3D12DDIARG_CREATERESOURCE_0109 *ref_desc;
      const char *pair_why = NULL;

      reference = video_dec_resource(conv->hDrvReferenceTexture2D);
      ref_desc = d3d12_resource_desc(reference);
      args.conv_decode_color_space = (uint32_t)conv->DecodeColorSpace;
      args.conv_out_color_space = (uint32_t)conv->OutputColorSpace;
      args.conv_out_width = conv->OutputWidth;
      args.conv_out_height = conv->OutputHeight;
      args.conv_ref_given = reference != NULL;
      args.conv_ref_subresource = conv->ReferenceSubresource;
      args.conv_ref_format =
         ref_desc != NULL ? (uint32_t)ref_desc->Format : 0u;
      args.conv_ref_width = ref_desc != NULL ? (uint32_t)ref_desc->Width : 0u;
      args.conv_ref_height = ref_desc != NULL ? ref_desc->Height : 0u;
      if (ref_desc != NULL) {
         uint32_t mip, layer, plane;

         args.conv_ref_subresource_ok =
            d3d12_video_dec_subres_split(conv->ReferenceSubresource,
                                         ref_desc->MipLevels,
                                         ref_desc->DepthOrArraySize, &mip, &layer,
                                         &plane) &&
            mip == 0u && plane == 0u;
      }
      args.conv_out_res_width =
         output_desc != NULL ? (uint32_t)output_desc->Width : 0u;
      args.conv_out_res_height =
         output_desc != NULL ? output_desc->Height : 0u;
      /* 两侧的格式与颜色空间对由共用判定给出结论，规则头按它拒绝（与类 3 的
       * 回答同一份）。 */
      (void)d3d12_video_process_pair_check(
         args.heap_format, args.conv_decode_color_space, args.output_format,
         (uint32_t)conv->OutputColorSpace, args.heap_width, args.heap_height, 0,
         &pair_why);
      args.conv_pair_why = pair_why;
   }

   /* 直方图的四个分量：给了缓冲的项记资源与偏移，核对在规则头里逐项做。 */
   for (i = 0; i < D3D12DDI_VIDEO_DECODE_MAX_HISTOGRAM_COMPONENTS; ++i) {
      struct d3d12_resource *buffer =
         video_dec_resource(out->Histograms[i].hDrvBuffer);
      const D3D12DDIARG_CREATERESOURCE_0109 *buffer_desc =
         d3d12_resource_desc(buffer);

      args.hist[i].has_buffer = out->Histograms[i].hDrvBuffer.pDrvPrivate != NULL;
      args.hist[i].is_buffer =
         buffer_desc != NULL &&
         buffer_desc->ResourceType == D3D12DDI_RT_BUFFER;
      args.hist[i].resource_type =
         buffer_desc != NULL ? (uint32_t)buffer_desc->ResourceType : 0u;
      args.hist[i].offset = out->Histograms[i].Offset;
      args.hist[i].buffer_size = d3d12_resource_size(buffer);
   }

   args.decryption_present =
      in->DecryptionParameters.hDrvCryptoSessionPolicy.pDrvPrivate != NULL ||
      in->DecryptionParameters.pIV != NULL ||
      in->DecryptionParameters.pSubSampleMappingBlock != NULL ||
      in->DecryptionParameters.SubSampleMappingCount != 0u;

   if (!d3d12_video_dec_check_args(&args, &why, &value)) {
      video_dec_detail(&args, why, value, detail, sizeof detail);
      video_dec_reject(list, why, value,
                       detail[0] != '\0' ? detail : NULL, decoder, frame);
      return;
   }

   d3d12_video_dec_struct_sizes(decoder->codec, &pic_size, &qm_size,
                                &slice_size, &huff_size);

   /* 四份副本的源：核对通过之后种类与大小都与格式相合，各取那一项。 */
   for (i = 0; i < args.num_args; ++i) {
      switch (args.args[i].type) {
      case 0:
         pic_arg = &in->FrameArguments[i];
         break;
      case 1:
         qm_arg = &in->FrameArguments[i];
         break;
      case 3:
         huff_arg = &in->FrameArguments[i];
         break;
      default:
         slice_arg = &in->FrameArguments[i];
         break;
      }
   }

   /* 参考数组先填进临时表再拷：ddi 的参考表只在这一帧里有效，记录要留下资源与
    * 子资源。 */
   ref_bytes = (size_t)args.ref_count * sizeof(struct d3d12_video_dec_ref);
   for (i = 0; i < args.ref_count; ++i) {
      refs.ref[i].resource =
         video_dec_resource(in->ReferenceFrames.hDrvTexture2Ds[i]);
      refs.ref[i].subresource = in->ReferenceFrames.pSubresources != NULL
                                   ? in->ReferenceFrames.pSubresources[i]
                                   : 0u;
      refs.ref[i].heap =
         in->ReferenceFrames.hDrvVideoDecoderHeaps != NULL
            ? (struct d3d12_video_decoder_heap *)
                 in->ReferenceFrames.hDrvVideoDecoderHeaps[i].pDrvPrivate
            : NULL;
   }

   /* 先拷副本，最后追加记录（见文件头的次序说明）。 */
   if (pic_arg != NULL) {
      pic = d3d12_video_list_copy(list, pic_arg->pData, pic_arg->Size);
      if (pic == NULL)
         return;
   }
   if (qm_arg != NULL) {
      qm = d3d12_video_list_copy(list, qm_arg->pData, qm_arg->Size);
      if (qm == NULL)
         return;
   }
   if (huff_arg != NULL) {
      huff = d3d12_video_list_copy(list, huff_arg->pData, huff_arg->Size);
      if (huff == NULL)
         return;
   }
   if (slice_arg != NULL) {
      slices = d3d12_video_list_copy(list, slice_arg->pData, slice_arg->Size);
      if (slices == NULL)
         return;
   }
   if (ref_bytes != 0) {
      refs_copy = d3d12_video_list_copy(list, refs.ref, ref_bytes);
      if (refs_copy == NULL)
         return;
   }

   cmd = d3d12_video_list_append(list, D3D12_VIDEO_CMD_DECODE_FRAME,
                                 sizeof(*cmd));
   if (cmd == NULL)
      return;
   memset(cmd, 0, sizeof(*cmd));
   cmd->decoder = decoder;
   cmd->heap = heap;
   cmd->codec = decoder->codec;
   cmd->frame = frame;
   /* 解码写进的目标：不开转换时是目的资源，开转换时是参考纹理；参考纹理为空时
    * 解码写进堆内原生面，output 留空（执行一侧按 conv.native_internal 建面）。 */
   if (args.conversion_enable) {
      cmd->output = reference;
      cmd->output_subresource =
         reference != NULL ? out->ConversionArguments.ReferenceSubresource : 0u;
   } else {
      cmd->output = output;
      cmd->output_subresource = out->OutputSubresource;
   }
   cmd->output_plane = 0;
   cmd->conv.enable = args.conversion_enable;
   if (args.conversion_enable) {
      cmd->conv.reference = reference;
      cmd->conv.reference_subresource =
         reference != NULL ? out->ConversionArguments.ReferenceSubresource : 0u;
      cmd->conv.output = output;
      cmd->conv.output_subresource = out->OutputSubresource;
      cmd->conv.output_width = out->ConversionArguments.OutputWidth;
      cmd->conv.output_height = out->ConversionArguments.OutputHeight;
      cmd->conv.decode_color_space =
         (uint32_t)out->ConversionArguments.DecodeColorSpace;
      cmd->conv.output_color_space =
         (uint32_t)out->ConversionArguments.OutputColorSpace;
      cmd->conv.native_internal = reference == NULL ? 1 : 0;
   }
   for (i = 0; i < D3D12DDI_VIDEO_DECODE_MAX_HISTOGRAM_COMPONENTS; ++i) {
      if (args.hist[i].has_buffer) {
         cmd->hist[i].resource =
            video_dec_resource(out->Histograms[i].hDrvBuffer);
         cmd->hist[i].offset = out->Histograms[i].Offset;
      }
   }
   cmd->bitstream = bitstream;
   cmd->bitstream_offset = in->CompressedBitstream.Offset;
   cmd->bitstream_size = in->CompressedBitstream.Size;
   cmd->ref_count = args.ref_count;
   cmd->refs = refs_copy;
   cmd->pic = pic;
   cmd->pic_size = pic_arg != NULL ? pic_size : 0u;
   cmd->qm = qm;
   cmd->qm_size = qm_arg != NULL ? qm_size : 0u;
   cmd->huff = huff;
   cmd->huff_size = huff_arg != NULL ? huff_size : 0u;
   cmd->slices = slices;
   cmd->slice_size = slice_size;
   cmd->slice_count =
      slice_arg != NULL ? (uint32_t)(slice_arg->Size / slice_size) : 0u;
   cmd->result.status = 0;
   cmd->result.mb_count = 0;
   cmd->result.fence = 0;
   cmd->result.outcome = 0;
   /* 本列表当前有谓词时这一帧受谓词管：执行一侧先判定，跳过就不提交。快照格的
    * 地址与操作记在记录里，值在 SetPredication 那一小段伴随段里已经取定。 */
   d3d12_video_list_predicate(list, &cmd->predicate);

   /* 后处理的内部着色器在这里（应用线程、不持堆锁）编好：第一次编译要数秒，放在
    * 工作线程上会整段持着堆锁，应用等这一批的栅栏会超时。没有后处理的帧什么也
    * 不做。 */
   d3d12_video_dec_post_prepare(heap, cmd);

   decoder->frames = frame;
   video_dec_recorded(list, cmd, ref_bytes);
}
