/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 编码能力与入参判定的纯函数（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 编码 15 类能力查询（单项查询与综合查询 ENCODER_SUPPORT / ENCODER_SUPPORT1）、
 * 建编码器（pfnCreateVideoEncoder）、建编码器堆（pfnCreateVideoEncoderHeap）与
 * 录制一帧（pfnEncodeFrame）共用本头的同一组原子判定：
 *   - 编码标准与专利开关：类已报出、标准是 H.264 或 HEVC、该标准自己的开关为开；
 *   - profile、level、tier、编解码配置与 GOP：直接调用本前端 d3d12_video_enc_map.h 的
 *     换算入口（venc_d3d12_h264_ps、venc_d3d12_hevc_ps、venc_d3d12_*_level_idc），
 *     不另列档位表、标志位表或 CU/TU 尺寸表；
 *   - 输入格式、帧内刷新、子区域方式与运动估计精度：本头仅定义一份常量与判定；
 *     DPB 容量的常量 MaxDPBCapacity 也定义在本头；
 *   - 输出分辨率：直接调用 d3d12_video_enc_layout.h 的 d3d12_video_enc_input_layout；
 *   - 码率模式与码率参数：模式经 venc_d3d12_rc_mode 判，参数（标志位、结构大小、
 *     CQP 的 0～51 常数 QP、CBR/VBR 的码率与帧率及 QP 界）经本头的
 *     d3d12_video_enc_rule_rc_cfg 统一换算并调 venc_rc_check_config 核对；
 *   - QP 图：d3d12_video_enc_rule_qpmap 按每 16×16 一项核对项数、指针与取值
 *     范围（相对 −51～51、绝对 0～51），交出实际上下界与绝对模式的帧 QP；
 *   - 级别：d3d12_video_enc_rule_level_fits 与 d3d12_video_enc_rule_min_level 按
 *     H.264 与 HEVC 附录 A 的级别限制（帧大小、边长、帧率、码率、DPB）判定，
 *     按级别核对尺寸、帧率与码率的各处都调用这一组；
 *   - 编码器堆描述：d3d12_video_enc_rule_heap 是第 39 类 ENCODER_HEAP_SIZE 与
 *     pfnCreateVideoEncoderHeap 共用的唯一核对（Flags、profile、level、清单项数、
 *     分辨率、级别对尺寸的容纳与堆容量）；
 *   - 综合查询 ENCODER_SUPPORT / ENCODER_SUPPORT1：逐项调用上面的单项判定汇总成
 *     ValidationFlags，全部通过（ValidationFlags == 0）时置 GENERAL_SUPPORT_OK
 *     与码率控制支持位；SuggestedProfile 按请求的配置标志返回相配的档次（H.264
 *     请求自适应 8×8 变换时返回 HIGH，其余返回 MAIN），SuggestedLevel 对分辨率
 *     清单逐项按尺寸、目标帧率、目标码率与 MaxReferenceFramesInDPB 求最低级别，
 *     取最高需求；在本驱动支持的最高级别之内求不出时不置 GENERAL_SUPPORT_OK。
 *     MaxReferenceFramesInDPB 只参与求级别，不判支持（原因见 MaxDPBCapacity
 *     常量处的说明）。
 *
 * 本头为纯 C、仅含静态内联函数，不包含 WDK 的 d3d12umddi.h；本头的枚举取值在
 * d3d12_video_caps.c 与 d3d12_video_enc.c 里用 _Static_assert 与 WDK 头逐项锁住。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_ENC_RULES_H
#define D3D12_VIDEO_ENC_RULES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "d3d12_video_enc_layout.h"
#include "venc_rc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 与 WDK 头逐项锁住的 DDI 取值常量 -------------------------------------- */

/* DXGI_FORMAT_NV12 在 DDI 头的枚举取值（d3d12_video_caps.c 与 d3d12_video_enc.c
 * 编译期断言等于 DXGI_FORMAT_NV12）。 */
#define D3D12_VIDEO_ENC_FORMAT_NV12 103u

/* D3D12DDI_VIDEO_ENCODER_INTRA_REFRESH_MODE_NONE_0080。 */
#define D3D12_VIDEO_ENC_INTRA_REFRESH_NONE 0u

/* 运动估计精度（D3D12DDI_VIDEO_ENCODER_MOTION_ESTIMATION_PRECISION_MODE_0080）：
 * 编码核的运动矢量固定四分之一像素，仅接受 MAXIMUM 与 QUARTER_PIXEL。 */
#define D3D12_VIDEO_ENC_ME_PRECISION_MAXIMUM       0u
#define D3D12_VIDEO_ENC_ME_PRECISION_QUARTER_PIXEL 3u

/* 图像控制支持上限（CODEC_PICTURE_CONTROL_SUPPORT 的五项）：一帧最多一个前向参考，
 * 没有 B 帧。
 *
 * MaxDPBCapacity 存在两种读法：
 *   1. 字面读法（规约 D3D12_Video_Encoding_H264_HEVC.md:1200-1202）：一帧的 L0 与 L1
 *      引用的唯一参考图数上限（1），与 MaxL0ReferencesForP=1 对应；
 *   2. DPB 容量读法（规约 :2937；上游 mesa d3d12_video_screen.cpp；Chromium
 *      d3d12_video_encode_h264_delegate.cc:625-667）：客户端按它定 max_num_ref_frames，
 *      Edge/Chromium 的 SVC（L1T1、L1T2）与手动参考分支都要求 MaxLongTermReferences >= 1
 *      且 MaxDPBCapacity >= 2（1 槽长期参考 + 1 槽 frame_num 间隙，v1 不做需 DPB=3 的 L1T3）。
 *
 * 开关 VideoEncodeH264Ltr 缺省开（d3d12_video_rules.h 的 d3d12_video_h264_ltr_switch_on
 * 判：没有这个值也按开，只有显式写非 1 的 REG_DWORD 才关）：开时仅 H.264 报 LTR=1、
 * DPB=2，HEVC 不变；显式关时 H.264 与 HEVC 均报 LTR=0、DPB=1。硬件每帧仍只读 1 张
 * 参考帧（L0=1），描述符表条目数不限；VEPU580 片头寄存器容纳至多 3 条 MMCO 与 1 条
 * L0 参考列表修改（TRM:19483-19703）。
 * 综合查询仍不以 MaxReferenceFramesInDPB 判支持，每帧的参考数在录制时核对。 */
#define D3D12_VIDEO_ENC_MAX_L0_REFS_FOR_P        1u
#define D3D12_VIDEO_ENC_MAX_L0_REFS_FOR_B        0u
#define D3D12_VIDEO_ENC_MAX_L1_REFS_FOR_B        0u
#define D3D12_VIDEO_ENC_MAX_LTR_REFS             0u
#define D3D12_VIDEO_ENC_MAX_DPB_CAPACITY         1u
#define D3D12_VIDEO_ENC_H264_MAX_LTR_REFS_ON     1u
#define D3D12_VIDEO_ENC_H264_MAX_DPB_CAPACITY_ON 2u
#define D3D12_VIDEO_ENC_H264_MAX_MMCO            3u
#define D3D12_VIDEO_ENC_H264_MAX_L0_MODS         1u

static inline unsigned
d3d12_video_enc_rule_max_ltr_refs(unsigned codec, int enc_h264_ltr_on)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264 && enc_h264_ltr_on)
      return D3D12_VIDEO_ENC_H264_MAX_LTR_REFS_ON;
   return D3D12_VIDEO_ENC_MAX_LTR_REFS;
}

static inline unsigned
d3d12_video_enc_rule_max_dpb_capacity(unsigned codec, int enc_h264_ltr_on)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264 && enc_h264_ltr_on)
      return D3D12_VIDEO_ENC_H264_MAX_DPB_CAPACITY_ON;
   return D3D12_VIDEO_ENC_MAX_DPB_CAPACITY;
}

/* CODEC_CONFIGURATION_SUPPORT 的支持位与掩码：
 * - H.264 出参语义：MAIN 报告 CABAC（0x1）与受限帧内预测（0x40），HIGH 另加自适应
 *   8×8 变换（0x8）；去块方式 0～2（0x7）。
 * - HEVC 入参加出参语义：_0082_0 起接受 SAO（0x8）、非对称运动分割的"支持"
 *   （ASYMETRIC_MOTION_PARTITION_SUPPORT，0x10）与跨片环路滤波关闭（0x80），通过时
 *   把 0x98 写回 SupportFlags。非对称运动分割的"要求"（_REQUIRED，0x20）是一个已知
 *   但不支持的位：规范对它的定义是 "If bit set, asymetric motion partition must be
 *   always enabled"（ext-src/DirectX-Specs/d3d/D3D12_Video_Encoding_H264_HEVC.md
 *   的 998～1000 行），而本驱动的 USE_ASYMETRIC_MOTION_PARTITION 按应用请求取 0 或
 *   1、并不恒开，报这一位就是向调用方声明"恒开"（上游 mesa 会据此强置
 *   amp_enabled_flag = 1）。所以入参带它时按不支持回答（原因 am-required），也不把
 *   它写回。_0080_1 枚举无这些位，仅接受 0。
 * - HEVC 配置结构的标志位：_0082_0 起接受跨片环路滤波关闭（0x1）、SAO（0x4）与
 *   USE_ASYMETRIC_MOTION_PARTITION（0x10），_0080_2 仅含跨片环路滤波关闭（0x1）。
 *
 * 配置带不带 USE_ASYMETRIC_MOTION_PARTITION 都收，硬件的分割方式不变：VEPU580 的
 * 帧间 CU 只用 PART_2Nx2N，PART_2Nx2N 的 part_mode 码字在 amp_enabled_flag 为 0 与
 * 1 时都是 "1"，帧内的 part_mode 与此标志无关（依据见 rockchip/venc/venc_h265.h
 * 的 VENC_H265_EXT_PS）；SPS（含 amp_enabled_flag）由调用方写在码流开头，驱动只
 * 写片 NAL，片头里没有与此标志有关的语法元素。驱动自己从不用非对称划分，因此不
 * 能声明"恒开"，只在应用选择时跟着写 SPS。 */
#define D3D12_VIDEO_ENC_H264_CFG_SUPPORT_MAIN  0x41u
#define D3D12_VIDEO_ENC_H264_CFG_SUPPORT_HIGH  0x49u
#define D3D12_VIDEO_ENC_H264_DEBLOCK_MODES     0x7u
#define D3D12_VIDEO_ENC_HEVC_CFG_SUPPORT_0082  0x98u
#define D3D12_VIDEO_ENC_HEVC_CFG_REQUIRED_0082 0x20u
#define D3D12_VIDEO_ENC_HEVC_CFG_MASK_0082     0x15u
#define D3D12_VIDEO_ENC_HEVC_CFG_MASK_0080     0x1u

/* QPMapRegionPixelsSize（2 的幂，供调用方按块大小取 log2）：两种标准都报 16。
 * H.264 的 QP 项逐宏块（16×16）；HEVC 的 QP 项有 cu8、cu16、cu32、cu64 四级，
 * 本驱动按每 16×16 一块的图生成配置块（编码库 venc_roi.h 的
 * VENC_ROI_BLOCK_PIXELS），报 16 让调用方的图项数与它一一对应。 */
#define D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS 16u
#define D3D12_VIDEO_ENC_QPMAP_REGION_H264 D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS
#define D3D12_VIDEO_ENC_QPMAP_REGION_HEVC D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS

/* QP 图的最大项数：最大分辨率 4096×2304 的图块数（256 × 144），也是录制时拷进
 * 命令记录的字节数上限（每项一个 int8_t）。 */
#define D3D12_VIDEO_ENC_QPMAP_MAX_VALUES 36864u

/* 常数 QP 的上界（0～51）。 */
#define D3D12_VIDEO_ENC_QP_MAX 51u

/* 码率控制缺省的 QP 范围与 I/P 差（MPP 编码工具缺省 10～51、差 2）。 */
#define D3D12_VIDEO_ENC_RC_QP_MIN_DEFAULT      10u
#define D3D12_VIDEO_ENC_RC_QP_DELTA_IP_DEFAULT 2u

/* D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_FLAGS_0080 的位：本驱动在 _0082_0 起报告
 * QP 范围（0x4）、起始 QP（0x8）与逐块 QP 调整（ENABLE_DELTA_QP，0x1）对应的
 * 支持位；_0080_2 版没有前两个支持位，只收 ENABLE_DELTA_QP。其余位（FRAME_ANALYSIS、
 * MAX_FRAME_SIZE、VBV_SIZES、EXTENSION1_SUPPORT、QUALITY_VS_SPEED 及未知位）一律
 * 拒收。 */
#define D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP   0x1u
#define D3D12_VIDEO_ENC_RC_FLAG_QP_RANGE   0x4u
#define D3D12_VIDEO_ENC_RC_FLAG_INITIAL_QP 0x8u
#define D3D12_VIDEO_ENC_RC_FLAGS_ALLOWED_0082                          \
   (D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP | D3D12_VIDEO_ENC_RC_FLAG_QP_RANGE | \
    D3D12_VIDEO_ENC_RC_FLAG_INITIAL_QP)
#define D3D12_VIDEO_ENC_RC_FLAGS_ALLOWED_0080 D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP

/* ENCODER_SUPPORT / ENCODER_SUPPORT1 全部通过时置的 SupportFlags：
 * _0082_0 / _0083_0 / _0096 报 GENERAL_SUPPORT_OK（0x1）、码率重配置（0x2）、
 * 逐块 QP 调整（0x40）、可调 QP 范围（0x100）与起始 QP（0x200）；_0080_2 报前三位
 * （0x43）。 */
#define D3D12_VIDEO_ENC_SUPPORT_OK_0082 0x343u
#define D3D12_VIDEO_ENC_SUPPORT_OK_0080 0x43u

/* 逐块 QP 调整的支持位 RATE_CONTROL_DELTA_QP_AVAILABLE。QP 图不能经运行时交到
 * 驱动时（见 d3d12_video_enc_rule_qpmap_usable），综合查询从上面两值去掉这一位，
 * 即 0x303 与 0x03。 */
#define D3D12_VIDEO_ENC_SUPPORT_DELTA_QP 0x40u

/* QP 图能经 D3D12 运行时交到驱动的最低视频特性版本：
 * D3D12DDI_FEATURE_VERSION_VIDEO_0110_0（41），d3d12_video_caps.c 用静态断言核对。 */
#define D3D12_VIDEO_ENC_QPMAP_MIN_VIDEO_VERSION 41u

/* ABSOLUTE_QP_MAP 的参数结构 D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_ABSOLUTE_QP_MAP_0096
 * 的字节数（只有 UINT QualityVsSpeed），d3d12_video_caps.c 用静态断言核对。 */
#define D3D12_VIDEO_ENC_ABS_QPMAP_PARAMS_BYTES 4u

/* 综合查询的内部判定位：低位与 D3D12DDI_VIDEO_ENCODER_VALIDATION_FLAGS 逐位对齐。
 *   - _0082_0 起没有 PROFILE（0x2）与 LEVEL（0x4）的单独位，折进 CODEC（0x1）；
 *   - _0080_2 没有 GOP（0x800）位（POC 与长度位在该版属配置结构），折进 CONFIG
 *     （0x10）。 */
#define D3D12_VIDEO_ENC_VALID_CODEC          0x00000001u
#define D3D12_VIDEO_ENC_VALID_PROFILE        0x00000002u
#define D3D12_VIDEO_ENC_VALID_LEVEL          0x00000004u
#define D3D12_VIDEO_ENC_VALID_FORMAT         0x00000008u
#define D3D12_VIDEO_ENC_VALID_CONFIG         0x00000010u
#define D3D12_VIDEO_ENC_VALID_RC_MODE        0x00000020u
#define D3D12_VIDEO_ENC_VALID_RC_CONFIG      0x00000040u
#define D3D12_VIDEO_ENC_VALID_INTRA_REFRESH  0x00000080u
#define D3D12_VIDEO_ENC_VALID_SUBREGION_MODE 0x00000100u
#define D3D12_VIDEO_ENC_VALID_RESOLUTION     0x00000200u
#define D3D12_VIDEO_ENC_VALID_GOP            0x00000800u

/* 码率参数换算的结论与拒绝码（供综合查询与录制共用）。 */
#define D3D12_VIDEO_ENC_RC_CONFIGURED 0u   /* CBR、VBR：配置已写入出参 */
#define D3D12_VIDEO_ENC_RC_FIXED_QP   1u   /* CQP：固定 QP，不经码率控制 */
#define D3D12_VIDEO_ENC_RC_QP_MAP_ABS 2u   /* ABSOLUTE_QP_MAP：块 QP 全由图给 */
#define D3D12_VIDEO_ENC_RC_REJ_INPUT  100u /* 出参或入参为空或结构大小不符 */
#define D3D12_VIDEO_ENC_RC_REJ_FLAGS  101u /* 标志包含未报告支持位的项 */
#define D3D12_VIDEO_ENC_RC_REJ_RATE   102u /* 码率超过 32 位 */
#define D3D12_VIDEO_ENC_RC_REJ_CONFIG 103u /* 编码库的 venc_rc_check_config 拒绝 */
#define D3D12_VIDEO_ENC_RC_REJ_MODE   104u /* 码率模式不是 CQP、CBR、VBR、ABSOLUTE_QP_MAP */
#define D3D12_VIDEO_ENC_RC_REJ_QP     105u /* CQP 的常数 QP 超过 51 */

/* ---- 码率参数的公共输入描述 ------------------------------------------------ */

struct d3d12_video_enc_cmd_rc {
   unsigned     mode;         /* D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080 原值 */
   unsigned     flags;        /* 码率控制标志原值 */
   unsigned     config_bytes; /* ConfigParams.DataSize */
   unsigned     cqp_intra;    /* ConstantQP_FullIntracodedFrame */
   unsigned     cqp_inter;    /* ConstantQP_InterPredictedFrame_PrevRefOnly */
   unsigned     cqp_bidir;    /* ConstantQP_InterPredictedFrame_BiDirectionalRef */
   unsigned     initial_qp;
   unsigned     min_qp;
   unsigned     max_qp;
   uint64_t     max_frame_bits;  /* MaxFrameBitSize */
   uint64_t     target_bit_rate; /* CBR 的 TargetBitRate、VBR 的 TargetAvgBitRate */
   uint64_t     peak_bit_rate;   /* VBR 的 PeakBitRate */
   uint64_t     vbv_capacity;
   uint64_t     initial_vbv_fullness;
   unsigned     frame_rate_numerator;
   unsigned     frame_rate_denominator;
};

/* ---- 缺省配置（用于将单项判定传入编码库的同一套 ps 入口） ------------------ */

static inline void
d3d12_video_enc_rule_h264_defaults(VENC_D3D12_H264_CONFIG *cfg,
                                   unsigned profile, unsigned level)
{
   memset(cfg, 0, sizeof(*cfg));
   cfg->Profile = profile;
   cfg->Level = level;
   cfg->SubregionLayoutMode = VENC_D3D12_SUBREGION_FULL_FRAME;
   cfg->PPicturePeriod = 1u;
}

static inline void
d3d12_video_enc_rule_hevc_defaults(VENC_D3D12_HEVC_CONFIG *cfg,
                                   unsigned profile, unsigned level,
                                   unsigned tier)
{
   memset(cfg, 0, sizeof(*cfg));
   cfg->Profile = profile;
   cfg->Level = level;
   cfg->Tier = tier;
   cfg->MinLumaCodingUnitSize = VENC_D3D12_HEVC_CU_8X8;
   cfg->MaxLumaCodingUnitSize = VENC_D3D12_HEVC_CU_64X64;
   cfg->MinLumaTransformUnitSize = VENC_D3D12_HEVC_TU_4X4;
   cfg->MaxLumaTransformUnitSize = VENC_D3D12_HEVC_TU_32X32;
   cfg->MaxTransformHierarchyDepthInter = VENC_H265_MAX_TR_DEPTH;
   cfg->MaxTransformHierarchyDepthIntra = VENC_H265_MAX_TR_DEPTH;
   cfg->SubregionLayoutMode = VENC_D3D12_SUBREGION_FULL_FRAME;
   cfg->PPicturePeriod = 1u;
}

/* ---- 单项原子判定 ---------------------------------------------------------- */

/* 编码标准与开关：通过返回 NULL，不通过返回原因短词（not-reported / switch-off / codec）。 */
static inline const char *
d3d12_video_enc_rule_codec(int encode_reported, int enc_h264_on,
                           int enc_hevc_on, unsigned codec)
{
   if (!encode_reported)
      return "not-reported";
   if (codec == D3D12_VIDEO_ENC_CODEC_H264)
      return enc_h264_on ? NULL : "switch-off";
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC)
      return enc_hevc_on ? NULL : "switch-off";
   return "codec";
}

/* profile 是否支持：直接调换算层（d3d12_video_enc_map.c）的 venc_d3d12_*_ps 判。 */
static inline int
d3d12_video_enc_rule_profile(unsigned codec, int profile,
                             VENC_D3D12_ERROR *err)
{
   if (profile < 0)
      return 0;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      VENC_D3D12_H264_CONFIG cfg;

      d3d12_video_enc_rule_h264_defaults(&cfg, (unsigned)profile,
                                         VENC_D3D12_H264_LEVEL_1);
      return venc_d3d12_h264_ps(&cfg, NULL, err) == VENC_D3D12_OK;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      VENC_D3D12_HEVC_CONFIG cfg;

      d3d12_video_enc_rule_hevc_defaults(&cfg, (unsigned)profile,
                                         VENC_D3D12_HEVC_LEVEL_1,
                                         VENC_D3D12_HEVC_TIER_MAIN);
      return venc_d3d12_hevc_ps(&cfg, NULL, err) == VENC_D3D12_OK;
   }
   return 0;
}

/* level 与 tier 是否支持：直接调编码库的 level_idc 与 hevc_ps 判。 */
static inline int
d3d12_video_enc_rule_level(unsigned codec, unsigned level, unsigned tier,
                           VENC_D3D12_ERROR *err)
{
   uint32_t idc = 0;

   if (codec == D3D12_VIDEO_ENC_CODEC_H264)
      return venc_d3d12_h264_level_idc(level, &idc, err) == VENC_D3D12_OK;
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      VENC_D3D12_HEVC_CONFIG cfg;

      if (venc_d3d12_hevc_level_idc(level, &idc, err) != VENC_D3D12_OK)
         return 0;
      d3d12_video_enc_rule_hevc_defaults(&cfg, VENC_D3D12_HEVC_PROFILE_MAIN,
                                         level, tier);
      return venc_d3d12_hevc_ps(&cfg, NULL, err) == VENC_D3D12_OK;
   }
   return 0;
}

/* 输入格式：仅接受 NV12。 */
static inline int
d3d12_video_enc_rule_input_format(unsigned format)
{
   return format == D3D12_VIDEO_ENC_FORMAT_NV12;
}

/* 帧内刷新：仅接受 NONE。 */
static inline int
d3d12_video_enc_rule_intra_refresh(unsigned mode)
{
   return mode == D3D12_VIDEO_ENC_INTRA_REFRESH_NONE;
}

/* 子区域方式：仅接受 FULL_FRAME。 */
static inline int
d3d12_video_enc_rule_subregion_mode(unsigned mode)
{
   return mode == (unsigned)VENC_D3D12_SUBREGION_FULL_FRAME;
}

/* 运动估计精度：仅接受 MAXIMUM 与 QUARTER_PIXEL。 */
static inline int
d3d12_video_enc_rule_me_precision(unsigned mode)
{
   return mode == D3D12_VIDEO_ENC_ME_PRECISION_MAXIMUM ||
          mode == D3D12_VIDEO_ENC_ME_PRECISION_QUARTER_PIXEL;
}

/* 码率控制模式：直接调 venc_d3d12_rc_mode 判（CQP、CBR、VBR）。 */
static inline int
d3d12_video_enc_rule_rc_mode(unsigned mode, VENC_D3D12_ERROR *err)
{
   uint32_t out = 0;

   return venc_d3d12_rc_mode(mode, &out, err) == VENC_D3D12_OK;
}

/* QP 图（码率模式 ABSOLUTE_QP_MAP 与码率标志 ENABLE_DELTA_QP）能否经 D3D12 运行时
 * 交到驱动。运行时在录制 EncodeFrame 之前按 ENCODER_SUPPORT2 核对这一帧：码率模式
 * 是 ABSOLUTE_QP_MAP 或标志含 ENABLE_DELTA_QP 时置 QPMap.Enabled。协商的视频特性
 * 版本低于 0110_0（41）时，运行时不问驱动，对 Enabled 的输入图一律判不支持，这一帧
 * 不录，关命令表时返回错误。所以版本低于 41 时本驱动不报告 QP 图：第 36 类对
 * ABSOLUTE_QP_MAP 回不支持；综合查询不置 RATE_CONTROL_DELTA_QP_AVAILABLE，
 * ABSOLUTE_QP_MAP 判码率模式不支持，ENABLE_DELTA_QP 判码率配置不支持。
 * video_version 为 0 表示设备没有启用记录（只出现在没有经过运行时的假设备上；运行时
 * 在第一次视频能力查询之前启用视频特性），按本驱动可报的最新版本回答，即报告。 */
static inline int
d3d12_video_enc_rule_qpmap_usable(unsigned video_version)
{
   return video_version == 0u ||
          video_version >= D3D12_VIDEO_ENC_QPMAP_MIN_VIDEO_VERSION;
}

/* ABSOLUTE_QP_MAP 的参数描述：本驱动不读其中的 QualityVsSpeed（只报 0 档）。运行时
 * 把 API 的码率参数转成 DDI 时照抄 DataSize，指针只在码率标志含
 * ENABLE_EXTENSION1_SUPPORT（0x40）时照抄，否则传空指针，所以 DataSize 为 4、指针为
 * 空是合法输入。收：指针为空（DataSize 任意）、DataSize 为 0，或 DataSize 等于参数
 * 结构的大小；拒：指针非空而 DataSize 是其他值。 */
static inline int
d3d12_video_enc_rule_abs_qpmap_params(unsigned data_size, int has_pointer)
{
   return !has_pointer || data_size == 0u ||
          data_size == D3D12_VIDEO_ENC_ABS_QPMAP_PARAMS_BYTES;
}

/* 单个分辨率：直接调 d3d12_video_enc_input_layout（与堆布局、建堆核对同一入口）。
 * 未传入或尚未通过核对的 profile 取该标准的主档（MAIN），布局对宽高与偶数、
 * 256 对齐行距的检查与档次无关。 */
static inline int
d3d12_video_enc_rule_resolution(unsigned codec, int profile, unsigned width,
                                unsigned height)
{
   struct d3d12_video_enc_input_layout probe;
   unsigned layout_prof;

   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      layout_prof = profile == (int)VENC_D3D12_H264_PROFILE_HIGH
                       ? (unsigned)VENC_D3D12_H264_PROFILE_HIGH
                       : (unsigned)VENC_D3D12_H264_PROFILE_MAIN;
   } else if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      layout_prof = (unsigned)VENC_D3D12_HEVC_PROFILE_MAIN;
   } else {
      return 0;
   }
   return d3d12_video_enc_input_layout(codec, layout_prof, width, height,
                                       &probe) == 0;
}

/* 请求配置对应的 SuggestedProfile：
 *   - HEVC 仅支持 MAIN（0）；
 *   - H.264 请求自适应 8×8 变换时返回 HIGH（1，规范要求 8×8 变换仅属 High 档）；
 *     未请求时，若调用方传入合法的 TargetProfile（_0080_2 版）则保留该档，否则返回
 *     MAIN（0）。 */
static inline unsigned
d3d12_video_enc_rule_suggested_profile(unsigned codec, int target_profile_ok,
                                       int target_profile,
                                       unsigned h264_config_flags)
{
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if ((h264_config_flags &
           (unsigned)VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM) != 0u)
         return (unsigned)VENC_D3D12_H264_PROFILE_HIGH;
      if (target_profile_ok &&
          target_profile == (int)VENC_D3D12_H264_PROFILE_HIGH)
         return (unsigned)VENC_D3D12_H264_PROFILE_HIGH;
      return (unsigned)VENC_D3D12_H264_PROFILE_MAIN;
   }
   return (unsigned)VENC_D3D12_HEVC_PROFILE_MAIN;
}

/* H.264 编解码配置的核对：直接调 venc_d3d12_h264_ps。没有 TargetProfile 的查询
 * （_0082_0 起的 SUPPORT / SUPPORT1）传入相配的 SuggestedProfile。 */
static inline int
d3d12_video_enc_rule_h264_config(unsigned profile, unsigned flags,
                                 unsigned direct_mode, unsigned deblock_mode,
                                 VENC_D3D12_ERROR *err)
{
   VENC_D3D12_H264_CONFIG cfg;

   d3d12_video_enc_rule_h264_defaults(&cfg, profile, VENC_D3D12_H264_LEVEL_1);
   cfg.ConfigurationFlags = flags;
   cfg.DirectModeConfig = direct_mode;
   cfg.DisableDeblockingFilterConfig = deblock_mode;
   return venc_d3d12_h264_ps(&cfg, NULL, err) == VENC_D3D12_OK;
}

/* HEVC 编解码配置的核对：先核本版本允许的标志掩码（_0080_2 仅接受 0x1，_0082_0 起
 * 接受 0x15），再调 venc_d3d12_hevc_ps 核 CU/TU 尺寸与两个变换层次深度。 */
static inline int
d3d12_video_enc_rule_hevc_config(unsigned profile, unsigned flags,
                                 unsigned flag_mask, unsigned min_cu,
                                 unsigned max_cu, unsigned min_tu,
                                 unsigned max_tu, unsigned depth_inter,
                                 unsigned depth_intra, VENC_D3D12_ERROR *err)
{
   VENC_D3D12_HEVC_CONFIG cfg;

   if ((flags & ~flag_mask) != 0u) {
      if (err != NULL) {
         err->Code = VENC_D3D12_REJ_FLAG;
         err->Field = "ConfigurationFlags";
         err->Value = flags;
      }
      return 0;
   }
   d3d12_video_enc_rule_hevc_defaults(&cfg, profile, VENC_D3D12_HEVC_LEVEL_1,
                                      VENC_D3D12_HEVC_TIER_MAIN);
   cfg.ConfigurationFlags = flags;
   cfg.MinLumaCodingUnitSize = min_cu;
   cfg.MaxLumaCodingUnitSize = max_cu;
   cfg.MinLumaTransformUnitSize = min_tu;
   cfg.MaxLumaTransformUnitSize = max_tu;
   cfg.MaxTransformHierarchyDepthInter = depth_inter;
   cfg.MaxTransformHierarchyDepthIntra = depth_intra;
   return venc_d3d12_hevc_ps(&cfg, NULL, err) == VENC_D3D12_OK;
}

/* H.264 GOP 的核对：直接调 venc_d3d12_h264_ps。 */
static inline int
d3d12_video_enc_rule_h264_gop(unsigned gop_length, unsigned p_period,
                              unsigned poc_type, unsigned log2_fn_m4,
                              unsigned log2_poc_m4, VENC_D3D12_ERROR *err)
{
   VENC_D3D12_H264_CONFIG cfg;

   d3d12_video_enc_rule_h264_defaults(&cfg, VENC_D3D12_H264_PROFILE_MAIN,
                                      VENC_D3D12_H264_LEVEL_1);
   cfg.GOPLength = gop_length;
   cfg.PPicturePeriod = p_period;
   cfg.PicOrderCntType = poc_type;
   cfg.Log2MaxFrameNumMinus4 = log2_fn_m4;
   cfg.Log2MaxPocLsbMinus4 = log2_poc_m4;
   return venc_d3d12_h264_ps(&cfg, NULL, err) == VENC_D3D12_OK;
}

/* HEVC GOP 的核对：直接调 venc_d3d12_hevc_ps。 */
static inline int
d3d12_video_enc_rule_hevc_gop(unsigned gop_length, unsigned p_period,
                              unsigned log2_poc_m4, VENC_D3D12_ERROR *err)
{
   VENC_D3D12_HEVC_CONFIG cfg;

   d3d12_video_enc_rule_hevc_defaults(&cfg, VENC_D3D12_HEVC_PROFILE_MAIN,
                                      VENC_D3D12_HEVC_LEVEL_1,
                                      VENC_D3D12_HEVC_TIER_MAIN);
   cfg.GOPLength = gop_length;
   cfg.PPicturePeriod = p_period;
   cfg.Log2MaxPocLsbMinus4 = log2_poc_m4;
   return venc_d3d12_hevc_ps(&cfg, NULL, err) == VENC_D3D12_OK;
}

static inline unsigned
d3d12_video_enc_rc_reject(VENC_RC_ERROR *err, unsigned code, const char *field,
                          uint64_t value)
{
   if (err != NULL) {
      err->Code = (uint32_t)code;
      err->Field = field;
      err->Value = value;
   }
   return code;
}

/* 码率参数的统一换算与核对（综合查询与录制共用）：
 * allowed_flags 是当前版本支持位覆盖的码率标志掩码（_0082_0 起为 DELTA_QP |
 * QP_RANGE | INITIAL_QP，_0080_2 为 DELTA_QP）。ABSOLUTE_QP_MAP 没有常数 QP，
 * 块 QP 全由 QP 图给，返回 QP_MAP_ABS；CQP 核对三个常数 QP 均不超过 51；CBR / VBR
 * 换算成 VENC_RC_CFG 并经 venc_rc_check_config 核对。 */
static inline unsigned
d3d12_video_enc_rule_rc_cfg(const struct d3d12_video_enc_cmd_rc *rc,
                            unsigned allowed_flags, unsigned width,
                            unsigned height, unsigned gop_length,
                            VENC_RC_CFG *out, VENC_RC_ERROR *err)
{
   VENC_RC_CFG cfg;
   uint32_t code;

   if (err != NULL) {
      err->Code = VENC_RC_OK;
      err->Field = NULL;
      err->Value = 0;
   }
   if (rc == NULL || out == NULL)
      return d3d12_video_enc_rc_reject(err, D3D12_VIDEO_ENC_RC_REJ_INPUT,
                                       "cfg", 0u);
   if (!d3d12_video_enc_rule_rc_mode(rc->mode, NULL))
      return d3d12_video_enc_rc_reject(err, D3D12_VIDEO_ENC_RC_REJ_MODE,
                                       "RateControl.Mode", rc->mode);
   if ((rc->flags & ~allowed_flags) != 0u)
      return d3d12_video_enc_rc_reject(err, D3D12_VIDEO_ENC_RC_REJ_FLAGS,
                                       "RateControl.Flags", rc->flags);

   if (rc->mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP)
      return D3D12_VIDEO_ENC_RC_QP_MAP_ABS;

   if (rc->mode == VENC_D3D12_RC_CQP) {
      if (rc->cqp_intra > D3D12_VIDEO_ENC_QP_MAX)
         return d3d12_video_enc_rc_reject(
            err, D3D12_VIDEO_ENC_RC_REJ_QP,
            "ConstantQP_FullIntracodedFrame", rc->cqp_intra);
      if (rc->cqp_inter > D3D12_VIDEO_ENC_QP_MAX)
         return d3d12_video_enc_rc_reject(
            err, D3D12_VIDEO_ENC_RC_REJ_QP,
            "ConstantQP_InterPredictedFrame_PrevRefOnly", rc->cqp_inter);
      if (rc->cqp_bidir > D3D12_VIDEO_ENC_QP_MAX)
         return d3d12_video_enc_rc_reject(
            err, D3D12_VIDEO_ENC_RC_REJ_QP,
            "ConstantQP_InterPredictedFrame_BiDirectionalRef", rc->cqp_bidir);
      return D3D12_VIDEO_ENC_RC_FIXED_QP;
   }

   if (rc->target_bit_rate > 0xFFFFFFFFull)
      return d3d12_video_enc_rc_reject(
         err, D3D12_VIDEO_ENC_RC_REJ_RATE,
         rc->mode == VENC_D3D12_RC_VBR
            ? "RateControl.ConfigParams.pConfiguration_VBR->TargetAvgBitRate"
            : "RateControl.ConfigParams.pConfiguration_CBR->TargetBitRate",
         rc->target_bit_rate);
   if (rc->mode == VENC_D3D12_RC_VBR && rc->peak_bit_rate > 0xFFFFFFFFull)
      return d3d12_video_enc_rc_reject(
         err, D3D12_VIDEO_ENC_RC_REJ_RATE,
         "RateControl.ConfigParams.pConfiguration_VBR->PeakBitRate",
         rc->peak_bit_rate);

   if ((rc->flags & D3D12_VIDEO_ENC_RC_FLAG_INITIAL_QP) != 0u &&
       rc->initial_qp > VENC_RC_QP_MAX) {
      if (err != NULL) {
         err->Code = VENC_RC_REJ_QP;
         err->Field =
            rc->mode == VENC_D3D12_RC_VBR
               ? "RateControl.ConfigParams.pConfiguration_VBR->InitialQP"
               : "RateControl.ConfigParams.pConfiguration_CBR->InitialQP";
         err->Value = rc->initial_qp;
      }
      return D3D12_VIDEO_ENC_RC_REJ_CONFIG;
   }

   memset(&cfg, 0, sizeof(cfg));
   cfg.Mode = rc->mode == VENC_D3D12_RC_VBR ? VENC_RC_MODE_PEAK_VBR
                                            : VENC_RC_MODE_CBR;
   cfg.TargetBps = (uint32_t)rc->target_bit_rate;
   cfg.PeakBps = rc->mode == VENC_D3D12_RC_VBR ? (uint32_t)rc->peak_bit_rate
                                               : 0u;
   cfg.FpsNum = rc->frame_rate_numerator;
   cfg.FpsDen = rc->frame_rate_denominator;
   cfg.GopLen = gop_length;
   cfg.QpInit = (rc->flags & D3D12_VIDEO_ENC_RC_FLAG_INITIAL_QP) != 0u
                   ? (int32_t)rc->initial_qp
                   : (int32_t)VENC_RC_QP_AUTO;
   if ((rc->flags & D3D12_VIDEO_ENC_RC_FLAG_QP_RANGE) != 0u) {
      cfg.QpMinI = rc->min_qp;
      cfg.QpMaxI = rc->max_qp;
      cfg.QpMinP = rc->min_qp;
      cfg.QpMaxP = rc->max_qp;
   } else {
      cfg.QpMinI = D3D12_VIDEO_ENC_RC_QP_MIN_DEFAULT;
      cfg.QpMaxI = VENC_RC_QP_MAX;
      cfg.QpMinP = D3D12_VIDEO_ENC_RC_QP_MIN_DEFAULT;
      cfg.QpMaxP = VENC_RC_QP_MAX;
   }
   cfg.QpDeltaIp = D3D12_VIDEO_ENC_RC_QP_DELTA_IP_DEFAULT;
   cfg.Width = width;
   cfg.Height = height;

   code = venc_rc_check_config(&cfg, err);
   if (code != VENC_RC_OK)
      return D3D12_VIDEO_ENC_RC_REJ_CONFIG;
   *out = cfg;
   return D3D12_VIDEO_ENC_RC_CONFIGURED;
}

/* ---- QP 图（录制时） ------------------------------------------------------- */

/* 图的期望项数：ceil(width / 16) × ceil(height / 16)，宽高是本帧的编码分辨率
 * （与方法无关，两种标准同一取法）。 */
static inline unsigned
d3d12_video_enc_rule_qpmap_blocks(unsigned width, unsigned height)
{
   return ((width + D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS - 1u) /
           D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS) *
          ((height + D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS - 1u) /
           D3D12_VIDEO_ENC_QPMAP_BLOCK_PIXELS);
}

/* QP 图核对的结论。 */
#define D3D12_VIDEO_ENC_QPMAP_NOT_USED 0u /* 本帧不带图 */
#define D3D12_VIDEO_ENC_QPMAP_USED     1u /* 带图且使用 */
#define D3D12_VIDEO_ENC_QPMAP_IGNORED  2u /* 带图但本帧不使用，不置错误 */
#define D3D12_VIDEO_ENC_QPMAP_REJ_COUNT   3u /* 项数不等于期望 */
#define D3D12_VIDEO_ENC_QPMAP_REJ_POINTER 4u /* 项数对但指针为空 */
#define D3D12_VIDEO_ENC_QPMAP_REJ_RANGE   5u /* 某一项超出取值范围 */

struct d3d12_video_enc_qpmap_in {
   int           required; /* 1 = 本帧要求带图：ABSOLUTE_QP_MAP 或 ENABLE_DELTA_QP */
   int           absolute; /* 1 = 绝对 QP 图（块 QP 就是图值） */
   unsigned      width;    /* 本帧的编码分辨率 */
   unsigned      height;
   unsigned      count;    /* 图像控制的 QPMapValuesCount */
   const int8_t *values;   /* 图像控制的 pRateControlQPMap */
};

struct d3d12_video_enc_qpmap_out {
   unsigned     verdict;   /* D3D12_VIDEO_ENC_QPMAP_* */
   const char  *field;     /* 拒绝的字段名，取 D3D12 结构的字段名 */
   unsigned     expected;  /* REJ_COUNT：期望项数 */
   unsigned     actual;    /* REJ_COUNT：实际的 QPMapValuesCount */
   unsigned     index;     /* REJ_RANGE：越界项的下标（y × 列数 + x） */
   int32_t      value;     /* REJ_RANGE：越界项的取值 */
   int32_t      allowed_min; /* REJ_RANGE：取值范围 */
   int32_t      allowed_max;
   int32_t      min_value; /* USED：图内取值的上下界 */
   int32_t      max_value;
   uint32_t     frame_qp;  /* USED 且绝对：全部取值的四舍五入均值 */
};

/* QP 图的核对：按录制时的判定次序
 *   1. 本帧要求带图（ABSOLUTE_QP_MAP 或含 ENABLE_DELTA_QP）时，项数须等于期望、
 *      指针须非空，否则置列表错误；
 *   2. 逐项核对取值范围：相对 −51～51，绝对 0～51；
 *   3. 本帧不要求带图而图像控制带了图时不置错误，图不使用。
 * 用得上的图交出实际取值的上下界；绝对模式另交出帧 QP（全部取值的四舍五入均值，
 * 片头与 0x0300 用它，块 QP 由配置块决定）。 */
static inline void
d3d12_video_enc_rule_qpmap(const struct d3d12_video_enc_qpmap_in *in,
                           struct d3d12_video_enc_qpmap_out *out)
{
   const unsigned expected =
      d3d12_video_enc_rule_qpmap_blocks(in->width, in->height);
   const int32_t allowed_min =
      in->absolute ? VENC_ROI_ABSOLUTE_MIN : VENC_ROI_RELATIVE_MIN;
   const int32_t allowed_max =
      in->absolute ? VENC_ROI_ABSOLUTE_MAX : VENC_ROI_RELATIVE_MAX;
   uint64_t sum = 0u;
   unsigned i;

   memset(out, 0, sizeof(*out));
   out->expected = expected;
   out->actual = in->count;
   out->allowed_min = allowed_min;
   out->allowed_max = allowed_max;

   if (!in->required) {
      out->verdict =
         in->count != 0u ? D3D12_VIDEO_ENC_QPMAP_IGNORED
                         : D3D12_VIDEO_ENC_QPMAP_NOT_USED;
      return;
   }
   if (in->count != expected) {
      out->verdict = D3D12_VIDEO_ENC_QPMAP_REJ_COUNT;
      out->field = "QPMapValuesCount";
      return;
   }
   if (in->values == NULL) {
      out->verdict = D3D12_VIDEO_ENC_QPMAP_REJ_POINTER;
      out->field = "pRateControlQPMap";
      return;
   }
   out->min_value = in->values[0];
   out->max_value = in->values[0];
   for (i = 0; i < in->count; ++i) {
      const int32_t value = in->values[i];

      if (value < allowed_min || value > allowed_max) {
         out->verdict = D3D12_VIDEO_ENC_QPMAP_REJ_RANGE;
         out->field = "pRateControlQPMap";
         out->index = i;
         out->value = value;
         return;
      }
      if (value < out->min_value)
         out->min_value = value;
      if (value > out->max_value)
         out->max_value = value;
      sum += (uint64_t)value;
   }
   out->verdict = D3D12_VIDEO_ENC_QPMAP_USED;
   out->frame_qp =
      (uint32_t)((sum + (uint64_t)in->count / 2u) / (uint64_t)in->count);
}

/* ---- 级别：由尺寸、帧率、码率与 DPB 帧数求最低级别 ------------------------- */

/* 一组待容纳的编码参数。取 0 的项不参与判定：
 *   - fps_num 或 fps_den 为 0：不按帧率限制（只核帧大小与边长）；
 *   - bit_rate 为 0：不按码率限制（CQP 没有码率）；
 *   - dpb_frames 为 0：不按 DPB 限制。
 * dpb_frames 是除当前帧以外保留的参考帧数（综合查询的 MaxReferenceFramesInDPB）。 */
struct d3d12_video_enc_level_need {
   unsigned width;
   unsigned height;
   unsigned fps_num;
   unsigned fps_den;
   uint64_t bit_rate;   /* bit/s */
   unsigned dpb_frames;
};

/* HEVC 附录 A.4.2 的 maxDpbSize（Main 档次 maxDpbPicBuf = 6）：帧越小，同一级别
 * 允许的 DPB 越大，最多 16。 */
static inline unsigned
d3d12_video_enc_hevc_max_dpb_size(uint64_t luma_ps, uint64_t max_luma_ps)
{
   if (luma_ps <= (max_luma_ps >> 2))
      return 16u;
   if (luma_ps <= (max_luma_ps >> 1))
      return 12u;
   if (luma_ps <= ((max_luma_ps * 3u) >> 2))
      return 8u;
   return 6u;
}

/* level 能否容纳 need：能返回 1，不能或 level、codec、尺寸不合法返回 0。
 *   - H.264（附录 A.3.1）：宏块数不超过 MaxFS；宽、高的宏块数各不超过
 *     sqrt(8 × MaxFS)；宏块数 × 帧率不超过 MaxMBPS；DPB 帧数 × 宏块数不超过
 *     MaxDpbMbs，且 DPB 帧数不超过 16；码率不超过 MaxBR × cpbBrVclFactor（High
 *     档次 1250，其余 1000）；帧率不超过 1 ÷ fR（见下）。
 *   - HEVC（附录 A.4.1、A.4.2）：宽高按最小编码块 8 取整后的样本数不超过
 *     MaxLumaPs；宽、高各不超过 sqrt(8 × MaxLumaPs)；样本数 × 帧率不超过
 *     MaxLumaSr；DPB 帧数加当前帧（sps_max_dec_pic_buffering_minus1 + 1）不超过
 *     maxDpbSize；码率不超过 MaxBR × 1000；帧率不超过 1 ÷ fR（见下）。
 * 帧率上限 fR：规范要求两帧的间隔不小于 Max(帧大小 ÷ 速率上限, fR)，帧率因此
 * 除了受速率上限约束，本身也不得超过 1 ÷ fR。H.264 的 fR 在 6、6.1、6.2 为 1/300，其余级别的帧为 1/172
 * （场为 1/344，本驱动只编帧）[参考: ext-src/itu-h264/
 * T-REC-H.264-202606-I!!PDF-E.pdf 附录 A.3 开头与 A.3.1 a)，第 296 页]；HEVC 的
 * Main tier 与 7 以下级别的 fR 为 1/300 [参考: ext-src/itu-h265/
 * T-REC-H.265-202601-I!!PDF-E.pdf 附录 A.4.2 开头与 a)，第 263～264 页]，本驱动
 * 只支持 Main tier。
 * 开平方一律用两边平方后比较，帧率按分数交叉相乘，不引入浮点。 */
static inline int
d3d12_video_enc_rule_level_fits(unsigned codec, unsigned profile,
                                unsigned level,
                                const struct d3d12_video_enc_level_need *need)
{
   /* H.264 各级别的限制，下标是 D3D12 的级别枚举值（D3D12_VIDEO_ENCODER_LEVELS_H264，
    * 1b 在 1 与 1.1 之间）。取值按 ITU-T H.264 附录 A 表 A-1：MaxMBPS（宏块/秒）、
    * MaxFS（宏块）、MaxDpbMbs（宏块）与 MaxBR（以 cpbBrVclFactor bit/s 为单位）。 */
   static const struct {
      uint32_t max_mbps;
      uint32_t max_fs;
      uint32_t max_dpb_mbs;
      uint32_t max_br;
   } h264_tbl[] = {
      { 1485u,     99u,     396u,    64u },     /* 1 */
      { 1485u,     99u,     396u,    128u },    /* 1b */
      { 3000u,     396u,    900u,    192u },    /* 1.1 */
      { 6000u,     396u,    2376u,   384u },    /* 1.2 */
      { 11880u,    396u,    2376u,   768u },    /* 1.3 */
      { 11880u,    396u,    2376u,   2000u },   /* 2 */
      { 19800u,    792u,    4752u,   4000u },   /* 2.1 */
      { 20250u,    1620u,   8100u,   4000u },   /* 2.2 */
      { 40500u,    1620u,   8100u,   10000u },  /* 3 */
      { 108000u,   3600u,   18000u,  14000u },  /* 3.1 */
      { 216000u,   5120u,   20480u,  20000u },  /* 3.2 */
      { 245760u,   8192u,   32768u,  20000u },  /* 4 */
      { 245760u,   8192u,   32768u,  50000u },  /* 4.1 */
      { 522240u,   8704u,   34816u,  50000u },  /* 4.2 */
      { 589824u,   22080u,  110400u, 135000u }, /* 5 */
      { 983040u,   36864u,  184320u, 240000u }, /* 5.1 */
      { 2073600u,  36864u,  184320u, 240000u }, /* 5.2 */
      { 4177920u,  139264u, 696320u, 240000u }, /* 6 */
      { 8355840u,  139264u, 696320u, 480000u }, /* 6.1 */
      { 16711680u, 139264u, 696320u, 800000u }, /* 6.2 */
   };

   /* HEVC 各级别 Main tier 的限制，下标是 D3D12 的级别枚举值
    * （D3D12_VIDEO_ENCODER_LEVELS_HEVC）。取值按 ITU-T H.265 附录 A 表 A.8 与 A.9：
    * MaxLumaPs（样本）、MaxLumaSr（样本/秒）与 Main tier 的 MaxBR（以 CpbBrVclFactor
    * bit/s 为单位，Main 档次的 CpbBrVclFactor 为 1000）。本驱动只支持 Main tier。 */
   static const struct {
      uint32_t max_luma_ps;
      uint32_t max_luma_sr;
      uint32_t max_br;
   } hevc_tbl[] = {
      { 36864u,    552960u,     128u },    /* 1 */
      { 122880u,   3686400u,    1500u },   /* 2 */
      { 245760u,   7372800u,    3000u },   /* 2.1 */
      { 552960u,   16588800u,   6000u },   /* 3 */
      { 983040u,   33177600u,   10000u },  /* 3.1 */
      { 2228224u,  66846720u,   12000u },  /* 4 */
      { 2228224u,  133693440u,  20000u },  /* 4.1 */
      { 8912896u,  267386880u,  25000u },  /* 5 */
      { 8912896u,  534773760u,  40000u },  /* 5.1 */
      { 8912896u,  1069547520u, 60000u },  /* 5.2 */
      { 35651584u, 1069547520u, 60000u },  /* 6 */
      { 35651584u, 2139095040u, 120000u }, /* 6.1 */
      { 35651584u, 4278190080u, 240000u }, /* 6.2 */
   };
   const int has_fps = need->fps_num != 0u && need->fps_den != 0u;

   if (need->width == 0u || need->height == 0u)
      return 0;

   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      const uint64_t mbs_w = ((uint64_t)need->width + VENC_H264_DIM_ALIGN - 1u) /
                             VENC_H264_DIM_ALIGN;
      const uint64_t mbs_h =
         ((uint64_t)need->height + VENC_H264_DIM_ALIGN - 1u) /
         VENC_H264_DIM_ALIGN;
      const uint64_t mbs = mbs_w * mbs_h;
      const uint64_t br_factor =
         profile == (unsigned)VENC_D3D12_H264_PROFILE_HIGH ? 1250u : 1000u;
      uint64_t fs8;

      if (level >= sizeof(h264_tbl) / sizeof(h264_tbl[0]))
         return 0;
      fs8 = (uint64_t)h264_tbl[level].max_fs * 8u;
      if (mbs > h264_tbl[level].max_fs ||
          mbs_w * mbs_w > fs8 || mbs_h * mbs_h > fs8)
         return 0;
      if (has_fps &&
          mbs * need->fps_num >
             (uint64_t)h264_tbl[level].max_mbps * need->fps_den)
         return 0;
      if (has_fps &&
          need->fps_num >
             (uint64_t)(level >= (unsigned)VENC_D3D12_H264_LEVEL_6 ? 300u
                                                                   : 172u) *
                need->fps_den)
         return 0;
      if (need->dpb_frames > 16u ||
          (uint64_t)need->dpb_frames * mbs > h264_tbl[level].max_dpb_mbs)
         return 0;
      /* 码率按 VCL 口径比较（MaxBR × cpbBrVclFactor）。NAL 口径的
       * cpbBrNalFactor 是 VCL 的 1.2 倍（H.264 表 A-2），上限更宽；码率控制给的
       * 是编码目标码率，不区分 VCL 与 NAL，取较严的 VCL 口径时，同一码率求出的
       * 级别不低于按 NAL 口径求出的级别，最多高一档，给出的建议级别不会让码流
       * 不合规。 */
      if (need->bit_rate > (uint64_t)h264_tbl[level].max_br * br_factor)
         return 0;
      return 1;
   }

   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      const uint64_t w = ((uint64_t)need->width + VENC_H265_MIN_CB_SIZE - 1u) /
                         VENC_H265_MIN_CB_SIZE * VENC_H265_MIN_CB_SIZE;
      const uint64_t h = ((uint64_t)need->height + VENC_H265_MIN_CB_SIZE - 1u) /
                         VENC_H265_MIN_CB_SIZE * VENC_H265_MIN_CB_SIZE;
      uint64_t ps, max_ps, ps8;

      if (level >= sizeof(hevc_tbl) / sizeof(hevc_tbl[0]))
         return 0;
      max_ps = hevc_tbl[level].max_luma_ps;
      ps8 = max_ps * 8u;
      /* 先核宽、高各不超过 MaxLumaPs（sqrt(8 × MaxLumaPs) 不大于 MaxLumaPs），
       * 之后宽乘高与平方都不超过 2^52，乘 32 位的帧率分子也不会溢出 64 位。 */
      if (w > max_ps || h > max_ps)
         return 0;
      ps = w * h;
      if (ps > max_ps || w * w > ps8 || h * h > ps8)
         return 0;
      if (has_fps &&
          ps * need->fps_num >
             (uint64_t)hevc_tbl[level].max_luma_sr * need->fps_den)
         return 0;
      if (has_fps && need->fps_num > (uint64_t)300u * need->fps_den)
         return 0;
      if (need->dpb_frames != 0u &&
          (uint64_t)need->dpb_frames + 1u >
             d3d12_video_enc_hevc_max_dpb_size(ps, max_ps))
         return 0;
      /* 码率按 VCL 口径（CpbVclFactor，Main 档次 1000）比较，理由同 H.264：
       * CpbNalFactor 是 1100（H.265 表 A.10），VCL 口径较严，建议级别最多高一档。 */
      if (need->bit_rate > (uint64_t)hevc_tbl[level].max_br * 1000u)
         return 0;
      return 1;
   }

   return 0;
}

/* 本驱动能容纳 need 的最低级别：从最低级别向上找到本驱动支持的最高级别
 * （D3D12_VIDEO_ENC_*_LEVEL_MAX，与第 32 类 PROFILE_LEVEL 回答的 MaxSupportedLevel
 * 是同一常量）。找到时写 *level 并返回 1；到最高级别仍容纳不下时返回 0，不写
 * *level，调用方不得把它当作支持。H.264 的 1b 不参与查找（与编码库按尺寸选级别
 * 的做法相同；1b 只是码率比 1 高，查找会直接选到 1.1）。 */
static inline int
d3d12_video_enc_rule_min_level(unsigned codec, unsigned profile,
                               const struct d3d12_video_enc_level_need *need,
                               unsigned *level)
{
   unsigned lvl, max_level;

   if (codec == D3D12_VIDEO_ENC_CODEC_H264)
      max_level = D3D12_VIDEO_ENC_H264_LEVEL_MAX;
   else if (codec == D3D12_VIDEO_ENC_CODEC_HEVC)
      max_level = D3D12_VIDEO_ENC_HEVC_LEVEL_MAX;
   else
      return 0;

   for (lvl = 0u; lvl <= max_level; ++lvl) {
      if (codec == D3D12_VIDEO_ENC_CODEC_H264 &&
          lvl == (unsigned)VENC_D3D12_H264_LEVEL_1B)
         continue;
      if (d3d12_video_enc_rule_level_fits(codec, profile, lvl, need)) {
         *level = lvl;
         return 1;
      }
   }
   return 0;
}

/* ---- 编码器堆描述（ENCODER_HEAP_SIZE 与 pfnCreateVideoEncoderHeap 共用） ---- */

/* 分辨率清单的一项，与 D3D12DDI_VIDEO_ENCODER_PICTURE_RESOLUTION_DESC_0080 同布局
 * （d3d12_video_caps.c 编译期断言），调用方直接把 DDI 清单的指针交进来。 */
struct d3d12_video_enc_resolution {
   uint32_t width;
   uint32_t height;
};

/* 堆描述核对的结论：0 表示通过，其余每个值对应一个不合法的字段。 */
#define D3D12_VIDEO_ENC_HEAP_OK               0u
#define D3D12_VIDEO_ENC_HEAP_REJ_CODEC        1u /* EncodeCodec 不是 H.264 或 HEVC */
#define D3D12_VIDEO_ENC_HEAP_REJ_FLAGS        2u /* Flags 不是 NONE（0） */
#define D3D12_VIDEO_ENC_HEAP_REJ_PROFILE      3u /* profile 描述不符或编码库不收 */
#define D3D12_VIDEO_ENC_HEAP_REJ_LEVEL        4u /* level 描述不符或级别、tier 不支持 */
#define D3D12_VIDEO_ENC_HEAP_REJ_COUNT        5u /* ResolutionsListCount 不是 1 */
#define D3D12_VIDEO_ENC_HEAP_REJ_LIST         6u /* pResolutionList 为空 */
#define D3D12_VIDEO_ENC_HEAP_REJ_RESOLUTION   7u /* 分辨率不合编码库的布局 */
#define D3D12_VIDEO_ENC_HEAP_REJ_LEVEL_SIZE   8u /* 级别容纳不下该分辨率 */

/* 堆描述的输入。profile 取 D3D12 的 profile 枚举值，描述不符（DataSize 或指针）
 * 时取 -1；level_desc_ok 为 0 表示 level 描述不符，此时 level 与 tier 不读。 */
struct d3d12_video_enc_heap_in {
   unsigned codec;
   unsigned flags;
   int      profile;
   int      level_desc_ok;
   unsigned level;
   unsigned tier;
   unsigned resolution_count;
   const struct d3d12_video_enc_resolution *resolutions;
};

/* 堆描述核对的输出：
 *   - verdict：D3D12_VIDEO_ENC_HEAP_OK 或某个 D3D12_VIDEO_ENC_HEAP_REJ_*；
 *   - width、height：清单唯一一项的尺寸（清单为空时为 0），供原因行写出；
 *   - min_level：verdict 为 REJ_LEVEL_SIZE 时，该尺寸在本驱动支持的最高级别之内
 *     的最低级别；最高级别也容纳不下时为 D3D12_VIDEO_ENC_HEAP_NO_LEVEL；
 *   - bytes：通过时堆的 L0 字节数（d3d12_video_enc_heap_bytes）；
 *   - err：verdict 为 REJ_PROFILE 或 REJ_LEVEL 时编码库交回的原因（描述不符时
 *     Code 为 0、Field 为空）。 */
#define D3D12_VIDEO_ENC_HEAP_NO_LEVEL 0xFFFFFFFFu

struct d3d12_video_enc_heap_out {
   unsigned verdict;
   unsigned width;
   unsigned height;
   unsigned min_level;
   uint64_t bytes;
   VENC_D3D12_ERROR err;
};

/* 编码器堆描述的核对：第 39 类 ENCODER_HEAP_SIZE 与 pfnCreateVideoEncoderHeap 都
 * 调用本函数，同一输入得同一结论（第 39 类答 IsSupported=FALSE，建堆回
 * E_INVALIDARG）。NodeMask 与编码开关不在这里核：两处的取值来源与返回方式不同。
 * 依次核对：
 *   1. 编码标准是 H.264 或 HEVC；
 *   2. Flags 为 NONE：WDK 头的 D3D12DDI_VIDEO_ENCODER_HEAP_FLAGS_0080 只有 NONE；
 *   3. profile、level 与 tier 经编码库判定；
 *   4. 分辨率清单恰好一项：本驱动不报 RESOLUTION_RECONFIGURATION_AVAILABLE，编码
 *      规范写明此时调用方只传一项目标分辨率；堆按这一项配容量与重建帧布局，多项
 *      要按帧重算布局，本驱动不支持；
 *   5. 这一项合编码库的布局（尺寸界、偶数、行距）；
 *   6. 请求的级别容纳得下这一项的帧大小与边长（d3d12_video_enc_rule_level_fits，
 *      帧率、码率与 DPB 都取 0 不参与：堆描述里没有这三项。帧率、码率与 DPB
 *      对级别的要求只由综合查询（第 41、45 类）求建议级别时核对，建堆与录制都
 *      不核：编码规范只要求综合查询给出建议级别，录制时按级别拒绝会拒掉级别
 *      填得偏低、但驱动照样能编的真实应用）；不把级别静默上调；
 *   7. 按这一项算堆的 L0 字节数。 */
static inline unsigned
d3d12_video_enc_rule_heap(const struct d3d12_video_enc_heap_in *in,
                          struct d3d12_video_enc_heap_out *out)
{
   struct d3d12_video_enc_level_need need;

   memset(out, 0, sizeof(*out));
   if (in->resolution_count != 0u && in->resolutions != NULL) {
      out->width = in->resolutions[0].width;
      out->height = in->resolutions[0].height;
   }

   if (in->codec != D3D12_VIDEO_ENC_CODEC_H264 &&
       in->codec != D3D12_VIDEO_ENC_CODEC_HEVC)
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_CODEC;
   if (in->flags != 0u)
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_FLAGS;
   if (!d3d12_video_enc_rule_profile(in->codec, in->profile, &out->err))
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_PROFILE;
   if (!in->level_desc_ok ||
       !d3d12_video_enc_rule_level(in->codec, in->level, in->tier, &out->err))
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_LEVEL;
   if (in->resolution_count != 1u)
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_COUNT;
   if (in->resolutions == NULL)
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_LIST;
   if (!d3d12_video_enc_rule_resolution(in->codec, in->profile, out->width,
                                        out->height))
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_RESOLUTION;

   memset(&need, 0, sizeof(need));
   need.width = out->width;
   need.height = out->height;
   if (!d3d12_video_enc_rule_level_fits(in->codec, (unsigned)in->profile,
                                        in->level, &need)) {
      if (!d3d12_video_enc_rule_min_level(in->codec, (unsigned)in->profile,
                                          &need, &out->min_level))
         out->min_level = D3D12_VIDEO_ENC_HEAP_NO_LEVEL;
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_LEVEL_SIZE;
   }

   if (d3d12_video_enc_heap_bytes(in->codec, (unsigned)in->profile,
                                  out->width, out->height, &out->bytes) != 0)
      return out->verdict = D3D12_VIDEO_ENC_HEAP_REJ_RESOLUTION;
   return out->verdict = D3D12_VIDEO_ENC_HEAP_OK;
}

/* ---- 综合查询（ENCODER_SUPPORT / ENCODER_SUPPORT1）的统一汇总 ---------------- */

/* 内部判定位，不与 DDI 的取值对齐，汇总时换成 DDI 位：
 *   - NO_LEVEL：清单中某一项按帧率、码率在本驱动支持的最高级别之内容纳不下，
 *     两版都换成 RATE_CONTROL_CONFIGURATION_NOT_SUPPORTED（0x40）：帧率与码率
 *     都属码率控制的输入，DDI 没有别的位能写出这一原因（_0082_0 起没有 LEVEL 位，
 *     _0080_2 的 LEVEL 位 0x4 指 TargetLevel 本身不支持）。
 *   - TARGET_MISMATCH：_0080_2 的 TargetProfile 或 TargetLevel 合法，但与建议值
 *     不同，取值与 _0080_2 的 SUGGESTED_TARGET_PROFILE_OR_LEVEL_MISMATCH（0x400）
 *     相同；_0082_0 起没有 Target 输入，不会置这一位。 */
#define D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH 0x00000400u
#define D3D12_VIDEO_ENC_VALID_NO_LEVEL        0x00010000u

/* 帧率为 0 时求建议级别所用的帧率：CQP 的查询可以不填帧率，按常见的 30 帧/秒
 * 给建议值（与编码库按尺寸选级别所用的帧率相同）。 */
#define D3D12_VIDEO_ENC_LEVEL_DEFAULT_FPS 30u

struct d3d12_video_enc_support_in {
   int      encode_reported;
   int      enc_h264_on;
   int      enc_hevc_on;
   unsigned codec;

   /* _0080_2 含 TargetProfile 与 TargetLevel 输入；_0082_0 起无此两项。 */
   int      has_target_profile;
   int      target_profile;
   int      has_target_level;
   int      target_level_desc_ok;
   unsigned target_level;
   unsigned target_tier;

   unsigned input_format;

   /* 编解码配置：desc_ok 表示 DataSize 与非空指针同编码标准及结构版本相符。 */
   int      config_desc_ok;
   unsigned config_flags;
   unsigned hevc_flag_mask;
   unsigned h264_direct_mode;
   unsigned h264_deblock_mode;
   unsigned hevc_min_cu;
   unsigned hevc_max_cu;
   unsigned hevc_min_tu;
   unsigned hevc_max_tu;
   unsigned hevc_depth_inter;
   unsigned hevc_depth_intra;

   /* GOP：_0080_2 仅在 H.264 配置结构中提供 POC 与长度位，HEVC _0080_2 无 GOP。 */
   int      has_gop;
   int      gop_desc_ok;
   unsigned gop_length;
   unsigned gop_p_period;
   unsigned gop_poc_type;
   unsigned gop_log2_fn_m4;
   unsigned gop_log2_poc_m4;

   /* 码率模式与码率参数：rc_params_ok 表示模式对应参数结构指针非空且大小相符。 */
   int      rc_allow_qp_flags;
   int      rc_params_ok;
   struct d3d12_video_enc_cmd_rc rc;

   /* 设备启用的视频特性版本（没有启用记录时为 0）与按它求出的"QP 图能否经运行时
    * 交到驱动"（d3d12_video_enc_rule_qpmap_usable 的结论）。 */
   unsigned video_version;
   int      qpmap_usable;

   unsigned intra_refresh;
   unsigned subregion_mode;

   /* 分辨率清单（调用方的数组，可以为空）与项数。 */
   const struct d3d12_video_enc_resolution *resolutions;
   unsigned resolution_count;

   /* 主机保留的参考帧数（_0082_0 的 MaxDPBCapacity、_0083_0 与 SUPPORT1 的
    * MaxReferenceFramesInDPB；_0080_2 没有这一项，取 0）。只用于求建议级别。 */
   unsigned dpb_frames;
};

struct d3d12_video_enc_support_out {
   unsigned raw_bits;
   unsigned validation_flags_0080;
   unsigned validation_flags_0082;
   unsigned support_flags_0080;
   unsigned support_flags_0082;
   unsigned suggested_profile;
   unsigned suggested_level;
   unsigned suggested_tier;
   const char *codec_reason;

   /* 每分辨率限制的 QPMapRegionPixelsSize 写多少：报告 QP 图时为块边长，否则 0。 */
   unsigned qpmap_region_pixels;

   /* 供原因行写出取值：第一项布局不合法的分辨率；第一项求不出级别的分辨率与
    * 求级别所用的帧率、码率。 */
   unsigned bad_width;
   unsigned bad_height;
   unsigned no_level_width;
   unsigned no_level_height;
   unsigned level_fps_num;
   unsigned level_fps_den;
   uint64_t level_bit_rate;

   /* 码率参数第一次被 venc_rc_check_config 拒收的原因与当时核对的宽高：原因行据此
    * 写出原因码名、字段名与取值。Code 为 VENC_RC_OK 表示没有可写的细节（缺参数
    * 结构、QP 图相关等在那之前就拒了）。 */
   VENC_RC_ERROR rc_err;
   unsigned rc_width;
   unsigned rc_height;
};

/* 清单各项求级别，取最高需求写入 *level。任一项在本驱动支持的最高级别之内容纳
 * 不下时返回 0，并写出那一项的宽高。DPB 只参与求级别、不否决支持：某一项只因
 * DPB 在最高级别也容纳不下时，这一项取最高级别。 */
static inline int
d3d12_video_enc_rule_list_level(const struct d3d12_video_enc_support_in *in,
                                unsigned profile,
                                const struct d3d12_video_enc_level_need *base,
                                unsigned *level, unsigned *fail_w,
                                unsigned *fail_h)
{
   const unsigned max_level = in->codec == D3D12_VIDEO_ENC_CODEC_H264
                                 ? D3D12_VIDEO_ENC_H264_LEVEL_MAX
                                 : D3D12_VIDEO_ENC_HEVC_LEVEL_MAX;
   unsigned i, highest = 0u;

   for (i = 0; i < in->resolution_count; ++i) {
      struct d3d12_video_enc_level_need need = *base;
      unsigned lvl = 0u;

      need.width = in->resolutions[i].width;
      need.height = in->resolutions[i].height;
      if (!d3d12_video_enc_rule_min_level(in->codec, profile, &need, &lvl)) {
         need.dpb_frames = 0u;
         if (!d3d12_video_enc_rule_min_level(in->codec, profile, &need, &lvl)) {
            *fail_w = need.width;
            *fail_h = need.height;
            return 0;
         }
         lvl = max_level;
      }
      if (lvl > highest)
         highest = lvl;
   }
   *level = highest;
   return 1;
}

/* _0080_2 的 TargetLevel 能否容纳清单的每一项：逐项直接调 level_fits 判定，不按
 * 枚举序号与最低级别比大小（min_level 跳过 1b，序号比较会把 1b 判成低于 1.1）。
 * 与 d3d12_video_enc_rule_list_level 的 DPB 处理相同：某一项只因 DPB 在最高级别
 * 也容纳不下时，这一项只要求 TargetLevel 是最高级别且不计 DPB 时容纳得下。 */
static inline int
d3d12_video_enc_rule_list_target_fits(
   const struct d3d12_video_enc_support_in *in, unsigned profile,
   const struct d3d12_video_enc_level_need *base, unsigned target_level)
{
   const unsigned max_level = in->codec == D3D12_VIDEO_ENC_CODEC_H264
                                 ? D3D12_VIDEO_ENC_H264_LEVEL_MAX
                                 : D3D12_VIDEO_ENC_HEVC_LEVEL_MAX;
   unsigned i;

   for (i = 0; i < in->resolution_count; ++i) {
      struct d3d12_video_enc_level_need need = *base;
      unsigned lvl = 0u;

      need.width = in->resolutions[i].width;
      need.height = in->resolutions[i].height;
      if (d3d12_video_enc_rule_level_fits(in->codec, profile, target_level,
                                          &need))
         continue;
      if (target_level != max_level ||
          d3d12_video_enc_rule_min_level(in->codec, profile, &need, &lvl))
         return 0;
      need.dpb_frames = 0u;
      if (!d3d12_video_enc_rule_level_fits(in->codec, profile, target_level,
                                           &need))
         return 0;
   }
   return 1;
}

/* 逐项调用上面的单项原子判定汇总综合查询答案。任何单项判定不通过时，raw_bits 非 0，
 * ValidationFlags 必置对应位，SupportFlags 必为 0（不置 GENERAL_SUPPORT_OK）。
 * 建议级别按清单逐项、按帧率、码率与 DPB 取最高需求；求不出时置 NO_LEVEL。 */
static inline void
d3d12_video_enc_rule_support_judge(const struct d3d12_video_enc_support_in *in,
                                   struct d3d12_video_enc_support_out *out)
{
   unsigned bits = 0u;
   unsigned eval_profile;
   const int target_profile_ok =
      in->has_target_profile &&
      d3d12_video_enc_rule_profile(in->codec, in->target_profile, NULL);
   int target_level_ok = 0;
   int resolutions_ok = in->resolution_count != 0u && in->resolutions != NULL;
   unsigned i;

   memset(out, 0, sizeof(*out));

   out->codec_reason = d3d12_video_enc_rule_codec(
      in->encode_reported, in->enc_h264_on, in->enc_hevc_on, in->codec);
   if (out->codec_reason != NULL)
      bits |= D3D12_VIDEO_ENC_VALID_CODEC;

   if (in->has_target_profile && !target_profile_ok)
      bits |= D3D12_VIDEO_ENC_VALID_PROFILE;

   if (in->has_target_level) {
      target_level_ok = in->target_level_desc_ok &&
                        d3d12_video_enc_rule_level(in->codec, in->target_level,
                                                   in->target_tier, NULL);
      if (!target_level_ok)
         bits |= D3D12_VIDEO_ENC_VALID_LEVEL;
   }

   if (!d3d12_video_enc_rule_input_format(in->input_format))
      bits |= D3D12_VIDEO_ENC_VALID_FORMAT;

   out->suggested_profile = d3d12_video_enc_rule_suggested_profile(
      in->codec, in->has_target_profile, in->target_profile,
      in->codec == D3D12_VIDEO_ENC_CODEC_H264 && in->config_desc_ok
         ? in->config_flags
         : 0u);

   /* 核对编解码配置所用的 profile：有合法 TargetProfile 时按它核（例如 _0080_2
    * 传 MAIN 却请求 8×8 变换会被判配置不支持），否则按相配的 SuggestedProfile。 */
   eval_profile = target_profile_ok ? (unsigned)in->target_profile
                                    : out->suggested_profile;

   if (in->codec == D3D12_VIDEO_ENC_CODEC_H264) {
      if (!in->config_desc_ok ||
          !d3d12_video_enc_rule_h264_config(eval_profile, in->config_flags,
                                            in->h264_direct_mode,
                                            in->h264_deblock_mode, NULL))
         bits |= D3D12_VIDEO_ENC_VALID_CONFIG;
   } else if (in->codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      if (!in->config_desc_ok ||
          !d3d12_video_enc_rule_hevc_config(
             eval_profile, in->config_flags, in->hevc_flag_mask,
             in->hevc_min_cu, in->hevc_max_cu, in->hevc_min_tu,
             in->hevc_max_tu, in->hevc_depth_inter, in->hevc_depth_intra,
             NULL))
         bits |= D3D12_VIDEO_ENC_VALID_CONFIG;
   }

   /* 分辨率清单：逐项核对布局，记下第一项不合法的尺寸。 */
   for (i = 0; resolutions_ok && i < in->resolution_count; ++i) {
      if (!d3d12_video_enc_rule_resolution(
             in->codec, in->has_target_profile ? in->target_profile : -1,
             in->resolutions[i].width, in->resolutions[i].height)) {
         out->bad_width = in->resolutions[i].width;
         out->bad_height = in->resolutions[i].height;
         resolutions_ok = 0;
      }
   }
   if (!resolutions_ok)
      bits |= D3D12_VIDEO_ENC_VALID_RESOLUTION;

   /* 码率参数：清单合法时逐项按尺寸核对，否则按最小尺寸核对其余字段。 */
   /* QP 图不能交到驱动时，ABSOLUTE_QP_MAP 按码率模式不支持、ENABLE_DELTA_QP 按
    * 码率配置不支持判（与第 36 类、支持位的回答一致）。 */
   if (!d3d12_video_enc_rule_rc_mode(in->rc.mode, NULL) ||
       (!in->qpmap_usable && in->rc.mode == VENC_D3D12_RC_ABSOLUTE_QP_MAP)) {
      bits |= D3D12_VIDEO_ENC_VALID_RC_MODE;
   } else if (!in->qpmap_usable &&
              (in->rc.flags & D3D12_VIDEO_ENC_RC_FLAG_DELTA_QP) != 0u) {
      bits |= D3D12_VIDEO_ENC_VALID_RC_CONFIG;
   } else if (!in->rc_params_ok) {
      bits |= D3D12_VIDEO_ENC_VALID_RC_CONFIG;
   } else {
      const unsigned rc_allowed = in->rc_allow_qp_flags
                                     ? D3D12_VIDEO_ENC_RC_FLAGS_ALLOWED_0082
                                     : D3D12_VIDEO_ENC_RC_FLAGS_ALLOWED_0080;
      const unsigned n = resolutions_ok ? in->resolution_count : 1u;

      for (i = 0; i < n; ++i) {
         VENC_RC_CFG rc_cfg;
         VENC_RC_ERROR rc_err;
         unsigned rc_width =
            resolutions_ok ? in->resolutions[i].width : VENC_H264_MIN_DIM;
         unsigned rc_height =
            resolutions_ok ? in->resolutions[i].height : VENC_H264_MIN_DIM;
         unsigned rc_code = d3d12_video_enc_rule_rc_cfg(
            &in->rc, rc_allowed, rc_width, rc_height, in->gop_length, &rc_cfg,
            &rc_err);

         if (rc_code != D3D12_VIDEO_ENC_RC_CONFIGURED &&
             rc_code != D3D12_VIDEO_ENC_RC_FIXED_QP &&
             rc_code != D3D12_VIDEO_ENC_RC_QP_MAP_ABS) {
            bits |= D3D12_VIDEO_ENC_VALID_RC_CONFIG;
            /* 拒收出参留给原因行：字段名与取值只有 venc_rc_check_config 给得出，
             * 宽高是这一次核对用的那一项。 */
            out->rc_err = rc_err;
            out->rc_width = rc_width;
            out->rc_height = rc_height;
            break;
         }
      }
   }

   if (!d3d12_video_enc_rule_intra_refresh(in->intra_refresh))
      bits |= D3D12_VIDEO_ENC_VALID_INTRA_REFRESH;

   if (!d3d12_video_enc_rule_subregion_mode(in->subregion_mode))
      bits |= D3D12_VIDEO_ENC_VALID_SUBREGION_MODE;

   if (in->has_gop) {
      int gop_ok = 0;

      if (in->gop_desc_ok) {
         if (in->codec == D3D12_VIDEO_ENC_CODEC_H264)
            gop_ok = d3d12_video_enc_rule_h264_gop(
               in->gop_length, in->gop_p_period, in->gop_poc_type,
               in->gop_log2_fn_m4, in->gop_log2_poc_m4, NULL);
         else if (in->codec == D3D12_VIDEO_ENC_CODEC_HEVC)
            gop_ok = d3d12_video_enc_rule_hevc_gop(
               in->gop_length, in->gop_p_period, in->gop_log2_poc_m4, NULL);
      }
      if (!gop_ok)
         bits |= D3D12_VIDEO_ENC_VALID_GOP;
   }

   /* 建议级别：编码标准已知且清单合法时逐项求，取最高需求。码率取 CBR 的
    * TargetBitRate，VBR 取 TargetAvgBitRate 与 PeakBitRate 中较大者，CQP 不限。 */
   out->suggested_tier = (unsigned)VENC_D3D12_HEVC_TIER_MAIN;
   out->suggested_level = in->codec == D3D12_VIDEO_ENC_CODEC_H264
                             ? D3D12_VIDEO_ENC_H264_LEVEL_MAX
                             : D3D12_VIDEO_ENC_HEVC_LEVEL_MAX;
   out->level_fps_num = in->rc.frame_rate_numerator;
   out->level_fps_den = in->rc.frame_rate_denominator;
   if (out->level_fps_num == 0u || out->level_fps_den == 0u) {
      out->level_fps_num = D3D12_VIDEO_ENC_LEVEL_DEFAULT_FPS;
      out->level_fps_den = 1u;
   }
   if (in->rc.mode == VENC_D3D12_RC_CBR)
      out->level_bit_rate = in->rc.target_bit_rate;
   else if (in->rc.mode == VENC_D3D12_RC_VBR)
      out->level_bit_rate = in->rc.peak_bit_rate > in->rc.target_bit_rate
                               ? in->rc.peak_bit_rate
                               : in->rc.target_bit_rate;
   if (out->codec_reason == NULL && resolutions_ok) {
      struct d3d12_video_enc_level_need base;
      unsigned lvl = 0u;

      memset(&base, 0, sizeof(base));
      base.fps_num = out->level_fps_num;
      base.fps_den = out->level_fps_den;
      base.bit_rate = out->level_bit_rate;
      base.dpb_frames = in->dpb_frames;
      if (d3d12_video_enc_rule_list_level(in, out->suggested_profile, &base,
                                          &lvl, &out->no_level_width,
                                          &out->no_level_height)) {
         out->suggested_level = lvl;
         /* _0080_2：合法的 TargetLevel 容纳得下清单每一项时就是建议值；容纳
          * 不下时建议最低级别，并置 TARGET_MISMATCH（这一配置在 TargetLevel 下
          * 不成立，不置 GENERAL_SUPPORT_OK）。 */
         if (target_level_ok) {
            if (d3d12_video_enc_rule_list_target_fits(
                   in, out->suggested_profile, &base, in->target_level))
               out->suggested_level = in->target_level;
            else
               bits |= D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH;
         }
      } else {
         bits |= D3D12_VIDEO_ENC_VALID_NO_LEVEL;
      }
   }
   if (target_profile_ok &&
       (unsigned)in->target_profile != out->suggested_profile)
      bits |= D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH;

   out->raw_bits = bits;

   /* _0080_2 映射：GOP 折进 CONFIG（0x10），NO_LEVEL 换成 RC_CONFIG（0x40）。 */
   {
      unsigned v80 = bits;

      if ((v80 & D3D12_VIDEO_ENC_VALID_GOP) != 0u)
         v80 |= D3D12_VIDEO_ENC_VALID_CONFIG;
      if ((v80 & D3D12_VIDEO_ENC_VALID_NO_LEVEL) != 0u)
         v80 |= D3D12_VIDEO_ENC_VALID_RC_CONFIG;
      out->validation_flags_0080 =
         v80 & ~(D3D12_VIDEO_ENC_VALID_GOP | D3D12_VIDEO_ENC_VALID_NO_LEVEL);
   }

   /* _0082_0 / _0083_0 / _0096 映射：PROFILE 与 LEVEL 折进 CODEC（0x1），
    * NO_LEVEL 换成 RC_CONFIG（0x40）；这几版没有 0x400。 */
   {
      unsigned v82 = bits;

      if ((v82 & (D3D12_VIDEO_ENC_VALID_PROFILE |
                  D3D12_VIDEO_ENC_VALID_LEVEL)) != 0u)
         v82 |= D3D12_VIDEO_ENC_VALID_CODEC;
      if ((v82 & D3D12_VIDEO_ENC_VALID_NO_LEVEL) != 0u)
         v82 |= D3D12_VIDEO_ENC_VALID_RC_CONFIG;
      out->validation_flags_0082 =
         v82 & ~(D3D12_VIDEO_ENC_VALID_PROFILE | D3D12_VIDEO_ENC_VALID_LEVEL |
                 D3D12_VIDEO_ENC_VALID_NO_LEVEL |
                 D3D12_VIDEO_ENC_VALID_TARGET_MISMATCH);
   }

   if (bits == 0u) {
      const unsigned drop =
         in->qpmap_usable ? 0u : D3D12_VIDEO_ENC_SUPPORT_DELTA_QP;

      out->support_flags_0080 = D3D12_VIDEO_ENC_SUPPORT_OK_0080 & ~drop;
      out->support_flags_0082 = D3D12_VIDEO_ENC_SUPPORT_OK_0082 & ~drop;
   }
   if (in->qpmap_usable)
      out->qpmap_region_pixels = in->codec == D3D12_VIDEO_ENC_CODEC_H264
                                    ? D3D12_VIDEO_ENC_QPMAP_REGION_H264
                                    : D3D12_VIDEO_ENC_QPMAP_REGION_HEVC;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_ENC_RULES_H */
