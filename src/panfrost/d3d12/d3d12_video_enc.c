/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 编码器与编码器堆的实现（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 编码器对象只记建时核过的配置（编码标准、profile、编解码配置），不分配内存、
 * 不建内核对象；录制按它对每帧换算参数集。编码器堆对象记分辨率清单的副本、按
 * 最大一项算出的输入副本面、重建帧与 ROI 配置块的布局，以及四块驱动内部块。内部
 * 块由同一块驱动内部堆交出三个视图（d3d12_heap.h）：
 *   - 分配与 CPU 映射：d3d12_heap_create_embedded（L0、写合并、只放缓冲，映射
 *     一次并清零，映射保持到拆堆）。暂存的那一半要读编码核写进去的片，CPU 从
 *     这个映射读。
 *   - 32 位视频地址：d3d12_heap_video_va32。视频单元只认 4 GiB 以下的地址，写
 *     表里的输入、暂存、重建帧与 ROI 配置块地址都取这一份。
 *   - 整块 VkBuffer：d3d12_heap_whole_buffer。伴随段的缓冲拷贝（后端表的
 *     cmd_copy_buffer）收的就是这种句柄；它随堆销毁，不单独拆。
 * 内部堆对象就地放在编码器堆对象私有内存的后半段，按 16 字节对齐（与描述符堆
 * 持有内嵌堆的写法相同），因此 pfnCalcPrivateVideoEncoderHeapSize 按编码标准把
 * 存储算足：H.264 四份块（副本面、POC 类型 2 暂存、元数据暂存与 ROI 配置块），
 * HEVC 三份（没有 POC 类型 2 暂存）。
 *
 * 支持的判定只有一份：profile、level、tier、配置标志、CU 与 TU 的尺寸、两个变换
 * 层次深度、直接预测、去块与 GOP 的核对经换算层（d3d12_video_enc_map.c）的 venc_d3d12_h264_ps /
 * venc_d3d12_hevc_ps 与 venc_d3d12_*_level_idc（建堆没有编码配置，填一组库收的
 * 缺省值调用 ps，与建编码器同一做法）。能力的门槛取自 d3d12_video_rules.h 的
 * d3d12_video_classes_judge（按视频事实填判定输入，两个编码开关字段都填本标准的
 * 开关），判定表达式只有 rules 一处。建编码器时把 GOP 填一组库收的取值只为调用
 * 判定：建编码器的参数里没有 GOP，GOP 在每帧的序列控制里，录制时再核。
 *
 * 编码一帧的录制（pfnEncodeFrame）在本文件末尾：核对 DDI 入参、解析资源、按编码
 * 库换算，写一条记录进列表；执行（提交、取结果、写元数据）在 d3d12_video_enc_exec.c。
 *
 * 未释放计数：编码器与编码器堆不进设备的九类计数（与查询堆同一口径，销毁设备的
 * 未释放行格式不变）；建出与拆掉是否配对由单测按假后端的调用次数核对。
 *
 * 日志：建成行与销毁行经 d3d12_log_first（第一次写关键行，之后只在详细开关下
 * 写）；每个拒绝写对象、字段与取值，同一原因只写第一次；程序输出的字符串用
 * 英文，注释用中文。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_enc.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_list.h"
#include "d3d12_video_res.h"
#include "d3d12_video_rules.h"

/* C 外壳：编码开关的判定（公共层 VideoCaps.h 的同一结论，与能力答复同一份）。 */
#include "rockchip/vcore/vcore_c.h"
/* 编码公共层：码率的帧级状态机（与 PanVK 共用）。 */
#include "rockchip/vcore/vcore_encode.h"

/* ---- DDI 枚举与换算头常量的编译期断言 --------------------------------------- */

/* 编码标准、profile、level、tier、帧类型、CU 与 TU 的尺寸、直接预测与去块方式、
 * 码率模式、子区域方式、配置标志与运动估计精度：换算头的常量（d3d12_video_enc_map.h）与 WDK
 * 头的枚举逐项相等。能力答复的判定与建对象的核对都靠这两边同值，错一位就会把
 * 应用给的取值当成另一个配置。 */
_Static_assert(VENC_D3D12_H264_PROFILE_MAIN ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_MAIN &&
               VENC_D3D12_H264_PROFILE_HIGH ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH &&
               VENC_D3D12_H264_PROFILE_HIGH_10 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080_HIGH_10,
               "the H.264 profile values match the encoder library");
_Static_assert(VENC_D3D12_HEVC_PROFILE_MAIN ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN &&
               VENC_D3D12_HEVC_PROFILE_MAIN10 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080_MAIN10,
               "the HEVC profile values match the encoder library");
_Static_assert(VENC_D3D12_HEVC_TIER_MAIN ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_MAIN &&
               VENC_D3D12_HEVC_TIER_HIGH ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080_HIGH,
               "the HEVC tier values match the encoder library");
_Static_assert(VENC_D3D12_H264_LEVEL_1 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_1 &&
               VENC_D3D12_H264_LEVEL_1B ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_1b &&
               VENC_D3D12_H264_LEVEL_41 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_41 &&
               VENC_D3D12_H264_LEVEL_61 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_61 &&
               VENC_D3D12_H264_LEVEL_62 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080_62,
               "the H.264 level values match the encoder library");
_Static_assert(VENC_D3D12_HEVC_LEVEL_1 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_1 &&
               VENC_D3D12_HEVC_LEVEL_41 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_41 &&
               VENC_D3D12_HEVC_LEVEL_61 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_61 &&
               VENC_D3D12_HEVC_LEVEL_62 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080_62,
               "the HEVC level values match the encoder library");
_Static_assert(VENC_D3D12_FRAME_I ==
                     (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_I_FRAME &&
               VENC_D3D12_FRAME_P ==
                     (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_P_FRAME &&
               VENC_D3D12_FRAME_B ==
                     (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_B_FRAME &&
               VENC_D3D12_FRAME_IDR ==
                     (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080_IDR_FRAME,
               "the frame type values match the H.264 DDI");
_Static_assert((unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_I_FRAME ==
                  VENC_D3D12_FRAME_I &&
               (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_P_FRAME ==
                  VENC_D3D12_FRAME_P &&
               (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080_IDR_FRAME ==
                  VENC_D3D12_FRAME_IDR,
               "the frame type values match the HEVC DDI");
_Static_assert(VENC_D3D12_HEVC_CU_8X8 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_8x8 &&
               VENC_D3D12_HEVC_CU_64X64 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE_64x64,
               "the HEVC CU sizes match the DDI");
_Static_assert(VENC_D3D12_HEVC_TU_4X4 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_4x4 &&
               VENC_D3D12_HEVC_TU_32X32 ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0_32x32,
               "the HEVC TU sizes match the DDI");
_Static_assert(VENC_D3D12_H264_DIRECT_DISABLED ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080_DISABLED &&
               VENC_D3D12_H264_DIRECT_TEMPORAL ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080_TEMPORAL &&
               VENC_D3D12_H264_DIRECT_SPATIAL ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080_SPATIAL,
               "the H.264 direct modes match the DDI");
_Static_assert(VENC_D3D12_H264_DEBLOCK_ALL ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODE_0082_0_0_ALL_LUMA_CHROMA_SLICE_BLOCK_EDGES_ALWAYS_FILTERED &&
               VENC_D3D12_H264_DEBLOCK_DISABLE_ALL ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODE_0082_0_1_DISABLE_ALL_SLICE_BLOCK_EDGES &&
               VENC_D3D12_H264_DEBLOCK_SLICE_BOUNDARIES ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODE_0082_0_2_DISABLE_SLICE_BOUNDARIES_BLOCKS,
               "the H.264 deblock modes match the DDI");
_Static_assert(VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG_USE_CONSTRAINED_INTRAPREDICTION_0080 &&
               VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG_USE_ADAPTIVE_8x8_TRANSFORM_0080 &&
               VENC_D3D12_H264_FLAG_CABAC_ENCODING ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG_ENABLE_CABAC_ENCODING_0080,
               "the H.264 configuration flags match the DDI");
_Static_assert(VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_DISABLE_LOOP_FILTER_ACROSS_SLICES &&
               VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0_ENABLE_SAO_FILTER,
               "the HEVC configuration flags match the DDI");
_Static_assert(VENC_D3D12_RC_ABSOLUTE_QP_MAP ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_ABSOLUTE_QP_MAP &&
               VENC_D3D12_RC_CQP ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CQP &&
               VENC_D3D12_RC_CBR ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_CBR &&
               VENC_D3D12_RC_VBR ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_VBR &&
               VENC_D3D12_RC_QVBR ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080_QVBR,
               "the rate control modes match the DDI");
_Static_assert(VENC_D3D12_SUBREGION_FULL_FRAME ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080_FULL_FRAME,
               "the full frame subregion mode matches the DDI");
/* ROI 配置块的编码标准取值与 D3D12 的编码标准同值：布局入口按它选排布。 */
_Static_assert(D3D12_VIDEO_ENC_CODEC_H264 == VENC_ROI_CODEC_H264 &&
                  D3D12_VIDEO_ENC_CODEC_HEVC == VENC_ROI_CODEC_HEVC,
               "the codec values match the ROI layout header");
_Static_assert(VENC_D3D12_PIC_FLAG_USED_AS_REFERENCE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE,
               "the used-as-reference picture flag matches the DDI");
_Static_assert((unsigned)D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_MAXIMUM ==
                  D3D12_VIDEO_ENC_ME_PRECISION_MAXIMUM &&
               (unsigned)D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080_QUARTER_PIXEL ==
                  D3D12_VIDEO_ENC_ME_PRECISION_QUARTER_PIXEL,
               "the motion estimation precision values match the rules header");
_Static_assert(D3D12_VIDEO_ENC_FORMAT_NV12 == (unsigned)DXGI_FORMAT_NV12 &&
               D3D12_VIDEO_ENC_INTRA_REFRESH_NONE ==
                  (unsigned)D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080,
               "the NV12 format and intra refresh values match the DDI");
_Static_assert(D3D12_VIDEO_ENC_H264_MAX_MMCO == VENC_H264_MAX_MMCO &&
               D3D12_VIDEO_ENC_H264_MAX_L0_MODS == VENC_H264_MAX_L0_MODS,
               "the H.264 MMCO and L0 modification limits match venc_h264.h");
_Static_assert(
   sizeof(VENC_D3D12_H264_MMCO) ==
      sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0) &&
   offsetof(VENC_D3D12_H264_MMCO, MemoryManagementControlOperation) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0,
               memory_management_control_operation) &&
   offsetof(VENC_D3D12_H264_MMCO, DifferenceOfPicNumsMinus1) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0,
               difference_of_pic_nums_minus1) &&
   offsetof(VENC_D3D12_H264_MMCO, LongTermPicNum) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0,
               long_term_pic_num) &&
   offsetof(VENC_D3D12_H264_MMCO, LongTermFrameIdx) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0,
               long_term_frame_idx) &&
   offsetof(VENC_D3D12_H264_MMCO, MaxLongTermFrameIdxPlus1) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0,
               max_long_term_frame_idx_plus1),
   "VENC_D3D12_H264_MMCO matches WDK DDI layout");
_Static_assert(
   sizeof(VENC_D3D12_H264_MOD) ==
      sizeof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0) &&
   offsetof(VENC_D3D12_H264_MOD, ModificationOfPicNumsIdc) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0,
               modification_of_pic_nums_idc) &&
   offsetof(VENC_D3D12_H264_MOD, AbsDiffPicNumMinus1) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0,
               abs_diff_pic_num_minus1) &&
   offsetof(VENC_D3D12_H264_MOD, LongTermPicNum) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0,
               long_term_pic_num),
   "VENC_D3D12_H264_MOD matches WDK DDI layout");
_Static_assert(
   sizeof(VENC_D3D12_H264_DESC) ==
      sizeof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080) &&
   offsetof(VENC_D3D12_H264_DESC, ReconstructedPictureResourceIndex) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080,
               ReconstructedPictureResourceIndex) &&
   offsetof(VENC_D3D12_H264_DESC, IsLongTermReference) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080,
               IsLongTermReference) &&
   offsetof(VENC_D3D12_H264_DESC, LongTermPictureIdx) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080,
               LongTermPictureIdx) &&
   offsetof(VENC_D3D12_H264_DESC, PictureOrderCountNumber) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080,
               PictureOrderCountNumber) &&
   offsetof(VENC_D3D12_H264_DESC, FrameDecodingOrderNumber) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080,
               FrameDecodingOrderNumber) &&
   offsetof(VENC_D3D12_H264_DESC, TemporalLayerIndex) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080,
               TemporalLayerIndex),
   "VENC_D3D12_H264_DESC matches WDK DDI layout");

/* ---- 一帧元数据与 WDK 可读布局的偏移 ---------------------------------------- */

/* 前 96 字节必须与可读布局逐字节相同（解析入口只做一次 96 字节的拷贝），因此
 * 每个字段的偏移逐个核对；这一份断言要在包含 WDK 头的本文件里做，布局头本身不
 * 引 WDK 头。 */
_Static_assert(sizeof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0) == 72,
               "the readable output metadata is 72 bytes");
_Static_assert(sizeof(D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0) == 24,
               "one subregion metadata entry is 24 bytes");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, EncodeErrorFlags) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           EncodeErrorFlags),
               "EncodeErrorFlags at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, AverageQP) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           EncodeStats) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_METADATA_STATISTICS_0083_0,
                              AverageQP),
               "AverageQP at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, IntraCodingUnitsCount) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           EncodeStats) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_METADATA_STATISTICS_0083_0,
                              IntraCodingUnitsCount),
               "IntraCodingUnitsCount at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, InterCodingUnitsCount) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           EncodeStats) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_METADATA_STATISTICS_0083_0,
                              InterCodingUnitsCount),
               "InterCodingUnitsCount at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, SkipCodingUnitsCount) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           EncodeStats) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_METADATA_STATISTICS_0083_0,
                              SkipCodingUnitsCount),
               "SkipCodingUnitsCount at the readable layout offset");
_Static_assert(
   offsetof(struct d3d12_video_enc_metadata, AverageMotionEstimationXDirection) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0, EncodeStats) +
         offsetof(D3D12DDI_VIDEO_ENCODER_METADATA_STATISTICS_0083_0,
                  AverageMotionEstimationXDirection),
   "AverageMotionEstimationXDirection at the readable layout offset");
_Static_assert(
   offsetof(struct d3d12_video_enc_metadata, AverageMotionEstimationYDirection) ==
      offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0, EncodeStats) +
         offsetof(D3D12DDI_VIDEO_ENCODER_METADATA_STATISTICS_0083_0,
                  AverageMotionEstimationYDirection),
   "AverageMotionEstimationYDirection at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata,
                        EncodedBitstreamWrittenBytesCount) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           EncodedBitstreamWrittenBytesCount),
               "EncodedBitstreamWrittenBytesCount at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, WrittenSubregionsCount) ==
                  offsetof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0,
                           WrittenSubregionsCount),
               "WrittenSubregionsCount at the readable layout offset");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, SubregionSize) ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0,
                              bSize),
               "the subregion size follows the output metadata");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, SubregionStartOffset) ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0,
                              bStartOffset),
               "the subregion start offset follows the output metadata");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, SubregionHeaderSize) ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0) +
                     offsetof(D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0,
                              bHeaderSize),
               "the subregion header size follows the output metadata");
_Static_assert(offsetof(struct d3d12_video_enc_metadata, Verdict) ==
                  sizeof(D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0) +
                     sizeof(D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0),
               "the diagnostics follow the readable layout");
_Static_assert(sizeof(struct d3d12_video_enc_metadata) % 8u == 0,
               "the opaque metadata is a multiple of 8 bytes");

/* ---- 对象 ------------------------------------------------------------------ */

/* 两个对象的魔数，取 "ENC1" 与 "ENCH" 的 ASCII 值。建出时置上，拆掉时清掉。 */
#define D3D12_VIDEO_ENC_MAGIC 0x454E4331u
#define D3D12_VIDEO_ENC_HEAP_MAGIC 0x454E4348u

/* 编码器对象：建时核过的配置原样存下，录制时按每帧的序列控制与图像控制改写。
 * rc 是码率控制的模型（vcore_encode.h 的 struct vcore_enc_rc，CBR、VBR 用；CQP 不动
 * 它；本帧的进度在工作线程的栈上，一帧执行完即作废），rc_cfg 是它按哪一份配置
 * 初始化（第一帧、记录带 RATE_CONTROL_CHANGE、或本帧的配置与它不同时按新配置
 * 重新初始化）。录制线程只读配置，工作线程读写码率模型，因此两者都在 lock
 * 里。hevc_dpb 是 HEVC 解码图像缓冲里还能被参考的图，工作线程按执行次序在 lock
 * 里读写（规则见 venc_h265.h 的 VENC_H265_DPB）。h264_ltr 是 H.264 的长期
 * 参考状态：一次会话（建编码器到拆编码器）一份，建时清空，录制时按录制次序在 lock
 * 里核对并推进（换分辨率重建编码器即一次新会话，见 venc_h264.h 的
 * VENC_H264_LTR）。 */
struct d3d12_video_enc {
   uint32_t magic;
   struct d3d12_device *dev;
   unsigned codec;
   unsigned profile;
   int h264_ltr_on;
   DXGI_FORMAT input_format;
   VENC_D3D12_H264_CONFIG h264;
   VENC_D3D12_HEVC_CONFIG hevc;
   SRWLOCK lock;
   struct vcore_enc_rc rc;
   VENC_RC_CFG rc_cfg;
   VENC_D3D12_HEVC_DPB hevc_dpb;
   VENC_D3D12_H264_LTR h264_ltr;
};

/* 编码器堆对象。resolutions 是清单的副本（HeapAlloc，拆堆时释放）；input、poc2、
 * meta 与 roi 是四块内部块，后三者的存储也内嵌在本对象之后（poc2 只在 H.264 时
 * 建）。内嵌的堆对象存储紧跟在对象头之后，按 16 字节对齐，顺序是输入副本面、POC
 * 类型 2 暂存、元数据暂存、ROI 配置块。meta_next 与 roi_busy 在 lock 里改：同一个
 * 堆可能被两条列表共用，元数据槽要唯一，ROI 的两槽同一时间各被一帧占用。
 * roi_cond 是 ROI 槽都忙时工作线程等的那一个条件变量（取到槽或超时）。 */
struct d3d12_video_enc_heap {
   uint32_t magic;
   struct d3d12_device *dev;
   unsigned codec;
   unsigned profile;
   unsigned level;
   unsigned tier;
   uint32_t count;
   D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 *resolutions;
   unsigned max_width;
   unsigned max_height;
   struct d3d12_video_enc_input_layout input_layout;
   struct d3d12_video_enc_recon_layout recon;
   struct d3d12_video_enc_roi_layout roi_layout;
   struct d3d12_video_enc_block input;
   struct d3d12_video_enc_block poc2;
   struct d3d12_video_enc_block meta;
   struct d3d12_video_enc_block roi;
   SRWLOCK lock;
   CONDITION_VARIABLE roi_cond;
   uint32_t meta_next;
   uint32_t roi_busy[D3D12_VIDEO_ENC_ROI_SLOTS];
};

/* 对象头之后内嵌的堆对象存储的起点：按 16 字节对齐（堆对象要求 16 字节对齐，
 * 运行时给的私有内存按平台的对齐至少到 16）。 */
#define D3D12_VIDEO_ENC_HEAP_STORAGE_OFFSET                                  \
   (((sizeof(struct d3d12_video_enc_heap) + 15u) / 16u) * 16u)

/* 每块内部块占用的堆对象存储字节数（也按 16 字节对齐）。 */
static SIZE_T
enc_block_storage_bytes(void)
{
   return (d3d12_heap_private_size() + 15u) / 16u * 16u;
}

/* 第 index 块内部块的堆对象存储。 */
static void *
enc_block_storage(struct d3d12_video_enc_heap *heap, unsigned index)
{
   return (unsigned char *)heap + D3D12_VIDEO_ENC_HEAP_STORAGE_OFFSET +
          (size_t)index * enc_block_storage_bytes();
}

/* 一个编码标准占几块内部块：H.264 四份（副本面、POC 类型 2 暂存、元数据暂存与
 * ROI 配置块），HEVC 三份（没有 POC 类型 2 暂存）。 */
static unsigned
enc_heap_block_count(unsigned codec)
{
   return codec == D3D12_VIDEO_ENC_CODEC_H264 ? 4u : 3u;
}

/* 编码标准占的堆对象存储字节数。 */
static SIZE_T
enc_heap_storage_bytes(unsigned codec)
{
   return (SIZE_T)enc_heap_block_count(codec) * enc_block_storage_bytes();
}

/* ---- 日志与拒绝 ------------------------------------------------------------ */

/* 一次拒绝：行首是调用点，字段与取值原样写出，同一调用点与字段只写第一次。
 * why 是英文的原因短语。 */
static HRESULT
enc_reject(const char *entry, const char *field, uint64_t value, const char *why)
{
   char key[96];

   snprintf(key, sizeof key, "%s %s", entry, field);
   d3d12_log_once(entry, key,
                  "%s: invalid argument: %s=%llu (0x%llx): %s, return "
                  "E_INVALIDARG (0x80070057)",
                  entry, field, (unsigned long long)value,
                  (unsigned long long)value, why);
   return E_INVALIDARG;
}

/* 换算层的拒绝：字段与取值取换算层交回的 VENC_D3D12_ERROR（Field 是 D3D12 结构的
 * 字段名），原因写换算层的原因短名与原因码。 */
static HRESULT
enc_reject_conversion(const char *entry, const VENC_D3D12_ERROR *err,
                      const char *what)
{
   const char *field = err->Field != NULL ? err->Field : "config";
   char key[96];

   snprintf(key, sizeof key, "%s %s (%u)", entry, field, (unsigned)err->Code);
   d3d12_log_once(entry, key,
                  "%s: invalid argument: %s=%llu (0x%llx): %s (%s, code %u), "
                  "return E_INVALIDARG (0x80070057)",
                  entry, field, (unsigned long long)err->Value,
                  (unsigned long long)err->Value, what,
                  venc_d3d12_reason_name(err->Code), (unsigned)err->Code);
   return E_INVALIDARG;
}

/* ---- profile 与 level 的读数 ------------------------------------------------- */

/* PROFILE_DESC_0080_2 的 profile 取值（D3D12 的枚举值，与换算头的 VENC_D3D12_* 同数）。
 * 本函数只读描述、不做支持判定：profile 支持与否经换算层的 venc_d3d12_*_ps 判
 * （换算层按 profile 换算参数集并拒绝不支持的档）。标准不在两种里、指针为空或
 * DataSize 与该标准的 profile 大小不符时回假。 */
static int
enc_profile_read(unsigned codec,
                 const D3D12DDI_VIDEO_ENCODER_PROFILE_DESC_0080_2 *desc,
                 unsigned *out_profile)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (desc->DataSize != sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080) ||
          desc->pH264Profile == NULL)
         return 0;
      *out_profile = (unsigned)*desc->pH264Profile;
      return 1;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      if (desc->DataSize != sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080) ||
          desc->pHEVCProfile == NULL)
         return 0;
      *out_profile = (unsigned)*desc->pHEVCProfile;
      return 1;
   }
   return 0;
}

/* LEVEL_SETTING_0080_2 的读数：H.264 是 4 字节的枚举，HEVC 是 8 字节的
 * {Level, Tier}。返回 0 并写两项；标准不在两种里、指针为空或 DataSize 不符返回 -1。 */
static int
enc_level_read(unsigned codec,
               const D3D12DDI_VIDEO_ENCODER_LEVEL_SETTING_0080_2 *setting,
               unsigned *level, unsigned *tier)
{
   *level = 0;
   *tier = 0;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (setting->DataSize !=
              sizeof(D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080) ||
          setting->pH264LevelSetting == NULL)
         return -1;
      *level = (unsigned)*setting->pH264LevelSetting;
      return 0;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      if (setting->DataSize !=
              sizeof(D3D12DDI_VIDEO_ENCODER_LEVEL_TIER_CONSTRAINTS_HEVC_0080) ||
          setting->pHEVCLevelSetting == NULL)
         return -1;
      *level = (unsigned)(*setting->pHEVCLevelSetting).Level;
      *tier = (unsigned)(*setting->pHEVCLevelSetting).Tier;
      return 0;
   }
   return -1;
}

/* ---- 能力门槛（取自 d3d12_video_classes_judge） ---------------------------- */

/* 本标准的编码门槛。判定本身只有一处：d3d12_video_rules.h 的
 * d3d12_video_classes_judge；本函数只把视频事实按能力答复的同一填法
 * （d3d12_video_caps.c 的 video_classes_from_facts）填进 struct
 * d3d12_video_classes_in：
 *   - 0xE08 的三项与 VEPU580 的节点原样填；
 *   - 两个编码开关字段都填本标准的开关（存在且为 1 才开，取 C 外壳
 *     vcore_c_switch_on，与能力答复算出 enc_h264_on/enc_hevc_on 同一取法），
 *     因此 judge 判出的 encode_capable 就是该标准自己的门槛；
 *   - decode_rows 与三个"已实现"常量不参与 capable 的判定，按 0 传。
 * 按标准回它自己的开关名，拒绝行写的就是这里查过的那个开关。设备没有适配器或
 * 读不到事实时一律按不可用。 */
static int
enc_codec_enabled(struct d3d12_device *dev, unsigned codec,
                  const char **out_switch)
{
   const struct d3d12_video_facts *f;
   struct d3d12_video_classes_in in;
   struct d3d12_video_classes classes;
   unsigned index = codec == D3D12_VIDEO_ENC_CODEC_H264 ? 2u : 3u;
   int codec_on;

   *out_switch = d3d12_video_switch_names[index];
   f = dev->adapter != NULL ? d3d12_adapter_video_facts(dev->adapter) : NULL;
   if (f == NULL)
      return 0;
   codec_on = vcore_c_switch_on(
      f->sw[index].kind == D3D12_VIDEO_SWITCH_ON ||
         f->sw[index].kind == D3D12_VIDEO_SWITCH_OFF_VALUE,
      f->sw[index].value);

   memset(&in, 0, sizeof(in));
   in.e08_ok = f->e08_ok;
   in.e08_video_enable = f->e08_video_enable;
   in.e08_running = f->e08_running;
   in.vepu580_node = f->node_ordinal[VCORE_C_UNIT_VEPU580 - 1];
   in.enc_h264_on = codec_on;
   in.enc_hevc_on = codec_on;
   d3d12_video_classes_judge(&in, 0, 0, 0, 0, &classes);
   return classes.encode_capable;
}

/* ---- 编码器 ---------------------------------------------------------------- */

SIZE_T
d3d12_video_enc_private_size(void)
{
   return sizeof(struct d3d12_video_enc);
}

SIZE_T APIENTRY
d3d12_video_enc_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *pArgs)
{
   (void)hDevice;
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null encoder args",
                     "pfnCalcPrivateVideoEncoderSize: invalid argument: pArgs "
                     "is NULL, return 0");
      return 0;
   }
   return d3d12_video_enc_private_size();
}

HRESULT APIENTRY
d3d12_video_enc_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_0082_0 *pArgs,
   D3D12DDI_HVIDEOENCODER_0080 hEncoder)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_video_enc *enc;
   VENC_D3D12_ERROR err;
   unsigned codec;
   unsigned profile;
   const char *entry = "pfnCreateVideoEncoder";

   if (dev == NULL)
      return enc_reject(entry, "hDevice", 0u,
                        "the device private pointer is NULL");
   if (hEncoder.pDrvPrivate == NULL)
      return enc_reject(entry, "hEncoder", 0u,
                        "the private memory of the encoder is NULL");
   enc = (struct d3d12_video_enc *)hEncoder.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyVideoEncoder。 */
   memset(enc, 0, sizeof(*enc));
   enc->dev = dev;

   if (pArgs == NULL)
      return enc_reject(entry, "pArgs", 0u, "the creation arguments are NULL");
   if (pArgs->NodeMask != 0u && pArgs->NodeMask != 1u)
      return enc_reject(entry, "NodeMask", pArgs->NodeMask,
                        "this device answers node 0 only");
   if ((unsigned)pArgs->Flags != 0u)
      return enc_reject(entry, "Flags", (unsigned)pArgs->Flags,
                        "the only encoder flag value is NONE");

   codec = (unsigned)pArgs->EncodeCodec;
   if (codec != D3D12_VIDEO_ENC_CODEC_H264 &&
       codec != D3D12_VIDEO_ENC_CODEC_HEVC)
      return enc_reject(entry, "EncodeCodec", codec,
                        "only H.264 and HEVC are implemented (AV1 is not)");
   if (!enc_profile_read(codec, &pArgs->EncodeProfile, &profile))
      return enc_reject(entry, "EncodeProfile", pArgs->EncodeProfile.DataSize,
                        "the profile descriptor does not match the codec");
   if (!d3d12_video_enc_rule_input_format((unsigned)pArgs->InputFormat))
      return enc_reject(entry, "InputFormat", (unsigned)pArgs->InputFormat,
                        "the encoder input format is NV12 only");
   /* 编码核的运动矢量按四分之一像素（写表里的强制运动矢量就是 1/4 像素），
    * 因此只收 MAXIMUM 与 QUARTER_PIXEL。 */
   if (!d3d12_video_enc_rule_me_precision(
          (unsigned)pArgs->MaxMotionEstimationPrecision))
      return enc_reject(entry, "MaxMotionEstimationPrecision",
                        (unsigned)pArgs->MaxMotionEstimationPrecision,
                        "the encoder motion vectors are quarter-pixel: MAXIMUM "
                        "and QUARTER_PIXEL only");

   /* 编解码配置与 profile 经规则头的同一纯函数核对（底层直接调编码库的 ps）。 */
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      const D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0 *cfg =
         pArgs->CodecConfiguration.pH264Config;

      if (pArgs->CodecConfiguration.DataSize !=
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_0082_0) ||
          cfg == NULL)
         return enc_reject(entry, "CodecConfiguration",
                           pArgs->CodecConfiguration.DataSize,
                           "the H.264 codec configuration descriptor does not "
                           "match the codec");
      d3d12_video_enc_rule_h264_defaults(&enc->h264, profile,
                                         VENC_D3D12_H264_LEVEL_1);
      enc->h264.ConfigurationFlags = (uint32_t)cfg->ConfigurationFlags;
      enc->h264.DirectModeConfig = (uint32_t)cfg->DirectModeConfig;
      enc->h264.DisableDeblockingFilterConfig =
         (uint32_t)cfg->DisableDeblockingFilterConfig;
      if (!d3d12_video_enc_rule_h264_config(
             profile, enc->h264.ConfigurationFlags, enc->h264.DirectModeConfig,
             enc->h264.DisableDeblockingFilterConfig, &err)) {
         return enc_reject_conversion(entry, &err,
                                      "the encoder library rejects the "
                                      "configuration");
      }
   } else {
      const D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0 *cfg =
         pArgs->CodecConfiguration.pHEVCConfig;

      if (pArgs->CodecConfiguration.DataSize !=
             sizeof(D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0082_0) ||
          cfg == NULL)
         return enc_reject(entry, "CodecConfiguration",
                           pArgs->CodecConfiguration.DataSize,
                           "the HEVC codec configuration descriptor does not "
                           "match the codec");
      d3d12_video_enc_rule_hevc_defaults(&enc->hevc, profile,
                                         VENC_D3D12_HEVC_LEVEL_1,
                                         VENC_D3D12_HEVC_TIER_MAIN);
      enc->hevc.ConfigurationFlags = (uint32_t)cfg->ConfigurationFlags;
      enc->hevc.MinLumaCodingUnitSize = (uint32_t)cfg->MinLumaCodingUnitSize;
      enc->hevc.MaxLumaCodingUnitSize = (uint32_t)cfg->MaxLumaCodingUnitSize;
      enc->hevc.MinLumaTransformUnitSize =
         (uint32_t)cfg->MinLumaTransformUnitSize;
      enc->hevc.MaxLumaTransformUnitSize =
         (uint32_t)cfg->MaxLumaTransformUnitSize;
      enc->hevc.MaxTransformHierarchyDepthInter =
         (uint32_t)cfg->max_transform_hierarchy_depth_inter;
      enc->hevc.MaxTransformHierarchyDepthIntra =
         (uint32_t)cfg->max_transform_hierarchy_depth_intra;
      if (!d3d12_video_enc_rule_hevc_config(
             profile, enc->hevc.ConfigurationFlags,
             D3D12_VIDEO_ENC_HEVC_CFG_MASK_0082,
             enc->hevc.MinLumaCodingUnitSize, enc->hevc.MaxLumaCodingUnitSize,
             enc->hevc.MinLumaTransformUnitSize,
             enc->hevc.MaxLumaTransformUnitSize,
             enc->hevc.MaxTransformHierarchyDepthInter,
             enc->hevc.MaxTransformHierarchyDepthIntra, &err)) {
         return enc_reject_conversion(entry, &err,
                                      "the encoder library rejects the "
                                      "configuration");
      }
   }

   /* 能力门槛：与能力答复同一判定输入（0xE08 读数可用、视频开且在运行、VEPU580
    * 的节点在，再加该标准的开关）。按 EncodeCodec 查它自己的开关，拒绝行写的
    * 就是这里查过的那个开关名。 */
   {
      const char *switch_name;

      if (!enc_codec_enabled(dev, codec, &switch_name)) {
         char key[64];

         snprintf(key, sizeof key, "%s capability", entry);
         d3d12_log_once(entry, key,
                        "%s: invalid argument: EncodeCodec=%u: the %s switch "
                        "is off, or 0xE08 reports the video unit off or not "
                        "running, or the VEPU580 node is absent, return "
                        "E_INVALIDARG (0x80070057)",
                        entry, codec, switch_name);
         return E_INVALIDARG;
      }
   }

   enc->input_format = pArgs->InputFormat;
   enc->codec = codec;
   enc->profile = (unsigned)profile;
   enc->h264_ltr_on = 0;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264 && dev->adapter != NULL) {
      const struct d3d12_video_facts *f = d3d12_adapter_video_facts(dev->adapter);

      if (f != NULL) {
         enc->h264_ltr_on = d3d12_video_h264_ltr_switch_on(
            f->sw[D3D12_VIDEO_SW_ENC_H264_LTR].kind,
            f->sw[D3D12_VIDEO_SW_ENC_H264_LTR].value);
      }
   }
   InitializeSRWLock(&enc->lock);
   /* 一次会话一份长期参考状态：建编码器即复位（应用换分辨率时重建编码器，旧会话
    * 建立过的长期帧索引到此为止），录制时按 venc_d3d12_h264_ltr_* 核对与推进。 */
   venc_d3d12_h264_ltr_reset(&enc->h264_ltr);
   enc->magic = D3D12_VIDEO_ENC_MAGIC;

   d3d12_log_first(entry, "created",
                   "%s: encoder %p created: codec %u, profile %u, input format "
                   "%u, configuration flags 0x%x, direct %u, deblock %u, the "
                   "GOP and the level are checked at record and at heap "
                   "creation",
                   entry, (void *)enc, codec, (unsigned)profile,
                   (unsigned)pArgs->InputFormat,
                   codec == D3D12_VIDEO_ENC_CODEC_H264
                      ? enc->h264.ConfigurationFlags
                      : enc->hevc.ConfigurationFlags,
                   codec == D3D12_VIDEO_ENC_CODEC_H264
                      ? enc->h264.DirectModeConfig
                      : 0u,
                   codec == D3D12_VIDEO_ENC_CODEC_H264
                      ? enc->h264.DisableDeblockingFilterConfig
                      : 0u);
   return S_OK;
}

void APIENTRY
d3d12_video_enc_destroy(D3D12DDI_HDEVICE hDevice,
                        D3D12DDI_HVIDEOENCODER_0080 hEncoder)
{
   struct d3d12_video_enc *enc;
   const char *entry = "pfnDestroyVideoEncoder";

   (void)hDevice;
   if (hEncoder.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null encoder handle",
                     "%s: invalid argument: hEncoder is NULL, the encoder is "
                     "not destroyed", entry);
      return;
   }
   enc = (struct d3d12_video_enc *)hEncoder.pDrvPrivate;
   if (enc->magic != D3D12_VIDEO_ENC_MAGIC) {
      D3D12_LOG_ONCE("encoder not created",
                     "%s: encoder %p was not created (magic 0x%08x), the "
                     "encoder is not destroyed", entry, (void *)enc,
                     enc->magic);
      return;
   }

   d3d12_log_first(entry, "destroyed",
                   "%s: encoder %p destroyed: codec %u, profile %u", entry,
                   (void *)enc, enc->codec, enc->profile);
   memset(enc, 0, sizeof(*enc));
}

/* ---- 编码器堆的块 ---------------------------------------------------------- */

/* 元数据暂存的槽数 D3D12_VIDEO_ENC_META_SLOTS 与每槽字节数
 * D3D12_VIDEO_ENC_META_SLOT_BYTES 定义在 d3d12_video_enc_layout.h（与 39 号
 * ENCODER_HEAP_SIZE 查询共用）。 */

/* 拆一块内部块（定义在下面；建块失败时按相反次序收尾要先用它）。 */
static void
enc_block_destroy(D3D12DDI_HDEVICE hDevice, struct d3d12_video_enc_block *block);

/* 建一块内部块：在调用方给的堆对象存储里建驱动内部堆（分配、映射一次并清零）、
 * 取 32 位视频地址、在整块分配上建 VkBuffer。任一步失败按相反次序拆掉已建的
 * 部分并返回它的 HRESULT；原因行写出哪一步与字节数。 */
static HRESULT
enc_block_create(struct d3d12_video_enc_heap *owner,
                 struct d3d12_video_enc_block *block, void *storage,
                 uint64_t bytes, const char *what)
{
   struct d3d12_device *dev = owner->dev;
   struct d3d12_heap *heap = (struct d3d12_heap *)storage;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;
   void *map = NULL;
   HRESULT hr;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = storage;

   hr = d3d12_heap_create_embedded(hDevice, hHeap, bytes,
                                   "pfnCreateVideoEncoderHeap",
                                   "video encoder heap", owner, false, &map);
   if (FAILED(hr)) {
      d3d12_log_once("pfnCreateVideoEncoderHeap", "block create",
                     "pfnCreateVideoEncoderHeap: the %s block of encoder heap "
                     "%p (%llu bytes) was not created (HRESULT 0x%08lx)",
                     what, (void *)owner, (unsigned long long)bytes,
                     (unsigned long)hr);
      return hr;
   }
   block->h_heap = hHeap;
   block->cpu = map;
   block->requested_bytes = bytes;
   block->allocated_bytes = d3d12_heap_byte_size(heap);

   hr = d3d12_heap_video_va32(dev, heap, &block->va32);
   if (FAILED(hr)) {
      d3d12_log_once("pfnCreateVideoEncoderHeap", "block va32",
                     "pfnCreateVideoEncoderHeap: the %s block of encoder heap "
                     "%p has no 32-bit video address (%llu bytes, HRESULT "
                     "0x%08lx), the block is released", what, (void *)owner,
                     (unsigned long long)bytes, (unsigned long)hr);
      enc_block_destroy(hDevice, block);
      return hr;
   }

   block->buffer = d3d12_heap_whole_buffer(dev, heap);
   if (block->buffer == NULL) {
      d3d12_log_once("pfnCreateVideoEncoderHeap", "block buffer",
                     "pfnCreateVideoEncoderHeap: the %s block of encoder heap "
                     "%p has no whole VkBuffer for the companion copies (%llu "
                     "bytes), the block is released", what, (void *)owner,
                     (unsigned long long)bytes);
      enc_block_destroy(hDevice, block);
      return E_FAIL;
   }

   d3d12_log_verbose("pfnCreateVideoEncoderHeap: the %s block of encoder heap "
                     "%p: %llu bytes requested, %llu bytes allocated, CPU %p, "
                     "32-bit video address 0x%llx, VkBuffer %p",
                     what, (void *)owner, (unsigned long long)bytes,
                     (unsigned long long)block->allocated_bytes, block->cpu,
                     (unsigned long long)block->va32, block->buffer);
   return S_OK;
}

/* 拆一块内部块：解除 32 位映射，拆整块 VkBuffer 与分配（都由堆模块按相反次序
 * 做），再清空记录。没有建出的块不动作。 */
static void
enc_block_destroy(D3D12DDI_HDEVICE hDevice, struct d3d12_video_enc_block *block)
{
   if (block->h_heap.pDrvPrivate == NULL)
      return;
   d3d12_heap_destroy_embedded(hDevice, block->h_heap);
   memset(block, 0, sizeof(*block));
}

/* ---- 编码器堆 -------------------------------------------------------------- */

/* 堆描述核对（d3d12_video_enc_rule_heap）不通过时的原因行与返回值：按不合法的
 * 字段写出字段名与取值，同一字段只写第一次，一律返回 E_INVALIDARG。 */
static HRESULT
enc_heap_reject(const char *entry, const struct d3d12_video_enc_heap_in *in,
                const struct d3d12_video_enc_heap_out *out,
                const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *pArgs)
{
   char key[64];

   switch (out->verdict) {
   case D3D12_VIDEO_ENC_HEAP_REJ_CODEC:
      return enc_reject(entry, "EncodeCodec", in->codec,
                        "only H.264 and HEVC are implemented (AV1 is not)");
   case D3D12_VIDEO_ENC_HEAP_REJ_FLAGS:
      return enc_reject(entry, "Flags", in->flags,
                        "the only encoder heap flag value is NONE");
   case D3D12_VIDEO_ENC_HEAP_REJ_PROFILE:
      if (in->profile < 0)
         return enc_reject(entry, "EncodeProfile",
                           pArgs->EncodeProfile.DataSize,
                           "the profile descriptor does not match the codec");
      return enc_reject_conversion(entry, &out->err,
                                   "the encoder library rejects the profile");
   case D3D12_VIDEO_ENC_HEAP_REJ_LEVEL:
      if (!in->level_desc_ok)
         return enc_reject(entry, "EncodeLevel", pArgs->EncodeLevel.DataSize,
                           "the level descriptor does not match the codec");
      return enc_reject_conversion(
         entry, &out->err,
         in->codec == D3D12_VIDEO_ENC_CODEC_H264
            ? "the H.264 level is out of range"
            : "the HEVC level or tier is out of range");
   case D3D12_VIDEO_ENC_HEAP_REJ_COUNT:
      return enc_reject(entry, "ResolutionsListCount", in->resolution_count,
                        "this driver does not report "
                        "RESOLUTION_RECONFIGURATION_AVAILABLE, so the heap "
                        "takes exactly one resolution");
   case D3D12_VIDEO_ENC_HEAP_REJ_LIST:
      return enc_reject(entry, "pResolutionList", 0u,
                        "the resolution list pointer is NULL");
   case D3D12_VIDEO_ENC_HEAP_REJ_LEVEL_SIZE:
      snprintf(key, sizeof key, "%s level for resolution", entry);
      if (out->min_level == D3D12_VIDEO_ENC_HEAP_NO_LEVEL)
         d3d12_log_once(entry, key,
                        "%s: invalid argument: EncodeLevel=%u, Codec=%u, "
                        "resolution=%ux%u: no supported level holds this "
                        "frame size, return E_INVALIDARG (0x80070057)",
                        entry, in->level, in->codec, out->width, out->height);
      else
         d3d12_log_once(entry, key,
                        "%s: invalid argument: EncodeLevel=%u, Codec=%u, "
                        "resolution=%ux%u: the frame size needs level %u or "
                        "higher (frame rate and bit rate are checked only by "
                        "the support query, Type 41 and 45, not by heap "
                        "creation or EncodeFrame), return E_INVALIDARG "
                        "(0x80070057)",
                        entry, in->level, in->codec, out->width, out->height,
                        out->min_level);
      return E_INVALIDARG;
   default:
      snprintf(key, sizeof key, "%s resolution", entry);
      d3d12_log_once(entry, key,
                     "%s: invalid argument: resolution=%ux%u is not "
                     "supported by the codec (64x64..4096x2304, even, and a "
                     "256 byte aligned stride), return E_INVALIDARG "
                     "(0x80070057)",
                     entry, out->width, out->height);
      return E_INVALIDARG;
   }
}

SIZE_T
d3d12_video_enc_heap_private_size(unsigned codec)
{
   return D3D12_VIDEO_ENC_HEAP_STORAGE_OFFSET + enc_heap_storage_bytes(codec);
}

SIZE_T APIENTRY
d3d12_video_enc_heap_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *pArgs)
{
   unsigned codec;

   (void)hDevice;
   /* 编码标准不在两种里时按一块算：建时的核对会拒绝，这里不必写日志（返回值
    * 装不下错误码，写一行也没有调用方读）。 */
   codec = pArgs != NULL ? (unsigned)pArgs->EncodeCodec
                         : D3D12_VIDEO_ENC_CODEC_HEVC;
   return d3d12_video_enc_heap_private_size(codec);
}

HRESULT APIENTRY
d3d12_video_enc_heap_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_VIDEO_ENCODER_HEAP_0080_2 *pArgs,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hHeap)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_video_enc_heap *heap;
   const D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 *list;
   struct d3d12_video_enc_heap_in hin;
   struct d3d12_video_enc_heap_out hout;
   unsigned codec, level = 0, tier = 0, profile = 0;
   unsigned max_w = 0, max_h = 0;
   uint64_t heap_bytes = 0;
   HRESULT hr;
   const char *entry = "pfnCreateVideoEncoderHeap";

   if (dev == NULL)
      return enc_reject(entry, "hDevice", 0u,
                        "the device private pointer is NULL");
   if (hHeap.pDrvPrivate == NULL)
      return enc_reject(entry, "hHeap", 0u,
                        "the private memory of the encoder heap is NULL");
   heap = (struct d3d12_video_enc_heap *)hHeap.pDrvPrivate;
   memset(heap, 0, sizeof(*heap));
   /* 与编码器对象一致：锁显式初始化，不依赖 memset 出来的全 0 恰好等于
    * SRWLOCK_INIT 这一实现细节。ROI 槽的条件变量同样显式初始化。 */
   InitializeSRWLock(&heap->lock);
   InitializeConditionVariable(&heap->roi_cond);
   heap->dev = dev;

   if (pArgs == NULL)
      return enc_reject(entry, "pArgs", 0u, "the creation arguments are NULL");
   if (pArgs->NodeMask != 0u && pArgs->NodeMask != 1u)
      return enc_reject(entry, "NodeMask", pArgs->NodeMask,
                        "this device answers node 0 only");

   /* 堆描述的核对与第 39 类 ENCODER_HEAP_SIZE 是同一函数，同一输入同一结论。 */
   codec = (unsigned)pArgs->EncodeCodec;
   memset(&hin, 0, sizeof(hin));
   hin.codec = codec;
   hin.flags = (unsigned)pArgs->Flags;
   hin.profile = enc_profile_read(codec, &pArgs->EncodeProfile, &profile)
                    ? (int)profile
                    : -1;
   hin.level_desc_ok =
      enc_level_read(codec, &pArgs->EncodeLevel, &level, &tier) == 0;
   hin.level = level;
   hin.tier = tier;
   hin.resolution_count = pArgs->ResolutionsListCount;
   hin.resolutions =
      (const struct d3d12_video_enc_resolution *)pArgs->pResolutionList;
   if (d3d12_video_enc_rule_heap(&hin, &hout) != D3D12_VIDEO_ENC_HEAP_OK)
      return enc_heap_reject(entry, &hin, &hout, pArgs);
   list = pArgs->pResolutionList;
   max_w = hout.width;
   max_h = hout.height;
   heap_bytes = hout.bytes;

   /* 能力门槛与建编码器同一判定输入：按堆的编码标准查它自己的开关，拒绝行写的
    * 就是这里查过的那个开关名。 */
   {
      const char *switch_name;

      if (!enc_codec_enabled(dev, codec, &switch_name)) {
         char key[64];

         snprintf(key, sizeof key, "%s capability", entry);
         d3d12_log_once(entry, key,
                        "%s: invalid argument: EncodeCodec=%u: the %s switch "
                        "is off, or 0xE08 reports the video unit off or not "
                        "running, or the VEPU580 node is absent, return "
                        "E_INVALIDARG (0x80070057)",
                        entry, codec, switch_name);
         return E_INVALIDARG;
      }
   }

   /* 清单的副本与块大小：清单只有一项（上面的核对已保证），块与重建帧布局都按它。 */
   heap->resolutions = HeapAlloc(GetProcessHeap(), 0,
                                 (SIZE_T)pArgs->ResolutionsListCount *
                                    sizeof(*heap->resolutions));
   if (heap->resolutions == NULL) {
      d3d12_log_once(entry, "no host memory",
                     "%s: no host memory for %u resolutions of encoder heap %p "
                     "(Codec=%u), return E_OUTOFMEMORY (0x8007000e)",
                     entry, (unsigned)pArgs->ResolutionsListCount, (void *)heap,
                     codec);
      return E_OUTOFMEMORY;
   }
   memcpy(heap->resolutions, list,
          (size_t)pArgs->ResolutionsListCount * sizeof(*heap->resolutions));
   heap->count = pArgs->ResolutionsListCount;
   heap->codec = codec;
   heap->profile = (unsigned)profile;
   heap->level = level;
   heap->tier = tier;
   heap->max_width = max_w;
   heap->max_height = max_h;

   if (d3d12_video_enc_input_layout(codec, (unsigned)profile, max_w, max_h,
                                    &heap->input_layout) != 0 ||
       d3d12_video_enc_recon_layout(codec, (unsigned)profile, max_w, max_h,
                                    &heap->recon) != 0 ||
       d3d12_video_enc_roi_layout(codec, max_w, max_h,
                                  &heap->roi_layout) != 0) {
      /* 上面的核对已按同一组函数算过堆容量，走不到这里；走到时按参数无效收尾。 */
      HeapFree(GetProcessHeap(), 0, heap->resolutions);
      heap->resolutions = NULL;
      heap->count = 0u;
      return enc_reject(entry, "resolution",
                        ((uint64_t)max_w << 32) | (uint64_t)max_h,
                        "the codec layout functions reject the "
                        "resolution");
   }

   hr = enc_block_create(heap, &heap->input, enc_block_storage(heap, 0),
                         heap->input_layout.face_bytes, "input copy");
   if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, heap->resolutions);
      heap->resolutions = NULL;
      heap->count = 0u;
      return hr;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      /* 暂存一块两半：编码核写前半，改写后的片放后半。 */
      hr = enc_block_create(heap, &heap->poc2, enc_block_storage(heap, 1),
                            heap->input_layout.face_bytes * 2u,
                            "POC type 2 staging");
      if (FAILED(hr)) {
         enc_block_destroy(hDevice, &heap->input);
         HeapFree(GetProcessHeap(), 0, heap->resolutions);
         heap->resolutions = NULL;
         heap->count = 0u;
         return hr;
      }
   }

   /* 元数据暂存：前 16 槽每槽 4096 字节，其后紧接一份临时重建帧区（供未置
    * USED_AS_REFERENCE_PICTURE 且 pReconstructedPicture 为空的帧写入 FBC 与缩略
    * 帧，不拆分为第四块）。 */
   hr = enc_block_create(
      heap, &heap->meta,
      enc_block_storage(heap, codec == D3D12_VIDEO_ENC_CODEC_H264 ? 2u : 1u),
      (uint64_t)D3D12_VIDEO_ENC_META_SLOTS * D3D12_VIDEO_ENC_META_SLOT_BYTES +
         heap->recon.total_bytes,
      "encoder metadata staging");
   if (FAILED(hr)) {
      enc_block_destroy(hDevice, &heap->poc2);
      enc_block_destroy(hDevice, &heap->input);
      HeapFree(GetProcessHeap(), 0, heap->resolutions);
      heap->resolutions = NULL;
      heap->count = 0u;
      return hr;
   }

   /* ROI 配置块：两槽，每槽的基础块与 QP 块各按 4096 取整（d3d12_video_enc_roi_layout），
    * 编码核按每 16×16 一块的图读它。 */
   hr = enc_block_create(
      heap, &heap->roi,
      enc_block_storage(heap, codec == D3D12_VIDEO_ENC_CODEC_H264 ? 3u : 2u),
      (uint64_t)D3D12_VIDEO_ENC_ROI_SLOTS * heap->roi_layout.slot_bytes,
      "ROI configuration");
   if (FAILED(hr)) {
      enc_block_destroy(hDevice, &heap->meta);
      enc_block_destroy(hDevice, &heap->poc2);
      enc_block_destroy(hDevice, &heap->input);
      HeapFree(GetProcessHeap(), 0, heap->resolutions);
      heap->resolutions = NULL;
      heap->count = 0u;
      return hr;
   }

   heap->magic = D3D12_VIDEO_ENC_HEAP_MAGIC;
   d3d12_log_first(entry, "created",
                   "%s: encoder heap %p created: codec %u, profile %u, level "
                   "%u, tier %u, %u resolution(s), largest %ux%u, input face "
                   "%llu bytes at stride %u, heap block %llu bytes, recon slice "
                   "%llu bytes, ROI slot %llu bytes (%u x %u blocks), input block "
                   "CPU %p va32 0x%llx buffer %p, POC type 2 block CPU %p va32 "
                   "0x%llx buffer %p, metadata block CPU %p va32 0x%llx buffer %p, "
                   "ROI block CPU %p va32 0x%llx buffer %p",
                   entry, (void *)heap, codec, (unsigned)profile, level, tier,
                   (unsigned)heap->count, max_w, max_h,
                   (unsigned long long)heap->input_layout.face_bytes,
                   (unsigned)heap->input_layout.stride,
                   (unsigned long long)heap_bytes,
                   (unsigned long long)heap->recon.total_bytes,
                   (unsigned long long)heap->roi_layout.slot_bytes,
                   heap->roi_layout.map_w, heap->roi_layout.map_h, heap->input.cpu,
                   (unsigned long long)heap->input.va32, heap->input.buffer,
                   heap->poc2.cpu, (unsigned long long)heap->poc2.va32,
                   heap->poc2.buffer, heap->meta.cpu,
                   (unsigned long long)heap->meta.va32, heap->meta.buffer,
                   heap->roi.cpu, (unsigned long long)heap->roi.va32,
                   heap->roi.buffer);
   return S_OK;
}

void APIENTRY
d3d12_video_enc_heap_destroy(D3D12DDI_HDEVICE hDevice,
                             D3D12DDI_HVIDEOENCODERHEAP_0080 hHeap)
{
   struct d3d12_video_enc_heap *heap;
   const char *entry = "pfnDestroyVideoEncoderHeap";

   if (hDevice.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null device",
                     "%s: invalid argument: hDevice is NULL, the encoder heap "
                     "is not destroyed", entry);
      return;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null encoder heap handle",
                     "%s: invalid argument: hHeap is NULL, the encoder heap is "
                     "not destroyed", entry);
      return;
   }
   heap = (struct d3d12_video_enc_heap *)hHeap.pDrvPrivate;
   if (heap->magic != D3D12_VIDEO_ENC_HEAP_MAGIC) {
      D3D12_LOG_ONCE("encoder heap not created",
                     "%s: encoder heap %p was not created (magic 0x%08x), the "
                     "encoder heap is not destroyed", entry, (void *)heap,
                     heap->magic);
      return;
   }

   /* 先拆内部块（解除 32 位映射、拆整块 VkBuffer 与分配），再放清单副本。 */
   enc_block_destroy(hDevice, &heap->roi);
   enc_block_destroy(hDevice, &heap->meta);
   enc_block_destroy(hDevice, &heap->poc2);
   enc_block_destroy(hDevice, &heap->input);
   if (heap->resolutions != NULL)
      HeapFree(GetProcessHeap(), 0, heap->resolutions);

   d3d12_log_first(entry, "destroyed",
                   "%s: encoder heap %p destroyed: codec %u, profile %u, level "
                   "%u, tier %u, %u resolution(s)", entry, (void *)heap,
                   heap->codec, heap->profile, heap->level, heap->tier,
                   (unsigned)heap->count);
   memset(heap, 0, sizeof(*heap));
}

/* ---- 编码一帧的录制 -------------------------------------------------------- */

/* 编码库的宽高与行距判定的 profile 取值（布局函数收 profile_idc，不收 D3D12 的
 * profile 枚举）。编码标准不在两种里、或 profile 不在布局函数收的档里时返回 0。 */
static int
enc_layout_profile(unsigned codec, unsigned profile, uint32_t *out_idc)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      switch (profile) {
      case VENC_D3D12_H264_PROFILE_MAIN:
         *out_idc = VENC_H264_PROFILE_MAIN;
         return 1;
      case VENC_D3D12_H264_PROFILE_HIGH:
         *out_idc = VENC_H264_PROFILE_HIGH;
         return 1;
      default:
         return 0;
      }
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC &&
       profile == VENC_D3D12_HEVC_PROFILE_MAIN) {
      *out_idc = VENC_H265_PROFILE_MAIN;
      return 1;
   }
   return 0;
}

/* 直读不能成立的原因短名，供日志写出。 */
static const char *
enc_direct_reason_name(unsigned reason)
{
   switch (reason) {
   case D3D12_VIDEO_ENC_DIRECT_STRIDE_ALIGN:
      return "the row pitch is not a multiple of the codec stride alignment";
   case D3D12_VIDEO_ENC_DIRECT_LUMA_OVERRUN:
      return "the luma plane ends past the mapping";
   case D3D12_VIDEO_ENC_DIRECT_CHROMA_OVERRUN:
      return "the chroma plane ends past the mapping";
   case D3D12_VIDEO_ENC_DIRECT_LAYOUT:
      return "the codec layout rejects the size or the row pitch";
   default:
      return "unknown";
   }
}

bool
d3d12_video_enc_input_direct_resource(
   unsigned codec, unsigned profile, unsigned width, unsigned height,
   const struct d3d12_video_res_layout *layout, uint64_t resource_offset,
   uint64_t map_bytes, const void *resource,
   struct d3d12_video_enc_direct *out)
{
   struct d3d12_video_enc_direct r;
   uint32_t profile_idc = 0;
   uint32_t align_h = 0;
   uint32_t stride_align;
   char key[48];

   memset(&r, 0, sizeof r);
   r.map_bytes = map_bytes;
   r.reason = D3D12_VIDEO_ENC_DIRECT_LAYOUT;

   if (layout != NULL && layout->row_pitch <= 0xFFFFFFFFu &&
       enc_layout_profile(codec, profile, &profile_idc)) {
      uint32_t code;

      /* 行距不是库的对齐倍数时库直接拒绝，先按行距给原因：日志要写出行距本身。
       * 对齐高度取编码库的布局函数：编码核按它读亮度，读一半行数的色度。 */
      stride_align = codec == D3D12_VIDEO_ENC_CODEC_H264 ? VENC_H264_STRIDE_ALIGN
                                                         : VENC_H265_STRIDE_ALIGN;
      if (layout->row_pitch % stride_align != 0) {
         r.reason = D3D12_VIDEO_ENC_DIRECT_STRIDE_ALIGN;
      } else if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
         struct VENC_H264_LAYOUT l;

         code = venc_h264_layout(width, height, profile_idc,
                                 (uint32_t)layout->row_pitch, &l, NULL);
         if (code == VENC_H264_LAYOUT_OK)
            align_h = l.AlignH;
      } else {
         struct VENC_H265_LAYOUT l;

         code = venc_h265_layout(width, height, profile_idc,
                                 (uint32_t)layout->row_pitch, &l, NULL);
         if (code == VENC_H265_LAYOUT_OK)
            align_h = l.AlignH;
      }
      if (r.reason != D3D12_VIDEO_ENC_DIRECT_STRIDE_ALIGN && align_h != 0) {
         r.aligned_height = align_h;
         r.luma_end = resource_offset + layout->plane_offset[0] +
                      layout->row_pitch * align_h;
         r.chroma_end = resource_offset + layout->plane_offset[1] +
                        layout->row_pitch * (align_h / 2u);
         if (r.luma_end > map_bytes)
            r.reason = D3D12_VIDEO_ENC_DIRECT_LUMA_OVERRUN;
         else if (r.chroma_end > map_bytes)
            r.reason = D3D12_VIDEO_ENC_DIRECT_CHROMA_OVERRUN;
         else
            r.reason = D3D12_VIDEO_ENC_DIRECT_OK;
      }
   }

   r.direct = r.reason == D3D12_VIDEO_ENC_DIRECT_OK;
   if (!r.direct) {
      snprintf(key, sizeof key, "input direct %u", (unsigned)r.reason);
      d3d12_log_once("d3d12_video_enc_input_direct", key,
                     "pfnEncodeFrame: the input is copied into the encoder heap: "
                      "resource %p, "
                     "resource offset %llu, %ux%u, row pitch %llu (the codec reads "
                     "%u aligned luma rows and half as many chroma rows), luma ends "
                     "at %llu, chroma starts at %llu and ends at %llu, the mapping "
                     "is %llu bytes; reason: %s",
                     resource, (unsigned long long)resource_offset, width, height,
                     (unsigned long long)(layout != NULL ? layout->row_pitch : 0u),
                     r.aligned_height, (unsigned long long)r.luma_end,
                     (unsigned long long)(layout != NULL ? layout->plane_offset[1]
                                                         : 0u),
                     (unsigned long long)r.chroma_end,
                     (unsigned long long)map_bytes,
                     enc_direct_reason_name(r.reason));
   }
   if (out != NULL)
      *out = r;
   return r.direct;
}

/* 已有调用方（单测）用的入口：日志里没有资源指针。 */
bool
d3d12_video_enc_input_direct(unsigned codec, unsigned profile, unsigned width,
                             unsigned height,
                             const struct d3d12_video_res_layout *layout,
                             uint64_t resource_offset, uint64_t map_bytes,
                             struct d3d12_video_enc_direct *out)
{
   return d3d12_video_enc_input_direct_resource(
      codec, profile, width, height, layout, resource_offset, map_bytes, NULL,
      out);
}

/* 录制时的一次拒绝：行首写入口名，字段与取值原样写出，原因写英文。列表出错后
 * 不再接受录制，因此同一原因只写第一次。 */
static void
enc_cmd_reject(struct d3d12_video_list *list, const char *field, uint64_t value,
               const char *why)
{
   d3d12_video_list_fail(list, E_INVALIDARG,
                         "pfnEncodeFrame: invalid argument: %s=%llu (0x%llx): %s, "
                         "return E_INVALIDARG (0x80070057)",
                         field, (unsigned long long)value,
                         (unsigned long long)value, why);
}

/* 录制时的拒绝，针对一个资源：对象（资源指针）、字段与取值一并写出。 */
static void
enc_cmd_reject_resource(struct d3d12_video_list *list, const char *what,
                        const void *resource, const char *field, uint64_t value,
                        const char *why)
{
   d3d12_video_list_fail(list, E_INVALIDARG,
                         "pfnEncodeFrame: invalid argument: %s %p: %s=%llu "
                         "(0x%llx): %s, return E_INVALIDARG (0x80070057)",
                         what, resource, field, (unsigned long long)value,
                         (unsigned long long)value, why);
}

/* 描述符表与参考纹理表必须一样大：规范写明前者的大小总是等于
 * ReferenceFrames.NumTexture2Ds。播放器把两份数组一起交来，数量不等说明调用方
 * 的 DPB 快照不完整，拒绝；行里写出两个计数与各自的字段名。返回 1 表示一致。 */
static int
enc_cmd_check_ref_arrays(struct d3d12_video_list *list, const char *pic_data,
                         unsigned desc_count,
                         const D3D12DDI_VIDEO_ENCODE_REFERENCE_FRAMES_0080 *refs)
{
   if (desc_count == refs->NumTexture2Ds)
      return 1;

   d3d12_video_list_fail(
      list, E_INVALIDARG,
      "pfnEncodeFrame: invalid argument: %s.ReferenceFramesReconPictureDescriptors"
      "Count=%u, PictureControlDesc.ReferenceFrames.NumTexture2Ds=%u: the "
      "reference descriptors and the reference textures must have the same "
      "number of entries, return E_INVALIDARG (0x80070057)",
      pic_data, desc_count, refs->NumTexture2Ds);
   return 0;
}

/* 换算层的拒绝：字段与取值取 VENC_D3D12_ERROR（Field 是 D3D12 结构的字段名），
 * 原因写换算层的原因短名与原因码。 */
static void
enc_cmd_reject_conversion(struct d3d12_video_list *list,
                          const VENC_D3D12_ERROR *err, const char *what)
{
   const char *field = err->Field != NULL ? err->Field : "config";

   d3d12_video_list_fail(list, E_INVALIDARG,
                         "pfnEncodeFrame: invalid argument: %s=%llu (0x%llx): %s "
                         "(%s, code %u), return E_INVALIDARG (0x80070057)", field,
                         (unsigned long long)err->Value,
                         (unsigned long long)err->Value, what,
                         venc_d3d12_reason_name(err->Code), (unsigned)err->Code);
}

unsigned
d3d12_video_enc_rc_cfg(const struct d3d12_video_enc_cmd_rc *rc, unsigned width,
                       unsigned height, unsigned gop_length, VENC_RC_CFG *out,
                       VENC_RC_ERROR *err)
{
   return d3d12_video_enc_rule_rc_cfg(
      rc, D3D12_VIDEO_ENC_RC_FLAGS_ALLOWED_0082, width, height, gop_length,
      out, err);
}

/* 换算的结论或原因码的短名，供拒绝行用。编码库拒绝时取库的原因短名。 */
static const char *
enc_rc_reason(unsigned code, const VENC_RC_ERROR *err)
{
   switch (code) {
   case D3D12_VIDEO_ENC_RC_REJ_INPUT:
      return "INPUT";
   case D3D12_VIDEO_ENC_RC_REJ_FLAGS:
      return "FLAGS";
   case D3D12_VIDEO_ENC_RC_REJ_RATE:
      return "RATE";
   case D3D12_VIDEO_ENC_RC_REJ_CONFIG:
      return err != NULL ? venc_rc_reason_name(err->Code) : "CONFIG";
   case D3D12_VIDEO_ENC_RC_REJ_MODE:
      return "MODE";
   case D3D12_VIDEO_ENC_RC_REJ_QP:
      return "QP";
   default:
      return "?";
   }
}

/* 码率参数的拒绝：字段与取值取换算的出参，原因写短名与原因码。 */
static void
enc_cmd_reject_rc(struct d3d12_video_list *list, unsigned code,
                  const VENC_RC_ERROR *err, const char *what)
{
   const char *field = err->Field != NULL ? err->Field : "config";

   d3d12_video_list_fail(list, E_INVALIDARG,
                         "pfnEncodeFrame: invalid argument: %s=%llu (0x%llx): %s "
                         "(%s, code %u), return E_INVALIDARG (0x80070057)", field,
                         (unsigned long long)err->Value,
                         (unsigned long long)err->Value, what,
                         enc_rc_reason(code, err), (unsigned)err->Code);
}

static struct d3d12_resource *
enc_cmd_resource(D3D12DDI_HRESOURCE handle)
{
   return (struct d3d12_resource *)handle.pDrvPrivate;
}

/* 视频纹理的子资源个数（mip 级数乘数组层数）。视频平面格式的两个平面在同一个
 * 子资源里，不另乘平面数。 */
static uint64_t
enc_cmd_subresources(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return (uint64_t)d3d12_texture_rules_mip_levels(desc) *
          d3d12_texture_rules_layer_count(desc);
}

/* 一条编码记录的序列控制部分：子区域方式、目标分辨率、序列标志、帧内刷新、GOP
 * 与码率参数的拷贝与核对。cmd 的对象部分（堆与编码标准）已填好。成功返回 1；拒绝时
 * 置列表错误并返回 0。 */
static int
enc_cmd_sequence(struct d3d12_video_list *list,
                 const D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_DESC_0082_0 *seq,
                 struct d3d12_video_enc_cmd *cmd)
{
   const struct d3d12_video_enc_heap *heap = cmd->heap;
   unsigned count = d3d12_video_enc_heap_resolution_count(heap);
   unsigned i, w, h;
   VENC_D3D12_ERROR err;

   if (!d3d12_video_enc_rule_subregion_mode((unsigned)seq->SelectedLayoutMode)) {
      enc_cmd_reject(list, "SelectedLayoutMode",
                     (unsigned)seq->SelectedLayoutMode,
                     "one subregion per frame is the only layout mode (FULL_FRAME)");
      return 0;
   }
   w = seq->PictureTargetResolution.Width;
   h = seq->PictureTargetResolution.Height;
   for (i = 0; i < count; ++i) {
      unsigned rw = 0, rh = 0;

      if (d3d12_video_enc_heap_resolution(heap, i, &rw, &rh) && rw == w && rh == h)
         break;
   }
   if (i == count) {
      enc_cmd_reject(list, "PictureTargetResolution",
                     ((uint64_t)w << 32) | (uint64_t)h,
                     "the resolution is not in the encoder heap resolution list");
      return 0;
   }
   cmd->target_width = w;
   cmd->target_height = h;
   cmd->subregion_mode = (unsigned)seq->SelectedLayoutMode;

   /* 序列标志只收码率的重配置：分辨率、子区域布局的重配置与帧内刷新都会改变
    * 参数集或每一帧的布局，本驱动不支持。 */
   if ((unsigned)seq->Flags &
       ~(unsigned)D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_RATE_CONTROL_CHANGE) {
      enc_cmd_reject(list, "SequenceControlDesc.Flags", (unsigned)seq->Flags,
                     "only RATE_CONTROL_CHANGE is accepted: resolution, subregion "
                     "layout, GOP and intra refresh changes rebuild the encoder");
      return 0;
   }
   cmd->seq_flags = (unsigned)seq->Flags;

   if (!d3d12_video_enc_rule_intra_refresh((unsigned)seq->IntraRefreshConfig.Mode)) {
      enc_cmd_reject(list, "IntraRefreshConfig.Mode",
                     (unsigned)seq->IntraRefreshConfig.Mode,
                     "intra refresh is not implemented (NONE only)");
      return 0;
   }
   cmd->intra_refresh_mode = (unsigned)seq->IntraRefreshConfig.Mode;
   cmd->intra_refresh_duration = seq->IntraRefreshConfig.IntraRefreshDuration;

   /* GOP：DataSize 与指针须与编码标准相符；各字段交给 ps 判（一帧一个 P、POC
    * 类型 0 或 2、两个长度位的范围）。 */
   if (cmd->codec == D3D12_VIDEO_ENC_CODEC_H264) {
      const D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_H264_0082_0 *gop =
         seq->CodecGopSequence.pH264GroupOfPictures;

      if (gop == NULL ||
          seq->CodecGopSequence.DataSize != sizeof(*gop)) {
         enc_cmd_reject(list, "CodecGopSequence.DataSize",
                        seq->CodecGopSequence.DataSize,
                        "the GOP descriptor does not match the H.264 codec");
         return 0;
      }
      cmd->gop.length = gop->GOPLength;
      cmd->gop.p_picture_period = gop->PPicturePeriod;
      cmd->gop.pic_order_cnt_type = gop->pic_order_cnt_type;
      cmd->gop.log2_max_frame_num_minus4 = gop->log2_max_frame_num_minus4;
      cmd->gop.log2_max_poc_lsb_minus4 = gop->log2_max_pic_order_cnt_lsb_minus4;
   } else {
      const D3D12DDI_VIDEO_ENCODER_SEQUENCE_GOP_STRUCTURE_HEVC_0082_0 *gop =
         seq->CodecGopSequence.pHEVCGroupOfPictures;

      if (gop == NULL ||
          seq->CodecGopSequence.DataSize != sizeof(*gop)) {
         enc_cmd_reject(list, "CodecGopSequence.DataSize",
                        seq->CodecGopSequence.DataSize,
                        "the GOP descriptor does not match the HEVC codec");
         return 0;
      }
      cmd->gop.length = gop->GOPLength;
      cmd->gop.p_picture_period = gop->PPicturePeriod;
      cmd->gop.log2_max_poc_lsb_minus4 = gop->log2_max_pic_order_cnt_lsb_minus4;
   }

   /* 码率参数：先拷值，再由 d3d12_video_enc_rc_cfg 换算成编码库的配置并核对
    * （CQP 的三个 QP 在这里核 0～51，执行时按它们编；CBR、VBR 的码率、帧率与
    * QP 范围在那里核）。 */
   cmd->rc.mode = (unsigned)seq->RateControl.Mode;
   cmd->rc.flags = (unsigned)seq->RateControl.Flags;
   cmd->rc.config_bytes = seq->RateControl.ConfigParams.DataSize;
   cmd->rc.frame_rate_numerator = seq->RateControl.TargetFrameRate.Numerator;
   cmd->rc.frame_rate_denominator = seq->RateControl.TargetFrameRate.Denominator;
   if (!d3d12_video_enc_rule_rc_mode(cmd->rc.mode, &err)) {
      enc_cmd_reject_conversion(list, &err,
                                "the rate control mode is not ABSOLUTE_QP_MAP, "
                                "CQP, CBR or VBR");
      return 0;
   }
   switch (cmd->rc.mode) {
   case VENC_D3D12_RC_ABSOLUTE_QP_MAP:
      /* 这一模式没有常数 QP：块 QP 全由 QP 图给。参数描述按
       * d3d12_video_enc_rule_abs_qpmap_params 判（与能力查询同一条规则），
       * 其中的 QualityVsSpeed 不读。 */
      if (!d3d12_video_enc_rule_abs_qpmap_params(
             seq->RateControl.ConfigParams.DataSize,
             seq->RateControl.ConfigParams.pConfiguration_AbsoluteQPMap != NULL)) {
         enc_cmd_reject(list, "RateControl.ConfigParams.DataSize",
                        seq->RateControl.ConfigParams.DataSize,
                        "the absolute QP map parameters are a null pointer, "
                        "0 bytes or the 4-byte _0096 structure with "
                        "QualityVsSpeed");
         return 0;
      }
      break;
   case VENC_D3D12_RC_CQP: {
      const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CQP_0080 *cqp =
         seq->RateControl.ConfigParams.pConfiguration_CQP;

      if (cqp == NULL ||
          seq->RateControl.ConfigParams.DataSize != sizeof(*cqp)) {
         enc_cmd_reject(list, "RateControl.ConfigParams.DataSize",
                        seq->RateControl.ConfigParams.DataSize,
                        "the CQP parameters do not match the CQP mode");
         return 0;
      }
      cmd->rc.cqp_intra = cqp->ConstantQP_FullIntracodedFrame;
      cmd->rc.cqp_inter = cqp->ConstantQP_InterPredictedFrame_PrevRefOnly;
      cmd->rc.cqp_bidir = cqp->ConstantQP_InterPredictedFrame_BiDirectionalRef;
   } break;
   case VENC_D3D12_RC_CBR: {
      const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_CBR_0080 *cbr =
         seq->RateControl.ConfigParams.pConfiguration_CBR;

      if (cbr == NULL ||
          seq->RateControl.ConfigParams.DataSize != sizeof(*cbr)) {
         enc_cmd_reject(list, "RateControl.ConfigParams.DataSize",
                        seq->RateControl.ConfigParams.DataSize,
                        "the CBR parameters do not match the CBR mode");
         return 0;
      }
      cmd->rc.initial_qp = cbr->InitialQP;
      cmd->rc.min_qp = cbr->MinQP;
      cmd->rc.max_qp = cbr->MaxQP;
      cmd->rc.max_frame_bits = cbr->MaxFrameBitSize;
      cmd->rc.target_bit_rate = cbr->TargetBitRate;
      cmd->rc.vbv_capacity = cbr->VBVCapacity;
      cmd->rc.initial_vbv_fullness = cbr->InitialVBVFullness;
   } break;
   case VENC_D3D12_RC_VBR: {
      const D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_VBR_0080 *vbr =
         seq->RateControl.ConfigParams.pConfiguration_VBR;

      if (vbr == NULL ||
          seq->RateControl.ConfigParams.DataSize != sizeof(*vbr)) {
         enc_cmd_reject(list, "RateControl.ConfigParams.DataSize",
                        seq->RateControl.ConfigParams.DataSize,
                        "the VBR parameters do not match the VBR mode");
         return 0;
      }
      cmd->rc.initial_qp = vbr->InitialQP;
      cmd->rc.min_qp = vbr->MinQP;
      cmd->rc.max_qp = vbr->MaxQP;
      cmd->rc.max_frame_bits = vbr->MaxFrameBitSize;
      cmd->rc.target_bit_rate = vbr->TargetAvgBitRate;
      cmd->rc.peak_bit_rate = vbr->PeakBitRate;
      cmd->rc.vbv_capacity = vbr->VBVCapacity;
      cmd->rc.initial_vbv_fullness = vbr->InitialVBVFullness;
   } break;
   default:
      /* 上面 venc_d3d12_rc_mode 已拒绝表外的取值，走不到这里。 */
      enc_cmd_reject(list, "RateControl.Mode", cmd->rc.mode,
                     "the rate control mode is not ABSOLUTE_QP_MAP, CQP, CBR "
                     "or VBR");
      return 0;
   }

   /* 换算成编码库的配置并核对（CQP 与绝对 QP 图不经码率控制：执行时按记录的
    * 常数 QP 或记录里的帧 QP 编）。 */
   {
      VENC_RC_ERROR rc_err;
      unsigned rc_code = d3d12_video_enc_rc_cfg(&cmd->rc, w, h, cmd->gop.length,
                                                &cmd->rc_cfg, &rc_err);

      if (rc_code == D3D12_VIDEO_ENC_RC_CONFIGURED) {
         cmd->rc_enabled = 1u;
      } else if (rc_code == D3D12_VIDEO_ENC_RC_FIXED_QP ||
                 rc_code == D3D12_VIDEO_ENC_RC_QP_MAP_ABS) {
         cmd->rc_enabled = 0u;
      } else {
         enc_cmd_reject_rc(list, rc_code, &rc_err,
                           "the rate control parameters are not usable");
         return 0;
      }
   }
   return 1;
}

/* 把输入、码流、重建帧、参考与元数据五个资源解析进一条记录的资源部分。成功返回 1；
 * 拒绝时置列表错误并返回 0。intra 为真（IDR 与 I 帧）时不要参考。 */
static int
enc_cmd_resources(struct d3d12_video_list *list,
                  const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 *in,
                  const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 *out,
                  struct d3d12_video_enc_cmd *cmd, bool intra)
{
   const struct d3d12_video_enc_heap *heap = cmd->heap;
   const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_DESC_0082_0 *pic = &in->PictureControlDesc;
   struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_video_res_layout layout;
   uint64_t slice;

   /* 输入纹理：不是只供参考资源、格式 NV12、尺寸等于目标分辨率、子资源在范围内。
    * 编码规范（EncodeFrame 的 pInputFrame）写明输入帧是可供管线其他部分使用的
    * 资源，不得带 VIDEO_ENCODE_REFERENCE_ONLY；这一项与格式、尺寸无关，先于它们
    * 核对，原因行写出标志原值。 */
   resource = enc_cmd_resource(in->hDrvInputTexture2D);
   if (!d3d12_resource_is_created(resource)) {
      enc_cmd_reject_resource(list, "input texture", resource, "created", 0u,
                              "the input texture was not created");
      return 0;
   }
   desc = d3d12_resource_desc(resource);
   if (((uint64_t)desc->Flags &
        (uint64_t)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) !=
       0u) {
      enc_cmd_reject_resource(
         list, "input texture", resource, "Flags", (unsigned)desc->Flags,
         "the input frame must not be VIDEO_ENCODE_REFERENCE_ONLY (0x1000)");
      return 0;
   }
   if (!d3d12_video_res_layout_get(resource, &cmd->input_layout)) {
      enc_cmd_reject_resource(list, "input texture", resource, "Format",
                              (unsigned)desc->Format,
                              "the input texture is not a video planar texture");
      return 0;
   }
   if (cmd->input_layout.format != DXGI_FORMAT_NV12 ||
       cmd->input_layout.width != cmd->target_width ||
       cmd->input_layout.height != cmd->target_height) {
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: invalid argument: input texture %p: Format=%u %ux%u, "
         "the encoder target is %ux%u NV12 (format 103), return E_INVALIDARG "
         "(0x80070057)",
         (void *)resource, (unsigned)cmd->input_layout.format,
         cmd->input_layout.width, cmd->input_layout.height, cmd->target_width,
         cmd->target_height);
      return 0;
   }
   if ((uint64_t)in->InputFrameSubresource >= enc_cmd_subresources(desc)) {
      enc_cmd_reject(list, "InputFrameSubresource", in->InputFrameSubresource,
                     "the subresource index is past the texture's subresources");
      return 0;
   }
   cmd->input = in->hDrvInputTexture2D;
   cmd->input_subresource = in->InputFrameSubresource;

   /* 码流缓冲：是缓冲、Offset 按访问对齐、余量不为 0。 */
   resource = enc_cmd_resource(out->CompressedBitstream.hDrvBuffer);
   if (!d3d12_resource_is_created(resource)) {
      enc_cmd_reject_resource(list, "bitstream buffer", resource, "created", 0u,
                              "the bitstream buffer was not created");
      return 0;
   }
   desc = d3d12_resource_desc(resource);
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      enc_cmd_reject_resource(list, "bitstream buffer", resource, "ResourceType",
                              (unsigned)desc->ResourceType,
                              "the compressed bitstream is a buffer, not a texture");
      return 0;
   }
   if (out->CompressedBitstream.Offset % D3D12_VIDEO_ENC_BITSTREAM_ALIGN != 0u) {
      enc_cmd_reject(list, "CompressedBitstream.Offset",
                     out->CompressedBitstream.Offset,
                     "the bitstream offset is a multiple of 8 bytes");
      return 0;
   }
   if (out->CompressedBitstream.Offset >= desc->Width) {
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: invalid argument: CompressedBitstream.Offset=%llu: the "
         "buffer %p is %llu bytes wide, the remaining capacity is 0, return "
         "E_INVALIDARG (0x80070057)",
         (unsigned long long)out->CompressedBitstream.Offset, (void *)resource,
         (unsigned long long)desc->Width);
      return 0;
   }
   cmd->bitstream = out->CompressedBitstream.hDrvBuffer;
   cmd->bitstream_offset = out->CompressedBitstream.Offset;

   /* 重建帧：未置 USED_AS_REFERENCE_PICTURE 的帧允许 pReconstructedPicture 为空
    * （规范 6.1.13，执行时写入堆内临时重建帧区）；传入资源时仍然核对标志与片大小。
    * P 帧的参考表允许 pSubresources 为空（规范 6.1.12：NULL 表示各资源取子资源 0）。 */
   if (out->ReconstructedPicture.hDrvTexture2D.pDrvPrivate == NULL &&
       cmd->used_as_reference == 0u) {
      cmd->recon = out->ReconstructedPicture.hDrvTexture2D;
      cmd->recon_subresource = 0u;
   } else {
      resource = enc_cmd_resource(out->ReconstructedPicture.hDrvTexture2D);
      if (!d3d12_resource_is_created(resource)) {
         enc_cmd_reject_resource(list, "reconstructed picture", resource,
                                 "created", 0u,
                                 "the reconstructed picture was not created");
         return 0;
      }
      desc = d3d12_resource_desc(resource);
      if (((uint64_t)desc->Flags &
           (uint64_t)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) ==
          0u) {
         enc_cmd_reject_resource(
            list, "reconstructed picture", resource, "Flags",
            (unsigned)desc->Flags,
            "the texture is not VIDEO_ENCODE_REFERENCE_ONLY; the driver does "
            "not report readable reconstructed pictures, so the flag stays "
            "mandatory");
         return 0;
      }
      if (!d3d12_video_res_layout_get(resource, &layout)) {
         enc_cmd_reject_resource(
            list, "reconstructed picture", resource, "Format",
            (unsigned)desc->Format,
            "the reconstructed picture is not a video planar texture");
         return 0;
      }
      slice = layout.slice_size;
      if (slice < heap->recon.total_bytes) {
         d3d12_video_list_fail(
            list, E_INVALIDARG,
            "pfnEncodeFrame: invalid argument: reconstructed picture %p: slice "
            "bytes=%llu: the encoder heap %p needs %llu bytes per slice (FBC "
            "header and body, thumbnail and colocated motion vectors), return "
            "E_INVALIDARG (0x80070057)",
            (void *)resource, (unsigned long long)slice, (void *)heap,
            (unsigned long long)heap->recon.total_bytes);
         return 0;
      }
      if ((uint64_t)out->ReconstructedPicture.InputFrameSubresource >=
          enc_cmd_subresources(desc)) {
         enc_cmd_reject(list, "ReconstructedPicture.InputFrameSubresource",
                        out->ReconstructedPicture.InputFrameSubresource,
                        "the subresource index is past the texture's subresources");
         return 0;
      }
      cmd->recon = out->ReconstructedPicture.hDrvTexture2D;
      cmd->recon_subresource = out->ReconstructedPicture.InputFrameSubresource;
   }

   /* P 帧的参考：参考表里由描述符的 ReconstructedPictureResourceIndex 指的那一张，
    * pSubresources 为空时取子资源 0。 */
   if (!intra) {
      const D3D12DDI_VIDEO_ENCODE_REFERENCE_FRAMES_0080 *refs = &pic->ReferenceFrames;
      unsigned index = cmd->ref_resource_index;
      unsigned ref_sub;

      if (refs->NumTexture2Ds == 0u || refs->hDrvTexture2Ds == NULL) {
         enc_cmd_reject(list, "ReferenceFrames.NumTexture2Ds",
                        refs->NumTexture2Ds,
                        "a P frame needs the reference frames table");
         return 0;
      }
      if (index >= refs->NumTexture2Ds) {
         enc_cmd_reject(list, "ReconstructedPictureResourceIndex", index,
                        "the reference descriptor points past the reference frames "
                        "table");
         return 0;
      }
      resource = enc_cmd_resource(refs->hDrvTexture2Ds[index]);
      if (!d3d12_resource_is_created(resource)) {
         enc_cmd_reject_resource(list, "reference texture", resource, "created", 0u,
                                 "the reference texture was not created");
         return 0;
      }
      desc = d3d12_resource_desc(resource);
      if (((uint64_t)desc->Flags &
           (uint64_t)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY) == 0u) {
         enc_cmd_reject_resource(list, "reference texture", resource, "Flags",
                                 (unsigned)desc->Flags,
                                 "the texture is not VIDEO_ENCODE_REFERENCE_ONLY; "
                                 "the references of an encode frame are reconstructed "
                                 "pictures");
         return 0;
      }
      if (!d3d12_video_res_layout_get(resource, &layout)) {
         enc_cmd_reject_resource(list, "reference texture", resource, "Format",
                                 (unsigned)desc->Format,
                                 "the reference texture is not a video planar "
                                 "texture");
         return 0;
      }
      slice = layout.slice_size;
      if (slice < heap->recon.total_bytes) {
         d3d12_video_list_fail(
            list, E_INVALIDARG,
            "pfnEncodeFrame: invalid argument: reference texture %p: slice "
            "bytes=%llu: the encoder heap %p needs %llu bytes per slice, return "
            "E_INVALIDARG (0x80070057)",
            (void *)resource, (unsigned long long)slice, (void *)heap,
            (unsigned long long)heap->recon.total_bytes);
         return 0;
      }
      ref_sub = refs->pSubresources != NULL ? refs->pSubresources[index] : 0u;
      if ((uint64_t)ref_sub >= enc_cmd_subresources(desc)) {
         enc_cmd_reject(list, "ReferenceFrames.pSubresources", ref_sub,
                        "the reference subresource index is past the texture's "
                        "subresources");
         return 0;
      }
      cmd->reference = refs->hDrvTexture2Ds[index];
      cmd->reference_subresource = ref_sub;
   }

   /* 不透明元数据缓冲：是缓冲、Offset 加元数据大小不越过宽度、Offset 按能力
    * 答复报的同一对齐（D3D12_VIDEO_ENC_METADATA_ALIGN）对齐。 */
   resource = enc_cmd_resource(out->HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer);
   if (!d3d12_resource_is_created(resource)) {
      enc_cmd_reject_resource(list, "metadata buffer", resource, "created", 0u,
                              "the opaque metadata buffer was not created");
      return 0;
   }
   desc = d3d12_resource_desc(resource);
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      enc_cmd_reject_resource(list, "metadata buffer", resource, "ResourceType",
                              (unsigned)desc->ResourceType,
                              "the opaque metadata is a buffer, not a texture");
      return 0;
   }
   if (out->HWLayoutEncoderMetadataDrvBuffer.Offset %
          D3D12_VIDEO_ENC_METADATA_ALIGN != 0u) {
      enc_cmd_reject(list, "HWLayoutEncoderMetadataDrvBuffer.Offset",
                     out->HWLayoutEncoderMetadataDrvBuffer.Offset,
                     "the metadata offset is a multiple of 8 bytes");
      return 0;
   }
   if (out->HWLayoutEncoderMetadataDrvBuffer.Offset +
          sizeof(struct d3d12_video_enc_metadata) > desc->Width) {
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: invalid argument: HWLayoutEncoderMetadataDrvBuffer.Offset="
         "%llu: the buffer %p is %llu bytes wide, the metadata is %llu bytes, the "
         "range does not fit, return E_INVALIDARG (0x80070057)",
         (unsigned long long)out->HWLayoutEncoderMetadataDrvBuffer.Offset,
         (void *)resource, (unsigned long long)desc->Width,
         (unsigned long long)sizeof(struct d3d12_video_enc_metadata));
      return 0;
   }
   cmd->metadata = out->HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer;
   cmd->metadata_offset = out->HWLayoutEncoderMetadataDrvBuffer.Offset;
   return 1;
}

/* 在伴随段的命令缓冲里录一次缓冲拷贝。失败时置列表错误并写对象、字节数与后端
 * 返回码；成功返回 1。entry 是录制入口名（pfnEncodeFrame、pfnResolveEncoderOutputMetadata
 * 等），只进日志。 */
static int
enc_record_copy(struct d3d12_video_list *list, const char *entry,
                struct d3d12_device *dev, void *cmdbuf, void *dst,
                uint64_t dst_offset, void *src, uint64_t src_offset,
                uint64_t bytes, const void *src_resource, const void *dst_object,
                const char *what)
{
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_buffer == NULL) {
      d3d12_video_list_fail(list, E_FAIL,
                            "%s: the %s copy is not recorded: this build has no "
                            "command copy backend (dst %p offset %llu, src %p "
                            "offset %llu, %llu bytes, resource %p)",
                            entry, what, dst_object,
                            (unsigned long long)dst_offset, src_resource,
                            (unsigned long long)src_offset,
                            (unsigned long long)bytes, src_resource);
      return 0;
   }
   hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, dst, dst_offset, src,
                                      src_offset, bytes);
   if (FAILED(hr)) {
      d3d12_video_list_fail(list, hr,
                            "%s: the %s copy is not recorded: resource %p, dst "
                            "object %p offset %llu, src offset %llu, %llu bytes, "
                            "backend returned HRESULT 0x%08lx",
                            entry, what, src_resource, dst_object,
                            (unsigned long long)dst_offset,
                            (unsigned long long)src_offset,
                            (unsigned long long)bytes, (unsigned long)hr);
      return 0;
   }
   return 1;
}

/* 输入不能直读时的一段伴随段：把应用 NV12 的两个平面拷进堆内的输入副本面。
 * 源行距与副本面行距相同时每片一段；不同时逐行拷可见的 width 字节，副本面里
 * 越出图像的行保持建块时的零。 */
static int
enc_record_input_copy(struct d3d12_video_list *list,
                      struct d3d12_video_enc_heap *heap,
                      const struct d3d12_video_enc_cmd *cmd)
{
   struct d3d12_resource *src = enc_cmd_resource(cmd->input);
   struct d3d12_heap *src_heap;
   struct d3d12_video_enc_block *dst = &heap->input;
   void *src_buffer;
   void *cmdbuf;
   uint64_t src_pitch = cmd->input_layout.row_pitch;
   uint64_t dst_pitch = heap->input_layout.stride;
   uint64_t luma_rows = cmd->target_height;
   uint64_t chroma_rows = cmd->target_height / 2u;
   uint64_t src_luma, src_chroma, dst_chroma;
   uint64_t row;
   unsigned plane;

   if (src == NULL) {
      d3d12_video_list_fail(list, E_INVALIDARG,
                            "pfnEncodeFrame: the input copy is not recorded: "
                            "resource %p is NULL", (const void *)src);
      return 0;
   }
   src_heap = d3d12_resource_heap(src);
   src_buffer = d3d12_heap_whole_buffer(heap->dev, src_heap);
   if (src_buffer == NULL || dst->buffer == NULL || dst->cpu == NULL) {
      d3d12_video_list_fail(
         list, E_FAIL,
         "pfnEncodeFrame: the input copy is not recorded: resource %p, source "
         "buffer %p, destination buffer %p", (const void *)src, src_buffer,
         dst->buffer);
      return 0;
   }
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return 0;

   /* 源侧与直读路径同一取法：子资源在数组纹理里另占一层，层的起点要加上
    * subresource × array_stride。目的侧是堆内只有一层的输入副本面，不加层偏移。 */
   src_luma = cmd->input_resource_offset +
              (uint64_t)cmd->input_subresource * cmd->input_layout.array_stride +
              cmd->input_layout.plane_offset[0];
   src_chroma = cmd->input_resource_offset +
                (uint64_t)cmd->input_subresource * cmd->input_layout.array_stride +
                cmd->input_layout.plane_offset[1];
   dst_chroma = heap->input_layout.chroma_start;

   if (src_pitch == dst_pitch) {
      if (!enc_record_copy(list, "pfnEncodeFrame", heap->dev, cmdbuf,
                           dst->buffer, 0, src_buffer, src_luma,
                           src_pitch * luma_rows, src, (void *)list,
                           "input luma"))
         return 0;
      if (!enc_record_copy(list, "pfnEncodeFrame", heap->dev, cmdbuf,
                           dst->buffer, dst_chroma, src_buffer, src_chroma,
                           src_pitch * chroma_rows, src, (void *)list,
                           "input chroma"))
         return 0;
      d3d12_log_verbose("pfnEncodeFrame: the input resource %p is copied into "
                        "the encoder heap: luma %llu bytes at offset 0, chroma "
                        "%llu bytes at offset %llu, row pitch %llu",
                        (void *)src,
                        (unsigned long long)(src_pitch * luma_rows),
                        (unsigned long long)(src_pitch * chroma_rows),
                        (unsigned long long)dst_chroma,
                        (unsigned long long)src_pitch);
      return 1;
   }

   for (plane = 0; plane < 2u; ++plane) {
      uint64_t rows = plane == 0u ? luma_rows : chroma_rows;

      for (row = 0; row < rows; ++row) {
         uint64_t src_offset = (plane == 0u ? src_luma : src_chroma) +
                               row * src_pitch;
         uint64_t dst_offset = (plane == 0u ? 0u : dst_chroma) + row * dst_pitch;

         if (!enc_record_copy(list, "pfnEncodeFrame", heap->dev, cmdbuf,
                              dst->buffer, dst_offset, src_buffer, src_offset,
                              cmd->target_width, src, (void *)list,
                              plane == 0u ? "input luma row"
                                          : "input chroma row"))
            return 0;
      }
   }
   d3d12_log_verbose("pfnEncodeFrame: the input resource %p is copied into the "
                     "encoder heap row by row: source pitch %llu, destination "
                     "pitch %llu, width %u, %llu luma rows, %llu chroma rows",
                     (void *)src, (unsigned long long)src_pitch,
                     (unsigned long long)dst_pitch, cmd->target_width,
                     (unsigned long long)luma_rows,
                     (unsigned long long)chroma_rows);
   return 1;
}

/* 元数据的一段伴随段：从录制时取定的暂存槽把一帧的不透明元数据拷到应用的
 * 不透明元数据缓冲。 */
static int
enc_record_metadata_copy(struct d3d12_video_list *list,
                         struct d3d12_video_enc_heap *heap,
                         const struct d3d12_video_enc_cmd *cmd)
{
   struct d3d12_resource *dst = enc_cmd_resource(cmd->metadata);
   void *dst_buffer = NULL;
   uint64_t dst_base = 0;
   void *cmdbuf;

   if (dst == NULL ||
       (dst_buffer = d3d12_resource_backend_buffer(dst, &dst_base)) == NULL) {
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: the metadata copy is not recorded: metadata resource "
         "%p, backend buffer %p", (const void *)dst, dst_buffer);
      return 0;
   }
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return 0;
   if (!enc_record_copy(list, "pfnEncodeFrame", heap->dev, cmdbuf, dst_buffer,
                        dst_base + cmd->metadata_offset, cmd->meta_slot_buffer,
                        cmd->meta_slot_offset,
                        (uint64_t)sizeof(struct d3d12_video_enc_metadata),
                        cmd->metadata.pDrvPrivate, (void *)list,
                        "encoder metadata"))
      return 0;
   d3d12_log_verbose("pfnEncodeFrame: the metadata of slot %u (offset %llu) is "
                     "copied to the metadata resource %p at offset %llu",
                     cmd->meta_slot, (unsigned long long)cmd->meta_slot_offset,
                     cmd->metadata.pDrvPrivate,
                     (unsigned long long)cmd->metadata_offset);
   return 1;
}

/* POC 类型 2 的片拷回：编码核把片写进暂存前半，工作线程把改写到后半的片留在那里，
 * 伴随段在拷元数据之前先把后半拷进应用的码流缓冲。
 *
 * 拷多少字节在录制时定下：伴随段的命令在录制时录进命令缓冲，而改写后的长度要到
 * 编码执行完才知道。因此这里拷的是这一段允许的容量，即"暂存一半"与"应用码流余量"
 * 的较小者，与执行时编码核写前半、改写写后半用的容量是同一个值；有效前缀由元数据
 * 里的字节数给出，读码流的一侧按它截取。
 *
 * 后半的起点是暂存的字节数（两半同大）。拷贝与元数据拷在同一段伴随段里，次序列在
 * 前：主上下文等这一段完成之后才往下走，应用的码流里先有片、再有元数据。 */
static int
enc_record_poc2_copy(struct d3d12_video_list *list,
                     struct d3d12_video_enc_heap *heap,
                     const struct d3d12_video_enc_cmd *cmd)
{
   struct d3d12_resource *dst = enc_cmd_resource(cmd->bitstream);
   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      dst != NULL ? d3d12_resource_desc(dst) : NULL;
   void *dst_buffer = NULL;
   uint64_t dst_base = 0;
   uint64_t remaining, bytes;
   void *cmdbuf;

   if (desc == NULL || heap->poc2.buffer == NULL || heap->poc2.cpu == NULL) {
      d3d12_video_list_fail(
         list, E_FAIL,
         "pfnEncodeFrame: the POC type 2 slice copy is not recorded: bitstream "
         "resource %p, staging block buffer %p, staging block CPU %p",
         (const void *)dst, heap->poc2.buffer, heap->poc2.cpu);
      return 0;
   }
   dst_buffer = d3d12_resource_backend_buffer(dst, &dst_base);
   if (dst_buffer == NULL) {
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: the POC type 2 slice copy is not recorded: bitstream "
         "resource %p has no backend buffer", (const void *)dst);
      return 0;
   }
   remaining = desc->Width - cmd->bitstream_offset;
   bytes = heap->input_layout.face_bytes < remaining
              ? heap->input_layout.face_bytes
              : remaining;
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return 0;
   if (!enc_record_copy(list, "pfnEncodeFrame", heap->dev, cmdbuf, dst_buffer,
                        dst_base + cmd->bitstream_offset, heap->poc2.buffer,
                        heap->input_layout.face_bytes, bytes, (const void *)heap,
                        (void *)list, "POC type 2 slice"))
      return 0;
   d3d12_log_verbose("pfnEncodeFrame: the POC type 2 staging half (offset %llu) "
                     "is copied to the bitstream resource %p at offset %llu, "
                     "%llu bytes of the staging and application capacity; the "
                     "metadata carries the rewritten length",
                     (unsigned long long)heap->input_layout.face_bytes,
                     cmd->bitstream.pDrvPrivate,
                     (unsigned long long)cmd->bitstream_offset,
                     (unsigned long long)bytes);
   return 1;
}

/* POC 类型 2 的片在受谓词管的路径上要拷的字节数：与 enc_record_poc2_copy 同一个
 * 容量（暂存一半与应用码流余量的较小者），但按整字拷，向上取整到 4 的倍数；目的
 * 缓冲的余量放不下多出来的末字时向下取整到字数并写一行原因（末尾 1～3 字节不拷，
 * 只影响受谓词管的一帧：不跳过时视频单元仍然编完这一帧，末尾这几个字节不落在应用
 * 的码流缓冲里；不受谓词管时照原包按字节拷，不经过这里）。算出 0 表示这一帧没有
 * 要拷的片。 */
static int
enc_plan_predicated_poc2(struct d3d12_video_list *list,
                         struct d3d12_video_enc_heap *heap,
                         struct d3d12_video_enc_cmd *cmd)
{
   struct d3d12_resource *dst = enc_cmd_resource(cmd->bitstream);
   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      dst != NULL ? d3d12_resource_desc(dst) : NULL;
   uint64_t remaining, bytes, words;

   cmd->poc2_copy_bytes = 0u;
   if (desc == NULL || heap->poc2.buffer == NULL || heap->poc2.cpu == NULL) {
      d3d12_video_list_fail(
         list, E_FAIL,
         "pfnEncodeFrame: the predicated POC type 2 slice copy is not planned: "
         "bitstream resource %p, staging block buffer %p, staging block CPU %p",
         (const void *)dst, heap->poc2.buffer, heap->poc2.cpu);
      return 0;
   }
   if (cmd->bitstream_offset >= desc->Width)
      return 1;
   remaining = desc->Width - cmd->bitstream_offset;
   bytes = heap->input_layout.face_bytes < remaining
              ? heap->input_layout.face_bytes
              : remaining;
   words = (bytes + 3u) / 4u;
   if (words * 4u > remaining) {
      words = bytes / 4u;
      d3d12_log_once(
         "pfnEncodeFrame", "predicated slice rounding",
         "pfnEncodeFrame: the bitstream resource %p at offset %llu has %llu "
         "byte(s) left and the predicated copy of the POC type 2 slice copies "
         "whole 32-bit words: the last %llu byte(s) do not fit the rounding and "
         "are not copied (this frame is predicated; the unpredicated path copies "
         "the exact byte count)",
         (const void *)dst, (unsigned long long)cmd->bitstream_offset,
         (unsigned long long)remaining,
         (unsigned long long)(bytes - words * 4u));
   }
   cmd->poc2_copy_bytes = words * 4u;
   return 1;
}

/* 本帧的 QP 图核对：码率模式为 ABSOLUTE_QP_MAP 或码率标志含 ENABLE_DELTA_QP 时，
 * 图像控制必须带图（项数等于每 16×16 一项的期望数、指针非空、每一项在范围内）；
 * 通过后把图长、绝对或相对、绝对模式的帧 QP 与八个区的上下限记进记录。两项都不
 * 成立而图像控制带了图时不置错误、图不使用，写一行原因（同一原因只写第一次）。
 * 不通过时置列表错误并写字段与取值：项数写期望与实际，越界写块下标与取值。
 *
 * cmd->qpmap 在这一步暂时记应用侧的指针，追加记录之后改为记录内副本的指针（执行
 * 时不读应用的内存）。成功返回 1；拒绝返回 0。 */
static int
enc_cmd_qpmap(struct d3d12_video_list *list, struct d3d12_video_enc_cmd *cmd,
              unsigned count, const int8_t *values)
{
   struct d3d12_video_enc_qpmap_in qin;
   struct d3d12_video_enc_qpmap_out qout;

   memset(&qin, 0, sizeof qin);
   qin.required = cmd->rc.mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP ||
                  (cmd->rc.flags & D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP) != 0u;
   qin.absolute = cmd->rc.mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP;
   qin.width = cmd->target_width;
   qin.height = cmd->target_height;
   qin.count = count;
   qin.values = values;
   d3d12_video_enc_rule_qpmap(&qin, &qout);

   switch (qout.verdict) {
   case D3D12_VIDEO_ENC_QPMAP_NOT_USED:
      return 1;
   case D3D12_VIDEO_ENC_QPMAP_IGNORED:
      d3d12_log_once(
         "pfnEncodeFrame", "qp map not used",
         "pfnEncodeFrame: encoder %p: QPMapValuesCount=%u is not used: the rate "
         "control mode is %u with Flags=0x%x, and the QP map takes effect only "
         "with ABSOLUTE_QP_MAP (mode 0) or ENABLE_DELTA_QP (0x1); the frame is "
         "encoded without it", (void *)cmd->enc, qout.actual, cmd->rc.mode,
         cmd->rc.flags);
      return 1;
   case D3D12_VIDEO_ENC_QPMAP_REJ_COUNT:
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: invalid argument: encoder %p: %s=%u: the QP map of a "
         "%ux%u frame has ceil(width/16) x ceil(height/16) = %u entries, return "
         "E_INVALIDARG (0x80070057)",
         (void *)cmd->enc, qout.field, qout.actual, cmd->target_width,
         cmd->target_height, qout.expected);
      return 0;
   case D3D12_VIDEO_ENC_QPMAP_REJ_POINTER:
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: invalid argument: encoder %p: %s=NULL: "
         "QPMapValuesCount=%u entries are declared, return E_INVALIDARG "
         "(0x80070057)",
         (void *)cmd->enc, qout.field, qout.actual);
      return 0;
   case D3D12_VIDEO_ENC_QPMAP_REJ_RANGE:
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnEncodeFrame: invalid argument: encoder %p: %s[%u]=%d: the %s QP map "
         "takes %d..%d, return E_INVALIDARG (0x80070057)",
         (void *)cmd->enc, qout.field, qout.index, (int)qout.value,
         qin.absolute ? "absolute" : "relative", (int)qout.allowed_min,
         (int)qout.allowed_max);
      return 0;
   default:
      break;
   }

   d3d12_log_verbose("pfnEncodeFrame: encoder %p: QP map of %u entries (%s), "
                     "values %d..%d, frame QP %u",
                     (void *)cmd->enc, qout.actual,
                     qin.absolute ? "absolute" : "relative", (int)qout.min_value,
                     (int)qout.max_value, qout.frame_qp);

   cmd->qpmap_count = qout.actual;
   cmd->qpmap_absolute = qin.absolute ? 1u : 0u;
   cmd->qpmap_frame_qp = qout.frame_qp;
   cmd->qpmap = values;
   if (cmd->rc_enabled == 0u) {
      /* 固定 QP（常数 QP 与绝对 QP 图）：八个区给足图示的取值范围，否则调整量
       * 被夹回帧 QP。码率控制开时两项为 0，执行取码率出参的上下限。 */
      cmd->qpmap_area_min = (unsigned)VENC_ROI_ABSOLUTE_MIN;
      cmd->qpmap_area_max = (unsigned)VENC_ROI_ABSOLUTE_MAX;
   }
   return 1;
}

void APIENTRY
d3d12_video_enc_record_frame(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOENCODER_0080 hEncoder,
   D3D12DDI_HVIDEOENCODERHEAP_0080 hEncoderHeap,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_INPUT_STREAM_ARGUMENTS_0082_0 *in,
   const D3D12DDI_VIDEO_ENCODER_ENCODEFRAME_OUTPUT_STREAM_ARGUMENTS_0080_2 *out)
{
   const char *entry = "pfnEncodeFrame";
   struct d3d12_video_list *list;
   struct d3d12_video_enc *enc;
   struct d3d12_video_enc_heap *heap;
   struct d3d12_video_enc_cmd cmd;
   struct d3d12_video_enc_cmd *record;
   const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_DESC_0082_0 *pic;
   struct d3d12_video_enc_direct direct;
   struct d3d12_resource *input;
   VENC_D3D12_ERROR err;
   bool intra;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;

   enc = (struct d3d12_video_enc *)hEncoder.pDrvPrivate;
   heap = (struct d3d12_video_enc_heap *)hEncoderHeap.pDrvPrivate;
   if (!d3d12_video_enc_is_created(enc)) {
      enc_cmd_reject(list, "hEncoder", enc != NULL ? enc->magic : 0u,
                     "the encoder was not created (magic mismatch)");
      return;
   }
   if (!d3d12_video_enc_heap_is_created(heap)) {
      enc_cmd_reject(list, "hVideoEncoderHeap", heap != NULL ? heap->magic : 0u,
                     "the encoder heap was not created (magic mismatch)");
      return;
   }
   if (enc->codec != heap->codec) {
      enc_cmd_reject(list, "hVideoEncoderHeap", heap->codec,
                     "the encoder heap codec differs from the encoder codec");
      return;
   }
   if (enc->profile != heap->profile) {
      enc_cmd_reject(list, "EncodeProfile", enc->profile,
                     "the encoder heap profile differs from the encoder profile");
      return;
   }
   if (in == NULL) {
      enc_cmd_reject(list, "pInputStreamArguments", 0u,
                     "the encode input arguments are NULL");
      return;
   }
   if (out == NULL) {
      enc_cmd_reject(list, "pOutputStreamArguments", 0u,
                     "the encode output arguments are NULL");
      return;
   }

   memset(&cmd, 0, sizeof cmd);
   cmd.enc = enc;
   cmd.heap = heap;
   cmd.codec = enc->codec;
   /* 本列表当前有谓词时这一条受谓词管：执行一侧先判定，跳过就不提交，两段拷贝
    * 也不做。 */
   d3d12_video_list_predicate(list, &cmd.predicate);

   if (!enc_cmd_sequence(list, &in->SequenceControlDesc, &cmd))
      return;

   /* 换算：图像控制的编解码数据的形状、两种标准的 PPS 编号与一帧的字段。 */
   pic = &in->PictureControlDesc;
   cmd.picture_flags = (unsigned)pic->Flags;
   cmd.used_as_reference =
      ((unsigned)pic->Flags &
       (unsigned)D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE) !=
         0u
         ? 1u
         : 0u;

   if (cmd.codec == D3D12_VIDEO_ENC_CODEC_H264) {
      const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_0082_0 *p =
         pic->PictureControlCodecData.pH264PicData;
      VENC_D3D12_H264_CONFIG cfg;
      VENC_D3D12_H264_PIC in_pic;

      if (p == NULL) {
         enc_cmd_reject(list, "pPictureControlCodecData", 0u,
                        "the H.264 picture control data pointer is NULL");
         return;
      }
      if (pic->PictureControlCodecData.DataSize != sizeof(*p)) {
         enc_cmd_reject(list, "PictureControlCodecData.DataSize",
                        pic->PictureControlCodecData.DataSize,
                        "the picture control data does not match the H.264 codec");
         return;
      }
      if (!enc_cmd_qpmap(list, &cmd, p->QPMapValuesCount, p->pRateControlQPMap))
         return;
      if (!enc_cmd_check_ref_arrays(
             list, "PictureControlDesc.PictureControlCodecData.pH264PicData",
             p->ReferenceFramesReconPictureDescriptorsCount,
             &pic->ReferenceFrames))
         return;
      cmd.frame_type = (unsigned)p->FrameType;
      cmd.codec_picture_flags = (unsigned)p->Flags;
      cmd.poc = p->PictureOrderCountNumber;
      cmd.frame_num = p->FrameDecodingOrderNumber;
      cmd.idr_pic_id = p->idr_pic_id;
      cmd.list0_count = p->List0ReferenceFramesCount;
      cmd.list1_count = p->List1ReferenceFramesCount;
      cmd.descriptor_count = p->ReferenceFramesReconPictureDescriptorsCount;

      /* 参考列表与描述符的指针：参考由列表的第 0 项在描述符表里取下标；表是主机管
       * 理的 DPB，可以有多项，驱动不保存它，条目数不设上限。帧类型与下标的规则由
       * 换算层的 venc_d3d12_h264_frame 判，这里只核指针。 */
      memset(&in_pic, 0, sizeof in_pic);
      in_pic.FrameType = cmd.frame_type;
      in_pic.Flags = cmd.codec_picture_flags;
      in_pic.UsedAsReference = cmd.used_as_reference;
      in_pic.IdrPicId = p->idr_pic_id;
      in_pic.PictureOrderCountNumber = p->PictureOrderCountNumber;
      in_pic.FrameDecodingOrderNumber = p->FrameDecodingOrderNumber;
      in_pic.TemporalLayerIndex = p->TemporalLayerIndex;
      in_pic.Log2MaxFrameNumMinus4 = cmd.gop.log2_max_frame_num_minus4;
      in_pic.List0ReferenceFramesCount = p->List0ReferenceFramesCount;
      in_pic.List1ReferenceFramesCount = p->List1ReferenceFramesCount;
      in_pic.ReferenceFramesReconPictureDescriptorsCount =
         p->ReferenceFramesReconPictureDescriptorsCount;
      in_pic.AdaptiveRefPicMarkingModeFlag = p->adaptive_ref_pic_marking_mode_flag;
      in_pic.RefPicMarkingOperationsCommandsCount =
         p->RefPicMarkingOperationsCommandsCount;
      in_pic.List0RefPicModificationsCount = p->List0RefPicModificationsCount;
      in_pic.List1RefPicModificationsCount = p->List1RefPicModificationsCount;
      in_pic.AllowLtrRefMark = enc->h264_ltr_on ? 1u : 0u;
      /* QP 图只在用得上时交给编码库：本帧不带图、或带了图而两项都不成立时为 0
       * （库按 QPMapValuesCount 非 0 且与期望不等拒绝，而这一帧按设计仍然编）。 */
      in_pic.QPMapValuesCount = cmd.qpmap_count;
      in_pic.QPMapBlocks =
         d3d12_video_enc_rule_qpmap_blocks(cmd.target_width, cmd.target_height);
      if (p->List0ReferenceFramesCount > 0u) {
         if (p->pList0ReferenceFrames == NULL) {
            enc_cmd_reject(list, "pList0ReferenceFrames",
                           p->List0ReferenceFramesCount,
                           "the list 0 count is not 0 but the array is NULL");
            return;
         }
         in_pic.List0ReferenceFrame = p->pList0ReferenceFrames[0];
      }
      if (p->ReferenceFramesReconPictureDescriptorsCount > 0u) {
         if (p->pReferenceFramesReconPictureDescriptors == NULL) {
            enc_cmd_reject(list, "pReferenceFramesReconPictureDescriptors",
                           p->ReferenceFramesReconPictureDescriptorsCount,
                           "the descriptor count is not 0 but the array is NULL");
            return;
         }
      }
      /* VideoEncodeH264Ltr 打开时把 MMCO、L0 修改与描述符数组交给换算层（规范化后
       * 按值存入 cmd.frame.h264.RefMark，执行侧不读应用指针）；开关关闭时不读这些
       * 指针，交由换算层按原规则拒收，与现状逐位相同。 */
      if (enc->h264_ltr_on) {
         if (p->RefPicMarkingOperationsCommandsCount > 0u &&
             p->pRefPicMarkingOperationsCommands == NULL) {
            enc_cmd_reject(
               list, "pRefPicMarkingOperationsCommands",
               p->RefPicMarkingOperationsCommandsCount,
               "the reference picture marking count is not 0 but the array is NULL");
            return;
         }
         if (p->List0RefPicModificationsCount > 0u &&
             p->pList0RefPicModifications == NULL) {
            enc_cmd_reject(
               list, "pList0RefPicModifications",
               p->List0RefPicModificationsCount,
               "the list 0 modification count is not 0 but the array is NULL");
            return;
         }
         in_pic.Mmco =
            (const VENC_D3D12_H264_MMCO *)p->pRefPicMarkingOperationsCommands;
         in_pic.L0Mods =
            (const VENC_D3D12_H264_MOD *)p->pList0RefPicModifications;
         in_pic.Descs =
            (const VENC_D3D12_H264_DESC *)p->pReferenceFramesReconPictureDescriptors;
      }

      /* 外部参数集：编码器建时核过的配置，按本帧的 GOP 与 PPS 编号改写；HEVC 的
       * 尺寸在每帧的序列控制里，H.264 的尺寸由 ps 的调用方给（这里只用到判定）。 */
      cfg = enc->h264;
      cfg.SubregionLayoutMode = (uint32_t)cmd.subregion_mode;
      cfg.GOPLength = cmd.gop.length;
      cfg.PPicturePeriod = cmd.gop.p_picture_period;
      cfg.PicOrderCntType = cmd.gop.pic_order_cnt_type;
      cfg.Log2MaxFrameNumMinus4 = cmd.gop.log2_max_frame_num_minus4;
      cfg.Log2MaxPocLsbMinus4 = cmd.gop.log2_max_poc_lsb_minus4;
      cfg.PpsId = p->pic_parameter_set_id;
      if (venc_d3d12_h264_ps(&cfg, &cmd.ps.h264, &err) != VENC_D3D12_OK) {
         enc_cmd_reject_conversion(list, &err,
                                   "the encoder library rejects the configuration "
                                   "or the GOP of this frame");
         return;
      }
      if (venc_d3d12_h264_frame(&in_pic, &cmd.frame.h264, &err) != VENC_D3D12_OK) {
         enc_cmd_reject_conversion(list, &err,
                                   "the encoder library rejects the picture "
                                   "control of this frame");
         return;
      }
      if (enc->h264_ltr_on) {
         const VENC_H264_REFMARK *rm = &cmd.frame.h264.RefMark;
         const int ignored_nonref =
            cmd.frame.h264.NonRef != 0u &&
            (p->adaptive_ref_pic_marking_mode_flag != 0u ||
             p->RefPicMarkingOperationsCommandsCount != 0u);
         char mmco_buf[64];
         char mod_buf[32];
         size_t off = 0;
         uint32_t k;
         VENC_D3D12_ERROR ltr_err;
         uint32_t ltr_code;

         /* 本会话（本次建编码器）的长期参考状态：换分辨率重建之后是空的，第一帧必须
          * 是 IDR，MMCO 与 L0 修改只能引用本会话建立过的长期帧索引。核对通过才推进，
          * 请求与本会话的状态对不上时拒绝，不把解码端必然丢掉的片写出去。 */
         AcquireSRWLockExclusive(&enc->lock);
         ltr_code = venc_d3d12_h264_ltr_check(&enc->h264_ltr,
                                              &cmd.frame.h264, &ltr_err);
         if (ltr_code == VENC_D3D12_OK)
            venc_d3d12_h264_ltr_next(&enc->h264_ltr, &cmd.frame.h264);
         ReleaseSRWLockExclusive(&enc->lock);
         if (ltr_code != VENC_D3D12_OK) {
            enc_cmd_reject_conversion(
               list, &ltr_err,
               "the frame does not fit the long term reference state of this "
               "encoder session");
            return;
         }

         /* 开关打开时每一帧一行，包括没有参考标记的非参考帧：L1T2 的 T1 帧是
          * nonref=1、T0 帧是 nonref=0，接收端丢帧时靠这一行分清丢的是哪一层，并
          * 与同一帧的 frame_num、POC、L0 描述符对上。 */
         mmco_buf[0] = '\0';
         for (k = 0u; k < rm->MmcoCount && k < VENC_H264_MAX_MMCO; ++k) {
            int n;

            if (rm->Mmco[k].Op == 3u)
               n = snprintf(mmco_buf + off, sizeof(mmco_buf) - off,
                            "%s%u:%u:%u", k != 0u ? "," : "",
                            rm->Mmco[k].Op, rm->Mmco[k].Param,
                            rm->Mmco[k].LtIdx);
            else
               n = snprintf(mmco_buf + off, sizeof(mmco_buf) - off,
                            "%s%u:%u", k != 0u ? "," : "",
                            rm->Mmco[k].Op, rm->Mmco[k].Param);
            if (n > 0 && (size_t)n < sizeof(mmco_buf) - off)
               off += (size_t)n;
         }
         if (rm->L0Mod.Flag != 0u)
            snprintf(mod_buf, sizeof(mod_buf), "%u:%u", rm->L0Mod.Idc,
                     rm->L0Mod.Num);
         else
            mod_buf[0] = '\0';
         d3d12_log_verbose(
            "pfnEncodeFrame: h264 refmark frame_type=%u nonref=%u "
            "templayer=%u fn=%u poc=%u l0desc=%u adaptive=%u mmco=[%s] "
            "mod=[%s] ltrflag=%u nopp=%u sessfn=%u maxlt=%u ltmask=0x%x%s",
            cmd.frame.h264.FrameType, cmd.frame.h264.NonRef,
            (unsigned)p->TemporalLayerIndex, cmd.frame.h264.FrameNum,
            cmd.frame.h264.Poc, cmd.frame.h264.RefDescriptorIndex, rm->Adaptive,
            mmco_buf, mod_buf, rm->LongTermReferenceFlag,
            rm->NoOutputOfPriorPics, enc->h264_ltr.Frames,
            enc->h264_ltr.MaxLongTermFrameIdxPlus1,
            enc->h264_ltr.Established,
            ignored_nonref ? " (non-reference marking ignored)" : "");
      }
      /* P 帧的参考：库已核过 L0 的下标落在描述符表内，按它取描述符指的资源。帧内
       * 帧（IDR 与 I）不读参考。 */
      intra = venc_frame_is_intra(cmd.frame.h264.FrameType) != 0u;
      if (!intra) {
         cmd.ref_descriptor_index = cmd.frame.h264.RefDescriptorIndex;
         cmd.ref_resource_index =
            p->pReferenceFramesReconPictureDescriptors[cmd.ref_descriptor_index]
               .ReconstructedPictureResourceIndex;
      }
   } else {
      const D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC_0082_0 *p =
         pic->PictureControlCodecData.pHEVCPicData;
      VENC_D3D12_HEVC_CONFIG cfg;
      VENC_D3D12_HEVC_PIC in_pic;

      if (p == NULL) {
         enc_cmd_reject(list, "pPictureControlCodecData", 0u,
                        "the HEVC picture control data pointer is NULL");
         return;
      }
      if (pic->PictureControlCodecData.DataSize != sizeof(*p)) {
         enc_cmd_reject(list, "PictureControlCodecData.DataSize",
                        pic->PictureControlCodecData.DataSize,
                        "the picture control data does not match the HEVC codec");
         return;
      }
      if (!enc_cmd_qpmap(list, &cmd, p->QPMapValuesCount, p->pRateControlQPMap))
         return;
      if (!enc_cmd_check_ref_arrays(
             list, "PictureControlDesc.PictureControlCodecData.pHEVCPicData",
             p->ReferenceFramesReconPictureDescriptorsCount,
             &pic->ReferenceFrames))
         return;
      cmd.frame_type = (unsigned)p->FrameType;
      cmd.codec_picture_flags = (unsigned)p->Flags;
      cmd.poc = p->PictureOrderCountNumber;
      cmd.frame_num = 0u; /* HEVC 没有 frame_num */
      cmd.idr_pic_id = 0u;
      cmd.list0_count = p->List0ReferenceFramesCount;
      cmd.list1_count = p->List1ReferenceFramesCount;
      cmd.descriptor_count = p->ReferenceFramesReconPictureDescriptorsCount;
      /* 库的 HEVC 外部参数集入口固定写 PPS 编号 0，片头的
       * slice_pic_parameter_set_id 因此是 0：应用声明的编号与它不同时码流与参数集
       * 对不上，拒绝。 */
      if (p->slice_pic_parameter_set_id != 0u) {
         enc_cmd_reject(list, "slice_pic_parameter_set_id",
                        p->slice_pic_parameter_set_id,
                        "the encoder library writes picture parameter set 0");
         return;
      }

      memset(&in_pic, 0, sizeof in_pic);
      in_pic.FrameType = cmd.frame_type;
      in_pic.Flags = cmd.codec_picture_flags;
      in_pic.UsedAsReference = cmd.used_as_reference;
      in_pic.PictureOrderCountNumber = p->PictureOrderCountNumber;
      in_pic.TemporalLayerIndex = p->TemporalLayerIndex;
      in_pic.List0ReferenceFramesCount = p->List0ReferenceFramesCount;
      in_pic.List1ReferenceFramesCount = p->List1ReferenceFramesCount;
      in_pic.ReferenceFramesReconPictureDescriptorsCount =
         p->ReferenceFramesReconPictureDescriptorsCount;
      in_pic.List0RefPicModificationsCount = p->List0RefPicModificationsCount;
      in_pic.List1RefPicModificationsCount = p->List1RefPicModificationsCount;
      /* QP 图只在用得上时交给编码库：本帧不带图、或带了图而两项都不成立时为 0
       * （库按 QPMapValuesCount 非 0 且与期望不等拒绝，而这一帧按设计仍然编）。 */
      in_pic.QPMapValuesCount = cmd.qpmap_count;
      in_pic.QPMapBlocks =
         d3d12_video_enc_rule_qpmap_blocks(cmd.target_width, cmd.target_height);
      if (p->List0ReferenceFramesCount > 0u) {
         if (p->pList0ReferenceFrames == NULL) {
            enc_cmd_reject(list, "pList0ReferenceFrames",
                           p->List0ReferenceFramesCount,
                           "the list 0 count is not 0 but the array is NULL");
            return;
         }
         in_pic.List0ReferenceFrame = p->pList0ReferenceFrames[0];
      }
      if (p->ReferenceFramesReconPictureDescriptorsCount > 0u) {
         if (p->pReferenceFramesReconPictureDescriptors == NULL) {
            enc_cmd_reject(list, "pReferenceFramesReconPictureDescriptors",
                           p->ReferenceFramesReconPictureDescriptorsCount,
                           "the descriptor count is not 0 but the array is NULL");
            return;
         }
         /* 参考帧的 POC 由库换进 P 帧的参考集；下标越界的那一种由库按 REF 拒绝，
          * 这里只在表内时读描述符，不另判规则。 */
         if (in_pic.List0ReferenceFrame <
             p->ReferenceFramesReconPictureDescriptorsCount)
            in_pic.RefPictureOrderCountNumber =
               p->pReferenceFramesReconPictureDescriptors[in_pic.List0ReferenceFrame]
                  .PictureOrderCountNumber;
      }

      cfg = enc->hevc;
      cfg.SubregionLayoutMode = (uint32_t)cmd.subregion_mode;
      cfg.GOPLength = cmd.gop.length;
      cfg.PPicturePeriod = cmd.gop.p_picture_period;
      cfg.Log2MaxPocLsbMinus4 = cmd.gop.log2_max_poc_lsb_minus4;
      cfg.Width = cmd.target_width;
      cfg.Height = cmd.target_height;
      /* HEVC 的外部参数集入口按 PPS 编号 0 写（库的换算固定这一项；本驱动一帧
       * 一片、一份 PPS，图像控制的 slice_pic_parameter_set_id 不参与换算）。 */
      if (venc_d3d12_hevc_ps(&cfg, &cmd.ps.hevc, &err) != VENC_D3D12_OK) {
         enc_cmd_reject_conversion(list, &err,
                                   "the encoder library rejects the configuration "
                                   "or the GOP of this frame");
         return;
      }
      if (venc_d3d12_hevc_frame(&in_pic, &cmd.frame.hevc, &err) != VENC_D3D12_OK) {
         enc_cmd_reject_conversion(list, &err,
                                   "the encoder library rejects the picture "
                                   "control of this frame");
         return;
      }
      intra = venc_frame_is_intra(cmd.frame.hevc.FrameType) != 0u;
      if (!intra) {
         cmd.ref_descriptor_index = cmd.frame.hevc.RefDescriptorIndex;
         cmd.ref_resource_index =
            p->pReferenceFramesReconPictureDescriptors[cmd.ref_descriptor_index]
               .ReconstructedPictureResourceIndex;
         cmd.ref_poc = cmd.frame.hevc.RefPoc;
      }
   }

   if (!enc_cmd_resources(list, in, out, &cmd, intra))
      return;

   /* 输入直读的判定：执行时要拷时按记录里的布局换算拷贝区域。 */
   input = enc_cmd_resource(cmd.input);
   cmd.input_resource_offset = d3d12_resource_offset(input);
   cmd.input_map_bytes = d3d12_heap_byte_size(d3d12_resource_heap(input));
   cmd.input_direct = d3d12_video_enc_input_direct_resource(
      enc->codec, enc->profile, cmd.target_width, cmd.target_height,
      &cmd.input_layout, cmd.input_resource_offset, cmd.input_map_bytes, input,
      &direct);

   /* 元数据暂存槽：录制时取定，W 写这一槽，执行后的伴随段从这一槽拷出。 */
   if (!d3d12_video_enc_heap_meta_slot(heap, &cmd.meta_slot, &cmd.meta_slot_cpu,
                                       &cmd.meta_slot_buffer,
                                       &cmd.meta_slot_offset)) {
      enc_cmd_reject(list, "metadata staging", 0u,
                     "the encoder heap has no metadata staging block");
      return;
   }

   /* 记录次序：需要拷输入时先一段伴随段，再编码记录，最后一段拷元数据的伴随段。
    * 执行器把两段伴随段各算一段（等各自的主上下文 P），编码记录进延后段：主上下文
    * 在下一段的 P 之前先等本段的 Q 或 X，因此影子上下文等 P 时输入拷贝已完、
    * 元数据段等 P 时 W 已写完。 */
   if (!cmd.input_direct && !enc_record_input_copy(list, heap, &cmd))
      return;

   /* 受谓词管时两段拷贝不在录制时录：工作线程判定为不跳过之后才拷，空的判定就不
    * 拷。录制时只把 POC 类型 2 的片要拷的字节数（按整字）算进记录。 */
   if (cmd.predicate.active) {
      if (cmd.codec == D3D12_VIDEO_ENC_CODEC_H264 && cmd.ps.h264.PocType == 2u) {
         if (!enc_plan_predicated_poc2(list, heap, &cmd))
            return;
      }
   }

   record = d3d12_video_list_append(list, D3D12_VIDEO_CMD_ENCODE_FRAME,
                                    sizeof(*record) + cmd.qpmap_count);
   if (record == NULL)
      return;
   *record = cmd;
   /* 图在录制时拷进本条记录（36,864 字节以内），执行时不读应用的内存。 */
   if (cmd.qpmap_count != 0u) {
      memcpy((int8_t *)(record + 1), cmd.qpmap, cmd.qpmap_count);
      record->qpmap = (const int8_t *)(record + 1);
   }

   if (cmd.predicate.active) {
      d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p recorded under the "
                        "predication (operation %u, snapshot 0x%llx): the "
                        "metadata and POC type 2 slice copies run on the worker "
                        "queue after the decision, %llu byte(s) of the slice",
                        (void *)enc, (void *)heap, (unsigned)cmd.predicate.op,
                        (unsigned long long)cmd.predicate.value_va,
                        (unsigned long long)cmd.poc2_copy_bytes);
   } else {
      /* H.264 POC 类型 2：编码核写暂存前半、工作线程把改写后的片放后半，伴随段先
       * 把它拷进应用的码流缓冲，再拷元数据（两次拷贝录在同一段伴随段里，次序列
       * 在前）。 */
      if (cmd.codec == D3D12_VIDEO_ENC_CODEC_H264 && cmd.ps.h264.PocType == 2u) {
         if (!enc_record_poc2_copy(list, heap, &cmd))
            return;
      }

      if (!enc_record_metadata_copy(list, heap, &cmd))
         return;
   }

   d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p recorded: codec %u, "
                     "%ux%u, frame type %u, POC %u, frame number %u, reference "
                     "descriptor %u (resource %u), bitstream offset %llu, metadata "
                     "offset %llu, input direct %d, QP map %u entr(ies) %s, frame "
                     "QP %u, area QP %u..%u",
                     (void *)enc, (void *)heap, cmd.codec, cmd.target_width,
                     cmd.target_height, cmd.frame_type, cmd.poc, cmd.frame_num,
                     cmd.ref_descriptor_index, cmd.ref_resource_index,
                     (unsigned long long)cmd.bitstream_offset,
                     (unsigned long long)cmd.metadata_offset,
                     cmd.input_direct ? 1 : 0, cmd.qpmap_count,
                     cmd.qpmap_count == 0u ? "absent"
                                           : (cmd.qpmap_absolute ? "absolute"
                                                                 : "relative"),
                     cmd.qpmap_frame_qp, cmd.qpmap_area_min, cmd.qpmap_area_max);
}

/* ---- 编码元数据的解析 ------------------------------------------------------ */

/* 解析入口的一次拒绝：行首写入口名，字段与取值原样写出，原因写英文。列表出错后
 * 不再接受录制，因此同一原因只写第一次。 */
static void
enc_resolve_reject(struct d3d12_video_list *list, const char *what,
                   const void *object, const char *field, uint64_t value,
                   const char *why)
{
   d3d12_video_list_fail(list, E_INVALIDARG,
                         "pfnResolveEncoderOutputMetadata: invalid argument: "
                         "%s %p: %s=%llu (0x%llx): %s, return E_INVALIDARG "
                         "(0x80070057)",
                         what, object, field, (unsigned long long)value,
                         (unsigned long long)value, why);
}

/* 核对一个要拷元数据的缓冲：是已建出的缓冲、Offset 按访问对齐、Offset 加 bytes
 * 不越过缓冲宽度。what 是入参里的字段名（日志用），bytes 是这一侧要拷的字节数。
 * 成功返回 1 并交出资源、后端视图与资源在堆里的起点；不过时写原因并返回 0。 */
static int
enc_resolve_buffer(struct d3d12_video_list *list, const char *what,
                   D3D12DDI_HRESOURCE handle, uint64_t offset, uint64_t bytes,
                   struct d3d12_resource **out_resource, void **out_buffer,
                   uint64_t *out_base)
{
   struct d3d12_resource *resource = enc_cmd_resource(handle);
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   void *buffer;

   *out_resource = NULL;
   *out_buffer = NULL;
   *out_base = 0;
   if (!d3d12_resource_is_created(resource)) {
      enc_resolve_reject(list, what, resource, "hDrvBuffer",
                         (uint64_t)(uintptr_t)resource,
                         "the buffer was not created");
      return 0;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      enc_resolve_reject(list, what, resource, "ResourceType",
                         desc != NULL ? (unsigned)desc->ResourceType : 0u,
                         "the metadata is a buffer, not a texture");
      return 0;
   }
   if (offset % D3D12_VIDEO_ENC_METADATA_ALIGN != 0u) {
      enc_resolve_reject(list, what, resource, "Offset", offset,
                         "the metadata offset is a multiple of 8 bytes");
      return 0;
   }
   if (offset + bytes > desc->Width) {
      d3d12_video_list_fail(
         list, E_INVALIDARG,
         "pfnResolveEncoderOutputMetadata: invalid argument: %s %p: "
         "Offset=%llu: the buffer is %llu bytes wide, the metadata is %llu "
         "bytes, the range does not fit, return E_INVALIDARG (0x80070057)",
         what, (void *)resource, (unsigned long long)offset,
         (unsigned long long)desc->Width, (unsigned long long)bytes);
      return 0;
   }
   buffer = d3d12_resource_backend_buffer(resource, out_base);
   if (buffer == NULL) {
      enc_resolve_reject(list, what, resource, "backend buffer", 0u,
                         "the buffer has no backend view");
      return 0;
   }
   *out_resource = resource;
   *out_buffer = buffer;
   return 1;
}

void APIENTRY
d3d12_video_enc_record_resolve_metadata(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_INPUT_ARGUMENTS_0080_2 *in,
   const D3D12DDI_VIDEO_ENCODER_RESOLVE_METADATA_OUTPUT_ARGUMENTS_0082_0 *out)
{
   const char *entry = "pfnResolveEncoderOutputMetadata";
   struct d3d12_video_list *list;
   struct d3d12_device *dev;
   struct d3d12_resource *src, *dst;
   struct d3d12_video_enc_resolve_cmd *record;
   struct d3d12_video_predicate_snapshot predicate;
   void *src_buffer, *dst_buffer;
   uint64_t src_base = 0, dst_base = 0;
   uint64_t opaque_offset, readable_offset;
   void *cmdbuf;
   unsigned codec, profile = 0u;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   /* 伴随段的缓冲拷贝要设备上的后端表，设备只记在列表对象里。 */
   dev = d3d12_video_list_device(list);
   if (dev == NULL) {
      d3d12_video_list_fail(list, E_INVALIDARG,
                            "%s: invalid argument: the command list %p has no "
                            "device, the companion copy cannot be recorded, "
                            "return E_INVALIDARG (0x80070057)", entry,
                            (void *)hCommandList.pDrvPrivate);
      return;
   }
   if (in == NULL) {
      d3d12_video_list_fail(list, E_INVALIDARG,
                            "%s: invalid argument: pInputArguments=NULL: the "
                            "resolve needs the input arguments, return "
                            "E_INVALIDARG (0x80070057)", entry);
      return;
   }
   if (out == NULL) {
      d3d12_video_list_fail(list, E_INVALIDARG,
                            "%s: invalid argument: pOutputArguments=NULL: the "
                            "resolve needs the output arguments, return "
                            "E_INVALIDARG (0x80070057)", entry);
      return;
   }

   /* 编码标准：只有 H.264 与 HEVC 有不透明元数据可解析。profile 与分辨率只进
    * 日志：解析只搬字节，与编码时的配置无关。 */
   codec = (unsigned)in->EncoderCodec;
   if (codec != D3D12_VIDEO_ENC_CODEC_H264 &&
       codec != D3D12_VIDEO_ENC_CODEC_HEVC) {
      d3d12_video_list_fail(list, E_INVALIDARG,
                            "%s: invalid argument: EncoderCodec=%u: only H.264 "
                            "(0) and HEVC (1) have an opaque metadata layout to "
                            "resolve, return E_INVALIDARG (0x80070057)", entry,
                            codec);
      return;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_H264 &&
       in->EncoderProfile.DataSize == sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080) &&
       in->EncoderProfile.pH264Profile != NULL)
      profile = (unsigned)*in->EncoderProfile.pH264Profile;
   else if (codec == D3D12_VIDEO_ENC_CODEC_HEVC &&
            in->EncoderProfile.DataSize ==
               sizeof(D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080) &&
            in->EncoderProfile.pHEVCProfile != NULL)
      profile = (unsigned)*in->EncoderProfile.pHEVCProfile;

   opaque_offset = in->HWLayoutEncoderMetadataDrvBuffer.Offset;
   readable_offset = out->ResolvedLayoutEncoderMetadataDrvBuffer.Offset;
   if (!enc_resolve_buffer(list, "HWLayoutEncoderMetadataDrvBuffer",
                           in->HWLayoutEncoderMetadataDrvBuffer.hDrvBuffer,
                           opaque_offset,
                           (uint64_t)sizeof(struct d3d12_video_enc_metadata),
                           &src, &src_buffer, &src_base))
      return;
   if (!enc_resolve_buffer(list, "ResolvedLayoutEncoderMetadataDrvBuffer",
                           out->ResolvedLayoutEncoderMetadataDrvBuffer.hDrvBuffer,
                           readable_offset,
                           D3D12_VIDEO_ENC_METADATA_READABLE_BYTES, &dst,
                           &dst_buffer, &dst_base))
      return;

   /* 拷贝录进伴随段的命令缓冲：执行时主上下文等这一段，应用在提交时已把这条
    * 队列排在编完这一帧的队列之后，因此拷到的是编完的不透明元数据。 */
   d3d12_video_list_predicate(list, &predicate);

   /* 受谓词管时录一条解析记录：96 字节由工作线程在判定之后拷，不录伴随段。 */
   if (predicate.active) {
      record = d3d12_video_list_append(
         list, D3D12_VIDEO_CMD_RESOLVE_ENCODER_METADATA, sizeof(*record));
      if (record == NULL)
         return;
      memset(record, 0, sizeof(*record));
      record->src_va = d3d12_resource_address(src) + opaque_offset;
      record->dst_va = d3d12_resource_address(dst) + readable_offset;
      record->bytes = D3D12_VIDEO_ENC_METADATA_READABLE_BYTES;
      record->predicate = predicate;
      record->src_resource = src;
      record->dst_resource = dst;
      d3d12_log_verbose("%s: codec %u, profile %u, format %u, %ux%u: recorded "
                        "under the predication (operation %u, snapshot 0x%llx): "
                        "%llu bytes copy from the opaque metadata buffer %p at "
                        "offset %llu to the readable buffer %p at offset %llu "
                        "after the decision",
                        entry, codec, profile, (unsigned)in->EncoderInputFormat,
                        in->EncodedPictureEffectiveResolution.Width,
                        in->EncodedPictureEffectiveResolution.Height,
                        (unsigned)predicate.op,
                        (unsigned long long)predicate.value_va,
                        (unsigned long long)D3D12_VIDEO_ENC_METADATA_READABLE_BYTES,
                        (void *)src, (unsigned long long)opaque_offset,
                        (void *)dst, (unsigned long long)readable_offset);
      return;
   }

   {
      bool reused_companion = d3d12_video_list_companion_is_open(list);

      cmdbuf = d3d12_video_list_companion_cmdbuf(list);
      if (cmdbuf == NULL)
         return;
      /* 同一张命令列表上先录 EncodeFrame 再录 ResolveEncoderOutputMetadata（例如
       * Chromium/Edge 的 D3D12VideoEncoderWrapper）时，两者复用同一段伴随命令缓冲；
       * 视频列表的 pfnResourceBarrier 只核对不录命令，这里在解析拷贝前补一条
       * TRANSFER_WRITE → TRANSFER_READ 屏障，保证元数据拷贝写入对随后的解析读取可见。 */
      if (reused_companion && dev->backend != NULL &&
          dev->backend->cmd->cmd_barrier != NULL) {
         HRESULT bhr = dev->backend->cmd->cmd_barrier(
            dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
            D3D12_CMD_ACCESS_TRANSFER_WRITE, D3D12_CMD_STAGE_ALL_TRANSFER,
            D3D12_CMD_ACCESS_TRANSFER_READ);

         if (FAILED(bhr)) {
            d3d12_video_list_fail(
               list, bhr,
               "%s: the transfer barrier before resolving encoder metadata is "
               "not recorded: src %p offset %llu, dst %p offset %llu, backend "
               "returned HRESULT 0x%08lx",
               entry, (void *)src, (unsigned long long)opaque_offset,
               (void *)dst, (unsigned long long)readable_offset,
               (unsigned long)bhr);
            return;
         }
      }
   }
   if (!enc_record_copy(list, entry, dev, cmdbuf, dst_buffer,
                        dst_base + readable_offset, src_buffer,
                        src_base + opaque_offset,
                        D3D12_VIDEO_ENC_METADATA_READABLE_BYTES, src,
                        (void *)list, "resolved encoder metadata"))
      return;

   d3d12_log_verbose("%s: codec %u, profile %u, format %u, %ux%u: %llu bytes "
                     "from the opaque metadata buffer %p at offset %llu to the "
                     "readable buffer %p at offset %llu",
                     entry, codec, profile,
                     (unsigned)in->EncoderInputFormat,
                     in->EncodedPictureEffectiveResolution.Width,
                     in->EncodedPictureEffectiveResolution.Height,
                     (unsigned long long)D3D12_VIDEO_ENC_METADATA_READABLE_BYTES,
                     (void *)src, (unsigned long long)opaque_offset,
                     (void *)dst, (unsigned long long)readable_offset);
}

/* ---- 只读查询 -------------------------------------------------------------- */

bool
d3d12_video_enc_is_created(const struct d3d12_video_enc *enc)
{
   return enc != NULL && enc->magic == D3D12_VIDEO_ENC_MAGIC;
}

bool
d3d12_video_enc_heap_is_created(const struct d3d12_video_enc_heap *heap)
{
   return heap != NULL && heap->magic == D3D12_VIDEO_ENC_HEAP_MAGIC;
}

unsigned
d3d12_video_enc_codec(const struct d3d12_video_enc *enc)
{
   return d3d12_video_enc_is_created(enc) ? enc->codec : 0u;
}

unsigned
d3d12_video_enc_profile(const struct d3d12_video_enc *enc)
{
   return d3d12_video_enc_is_created(enc) ? enc->profile : 0u;
}

const VENC_D3D12_H264_CONFIG *
d3d12_video_enc_h264_config(const struct d3d12_video_enc *enc)
{
   if (!d3d12_video_enc_is_created(enc) ||
       enc->codec != D3D12_VIDEO_ENC_CODEC_H264)
      return NULL;
   return &enc->h264;
}

const VENC_D3D12_HEVC_CONFIG *
d3d12_video_enc_hevc_config(const struct d3d12_video_enc *enc)
{
   if (!d3d12_video_enc_is_created(enc) ||
       enc->codec != D3D12_VIDEO_ENC_CODEC_HEVC)
      return NULL;
   return &enc->hevc;
}

unsigned
d3d12_video_enc_heap_codec(const struct d3d12_video_enc_heap *heap)
{
   return d3d12_video_enc_heap_is_created(heap) ? heap->codec : 0u;
}

unsigned
d3d12_video_enc_heap_profile(const struct d3d12_video_enc_heap *heap)
{
   return d3d12_video_enc_heap_is_created(heap) ? heap->profile : 0u;
}

unsigned
d3d12_video_enc_heap_level(const struct d3d12_video_enc_heap *heap)
{
   return d3d12_video_enc_heap_is_created(heap) ? heap->level : 0u;
}

unsigned
d3d12_video_enc_heap_tier(const struct d3d12_video_enc_heap *heap)
{
   return d3d12_video_enc_heap_is_created(heap) ? heap->tier : 0u;
}

unsigned
d3d12_video_enc_heap_resolution_count(const struct d3d12_video_enc_heap *heap)
{
   return d3d12_video_enc_heap_is_created(heap) ? heap->count : 0u;
}

bool
d3d12_video_enc_heap_resolution(const struct d3d12_video_enc_heap *heap,
                                unsigned index, unsigned *width,
                                unsigned *height)
{
   if (!d3d12_video_enc_heap_is_created(heap) || index >= heap->count)
      return false;
   if (width != NULL)
      *width = heap->resolutions[index].Width;
   if (height != NULL)
      *height = heap->resolutions[index].Height;
   return true;
}

bool
d3d12_video_enc_heap_max_resolution(const struct d3d12_video_enc_heap *heap,
                                    unsigned *width, unsigned *height)
{
   if (!d3d12_video_enc_heap_is_created(heap))
      return false;
   if (width != NULL)
      *width = heap->max_width;
   if (height != NULL)
      *height = heap->max_height;
   return true;
}

const struct d3d12_video_enc_block *
d3d12_video_enc_heap_input_block(const struct d3d12_video_enc_heap *heap)
{
   if (!d3d12_video_enc_heap_is_created(heap))
      return NULL;
   return &heap->input;
}

const struct d3d12_video_enc_block *
d3d12_video_enc_heap_poc2_block(const struct d3d12_video_enc_heap *heap)
{
   if (!d3d12_video_enc_heap_is_created(heap))
      return NULL;
   return &heap->poc2;
}

const struct d3d12_video_enc_block *
d3d12_video_enc_heap_meta_block(const struct d3d12_video_enc_heap *heap)
{
   if (!d3d12_video_enc_heap_is_created(heap))
      return NULL;
   return &heap->meta;
}

const struct d3d12_video_enc_block *
d3d12_video_enc_heap_roi_block(const struct d3d12_video_enc_heap *heap)
{
   if (!d3d12_video_enc_heap_is_created(heap))
      return NULL;
   return &heap->roi;
}

bool
d3d12_video_enc_heap_roi_layout(const struct d3d12_video_enc_heap *heap,
                                struct d3d12_video_enc_roi_layout *out)
{
   if (!d3d12_video_enc_heap_is_created(heap) || out == NULL ||
       heap->roi_layout.slot_bytes == 0u)
      return false;
   *out = heap->roi_layout;
   return true;
}

bool
d3d12_video_enc_heap_roi_acquire(struct d3d12_video_enc_heap *heap,
                                 unsigned *out_slot, void **out_base_cpu,
                                 void **out_qp_cpu, uint64_t *out_base_va32,
                                 uint64_t *out_qp_va32, uint64_t *out_slot_bytes)
{
   const struct d3d12_video_enc_roi_layout *layout;
   unsigned slot = 0;
   int found = 0;
   uint64_t slot_base;

   if (!d3d12_video_enc_heap_is_created(heap) ||
       heap->roi.h_heap.pDrvPrivate == NULL || heap->roi.cpu == NULL ||
       heap->roi.va32 == 0u || heap->roi_layout.slot_bytes == 0u)
      return false;
   layout = &heap->roi_layout;

   /* 同一个堆可能被两条编码队列共用：忙位在锁里改。两槽都忙时等工作线程还槽，
    * 上限按内核的软件超时加余量；超时由调用方按作业失败写元数据。 */
   AcquireSRWLockExclusive(&heap->lock);
   for (;;) {
      for (slot = 0u; slot < D3D12_VIDEO_ENC_ROI_SLOTS; ++slot) {
         if (heap->roi_busy[slot] == 0u) {
            heap->roi_busy[slot] = 1u;
            found = 1;
            break;
         }
      }
      if (found)
         break;
      if (!SleepConditionVariableSRW(&heap->roi_cond, &heap->lock,
                                     D3D12_VIDEO_ENC_ROI_SLOT_WAIT_MS, 0))
         break;
   }
   ReleaseSRWLockExclusive(&heap->lock);
   if (!found)
      return false;

   slot_base = heap->roi.va32 + (uint64_t)slot * layout->slot_bytes;
   if (out_slot != NULL)
      *out_slot = slot;
   if (out_base_cpu != NULL)
      *out_base_cpu = (unsigned char *)heap->roi.cpu +
                      (size_t)slot * (size_t)layout->slot_bytes;
   if (out_qp_cpu != NULL)
      *out_qp_cpu = (unsigned char *)heap->roi.cpu +
                    (size_t)slot * (size_t)layout->slot_bytes +
                    layout->qp_offset;
   if (out_base_va32 != NULL)
      *out_base_va32 = slot_base;
   if (out_qp_va32 != NULL)
      *out_qp_va32 = slot_base + layout->qp_offset;
   if (out_slot_bytes != NULL)
      *out_slot_bytes = layout->slot_bytes;
   return true;
}

void
d3d12_video_enc_heap_roi_release(struct d3d12_video_enc_heap *heap,
                                 unsigned slot)
{
   if (!d3d12_video_enc_heap_is_created(heap) ||
       slot >= D3D12_VIDEO_ENC_ROI_SLOTS)
      return;
   AcquireSRWLockExclusive(&heap->lock);
   heap->roi_busy[slot] = 0u;
   ReleaseSRWLockExclusive(&heap->lock);
   WakeAllConditionVariable(&heap->roi_cond);
}

unsigned
d3d12_video_enc_heap_roi_free(struct d3d12_video_enc_heap *heap)
{
   unsigned slot, free_slots = 0u;

   if (!d3d12_video_enc_heap_is_created(heap))
      return 0u;
   AcquireSRWLockExclusive(&heap->lock);
   for (slot = 0u; slot < D3D12_VIDEO_ENC_ROI_SLOTS; ++slot)
      if (heap->roi_busy[slot] == 0u)
         free_slots++;
   ReleaseSRWLockExclusive(&heap->lock);
   return free_slots;
}

bool
d3d12_video_enc_heap_meta_slot(struct d3d12_video_enc_heap *heap,
                               unsigned *out_slot, void **out_cpu,
                               void **out_buffer, uint64_t *out_offset)
{
   uint32_t slot;

   if (!d3d12_video_enc_heap_is_created(heap) ||
       heap->meta.h_heap.pDrvPrivate == NULL || heap->meta.cpu == NULL ||
       heap->meta.buffer == NULL)
      return false;
   /* 两条列表可能共用同一个堆：槽号在锁里取，取到的槽不会被另一次录制重复。 */
   AcquireSRWLockExclusive(&heap->lock);
   slot = heap->meta_next % D3D12_VIDEO_ENC_META_SLOTS;
   heap->meta_next++;
   ReleaseSRWLockExclusive(&heap->lock);

   if (out_slot != NULL)
      *out_slot = slot;
   if (out_cpu != NULL)
      *out_cpu = (unsigned char *)heap->meta.cpu +
                 (size_t)slot * D3D12_VIDEO_ENC_META_SLOT_BYTES;
   if (out_buffer != NULL)
      *out_buffer = heap->meta.buffer;
   if (out_offset != NULL)
      *out_offset = (uint64_t)slot * D3D12_VIDEO_ENC_META_SLOT_BYTES;
   return true;
}

bool
d3d12_video_enc_heap_scratch_recon_va(const struct d3d12_video_enc_heap *heap,
                                      uint64_t *out_va32)
{
   const uint64_t off =
      (uint64_t)D3D12_VIDEO_ENC_META_SLOTS * D3D12_VIDEO_ENC_META_SLOT_BYTES;

   if (!d3d12_video_enc_heap_is_created(heap) || out_va32 == NULL ||
       heap->meta.h_heap.pDrvPrivate == NULL || heap->meta.va32 == 0u ||
       heap->meta.requested_bytes < off + heap->recon.total_bytes)
      return false;
   *out_va32 = heap->meta.va32 + off;
   return true;
}

bool
d3d12_video_enc_heap_recon_layout(const struct d3d12_video_enc_heap *heap,
                                  struct d3d12_video_enc_recon_layout *out)
{
   if (!d3d12_video_enc_heap_is_created(heap) || out == NULL)
      return false;
   *out = heap->recon;
   return true;
}

bool
d3d12_video_enc_heap_input_layout(const struct d3d12_video_enc_heap *heap,
                                  struct d3d12_video_enc_input_layout *out)
{
   if (!d3d12_video_enc_heap_is_created(heap) || out == NULL)
      return false;
   *out = heap->input_layout;
   return true;
}

bool
d3d12_video_enc_rc_progress(struct d3d12_video_enc *enc, unsigned *frames,
                            unsigned *last_qp)
{
   uint32_t count = 0u, qp = 0u;
   bool configured;

   if (!d3d12_video_enc_is_created(enc))
      return false;
   AcquireSRWLockShared(&enc->lock);
   configured = vcore_enc_rc_progress(&enc->rc, &count, &qp);
   ReleaseSRWLockShared(&enc->lock);
   if (!configured)
      return false;
   if (frames != NULL)
      *frames = count;
   if (last_qp != NULL)
      *last_qp = qp;
   return true;
}

bool
d3d12_video_enc_hevc_ref_check(struct d3d12_video_enc *enc,
                               const VENC_D3D12_HEVC_FRAME *frame,
                               VENC_D3D12_HEVC_DPB *dpb, VENC_D3D12_ERROR *err)
{
   uint32_t code;

   if (!d3d12_video_enc_is_created(enc) || frame == NULL || dpb == NULL ||
       err == NULL)
      return false;
   AcquireSRWLockShared(&enc->lock);
   *dpb = enc->hevc_dpb;
   ReleaseSRWLockShared(&enc->lock);
   code = venc_d3d12_hevc_dpb_check(dpb, frame, err);
   return code == VENC_D3D12_OK;
}

void
d3d12_video_enc_hevc_ref_done(struct d3d12_video_enc *enc,
                              const VENC_D3D12_HEVC_FRAME *frame)
{
   if (!d3d12_video_enc_is_created(enc) || frame == NULL)
      return;
   AcquireSRWLockExclusive(&enc->lock);
   venc_d3d12_hevc_dpb_next(&enc->hevc_dpb, frame);
   ReleaseSRWLockExclusive(&enc->lock);
}

bool
d3d12_video_enc_rc_frame_start(struct d3d12_video_enc *enc,
                               const struct d3d12_video_enc_cmd *cmd, int intra,
                               struct vcore_enc_rc_frame *frame, uint32_t *qp,
                               VENC_RC_ERROR *err)
{
   enum vcore_enc_rc_status status = VCORE_ENC_RC_OK;
   int reconfigured = 0;

   if (!d3d12_video_enc_is_created(enc) || cmd == NULL || frame == NULL ||
       qp == NULL || err == NULL)
      return false;

   AcquireSRWLockExclusive(&enc->lock);
   if (!vcore_enc_rc_configured(&enc->rc) ||
       ((unsigned)cmd->seq_flags &
        (unsigned)D3D12DDI_VIDEO_ENCODER_SEQUENCE_CONTROL_FLAG_0082_0_RATE_CONTROL_CHANGE) !=
          0u ||
       memcmp(&enc->rc_cfg, &cmd->rc_cfg, sizeof(enc->rc_cfg)) != 0) {
      /* 已有模型时是改码率：照 MPP 保留 I 帧附加修正（vcore_enc_rc_configure 走
       * venc_rc_reinit）；被拒时模型不动。 */
      status = vcore_enc_rc_configure(&enc->rc, &cmd->rc_cfg, err);
      if (status == VCORE_ENC_RC_OK) {
         enc->rc_cfg = cmd->rc_cfg;
         reconfigured = 1;
      }
   }
   if (status == VCORE_ENC_RC_OK)
      status = vcore_enc_rc_frame_start(&enc->rc, frame,
                                        intra ? VENC_RC_FRAME_I : VENC_RC_FRAME_P,
                                        err);
   ReleaseSRWLockExclusive(&enc->lock);

   if (status != VCORE_ENC_RC_OK)
      return false;
   if (reconfigured) {
      d3d12_log_verbose("pfnEncodeFrame: encoder %p: the rate control is "
                        "initialized again: mode %u, target %u bit/s, peak %u "
                        "bit/s, %u/%u frames per second, GOP %u",
                        (void *)enc, (unsigned)cmd->rc_cfg.Mode,
                        (unsigned)cmd->rc_cfg.TargetBps,
                        (unsigned)cmd->rc_cfg.PeakBps,
                        (unsigned)cmd->rc_cfg.FpsNum, (unsigned)cmd->rc_cfg.FpsDen,
                        (unsigned)cmd->rc_cfg.GopLen);
   }
   *qp = frame->decision.Qp;
   return true;
}

bool
d3d12_video_enc_rc_reencode(struct d3d12_video_enc *enc,
                            const struct d3d12_video_enc_cmd *cmd,
                            struct vcore_enc_rc_frame *frame,
                            const VENC_RC_RESULT *result, uint32_t *qp,
                            int *reencode, VENC_RC_ERROR *err)
{
   enum vcore_enc_rc_status status;
   uint32_t prev_qp;

   if (reencode != NULL)
      *reencode = 0;
   if (!d3d12_video_enc_is_created(enc) || cmd == NULL || frame == NULL ||
       result == NULL || qp == NULL || reencode == NULL || err == NULL)
      return false;

   prev_qp = frame->decision.Qp;
   AcquireSRWLockExclusive(&enc->lock);
   status = vcore_enc_rc_reencode(&enc->rc, frame, result, err);
   ReleaseSRWLockExclusive(&enc->lock);
   /* REJECTED 与 NOT_STARTED 回假，调用方保留第一遍；LIMIT（本帧已重编过一次）与
    * OK 都不重编。 */
   if (status != VCORE_ENC_RC_OK && status != VCORE_ENC_RC_REENCODE &&
       status != VCORE_ENC_RC_LIMIT)
      return false;

   *qp = frame->decision.Qp;
   *reencode = status == VCORE_ENC_RC_REENCODE ? 1 : 0;
   if (status == VCORE_ENC_RC_REENCODE) {
      d3d12_log_verbose("pfnEncodeFrame: encoder %p heap %p: frame %u overshot "
                        "target (%llu bits vs %lld target bits), re-encoding "
                        "with QP %u -> %u",
                        (void *)enc, (void *)cmd->heap,
                        (unsigned)frame->decision.FrameIndex,
                        (unsigned long long)result->FrameBits,
                        (long long)frame->decision.TargetBits, (unsigned)prev_qp,
                        (unsigned)frame->decision.Qp);
   }
   return true;
}

bool
d3d12_video_enc_rc_frame_end(struct d3d12_video_enc *enc,
                             const struct d3d12_video_enc_cmd *cmd,
                             struct vcore_enc_rc_frame *frame,
                             const VENC_RC_RESULT *result, VENC_RC_ERROR *err)
{
   enum vcore_enc_rc_status status;

   if (!d3d12_video_enc_is_created(enc) || cmd == NULL || frame == NULL ||
       result == NULL || err == NULL)
      return false;
   AcquireSRWLockExclusive(&enc->lock);
   status = vcore_enc_rc_frame_end(&enc->rc, frame, result, 0u, err);
   ReleaseSRWLockExclusive(&enc->lock);
   return status == VCORE_ENC_RC_OK;
}
