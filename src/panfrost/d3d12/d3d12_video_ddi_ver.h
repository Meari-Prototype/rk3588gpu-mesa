/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频各表按启用的 VIDEO 特性版本换版的对外接口（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/ddi/）。
 *
 * 视频扩展特性（VIDEO，特性 2）报 [44, 30]。启用 30 时五张视频表与起点相同；
 * 启用 44 时三张表的结构变了，填表入口按适配器记下的版本把按基表（设备视频
 * 0082_0、处理列表 0094、编码列表 0094）填好的表写进新版结构：
 *   - 设备视频表 0110：26 项，第 7、8 项是两个处理器的建参大小与建入口（收
 *     D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106），第 23、24 项是两个编码器堆的
 *     建参大小与建入口（收 D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0）；
 *     其余 22 项与基表同型。
 *   - 视频处理命令列表表 0106：15 项，第 9 项 pfnProcessFrame 收
 *     D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106；其余 14 项同型。
 *   - 视频编码命令列表表 0103：19 项，第 15、16 项是两个编码入口（收
 *     _0102_0 与 _0103_0 的参数），第 18 项 pfnResolveInputParamLayout 是新增
 *     项；前 18 项里其余同型。
 * 解码命令列表表与视频队列表两版相同，不转换。
 *
 * 三类名单（同型、换型、新增）由 gen_ddi_members.py 从 WDK 头的两份结构算出
 * （d3d12_ddi_members.h），同型项逐项赋值，换型项与新增项装这里的入口。设备
 * 视频表的四个换型入口：两个建处理器入口把 _0106 版参数原样交给
 * d3d12_video_vp.c 的 _0106 入口（每路的 ConfigurationLUT 由它存下并核对，不合回
 * E_INVALIDARG 并写原因）；两个编码器堆入口只做参数换算，新字段
 * Pow2DownscaleFactor 不是缺省值时写原因拒绝（建立返回 E_INVALIDARG，私有大小回
 * 旧参数的大小）。
 *
 * 处理列表 0106 的 pfnProcessFrame 原样转调视频处理的 _0106 录制入口（查找表
 * 一帧在那里核对、暂存与录制）；编码列表 0103 的 pfnEncodeFrame 与
 * pfnResolveEncoderOutputMetadata 把新字段为缺省值的参数换成 0043、0082_0 版交给
 * 现有录制入口，不是缺省值时写原因拒绝；这些命令列表入口不调 pfnSetErrorCb，按
 * 所在入口的现行规则把列表置为出错态（这一帧或这条命令不录）。0103 新增的
 * pfnResolveInputParamLayout 一律写原因拒绝（能力类 51 回答 IsSupported=FALSE）。
 *
 * 文档：VID-D12V-DDI
 */

#ifndef D3D12_VIDEO_DDI_VER_H
#define D3D12_VIDEO_DDI_VER_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 设备视频表 0110 的四个换型入口：建视频处理器（建参大小与建）、建编码器堆
 * （建参大小与建）。原型照 D3D12DDI_DEVICE_FUNCS_VIDEO_0110 的成员类型。 */
SIZE_T APIENTRY
d3d12_ddi_0110_pfnCalcPrivateVideoProcessorSize(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs);

HRESULT APIENTRY
d3d12_ddi_0110_pfnCreateVideoProcessor(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor);

SIZE_T APIENTRY
d3d12_ddi_0110_pfnCalcPrivateVideoEncoderHeapSize(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 *pArgs);

HRESULT APIENTRY
d3d12_ddi_0110_pfnCreateVideoEncoderHeap(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0110_0 *pArgs,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hDrvVideoEncoderHeap);

/* 处理列表 0106 的第 9 项 pfnProcessFrame：参数原样交给
 * d3d12_video_vp_record.c 的 _0106 录制入口（每路查找表的配置在核心核对）。 */
void APIENTRY
d3d12_ddi_0106_pfnProcessFrame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032
      *pOutputParameters,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0106
      *pInputStreamParameters,
   UINT NumInputStreams);

/* 编码列表 0103 的第 16 项 pfnEncodeFrame：输入参数换成 0082_0 版、输出参数换成
 * 0080_2 版，交给 d3d12_video_enc.c 的录制入口。 */
void APIENTRY
d3d12_ddi_0103_pfnEncodeFrame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOENCODER_0080 hDrvEncoder,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hDrvVideoEncoderHeap,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0103_0
      *pInputStreamArguments,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0102_0
      *pOutputStreamArguments);

/* 编码列表 0103 的第 15 项 pfnResolveEncoderOutputMetadata：输入输出参数换成
 * 0080_2、0082_0 版交给 d3d12_video_enc.c 的解析入口（可选元数据为 NONE 时才
 * 转调）。 */
void APIENTRY
d3d12_ddi_0103_pfnResolveEncoderOutputMetadata(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0102_0
      *pInputArguments,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0102_0
      *pOutputArguments);

/* 编码列表 0103 的第 18 项 pfnResolveInputParamLayout（新增项）：本驱动不解析
 * 输入图的布局（能力类 51 回答 IsSupported=FALSE），一律写原因拒绝。 */
void APIENTRY
d3d12_ddi_0103_pfnResolveInputParamLayout(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_INPUT_ARGUMENTS_0103_0
      *pInputArguments,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_INPUT_PARAM_LAYOUT_OUTPUT_ARGUMENTS_0103_0
      *pOutputArguments);

/* 把按基表填好的表写进启用 44 时运行时给的新版结构。base 是本次在局部变量上
 * 填桩、调用视频区之后的表；target 已由填表入口清零，函数写满整张表（同型项
 * 逐项赋值、换型项与新增项装本文件的入口）。 */
void
d3d12_video_ddi_ver_fill_device_0110(
   D3D12DDI_DEVICE_FUNCS_VIDEO_0110 *target,
   const D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 *base);

void
d3d12_video_ddi_ver_fill_process_0106(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106 *target,
   const D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 *base);

void
d3d12_video_ddi_ver_fill_encode_0103(
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103 *target,
   const D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 *base);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_DDI_VER_H */
