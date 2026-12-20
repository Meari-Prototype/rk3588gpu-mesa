/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频各表按启用的 VIDEO 特性版本换版（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/ddi/）。
 *
 * 填表入口按适配器记下的启用版本，把按基表填好的表写进运行时给的新版结构：
 * 设备视频表 0110（第 7、8、23、24 项换型）、处理列表 0106（第 9 项）与编码列表
 * 0103（第 15、16 项换型，第 18 项新增）在这里按三类名单转换。视频处理器的两项
 * 与处理列表的 pfnProcessFrame 原样转调 d3d12_video_vp.c 与
 * d3d12_video_vp_record.c 的同版本入口（查找表在那里存、核与录制）；编码列表的
 * 换型入口做参数换算后调用现有函数，新增项写原因拒绝。
 *
 * 新字段的缺省值：处理器的每路输入描述在 0106 版多一项
 * D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0 ConfigurationLUT
 * （3DLUT 查找表的配置，全 0 表示不启用，由 d3d12_video_vp.c 的一组入口处理）；
 * 处理列表一帧的每路输入参数多一项
 * D3D12DDI_VIDEO_PROCESS_TRANSFORM_LUT_0111_0 LUTMode（同一套查找表配置）；编码器
 * 堆的建立与建参大小在 0110 版多一项 UINT Pow2DownscaleFactor（帧分析的降采样倍
 * 数，0 表示不做帧分析）。编码 0103 的输入多一项可选元数据开关，图像控制描述
 * 内多运动矢量、脏区域、纹理 QP 图与帧分析四项，编码数据的 HEVC 指针换成
 * _HEVC2_0108_0（十个新字段为 0 时是缺省）；输出多一项帧分析的重建帧，第一项换
 * 成带通知模式的压缩码流。处理器的查找表配置与处理列表一帧的查找表由视频处理的
 * 入口存、核与录制；编码一侧的新字段本驱动不做这些功能：不是缺省值时按原因拒绝，
 * 私有大小仍回旧参数的大小（SIZE_T 装不下错误码）。
 *
 * 旧字段的含义在两版之间不变。处理参数的 0106 版是 0043 版加表尾一项，前缀关系
 * 由 d3d12_video_vp_record.c 的编译期断言逐字段核对（偏移相同、旧结构装得进新
 * 字段之前）。编码参数与 0103 版不是前缀关系：图像控制描述的内嵌类型换了、其后的
 * 字段因此换了偏移，逐字段复制并写明每个字段。编码的换型入口复制旧参数交给现有
 * 函数，现有函数读的字段都在旧结构里，读不到新字段。
 *
 * 文档：VID-D12V-DDI
 */

#include "d3d12_video_ddi_ver.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_list.h"
#include "d3d12_ddi_members.h"
#include "d3d12_log.h"
#include "d3d12_video_enc.h"
#include "d3d12_video_list.h"
#include "d3d12_video_vp.h"

/* 编码器堆的建立参数在 0110 版里是 0080_2 版加表尾的 Pow2DownscaleFactor：
 * 七个字段同偏移，整份 0080_2 装得进新字段之前。 */
#define D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(field)                            \
   _Static_assert(                                                           \
      offsetof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0, field) ==       \
         offsetof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2, field),      \
      "the 0110_0 encoder heap description must keep the 0080_2 prefix: "    \
      #field)

D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(NodeMask);
D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(Flags);
D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(EncodeCodec);
D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(EncodeProfile);
D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(EncodeLevel);
D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(ResolutionsListCount);
D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD(pResolutionList);

_Static_assert(sizeof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2) <=
                  offsetof(D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0,
                           Pow2DownscaleFactor),
               "the 0080_2 encoder heap description must fit before "
               "Pow2DownscaleFactor of the 0110_0 description");

#undef D3D12_VIDEO_ENCODER_HEAP_ARG_FIELD

/* ---- 建视频处理器的换型入口 ------------------------------------------------ */

/* 版本 37 以上的建处理器两个入口：查找表配置的存储与核对在 d3d12_video_vp.c 的
 * _0106 入口（每路另存一份 ConfigurationLUT；输入颜色空间是 CUSTOM 的流必须开
 * ENABLE 且配置有效，其余流必须全 0），这里只转调，参数原样交给它。私有大小装
 * 不下错误码：配置不合时建参大小仍回答对象的大小，由建立入口与类 53 的回答写
 * 原因。 */
SIZE_T APIENTRY
d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs)
{
   return d3d12_video_vp_calc_private_size_0106(hDevice, pArgs);
}

HRESULT APIENTRY
d3d12_ddi_0110_pfnCreateVideoProcessor(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor)
{
   return d3d12_video_vp_create_0106(hDevice, pArgs, hDrvVideoProcessor);
}

/* ---- 建编码器堆的换型入口 -------------------------------------------------- */

/* Pow2DownscaleFactor 的原因行：对象是入口名，字段是取值。同一入口只写第一次。 */
static void
video_encoder_heap_pow2_log(const char *entry, UINT factor, const char *result)
{
   d3d12_log_once(entry, "frame analysis downscale",
                  "%s: Pow2DownscaleFactor=%u is not the default (0), the "
                  "frame analysis downscale is not supported by this driver, "
                  "%s",
                  entry, factor, result);
}

/* 把 0110_0 版的建立参数换成 0080_2 版：前七个字段直接复制，Pow2DownscaleFactor
 * 不复制（调用方已确认它是缺省值）。 */
static void
video_encoder_heap_args_0110(
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 *in,
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *out)
{
   memset(out, 0, sizeof(*out));
   out->NodeMask = in->NodeMask;
   out->Flags = in->Flags;
   out->EncodeCodec = in->EncodeCodec;
   out->EncodeProfile = in->EncodeProfile;
   out->EncodeLevel = in->EncodeLevel;
   out->ResolutionsListCount = in->ResolutionsListCount;
   out->pResolutionList = in->pResolutionList;
}

SIZE_T APIENTRY
d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 *pArgs)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;

   if (pArgs == NULL)
      return d3d12_video_enc_heap_calc_private_size(hDevice, NULL);
   if (pArgs->Pow2DownscaleFactor != 0u)
      video_encoder_heap_pow2_log("pfnCalcPrivateVideoEncoderHeapSize",
                                  pArgs->Pow2DownscaleFactor,
                                  "the private size of the old heap "
                                  "description is answered");
   video_encoder_heap_args_0110(pArgs, &args);
   return d3d12_video_enc_heap_calc_private_size(hDevice, &args);
}

HRESULT APIENTRY
d3d12_ddi_0110_pfnCreateVideoEncoderHeap(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 *pArgs,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hDrvVideoEncoderHeap)
{
   D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 args;

   if (pArgs == NULL)
      return d3d12_video_enc_heap_create(hDevice, NULL, hDrvVideoEncoderHeap);
   if (pArgs->Pow2DownscaleFactor != 0u) {
      /* 拒绝时清掉堆对象的私有内存（含内嵌的内部块存储）：运行时随后调
       * pfnDestroyVideoEncoderHeap，零魔数让它什么也不做。 */
      if (hDrvVideoEncoderHeap.pDrvPrivate != NULL) {
         SIZE_T size;

         video_encoder_heap_args_0110(pArgs, &args);
         size = d3d12_video_enc_heap_calc_private_size(hDevice, &args);
         memset(hDrvVideoEncoderHeap.pDrvPrivate, 0, size);
      }
      video_encoder_heap_pow2_log("pfnCreateVideoEncoderHeap",
                                  pArgs->Pow2DownscaleFactor,
                                  "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   video_encoder_heap_args_0110(pArgs, &args);
   return d3d12_video_enc_heap_create(hDevice, &args, hDrvVideoEncoderHeap);
}

/* ---- 处理列表 0106 的换型入口 ------------------------------------------------ */

/* 第 9 项 pfnProcessFrame：参数原样交给 d3d12_video_vp_record.c 的 _0106 录制
 * 入口。这一项不在这里做参数换算：录制入口同时用 0043 版的前缀与表尾的
 * LUTMode（两个结构的字段关系由该文件的编译期断言核对），查找表一帧按每路的
 * 配置核对、把表拷进临时缓冲并录制。 */
void APIENTRY
d3d12_ddi_0106_pfnProcessFrame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032
      *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106
      *pInputStreamParameters,
   UINT NumInputStreams)
{
   d3d12_video_vp_process_frame_0106(hCommandList, hDrvVideoProcessor,
                                     pOutputParameters, pInputStreamParameters,
                                     NumInputStreams);
}

/* ---- 编码列表 0103 的换型入口 ------------------------------------------------ */

/* 0108 版与 0082_0 版的图像控制编解码数据都是"一个大小字段加一个指针 union"，
 * 两份的大小相同，整份可以按字节复制（union 的成员类型不同，指针大小相同）。 */
_Static_assert(sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_0108_0) ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_0082_0),
               "the 0108 and 0082_0 picture control codec data must have the "
               "same size");

/* HEVC 的编解码数据在 0108 版是 0082_0 版加表尾十个字段：前十七个字段同偏移，
 * 整份 0082_0 装得进新字段之前。 */
#define D3D12_VIDEO_ENC_HEVC_FIELD(field)                                    \
   _Static_assert(                                                           \
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0, \
               field) ==                                                     \
         offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC_0082_0, \
                  field),                                                    \
      "the 0108_0 HEVC picture control data must keep the 0082_0 prefix: "   \
      #field)

D3D12_VIDEO_ENC_HEVC_FIELD(Flags);
D3D12_VIDEO_ENC_HEVC_FIELD(FrameType);
D3D12_VIDEO_ENC_HEVC_FIELD(slice_pic_parameter_set_id);
D3D12_VIDEO_ENC_HEVC_FIELD(PictureOrderCountNumber);
D3D12_VIDEO_ENC_HEVC_FIELD(TemporalLayerIndex);
D3D12_VIDEO_ENC_HEVC_FIELD(List0ReferenceFramesCount);
D3D12_VIDEO_ENC_HEVC_FIELD(pList0ReferenceFrames);
D3D12_VIDEO_ENC_HEVC_FIELD(List1ReferenceFramesCount);
D3D12_VIDEO_ENC_HEVC_FIELD(pList1ReferenceFrames);
D3D12_VIDEO_ENC_HEVC_FIELD(ReferenceFramesReconPictureDescriptorsCount);
D3D12_VIDEO_ENC_HEVC_FIELD(pReferenceFramesReconPictureDescriptors);
D3D12_VIDEO_ENC_HEVC_FIELD(List0RefPicModificationsCount);
D3D12_VIDEO_ENC_HEVC_FIELD(pList0RefPicModifications);
D3D12_VIDEO_ENC_HEVC_FIELD(List1RefPicModificationsCount);
D3D12_VIDEO_ENC_HEVC_FIELD(pList1RefPicModifications);
D3D12_VIDEO_ENC_HEVC_FIELD(QPMapValuesCount);
D3D12_VIDEO_ENC_HEVC_FIELD(pRateControlQPMap);

_Static_assert(
   sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC_0082_0) <=
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0,
               diff_cu_chroma_qp_offset_depth),
   "the 0082_0 HEVC picture control data must fit before the 0108_0 fields");

#undef D3D12_VIDEO_ENC_HEVC_FIELD

/* 两份编解码数据的大小不等（H.264 的字段比 HEVC 多五个），按 DataSize 认得出是
 * 哪一个；两版指向同一 H.264 结构，HEVC 的换成 0108 版。 */
_Static_assert(sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_0082_0) !=
                  sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0),
               "the H.264 and HEVC 0108 codec data sizes must differ so that "
               "DataSize tells the two apart");

/* 一帧编码的换算结果：输入与输出换成 0082_0 版与 0080_2 版，HEVC 的编解码数据
 * 另拷一份前缀，输入里的指针指向它。 */
struct video_enc_frame_args {
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 in;
   D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC_0082_0 hevc;
   D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 out;
};

/* 编码入口的原因行：入口名、字段与取值由调用方给，写对象（入口名与命令列表）、
 * 原因与结果，并把列表置为出错态（命令列表入口不调 pfnSetErrorCb，经
 * pfnSetCommandListErrorCb 把错误交给运行时，与现有录制入口同一写法）。 */
static void
video_enc_frame_reject(struct d3d12_video_list *list, const char *entry,
                       const char *field, const char *value, const char *why)
{
   d3d12_video_list_fail(list, E_INVALIDARG,
                         "%s: %s=%s is not the default, %s, return "
                         "E_INVALIDARG (0x80070057)",
                         entry, field, value, why);
}

/* _HEVC2_0108_0 的十个新字段里第一个不是缺省值的字段与取值（全 0 是缺省：这几个
 * H.265 语法元素在不指定时就是 0）。全是 0 时返回 0、value 留空；否则返回 1 并写
 * 那一个字段的取值。只写一项：视频列表的原因缓冲是 256 字节，十项全写会把原因
 * 截掉。 */
static int
video_enc_hevc_extras_text(
   const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0 *p,
   char *value, size_t cap)
{
   int i;

   if (p->diff_cu_chroma_qp_offset_depth != 0) {
      snprintf(value, cap, "diff_cu_chroma_qp_offset_depth=%u",
               (unsigned)p->diff_cu_chroma_qp_offset_depth);
      return 1;
   }
   if (p->log2_sao_offset_scale_luma != 0) {
      snprintf(value, cap, "log2_sao_offset_scale_luma=%u",
               (unsigned)p->log2_sao_offset_scale_luma);
      return 1;
   }
   if (p->log2_sao_offset_scale_chroma != 0) {
      snprintf(value, cap, "log2_sao_offset_scale_chroma=%u",
               (unsigned)p->log2_sao_offset_scale_chroma);
      return 1;
   }
   if (p->log2_max_transform_skip_block_size_minus2 != 0) {
      snprintf(value, cap, "log2_max_transform_skip_block_size_minus2=%u",
               (unsigned)p->log2_max_transform_skip_block_size_minus2);
      return 1;
   }
   if (p->chroma_qp_offset_list_len_minus1 != 0) {
      snprintf(value, cap, "chroma_qp_offset_list_len_minus1=%u",
               (unsigned)p->chroma_qp_offset_list_len_minus1);
      return 1;
   }
   for (i = 0; i < 6; i++) {
      if (p->cb_qp_offset_list[i] != 0) {
         snprintf(value, cap, "cb_qp_offset_list[%d]=%d", i,
                  (int)p->cb_qp_offset_list[i]);
         return 1;
      }
      if (p->cr_qp_offset_list[i] != 0) {
         snprintf(value, cap, "cr_qp_offset_list[%d]=%d", i,
                  (int)p->cr_qp_offset_list[i]);
         return 1;
      }
   }
   if (p->num_ref_idx_l0_active_minus1 != 0u) {
      snprintf(value, cap, "num_ref_idx_l0_active_minus1=%u",
               p->num_ref_idx_l0_active_minus1);
      return 1;
   }
   if (p->num_ref_idx_l1_active_minus1 != 0u) {
      snprintf(value, cap, "num_ref_idx_l1_active_minus1=%u",
               p->num_ref_idx_l1_active_minus1);
      return 1;
   }
   value[0] = '\0';
   return 0;
}

/* 0103 图像控制描述的四项新字段是不是缺省值：运动矢量与脏区域都没有给出映射
 * 来源（MapSource 为 CPU_BUFFER 而没有 CPU 缓冲，GPU 纹理与它同字节），纹理 QP
 * 图没有给出缓冲，帧分析没有给出降采样帧与参考。 */
static int
video_enc_picture_extras_default(
   const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_DESC_0103_0 *p)
{
   return p->MotionVectors.MapSource ==
             D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_CPU_BUFFER &&
          p->MotionVectors.pCPUBuffer == NULL &&
          p->DirtyRects.MapSource ==
             D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_CPU_BUFFER &&
          p->DirtyRects.pCPUBuffer == NULL &&
          p->QuantizationTextureMap.hDrvOpaqueLayoutBuffer.pDrvPrivate == NULL &&
          p->FrameAnalysis.hDrvDownscaledFrame.pDrvPrivate == NULL &&
          p->FrameAnalysis.Subresource == 0u &&
          p->FrameAnalysis.DownscaledReferences.NumTexture2Ds == 0u &&
          p->FrameAnalysis.DownscaledReferences.hDrvTexture2Ds == NULL &&
          p->FrameAnalysis.DownscaledReferences.pSubresources == NULL;
}

/* 把 0103 版的输入参数换成 0082_0 版。新字段不是缺省值时写原因、返回 0（调用方
 * 不再转调）；成功返回 1，conv->in 与 conv->hevc 已填好。 */
static int
video_enc_frame_input_0103(
   struct d3d12_video_list *list, const char *entry,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0 *in,
   struct video_enc_frame_args *conv)
{
   const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_DESC_0103_0 *pic =
      &in->PictureControlDesc;
   char value[96];
   UINT data_size = pic->PictureControlCodecData.DataSize;

   /* 可选元数据：本驱动只产不透明元数据，QPMap、SATD、码率分配与 PSNR 都不产。 */
   if (in->OptionalMetadata !=
       D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE) {
      snprintf(value, sizeof value, "0x%x", (unsigned)in->OptionalMetadata);
      video_enc_frame_reject(list, entry, "OptionalMetadata", value,
                             "the optional metadata is not supported by this "
                             "driver");
      return 0;
   }
   if (!video_enc_picture_extras_default(pic)) {
      if (pic->MotionVectors.MapSource !=
             D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_CPU_BUFFER ||
          pic->MotionVectors.pCPUBuffer != NULL) {
         snprintf(value, sizeof value, "MapSource=%u pointer=%p",
                  (unsigned)pic->MotionVectors.MapSource,
                  (void *)pic->MotionVectors.pCPUBuffer);
         video_enc_frame_reject(list, entry,
                                "PictureControlDesc.MotionVectors", value,
                                "motion vector input maps are not supported by "
                                "this driver");
         return 0;
      }
      if (pic->DirtyRects.MapSource !=
             D3D12DDI_VIDEO_ENCODER_INPUT_MAP_SOURCE_0103_CPU_BUFFER ||
          pic->DirtyRects.pCPUBuffer != NULL) {
         snprintf(value, sizeof value, "MapSource=%u pointer=%p",
                  (unsigned)pic->DirtyRects.MapSource,
                  (void *)pic->DirtyRects.pCPUBuffer);
         video_enc_frame_reject(list, entry,
                                "PictureControlDesc.DirtyRects", value,
                                "dirty region maps are not supported by this "
                                "driver");
         return 0;
      }
      if (pic->QuantizationTextureMap.hDrvOpaqueLayoutBuffer.pDrvPrivate !=
          NULL) {
         snprintf(value, sizeof value, "hDrvOpaqueLayoutBuffer=%p",
                  pic->QuantizationTextureMap.hDrvOpaqueLayoutBuffer.pDrvPrivate);
         video_enc_frame_reject(list, entry,
                                "PictureControlDesc.QuantizationTextureMap",
                                value,
                                "quantization texture maps are not supported "
                                "by this driver");
         return 0;
      }
      snprintf(value, sizeof value,
               "hDrvDownscaledFrame=%p Subresource=%u NumTexture2Ds=%u",
               pic->FrameAnalysis.hDrvDownscaledFrame.pDrvPrivate,
               (unsigned)pic->FrameAnalysis.Subresource,
               (unsigned)pic->FrameAnalysis.DownscaledReferences.NumTexture2Ds);
      video_enc_frame_reject(list, entry,
                             "PictureControlDesc.FrameAnalysis", value,
                             "the frame analysis downscale is not supported by "
                             "this driver");
      return 0;
   }

   /* 编解码数据：H.264 两版指向同一结构，指针与大小原样交给现有入口；HEVC 的
    * 指针换成 0108 版，前缀复制成 0082_0 版并把外层 DataSize 换成它的大小（现有
    * 入口按它核编码标准）。 */
   if (data_size ==
       sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_0082_0)) {
      memset(conv, 0, sizeof(*conv));
      memcpy(&conv->in.PictureControlDesc.PictureControlCodecData,
             &pic->PictureControlCodecData,
             sizeof(pic->PictureControlCodecData));
   } else if (data_size ==
              sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0)) {
      const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC2_0108_0 *hevc =
         pic->PictureControlCodecData.pHEVCPicData;

      if (hevc == NULL) {
         video_enc_frame_reject(list, entry,
                                "PictureControlCodecData.pHEVCPicData", "NULL",
                                "the HEVC picture control data pointer is NULL");
         return 0;
      }
      if (video_enc_hevc_extras_text(hevc, value, sizeof value)) {
         video_enc_frame_reject(list, entry,
                                "PictureControlCodecData.pHEVCPicData", value,
                                "the HEVC 0108 picture control fields are not "
                                "supported by this driver");
         return 0;
      }
      memset(conv, 0, sizeof(*conv));
      memcpy(&conv->hevc, hevc, sizeof(conv->hevc));
      conv->in.PictureControlDesc.PictureControlCodecData.DataSize =
         (UINT)sizeof(conv->hevc);
      conv->in.PictureControlDesc.PictureControlCodecData.pHEVCPicData =
         &conv->hevc;
   } else {
      snprintf(value, sizeof value, "%u", (unsigned)data_size);
      video_enc_frame_reject(list, entry,
                             "PictureControlCodecData.DataSize", value,
                             "the codec data is neither the H.264 nor the HEVC "
                             "0108 structure");
      return 0;
   }

   /* 三个字段与图像控制描述的前四项逐字段复制：图像控制描述换了内嵌类型并追加
    * 四项，后面的字段换了偏移，不能按前缀整份复制。 */
   conv->in.SequenceControlDesc = in->SequenceControlDesc;
   conv->in.PictureControlDesc.IntraRefreshFrameIndex =
      pic->IntraRefreshFrameIndex;
   conv->in.PictureControlDesc.Flags = pic->Flags;
   conv->in.PictureControlDesc.ReferenceFrames = pic->ReferenceFrames;
   conv->in.hDrvInputTexture2D = in->hDrvInputTexture2D;
   conv->in.InputFrameSubresource = in->InputFrameSubresource;
   conv->in.CurrentFrameBitstreamMetadataSize =
      in->CurrentFrameBitstreamMetadataSize;
   /* OptionalMetadata 不复制：调用方已确认它是 NONE。 */
   return 1;
}

/* 把 0103 版的输出参数换成 0080_2 版。压缩码流的子区域通知与帧分析的重建帧不
 * 是缺省值时写原因、返回 0；成功返回 1，conv->out 已填好。 */
static int
video_enc_frame_output_0103(
   struct d3d12_video_list *list, const char *entry,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0 *in,
   struct video_enc_frame_args *conv)
{
   char value[96];

   if (in->CompressedBitstream.NotificationMode !=
       D3D12DDI_VIDEO_ENCODER_COMPRESSED_BITSTREAM_NOTIFICATION_MODE_0102_FULL_FRAME) {
      snprintf(value, sizeof value, "%u",
               (unsigned)in->CompressedBitstream.NotificationMode);
      video_enc_frame_reject(list, entry,
                             "CompressedBitstream.NotificationMode", value,
                             "the subregion compressed bitstream notification "
                             "is not supported by this driver");
      return 0;
   }
   if (in->FrameAnalysisReconstructedPicture.hDrvTexture2D.pDrvPrivate != NULL ||
       in->FrameAnalysisReconstructedPicture.InputFrameSubresource != 0u) {
      snprintf(value, sizeof value, "hDrvTexture2D=%p InputFrameSubresource=%u",
               in->FrameAnalysisReconstructedPicture.hDrvTexture2D.pDrvPrivate,
               (unsigned)in->FrameAnalysisReconstructedPicture
                  .InputFrameSubresource);
      video_enc_frame_reject(list, entry,
                             "FrameAnalysisReconstructedPicture", value,
                             "the frame analysis downscale is not supported by "
                             "this driver");
      return 0;
   }
   conv->out.CompressedBitstream =
      in->CompressedBitstream.FrameOutputBuffer;
   conv->out.ReconstructedPicture = in->ReconstructedPicture;
   conv->out.HWLayoutEncoderMetadataDrvBuffer =
      in->HWLayoutEncoderMetadataDrvBuffer;
   return 1;
}

void APIENTRY
d3d12_ddi_0103_pfnEncodeFrame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOENCODER_0080 hDrvEncoder,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hDrvVideoEncoderHeap,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0
      *pInputStreamArguments,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0
      *pOutputStreamArguments)
{
   const char *entry = "pfnEncodeFrame";
   struct d3d12_video_list *list = NULL;
   struct video_enc_frame_args conv;

   /* 先取列表对象：录制态时拿到指针，拒绝时把列表置为出错态（与现有录制入口
    * 同一先导；列表未建出或不在录制态时它已写出同一行，本条不再往下）。 */
   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   memset(&conv, 0, sizeof(conv));
   if (pInputStreamArguments != NULL &&
       !video_enc_frame_input_0103(list, entry, pInputStreamArguments, &conv))
      return;
   if (pOutputStreamArguments != NULL &&
       !video_enc_frame_output_0103(list, entry, pOutputStreamArguments, &conv))
      return;
   /* 空参数交给现有入口判断（两侧的答复与原因行相同）。 */
   d3d12_video_enc_record_frame(
      hCommandList, hDrvEncoder, hDrvVideoEncoderHeap,
      pInputStreamArguments != NULL ? &conv.in : NULL,
      pOutputStreamArguments != NULL ? &conv.out : NULL);
}

void APIENTRY
d3d12_ddi_0103_pfnResolveEncoderOutputMetadata(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0102_0
      *pInputArguments,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0102_0
      *pOutputArguments)
{
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 in;
   D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 out;
   const char *entry = "pfnResolveEncoderOutputMetadata";
   struct d3d12_video_list *list = NULL;
   char value[32];

   /* 先取列表对象，理由与 pfnEncodeFrame 相同。 */
   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   if (pInputArguments == NULL) {
      /* 空参数交给现有入口判断（两侧的答复与原因行相同）。 */
      d3d12_video_enc_record_resolve_metadata(hCommandList, NULL, NULL);
      return;
   }
   /* 可选元数据关时才转调：QPMap、SATD、码率分配与 PSNR 本驱动都不产。 */
   if (pInputArguments->OptionalMetadata !=
       D3D12DDI_VIDEO_ENCODER_OPTIONAL_METADATA_ENABLE_FLAG_0102_0_NONE) {
      snprintf(value, sizeof value, "0x%x",
               (unsigned)pInputArguments->OptionalMetadata);
      video_enc_frame_reject(list, entry, "OptionalMetadata", value,
                             "the optional metadata is not supported by this "
                             "driver");
      return;
   }
   memset(&in, 0, sizeof(in));
   in.EncoderCodec = pInputArguments->EncoderCodec;
   in.EncoderProfile = pInputArguments->EncoderProfile;
   in.EncoderInputFormat = pInputArguments->EncoderInputFormat;
   in.EncodedPictureEffectiveResolution =
      pInputArguments->EncodedPictureEffectiveResolution;
   in.HWLayoutEncoderMetadataDrvBuffer =
      pInputArguments->HWLayoutEncoderMetadataDrvBuffer;
   /* 0102 版另有的 CodecConfiguration 只用于解释可选元数据；选项关时旧入口不读
    * 它，不复制。 */
   if (pOutputArguments == NULL) {
      d3d12_video_enc_record_resolve_metadata(hCommandList, &in, NULL);
      return;
   }
   memset(&out, 0, sizeof(out));
   out.ResolvedLayoutEncoderMetadataDrvBuffer =
      pOutputArguments->ResolvedLayoutEncoderMetadataDrvBuffer;
   /* 解析后的 QPMap、SATD、码率分配与两段 PSNR 是 0102 版新加的出参；选项关时
    * 旧入口不写它们，调用方的缓冲保持原内容。 */
   d3d12_video_enc_record_resolve_metadata(hCommandList, &in, &out);
}

void APIENTRY
d3d12_ddi_0103_pfnResolveInputParamLayout(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_INPUT_ARGUMENTS_0103_0
      *pInputArguments,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_OUTPUT_ARGUMENTS_0103_0
      *pOutputArguments)
{
   const char *entry = "pfnResolveInputParamLayout";
   struct d3d12_video_list *list = NULL;

   (void)pInputArguments;
   (void)pOutputArguments;
   /* 先取列表对象，理由与 pfnEncodeFrame 相同：拒绝要把列表置为出错态
    * （E_NOTIMPL），运行时经 pfnSetCommandListErrorCb 得知。 */
   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   d3d12_video_list_fail(list, E_NOTIMPL,
                         "%s: input map resolve is not supported "
                         "(D3D12DDICAPS_TYPE_VIDEO 51 IsSupported=FALSE)",
                         entry);
}

/* ---- 装表 -------------------------------------------------------------------- */

/* 设备视频表 0110：三项名单由生成脚本从两份结构算出，项数必须覆盖整张表。 */
#define D3D12_VIDEO_DEVICE_0110_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_VIDEO_DEVICE_0110_SAME(D3D12_VIDEO_DEVICE_0110_COUNT)
      D3D12_DDI_VIDEO_DEVICE_0110_CHANGED(D3D12_VIDEO_DEVICE_0110_COUNT)
         D3D12_DDI_VIDEO_DEVICE_0110_NEW(D3D12_VIDEO_DEVICE_0110_COUNT) ==
      sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0110) / sizeof(void *),
   "the generated member lists must cover every item of the 0110 video device "
   "table");

void
d3d12_video_ddi_ver_fill_device_0110(
   D3D12DDI_DEVICE_FUNCS_VIDEO_0110 *target,
   const D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 *base)
{
#define D3D12_VIDEO_DEVICE_0110_COPY(name, index) target->name = base->name;
   D3D12_DDI_VIDEO_DEVICE_0110_SAME(D3D12_VIDEO_DEVICE_0110_COPY)
#undef D3D12_VIDEO_DEVICE_0110_COPY

#define D3D12_VIDEO_DEVICE_0110_SET(name, index) \
   target->name = d3d12_ddi_0110_##name;
   D3D12_DDI_VIDEO_DEVICE_0110_CHANGED(D3D12_VIDEO_DEVICE_0110_SET)
   D3D12_DDI_VIDEO_DEVICE_0110_NEW(D3D12_VIDEO_DEVICE_0110_SET)
#undef D3D12_VIDEO_DEVICE_0110_SET
}

#undef D3D12_VIDEO_DEVICE_0110_COUNT

/* 处理列表 0106：14 项同型、第 9 项换型。名单由生成脚本从两份结构算出，项数
 * 必须覆盖整张表。 */
#define D3D12_VIDEO_PROCESS_0106_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_VIDEO_PROCESS_LIST_0106_SAME(D3D12_VIDEO_PROCESS_0106_COUNT)
         D3D12_DDI_VIDEO_PROCESS_LIST_0106_CHANGED(
            D3D12_VIDEO_PROCESS_0106_COUNT)
            D3D12_DDI_VIDEO_PROCESS_LIST_0106_NEW(D3D12_VIDEO_PROCESS_0106_COUNT) ==
      sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106) / sizeof(void *),
   "the generated member lists must cover every item of the 0106 video process "
   "command list table");

void
d3d12_video_ddi_ver_fill_process_0106(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 *target,
   const D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 *base)
{
#define D3D12_VIDEO_PROCESS_0106_COPY(name, index) target->name = base->name;
   D3D12_DDI_VIDEO_PROCESS_LIST_0106_SAME(D3D12_VIDEO_PROCESS_0106_COPY)
#undef D3D12_VIDEO_PROCESS_0106_COPY

#define D3D12_VIDEO_PROCESS_0106_SET(name, index) \
   target->name = d3d12_ddi_0106_##name;
   D3D12_DDI_VIDEO_PROCESS_LIST_0106_CHANGED(D3D12_VIDEO_PROCESS_0106_SET)
   D3D12_DDI_VIDEO_PROCESS_LIST_0106_NEW(D3D12_VIDEO_PROCESS_0106_SET)
#undef D3D12_VIDEO_PROCESS_0106_SET
}

#undef D3D12_VIDEO_PROCESS_0106_COUNT

/* 编码列表 0103：16 项同型、第 15、16 项换型、第 18 项新增，项数必须覆盖整张
 * 表（19 项，比基表多一项）。 */
#define D3D12_VIDEO_ENCODE_0103_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_VIDEO_ENCODE_LIST_0103_SAME(D3D12_VIDEO_ENCODE_0103_COUNT)
         D3D12_DDI_VIDEO_ENCODE_LIST_0103_CHANGED(
            D3D12_VIDEO_ENCODE_0103_COUNT)
            D3D12_DDI_VIDEO_ENCODE_LIST_0103_NEW(D3D12_VIDEO_ENCODE_0103_COUNT) ==
      sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103) / sizeof(void *),
   "the generated member lists must cover every item of the 0103 video encode "
   "command list table");

void
d3d12_video_ddi_ver_fill_encode_0103(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 *target,
   const D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 *base)
{
#define D3D12_VIDEO_ENCODE_0103_COPY(name, index) target->name = base->name;
   D3D12_DDI_VIDEO_ENCODE_LIST_0103_SAME(D3D12_VIDEO_ENCODE_0103_COPY)
#undef D3D12_VIDEO_ENCODE_0103_COPY

#define D3D12_VIDEO_ENCODE_0103_SET(name, index) \
   target->name = d3d12_ddi_0103_##name;
   D3D12_DDI_VIDEO_ENCODE_LIST_0103_CHANGED(D3D12_VIDEO_ENCODE_0103_SET)
   D3D12_DDI_VIDEO_ENCODE_LIST_0103_NEW(D3D12_VIDEO_ENCODE_0103_SET)
#undef D3D12_VIDEO_ENCODE_0103_SET
}

#undef D3D12_VIDEO_ENCODE_0103_COUNT
