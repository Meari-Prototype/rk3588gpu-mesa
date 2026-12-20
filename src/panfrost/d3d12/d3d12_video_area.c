/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频区的按区填表（模块文档 rk3588gpu-win/docs/video/d3d12-video/ddi/，文档号
 * VID-D12V-DDI）。
 *
 * 本区负责五张视频表：设备视频表（0082_0 版，表类型 4）、解码、处理、编码三张
 * 命令列表表（0094 版，表类型 12、14、21）与视频队列表（0020 版，表类型 11、
 * 13、22，三种表类型共用一个结构与一份桩，容器里另记是哪一类）。运行时在视频
 * 扩展特性（VIDEO）报出后按各表类型各填一张：表先由 d3d12_ddi_stubs_video_*
 * 填满桩，本区再覆盖已实现的项；没被覆盖的项保持桩。
 *
 * 永久桩名单（D3D12_DDI_VIDEO_PERMANENT_STUBS，21 项）的含义仍是"能力报不
 * 支持"：设备视频表的 10 项（运动估计 6、扩展命令 4）保持桩，本区不装；三张
 * 命令列表表上的 11 项（各 2 项扩展命令、编码表另有运动估计与运动矢量解析、
 * 三张表各 1 项受保护会话）由本区装上"调到即置列表错误并写原因"的实现——
 * 能力仍然报"不支持"，但运行时调到时不落到通用桩，原因行写出成员名。受保护
 * 会话另接受空句柄（规范要求写非受保护资源之前以空句柄调用）。
 *
 * 三张命令列表表按表装：解码与编码两张装 d3d12_video_list_cmds.c 的公共项；
 * 处理列表背后是一个 PanVK 命令缓冲、对象是 3D 列表对象，Close、Reset、
 * DiscardResource、SetMarker、ResourceBarrier 与 Barrier 六项直接装 3D 列表表
 * 的同名实现（原型与视频表的成员类型逐项相同，见 WDK 头的两张表）；受保护会话
 * 与两个扩展命令装 d3d12_video_list_cmds.c 的置错实现，处理列表的 3D 对象在那
 * 里按魔数分派到 3D 列表自己的出错路径。解码列表的 DecodeFrame 由
 * d3d12_video_dec_record.c 装上；编码列表的 EncodeFrame 与
 * ResolveEncoderOutputMetadata 装 d3d12_video_enc.c 的录制，处理列表的
 * ProcessFrame 装 d3d12_video_vp.c；运动估计与扩展命令等录制项保持桩。
 *
 * 三张列表表的五个辅助命令项按表装：解码与编码两张装 d3d12_video_aux.c 的五个
 * 入口（写入、结束查询、汇集与设谓词都录进伴随段，只有开始查询仍只写原因）；
 * 处理列表的五项直接装 3D 列表表的同名实现——处理列表的命令都在它自己的 PanVK
 * 命令缓冲里，照 3D 列表调后端，不另写转发。
 *
 * 视频队列表按表装提交入口：解码与编码装执行器 d3d12_video_exec_execute（逐条
 * 执行记录），处理队列与 3D、计算、复制队列一样装 d3d12_queue_execute_command_lists
 * （处理列表的命令都在 Mali 上）。三种表都装栅栏的信号与等待；两个平铺映射项
 * 保持桩，运行时不应调到。
 *
 * 各表已实现的项在本文件逐个装上（装法照其它区：查自己的指针非空后写表项）；
 * 还没有实现的项保持桩，由桩回答调用。设备视频表已装的是能力分派（56 类）、
 * 解码器与解码器堆的 6 项（建参大小、建、拆）、视频处理器的 3 项（建参大小、建、
 * 拆）与编码器、编码器堆的建、拆与私有内存大小 6 项（d3d12_video_enc.h）；解码
 * 列表表已装公共项与 DecodeFrame；处理列表的 ProcessFrame 已装
 * （d3d12_video_vp.c）。运动估计与扩展命令等项保持桩。
 *
 * 文档：VID-D12V-DDI
 */

#include "d3d12_ddi_areas.h"

#include "d3d12_cmd_barrier.h"
#include "d3d12_cmd_copy.h"
#include "d3d12_cmd_ebar.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_query.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_fence.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_video_aux.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_enc.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_vp.h"

/* 解码与编码两张表的公共项与列表一级的永久桩（d3d12_video_list_cmds.c）。
 * 三张视频命令列表表的成员原型各不相同，声明照 WDK 头的成员类型逐项写；这三张
 * 表之外的代码不调这些入口，因此声明只放在本文件。 */
void APIENTRY
d3d12_video_list_cmd_close(D3D12DDI_HCOMMANDLIST hCommandList);
void APIENTRY
d3d12_video_list_cmd_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                           const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs);
void APIENTRY
d3d12_video_list_cmd_discard_resource(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDrvResource,
   const D3D12DDIARG_DISCARD_RESOURCE_0003 *pArgs);
void APIENTRY
d3d12_video_list_cmd_set_marker(D3D12DDI_HCOMMANDLIST hCommandList,
                                UINT64 marker);
void APIENTRY
d3d12_video_list_cmd_resource_barrier(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers);
void APIENTRY
d3d12_video_list_cmd_barrier(D3D12DDI_HCOMMANDLIST hCommandList,
                             UINT32 NumBarriers,
                             const D3D12DDIARG_BARRIER_0094 *pBarriers);
void APIENTRY
d3d12_video_list_cmd_set_protected_resource_session(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession);
HRESULT APIENTRY
d3d12_video_list_cmd_initialize_video_extension_command(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 hDrvVideoExtensionCommand,
   const void *pInitializationParameters,
   SIZE_T InitializationParametersSizeInBytes);
HRESULT APIENTRY
d3d12_video_list_cmd_execute_video_extension_command(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 hDrvVideoExtensionCommand,
   const void *pExecutionParameters,
   SIZE_T ExecutionParametersSizeInBytes);
void APIENTRY
d3d12_video_list_cmd_estimate_motion(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOMOTIONESTIMATOR_0053 hDrvMotionEstimator,
   const D3D12DDI_VIDEO_MOTION_ESTIMATOR_OUTPUT_0053 *pOutputArguments,
   const D3D12DDI_VIDEO_MOTION_ESTIMATOR_INPUT_0053 *pInputArguments);
void APIENTRY
d3d12_video_list_cmd_resolve_video_motion_vector_heap(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_OUTPUT_0060 *pOutputArguments,
   const D3D12DDI_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_INPUT_0053 *pInputArguments);

void
d3d12_ddi_area_video(const struct d3d12_ddi_tables *tables)
{
   /* 运行时一次只填一张表：五个指针全空说明本次没有填视频表，无事可做。 */
   if (!tables->video_device && !tables->video_decode_list &&
       !tables->video_process_list && !tables->video_encode_list &&
       !tables->video_queue)
      return;

   /* 设备视频表的 pfnGetCaps：56 类视频能力的分派，回答函数都在
    * d3d12_video_caps.c 的回答表里（FEATURE_AREA_SUPPORT 与其他各节）。运动估计
    * 与扩展命令 10 项保持桩（永久桩名单，能力报"不支持"）。解码器与解码器堆的
    * 6 项装 d3d12_video_dec.c 的实现：建参大小、建、拆。 */
   if (tables->video_device) {
      tables->video_device->pfnGetCaps = d3d12_video_caps_getcaps;
      tables->video_device->pfnCalcPrivateVideoDecoderSize =
         d3d12_video_dec_calc_private_decoder_size;
      tables->video_device->pfnCreateVideoDecoder =
         d3d12_video_dec_create_decoder;
      tables->video_device->pfnDestroyVideoDecoder =
         d3d12_video_dec_destroy_decoder;
      tables->video_device->pfnCalcPrivateVideoDecoderHeapSize =
         d3d12_video_dec_calc_private_heap_size;
      tables->video_device->pfnCreateVideoDecoderHeap =
         d3d12_video_dec_create_heap;
      tables->video_device->pfnDestroyVideoDecoderHeap =
         d3d12_video_dec_destroy_heap;
   }

   /* 处理器的三个设备视频表项：建参大小、建、拆。处理器只存描述，不建 GPU
    * 对象；建参核对与 PROCESS_SUPPORT 的回答同一来源（格式对判定在
    * d3d12_video_caps.c，次序与原因短词在 d3d12_video_vp_rules.h）。 */
   if (tables->video_device) {
      tables->video_device->pfnCalcPrivateVideoProcessorSize =
         d3d12_video_vp_calc_private_size;
      tables->video_device->pfnCreateVideoProcessor = d3d12_video_vp_create;
      tables->video_device->pfnDestroyVideoProcessor = d3d12_video_vp_destroy;
   }

   /* ---- 编码 ---- */
   /* 设备视频表的编码六项：编码器与编码器堆的建、拆与私有内存大小。配置按编码库
    * 的同一判定核对，堆里的两块内部块按最大分辨率建（d3d12_video_enc.c）。 */
   if (tables->video_device) {
      tables->video_device->pfnCalcPrivateVideoEncoderSize =
         d3d12_video_enc_calc_private_size;
      tables->video_device->pfnCreateVideoEncoder = d3d12_video_enc_create;
      tables->video_device->pfnDestroyVideoEncoder = d3d12_video_enc_destroy;
      tables->video_device->pfnCalcPrivateVideoEncoderHeapSize =
         d3d12_video_enc_heap_calc_private_size;
      tables->video_device->pfnCreateVideoEncoderHeap =
         d3d12_video_enc_heap_create;
      tables->video_device->pfnDestroyVideoEncoderHeap =
         d3d12_video_enc_heap_destroy;
   }

   /* 解码列表表：公共项装 d3d12_video_list_cmds.c 的实现，两个扩展命令是永久
    * 桩的置错实现；DecodeFrame 装 d3d12_video_dec_record.c 的录制入口。执行器表
    * 里 DECODE_FRAME 那一行与录制入口成对换成解码一帧的实现：录制只把参数副本记
    * 进记录，执行由延后段做。 */
   if (tables->video_decode_list) {
      tables->video_decode_list->pfnCloseCommandList =
         d3d12_video_list_cmd_close;
      tables->video_decode_list->pfnResetCommandList =
         d3d12_video_list_cmd_reset;
      tables->video_decode_list->pfnDiscardResource =
         d3d12_video_list_cmd_discard_resource;
      tables->video_decode_list->pfnSetMarker = d3d12_video_list_cmd_set_marker;
      tables->video_decode_list->pfnResourceBarrier =
         d3d12_video_list_cmd_resource_barrier;
      tables->video_decode_list->pfnDecodeFrame =
         d3d12_video_dec_decode_frame;
      d3d12_video_exec_table[D3D12_VIDEO_CMD_DECODE_FRAME].execute =
         d3d12_video_dec_exec_execute;
      /* 辅助命令的五项：写入、时间戳、结束查询、汇集与设谓词都录进伴随段，
       * 只有开始查询仍只写原因。 */
      tables->video_decode_list->pfnSetPredication =
         d3d12_video_aux_set_predication;
      tables->video_decode_list->pfnBeginQuery = d3d12_video_aux_begin_query;
      tables->video_decode_list->pfnEndQuery = d3d12_video_aux_end_query;
      tables->video_decode_list->pfnResolveQueryData =
         d3d12_video_aux_resolve_query_data;
      tables->video_decode_list->pfnWriteBufferImmediate =
         d3d12_video_aux_write_buffer_immediate;
      tables->video_decode_list->pfnSetProtectedResourceSession =
         d3d12_video_list_cmd_set_protected_resource_session;
      tables->video_decode_list->pfnInitializeVideoExtensionCommand =
         d3d12_video_list_cmd_initialize_video_extension_command;
      tables->video_decode_list->pfnExecuteVideoExtensionCommand =
         d3d12_video_list_cmd_execute_video_extension_command;
      tables->video_decode_list->pfnBarrier = d3d12_video_list_cmd_barrier;
   }

   /* 处理列表表：背后是 3D 列表对象（PanVK 命令缓冲），六项公共命令直接装 3D
    * 列表表的同名实现，不另包一层。ProcessFrame 装视频处理的录制入口。 */
   if (tables->video_process_list) {
      tables->video_process_list->pfnCloseCommandList = d3d12_cmd_list_close;
      tables->video_process_list->pfnResetCommandList = d3d12_cmd_list_reset;
      tables->video_process_list->pfnDiscardResource =
         d3d12_cmd_list_discard_resource;
      tables->video_process_list->pfnSetMarker = d3d12_cmd_list_set_marker;
      tables->video_process_list->pfnResourceBarrier =
         d3d12_cmd_list_resource_barrier;
      tables->video_process_list->pfnProcessFrame =
         d3d12_video_vp_process_frame;
      /* 辅助命令的五项：处理列表的命令都在它自己的 PanVK 命令缓冲里，直接装
       * 3D 列表表的同名实现（谓词也装 3D 的那一项）。 */
      tables->video_process_list->pfnSetPredication =
         d3d12_cmd_list_set_predication;
      tables->video_process_list->pfnBeginQuery = d3d12_cmd_list_begin_query;
      tables->video_process_list->pfnEndQuery = d3d12_cmd_list_end_query;
      tables->video_process_list->pfnResolveQueryData =
         d3d12_cmd_list_resolve_query_data;
      tables->video_process_list->pfnWriteBufferImmediate =
         d3d12_cmd_list_write_buffer_immediate;
      tables->video_process_list->pfnSetProtectedResourceSession =
         d3d12_video_list_cmd_set_protected_resource_session;
      tables->video_process_list->pfnInitializeVideoExtensionCommand =
         d3d12_video_list_cmd_initialize_video_extension_command;
      tables->video_process_list->pfnExecuteVideoExtensionCommand =
         d3d12_video_list_cmd_execute_video_extension_command;
      tables->video_process_list->pfnBarrier = d3d12_cmd_list_barrier;
   }

   /* 编码列表表：与解码表同一份公共项，另加运动估计与运动矢量解析两项永久桩的
    * 置错实现；一帧编码与编码元数据的解析装 d3d12_video_enc.c 的实现。 */
   if (tables->video_encode_list) {
      tables->video_encode_list->pfnCloseCommandList =
         d3d12_video_list_cmd_close;
      tables->video_encode_list->pfnResetCommandList =
         d3d12_video_list_cmd_reset;
      tables->video_encode_list->pfnDiscardResource =
         d3d12_video_list_cmd_discard_resource;
      tables->video_encode_list->pfnSetMarker = d3d12_video_list_cmd_set_marker;
      tables->video_encode_list->pfnResourceBarrier =
         d3d12_video_list_cmd_resource_barrier;
      tables->video_encode_list->pfnEstimateMotion =
         d3d12_video_list_cmd_estimate_motion;
      tables->video_encode_list->pfnSetProtectedResourceSession =
         d3d12_video_list_cmd_set_protected_resource_session;
      tables->video_encode_list->pfnResolveVideoMotionVectorHeap =
         d3d12_video_list_cmd_resolve_video_motion_vector_heap;
      tables->video_encode_list->pfnInitializeVideoExtensionCommand =
         d3d12_video_list_cmd_initialize_video_extension_command;
      tables->video_encode_list->pfnExecuteVideoExtensionCommand =
         d3d12_video_list_cmd_execute_video_extension_command;
      tables->video_encode_list->pfnEncodeFrame = d3d12_video_enc_record_frame;
      tables->video_encode_list->pfnResolveEncoderOutputMetadata =
         d3d12_video_enc_record_resolve_metadata;
      /* 辅助命令的五项：与解码表同一组实现。 */
      tables->video_encode_list->pfnSetPredication =
         d3d12_video_aux_set_predication;
      tables->video_encode_list->pfnBeginQuery = d3d12_video_aux_begin_query;
      tables->video_encode_list->pfnEndQuery = d3d12_video_aux_end_query;
      tables->video_encode_list->pfnResolveQueryData =
         d3d12_video_aux_resolve_query_data;
      tables->video_encode_list->pfnWriteBufferImmediate =
         d3d12_video_aux_write_buffer_immediate;
      tables->video_encode_list->pfnBarrier = d3d12_video_list_cmd_barrier;
   }

   /* 视频队列表：提交入口按表类型分派——解码与编码逐条执行记录，处理队列交给
    * 3D 的提交入口（处理列表的命令都在 Mali 上）。三种表都装栅栏的信号与等待；
    * 两个平铺映射项保持桩。运行时一次只填一张表，video_queue_type 由填表入口按
    * 表类型记下，这里是 NONE 时表不该出现，写一行原因后只装栅栏两项。 */
   if (tables->video_queue) {
      switch (tables->video_queue_type) {
      case D3D12_DDI_VIDEO_QUEUE_DECODE:
      case D3D12_DDI_VIDEO_QUEUE_ENCODE:
         tables->video_queue->pfnExecuteCommandLists =
            d3d12_video_exec_execute;
         break;
      case D3D12_DDI_VIDEO_QUEUE_PROCESS:
         tables->video_queue->pfnExecuteCommandLists =
            d3d12_queue_execute_command_lists;
         break;
      case D3D12_DDI_VIDEO_QUEUE_NONE:
      default:
         D3D12_LOG_ONCE("video queue table without a type",
                        "pfnFillDDITable: the video queue table %p is filled "
                        "without a video queue type (%d), the submit entry stays "
                        "a stub, the fence entries are filled",
                        (void *)tables->video_queue,
                        (int)tables->video_queue_type);
         break;
      }
      tables->video_queue->pfnSignalFence = d3d12_fence_signal;
      tables->video_queue->pfnWaitForFence = d3d12_fence_wait;
   }
}
